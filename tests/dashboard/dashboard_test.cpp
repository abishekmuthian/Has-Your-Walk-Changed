// dashboard_tests: unit tests of dashboard/ (requests, password, pictures, the handler).
#include "dashboard/dashboard.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "check.hpp"

using namespace dashboard;

namespace {

std::string sha(const std::string& s) {
    const auto h = sha256(s);
    return hex(h.data(), h.size());
}

std::string get(const std::string& path, const std::string& authorization = "", const std::string& host = "x") {
    std::string r = "GET " + path + " HTTP/1.1\r\nHost: " + host + "\r\n";
    if (!authorization.empty()) r += "Authorization: " + authorization + "\r\n";
    return r + "\r\n";
}

std::string post(const std::string& body, const std::string& authorization, bool header = true, const std::string& type = "application/x-www-form-urlencoded",
                 const std::string& host = "x") {
    std::string r = "POST /api/command HTTP/1.1\r\nHost: " + host + "\r\nAuthorization: " + authorization + "\r\nContent-Type: " + type + "\r\n";
    if (header) r += "X-Gait-Dashboard: 1\r\n";
    return r + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

// "user:secret password" and "user:wrong"
const std::string kGood = "Basic dXNlcjpzZWNyZXQgcGFzc3dvcmQ=", kWrong = "Basic dXNlcjp3cm9uZw==";

struct Fake {
    std::map<std::string, std::string> files;
    std::vector<std::string> commands;
    std::string refuse;  // the next command's error
    std::optional<std::string> password = passwordFile("secret password", "0123456789abcdef");
    bool up = true;

    Handler handler() {
        Gait g;
        g.read = [this](const std::string& name) -> std::optional<std::string> {
            if (!up) return std::nullopt;
            const auto it = files.find(name);
            if (it == files.end()) return std::nullopt;
            return it->second;
        };
        g.command = [this](const std::string& line) {
            commands.push_back(line);
            std::string e = refuse;
            refuse.clear();
            return e;
        };
        return Handler(g, Assets{"<html>page</html>", "app();"}, [this] { return password; });
    }
};

Response run(Handler& h, const std::string& raw) {
    const auto r = parseRequest(raw);
    CHECK(r.has_value());
    return r ? h.handle(*r) : Response{};
}

const std::string kPpm = std::string("P6\n2 2\n255\n") + std::string("\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c", 12);

}  // namespace

TEST(sha256_known_vectors) {
    CHECK(sha("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(sha(std::string(1000000, 'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(base64_and_basic_auth) {
    CHECK(*base64Decode("dXNlcjpwYXNz") == "user:pass");
    CHECK(*base64Decode("YQ==") == "a" && *base64Decode("YWI=") == "ab" && *base64Decode("") == "");
    CHECK(!base64Decode("YQ=") && !base64Decode("Y*==") && !base64Decode("YQ==YQ=="));
    CHECK(*basicPassword(kGood) == "secret password");
    CHECK(*basicPassword("basic dXNlcjpwYXNz") == "pass");
    CHECK(*basicPassword("Basic OmE6Yg==") == "a:b");  // ":a:b": empty user, password with a colon
    CHECK(!basicPassword("Bearer dXNlcjpwYXNz") && !basicPassword("Basic dXNlcg==") && !basicPassword("Basic"));
}

TEST(password_file_holds_no_password_and_checks_it) {
    const std::string f = passwordFile("secret password", "0123456789abcdef");
    CHECK(f.rfind("GAITPASS 1\nsalt 30313233", 0) == 0);
    CHECK(f.find("secret") == std::string::npos);
    CHECK(passwordMatches(f, "secret password"));
    CHECK(!passwordMatches(f, "secret passwor") && !passwordMatches(f, "") && !passwordMatches(f, "secret password "));
    CHECK(passwordFile("secret password", "fedcba9876543210") != f);  // another salt, another hash
    CHECK(!passwordMatches("", "secret password") && !passwordMatches("GAITPASS 2" + f.substr(10), "secret password"));
    CHECK(!passwordMatches(f + "extra\n", "secret password") && !passwordMatches(f.substr(0, f.size() - 5), "secret password"));
}

TEST(request_length_and_parsing) {
    CHECK(requestLength("GET / HTTP/1.1\r\nHost: x\r\n") == 0);
    const std::string g = get("/api/people?x=1");
    CHECK(requestLength(g) == static_cast<long>(g.size()));
    CHECK(requestLength(g + "next") == static_cast<long>(g.size()));
    const auto r = parseRequest(g);
    CHECK(r && r->method == "GET" && r->path == "/api/people" && r->query == "x=1" && r->header("host") == "x");
    const std::string p = post("verb=name", "Basic x");
    CHECK(requestLength(p.substr(0, p.size() - 1)) == 0);
    const auto q = parseRequest(p);
    CHECK(q && q->method == "POST" && q->body == "verb=name" && q->header("x-gait-dashboard") == "1");
    CHECK(requestLength("POST / HTTP/1.1\r\nContent-Length: 4097\r\n\r\n") == -1);
    CHECK(requestLength("POST / HTTP/1.1\r\nContent-Length: -1\r\n\r\n") == -1);
    CHECK(requestLength("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n") == -1);
    CHECK(requestLength(std::string(9000, 'a')) == -1);
    CHECK(!parseRequest("GET / HTTP/2\r\n\r\n") && !parseRequest("GET x HTTP/1.1\r\n\r\n") && !parseRequest("GET / HTTP/1.1 extra\r\n\r\n"));
    CHECK(!parseRequest("GET / HTTP/1.1\r\nno colon\r\n\r\n"));
}

TEST(response_has_the_privacy_headers) {
    Response r;
    r.body = "hello";
    r.headers.emplace_back("X-Test", "1");
    const std::string t = formatResponse(r);
    CHECK(t.rfind("HTTP/1.1 200 OK\r\n", 0) == 0);
    CHECK(t.find("Content-Length: 5\r\n") != std::string::npos && t.find("Cache-Control: no-store\r\n") != std::string::npos);
    CHECK(t.find("X-Frame-Options: DENY\r\n") != std::string::npos && t.find("Content-Security-Policy: default-src 'self'") != std::string::npos);
    CHECK(t.find("X-Test: 1\r\n") != std::string::npos);
    CHECK(t.size() > 9 && t.compare(t.size() - 9, 9, "\r\n\r\nhello") == 0);
}

TEST(form_decoding) {
    const auto f = parseForm("verb=name&id=p3&arg=Ann+Marie%20%C3%A9%26x%3D");
    CHECK(f && f->at("verb") == "name" && f->at("id") == "p3" && f->at("arg") == "Ann Marie \xc3\xa9&x=");
    CHECK(parseForm("") && parseForm("")->empty());
    CHECK(parseForm("a=&b")->at("a").empty() && parseForm("a=&b")->at("b").empty());
    CHECK(!parseForm("a=%4") && !parseForm("a=%zz"));
}

TEST(ppm_becomes_a_bmp) {
    const auto b = ppmToBmp(kPpm);
    CHECK(b.has_value());
    if (!b) return;
    // 2 x 2, rows padded from 6 to 8 bytes: 54 + 16
    CHECK(b->size() == 70 && b->compare(0, 2, "BM") == 0);
    const auto u32 = [&](int at) { return static_cast<unsigned>(static_cast<unsigned char>((*b)[at])) | static_cast<unsigned>(static_cast<unsigned char>((*b)[at + 1])) << 8 |
                                          static_cast<unsigned>(static_cast<unsigned char>((*b)[at + 2])) << 16 | static_cast<unsigned>(static_cast<unsigned char>((*b)[at + 3])) << 24; };
    CHECK(u32(2) == 70 && u32(10) == 54 && u32(14) == 40 && u32(18) == 2 && u32(22) == 2 && u32(34) == 16);
    CHECK((*b)[28] == 24);
    // bottom row first, blue-green-red
    CHECK(b->substr(54, 8) == std::string("\x09\x08\x07\x0c\x0b\x0a\0\0", 8));
    CHECK(b->substr(62, 8) == std::string("\x03\x02\x01\x06\x05\x04\0\0", 8));
    CHECK(ppmToBmp("P6 # a comment\n2 2 255\n" + kPpm.substr(11)).has_value());
    CHECK(!ppmToBmp("P5\n2 2\n255\n" + kPpm.substr(11)) && !ppmToBmp(kPpm.substr(0, kPpm.size() - 1)) && !ppmToBmp(kPpm + "x"));
    CHECK(!ppmToBmp("P6\n2 2\n65535\n" + kPpm.substr(11)) && !ppmToBmp("P6\n0 2\n255\n") && !ppmToBmp(""));
}

TEST(nothing_without_the_password) {
    Fake fake;
    fake.files["people"] = "[]\n";
    Handler h = fake.handler();
    for (const char* path : {"/", "/app.js", "/api/people", "/api/status", "/api/trend/p1", "/picture/p1.bmp", "/nothing"}) {
        const Response r = run(h, get(path));
        CHECK(r.status == 401 && r.body.find('[') == std::string::npos);
        CHECK(!r.headers.empty() && r.headers[0].first == "WWW-Authenticate");
        CHECK(!h.lastLoginFailed());
    }
    const Response wrong = run(h, get("/api/people", kWrong));
    CHECK(wrong.status == 401 && h.lastLoginFailed() && h.lastAction().find("wrong password") != std::string::npos);
    CHECK(run(h, post("verb=remove&id=p1", kWrong)).status == 401 && fake.commands.empty());
    CHECK(run(h, get("/api/people", "Basic !!!")).status == 401);
    fake.password.reset();
    const Response none = run(h, get("/api/people", kGood));
    CHECK(none.status == 503 && none.body.find("qnx_set_dashboard_password.sh --none") != std::string::npos);
}

TEST(pages_and_files_with_the_password) {
    Fake fake;
    fake.files["people"] = "[{\"id\":\"p1\"}]\n";
    fake.files["status"] = "people on\n";
    fake.files["p1.ppm"] = kPpm;
    fake.files["p2.ppm"] = "P6\nbroken";
    Handler h = fake.handler();
    Response r = run(h, get("/", kGood));
    CHECK(r.status == 200 && r.body == "<html>page</html>" && r.contentType.rfind("text/html", 0) == 0);
    r = run(h, get("/app.js", kGood));
    CHECK(r.status == 200 && r.body == "app();" && r.contentType.rfind("text/javascript", 0) == 0);
    r = run(h, get("/api/people", kGood));
    CHECK(r.status == 200 && r.body == fake.files["people"] && r.contentType == "application/json");
    r = run(h, get("/api/status", kGood));
    CHECK(r.status == 200 && r.body == "people on\n");
    r = run(h, get("/picture/p1.bmp?n=4", kGood));
    CHECK(r.status == 200 && r.contentType == "image/bmp" && r.body == *ppmToBmp(kPpm));
    CHECK(run(h, get("/picture/p2.bmp", kGood)).status == 500);
    CHECK(run(h, get("/picture/p9.bmp", kGood)).status == 404);
    for (const char* path : {"/picture/../people.bmp", "/picture/people.bmp", "/picture/p1.ppm", "/picture/.bmp", "/api/ctl", "/api/p1", "/api/people/x"})
        CHECK(run(h, get(path, kGood)).status == 404);
    fake.files["p1.trend"] = "{\"id\":\"p1\",\"cells\":[]}\n";
    r = run(h, get("/api/trend/p1", kGood));
    CHECK(r.status == 200 && r.body == fake.files["p1.trend"] && r.contentType == "application/json");
    CHECK(run(h, get("/api/trend/p2", kGood)).status == 404);  // not scored
    for (const char* path : {"/api/trend/", "/api/trend/status", "/api/trend/p1.trend", "/api/trend/../p1", "/api/trend/p1/x"})
        CHECK(run(h, get(path, kGood)).status == 404);
    CHECK(run(h, "DELETE / HTTP/1.1\r\nAuthorization: " + kGood + "\r\n\r\n").status == 405);
    fake.up = false;
    CHECK(run(h, get("/api/people", kGood)).status == 503);
    CHECK(run(h, get("/api/trend/p1", kGood)).status == 503);
    CHECK(fake.commands.empty());
}

TEST(a_new_password_counts_at_once) {
    Fake fake;
    fake.files["status"] = "x\n";
    Handler h = fake.handler();
    CHECK(run(h, get("/api/status", kGood)).status == 200);
    CHECK(run(h, get("/api/status", kGood)).status == 200);  // from the cache
    fake.password = passwordFile("another password", "0123456789abcdef");
    CHECK(run(h, get("/api/status", kGood)).status == 401);
    CHECK(run(h, get("/api/status", "Basic OmFub3RoZXIgcGFzc3dvcmQ=")).status == 200);
}

TEST(commands_become_one_ctl_line) {
    Fake fake;
    Handler h = fake.handler();
    Response r = run(h, post("verb=name&id=p3&arg=Ann+Marie", kGood));
    CHECK(r.status == 200 && r.body == "{\"ok\":true}\n");
    CHECK(h.lastAction() == "name p3 done");  // no name in the log
    CHECK(run(h, post("verb=name&id=p3&arg=", kGood)).status == 200);
    CHECK(run(h, post("verb=ignore&id=p3", kGood)).status == 200);
    CHECK(run(h, post("verb=unignore&id=p3&arg=ignored", kGood)).status == 200);
    CHECK(run(h, post("verb=merge&id=p8&arg=p6", kGood)).status == 200 && h.lastAction() == "merge p8 p6 done");
    CHECK(run(h, post("verb=remove&id=p12", kGood)).status == 200);
    CHECK((fake.commands == std::vector<std::string>{"name p3 Ann Marie\n", "name p3 \n", "ignore p3\n", "unignore p3\n", "merge p8 p6\n", "remove p12\n"}));
}

TEST(bad_commands_never_reach_ctl) {
    Fake fake;
    Handler h = fake.handler();
    CHECK(run(h, post("verb=remove&id=p1", kGood, false)).status == 403);                 // no X-Gait-Dashboard
    CHECK(run(h, post("verb=remove&id=p1", kGood, true, "text/plain")).status == 415);   // not a form
    CHECK(run(h, post("verb=remove&id=p1%zz", kGood)).status == 400);
    CHECK(run(h, post("verb=remove&id=", kGood)).status == 400);
    CHECK(run(h, post("verb=remove&id=p1+p2", kGood)).status == 400);
    CHECK(run(h, post("verb=remove&id=x1", kGood)).status == 400);
    CHECK(run(h, post("verb=name&id=p1&arg=Ann%0Aremove+p2", kGood)).status == 400);    // would be a second command
    CHECK(run(h, post("verb=merge&id=p1&arg=p2+p3", kGood)).status == 400);
    CHECK(run(h, post("verb=merge&id=p1", kGood)).status == 400);
    for (const char* bad : {"1.6.5", "-1", "%2B1", "1e0", "1.65+x", "1.65%0A", "1.6555", "123456", ".5", "1.", "0x1", "", "+inf", "nan"})
        CHECK(run(h, post(std::string("verb=height&id=p1&arg=") + bad, kGood)).status == 400);
    CHECK(run(h, post("verb=status&id=p1", kGood)).status == 400);
    CHECK(run(h, "POST /api/people HTTP/1.1\r\nAuthorization: " + kGood + "\r\nX-Gait-Dashboard: 1\r\nContent-Length: 0\r\n\r\n").status == 404);
    CHECK(fake.commands.empty());
}

TEST(heights_become_one_ctl_line_and_stay_out_of_the_log) {
    Fake fake;
    Handler h = fake.handler();
    CHECK(run(h, post("verb=height&id=p3&arg=1.65", kGood)).status == 200);
    CHECK(h.lastAction() == "height p3 done");
    CHECK(run(h, post("verb=height&id=p3&arg=0", kGood)).status == 200);
    CHECK(run(h, post("verb=height&id=p3&arg=2", kGood)).status == 200);
    fake.refuse = "height must be 0.5 to 2.5 m, or 0 (was 9.5)";
    const Response r = run(h, post("verb=height&id=p3&arg=9.5", kGood));
    CHECK(r.status == 400 && r.body.find("0.5 to 2.5") != std::string::npos);
    CHECK(h.lastAction() == "height p3 refused");  // no number in the log
    CHECK((fake.commands == std::vector<std::string>{"height p3 1.65\n", "height p3 0\n", "height p3 2\n", "height p3 9.5\n"}));
}

TEST(a_refused_command_gives_gait_resmgr_s_reason) {
    Fake fake;
    Handler h = fake.handler();
    fake.refuse = "same person: \"p3\"";
    const Response r = run(h, post("verb=merge&id=p3&arg=p3", kGood));
    CHECK(r.status == 400 && r.body == "{\"error\":\"same person: \\\"p3\\\"\"}\n");
    CHECK(h.lastAction() == "merge p3 p3 refused: same person: \"p3\"");
    fake.refuse = "name too long";
    CHECK(run(h, post("verb=name&id=p3&arg=Somebody", kGood)).status == 400);
    CHECK(h.lastAction() == "name p3 refused");
}

TEST(no_password_when_chosen_but_only_at_an_address) {
    Fake fake;
    fake.files["people"] = "[]\n";
    fake.password = noPasswordFile();
    Handler h = fake.handler();
    const char* addresses[] = {"192.168.124.189:8080", "192.168.124.189", "localhost:8080", "127.0.0.1", "[::1]:8080", "[fe80::1]"};
    for (const char* host : addresses) CHECK(run(h, get("/api/people", "", host)).status == 200);
    CHECK(run(h, get("/api/people", kWrong, "10.0.0.1:8080")).status == 200);  // a stray password does no harm
    const char* names[] = {"x", "evil.example:8080", "192.168.124.189.evil.example", "", "1.2.3", "1.2.3.4.5", "256.1.1.1", "1.2.3.4:0", "1.2.3.4:99999", "[::1]x"};
    for (const char* host : names) CHECK(run(h, get("/api/people", "", host)).status == 403);
    // commands: still only with the header
    CHECK(run(h, post("verb=ignore&id=p1", "", false, "application/x-www-form-urlencoded", "192.168.124.189:8080")).status == 403);
    CHECK(run(h, post("verb=ignore&id=p1", "", true, "application/x-www-form-urlencoded", "evil.example")).status == 403);
    CHECK(fake.commands.empty());
    CHECK(run(h, post("verb=ignore&id=p1", "", true, "application/x-www-form-urlencoded", "192.168.124.189:8080")).status == 200);
    CHECK((fake.commands == std::vector<std::string>{"ignore p1\n"}));
    // the password back on: asked for again
    fake.password = passwordFile("secret password", "0123456789abcdef");
    CHECK(run(h, get("/api/people", "", "192.168.124.189")).status == 401);
    CHECK(!passwordMatches(noPasswordFile(), "") && !passwordMatches(noPasswordFile(), "none"));
    CHECK(!passwordOff(noPasswordFile() + "x") && !passwordOff(""));
}

TEST(person_ids) {
    CHECK(isPersonId("p1") && isPersonId("p123"));
    CHECK(!isPersonId("p") && !isPersonId("P1") && !isPersonId("p1a") && !isPersonId("p-1") && !isPersonId("") && !isPersonId("p123456789012") && isPersonId("p12345678901"));
}

int main() { return check::runAll(); }
