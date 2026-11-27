// Paper-fixed tenth-order Butterworth low-pass filter, run forwards and backwards so that
// it does not shift the signal in time (Hii et al., Sensors 23 (2023), 6489). Behaves like
// scipy.signal.sosfiltfilt(butter(10, 0.1752, output="sos"), x, padtype="odd", padlen=33).
#pragma once

#include <vector>

namespace gait::ButterworthFilter {

constexpr int PAD_LENGTH = 33;

// Throws std::invalid_argument unless values holds at least PAD_LENGTH + 1 samples.
std::vector<double> zeroPhase(const std::vector<double>& values);

}  // namespace gait::ButterworthFilter
