#include "dashboard/dashboard.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace dashboard {

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    const std::size_t a = s.find_first_not_of(" \t");
    if (a == std::string::npos) return "";
    const std::size_t b = s.find_last_not_of(" \t");
    return s.substr(a, b - a + 1);
}

bool parseLength(const std::string& text, long& out) {
    if (text.empty() || text.size() > 9) return false;
    for (char c : text)
        if (c < '0' || c > '9') return false;
    out = std::atol(text.c_str());
    return true;
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::optional<std::string> percentDecode(const std::string& s) {
    std::string out;
    for (std::size_t k = 0; k < s.size(); ++k) {
        if (s[k] == '+') out += ' ';
        else if (s[k] == '%') {
            if (k + 2 >= s.size()) return std::nullopt;
            const int a = hexDigit(s[k + 1]), b = hexDigit(s[k + 2]);
            if (a < 0 || b < 0) return std::nullopt;
            out += static_cast<char>(a * 16 + b);
            k += 2;
        } else out += s[k];
    }
    return out;
}

std::string jsonString(const std::string& text) {
    std::string o = "\"";
    for (const char ch : text) {
        if (ch == '"' || ch == '\\') { o += '\\'; o += ch; }
        else if (static_cast<unsigned char>(ch) < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", ch);
            o += b;
        } else o += ch;
    }
    return o + "\"";
}

Response text(int status, const std::string& body) {
    Response r;
    r.status = status;
    r.body = body;
    return r;
}

Response json(int status, const std::string& body) {
    Response r;
    r.status = status;
    r.contentType = "application/json";
    r.body = body;
    return r;
}

const char* reason(int status) {
    switch (status) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 413: return "Payload Too Large";
        case 415: return "Unsupported Media Type";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default: return "Error";
    }
}

bool parsePort(const std::string& text) {
    long v;
    return text.size() <= 5 && parseLength(text, v) && v >= 1 && v <= 65535;
}

// Equal without stopping at the first difference, so the time taken says nothing about where.
bool sameText(const std::string& a, const std::string& b) {
    unsigned diff = a.size() == b.size() ? 0 : 1;
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t k = 0; k < n; ++k) diff |= static_cast<unsigned char>(a[k]) ^ static_cast<unsigned char>(b[k]);
    return diff == 0;
}

std::string hashPassword(const std::string& saltHex, const std::string& password) {
    std::array<std::uint8_t, 32> h = sha256(saltHex + ":" + password);
    for (int k = 1; k < kRounds; ++k) h = sha256(std::string(reinterpret_cast<const char*>(h.data()), h.size()) + saltHex);
    return hex(h.data(), h.size());
}

const char kNoPasswordPage[] =
    "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>Has Your Walk Changed?</title></head><body style=\"font-family:sans-serif;max-width:40em;margin:3em auto\">"
    "<h1>No password chosen</h1><p>The dashboard shows people's faces and names. Choose from the host whether it asks for a password:</p>"
    "<pre>tools/qnx_set_dashboard_password.sh          # with a password\ntools/qnx_set_dashboard_password.sh --none   # without one</pre>"
    "<p>Then reload this page.</p></body></html>\n";

}  // namespace

std::string Request::header(const std::string& name) const {
    const auto it = headers.find(name);
    return it == headers.end() ? "" : it->second;
}

// ---- HTTP ------------------------------------------------------------------------------------

long requestLength(const std::string& data) {
    const std::size_t end = data.find("\r\n\r\n");
    if (end == std::string::npos) return data.size() > kMaxHead ? -1 : 0;
    if (end + 4 > kMaxHead) return -1;
    long body = 0;
    std::istringstream in(data.substr(0, end));
    std::string line;
    std::getline(in, line);
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string name = lower(trim(line.substr(0, colon))), value = trim(line.substr(colon + 1));
        if (name == "content-length" && (!parseLength(value, body) || body > static_cast<long>(kMaxBody))) return -1;
        if (name == "transfer-encoding") return -1;
    }
    const long total = static_cast<long>(end + 4) + body;
    return static_cast<long>(data.size()) >= total ? total : 0;
}

