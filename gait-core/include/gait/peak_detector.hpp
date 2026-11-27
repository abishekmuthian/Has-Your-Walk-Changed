// Peak picking for heel strikes (maxima) and toe-offs (minima).
#pragma once

#include <vector>

namespace gait::PeakDetector {

// Indices of local maxima that reach minimumHeight. Where two peaks are closer than
// minimumDistance samples, the higher one is kept. Result is in ascending order.
std::vector<int> maxima(const std::vector<double>& signal, double minimumHeight, int minimumDistance);

// The same on the inverted signal: minima at or below -minimumMagnitude.
std::vector<int> minima(const std::vector<double>& signal, double minimumMagnitude, int minimumDistance);

}  // namespace gait::PeakDetector
