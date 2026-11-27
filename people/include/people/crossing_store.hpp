// The crossings the scores are made of: one row per crossing that passes the gate, kept on the
// device because the segment reports are collected and removed. Rows hold times, speeds, cycles
// and person ids; no names, pictures or signatures. DIR/crossings.txt is readable by its owner
// only and replaced in one step.
//
// Ids are stored as given at the time; merges are followed when reading. Rows of a person who
// was removed or expired go at the next add(). Rows without a person stay: they carry no
// identity and decide whether others' walks are spells.
#pragma once

#include <string>
#include <vector>

#include "gait/baseline.hpp"
#include "people/people.hpp"

namespace people {

class CrossingStore {
public:
    // Reads DIR/crossings.txt if there is one. Throws std::runtime_error if it is damaged (it is
    // then left alone). DIR must exist (it is People's), or be made by add().
    explicit CrossingStore(const std::string& dir);

    // The passing crossings of one segment, replacing any of the same segment, and saves. With
    // `people` rows of removed people are dropped; nullptr (people are off) drops nothing.
    void add(const std::string& segment, const std::vector<gait::Walk>& walks, const People* people);

    const std::vector<gait::Walk>& all() const { return walks_; }

    // The rows with ids as they are now (merges followed); rows of removed people left out.
    std::vector<gait::Walk> resolved(const People& people) const;

private:
    void load();
    void save() const;

    std::string dir_;
    std::vector<gait::Walk> walks_;
};

// One crossing as a line of DIR/crossings.txt (without the newline), and back. parseRow returns
// what is wrong with the line, or "" if it is a row.
std::string rowText(const gait::Walk& walk);
std::string parseRow(const std::string& line, gait::Walk& walk);

// The scores of everybody who is confirmed and not ignored, with the height if it is known.
// settledUntil as in gait::scorePerson.
std::vector<gait::PersonScore> scores(const People& people, const CrossingStore& store, std::int64_t settledUntil);

}  // namespace people
