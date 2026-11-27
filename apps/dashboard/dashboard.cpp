// gait-dashboard: the web dashboard, served from QNX. "Order to Nov 28", item 2 of PLAN.md.
//
// A small HTTP server (one thread, one connection at a time, each closed after its answer) over
// dashboard/ (the requests, the password, the pictures; tested on the host). Everything it shows
// or changes goes through /dev/gait, so gait-resmgr stays the only writer of the people directory:
// it reads /dev/gait/status, people and ID.ppm, and writes one line to /dev/gait/ctl per command.
// It never opens the people directory and keeps nothing of it.
//
// Runs at priority 9: above gait-analyse (8), so the page answers while the analysis fills both
// CPUs, and no higher than gait-capture's lowest thread. Its requests to gait-resmgr run at the
// same priority (QNX message passing carries the client's priority to the server's thread).
//
// Usage: gait-dashboard [--port 8080] [--gait /dev/gait] [--password FILE]
//        gait-dashboard --set-password FILE       (reads the new password from standard input)
//        gait-dashboard --no-password FILE        (the user chose to have none)
//   --password FILE  the password file (default /data/gait/dashboard.pass); without one every
//                    page says how to choose. Read at each request, so a change counts at once.
//                    With "no password", only requests to the image's IP address are served.
// Logs each request without names or passwords. SIGTERM or SIGINT ends it.
#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "dashboard/dashboard.hpp"
#include "web_assets.hpp"

namespace {

volatile std::sig_atomic_t g_stop = 0;
void onSignal(int) { g_stop = 1; }

void logMsg(const char* format, ...) {
    char text[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    const std::time_t now = std::time(nullptr);
    std::tm tm;
    gmtime_r(&now, &tm);
    char when[32];
    std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm);
    std::printf("%s %s\n", when, text);
}

std::optional<std::string> readFile(const std::string& path) {
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return std::nullopt;
    std::string out;
    char buf[16384];
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0) { if (errno == EINTR) continue; close(fd); return std::nullopt; }
        if (n == 0) break;
        out.append(buf, static_cast<std::size_t>(n));
    }
    close(fd);
    return out;
}

// One command to /dev/gait/ctl: gait-resmgr refuses with EINVAL and puts the reason ("error: ...")
// on the same descriptor.
std::string ctlCommand(const std::string& gait, const std::string& line) {
    const int fd = open((gait + "/ctl").c_str(), O_RDWR);
    if (fd < 0) return errno == ENOENT ? "gait-resmgr is not running" : std::string("cannot open ctl: ") + std::strerror(errno);
    const ssize_t n = write(fd, line.data(), line.size());
    const int writeErrno = errno;
    std::string answer;
    char buf[512];
    const ssize_t got = read(fd, buf, sizeof buf - 1);
    if (got > 0) answer.assign(buf, static_cast<std::size_t>(got));
    close(fd);
    while (!answer.empty() && answer.back() == '\n') answer.pop_back();
    if (n == static_cast<ssize_t>(line.size())) return "";
    if (answer.rfind("error: ", 0) == 0) return answer.substr(7);
    return std::string("ctl: ") + std::strerror(writeErrno);
}

// Writes `text` to `path` (0600), replacing it atomically.
bool writePrivate(const std::string& path, const std::string& text) {
    const std::string tmp = path + ".new";
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, text.data(), text.size()) != static_cast<ssize_t>(text.size()) || fsync(fd) != 0 || close(fd) != 0 ||
        chmod(tmp.c_str(), 0600) != 0 || rename(tmp.c_str(), path.c_str()) != 0) {
        std::fprintf(stderr, "cannot write %s: %s\n", path.c_str(), std::strerror(errno));
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

int setNoPassword(const std::string& path) {
    if (!writePrivate(path, dashboard::noPasswordFile())) return 1;
    std::printf("no password: the dashboard opens without one (only at the image's IP address)\n");
    return 0;
}

int setPassword(const std::string& path) {
    std::string password;
    if (!std::getline(std::cin, password)) { std::fprintf(stderr, "no password on standard input\n"); return 1; }
    if (!password.empty() && password.back() == '\r') password.pop_back();
    if (password.size() < 8) { std::fprintf(stderr, "the password must have at least 8 characters\n"); return 1; }
    const std::optional<std::string> salt = [] () -> std::optional<std::string> {
        const int fd = open("/dev/urandom", O_RDONLY);
        if (fd < 0) return std::nullopt;
        std::string s(16, '\0');
        const ssize_t n = read(fd, &s[0], s.size());
        close(fd);
        return n == static_cast<ssize_t>(s.size()) ? std::optional<std::string>(s) : std::nullopt;
    }();
    if (!salt) { std::fprintf(stderr, "cannot read /dev/urandom\n"); return 1; }
    if (!writePrivate(path, dashboard::passwordFile(password, *salt))) return 1;
    std::printf("password set in %s\n", path.c_str());
    return 0;
}

void setPriority(int priority) {
#ifndef __QNX__
    (void)priority;  // Linux's normal scheduling has no priorities to set
    return;
#endif
    int policy;
    sched_param param;
    pthread_getschedparam(pthread_self(), &policy, &param);
    param.sched_priority = priority;
    if (pthread_setschedparam(pthread_self(), policy, &param) != 0) logMsg("cannot set priority %d", priority);
}

// Reads one request within 5 s; "" if none came.
std::string readRequest(int fd) {
    std::string data;
    char buf[4096];
    for (;;) {
        const long need = dashboard::requestLength(data);
        if (need > 0) return data.substr(0, static_cast<std::size_t>(need));
        if (need < 0) return data;  // parseRequest refuses it
        const ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) return n == 0 && !data.empty() ? data : "";
        data.append(buf, static_cast<std::size_t>(n));
    }
}

