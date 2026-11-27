#include "gait/peak_detector.hpp"

#include <algorithm>
#include <cstdlib>

namespace gait::PeakDetector {
namespace {

std::vector<int> select(const std::vector<double>& signal, double threshold, int minimumDistance, bool invert) {
    const auto value = [&](int index) { return invert ? -signal[static_cast<std::size_t>(index)] : signal[static_cast<std::size_t>(index)]; };
    const int size = static_cast<int>(signal.size());
    std::vector<int> candidates;
    for (int index = 1; index < size - 1; ++index) {
        const double previous = value(index - 1);
        const double current = value(index);
        const double next = value(index + 1);
        if (current >= threshold && current > previous && current >= next) candidates.push_back(index);
    }
    // Highest first; equal heights keep their order in the signal.
    std::stable_sort(candidates.begin(), candidates.end(), [&](int a, int b) { return value(a) > value(b); });
    std::vector<int> selected;
    for (const int candidate : candidates) {
        const bool clear = std::all_of(selected.begin(), selected.end(),
                                       [&](int kept) { return std::abs(kept - candidate) >= minimumDistance; });
        if (clear) selected.push_back(candidate);
    }
    std::sort(selected.begin(), selected.end());
    return selected;
}

}  // namespace

std::vector<int> maxima(const std::vector<double>& signal, double minimumHeight, int minimumDistance) {
    return select(signal, minimumHeight, minimumDistance, false);
}

std::vector<int> minima(const std::vector<double>& signal, double minimumMagnitude, int minimumDistance) {
    return select(signal, minimumMagnitude, minimumDistance, true);
}

}  // namespace gait::PeakDetector
