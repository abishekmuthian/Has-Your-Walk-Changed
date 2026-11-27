#include "gait/gait_analyzer.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>

#include "gait/butterworth_filter.hpp"
#include "gait/cubic_spline.hpp"
#include "gait/peak_detector.hpp"

namespace gait {
namespace {

const double kPi = 3.14159265358979323846;
const double kNaN = std::numeric_limits<double>::quiet_NaN();
const std::size_t kMinimumFrames = static_cast<std::size_t>(ButterworthFilter::PAD_LENGTH) + 1;

const int kRequired[] = {
    PoseLandmarkIndex::LEFT_SHOULDER,   PoseLandmarkIndex::RIGHT_SHOULDER, PoseLandmarkIndex::LEFT_HIP,
    PoseLandmarkIndex::RIGHT_HIP,       PoseLandmarkIndex::LEFT_KNEE,      PoseLandmarkIndex::RIGHT_KNEE,
    PoseLandmarkIndex::LEFT_ANKLE,      PoseLandmarkIndex::RIGHT_ANKLE,    PoseLandmarkIndex::LEFT_FOOT_INDEX,
    PoseLandmarkIndex::RIGHT_FOOT_INDEX,
};

// The frames being analysed: a continuous stretch of the source frames, not copied.
struct Segment {
    const FrameLandmarks* frames;
    std::size_t count;
    const FrameLandmarks& operator[](std::size_t i) const { return frames[i]; }
};

struct FilteredLandmark {
    std::vector<double> normalizedX, normalizedY, normalizedZ;
    std::vector<double> worldX, worldY, worldZ;
};

struct AngleSeries {
    std::vector<double> knee;
    std::vector<double> hip;
};

using Coordinates = std::map<int, FilteredLandmark>;

// Rounds halves up; the result is clamped to the int range.
int roundToInt(double value) {
    if (std::isnan(value)) throw std::invalid_argument("Cannot round NaN value.");
    if (value >= static_cast<double>(INT_MAX)) return INT_MAX;
    if (value <= static_cast<double>(INT_MIN)) return INT_MIN;
    return static_cast<int>(std::floor(value + 0.5));
}

// Ascending, with NaN after every number.
std::vector<double> sorted(std::vector<double> values) {
    std::sort(values.begin(), values.end(), [](double a, double b) {
        if (std::isnan(b)) return !std::isnan(a);
        if (std::isnan(a)) return false;
        return a < b;
    });
    return values;
}

bool hasCompletePose(const FrameLandmarks& frame) {
    return frame.landmarks.size() == static_cast<std::size_t>(PoseLandmarkIndex::COUNT);
}

int countMissingPoses(const FrameLandmarks* frames, std::size_t count) {
    return static_cast<int>(std::count_if(frames, frames + count, [](const FrameLandmarks& f) { return !hasCompletePose(f); }));
}

// Frame rate from the median gap between consecutive timestamps.
double estimateFps(const std::vector<FrameLandmarks>& frames) {
    std::vector<double> deltas;
    deltas.reserve(frames.size() - 1);
    for (std::size_t i = 0; i + 1 < frames.size(); ++i) {
        deltas.push_back(frames[i + 1].timestampSeconds - frames[i].timestampSeconds);
    }
    deltas = sorted(std::move(deltas));
    return 1.0 / deltas[deltas.size() / 2];
}

// Longest run of frames with a pose, allowing gaps of up to maxGapFrames inside it.
// Returns the first and the last index, both inclusive; of equally long runs, the earliest.
std::pair<std::size_t, std::size_t> longestSegment(const std::vector<std::size_t>& validIndices, int maxGapFrames) {
    std::vector<std::pair<std::size_t, std::size_t>> segments;
    std::size_t start = validIndices.front();
    std::size_t previous = start;
    for (std::size_t k = 1; k < validIndices.size(); ++k) {
        const std::size_t current = validIndices[k];
        if (static_cast<long long>(current - previous) - 1 > maxGapFrames) {
            segments.emplace_back(start, previous);
            start = current;
        }
        previous = current;
    }
    segments.emplace_back(start, previous);
    auto best = segments.front();
    for (const auto& s : segments) {
        if (s.second - s.first > best.second - best.first) best = s;
    }
    return best;
}

// One landmark's six coordinate series over the segment: gaps filled by the spline, then
// low-pass filtered. A coordinate that is missing or not finite counts as a gap.
FilteredLandmark filterLandmark(const Segment& frames, int index) {
    const auto series = [&](double (*selector)(const LandmarkSample&)) {
        std::vector<double> raw(frames.count);
        for (std::size_t i = 0; i < frames.count; ++i) {
            const std::vector<LandmarkSample>& landmarks = frames[i].landmarks;
            double value = kNaN;
            if (static_cast<std::size_t>(index) < landmarks.size()) {
                value = selector(landmarks[static_cast<std::size_t>(index)]);
                if (!std::isfinite(value)) value = kNaN;
            }
            raw[i] = value;
        }
        return ButterworthFilter::zeroPhase(CubicSpline::fill(raw));
    };
    FilteredLandmark result;
    result.normalizedX = series([](const LandmarkSample& s) { return s.normalized.x; });
    result.normalizedY = series([](const LandmarkSample& s) { return s.normalized.y; });
    result.normalizedZ = series([](const LandmarkSample& s) { return s.normalized.z; });
    result.worldX = series([](const LandmarkSample& s) { return s.world.x; });
    result.worldY = series([](const LandmarkSample& s) { return s.world.y; });
    result.worldZ = series([](const LandmarkSample& s) { return s.world.z; });
    return result;
}

WalkingDirection resolveDirection(const std::vector<double>& midHipX, WalkingDirection requested) {
    if (requested != WalkingDirection::Auto) return requested;
    const std::size_t lag = std::max<std::size_t>(1, midHipX.size() / 4);
    std::vector<double> displacements;
    for (std::size_t i = 0; i + lag < midHipX.size(); ++i) displacements.push_back(midHipX[i + lag] - midHipX[i]);
    displacements = sorted(std::move(displacements));
    const double median = displacements[displacements.size() / 2];
    if (median > 0.04) return WalkingDirection::LeftToRight;
    if (median < -0.04) return WalkingDirection::RightToLeft;
    return WalkingDirection::Unknown;
}

// How far the toe is ahead of the hip in the walking direction, in pixels.
std::vector<double> relativeSignal(const FilteredLandmark& foot, const FilteredLandmark& hip, double sign, double width) {
    std::vector<double> signal(foot.normalizedX.size());
    for (std::size_t i = 0; i < signal.size(); ++i) signal[i] = sign * (foot.normalizedX[i] - hip.normalizedX[i]) * width;
    return signal;
}

double angleDegrees(const Vec3& a, const Vec3& b) {
    const double denominator = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z) * std::sqrt(b.x * b.x + b.y * b.y + b.z * b.z);
    if (denominator < 1e-12) return kNaN;
    double cosine = (a.x * b.x + a.y * b.y + a.z * b.z) / denominator;
    if (cosine < -1.0) cosine = -1.0;
    if (cosine > 1.0) cosine = 1.0;
    return std::acos(cosine) * 180.0 / kPi;
}

// Experimental: knee flexion from world coordinates (a straight knee is about zero), and
// the signed angle between trunk and thigh in the picture, seen in the walking direction.
AngleSeries angles(std::size_t count, Side side, const Coordinates& coordinates, double directionSign) {
    const bool left = side == Side::Left;
    const FilteredLandmark& shoulder = coordinates.at(left ? PoseLandmarkIndex::LEFT_SHOULDER : PoseLandmarkIndex::RIGHT_SHOULDER);
    const FilteredLandmark& hip = coordinates.at(left ? PoseLandmarkIndex::LEFT_HIP : PoseLandmarkIndex::RIGHT_HIP);
    const FilteredLandmark& knee = coordinates.at(left ? PoseLandmarkIndex::LEFT_KNEE : PoseLandmarkIndex::RIGHT_KNEE);
    const FilteredLandmark& ankle = coordinates.at(left ? PoseLandmarkIndex::LEFT_ANKLE : PoseLandmarkIndex::RIGHT_ANKLE);
    AngleSeries result{std::vector<double>(count), std::vector<double>(count)};
    for (std::size_t i = 0; i < count; ++i) {
        const Vec3 hipVector{hip.worldX[i] - knee.worldX[i], hip.worldY[i] - knee.worldY[i], hip.worldZ[i] - knee.worldZ[i]};
        const Vec3 ankleVector{ankle.worldX[i] - knee.worldX[i], ankle.worldY[i] - knee.worldY[i], ankle.worldZ[i] - knee.worldZ[i]};
        result.knee[i] = 180.0 - angleDegrees(hipVector, ankleVector);

        const double trunkX = directionSign * (hip.normalizedX[i] - shoulder.normalizedX[i]);
        const double trunkY = hip.normalizedY[i] - shoulder.normalizedY[i];
        const double thighX = directionSign * (knee.normalizedX[i] - hip.normalizedX[i]);
        const double thighY = knee.normalizedY[i] - hip.normalizedY[i];
        const double cross = trunkX * thighY - trunkY * thighX;
        const double dot = trunkX * thighX + trunkY * thighY;
        result.hip[i] = std::atan2(-cross, dot) * 180.0 / kPi;
    }
    return result;
}

// Heel strikes at maxima of the signal, toe-offs at minima. Thresholds are fractions of the
// signal's own largest and smallest value. Heel strikes come first in the result.
std::vector<GaitEvent> detectEvents(const Segment& frames, Side side, const std::vector<double>& signal,
                                    double heelStrikeFraction, double toeOffFraction, int minimumDistance) {
    if (signal.empty()) return {};
    // Largest and smallest value; NaN if any sample is NaN, in which case no event is found.
    double maximum = signal[0];
    double minimum = signal[0];
    for (const double v : signal) {
        if (std::isnan(v)) {
            maximum = minimum = kNaN;
            break;
        }
        maximum = std::max(maximum, v);
        minimum = std::min(minimum, v);
    }
    if (maximum <= 0.0 || minimum >= 0.0) return {};
    std::vector<GaitEvent> events;
    for (const int local : PeakDetector::maxima(signal, maximum * heelStrikeFraction, minimumDistance)) {
        const FrameLandmarks& frame = frames[static_cast<std::size_t>(local)];
        events.push_back({frame.frameIndex, frame.timestampSeconds, side, GaitEventType::HeelStrike, signal[static_cast<std::size_t>(local)]});
    }
    for (const int local : PeakDetector::minima(signal, std::fabs(minimum) * toeOffFraction, minimumDistance)) {
        const FrameLandmarks& frame = frames[static_cast<std::size_t>(local)];
        events.push_back({frame.frameIndex, frame.timestampSeconds, side, GaitEventType::ToeOff, signal[static_cast<std::size_t>(local)]});
    }
    return events;
}

// Smallest and largest finite value in values[start..end], both inclusive.
std::optional<std::pair<double, double>> finiteRange(const std::vector<double>& values, std::size_t start, std::size_t end) {
    std::optional<std::pair<double, double>> range;
    for (std::size_t i = start; i <= end; ++i) {
        const double v = values[i];
        if (!std::isfinite(v)) continue;
        if (!range) {
            range = std::make_pair(v, v);
        } else {
            range->first = std::min(range->first, v);
            range->second = std::max(range->second, v);
        }
    }
    return range;
}

// One cycle per pair of consecutive heel strikes of this side that has a toe-off of the
// same side in between. Stance is heel strike to toe-off, swing is toe-off to the next heel
// strike, step is the other foot's previous heel strike to this heel strike, double support
// is this heel strike to the other foot's toe-off that follows it during stance.
std::vector<CycleMetrics> pairCycles(Side side, const std::vector<GaitEvent>& events, const Segment& frames,
                                     const AngleSeries& angles) {
    const Side other = side == Side::Left ? Side::Right : Side::Left;
    const auto pick = [&](Side wantedSide, GaitEventType wantedType) {
        std::vector<GaitEvent> picked;
        for (const GaitEvent& e : events) {
            if (e.side == wantedSide && e.type == wantedType) picked.push_back(e);
        }
        std::stable_sort(picked.begin(), picked.end(), [](const GaitEvent& a, const GaitEvent& b) { return a.frameIndex < b.frameIndex; });
        return picked;
    };
    const std::vector<GaitEvent> heelStrikes = pick(side, GaitEventType::HeelStrike);
    const std::vector<GaitEvent> toeOffs = pick(side, GaitEventType::ToeOff);
    const std::vector<GaitEvent> otherHeelStrikes = pick(other, GaitEventType::HeelStrike);
    const std::vector<GaitEvent> otherToeOffs = pick(other, GaitEventType::ToeOff);
    // Frame indices increase strictly, so the position of a frame is found by bisection.
    const auto frameToLocal = [&](int frameIndex) {
        const FrameLandmarks* found = std::lower_bound(frames.frames, frames.frames + frames.count, frameIndex,
                                                       [](const FrameLandmarks& f, int wanted) { return f.frameIndex < wanted; });
        return static_cast<std::size_t>(found - frames.frames);
    };

    std::vector<CycleMetrics> result;
    for (std::size_t cycle = 0; cycle + 1 < heelStrikes.size(); ++cycle) {
        const GaitEvent& heelStrike = heelStrikes[cycle];
        const GaitEvent& nextHeelStrike = heelStrikes[cycle + 1];
        const GaitEvent* toeOff = nullptr;
        for (const GaitEvent& e : toeOffs) {
            if (e.frameIndex > heelStrike.frameIndex && e.frameIndex < nextHeelStrike.frameIndex) {
                toeOff = &e;
                break;
            }
        }
        if (toeOff == nullptr) continue;
        const GaitEvent* precedingOtherHeel = nullptr;
        for (const GaitEvent& e : otherHeelStrikes) {
            if (e.frameIndex < heelStrike.frameIndex) precedingOtherHeel = &e;
        }
        const GaitEvent* followingOtherToe = nullptr;
        for (const GaitEvent& e : otherToeOffs) {
            if (e.frameIndex > heelStrike.frameIndex && e.frameIndex < toeOff->frameIndex) {
                followingOtherToe = &e;
                break;
            }
        }
        const std::size_t start = frameToLocal(heelStrike.frameIndex);
        const std::size_t end = frameToLocal(nextHeelStrike.frameIndex);
        const auto kneeRange = finiteRange(angles.knee, start, end);
        const auto hipRange = finiteRange(angles.hip, start, end);

        CycleMetrics metrics;
        metrics.cycleIndex = static_cast<int>(result.size()) + 1;
        metrics.side = side;
        metrics.heelStrikeSeconds = heelStrike.timestampSeconds;
        metrics.toeOffSeconds = toeOff->timestampSeconds;
        metrics.nextHeelStrikeSeconds = nextHeelStrike.timestampSeconds;
        metrics.stanceSeconds = toeOff->timestampSeconds - heelStrike.timestampSeconds;
        metrics.swingSeconds = nextHeelStrike.timestampSeconds - toeOff->timestampSeconds;
        if (precedingOtherHeel) metrics.stepSeconds = heelStrike.timestampSeconds - precedingOtherHeel->timestampSeconds;
        if (followingOtherToe) metrics.doubleSupportSeconds = followingOtherToe->timestampSeconds - heelStrike.timestampSeconds;
        if (kneeRange) {
            metrics.kneeFlexionMinDegrees = kneeRange->first;
            metrics.kneeFlexionMaxDegrees = kneeRange->second;
        }
        if (hipRange) {
            metrics.hipAngleMinDegrees = hipRange->first;
            metrics.hipAngleMaxDegrees = hipRange->second;
        }
        result.push_back(metrics);
    }
    return result;
}

double average(const std::vector<double>& values) {
    double sum = 0.0;
    for (const double v : values) sum += v;
    return sum / static_cast<double>(values.size());
}

std::optional<double> meanOrNull(const std::vector<double>& values) {
    if (values.empty()) return std::nullopt;
    return average(values);
}

std::optional<double> sampleStandardDeviation(const std::vector<double>& values) {
    if (values.size() < 2) return std::nullopt;
    const double mean = average(values);
    double sum = 0.0;
    for (const double v : values) sum += (v - mean) * (v - mean);
    return std::sqrt(sum / static_cast<double>(values.size() - 1));
}

// Difference between the sides as a percentage of their mean.
std::optional<double> asymmetry(const std::optional<double>& left, const std::optional<double>& right) {
    if (!left || !right) return std::nullopt;
    const double mean = (*left + *right) / 2.0;
    if (std::fabs(mean) < 1e-12) return std::nullopt;
    return std::fabs(*left - *right) / mean * 100.0;
}

SideSummary summarizeSide(Side side, const std::vector<CycleMetrics>& cycles) {
    std::vector<double> stance, swing, step, doubleSupport;
    for (const CycleMetrics& c : cycles) {
        stance.push_back(c.stanceSeconds);
        swing.push_back(c.swingSeconds);
        if (c.stepSeconds) step.push_back(*c.stepSeconds);
        if (c.doubleSupportSeconds) doubleSupport.push_back(*c.doubleSupportSeconds);
    }
    SideSummary summary;
    summary.side = side;
    summary.validCycles = static_cast<int>(cycles.size());
    summary.meanStanceSeconds = meanOrNull(stance);
    summary.meanSwingSeconds = meanOrNull(swing);
    summary.meanStepSeconds = meanOrNull(step);
    summary.meanDoubleSupportSeconds = meanOrNull(doubleSupport);
    summary.stanceStandardDeviation = sampleStandardDeviation(stance);
    summary.swingStandardDeviation = sampleStandardDeviation(swing);
    return summary;
}

GaitSummary summarize(const std::vector<CycleMetrics>& left, const std::vector<CycleMetrics>& right) {
    GaitSummary summary;
    summary.left = summarizeSide(Side::Left, left);
    summary.right = summarizeSide(Side::Right, right);
    summary.stanceAsymmetryPercent = asymmetry(summary.left.meanStanceSeconds, summary.right.meanStanceSeconds);
    summary.swingAsymmetryPercent = asymmetry(summary.left.meanSwingSeconds, summary.right.meanSwingSeconds);
    summary.stepAsymmetryPercent = asymmetry(summary.left.meanStepSeconds, summary.right.meanStepSeconds);
    return summary;
}

// Share of the required landmark observations whose visibility or presence is below threshold.
double lowVisibilityFraction(const Segment& frames, double threshold) {
    int observations = 0;
    int low = 0;
    for (std::size_t i = 0; i < frames.count; ++i) {
        const std::vector<LandmarkSample>& landmarks = frames[i].landmarks;
        for (const int index : kRequired) {
            if (static_cast<std::size_t>(index) >= landmarks.size()) continue;
            const LandmarkSample& landmark = landmarks[static_cast<std::size_t>(index)];
            ++observations;
            if (landmark.visibility < threshold || landmark.presence < threshold) ++low;
        }
    }
    return observations == 0 ? 1.0 : static_cast<double>(low) / observations;
}

// Report for a recording that cannot be analysed. range is the first and last source index
// of the segment, where one was chosen.
AnalysisReport failure(const std::vector<FrameLandmarks>& frames, const AnalysisConfig& config, AnalysisStatus status,
                       const std::string& warning, std::optional<double> fps = std::nullopt,
                       std::optional<std::pair<std::size_t, std::size_t>> range = std::nullopt) {
    AnalysisReport report;
    report.framesPerSecond = fps ? *fps : (frames.size() > 1 ? estimateFps(frames) : 0.0);
    report.direction = WalkingDirection::Unknown;
    report.config = config;
    report.quality.status = status;
    report.quality.sourceFrames = static_cast<int>(frames.size());
    report.quality.analyzedFrames = range ? static_cast<int>(range->second - range->first + 1) : 0;
    if (range) {
        report.quality.firstAnalyzedFrame = frames[range->first].frameIndex;
        report.quality.lastAnalyzedFrame = frames[range->second].frameIndex;
    }
    report.quality.missingPoseFrames = countMissingPoses(frames.data(), frames.size());
    report.quality.interpolatedPoseFrames = 0;
    report.quality.lowVisibilityFraction = 1.0;
    report.quality.warnings = {warning};
    return report;
}

}  // namespace