std::optional<Request> parseRequest(const std::string& data) {
    const long total = requestLength(data);
    if (total <= 0) return std::nullopt;
    const std::size_t end = data.find("\r\n\r\n");
    Request r;
    std::istringstream in(data.substr(0, end));
    std::string line, target, version;
    if (!std::getline(in, line)) return std::nullopt;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    {
        std::istringstream first(line);
        std::string extra;
        if (!(first >> r.method >> target >> version) || (first >> extra)) return std::nullopt;
    }
    if (version != "HTTP/1.1" && version != "HTTP/1.0") return std::nullopt;
    if (target.empty() || target[0] != '/') return std::nullopt;
    const std::size_t q = target.find('?');
    r.path = target.substr(0, q);
    if (q != std::string::npos) r.query = target.substr(q + 1);
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) return std::nullopt;
        r.headers[lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
    }
    r.body = data.substr(end + 4, static_cast<std::size_t>(total) - end - 4);
    return r;
}

std::string formatResponse(const Response& r) {
    std::string o = "HTTP/1.1 " + std::to_string(r.status) + " " + reason(r.status) + "\r\n";
    o += "Content-Type: " + r.contentType + "\r\n";
    o += "Content-Length: " + std::to_string(r.body.size()) + "\r\n";
    o += "Connection: close\r\n";
    // Faces and names: never kept in a cache, never shown inside another site's page.
    o += "Cache-Control: no-store\r\n";
    o += "X-Content-Type-Options: nosniff\r\n";
    o += "X-Frame-Options: DENY\r\n";
    o += "Referrer-Policy: no-referrer\r\n";
    o += "Content-Security-Policy: default-src 'self'; style-src 'self' 'unsafe-inline'; frame-ancestors 'none'; form-action 'none'\r\n";
    for (const auto& h : r.headers) o += h.first + ": " + h.second + "\r\n";
    return o + "\r\n" + r.body;
}

std::optional<std::map<std::string, std::string>> parseForm(const std::string& body) {
    std::map<std::string, std::string> out;
    std::size_t at = 0;
    while (at <= body.size()) {
        std::size_t amp = body.find('&', at);
        if (amp == std::string::npos) amp = body.size();
        const std::string pair = body.substr(at, amp - at);
        if (!pair.empty()) {
            const std::size_t eq = pair.find('=');
            const auto key = percentDecode(pair.substr(0, eq));
            const auto value = percentDecode(eq == std::string::npos ? "" : pair.substr(eq + 1));
            if (!key || !value) return std::nullopt;
            out[*key] = *value;
        }
        at = amp + 1;
    }
    return out;
}

// ---- passwords -------------------------------------------------------------------------------

