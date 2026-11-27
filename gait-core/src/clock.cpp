#include "gait/clock.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace gait {

ClockFit fitClock(const std::vector<std::int64_t>& arrivalNs, double nominal) {
    ClockFit out;
    out.framesPerSecond = nominal;
    const std::size_t n = arrivalNs.size();
    if (n < 34) return out;
    // numpy.linspace(0, n - 1, 1500).astype(int)
    const std::size_t use = std::min<std::size_t>(n, 1500);
    const double step = static_cast<double>(n - 1) / static_cast<double>(use - 1);
    std::vector<std::size_t> at(use);
    std::vector<double> t(use);
    for (std::size_t k = 0; k < use; ++k) {
        at[k] = n <= 1500 ? k : k + 1 == use ? n - 1 : static_cast<std::size_t>(static_cast<double>(k) * step);
        t[k] = static_cast<double>(arrivalNs[at[k]] - arrivalNs[0]) / 1e9;
    }
    std::vector<double> slopes;
    slopes.reserve(use * (use - 1) / 2);
    for (std::size_t i = 0; i < use; ++i)
        for (std::size_t j = i + 1; j < use; ++j) slopes.push_back((t[j] - t[i]) / static_cast<double>(at[j] - at[i]));
    const std::size_t half = slopes.size() / 2;
    std::nth_element(slopes.begin(), slopes.begin() + half, slopes.end());
    double period = slopes[half];
    if (slopes.size() % 2 == 0) period = (period + *std::max_element(slopes.begin(), slopes.begin() + half)) / 2;
    if (!(period >= 1.0 / 40 && period <= 1.0 / 10)) return out;
    out.framesPerSecond = 1.0 / period;
    out.fitted = true;
    return out;
}

}  // namespace gait
