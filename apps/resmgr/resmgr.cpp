// gait-resmgr: the /dev/gait resource manager. Step 11 of PLAN.md.
//
// The only process that writes the people directory (people.txt, the face pictures,
// crossings.txt). gait-analyse hands it each segment's face signature and passing crossings
// with devctl(); the dashboard (and anybody with a shell) reads and names through files:
//
//   /dev/gait/status   0444  one line: people on or off, how many, crossings, settled until; no names
//   /dev/gait/people   0400  JSON: id, name, height, ignored, confirmed, picture, segments, first and last seen
//   /dev/gait/scores   0400  JSON, the format of tests/score_report
//   /dev/gait/p3, ...  0400  one scored person's score
//   /dev/gait/p3.trend 0400  the same person's walking speed over time, for the dashboard's chart:
//                            per cell the baseline and recent speed and one point per bout
//   /dev/gait/p3.ppm   0400  a person's face picture as stored (PPM, P6), for anybody with one,
//                            confirmed or not, so that the dashboard can show whom it names
//   /dev/gait/ctl      0600  write one command: name ID TEXT | height ID METRES | ignore ID |
//                            unignore ID | merge FROM INTO | remove ID. A refused command fails
//                            with EINVAL; read the same descriptor for "ok" or "error: why".
//                            devctl(DCMD_GAIT_SEGMENT): a segment from gait-analyse (gait_resmgr.hpp)
//
// A file's text is made when it is opened, so a reader sees one version. select() or ionotify()
// for input on an open file wakes when people or scores have changed since it was opened.
// "Settled until" for the scores comes from --segments (people/service.hpp).
//
// One thread: requests are handled in turn, so the files are never written by two at once. A
// client's priority carries over to this thread while it handles the client's message (QNX
// message passing), so a request from gait-analyse runs at gait-analyse's priority.
//
// Usage: gait-resmgr [--path /dev/gait] [--people DIR] [--segments DIR] [--match S] [--group GID]
//   --people DIR    the people directory (default /data/gait/people)
//   --segments DIR  gait-capture's segments, for "settled until" (default /data/gait/segments)
//   --match S       similarity needed to be a known person (default 0.40)
//   --group GID     the files under the path belong to this program's user and group GID, and the
//                   group gets the owner's rights (ctl 0660, people 0440, ...): for clients that run
//                   as non-root users of that group. Default: owner root, no group rights.
// Needs root (or the PROCMGR_AID_PATHSPACE ability) to attach the path. SIGTERM or SIGINT ends it.
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
// iofunc.h first: it makes RESMGR_OCB_T and RESMGR_HANDLE_T the iofunc types.
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gait_resmgr.hpp"
#include "people/service.hpp"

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