std::array<std::uint8_t, 32> sha256(const std::string& data) {
    static const std::uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74,
        0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d,
        0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e,
        0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
        0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    std::uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::string m = data;
    const std::uint64_t bits = static_cast<std::uint64_t>(data.size()) * 8;
    m += static_cast<char>(0x80);
    while (m.size() % 64 != 56) m += '\0';
    for (int s = 56; s >= 0; s -= 8) m += static_cast<char>((bits >> s) & 0xff);
    const auto rotr = [](std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    for (std::size_t block = 0; block < m.size(); block += 64) {
        std::uint32_t w[64];
        for (int t = 0; t < 16; ++t) {
            const unsigned char* p = reinterpret_cast<const unsigned char*>(m.data() + block + 4 * t);
            w[t] = (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3];
        }
        for (int t = 16; t < 64; ++t) {
            const std::uint32_t s0 = rotr(w[t - 15], 7) ^ rotr(w[t - 15], 18) ^ (w[t - 15] >> 3);
            const std::uint32_t s1 = rotr(w[t - 2], 17) ^ rotr(w[t - 2], 19) ^ (w[t - 2] >> 10);
            w[t] = w[t - 16] + s0 + w[t - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int t = 0; t < 64; ++t) {
            const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t t1 = hh + s1 + ch + k[t] + w[t];
            const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = s0 + maj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    std::array<std::uint8_t, 32> out;
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 4; ++j) out[4 * i + j] = static_cast<std::uint8_t>(h[i] >> (24 - 8 * j));
    return out;
}

std::string hex(const std::uint8_t* data, std::size_t n) {
    static const char digits[] = "0123456789abcdef";
    std::string o;
    for (std::size_t k = 0; k < n; ++k) { o += digits[data[k] >> 4]; o += digits[data[k] & 15]; }
    return o;
}

std::optional<std::string> base64Decode(const std::string& text) {
    std::string out;
    unsigned acc = 0;
    int bits = 0;
    std::size_t pad = 0;
    for (char c : text) {
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else if (c == '=') { ++pad; continue; }
        else return std::nullopt;
        if (pad) return std::nullopt;  // data after padding
        acc = (acc << 6) | static_cast<unsigned>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((acc >> bits) & 0xff);
        }
    }
    if (pad > 2 || (text.size() % 4) != 0) return std::nullopt;
    return out;
}

std::string passwordFile(const std::string& password, const std::string& salt) {
    const std::string saltHex = hex(reinterpret_cast<const std::uint8_t*>(salt.data()), salt.size());
    return "GAITPASS 1\nsalt " + saltHex + "\nhash " + hashPassword(saltHex, password) + "\n";
}

bool passwordMatches(const std::string& fileText, const std::string& password) {
    std::istringstream in(fileText);
    std::string header, version, k1, salt, k2, hash, extra;
    if (!(in >> header >> version >> k1 >> salt >> k2 >> hash) || (in >> extra)) return false;
    if (header != "GAITPASS" || version != "1" || k1 != "salt" || k2 != "hash" || salt.size() < 16 || hash.size() != 64) return false;
    return sameText(hashPassword(salt, password), hash);
}

std::string noPasswordFile() { return "GAITPASS none\n"; }

bool passwordOff(const std::string& fileText) { return fileText == noPasswordFile(); }

bool hostIsAddress(const std::string& host) {
    std::string h = host;
    if (!h.empty() && h[0] == '[') {  // [IPv6]:port
        const std::size_t close = h.find(']');
        if (close == std::string::npos || close < 3) return false;
        const std::string rest = h.substr(close + 1), inside = h.substr(1, close - 1);
        if (!rest.empty() && (rest[0] != ':' || !parsePort(rest.substr(1)))) return false;
        return std::all_of(inside.begin(), inside.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) || c == ':' || c == '.'; });
    }
    const std::size_t colon = h.find(':');
    if (colon != std::string::npos) {
        if (!parsePort(h.substr(colon + 1))) return false;
        h = h.substr(0, colon);
    }
    if (h == "localhost") return true;
    int parts = 0;
    std::size_t at = 0;
    while (true) {
        std::size_t dot = h.find('.', at);
        const std::string part = h.substr(at, dot == std::string::npos ? std::string::npos : dot - at);
        if (part.empty() || part.size() > 3 || !std::all_of(part.begin(), part.end(), [](char c) { return c >= '0' && c <= '9'; }) || std::atoi(part.c_str()) > 255) return false;
        ++parts;
        if (dot == std::string::npos) break;
        at = dot + 1;
    }
    return parts == 4;
}

std::optional<std::string> basicPassword(const std::string& authorization) {
    const std::size_t space = authorization.find(' ');
    if (space == std::string::npos || lower(authorization.substr(0, space)) != "basic") return std::nullopt;
    const auto decoded = base64Decode(trim(authorization.substr(space + 1)));
    if (!decoded) return std::nullopt;
    const std::size_t colon = decoded->find(':');
    if (colon == std::string::npos) return std::nullopt;
    return decoded->substr(colon + 1);
}

// ---- pictures --------------------------------------------------------------------------------

