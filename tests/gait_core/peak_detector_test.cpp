// Tests of the peak detector.
#include <vector>

#include "check.hpp"
#include "gait/peak_detector.hpp"

namespace PeakDetector = gait::PeakDetector;

// Keeps the stronger peak inside the minimum distance.
TEST(peaks_keeps_stronger_peak_inside_minimum_distance) {
    const std::vector<double> signal = {0.0, 2.0, 0.0, 3.0, 0.0, 1.0, 0.0};
    CHECK(PeakDetector::maxima(signal, 1.0, 3) == std::vector<int>({3}));
}

// Detects minima using a positive magnitude threshold.
TEST(peaks_detects_minima_using_positive_magnitude_threshold) {
    const std::vector<double> signal = {0.0, -2.0, 0.0, -3.0, 0.0};
    CHECK(PeakDetector::minima(signal, 1.5, 2) == std::vector<int>({1, 3}));
}

// The sort is stable, so of two equally high peaks inside the
// minimum distance the earlier one is kept; and of a flat top, its first sample.
TEST(peaks_of_equal_height_keep_the_earlier_one) {
    CHECK(PeakDetector::maxima({0.0, 2.0, 0.0, 2.0, 0.0}, 1.0, 3) == std::vector<int>({1}));
    CHECK(PeakDetector::minima({0.0, -2.0, 0.0, -2.0, 0.0}, 1.0, 3) == std::vector<int>({1}));
    CHECK(PeakDetector::maxima({0.0, 2.0, 2.0, 0.0}, 1.0, 1) == std::vector<int>({1}));
}

TEST(peaks_ignore_the_first_and_the_last_sample) {
    CHECK(PeakDetector::maxima({5.0, 1.0, 2.0, 1.0, 5.0}, 0.5, 1) == std::vector<int>({2}));
    CHECK(PeakDetector::maxima({}, 0.5, 1).empty());
    CHECK(PeakDetector::maxima({1.0, 2.0}, 0.5, 1).empty());
}
