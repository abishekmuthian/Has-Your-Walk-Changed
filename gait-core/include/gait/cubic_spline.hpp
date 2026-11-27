// Cubic spline interpolation with SciPy-compatible not-a-knot boundaries, used to fill
// short gaps in the landmark tracks.
#pragma once

#include <vector>

namespace gait::CubicSpline {

// Replaces every NaN in values by the spline through the other samples, taking the sample
// index as x. Throws std::invalid_argument if fewer than two samples are known or if the
// first or last sample is NaN: it does not extrapolate.
std::vector<double> fill(const std::vector<double>& values);

}  // namespace gait::CubicSpline
