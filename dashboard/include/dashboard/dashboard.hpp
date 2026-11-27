// The dashboard's logic without the sockets: HTTP requests in, responses out. gait-dashboard
// (apps/dashboard/) serves it from QNX; what it shows and changes goes through /dev/gait
// (gait-resmgr), never the people directory itself.
//
// "Order to Nov 28", item 2 of PLAN.md: naming, merge, ignore and remove (part 1), height (part 2a),
// the walking-speed trend (part 2b).
//   GET  /                  the page (index.html), then /app.js
//   GET  /api/status        /dev/gait/status as it is (no names)
//   GET  /api/people        /dev/gait/people as it is (JSON, with names)
//   GET  /api/trend/ID      /dev/gait/ID.trend as it is (JSON, ids and numbers); 404 if not scored
//   GET  /picture/ID.bmp    /dev/gait/ID.ppm turned into a BMP, which every browser shows
//   POST /api/command       verb=name|height|ignore|unignore|merge|remove, id=ID, arg=NAME,
//                           METRES (digits and one dot; 0 clears) or INTO;
//                           written to /dev/gait/ctl as one line. Answer: {"ok":true} or
//                           {"error":"why"} (gait-resmgr's reason).
// Every request needs the password (HTTP Basic; the user name is not checked), unless the user
// chose to have none: then the password file says so ("GAITPASS none"), and only requests whose
// Host is an IP address (or localhost) are served, so that another site cannot point its own name
// at the dashboard (DNS rebinding) and read it. With no password file at all, every request gets a
// page saying how to choose; a lost file never opens the dashboard. A POST also needs the header
// "X-Gait-Dashboard: 1", which another web site's page cannot send without asking first (CORS),
// so it cannot make the browser change names behind the user's back.
// Nothing here logs a name, a height or a password. Portable, tested on the host.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace dashboard {

// ---- HTTP ------------------------------------------------------------------------------------

struct Request {
    std::string method, path, query;            // path without the query; query without the '?'
    std::map<std::string, std::string> headers;  // names in lower case
    std::string body;
    std::string header(const std::string& lowerName) const;
};

struct Response {
    int status = 200;
    std::string contentType = "text/plain; charset=utf-8";
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;  // added to the standard ones
};

constexpr std::size_t kMaxHead = 8192, kMaxBody = 4096;

// How many bytes the request at the start of `data` takes: 0 if more are needed, -1 if it is not
// a request this server takes (too long, bad Content-Length, chunked).
long requestLength(const std::string& data);
// Parses one whole request (requestLength() bytes). None if it is malformed.
std::optional<Request> parseRequest(const std::string& data);
// Status line, headers (Content-Length, Connection: close, no caching, the security headers) and body.
std::string formatResponse(const Response& r);

// application/x-www-form-urlencoded; none if an escape is broken.
std::optional<std::map<std::string, std::string>> parseForm(const std::string& body);

// ---- passwords -------------------------------------------------------------------------------

std::array<std::uint8_t, 32> sha256(const std::string& data);
std::string hex(const std::uint8_t* data, std::size_t n);
std::optional<std::string> base64Decode(const std::string& text);

// The password file: "GAITPASS 1", the salt and the hash (SHA-256 applied kRounds times over
// salt and password), so that the file does not hold the password. The salt comes from the caller
// (gait-dashboard reads it from /dev/urandom).
constexpr int kRounds = 20000;
std::string passwordFile(const std::string& password, const std::string& salt);
// The file for "no password": the user chose to have none.
std::string noPasswordFile();
bool passwordOff(const std::string& fileText);
// Whether a Host header is an IP address (v4, or v6 in brackets) or localhost, with or without a port.
bool hostIsAddress(const std::string& host);
// Whether `password` is the one in `fileText`; false for a damaged file or "no password".
bool passwordMatches(const std::string& fileText, const std::string& password);
// The password from an "Authorization: Basic ..." value; none if it is not one.
std::optional<std::string> basicPassword(const std::string& authorization);

// ---- pictures --------------------------------------------------------------------------------

// A PPM (P6, maxval 255) as a 24-bit BMP. None if it is not such a PPM.
std::optional<std::string> ppmToBmp(const std::string& ppm);

// ---- the handler -----------------------------------------------------------------------------

// What the dashboard needs from /dev/gait. read(): a file's text, none if it is not there.
// command(): "" if done, else why not (gait-resmgr's reason, or that it is not running).
struct Gait {
    std::function<std::optional<std::string>(const std::string& name)> read;
    std::function<std::string(const std::string& line)> command;
};

// The embedded page and script (made from apps/dashboard/web/ by the build).
struct Assets {
    std::string indexHtml, appJs;
};

class Handler {
public:
    // passwordText: the password file's text, none if there is none (then nothing is served).
    Handler(Gait gait, Assets assets, std::function<std::optional<std::string>()> passwordText);

    Response handle(const Request& request);

    // For the log: what the last request did, with no name or password ("name p3", "login refused").
    const std::string& lastAction() const { return lastAction_; }
    bool lastLoginFailed() const { return lastLoginFailed_; }

private:
    Response route(const Request& request);
    Response api(const Request& request);
    Response command(const Request& request);

    Gait gait_;
    Assets assets_;
    std::function<std::optional<std::string>()> passwordText_;
    std::string cachedFile_, cachedAuthorization_;  // the last Authorization accepted, and for which file
    std::string lastAction_;
    bool lastLoginFailed_ = false;
};

// "p" and digits, as gait-resmgr gives them.
bool isPersonId(const std::string& id);

}  // namespace dashboard
