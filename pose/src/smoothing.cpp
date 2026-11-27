#include "pose/smoothing.hpp"

#include <cmath>

namespace pose {

namespace {
const double kPi = 3.14159265358979323846;
}

void LowPassFilter::setAlpha(float alpha) {
    if (alpha < 0.0f || alpha > 1.0f) return;  // MediaPipe logs an error and keeps the old value
    alpha_ = alpha;
}

float LowPassFilter::apply(float value) {
    float result;
    if (initialized_) {
        result = alpha_ * value + (1.0 - alpha_) * storedValue_;
    } else {
        result = value;
        initialized_ = true;
    }
    rawValue_ = value;
    storedValue_ = result;
    return result;
}

float LowPassFilter::applyWithAlpha(float value, float alpha) {
    setAlpha(alpha);
    return apply(value);
}

OneEuroFilter::OneEuroFilter(double frequency, double minCutoff, double beta, double derivateCutoff)
    : frequency_(frequency), minCutoff_(minCutoff), beta_(beta), derivateCutoff_(derivateCutoff),
      x_(static_cast<float>(alpha(minCutoff))), dx_(static_cast<float>(alpha(derivateCutoff))) {}

double OneEuroFilter::alpha(double cutoff) const {
    const double te = 1.0 / frequency_;
    const double tau = 1.0 / (2 * kPi * cutoff);
    return 1.0 / (1.0 + tau / te);
}

double OneEuroFilter::apply(std::int64_t timestampNanoseconds, double value, double valueScale) {
    if (lastTime_ >= timestampNanoseconds) return value;  // time did not advance: pass through
    // The sampling frequency follows the timestamps. MediaPipe skips this when either time
    // is exactly zero; kept, so a clip that starts at time zero behaves the same.
    if (lastTime_ != 0 && timestampNanoseconds != 0) frequency_ = 1.0 / ((timestampNanoseconds - lastTime_) * 1e-9);
    lastTime_ = timestampNanoseconds;

    double dvalue = 0.0;
    if (x_.hasLastRawValue()) dvalue = (value - x_.lastRawValue()) * valueScale * frequency_;
    const double edvalue = dx_.applyWithAlpha(static_cast<float>(dvalue), static_cast<float>(alpha(derivateCutoff_)));
    const double cutoff = minCutoff_ + beta_ * std::fabs(edvalue);
    return x_.applyWithAlpha(static_cast<float>(value), static_cast<float>(alpha(cutoff)));
}

void LandmarkSmoother::apply(std::int64_t timestampNanoseconds, float valueScale, float* xyz, int count) {
    const std::size_t needed = static_cast<std::size_t>(count) * 3;
    if (filters_.size() != needed) filters_.assign(needed, OneEuroFilter(30.0, minCutoff_, beta_, derivateCutoff_));
    for (std::size_t i = 0; i < needed; ++i)
        xyz[i] = static_cast<float>(filters_[i].apply(timestampNanoseconds, xyz[i], valueScale));
}

}  // namespace pose