AnalysisReport GaitAnalyzer::analyze(const std::vector<FrameLandmarks>& sourceFrames, const AnalysisConfig& config) const {
    if (sourceFrames.size() < kMinimumFrames) {
        return failure(sourceFrames, config, AnalysisStatus::InsufficientData,
                       "The clip is too short for the paper's tenth-order filter.");
    }
    for (std::size_t i = 0; i + 1 < sourceFrames.size(); ++i) {
        const FrameLandmarks& a = sourceFrames[i];
        const FrameLandmarks& b = sourceFrames[i + 1];
        if (!(b.frameIndex > a.frameIndex && b.timestampSeconds > a.timestampSeconds)) {
            throw std::invalid_argument("Frames and timestamps must be strictly increasing");
        }
    }
    if (!(config.butterworthOrder == 10 && config.normalizedCutoff == 0.1752)) {
        throw std::invalid_argument("Paper mode requires a tenth-order filter with normalized cutoff 0.1752");
    }

    // 1. The longest continuous stretch with a pose; short gaps inside it are interpolated.
    const double fps = estimateFps(sourceFrames);
    const int maxGapFrames = std::max(1, roundToInt(fps * config.maximumInterpolatedGapSeconds));
    std::vector<std::size_t> validPoseIndices;
    for (std::size_t i = 0; i < sourceFrames.size(); ++i) {
        if (hasCompletePose(sourceFrames[i])) validPoseIndices.push_back(i);
    }
    if (validPoseIndices.size() < kMinimumFrames) {
        return failure(sourceFrames, config, AnalysisStatus::InsufficientData, "Too few frames contain a complete pose.", fps);
    }

    const std::pair<std::size_t, std::size_t> segmentRange = longestSegment(validPoseIndices, maxGapFrames);
    const Segment segment{sourceFrames.data() + segmentRange.first, segmentRange.second - segmentRange.first + 1};
    if (segment.count < kMinimumFrames) {
        return failure(sourceFrames, config, AnalysisStatus::InsufficientData,
                       "No continuous pose segment is long enough for filtering.", fps);
    }

    // 2 to 4. Spline-fill and filter every coordinate of the landmarks that are used.
    Coordinates coordinates;
    for (const int landmark : kRequired) coordinates.emplace(landmark, filterLandmark(segment, landmark));

    // 5. Walking direction from the hips' travel across the picture.
    const FilteredLandmark& leftHip = coordinates.at(PoseLandmarkIndex::LEFT_HIP);
    const FilteredLandmark& rightHip = coordinates.at(PoseLandmarkIndex::RIGHT_HIP);
    std::vector<double> midHipX(segment.count);
    for (std::size_t i = 0; i < segment.count; ++i) midHipX[i] = (leftHip.normalizedX[i] + rightHip.normalizedX[i]) / 2.0;
    const WalkingDirection direction = resolveDirection(midHipX, config.walkingDirection);
    if (direction == WalkingDirection::Unknown) {
        return failure(sourceFrames, config, AnalysisStatus::AmbiguousDirection,
                       "Walking direction is ambiguous. Choose a direction override and analyze again.", fps, segmentRange);
    }

    // 6. Toe position relative to the hip, positive in the walking direction, in pixels.
    const double directionSign = direction == WalkingDirection::LeftToRight ? 1.0 : -1.0;
    std::vector<int> widths(segment.count);
    for (std::size_t i = 0; i < segment.count; ++i) widths[i] = segment[i].imageWidth;
    std::sort(widths.begin(), widths.end());
    const double imageWidth = static_cast<double>(widths[segment.count / 2]);
    const std::vector<double> leftSignal =
        relativeSignal(coordinates.at(PoseLandmarkIndex::LEFT_FOOT_INDEX), leftHip, directionSign, imageWidth);
    const std::vector<double> rightSignal =
        relativeSignal(coordinates.at(PoseLandmarkIndex::RIGHT_FOOT_INDEX), rightHip, directionSign, imageWidth);

    const AngleSeries leftAngles = angles(segment.count, Side::Left, coordinates, directionSign);
    const AngleSeries rightAngles = angles(segment.count, Side::Right, coordinates, directionSign);

    // 7. Events, ordered by frame, left before right on the same frame.
    const int minimumDistance = std::max(1, roundToInt(fps * config.minimumEventSeparationSeconds));
    std::vector<GaitEvent> events =
        detectEvents(segment, Side::Left, leftSignal, config.leftHeelStrikeFraction, config.toeOffFraction, minimumDistance);
    const std::vector<GaitEvent> rightEvents =
        detectEvents(segment, Side::Right, rightSignal, config.rightHeelStrikeFraction, config.toeOffFraction, minimumDistance);
    events.insert(events.end(), rightEvents.begin(), rightEvents.end());
    std::stable_sort(events.begin(), events.end(), [](const GaitEvent& a, const GaitEvent& b) {
        if (a.frameIndex != b.frameIndex) return a.frameIndex < b.frameIndex;
        return static_cast<int>(a.side) < static_cast<int>(b.side);
    });

    // 8. Cycles, ordered by their first heel strike.
    const std::vector<CycleMetrics> leftCycles = pairCycles(Side::Left, events, segment, leftAngles);
    const std::vector<CycleMetrics> rightCycles = pairCycles(Side::Right, events, segment, rightAngles);
    std::vector<CycleMetrics> cycles = leftCycles;
    cycles.insert(cycles.end(), rightCycles.begin(), rightCycles.end());
    std::stable_sort(cycles.begin(), cycles.end(),
                     [](const CycleMetrics& a, const CycleMetrics& b) { return a.heelStrikeSeconds < b.heelStrikeSeconds; });

    const int missing = countMissingPoses(segment.frames, segment.count);
    const double lowVisibility = lowVisibilityFraction(segment, config.landmarkConfidence);
    const int minimumCycles = config.minimumCyclesPerSide;
    const bool enoughCycles = static_cast<int>(leftCycles.size()) >= minimumCycles && static_cast<int>(rightCycles.size()) >= minimumCycles;
    std::vector<std::string> warnings;
    if (missing > 0) warnings.push_back(std::to_string(missing) + " pose frames were restored with cubic spline interpolation.");
    if (lowVisibility > 0.20) {
        warnings.push_back("More than 20% of required landmark observations have low visibility; interpret angles cautiously.");
    }
    if (segmentRange.first > 0 || segmentRange.second < sourceFrames.size() - 1) {
        warnings.push_back("Unusable leading, trailing, or long-gap frames were excluded.");
    }
    if (!enoughCycles) {
        warnings.push_back("At least " + std::to_string(minimumCycles) + " complete cycles per side are required; record a longer side-view walk.");
    }
    warnings.push_back("Hip and knee angles are experimental and were not validated by the source paper.");

    AnalysisReport report;
    report.framesPerSecond = fps;
    report.direction = direction;
    report.config = config;

    report.frames.resize(segment.count);
    for (std::size_t local = 0; local < segment.count; ++local) {
        FrameAnalysis& frame = report.frames[local];
        frame.frameIndex = segment[local].frameIndex;
        frame.timestampSeconds = segment[local].timestampSeconds;
        frame.leftSignalPixels = leftSignal[local];
        frame.rightSignalPixels = rightSignal[local];
        frame.leftKneeFlexionDegrees = leftAngles.knee[local];
        frame.rightKneeFlexionDegrees = rightAngles.knee[local];
        frame.leftHipAngleDegrees = leftAngles.hip[local];
        frame.rightHipAngleDegrees = rightAngles.hip[local];
    }
    // Events are in frame order, as the frames are: mark each frame with its event types.
    std::size_t local = 0;
    for (const GaitEvent& event : events) {
        while (report.frames[local].frameIndex != event.frameIndex) ++local;
        std::vector<GaitEventType>& types = report.frames[local].events;
        if (std::find(types.begin(), types.end(), event.type) == types.end()) types.push_back(event.type);
    }

    report.quality.status = enoughCycles ? AnalysisStatus::Success : AnalysisStatus::InsufficientData;
    report.quality.sourceFrames = static_cast<int>(sourceFrames.size());
    report.quality.analyzedFrames = static_cast<int>(segment.count);
    report.quality.firstAnalyzedFrame = segment[0].frameIndex;
    report.quality.lastAnalyzedFrame = segment[segment.count - 1].frameIndex;
    report.quality.missingPoseFrames = countMissingPoses(sourceFrames.data(), sourceFrames.size());
    report.quality.interpolatedPoseFrames = missing;
    report.quality.lowVisibilityFraction = lowVisibility;
    report.quality.warnings = std::move(warnings);
    report.events = std::move(events);
    report.cycles = std::move(cycles);
    report.summary = summarize(leftCycles, rightCycles);
    return report;
}

}  // namespace gait
