#include "people/service.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include <dirent.h>
#include <sys/stat.h>

namespace people {

namespace {

std::string hexFloat(double v) {
    char b[40];
    std::snprintf(b, sizeof b, "%a", v);
    return b;
}

bool parseNumber(const std::string& s, double& v) {
    if (s.empty()) return false;
    char* end = nullptr;
    v = std::strtod(s.c_str(), &end);
    return *end == 0 && std::isfinite(v);
}

// One line, whatever the text holds.
std::string oneLine(std::string s) {
    for (char& c : s)
        if (c == '\n' || c == '\r') c = ' ';
    return s;
}

// JSON as gait/report_json.hpp writes it, into a string.
void jnum(std::string& o, double v) {
    if (!std::isfinite(v)) { o += "null"; return; }
    char b[40];
    std::snprintf(b, sizeof b, "%.17g", v);
    o += b;
}
void jnum(std::string& o, const std::optional<double>& v) {
    if (v) jnum(o, *v);
    else o += "null";
}
void jstr(std::string& o, const std::string& text) {
    o += '"';
    for (const char ch : text) {
        if (ch == '"' || ch == '\\') { o += '\\'; o += ch; }
        else if (static_cast<unsigned char>(ch) < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", ch);
            o += b;
        } else o += ch;
    }
    o += '"';
}

void group(std::string& o, const char* key, const gait::WalkGroup& g) {
    char b[160];
    std::snprintf(b, sizeof b, "\"%s\":{\"crossings\":%d,\"bouts\":%d,\"state\":\"%s\",", key, g.crossings, g.bouts, gait::name(g.state));
    o += b;
    for (int m = 0; m < gait::kMetricCount; ++m) {
        o += '"';
        o += gait::name(static_cast<gait::Metric>(m));
        o += "\":{\"value\":";
        jnum(o, g.metrics[m].value);
        o += ",\"low\":";
        jnum(o, g.metrics[m].low);
        o += ",\"high\":";
        jnum(o, g.metrics[m].high);
        o += "},";
    }
    std::snprintf(b, sizeof b, "\"stridePairs\":%d,\"strideToStrideSeconds\":", g.stridePairs);
    o += b;
    jnum(o, g.strideToStrideSeconds);
    o += "},";
}

std::string utc(std::int64_t seconds) {
    const std::time_t t = static_cast<std::time_t>(seconds);
    std::tm tm;
    gmtime_r(&t, &tm);
    char b[40];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S UTC", &tm);
    return b;
}

bool endsWith(const std::string& s, const char* tail) {
    const std::size_t n = std::strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

}  // namespace

std::int64_t segmentSeconds(const std::string& name) {
    int y, mo, d, h, mi, sec;
    if (std::sscanf(name.c_str(), "seg_%4d%2d%2d_%2d%2d%2d", &y, &mo, &d, &h, &mi, &sec) != 6) return -1;
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || sec > 60) return -1;
    // days from the civil date (Howard Hinnant's algorithm); timegm is not in QNX's C library
    const int yy = y - (mo <= 2), era = yy / 400, yoe = yy - era * 400, doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t days = era * 146097LL + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return days * 86400 + h * 3600 + mi * 60 + sec;
}

// ---- messages ----------------------------------------------------------------------------------

std::string encode(const SegmentRequest& r) {
    if (r.segment.empty() || r.segment.find_first_of(" \t\r\n") != std::string::npos) throw std::invalid_argument("segment name must be one word");
    if (!r.portrait.empty() && (r.portraitSide <= 0 || r.portrait.size() != static_cast<std::size_t>(r.portraitSide) * r.portraitSide * 3))
        throw std::invalid_argument("portrait size");
    std::string o = "GAITSEGMENT 1\nsegment " + r.segment + "\nseconds " + std::to_string(r.seconds) + "\nsignature";
    if (!r.signature) o += " -";
    else
        for (float v : *r.signature) o += " " + hexFloat(v);
    o += "\nportrait";
    if (r.portrait.empty()) {
        o += " -";
    } else {
        o += " " + hexFloat(r.portraitQuality) + " " + std::to_string(r.portraitSide) + " ";
        static const char digits[] = "0123456789abcdef";
        for (std::uint8_t b : r.portrait) { o += digits[b >> 4]; o += digits[b & 15]; }
    }
    o += "\n";
    for (gait::Walk w : r.walks) {
        if (w.segment != r.segment) throw std::invalid_argument("walk of another segment");
        w.person.clear();
        o += rowText(w) + "\n";
    }
    return o + "end\n";
}

SegmentRequest decodeRequest(const std::string& text) {
    const auto bad = [](const std::string& what) { throw std::invalid_argument("not a segment message: " + what); };
    std::istringstream in(text);
    std::string line, key;
    SegmentRequest r;
    if (!std::getline(in, line) || line != "GAITSEGMENT 1") bad("header");
    if (!std::getline(in, line) || line.rfind("segment ", 0) != 0) bad("segment");
    r.segment = line.substr(8);
    if (r.segment.empty() || r.segment.find_first_of(" \t\r") != std::string::npos) bad("segment");
    if (!std::getline(in, line) || std::sscanf(line.c_str(), "seconds %lld", reinterpret_cast<long long*>(&r.seconds)) != 1) bad("seconds");
    if (!std::getline(in, line)) bad("signature");
    {
        std::istringstream s(line);
        std::string word;
        s >> key >> word;
        if (key != "signature") bad("signature");
        if (word != "-") {
            Signature sig{};
            for (int k = 0; k < kSignatureSize; ++k) {
                double v;
                if (k > 0 && !(s >> word)) bad("signature");
                if (!parseNumber(word, v)) bad("signature");
                sig[k] = static_cast<float>(v);
            }
            r.signature = sig;
        }
        if (s >> word) bad("signature too long");
    }
    if (!std::getline(in, line)) bad("portrait");
    {
        std::istringstream s(line);
        std::string q, hex;
        s >> key >> q;
        if (key != "portrait") bad("portrait");
        if (q != "-") {
            double quality;
            if (!parseNumber(q, quality) || !(s >> r.portraitSide >> hex) || r.portraitSide <= 0 || r.portraitSide > 1024) bad("portrait");
            if (hex.size() != static_cast<std::size_t>(r.portraitSide) * r.portraitSide * 6) bad("portrait size");
            r.portraitQuality = static_cast<float>(quality);
            r.portrait.reserve(hex.size() / 2);
            for (std::size_t k = 0; k < hex.size(); k += 2) {
                const auto digit = [&](char c) -> int {
                    if (c >= '0' && c <= '9') return c - '0';
                    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                    bad("portrait");
                    return 0;
                };
                r.portrait.push_back(static_cast<std::uint8_t>(digit(hex[k]) * 16 + digit(hex[k + 1])));
            }
        }
    }
    bool ended = false;
    while (std::getline(in, line)) {
        if (ended) bad("data after the end");
        if (line == "end") { ended = true; continue; }
        gait::Walk w;
        const std::string error = parseRow(line, w);
        if (!error.empty()) bad(error);
        if (w.segment != r.segment) bad("walk of another segment");
        w.person.clear();
        r.walks.push_back(std::move(w));
    }
    if (!ended || !endsWith(text, "\nend\n")) bad("incomplete");
    return r;
}

std::string encode(const SegmentReply& r) {
    std::string o = "GAITREPLY 1\nperson ";
    if (r.found) {
        if (r.sighting.id.empty() || r.sighting.id.find_first_of(" \t\r\n") != std::string::npos) throw std::invalid_argument("person id");
        o += r.sighting.id + " " + hexFloat(r.sighting.similarity) + " " + (r.sighting.isNew ? "1" : "0") + " " + (r.sighting.confirmed ? "1" : "0");
    } else {
        o += "-";
    }
    o += "\n";
    if (!r.faceError.empty()) o += "faceError " + oneLine(r.faceError) + "\n";
    if (!r.scoreError.empty()) o += "scoreError " + oneLine(r.scoreError) + "\n";
    return o + "end\n";
}

SegmentReply decodeReply(const std::string& text) {
    const auto bad = [](const char* what) { throw std::invalid_argument(std::string("not a segment reply: ") + what); };
    std::istringstream in(text);
    std::string line;
    SegmentReply r;
    if (!std::getline(in, line) || line != "GAITREPLY 1") bad("header");
    if (!std::getline(in, line) || line.rfind("person ", 0) != 0) bad("person");
    if (line != "person -") {
        std::istringstream s(line.substr(7));
        std::string similarity, extra;
        int isNew = -1, confirmed = -1;
        double v;
        if (!(s >> r.sighting.id >> similarity >> isNew >> confirmed) || (s >> extra) || !parseNumber(similarity, v) || isNew < 0 || isNew > 1 || confirmed < 0 ||
            confirmed > 1)
            bad("person");
        r.found = true;
        r.sighting.similarity = static_cast<float>(v);
        r.sighting.isNew = isNew;
        r.sighting.confirmed = confirmed;
    }
    bool ended = false;
    while (std::getline(in, line)) {
        if (ended) bad("data after the end");
        if (line == "end") ended = true;
        else if (line.rfind("faceError ", 0) == 0) r.faceError = line.substr(10);
        else if (line.rfind("scoreError ", 0) == 0) r.scoreError = line.substr(11);
        else bad("unknown line");
    }
    if (!ended || !endsWith(text, "\nend\n")) bad("incomplete");
    return r;
}

std::string scoreJson(const gait::PersonScore& p) {
    std::string o = "{\"id\":";
    jstr(o, p.id);
    o += ",\"crossings\":" + std::to_string(p.crossings) + ",\"waiting\":" + std::to_string(p.waiting) + ",\"cells\":[";
    for (std::size_t k = 0; k < p.cells.size(); ++k) {
        const gait::ScoreCell& c = p.cells[k];
        o += k ? ",\n {" : "\n {";
        o += std::string("\"direction\":\"") + (c.direction == gait::WalkingDirection::LeftToRight ? "L>R" : "R>L") + "\",\"kind\":\"" + gait::name(c.kind) + "\",";
        group(o, "baseline", c.baseline);
        group(o, "recent", c.recent);
        o += "\"changes\":[";
        for (std::size_t i = 0; i < c.changes.size(); ++i) {
            o += i ? ",{\"metric\":\"" : "{\"metric\":\"";
            o += gait::name(c.changes[i].metric);
            o += "\",\"percent\":";
            jnum(o, c.changes[i].percent);
            o += "}";
        }
        o += "]}";
    }
    return o + "]}";
}

// The chart's file: per cell the speed of the baseline and the recent window, the changes, and
// one point per bout. Ids and numbers only.
std::string trendJson(const gait::PersonScore& p) {
    std::string o = "{\"id\":";
    jstr(o, p.id);
    o += ",\"crossings\":" + std::to_string(p.crossings) + ",\"waiting\":" + std::to_string(p.waiting) + ",\"cells\":[";
    const auto speed = [&o](const char* key, const gait::WalkGroup& g) {
        char b[160];
        std::snprintf(b, sizeof b, "\"%s\":{\"crossings\":%d,\"bouts\":%d,\"state\":\"%s\",\"speed\":{\"value\":", key, g.crossings, g.bouts, gait::name(g.state));
        o += b;
        jnum(o, g.metrics[gait::kSpeed].value);
        o += ",\"low\":";
        jnum(o, g.metrics[gait::kSpeed].low);
        o += ",\"high\":";
        jnum(o, g.metrics[gait::kSpeed].high);
        o += "}},";
    };
    for (std::size_t k = 0; k < p.cells.size(); ++k) {
        const gait::ScoreCell& c = p.cells[k];
        o += k ? ",\n {" : "\n {";
        o += std::string("\"direction\":\"") + (c.direction == gait::WalkingDirection::LeftToRight ? "L>R" : "R>L") + "\",\"kind\":\"" + gait::name(c.kind) + "\",";
        speed("baseline", c.baseline);
        speed("recent", c.recent);
        o += "\"changes\":[";
        for (std::size_t i = 0; i < c.changes.size(); ++i) {
            o += i ? ",{\"metric\":\"" : "{\"metric\":\"";
            o += gait::name(c.changes[i].metric);
            o += "\",\"percent\":";
            jnum(o, c.changes[i].percent);
            o += "}";
        }
        o += "],\"points\":[";
        for (std::size_t i = 0; i < c.points.size(); ++i) {
            const gait::TrendPoint& t = c.points[i];
            o += (i ? ",{\"ms\":" : "{\"ms\":") + std::to_string(t.milliseconds) + ",\"crossings\":" + std::to_string(t.crossings) + ",\"speed\":";
            jnum(o, t.speed);
            o += std::string(",\"part\":\"") + gait::name(t.part) + "\"}";
        }
        o += "]}";
    }
    return o + "]}";
}

// ---- the service -------------------------------------------------------------------------------

Service::Service(const std::string& peopleDir, const std::string& segmentsDir, const Options& options) : peopleDir_(peopleDir), segmentsDir_(segmentsDir) {
    try {
        people_.reset(new People(peopleDir, options));
    } catch (const std::exception& e) {
        peopleError_ = e.what();
    }
    try {
        store_.reset(new CrossingStore(peopleDir));
    } catch (const std::exception& e) {
        storeError_ = e.what();
    }
}

SegmentReply Service::segment(const SegmentRequest& r) {
    SegmentReply out;
    ++version_;
    ++segments_;
    lastSegment_ = r.segment;
    if (r.signature) {
        if (!people_) {
            out.faceError = "people off: " + peopleError_;
        } else {
            try {
                out.sighting = people_->see(r.segment, *r.signature, r.seconds);
                out.found = true;
                if (!r.portrait.empty()) people_->offerPortrait(out.sighting.id, r.portraitQuality, r.portrait, r.portraitSide);
            } catch (const std::exception& e) {
                out.faceError = e.what();
            }
        }
    }
    if (!store_) {
        out.scoreError = "no crossings store";
        return out;
    }
    try {
        std::vector<gait::Walk> walks = r.walks;
        for (gait::Walk& w : walks) w.person = out.found ? out.sighting.id : "";
        const bool again = std::any_of(store_->all().begin(), store_->all().end(), [&](const gait::Walk& w) { return w.segment == r.segment; });
        if (!walks.empty() || again) store_->add(r.segment, walks, people_.get());
    } catch (const std::exception& e) {
        out.scoreError = e.what();
    }
    return out;
}

std::string Service::command(const std::string& text) {
    std::string line = text;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    if (line.find_first_of("\r\n") != std::string::npos) return "one command per write";
    if (!people_) return "people off: " + peopleError_;
    std::istringstream in(line);
    std::string verb, id, extra;
    in >> verb >> id;
    try {
        if (verb == "name") {
            if (id.empty()) return "usage: name ID TEXT";
            std::string name;
            std::getline(in, name);
            const std::size_t first = name.find_first_not_of(' ');
            name = first == std::string::npos ? "" : name.substr(first);
            while (!name.empty() && name.back() == ' ') name.pop_back();
            people_->setName(id, name);
        } else if (verb == "height") {
            std::string metres;
            double v;
            if (!(in >> metres) || (in >> extra) || !parseNumber(metres, v)) return "usage: height ID METRES";
            people_->setHeight(id, v);
        } else if (verb == "ignore" || verb == "unignore") {
            if (id.empty() || (in >> extra)) return "usage: " + verb + " ID";
            people_->setIgnored(id, verb == "ignore");
        } else if (verb == "merge") {
            std::string into;
            if (!(in >> into) || (in >> extra)) return "usage: merge FROM INTO";
            people_->merge(id, into);
        } else if (verb == "remove") {
            if (id.empty() || (in >> extra)) return "usage: remove ID";
            people_->remove(id);
        } else {
            return "unknown command; one of: name ID TEXT, height ID METRES, ignore ID, unignore ID, merge FROM INTO, remove ID";
        }
    } catch (const std::exception& e) {
        return e.what();
    }
    ++version_;
    ++commands_;
    return "";
}

std::int64_t Service::settledUntil(std::int64_t nowMs) const {
    std::int64_t out = nowMs;
    DIR* d = opendir(segmentsDir_.c_str());
    if (!d) return out;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        if (n.rfind("seg_", 0) != 0) continue;
        bool open = endsWith(n, ".mkv.part") || endsWith(n, ".csv.part");
        if (!open && endsWith(n, ".csv")) {
            struct stat st;
            open = stat((segmentsDir_ + "/" + n.substr(0, n.size() - 4) + ".json").c_str(), &st) != 0;
        }
        if (!open) continue;
        const std::int64_t s = segmentSeconds(n);
        if (s >= 0) out = std::min(out, s * 1000);
    }
    closedir(d);
    return out;
}

