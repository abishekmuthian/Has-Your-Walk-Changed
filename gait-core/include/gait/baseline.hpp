// The score: one person's walks pooled per walking direction and kind (long spell or single
// crossing), the person's own baseline, and whether the latest walks differ from it.
//
// The rules are in PLAN.md, "Rules for the score" and "Step 10 part 3". This is a walking trend
// against the person's own earlier walks, not a clinical measurement.
//   company   the person's own crossings and those without a face; never another person's
//   spell     at least 10 crossings of the company, itself included, within +-10 minutes; known
//             only once those 10 minutes have been analysed
//   bout      ends when the company has no crossing for more than 60 s
//   baseline  the first 20 crossings, or more until they lie in 3 bouts
//   recent    the latest 20 after the baseline, or more until they lie in 3 bouts
//   range     2.5 to 97.5% of 1000 resamples of whole bouts; none below 3 bouts
//   change    baseline and recent both full, the recent value outside the baseline's range, and
//             at least 20% in speed (0.10 m/s if the height is known) or 15% in stride time
// Reference: prototype/score_reference.py gives the same numbers on the same walks.
#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "gait/models.hpp"

namespace gait {

struct WalkCycle {
    Side side = Side::Left;
    double heelStrikeSeconds = 0;   // within its segment
    double stanceSeconds = 0, swingSeconds = 0;
    std::optional<double> doubleSupportSeconds;
};

// One crossing that passes the gate.
struct Walk {
    std::string segment;
    int number = 0;                 // of the crossing in its segment, from 1
    std::int64_t milliseconds = 0;  // since 1970, middle of the side-on part
    std::string person;             // empty: no usable face
    WalkingDirection direction = WalkingDirection::Unknown;
    double speed = 0;               // body lengths per second
    std::vector<WalkCycle> cycles;  // the counted ones
};

enum class ScoreState { NotEnough, Provisional, Full };
enum class WalkKind { Spell, Single };
enum Metric { kSpeed, kStride, kStancePercent, kDoubleSupportPercent, kMetricCount };

struct PooledValue {
    std::optional<double> value, low, high;
};

struct WalkGroup {
    int crossings = 0, bouts = 0;
    ScoreState state = ScoreState::NotEnough;
    std::array<PooledValue, kMetricCount> metrics;
    // Recorded only, not shown or scored: it cannot be told apart from event errors.
    int stridePairs = 0;
    std::optional<double> strideToStrideSeconds;
};

struct Change {
    Metric metric = kSpeed;
    double percent = 0;             // of the baseline
};

// One point of the trend chart: the person's own crossings of one cell within one bout.
enum class TrendPart { Baseline, Between, Recent };

struct TrendPoint {
    std::int64_t milliseconds = 0;  // the bout's first such crossing
    int crossings = 0;
    double speed = 0;               // their mean, body lengths per second
    TrendPart part = TrendPart::Baseline;  // Between: after the baseline, before the recent window
};

struct ScoreCell {
    WalkingDirection direction = WalkingDirection::LeftToRight;
    WalkKind kind = WalkKind::Spell;
    WalkGroup baseline, recent;
    std::vector<Change> changes;
    std::vector<TrendPoint> points;  // in order of time; for the chart, not part of the score
};

struct PersonScore {
    std::string id;
    int crossings = 0;              // the person's own
    int waiting = 0;                // of those, not yet labelled spell or single
    std::vector<ScoreCell> cells;   // L>R spell, L>R single, R>L spell, R>L single
};

constexpr std::int64_t kNoLimit = std::numeric_limits<std::int64_t>::max();

// walks: everybody's, in any order. settledUntil: everything up to this time (milliseconds since
// 1970) has been analysed. heightMetres 0: not known.
PersonScore scorePerson(const std::vector<Walk>& walks, const std::string& person, std::int64_t settledUntil = kNoLimit, double heightMetres = 0);

const char* name(ScoreState state);
const char* name(WalkKind kind);
const char* name(Metric metric);
const char* name(TrendPart part);

}  // namespace gait
