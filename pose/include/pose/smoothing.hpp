// The filters MediaPipe's pose landmarker applies to its landmarks in video mode, written
// from MediaPipe's sources (Apache 2.0): util/filtering/low_pass_filter.cc,
// util/filtering/one_euro_filter.cc and calculators/util/landmarks_smoothing_calculator_utils.cc.
// The mix of float and double below is theirs and is kept, so the numbers come out the same.
// Portable C++17 with no dependencies.
#pragma once

#include <cstdint>
#include <vector>

namespace pose {

// Exponential smoothing: result = alpha * value + (1 - alpha) * previous result.
class LowPassFilter {
public:
    explicit LowPassFilter(float alpha) { setAlpha(alpha); }
    float apply(float value);
    float applyWithAlpha(float value, float alpha);
    bool hasLastRawValue() const { return initialized_; }
    float lastRawValue() const { return rawValue_; }

private:
    void setAlpha(float alpha);
    float alpha_ = 0.0f;
    float rawValue_ = 0.0f;
    float storedValue_ = 0.0f;
    bool initialized_ = false;
};

// One-euro filter (Casiez et al., CHI 2012) as MediaPipe implements it: a low-pass filter
// whose cutoff rises with the speed of the value, so a still landmark is smoothed heavily
// and a fast one hardly at all. Speed is taken from the raw values, not the filtered ones.
class OneEuroFilter {
public:
    OneEuroFilter(double frequency, double minCutoff, double beta, double derivateCutoff);
    // valueScale turns the value's units into "object sizes", so the speed does not depend
    // on how large the person appears in the picture.
    double apply(std::int64_t timestampNanoseconds, double value, double valueScale);

private:
    double alpha(double cutoff) const;
    double frequency_, minCutoff_, beta_, derivateCutoff_;
    LowPassFilter x_, dx_;
    std::int64_t lastTime_ = -1;
};

// One filter per coordinate of every landmark.
class LandmarkSmoother {
public:
    LandmarkSmoother(double minCutoff, double beta, double derivateCutoff)
        : minCutoff_(minCutoff), beta_(beta), derivateCutoff_(derivateCutoff) {}
    void reset() { filters_.clear(); }
    // xyz holds count * 3 values and is filtered in place.
    void apply(std::int64_t timestampNanoseconds, float valueScale, float* xyz, int count);

private:
    double minCutoff_, beta_, derivateCutoff_;
    std::vector<OneEuroFilter> filters_;
};

}  // namespace pose
