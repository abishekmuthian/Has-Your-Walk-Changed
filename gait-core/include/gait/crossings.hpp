// Crossings: the stretches of a recording where one person walks steadily across the picture,
// and the gate that decides whether a crossing is good enough to pool.
//
// Ported from the pooling test of PLAN.md ("Pooling test", "Decisions from the pooling test"):
// find_crossings and the gate from prototype/pool_crossings.py, walking speed in body lengths
// per second from prototype/crossing_speed.py. The gait analysis itself (GaitAnalyzer) is
// unchanged by it.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "gait/gait_analyzer.hpp"
#include "gait/models.hpp"

namespace gait {

// Positions in the frame vector, both ends included.
struct FrameSpan {
    int first = 0;
    int last = 0;
    int size() const { return last - first + 1; }
};

struct Crossing {
    FrameSpan whole;                 // everything tracked while the hips move one way
    std::optional<FrameSpan> sideOn; // the part where the hips travel fast across the picture
    WalkingDirection direction = WalkingDirection::Unknown;
    double travel = 0.0;             // hip travel, fraction of the picture width
    double legVisibility = 0.0;      // mean visibility of landmarks 25 to 32 (knees to toes)
};

// The gate agreed on Nov 16, 2026 (PLAN.md, "Decisions from the pooling test", item 1).
struct GateConfig {
    double minimumTravel = 0.15;
    double minimumLegVisibility = 0.5;
    int minimumCyclesPerSide = 1;
    bool heelStrikesMustAlternate = true;
    // Cycles with a smaller stance share are left out before the cycles are counted ("Rules for the
    // score", item 5; gait-analyse uses 0.5). 0: every cycle counts. Within 1e-9 of it a cycle is
    // kept: stance and swing of equal frame counts differ by rounding alone.
    double minimumStanceShare = 0.0;
};

struct CrossingAssessment {
    Crossing crossing;
    std::optional<AnalysisReport> report;  // gait analysis of the side-on part, if it is long enough
    double bodySpeed = 0.0;                // body lengths per second over the side-on part; NaN if unknown
    int cyclesLeft = 0;                    // counted cycles
    int cyclesRight = 0;
    std::vector<int> leftOutCycles;        // positions in report->cycles; the report itself stays whole
    bool heelStrikesAlternate = false;
    bool passes = false;
    std::vector<std::string> rejectedBecause;  // empty if it passes
};

// sourceFrames: every frame of the recording in order, empty landmarks where no pose was found,
// frame i taken at i / fps. Crossings come back sorted by their first frame.
std::vector<Crossing> findCrossings(const std::vector<FrameLandmarks>& sourceFrames, double fps);

// Hip travel across the picture divided by the walker's apparent size (shoulder-to-hip plus
// hip-to-knee plus knee-to-ankle), per second, over `span`. NaN if no frame in it has a pose.
double bodySpeed(const std::vector<FrameLandmarks>& sourceFrames, FrameSpan span, double fps);

// Analyses the side-on part with the crossing's direction and one cycle per side, as the
// pooling test did, and applies the gate. clockFps is the rate the times and the speed are
// measured with (gait/clock.hpp); frame windows always use `fps`. 0: the same as `fps`.
CrossingAssessment assessCrossing(const std::vector<FrameLandmarks>& sourceFrames, const Crossing& crossing, double fps,
                                  const GateConfig& gate = GateConfig(), double clockFps = 0.0);

}  // namespace gait