std::optional<std::string> ppmToBmp(const std::string& ppm) {
    // header: "P6", width, height, maxval, each after white space (comments allowed), then one white space
    std::size_t at = 0;
    const auto skip = [&]() {
        while (at < ppm.size()) {
            if (std::isspace(static_cast<unsigned char>(ppm[at]))) ++at;
            else if (ppm[at] == '#') { while (at < ppm.size() && ppm[at] != '\n') ++at; }
            else break;
        }
    };
    const auto number = [&](long& v) {
        skip();
        const std::size_t start = at;
        v = 0;
        while (at < ppm.size() && std::isdigit(static_cast<unsigned char>(ppm[at])) && at - start < 6) v = v * 10 + (ppm[at++] - '0');
        return at > start && !(at < ppm.size() && std::isdigit(static_cast<unsigned char>(ppm[at])));
    };
    if (ppm.compare(0, 2, "P6") != 0) return std::nullopt;
    at = 2;
    long w, h, maxval;
    if (!number(w) || !number(h) || !number(maxval) || w < 1 || h < 1 || w > 4096 || h > 4096 || maxval != 255) return std::nullopt;
    if (at >= ppm.size() || !std::isspace(static_cast<unsigned char>(ppm[at]))) return std::nullopt;
    ++at;
    if (ppm.size() - at != static_cast<std::size_t>(w * h * 3)) return std::nullopt;
    const std::size_t row = (static_cast<std::size_t>(w) * 3 + 3) & ~std::size_t(3);
    const std::size_t pixels = row * static_cast<std::size_t>(h), size = 54 + pixels;
    std::string out(size, '\0');
    const auto put = [&](std::size_t pos, std::uint32_t v, int bytes) {
        for (int b = 0; b < bytes; ++b) out[pos + b] = static_cast<char>((v >> (8 * b)) & 0xff);
    };
    out[0] = 'B';
    out[1] = 'M';
    put(2, static_cast<std::uint32_t>(size), 4);
    put(10, 54, 4);                                   // where the pixels start
    put(14, 40, 4);                                   // BITMAPINFOHEADER
    put(18, static_cast<std::uint32_t>(w), 4);
    put(22, static_cast<std::uint32_t>(h), 4);        // positive: rows from the bottom up
    put(26, 1, 2);                                    // planes
    put(28, 24, 2);                                   // bits per pixel
    put(34, static_cast<std::uint32_t>(pixels), 4);
    put(38, 2835, 4);                                 // 72 dpi
    put(42, 2835, 4);
    for (long y = 0; y < h; ++y) {
        const char* src = ppm.data() + at + static_cast<std::size_t>((h - 1 - y) * w * 3);
        char* dst = &out[54 + static_cast<std::size_t>(y) * row];
        for (long x = 0; x < w; ++x) {
            dst[3 * x] = src[3 * x + 2];
            dst[3 * x + 1] = src[3 * x + 1];
            dst[3 * x + 2] = src[3 * x];
        }
    }
    return out;
}

// ---- the handler -----------------------------------------------------------------------------

bool isPersonId(const std::string& id) {
    if (id.size() < 2 || id.size() > 12 || id[0] != 'p') return false;
    return std::all_of(id.begin() + 1, id.end(), [](char c) { return c >= '0' && c <= '9'; });
}

Handler::Handler(Gait gait, Assets assets, std::function<std::optional<std::string>()> passwordText)
    : gait_(std::move(gait)), assets_(std::move(assets)), passwordText_(std::move(passwordText)) {}

Response Handler::handle(const Request& request) {
    lastAction_ = request.method + " " + request.path;
    lastLoginFailed_ = false;
    // the password first, for everything
    const std::optional<std::string> file = passwordText_();
    if (!file) {
        Response r = text(503, kNoPasswordPage);
        r.contentType = "text/html; charset=utf-8";
        return r;
    }
    const std::string authorization = request.header("authorization");
    if (passwordOff(*file)) {
        // Open, so the browser's same-origin rule is all that keeps other sites out; a site that
        // points its own name at this address (DNS rebinding) would get past it. Only a Host
        // that is an address, never a name, is served.
        if (!hostIsAddress(request.header("host"))) {
            lastAction_ += ": refused, Host is a name";
            return text(403, "without a password the dashboard is only served at its IP address, e.g. http://192.168.124.189:8080/\n");
        }
        return route(request);
    }
    bool allowed = !authorization.empty() && cachedFile_ == *file && sameText(cachedAuthorization_, authorization);
    if (!allowed) {
        const std::optional<std::string> password = basicPassword(authorization);
        allowed = password && passwordMatches(*file, *password);
        if (allowed) {
            cachedFile_ = *file;
            cachedAuthorization_ = authorization;
        }
    }
    if (!allowed) {
        lastLoginFailed_ = !authorization.empty();
        lastAction_ += lastLoginFailed_ ? ": wrong password" : ": no password given";
        Response r = text(401, "password needed\n");
        r.headers.emplace_back("WWW-Authenticate", "Basic realm=\"gait dashboard\", charset=\"UTF-8\"");
        return r;
    }
    return route(request);
}

Response Handler::route(const Request& request) {

    if (request.method == "POST") {
        if (request.path != "/api/command") return text(404, "not found\n");
        return command(request);
    }
    if (request.method != "GET") {
        Response r = text(405, "only GET and POST\n");
        r.headers.emplace_back("Allow", "GET, POST");
        return r;
    }
    if (request.path == "/") {
        Response r = text(200, assets_.indexHtml);
        r.contentType = "text/html; charset=utf-8";
        return r;
    }
    if (request.path == "/app.js") {
        Response r = text(200, assets_.appJs);
        r.contentType = "text/javascript; charset=utf-8";
        return r;
    }
    return api(request);
}