std::string Service::status(std::int64_t nowMs) const {
    std::string o;
    if (people_) {
        long confirmed = 0;
        for (const Person& p : people_->all()) confirmed += people_->confirmed(p);
        o = "people on: " + std::to_string(people_->all().size()) + " known, " + std::to_string(confirmed) + " confirmed";
    } else {
        o = "people off: " + oneLine(peopleError_);
    }
    if (store_) o += "; crossings " + std::to_string(store_->all().size());
    else o += "; crossings store off: " + oneLine(storeError_);
    o += "; settled until " + utc(settledUntil(nowMs) / 1000);
    o += "; segments " + std::to_string(segments_) + ", commands " + std::to_string(commands_) + "; last segment " + (lastSegment_.empty() ? "-" : lastSegment_);
    o += "; version " + std::to_string(version_);
    return o + "\n";
}

std::string Service::peopleJson() const {
    std::string o = "[";
    if (people_) {
        bool first = true;
        for (const Person& p : people_->all()) {
            o += first ? "\n {\"id\":" : ",\n {\"id\":";
            first = false;
            jstr(o, p.id);
            o += ",\"name\":";
            jstr(o, p.name);
            o += ",\"heightMetres\":";
            jnum(o, p.heightMetres);
            o += std::string(",\"ignored\":") + (p.ignored ? "true" : "false") + ",\"confirmed\":" + (people_->confirmed(p) ? "true" : "false");
            o += std::string(",\"picture\":") + (p.portraitQuality > 0 ? "true" : "false");
            o += ",\"segments\":" + std::to_string(p.segments) + ",\"firstSeen\":" + std::to_string(p.firstSeen) + ",\"lastSeen\":" + std::to_string(p.lastSeen);
            o += "}";
        }
    }
    return o + "]\n";
}

