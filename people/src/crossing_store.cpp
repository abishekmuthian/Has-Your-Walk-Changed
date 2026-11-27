#include "people/crossing_store.hpp"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include <sys/stat.h>

#include "private_file.hpp"

namespace people {

// Numbers are written with exactText() (private_file.hpp), so that they come back exactly.

CrossingStore::CrossingStore(const std::string& dir) : dir_(dir) { load(); }

void CrossingStore::add(const std::string& segment, const std::vector<gait::Walk>& walks, const People* people) {
    std::vector<gait::Walk> next;
    for (const gait::Walk& w : walks_)
        if (w.segment != segment && (w.person.empty() || !people || !people->resolve(w.person).empty())) next.push_back(w);
    for (gait::Walk w : walks) {
        if (w.segment != segment) throw std::invalid_argument("walk of another segment");
        next.push_back(std::move(w));
    }
    walks_.swap(next);
    try {
        if (mkdir(dir_.c_str(), 0700) != 0 && errno != EEXIST) throw std::runtime_error("cannot make " + dir_ + ": " + std::strerror(errno));
        save();
    } catch (...) {
        walks_.swap(next);  // memory stays what the file says
        throw;
    }
}

std::vector<gait::Walk> CrossingStore::resolved(const People& people) const {
    std::vector<gait::Walk> out;
    for (gait::Walk w : walks_) {
        if (!w.person.empty() && (w.person = people.resolve(w.person)).empty()) continue;
        out.push_back(std::move(w));
    }
    return out;
}

std::string rowText(const gait::Walk& w) {
    std::ostringstream o;
    o << "row " << w.segment << " " << w.number << " " << w.milliseconds << " " << (w.person.empty() ? "-" : w.person) << " "
      << (w.direction == gait::WalkingDirection::LeftToRight ? "L" : "R") << " " << exactText(w.speed) << " " << w.cycles.size();
    for (const gait::WalkCycle& c : w.cycles) {
        o << (c.side == gait::Side::Left ? " L " : " R ") << exactText(c.heelStrikeSeconds) << " " << exactText(c.stanceSeconds) << " " << exactText(c.swingSeconds) << " ";
        if (c.doubleSupportSeconds) o << exactText(*c.doubleSupportSeconds);
        else o << "-";
    }
    return o.str();
}

std::string parseRow(const std::string& line, gait::Walk& w) {
    std::istringstream in(line);
    std::string key, direction, speed;
    w = gait::Walk();
    std::size_t cycles = 0;
    if (!(in >> key) || key != "row") return "unknown line";
    if (!(in >> w.segment >> w.number >> w.milliseconds >> w.person >> direction >> speed >> cycles) || !parseNumber(speed, w.speed)) return "row";
    if (direction != "L" && direction != "R") return "direction";
    if (cycles > 1000) return "number of cycles";
    if (w.person == "-") w.person.clear();
    w.direction = direction == "L" ? gait::WalkingDirection::LeftToRight : gait::WalkingDirection::RightToLeft;
    for (std::size_t k = 0; k < cycles; ++k) {
        gait::WalkCycle c;
        std::string side, strike, stance, swing, support;
        if (!(in >> side >> strike >> stance >> swing >> support) || (side != "L" && side != "R")) return "cycle";
        if (!parseNumber(strike, c.heelStrikeSeconds) || !parseNumber(stance, c.stanceSeconds) || !parseNumber(swing, c.swingSeconds)) return "cycle";
        c.side = side == "L" ? gait::Side::Left : gait::Side::Right;
        if (support != "-") {
            double v;
            if (!parseNumber(support, v)) return "double support";
            c.doubleSupportSeconds = v;
        }
        w.cycles.push_back(c);
    }
    if (in >> key) return "row too long";
    return "";
}

void CrossingStore::save() const {
    std::ostringstream o;
    o << "GAITCROSSINGS 1\n";
    for (const gait::Walk& w : walks_) o << rowText(w) << "\n";
    o << "end\n";
    writePrivate(dir_ + "/crossings.txt", o.str());
}

void CrossingStore::load() {
    const std::string path = dir_ + "/crossings.txt";
    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
        if (errno == ENOENT) return;
        throw std::runtime_error("cannot read " + path + ": " + std::strerror(errno));
    }
    std::ifstream f(path);
    const auto bad = [&](const char* what) { throw std::runtime_error(path + " is damaged: " + what); };
    std::string line;
    if (!std::getline(f, line) || line != "GAITCROSSINGS 1") bad("header");
    bool ended = false;
    while (std::getline(f, line)) {
        if (ended) bad("data after the end");
        if (line == "end") { ended = true; continue; }
        gait::Walk w;
        const std::string error = parseRow(line, w);
        if (!error.empty()) bad(error.c_str());
        walks_.push_back(std::move(w));
    }
    if (!ended) bad("incomplete");
}

std::vector<gait::PersonScore> scores(const People& people, const CrossingStore& store, std::int64_t settledUntil) {
    const std::vector<gait::Walk> walks = store.resolved(people);
    std::vector<gait::PersonScore> out;
    for (const Person& p : people.all())
        if (people.confirmed(p) && !p.ignored) out.push_back(gait::scorePerson(walks, p.id, settledUntil, p.heightMetres));
    return out;
}

}  // namespace people