Response Handler::api(const Request& request) {
    const std::string& path = request.path;
    if (path == "/api/status" || path == "/api/people") {
        const std::optional<std::string> t = gait_.read(path.substr(5));
        if (!t) return text(503, "gait-resmgr is not running (/dev/gait)\n");
        Response r = text(200, *t);
        if (path == "/api/people") r.contentType = "application/json";
        return r;
    }
    const std::string trend = "/api/trend/";
    if (path.size() > trend.size() && path.compare(0, trend.size(), trend) == 0) {
        const std::string id = path.substr(trend.size());
        if (!isPersonId(id)) return text(404, "not found\n");
        const std::optional<std::string> t = gait_.read(id + ".trend");
        if (!t) return gait_.read("status") ? text(404, "not scored\n") : text(503, "gait-resmgr is not running (/dev/gait)\n");
        Response r = text(200, *t);
        r.contentType = "application/json";
        return r;
    }
    const std::string prefix = "/picture/", suffix = ".bmp";
    if (path.size() > prefix.size() + suffix.size() && path.compare(0, prefix.size(), prefix) == 0 &&
        path.compare(path.size() - suffix.size(), suffix.size(), suffix) == 0) {
        const std::string id = path.substr(prefix.size(), path.size() - prefix.size() - suffix.size());
        if (!isPersonId(id)) return text(404, "not found\n");
        const std::optional<std::string> ppm = gait_.read(id + ".ppm");
        if (!ppm) return text(404, "no picture\n");
        const std::optional<std::string> bmp = ppmToBmp(*ppm);
        if (!bmp) return text(500, "picture is not a PPM\n");
        Response r = text(200, *bmp);
        r.contentType = "image/bmp";
        return r;
    }
    return text(404, "not found\n");
}

Response Handler::command(const Request& request) {
    if (request.header("x-gait-dashboard") != "1") return json(403, "{\"error\":\"missing X-Gait-Dashboard header\"}\n");
    const std::string type = lower(request.header("content-type"));
    if (type.rfind("application/x-www-form-urlencoded", 0) != 0) return json(415, "{\"error\":\"form data expected\"}\n");
    const auto form = parseForm(request.body);
    if (!form) return json(400, "{\"error\":\"bad form data\"}\n");
    const auto field = [&](const char* key) {
        const auto it = form->find(key);
        return it == form->end() ? std::string() : it->second;
    };
    const std::string verb = field("verb"), id = field("id"), arg = field("arg");
    if (!isPersonId(id)) return json(400, "{\"error\":\"no such person\"}\n");
    std::string line;
    if (verb == "name") {
        // gait-resmgr refuses control characters and more than 60 bytes; a line break here would
        // make two commands, so it is refused before.
        if (arg.find_first_of("\r\n") != std::string::npos) return json(400, "{\"error\":\"a name is one line\"}\n");
        line = "name " + id + " " + arg;
    } else if (verb == "height") {
        // Metres as plain digits with at most one dot ("1.65", "0" clears it), nothing strtod
        // would read in another way (signs, exponents, hexadecimal, spaces). The range is
        // gait-resmgr's to check (0.5 to 2.5 m, or 0).
        const std::size_t dot = arg.find('.');
        const bool plain = !arg.empty() && arg.size() <= 5 && arg.find_first_not_of("0123456789.") == std::string::npos &&
                           (dot == std::string::npos || (dot > 0 && dot + 1 < arg.size() && arg.find('.', dot + 1) == std::string::npos));
        if (!plain) return json(400, "{\"error\":\"height in metres, e.g. 1.65, or 0 to clear\"}\n");
        line = "height " + id + " " + arg;
    } else if (verb == "ignore" || verb == "unignore" || verb == "remove") {
        line = verb + " " + id;
    } else if (verb == "merge") {
        if (!isPersonId(arg)) return json(400, "{\"error\":\"merge into whom?\"}\n");
        line = "merge " + id + " " + arg;
    } else {
        return json(400, "{\"error\":\"unknown command\"}\n");
    }
    // A name or a height is personal: the log gets the id only.
    const bool personal = verb == "name" || verb == "height";
    lastAction_ = personal ? verb + " " + id : line;
    const std::string error = gait_.command(line + "\n");
    if (!error.empty()) {
        lastAction_ += " refused: " + error;
        if (personal) lastAction_ = verb + " " + id + " refused";  // the reason could quote the value
        return json(400, "{\"error\":" + jsonString(error) + "}\n");
    }
    lastAction_ += " done";
    return json(200, "{\"ok\":true}\n");
}

}  // namespace dashboard
