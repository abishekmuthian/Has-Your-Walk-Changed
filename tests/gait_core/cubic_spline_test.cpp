// Tests of the cubic spline against SciPy reference values.
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

#include "check.hpp"
#include "gait/cubic_spline.hpp"

using gait::CubicSpline::fill;

namespace {
const double NaN = std::numeric_limits<double>::quiet_NaN();

void checkFill(const std::vector<double>& input, const std::vector<double>& expected) {
    const std::vector<double> actual = fill(input);
    CHECK(actual.size() == expected.size());
    for (std::size_t i = 0; i < expected.size() && i < actual.size(); ++i) CHECK_NEAR(expected[i], actual[i], 1e-10);
}
}  // namespace

// Matches the scipy not-a-knot reference.
TEST(spline_matches_scipy_not_a_knot_reference) {
    checkFill({0.0, NaN, 1.0, NaN, NaN, -0.5, NaN, 2.0, NaN, 1.0},
              {0.0, 1.1532467532467532, 1.0, 0.22012987012987006, -0.5064935064935066,
               -0.5, 0.6155032467532467, 2.0, 2.5094967532467534, 1.0});
}

// Refuses to extrapolate.
TEST(spline_refuses_to_extrapolate) {
    CHECK_THROWS(fill({NaN, 1.0, 2.0, 3.0}), std::invalid_argument);
    CHECK_THROWS(fill({1.0, 2.0, 3.0, NaN}), std::invalid_argument);
}

// Added in the C++ port. References: SciPy 1.18.1, CubicSpline(known_x, known_y)(missing_x),
// and numpy.interp for two known points.
TEST(spline_matches_scipy_with_uneven_gaps) {
    checkFill({0.3, 0.1, NaN, NaN, NaN, NaN, 0.9, 1.4, NaN, 1.1, NaN, NaN, 0.2, -0.4, NaN, -0.6},
              {0.3, 0.1, -0.006102589807852893, 0.0012691729323309545, 0.1416922305764412, 0.4347435254803676,
               0.9, 1.4, 1.396036507936508, 1.1, 0.8526363686995266, 0.602477081592871, 0.2, -0.4,
               -0.8254599832915624, -0.6});
}

TEST(spline_with_three_known_points_is_a_parabola) {
    checkFill({1.0, NaN, NaN, 4.0, NaN, 2.5}, {1.0, 2.7, 3.7, 4.0, 3.6, 2.5});
}

TEST(spline_with_two_known_points_is_a_line) {
    checkFill({2.0, NaN, NaN, NaN, -1.0}, {2.0, 1.25, 0.5, -0.25, -1.0});
}

TEST(spline_leaves_complete_input_unchanged) {
    const std::vector<double> input = {3.0, -1.0, 4.0, 1.0, -5.0};
    CHECK(fill(input) == input);
}
