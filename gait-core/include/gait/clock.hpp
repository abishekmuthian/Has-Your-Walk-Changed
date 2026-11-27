// The camera's frame rate during one segment, from the frames' arrival times. The C110 does not
// keep to 25 frames per second (24.7 to 25.0 on most segments, 29.8 for some minutes), so frame
// number / 25 is not a safe clock (PLAN.md, "Rules for the score", item 1).
#pragma once

#include <cstdint>
#include <vector>

namespace gait {

struct ClockFit {
    double framesPerSecond = 25.0;
    bool fitted = false;      // false: the nominal rate, because the fit could not be used
};

// Slope of a Theil-Sen line (median of all pairwise slopes) through arrival time against frame
// number, over at most 1500 evenly spread frames. Bursts at the start of a connection and stalls
// do not tilt it. Falls back to `nominal` with fewer than 34 frames, or a rate outside 10 to 40.
// Port of fit_clock in prototype/live_analysis.py.
ClockFit fitClock(const std::vector<std::int64_t>& arrivalNs, double nominal);

}  // namespace gait
