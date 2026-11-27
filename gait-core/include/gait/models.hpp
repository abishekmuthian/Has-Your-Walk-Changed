// Data types of the gait analysis. Values that may be missing are std::optional.
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace gait {

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct LandmarkSample {
    Vec3 normalized;  // picture coordinates, 0..1 across the width and the height
    Vec3 world;       // metres, origin between the hips
    double visibility = 0.0;
    double presence = 0.0;
};

struct FrameLandmarks {
    int frameIndex = 0;
    double timestampSeconds = 0.0;
    int imageWidth = 0;
    int imageHeight = 0;
    // The 33 pose landmarks. Empty means no pose was found in this frame.
    std::vector<LandmarkSample> landmarks;
};

enum class Side { Left, Right };
enum class GaitEventType { HeelStrike, ToeOff };
enum class WalkingDirection { Auto, LeftToRight, RightToLeft, Unknown };
enum class AnalysisStatus { Success, InsufficientData, AmbiguousDirection };

// Defaults are the paper's values. Do not tune them silently.
struct AnalysisConfig {
    double landmarkConfidence = 0.5;
    int butterworthOrder = 10;
    double normalizedCutoff = 0.1752;
    double minimumEventSeparationSeconds = 0.8;
    double leftHeelStrikeFraction = 0.35;
    double rightHeelStrikeFraction = 0.46;
    double toeOffFraction = 0.18;
    double maximumInterpolatedGapSeconds = 0.20;
    int minimumCyclesPerSide = 2;
    WalkingDirection walkingDirection = WalkingDirection::Auto;
};

struct GaitEvent {
    int frameIndex = 0;
    double timestampSeconds = 0.0;
    Side side = Side::Left;
    GaitEventType type = GaitEventType::HeelStrike;
    double signalPixels = 0.0;
};

struct CycleMetrics {
    int cycleIndex = 0;
    Side side = Side::Left;
    double heelStrikeSeconds = 0.0;
    double toeOffSeconds = 0.0;
    double nextHeelStrikeSeconds = 0.0;
    double stanceSeconds = 0.0;
    double swingSeconds = 0.0;
    std::optional<double> stepSeconds;
    std::optional<double> doubleSupportSeconds;
    std::optional<double> kneeFlexionMinDegrees;
    std::optional<double> kneeFlexionMaxDegrees;
    std::optional<double> hipAngleMinDegrees;
    std::optional<double> hipAngleMaxDegrees;
};

struct SideSummary {
    Side side = Side::Left;
    int validCycles = 0;
    std::optional<double> meanStanceSeconds;
    std::optional<double> meanSwingSeconds;
    std::optional<double> meanStepSeconds;
    std::optional<double> meanDoubleSupportSeconds;
    std::optional<double> stanceStandardDeviation;
    std::optional<double> swingStandardDeviation;
};

struct GaitSummary {
    SideSummary left;
    SideSummary right;
    std::optional<double> stanceAsymmetryPercent;
    std::optional<double> swingAsymmetryPercent;
    std::optional<double> stepAsymmetryPercent;
};

struct FrameAnalysis {
    int frameIndex = 0;
    double timestampSeconds = 0.0;
    double leftSignalPixels = 0.0;
    double rightSignalPixels = 0.0;
    // Angles are NaN where they cannot be computed (a limb of zero length).
    double leftKneeFlexionDegrees = 0.0;
    double rightKneeFlexionDegrees = 0.0;
    double leftHipAngleDegrees = 0.0;
    double rightHipAngleDegrees = 0.0;
    // Event types on this frame, each at most once, in order of first appearance.
    std::vector<GaitEventType> events;
};

struct QualityReport {
    AnalysisStatus status = AnalysisStatus::InsufficientData;
    int sourceFrames = 0;
    int analyzedFrames = 0;
    std::optional<int> firstAnalyzedFrame;
    std::optional<int> lastAnalyzedFrame;
    int missingPoseFrames = 0;
    int interpolatedPoseFrames = 0;
    double lowVisibilityFraction = 0.0;
    std::vector<std::string> warnings;
};

struct AnalysisReport {
    int schemaVersion = 1;
    double framesPerSecond = 0.0;
    WalkingDirection direction = WalkingDirection::Unknown;
    AnalysisConfig config;
    QualityReport quality;
    std::vector<GaitEvent> events;
    std::vector<CycleMetrics> cycles;
    std::vector<FrameAnalysis> frames;
    std::optional<GaitSummary> summary;

    bool successful() const { return quality.status == AnalysisStatus::Success; }
};

namespace PoseLandmarkIndex {
constexpr int LEFT_SHOULDER = 11;
constexpr int RIGHT_SHOULDER = 12;
constexpr int LEFT_HIP = 23;
constexpr int RIGHT_HIP = 24;
constexpr int LEFT_KNEE = 25;
constexpr int RIGHT_KNEE = 26;
constexpr int LEFT_ANKLE = 27;
constexpr int RIGHT_ANKLE = 28;
constexpr int LEFT_FOOT_INDEX = 31;
constexpr int RIGHT_FOOT_INDEX = 32;
constexpr int COUNT = 33;
}  // namespace PoseLandmarkIndex

}  // namespace gait
