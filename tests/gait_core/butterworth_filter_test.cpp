// Tests of the Butterworth filter against SciPy reference values.
#include <cmath>
#include <stdexcept>
#include <vector>

#include "check.hpp"
#include "gait/butterworth_filter.hpp"

using gait::ButterworthFilter::zeroPhase;

namespace {
const double kPi = 3.14159265358979323846;
}

// Matches the scipy sosfiltfilt reference.
TEST(butterworth_matches_scipy_sosfiltfilt_reference) {
    std::vector<double> input(120);
    for (int i = 0; i < 120; ++i) input[i] = std::sin(2.0 * kPi * i / 30.0) + 0.2 * std::sin(2.0 * kPi * i / 3.0);
    const struct { int index; double value; } expected[] = {
        {0, 0.0020980331281158626},   {1, 0.2094045374596886},    {10, 0.8667612231408456},
        {30, -0.00012747097554549267}, {59, -0.20791294317447706}, {60, -0.00014403373406092837},
        {90, 0.0028987395353561093},  {118, -0.5110456787134383}, {119, -0.3839229551975325},
    };
    const std::vector<double> actual = zeroPhase(input);
    CHECK(actual.size() == input.size());
    for (const auto& e : expected) CHECK_NEAR(e.value, actual[e.index], 1e-9);
}

// Added in the C++ port: the shortest input the filter accepts (34 samples), with a ramp, a
// step and a sine, so the padding at both ends matters. Reference: SciPy 1.18.1,
// sosfiltfilt(butter(10, 0.1752, output="sos"), x, padtype="odd", padlen=33).
TEST(butterworth_matches_scipy_on_the_shortest_input) {
    std::vector<double> input(34);
    for (int i = 0; i < 34; ++i) input[i] = 0.05 * i + (i >= 20 ? 1.5 : 0.0) + 0.3 * std::sin(2.0 * kPi * i / 7.0);
    const struct { int index; double value; } expected[] = {
        {0, 0.0015372654266856563}, {1, 0.023082659535662128}, {5, 0.23985722132981152}, {16, 0.8047619366042986},
        {20, 1.8660826476409693},   {21, 2.162054430398934},   {32, 2.8867873097954373}, {33, 2.866579311740337},
    };
    const std::vector<double> actual = zeroPhase(input);
    for (const auto& e : expected) CHECK_NEAR(e.value, actual[e.index], 1e-9);
}

// Added in the C++ port: the length check of ButterworthFilter.zeroPhase.
TEST(butterworth_refuses_fewer_than_34_samples) {
    CHECK_THROWS(zeroPhase(std::vector<double>(33, 1.0)), std::invalid_argument);
}