std::int64_t nowMs() {
    timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return static_cast<std::int64_t>(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

enum class Kind { Dir, Status, People, Scores, Person, Trend, Picture, Ctl };

struct Entry {
    Kind kind;
    std::string id;  // Person, Trend and Picture only
    iofunc_attr_t attr;
};

struct Open {
    Entry* entry = nullptr;
    std::string text;   // what read() returns
    long version = 0;   // of the service when it was opened
};

std::unique_ptr<people::Service> g_service;
iofunc_attr_t g_dirAttr;
Entry g_status{Kind::Status, "", {}}, g_people{Kind::People, "", {}}, g_scores{Kind::Scores, "", {}}, g_ctl{Kind::Ctl, "", {}};
std::map<std::string, Entry> g_persons;           // by file name; made when first opened; addresses stay put
std::unordered_map<iofunc_ocb_t*, Open> g_opens;  // one thread, so no lock
iofunc_notify_t g_notify[3];
resmgr_io_funcs_t g_io;

// --group: the files' group, which gets the owner's rights (for clients running as non-root
// users of that group). Without it, as before: owner root (the usual user), no group rights.
bool g_haveGroup = false;
gid_t g_group = 0;

void initAttr(iofunc_attr_t& a, mode_t mode) {
    if (g_haveGroup) mode |= (mode & 0700) >> 3;
    iofunc_attr_init(&a, mode, &g_dirAttr, nullptr);
    a.uid = getuid();
    a.gid = g_group;
    a.nlink = 1;  // iofunc_open refuses an attribute with no links (ENOENT), as for an unlinked file
}

Entry* entryFor(const std::string& name) {
    if (name == "status") return &g_status;
    if (name == "people") return &g_people;
    if (name == "scores") return &g_scores;
    if (name == "ctl") return &g_ctl;
    const auto endsWith = [&name](const std::string& suffix) {
        return name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    const Kind kind = endsWith(".ppm") ? Kind::Picture : endsWith(".trend") ? Kind::Trend : Kind::Person;
    const std::string id = kind == Kind::Person ? name : name.substr(0, name.rfind('.'));
    const std::vector<std::string> ids = kind == Kind::Picture ? g_service->pictureIds() : g_service->scoredIds();
    if (std::find(ids.begin(), ids.end(), id) == ids.end()) return nullptr;
    auto it = g_persons.find(name);
    if (it == g_persons.end()) {
        it = g_persons.emplace(name, Entry{kind, id, {}}).first;
        initAttr(it->second.attr, S_IFREG | 0400);
    }
    return &it->second;
}

std::string textOf(const Entry& e) {
    const std::int64_t now = nowMs();
    switch (e.kind) {
        case Kind::Status: return g_service->status(now);
        case Kind::People: return g_service->peopleJson();
        case Kind::Scores: return g_service->scoresJson(now);
        case Kind::Person: {
            const std::optional<std::string> t = g_service->personJson(e.id, now);
            return t ? *t : std::string("{}\n");
        }
        case Kind::Trend: {
            const std::optional<std::string> t = g_service->trendJson(e.id, now);
            return t ? *t : std::string("{}\n");
        }
        case Kind::Picture: {
            const std::optional<std::string> t = g_service->picture(e.id);
            if (!t) throw std::runtime_error("no picture of " + e.id);
            return *t;
        }
        default: return "";
    }
}

void changed() { iofunc_notify_trigger(g_notify, 1, IOFUNC_NOTIFY_INPUT); }

// ---- handlers --------------------------------------------------------------------------------

int ioOpen(resmgr_context_t* ctp, io_open_t* msg, RESMGR_HANDLE_T*, void*) {
    const std::string path = msg->connect.path;
    Entry* entry = nullptr;
    iofunc_attr_t* attr = &g_dirAttr;
    if (!path.empty()) {
        if (path.find('/') != std::string::npos || !(entry = entryFor(path))) return ENOENT;
        attr = &entry->attr;
    }
    int status = iofunc_open(ctp, msg, attr, nullptr, nullptr);
    if (status != EOK) return status;
    iofunc_ocb_t* ocb = iofunc_ocb_calloc(ctp, attr);
    if (!ocb) return ENOMEM;
    Open o;
    o.entry = entry;
    o.version = g_service->version();
    try {
        // A file's text is made only for reading; a stat() does not open for reading.
        if (entry && entry->kind != Kind::Ctl && (msg->connect.ioflag & _IO_FLAG_RD)) o.text = textOf(*entry);
    } catch (const std::exception& e) {
        logMsg("cannot make %s: %s", path.c_str(), e.what());
        iofunc_ocb_free(ocb);
        return EIO;
    }
    attr->nbytes = o.text.size();
    if ((status = iofunc_ocb_attach(ctp, msg, ocb, attr, &g_io)) != EOK) {
        iofunc_ocb_free(ocb);
        return status;
    }
    g_opens[ocb] = std::move(o);
    return EOK;
}

int readDir(resmgr_context_t* ctp, io_read_t* msg, iofunc_ocb_t* ocb) {
    std::vector<std::string> names = {".", "..", "status", "people", "scores", "ctl"};
    for (const std::string& id : g_service->scoredIds()) {
        names.push_back(id);
        names.push_back(id + ".trend");
    }
    for (const std::string& id : g_service->pictureIds()) names.push_back(id + ".ppm");
    static std::vector<char> buf;
    buf.assign(std::min<std::size_t>(msg->i.nbytes, 65536), 0);
    std::size_t used = 0, k = static_cast<std::size_t>(ocb->offset);
    for (; k < names.size(); ++k) {
        const std::size_t reclen = (offsetof(struct dirent, d_name) + names[k].size() + 1 + 7) & ~std::size_t(7);
        if (used + reclen > buf.size()) break;
        dirent* d = reinterpret_cast<dirent*>(buf.data() + used);
        d->d_ino = k + 1;
        d->d_offset = k;
        d->d_reclen = static_cast<_Int16t>(reclen);
        d->d_namelen = static_cast<_Int16t>(names[k].size());
        std::memcpy(d->d_name, names[k].c_str(), names[k].size() + 1);
        used += reclen;
    }
    ocb->offset = k;
    _IO_SET_READ_NBYTES(ctp, used);
    if (used == 0) return _RESMGR_NPARTS(0);
    SETIOV(ctp->iov, buf.data(), used);
    return _RESMGR_NPARTS(1);
}

int ioRead(resmgr_context_t* ctp, io_read_t* msg, RESMGR_OCB_T* ocb) {
    int status = iofunc_read_verify(ctp, msg, ocb, nullptr);
    if (status != EOK) return status;
    auto it = g_opens.find(ocb);
    if (it == g_opens.end()) return EBADF;
    // QNX 8 marks reads of a directory as _IO_XTYPE_READDIR.
    const int xtype = msg->i.xtype & _IO_XTYPE_MASK;
    if (!it->second.entry) return xtype == _IO_XTYPE_NONE || xtype == _IO_XTYPE_READDIR ? readDir(ctp, msg, ocb) : ENOSYS;
    if (xtype != _IO_XTYPE_NONE) return ENOSYS;
    const std::string& text = it->second.text;
    const std::size_t at = static_cast<std::size_t>(ocb->offset);
    const std::size_t n = at < text.size() ? std::min<std::size_t>(text.size() - at, msg->i.nbytes) : 0;
    _IO_SET_READ_NBYTES(ctp, n);
    if (n == 0) return _RESMGR_NPARTS(0);
    SETIOV(ctp->iov, const_cast<char*>(text.data()) + at, n);
    ocb->offset += n;
    return _RESMGR_NPARTS(1);
}

int ioWrite(resmgr_context_t* ctp, io_write_t* msg, RESMGR_OCB_T* ocb) {
    int status = iofunc_write_verify(ctp, msg, ocb, nullptr);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    auto it = g_opens.find(ocb);
    if (it == g_opens.end()) return EBADF;
    if (!it->second.entry || it->second.entry->kind != Kind::Ctl) return EBADF;
    const std::size_t n = _IO_WRITE_GET_NBYTES(msg);
    if (n > 4096) return E2BIG;
    std::string line(n, '\0');
    if (n && resmgr_msgread(ctp, &line[0], n, sizeof msg->i) != static_cast<ssize_t>(n)) return EIO;
    const std::string verb = line.substr(0, line.find_first_of(" \n"));
    const std::string error = g_service->command(line);
    // Logged without the arguments: a name or a height is personal.
    const std::string words = line.substr(0, line.find('\n'));
    const std::size_t idEnd = words.find(' ', words.find(' ') + 1);
    const std::string head = verb == "name" || verb == "height" ? words.substr(0, idEnd) : words;
    it->second.text = error.empty() ? "ok\n" : "error: " + error + "\n";
    ocb->offset = 0;
    if (!error.empty()) {
        logMsg("command refused: %s: %s", head.c_str(), error.c_str());
        return EINVAL;
    }
    logMsg("command done: %s", head.c_str());
    changed();
    _IO_SET_WRITE_NBYTES(ctp, n);
    return _RESMGR_NPARTS(0);
}

int ioDevctl(resmgr_context_t* ctp, io_devctl_t* msg, RESMGR_OCB_T* ocb) {
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) return status;
    if (msg->i.dcmd != DCMD_GAIT_SEGMENT) return ENOSYS;
    auto it = g_opens.find(ocb);
    if (it == g_opens.end() || !it->second.entry || it->second.entry->kind != Kind::Ctl || !(ocb->ioflag & _IO_FLAG_WR)) return EPERM;
    const std::size_t n = msg->i.nbytes;
    if (n > gait_resmgr::kMaxMessage) return E2BIG;
    std::string text(n, '\0');
    if (n && resmgr_msgread(ctp, &text[0], n, sizeof msg->i) != static_cast<ssize_t>(n)) return EIO;
    text.resize(strnlen(text.data(), text.size()));
    static std::string out;
    try {
        const people::SegmentRequest request = people::decodeRequest(text);
        const people::SegmentReply reply = g_service->segment(request);
        out = people::encode(reply);
        char who[160];
        if (reply.found)
            std::snprintf(who, sizeof who, "%s%s (%.2f)", reply.sighting.id.c_str(), reply.sighting.isNew ? ", new" : "", static_cast<double>(reply.sighting.similarity));
        else
            std::snprintf(who, sizeof who, "%s", request.signature ? "nobody" : "no face");
        logMsg("%s: %s, %zu crossings stored%s%s%s%s", request.segment.c_str(), who, request.walks.size(), reply.faceError.empty() ? "" : "; face error: ",
               reply.faceError.c_str(), reply.scoreError.empty() ? "" : "; not stored: ", reply.scoreError.c_str());
    } catch (const std::exception& e) {
        logMsg("segment message refused: %s", e.what());
        return EINVAL;
    }
    changed();
    if (out.size() + 1 > n) return EOVERFLOW;  // the client's buffer is too small for the reply
    std::memset(&msg->o, 0, sizeof msg->o);
    msg->o.ret_val = 0;
    msg->o.nbytes = static_cast<_Uint32t>(out.size() + 1);
    SETIOV(ctp->iov, &msg->o, sizeof msg->o);
    SETIOV(ctp->iov + 1, const_cast<char*>(out.c_str()), out.size() + 1);
    return _RESMGR_NPARTS(2);
}

int ioNotify(resmgr_context_t* ctp, io_notify_t* msg, RESMGR_OCB_T* ocb) {
    auto it = g_opens.find(ocb);
    if (it == g_opens.end()) return EBADF;
    const int trig = it->second.version != g_service->version() ? _NOTIFY_COND_INPUT : 0;
    return iofunc_notify(ctp, msg, g_notify, trig, nullptr, nullptr);
}

int ioCloseOcb(resmgr_context_t* ctp, void* reserved, RESMGR_OCB_T* ocb) {
    iofunc_notify_remove(ctp, g_notify);
    g_opens.erase(ocb);
    return iofunc_close_ocb_default(ctp, reserved, ocb);
}

int usage() {
    std::fprintf(stderr, "usage: gait-resmgr [--path /dev/gait] [--people DIR] [--segments DIR] [--match S] [--group GID]\n");
    return 2;
}

int run(int argc, char** argv) {
    std::string path = "/dev/gait", peopleDir = "/data/gait/people", segments = "/data/gait/segments";
    people::Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--path" && more) path = argv[++i];
        else if (a == "--people" && more) peopleDir = argv[++i];
        else if (a == "--segments" && more) segments = argv[++i];
        else if (a == "--match" && more) options.match = static_cast<float>(std::atof(argv[++i]));
        else if (a == "--group" && more) {
            char* end = nullptr;
            const long g = std::strtol(argv[++i], &end, 10);
            if (!end || *end || g < 0) return usage();
            g_haveGroup = true;
            g_group = static_cast<gid_t>(g);
        } else return usage();
    }
    if (path.empty() || path[0] != '/' || !(options.match > 0 && options.match < 1)) return usage();

    struct sigaction sa {};
    sa.sa_handler = onSignal;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    g_service.reset(new people::Service(peopleDir, segments, options));

    dispatch_t* dpp = dispatch_create();
    if (!dpp) throw std::runtime_error(std::string("dispatch_create: ") + std::strerror(errno));
    resmgr_attr_t rattr;
    std::memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 2;
    rattr.msg_max_size = 4096;
    resmgr_connect_funcs_t connect;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect, _RESMGR_IO_NFUNCS, &g_io);
    connect.open = ioOpen;
    g_io.read = ioRead;
    g_io.write = ioWrite;
    g_io.devctl = ioDevctl;
    g_io.notify = ioNotify;
    g_io.close_ocb = ioCloseOcb;
    IOFUNC_NOTIFY_INIT(g_notify);

    iofunc_attr_init(&g_dirAttr, S_IFDIR | 0555, nullptr, nullptr);
    g_dirAttr.uid = getuid();
    g_dirAttr.gid = g_group;
    g_dirAttr.nlink = 2;
    initAttr(g_status.attr, S_IFREG | 0444);
    initAttr(g_people.attr, S_IFREG | 0400);
    initAttr(g_scores.attr, S_IFREG | 0400);
    initAttr(g_ctl.attr, S_IFREG | 0600);

    const int id = resmgr_attach(dpp, &rattr, path.c_str(), _FTYPE_ANY, _RESMGR_FLAG_DIR, &connect, &g_io, &g_dirAttr);
    if (id == -1) throw std::runtime_error("cannot attach " + path + ": " + std::strerror(errno));
    dispatch_context_t* ctp = dispatch_context_alloc(dpp);
    if (!ctp) throw std::runtime_error(std::string("dispatch_context_alloc: ") + std::strerror(errno));
    logMsg("gait-resmgr started: %s, people in %s, segments in %s, match limit %.2f", path.c_str(), peopleDir.c_str(), segments.c_str(),
           static_cast<double>(options.match));
    std::string status = g_service->status(nowMs());
    if (!status.empty() && status.back() == '\n') status.pop_back();
    logMsg("%s", status.c_str());

    while (!g_stop) {
        if (!dispatch_block(ctp)) {
            if (errno == EINTR) continue;
            logMsg("dispatch_block: %s", std::strerror(errno));
            break;
        }
        dispatch_handler(ctp);
    }
    resmgr_detach(dpp, id, _RESMGR_DETACH_ALL);
    logMsg("gait-resmgr stopped%s", g_stop ? " by a signal" : "");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        logMsg("gait-resmgr: %s", e.what());
        return 1;
    }
}