void sendAll(int fd, const std::string& data) {
    std::size_t at = 0;
    while (at < data.size()) {
        const ssize_t n = send(fd, data.data() + at, data.size() - at, 0);
        if (n <= 0) { if (n < 0 && errno == EINTR) continue; return; }
        at += static_cast<std::size_t>(n);
    }
}

int usage() {
    std::fprintf(stderr, "usage: gait-dashboard [--port 8080] [--gait /dev/gait] [--password FILE]\n       gait-dashboard --set-password FILE\n       gait-dashboard --no-password FILE\n");
    return 2;
}

int run(int argc, char** argv) {
    int port = 8080;
    std::string gait = "/dev/gait", passwordPath = "/data/gait/dashboard.pass";
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--port" && more) port = std::atoi(argv[++i]);
        else if (a == "--gait" && more) gait = argv[++i];
        else if (a == "--password" && more) passwordPath = argv[++i];
        else if (a == "--set-password" && more) return setPassword(argv[++i]);
        else if (a == "--no-password" && more) return setNoPassword(argv[++i]);
        else return usage();
    }
    if (port < 1 || port > 65535 || gait.empty() || gait[0] != '/') return usage();

    struct sigaction sa {};
    sa.sa_handler = onSignal;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
    setPriority(9);

    dashboard::Gait backend;
    backend.read = [gait](const std::string& name) { return readFile(gait + "/" + name); };
    backend.command = [gait](const std::string& line) { return ctlCommand(gait, line); };
    dashboard::Handler handler(backend, dashboard::Assets{web_assets::kIndexHtml, web_assets::kAppJs}, [passwordPath] { return readFile(passwordPath); });

    const int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) { logMsg("socket: %s", std::strerror(errno)); return 1; }
    const int one = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<std::uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(server, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(server, 16) != 0) {
        logMsg("cannot listen on port %d: %s", port, std::strerror(errno));
        return 1;
    }
    const std::optional<std::string> file = readFile(passwordPath);
    logMsg("gait-dashboard started: port %d, %s, password file %s%s", port, gait.c_str(), passwordPath.c_str(),
           !file ? " (not chosen yet: every page says how)" : dashboard::passwordOff(*file) ? " (no password chosen: open at the IP address)" : "");

    while (!g_stop) {
        pollfd p{server, POLLIN, 0};
        const int ready = poll(&p, 1, 1000);
        if (ready <= 0) continue;
        sockaddr_in peer {};
        socklen_t len = sizeof peer;
        const int fd = accept(server, reinterpret_cast<sockaddr*>(&peer), &len);
        if (fd < 0) continue;
        timeval timeout{5, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
        char who[INET_ADDRSTRLEN] = "?";
        inet_ntop(AF_INET, &peer.sin_addr, who, sizeof who);
        const std::string data = readRequest(fd);
        if (!data.empty()) {
            const std::optional<dashboard::Request> request = dashboard::parseRequest(data);
            dashboard::Response response;
            if (request) {
                response = handler.handle(*request);
            } else {
                response.status = 400;
                response.body = "bad request\n";
            }
            sendAll(fd, dashboard::formatResponse(response));
            if (!request) logMsg("%s: bad request (%zu bytes): 400", who, data.size());
            else if (response.status != 200 || request->method == "POST") logMsg("%s: %s: %d", who, handler.lastAction().c_str(), response.status);
            // A wrong password costs a second: one thread, so guessing is slow for everybody.
            if (request && handler.lastLoginFailed()) sleep(1);
        }
        close(fd);
    }
    close(server);
    logMsg("gait-dashboard stopped%s", g_stop ? " by a signal" : "");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        logMsg("gait-dashboard: %s", e.what());
        return 1;
    }
}