std::string Service::scoresJson(std::int64_t nowMs) const {
    std::string o = "[";
    if (people_ && store_) {
        const std::vector<gait::PersonScore> all = scores(*people_, *store_, settledUntil(nowMs));
        for (std::size_t k = 0; k < all.size(); ++k) o += (k ? ",\n" : "") + scoreJson(all[k]);
    }
    return o + "]\n";
}

std::optional<std::string> Service::personJson(const std::string& id, std::int64_t nowMs) const {
    if (!people_ || !store_) return std::nullopt;
    const Person* p = people_->find(id);
    if (!p || p->id != id || !people_->confirmed(*p) || p->ignored) return std::nullopt;
    return scoreJson(gait::scorePerson(store_->resolved(*people_), p->id, settledUntil(nowMs), p->heightMetres)) + "\n";
}

std::optional<std::string> Service::trendJson(const std::string& id, std::int64_t nowMs) const {
    if (!people_ || !store_) return std::nullopt;
    const Person* p = people_->find(id);
    if (!p || p->id != id || !people_->confirmed(*p) || p->ignored) return std::nullopt;
    return people::trendJson(gait::scorePerson(store_->resolved(*people_), p->id, settledUntil(nowMs), p->heightMetres)) + "\n";
}

std::vector<std::string> Service::scoredIds() const {
    std::vector<std::string> out;
    if (people_)
        for (const Person& p : people_->all())
            if (people_->confirmed(p) && !p.ignored) out.push_back(p.id);
    return out;
}

std::vector<std::string> Service::pictureIds() const {
    std::vector<std::string> out;
    if (people_)
        for (const Person& p : people_->all())
            if (p.portraitQuality > 0) out.push_back(p.id);
    return out;
}

std::optional<std::string> Service::picture(const std::string& id) const {
    if (!people_) return std::nullopt;
    const Person* p = people_->find(id);
    if (!p || p->id != id || !(p->portraitQuality > 0)) return std::nullopt;
    std::ifstream f(peopleDir_ + "/" + id + ".ppm", std::ios::binary);
    if (!f) return std::nullopt;
    std::stringstream data;
    data << f.rdbuf();
    std::string out = data.str();
    if (out.compare(0, 3, "P6\n") != 0) return std::nullopt;
    return out;
}

}  // namespace people
