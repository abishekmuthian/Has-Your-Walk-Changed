#include "gait/butterworth_filter.hpp"

#include <algorithm>
#include <cstddef>
#include <stdexcept>
#include <string>

namespace gait::ButterworthFilter {
namespace {

// Second-order sections of scipy.signal.butter(10, 0.1752, output="sos"): b0, b1, b2, a1, a2.
const double kSections[5][5] = {
    {5.3853635084709854e-7, 1.0770727016941971e-6, 5.3853635084709854e-7, -1.1239807970926623, 0.31874383090070985},
    {1.0, 2.0, 1.0, -1.1627504435137639, 0.36423146928054456},
    {1.0, 2.0, 1.0, -1.2443950589969237, 0.46002343767820508},
    {1.0, 2.0, 1.0, -1.3775262702496338, 0.61622358272870514},
    {1.0, 2.0, 1.0, -1.5756988193979748, 0.84873540794781288},
};

// One pass through all sections. Each section starts in the steady state for its first
// input sample, as sosfiltfilt does, so the padded edge causes no start-up transient.
std::vector<double> filter(const std::vector<double>& input) {
    std::vector<double> stage = input;
    for (const auto& section : kSections) {
        const double b0 = section[0];
        const double b1 = section[1];
        const double b2 = section[2];
        const double a1 = section[3];
        const double a2 = section[4];
        const double x0 = stage[0];
        const double steadyOutput = x0 * (b0 + b1 + b2) / (1.0 + a1 + a2);
        double z1 = steadyOutput - b0 * x0;
        double z2 = b2 * x0 - a2 * steadyOutput;
        std::vector<double> output(stage.size());
        for (std::size_t i = 0; i < stage.size(); ++i) {
            const double value = stage[i];
            const double filtered = b0 * value + z1;
            z1 = b1 * value - a1 * filtered + z2;
            z2 = b2 * value - a2 * filtered;
            output[i] = filtered;
        }
        stage = std::move(output);
    }
    return stage;
}

// Odd extension: the signal mirrored through its end points, length samples on each side.
std::vector<double> oddPad(const std::vector<double>& values, std::size_t length) {
    const std::size_t size = values.size();
    std::vector<double> result(size + length * 2);
    for (std::size_t i = 0; i < length; ++i) result[i] = 2.0 * values.front() - values[length - i];
    std::copy(values.begin(), values.end(), result.begin() + static_cast<std::ptrdiff_t>(length));
    for (std::size_t i = 0; i < length; ++i) {
        result[length + size + i] = 2.0 * values.back() - values[size - 2 - i];
    }
    return result;
}

}  // namespace

std::vector<double> zeroPhase(const std::vector<double>& values) {
    if (values.size() <= static_cast<std::size_t>(PAD_LENGTH)) {
        throw std::invalid_argument("At least " + std::to_string(PAD_LENGTH + 1) + " samples are required");
    }
    const std::vector<double> padded = oddPad(values, PAD_LENGTH);
    std::vector<double> forward = filter(padded);
    std::reverse(forward.begin(), forward.end());
    std::vector<double> backward = filter(forward);
    std::reverse(backward.begin(), backward.end());
    return std::vector<double>(backward.begin() + PAD_LENGTH,
                               backward.begin() + PAD_LENGTH + static_cast<std::ptrdiff_t>(values.size()));
}

}  // namespace gait::ButterworthFilter
