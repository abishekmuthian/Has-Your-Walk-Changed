#include "gait/cubic_spline.hpp"

#include <cmath>
#include <cstddef>
#include <stdexcept>

namespace gait::CubicSpline {
namespace {

std::vector<double> linearFill(const std::vector<double>& values, std::size_t start, std::size_t end) {
    std::vector<double> result = values;
    const double slope = (values[end] - values[start]) / static_cast<double>(end - start);
    for (std::size_t index = start; index <= end; ++index) {
        result[index] = values[start] + slope * static_cast<double>(index - start);
    }
    return result;
}

// Three known points: not-a-knot at both ends makes the spline a single parabola.
std::vector<double> quadraticSecondDerivatives(const std::vector<double>& x, const std::vector<double>& y) {
    const double slope1 = (y[1] - y[0]) / (x[1] - x[0]);
    const double slope2 = (y[2] - y[1]) / (x[2] - x[1]);
    const double second = 2.0 * (slope2 - slope1) / (x[2] - x[0]);
    return {second, second, second};
}

std::vector<double> solveTridiagonal(const std::vector<double>& lower, const std::vector<double>& diagonal,
                                     const std::vector<double>& upper, const std::vector<double>& rhs) {
    const std::vector<double>& c = upper;
    std::vector<double> d = rhs;
    std::vector<double> b = diagonal;
    const std::size_t n = b.size();
    for (std::size_t i = 1; i < n; ++i) {
        if (!(std::fabs(b[i - 1]) > 1e-12)) throw std::invalid_argument("Singular spline system");
        const double scale = lower[i] / b[i - 1];
        b[i] -= scale * c[i - 1];
        d[i] -= scale * d[i - 1];
    }
    std::vector<double> result(n);
    result[n - 1] = d[n - 1] / b[n - 1];
    for (std::size_t i = n - 1; i-- > 0;) result[i] = (d[i] - c[i] * result[i + 1]) / b[i];
    return result;
}

// Second derivatives at the knots for four or more known points. The not-a-knot conditions
// (third derivative continuous at the second and the second-last knot) are folded into the
// first and last rows, which leaves a tridiagonal system for the interior knots.
std::vector<double> notAKnotSecondDerivatives(const std::vector<double>& x, const std::vector<double>& y) {
    const std::size_t n = x.size();
    std::vector<double> h(n - 1);
    for (std::size_t i = 0; i + 1 < n; ++i) h[i] = x[i + 1] - x[i];
    const std::size_t unknowns = n - 2;
    std::vector<double> lower(unknowns), diagonal(unknowns), upper(unknowns), rhs(unknowns);

    for (std::size_t i = 1; i + 1 < n; ++i) {
        const std::size_t row = i - 1;
        rhs[row] = 6.0 * ((y[i + 1] - y[i]) / h[i] - (y[i] - y[i - 1]) / h[i - 1]);
        if (i == 1) {
            diagonal[row] = h[0] * (h[0] + h[1]) / h[1] + 2.0 * (h[0] + h[1]);
            upper[row] = h[1] - h[0] * h[0] / h[1];
        } else if (i == n - 2) {
            lower[row] = h[n - 3] - h[n - 2] * h[n - 2] / h[n - 3];
            diagonal[row] = 2.0 * (h[n - 3] + h[n - 2]) + h[n - 2] * (h[n - 3] + h[n - 2]) / h[n - 3];
        } else {
            lower[row] = h[i - 1];
            diagonal[row] = 2.0 * (h[i - 1] + h[i]);
            upper[row] = h[i];
        }
    }

    const std::vector<double> interior = solveTridiagonal(lower, diagonal, upper, rhs);
    std::vector<double> result(n);
    for (std::size_t i = 0; i < unknowns; ++i) result[i + 1] = interior[i];
    result[0] = ((h[0] + h[1]) * result[1] - h[0] * result[2]) / h[1];
    result[n - 1] = ((h[n - 3] + h[n - 2]) * result[n - 2] - h[n - 2] * result[n - 3]) / h[n - 3];
    return result;
}

}  // namespace

std::vector<double> fill(const std::vector<double>& values) {
    std::vector<std::size_t> known;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (!std::isnan(values[i])) known.push_back(i);
    }
    if (known.size() == values.size()) return values;
    if (known.size() < 2) throw std::invalid_argument("At least two coordinates are required for interpolation");
    if (known.front() != 0 || known.back() != values.size() - 1) {
        throw std::invalid_argument("Spline interpolation does not extrapolate");
    }

    if (known.size() == 2) return linearFill(values, known[0], known[1]);
    std::vector<double> x(known.size()), y(known.size());
    for (std::size_t i = 0; i < known.size(); ++i) {
        x[i] = static_cast<double>(known[i]);
        y[i] = values[known[i]];
    }
    const std::vector<double> second =
        known.size() == 3 ? quadraticSecondDerivatives(x, y) : notAKnotSecondDerivatives(x, y);
    std::vector<double> result = values;
    const std::size_t lastKnot = x.size() - 1;
    std::size_t interval = 0;
    for (std::size_t index = 0; index < result.size(); ++index) {
        if (!std::isnan(result[index])) continue;
        const double position = static_cast<double>(index);
        while (interval + 1 < lastKnot && position > x[interval + 1]) ++interval;
        const double h = x[interval + 1] - x[interval];
        const double a = (x[interval + 1] - position) / h;
        const double b = (position - x[interval]) / h;
        result[index] = a * y[interval] + b * y[interval + 1] +
                        ((a * a * a - a) * second[interval] + (b * b * b - b) * second[interval + 1]) * h * h / 6.0;
    }
    return result;
}

}  // namespace gait::CubicSpline
