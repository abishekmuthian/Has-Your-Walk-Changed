#include "people/people.hpp"

#include "private_file.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include <sys/stat.h>
#include <unistd.h>

namespace people {

namespace {

float similarity(const Person& p, const Signature& s) {
    double dot = 0, n = 0;
    for (int i = 0; i < kSignatureSize; ++i) {
        dot += p.sum[i] * s[i];
        n += p.sum[i] * p.sum[i];
    }
    return n > 0 ? static_cast<float>(dot / std::sqrt(n)) : 0.0f;
}

}  // namespace

People::People(const std::string& dir, const Options& options) : dir_(dir), options_(options) {
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) throw std::runtime_error("cannot make " + dir + ": " + std::strerror(errno));
    if (chmod(dir.c_str(), 0700) != 0) throw std::runtime_error("cannot protect " + dir + ": " + std::strerror(errno));
    load();
}

Sighting People::see(const std::string& segment, const Signature& signature, std::int64_t seconds) {
    if (!lastSegment_.empty() && segment == lastSegment_) return lastSighting_;
    expire(seconds);
    Person* best = nullptr;
    float bestSimilarity = -2;
    for (Person& p : people_) {
        const float s = similarity(p, signature);
        if (s > bestSimilarity) { bestSimilarity = s; best = &p; }
    }
    Sighting out;
    if (best && bestSimilarity >= options_.match) {
        out.similarity = bestSimilarity;
    } else {
        Person p;
        p.id = "p" + std::to_string(nextId_++);
        p.firstSeen = p.lastSeen = seconds;
        people_.push_back(p);
        best = &people_.back();
        out.isNew = true;
        out.similarity = 1;
    }
    for (int i = 0; i < kSignatureSize; ++i) best->sum[i] += signature[i];
    best->segments++;
    best->firstSeen = std::min(best->firstSeen, seconds);
    best->lastSeen = std::max(best->lastSeen, seconds);
    out.id = best->id;
    out.confirmed = confirmed(*best);
    lastSegment_ = segment;
    lastSighting_ = out;
    save();
    return out;
}

void People::offerPortrait(const std::string& id, float quality, const std::vector<std::uint8_t>& rgb, int side) {
    Person& p = get(id);
    if (quality <= p.portraitQuality) return;
    if (side < 1 || rgb.size() != static_cast<std::size_t>(side) * side * 3) throw std::invalid_argument("bad portrait size");
    std::string data = "P6\n" + std::to_string(side) + " " + std::to_string(side) + "\n255\n";
    data.append(reinterpret_cast<const char*>(rgb.data()), rgb.size());
    writePrivate(portraitPath(p.id), data);
    p.portraitQuality = quality;
    save();
}

std::string People::resolve(const std::string& id) const {
    std::string now = id;
    for (std::size_t hops = 0; hops <= merged_.size(); ++hops) {
        for (const Person& p : people_)
            if (p.id == now) return now;
        const auto it = std::find_if(merged_.begin(), merged_.end(), [&](const auto& m) { return m.first == now; });
        if (it == merged_.end()) return "";
        now = it->second;
    }
    return "";
}

const Person* People::find(const std::string& id) const {
    const std::string real = resolve(id);
    for (const Person& p : people_)
        if (p.id == real) return &p;
    return nullptr;
}

Person& People::get(const std::string& id) {
    const std::string real = resolve(id);
    for (Person& p : people_)
        if (p.id == real) return p;
    throw std::invalid_argument("no such person: " + id);
}

void People::setName(const std::string& id, const std::string& name) {
    Person& p = get(id);
    if (name.size() > 60) throw std::invalid_argument("name too long");
    for (unsigned char c : name)
        if (c < 0x20 || c == 0x7f) throw std::invalid_argument("control character in name");
    p.name = name;
    save();
}

void People::setHeight(const std::string& id, double metres) {
    Person& p = get(id);
    if (metres != 0 && !(metres >= 0.5 && metres <= 2.5)) throw std::invalid_argument("height must be 0.5 to 2.5 m, or 0");
    p.heightMetres = metres;
    save();
}

void People::setIgnored(const std::string& id, bool ignored) {
    get(id).ignored = ignored;
    save();
}

