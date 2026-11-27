// What gait-resmgr does behind /dev/gait, without the QNX part: it owns the people directory
// (people.txt, the pictures, crossings.txt) and is its only writer, so that gait-analyse adding
// sightings and the dashboard naming people cannot undo each other's changes.
//
// Step 11 of PLAN.md ("Step 11: the /dev/gait resource manager"). Portable, tested on the host.
//   segment()   what gait-analyse found in one segment: matched to a person (People::see), the
//               picture offered, the passing crossings stored with that person's id. Exactly what
//               gait-analyse did itself until step 10 part 3, in the same order.
//   command()   one line written to /dev/gait/ctl: name, height, ignore, unignore, merge, remove.
//   the texts   of /dev/gait/status, people, scores and two files per scored person (ID, ID.trend).
//   picture()   a person's face picture (ID.ppm) as stored, for naming in the dashboard.
// The segment message and its reply travel as text (numbers as %a, so they come back exactly;
// crossings in the store's row format).
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "gait/baseline.hpp"
#include "people/crossing_store.hpp"
#include "people/people.hpp"

namespace people {

// Seconds since 1970 from "seg_YYYYMMDD_HHMMSS..." (UTC), or -1 if the name is different.
std::int64_t segmentSeconds(const std::string& name);

struct SegmentRequest {
    std::string segment;                  // one word
    std::int64_t seconds = 0;             // since 1970, the segment's start
    std::optional<Signature> signature;   // none: too few usable faces, face models off, or a face error
    float portraitQuality = 0;
    int portraitSide = 0;
    std::vector<std::uint8_t> portrait;   // RGB, side x side; empty: none
    std::vector<gait::Walk> walks;        // the passing crossings; person is filled in by segment()
};

struct SegmentReply {
    bool found = false;                   // a person was matched or made
    Sighting sighting;
    std::string faceError;                // matching or the picture failed, or people are off
    std::string scoreError;               // the crossings were not stored
};

std::string encode(const SegmentRequest& request);
std::string encode(const SegmentReply& reply);
// Both throw std::invalid_argument for a message that is not one.
SegmentRequest decodeRequest(const std::string& text);
SegmentReply decodeReply(const std::string& text);

// One person's score as JSON, the format of tests/score_report.
std::string scoreJson(const gait::PersonScore& score);
// The same person's trend for the dashboard's chart: speed per cell and one point per bout
// (/dev/gait/ID.trend). Ids and numbers only.
std::string trendJson(const gait::PersonScore& score);

class Service {
public:
    // People and crossings are opened here. A damaged file turns that part off (the reason is in
    // status()); the other part goes on, as in gait-analyse before.
    Service(const std::string& peopleDir, const std::string& segmentsDir, const Options& options = Options());

    SegmentReply segment(const SegmentRequest& request);

    // "" if done, else why not. Never throws.
    std::string command(const std::string& line);

    // Everything up to this time (ms since 1970) has been analysed: the smaller of now and the
    // start of the oldest segment in segmentsDir that is still being recorded (.mkv.part) or has
    // no .json yet.
    std::int64_t settledUntil(std::int64_t nowMs) const;

    std::string status(std::int64_t nowMs) const;   // one line, no names
    std::string peopleJson() const;                 // with names
    std::string scoresJson(std::int64_t nowMs) const;
    std::optional<std::string> personJson(const std::string& id, std::int64_t nowMs) const;  // none: not scored
    std::optional<std::string> trendJson(const std::string& id, std::int64_t nowMs) const;  // none: not scored
    std::vector<std::string> scoredIds() const;    // confirmed and not ignored; they have ID and ID.trend

    // People who have a face picture, and one picture: the PPM file as stored (P6, RGB). None:
    // no such person (an id merged away counts as none), no picture, or it cannot be read.
    std::vector<std::string> pictureIds() const;
    std::optional<std::string> picture(const std::string& id) const;

    long version() const { return version_; }      // goes up with every segment and command

private:
    std::string peopleDir_, segmentsDir_;
    std::unique_ptr<People> people_;
    std::unique_ptr<CrossingStore> store_;
    std::string peopleError_, storeError_, lastSegment_;
    long version_ = 0, segments_ = 0, commands_ = 0;
};

}  // namespace people
