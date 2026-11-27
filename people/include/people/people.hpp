// The people gait-analyse has seen: which segment shows whom, by face signature alone. Pace and
// stride never take part, so that a person who walks worse is still the same person.
//
// Every segment with a signature is matched to the closest known person, or starts a new one.
// The limit is strict on purpose: a person split in two can be merged, two people joined in one
// cannot be taken apart. A person counts as confirmed after minSegments segments; until then
// everything that reads the ids treats the walks as unknown. Because the id is given at the
// first sight, earlier walks count once the person is confirmed.
//
// Everything is kept in DIR/people.txt (directory 0700, files 0600, replaced atomically), and
// one face picture per person in DIR/ID.ppm. This is personal data and never leaves DIR.
// Portable (POSIX files only), so that the rules are tested on the host.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace people {

constexpr int kSignatureSize = 128;
using Signature = std::array<float, kSignatureSize>;  // unit length; the type of face::Signature

struct Options {
    float match = 0.40f;        // similarity to a person's mean signature needed to be that person
    int minSegments = 3;        // segments after which a person is confirmed
    double expireDays = 7;      // people without a name are removed this long after their last segment
};

struct Person {
    std::string id;             // "p1", "p2", ...; never used again, also after removal
    std::string name;           // empty: not named yet
    double heightMetres = 0;    // 0: not given
    bool ignored = false;       // a visitor: recognised, but no score
    long segments = 0;
    std::int64_t firstSeen = 0, lastSeen = 0;  // seconds since 1970, from the segment names
    float portraitQuality = 0;
    std::array<double, kSignatureSize> sum{};  // of the segments' signatures
};

struct Sighting {
    std::string id;
    float similarity = 0;       // to the person's mean before this segment; 1 for a new person
    bool isNew = false, confirmed = false;
};

class People {
public:
    // Reads DIR/people.txt if there is one. Throws std::runtime_error if it is damaged (it is
    // then left alone) or DIR cannot be made.
    explicit People(const std::string& dir, const Options& options = Options());

    // The person in this segment; updates and saves. Asking again for the segment seen last
    // (after a crash between saving and writing the report) gives the same answer and changes nothing.
    Sighting see(const std::string& segment, const Signature& signature, std::int64_t seconds);

    // Keep this picture (RGB, side x side) if it is better than the one stored for the person.
    void offerPortrait(const std::string& id, float quality, const std::vector<std::uint8_t>& rgb, int side);

    const std::vector<Person>& all() const { return people_; }
    std::string resolve(const std::string& id) const;       // follows merges; "" if unknown or removed
    const Person* find(const std::string& id) const;        // follows merges
    bool confirmed(const Person& p) const { return p.segments >= options_.minSegments; }

    // All throw std::invalid_argument for an id that does not exist.
    void setName(const std::string& id, const std::string& name);    // one line, at most 60 bytes
    void setHeight(const std::string& id, double metres);            // 0, or 0.5 to 2.5
    void setIgnored(const std::string& id, bool ignored);
    void merge(const std::string& from, const std::string& into);    // keeps `into`'s name and height if set
    void remove(const std::string& id);

private:
    Person& get(const std::string& id);
    void expire(std::int64_t now);
    void load();
    void save() const;
    std::string portraitPath(const std::string& id) const { return dir_ + "/" + id + ".ppm"; }

    std::string dir_;
    Options options_;
    std::vector<Person> people_;
    std::vector<std::pair<std::string, std::string>> merged_;  // from -> into
    long nextId_ = 1;
    std::string lastSegment_;
    Sighting lastSighting_;
};

}  // namespace people