void People::merge(const std::string& from, const std::string& into) {
    Person& a = get(from);
    Person& b = get(into);
    if (a.id == b.id) throw std::invalid_argument("same person: " + a.id);
    for (int i = 0; i < kSignatureSize; ++i) b.sum[i] += a.sum[i];
    b.segments += a.segments;
    b.firstSeen = std::min(b.firstSeen, a.firstSeen);
    b.lastSeen = std::max(b.lastSeen, a.lastSeen);
    if (b.name.empty()) b.name = a.name;
    if (b.heightMetres == 0) b.heightMetres = a.heightMetres;
    const std::string gone = a.id;
    if (a.portraitQuality > b.portraitQuality && std::rename(portraitPath(a.id).c_str(), portraitPath(b.id).c_str()) == 0)
        b.portraitQuality = a.portraitQuality;
    merged_.emplace_back(gone, b.id);
    people_.erase(std::find_if(people_.begin(), people_.end(), [&](const Person& p) { return p.id == gone; }));
    save();
    unlink(portraitPath(gone).c_str());
}

void People::remove(const std::string& id) {
    const std::string gone = get(id).id;
    people_.erase(std::find_if(people_.begin(), people_.end(), [&](const Person& p) { return p.id == gone; }));
    save();
    unlink(portraitPath(gone).c_str());
}

void People::expire(std::int64_t now) {
    const double limit = options_.expireDays * 86400;
    std::vector<std::string> gone;
    for (const Person& p : people_)
        if (p.name.empty() && static_cast<double>(now - p.lastSeen) > limit) gone.push_back(p.id);
    for (const std::string& id : gone) remove(id);
}

// Version 2 writes every fractional number with exactText() (%a), so that a restart reads back
// exactly what was saved. Version 1 (decimals, until Nov 26, 2026) is still read; it becomes
// version 2 at the next save.
void People::save() const {
    std::ostringstream o;
    o << "GAITPEOPLE 2\nnext " << nextId_ << "\n";
    if (!lastSegment_.empty())
        o << "last " << lastSegment_ << " " << lastSighting_.id << " " << exactText(lastSighting_.similarity) << " " << lastSighting_.isNew << " "
          << lastSighting_.confirmed << "\n";
    for (const auto& m : merged_) o << "merged " << m.first << " " << m.second << "\n";
    for (const Person& p : people_) {
        o << "person " << p.id << " " << p.segments << " " << p.firstSeen << " " << p.lastSeen << " " << p.ignored << " " << exactText(p.heightMetres) << " "
          << exactText(p.portraitQuality) << "\n";
        o << "name " << p.name << "\nsum";
        for (double v : p.sum) o << " " << exactText(v);
        o << "\n";
    }
    o << "end\n";
    writePrivate(dir_ + "/people.txt", o.str());
}

void People::load() {
    const std::string path = dir_ + "/people.txt";
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return;
    std::ifstream f(path);
    const auto bad = [&](const char* what) { throw std::runtime_error(path + " is damaged: " + what); };
    std::string line;
    if (!std::getline(f, line) || (line != "GAITPEOPLE 1" && line != "GAITPEOPLE 2")) bad("header");
    // A word as a number: hexadecimal (version 2) or decimal (version 1).
    const auto number = [](std::istream& in, double& v) {
        std::string word;
        return static_cast<bool>(in >> word) && parseNumber(word, v);
    };
    double a = 0, b = 0;
    bool ended = false, wantName = false, wantSum = false;
    while (std::getline(f, line)) {
        std::istringstream in(line);
        std::string key;
        in >> key;
        if (ended) bad("data after the end");
        if (wantName && key != "name") bad("name expected");
        if (wantSum && key != "sum") bad("signature expected");
        if (key == "next") {
            if (!(in >> nextId_) || nextId_ < 1) bad("next");
        } else if (key == "last") {
            if (!(in >> lastSegment_ >> lastSighting_.id) || !number(in, a) || !(in >> lastSighting_.isNew >> lastSighting_.confirmed)) bad("last");
            lastSighting_.similarity = static_cast<float>(a);
        } else if (key == "merged") {
            std::string a, b;
            if (!(in >> a >> b)) bad("merged");
            merged_.emplace_back(a, b);
        } else if (key == "person") {
            Person p;
            if (!(in >> p.id >> p.segments >> p.firstSeen >> p.lastSeen >> p.ignored) || !number(in, a) || !number(in, b)) bad("person");
            p.heightMetres = a;
            p.portraitQuality = static_cast<float>(b);
            people_.push_back(p);
            wantName = true;
        } else if (key == "name" && wantName) {
            people_.back().name = line.size() > 5 ? line.substr(5) : "";
            wantName = false;
            wantSum = true;
        } else if (key == "sum" && wantSum) {
            for (double& v : people_.back().sum)
                if (!number(in, v)) bad("signature");
            wantSum = false;
        } else if (key == "end") {
            ended = true;
        } else {
            bad("unknown line");
        }
    }
    if (!ended || wantName || wantSum) bad("incomplete");
}

}  // namespace people
