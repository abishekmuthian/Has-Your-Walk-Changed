// Tests of the gait analyzer on synthetic walks, and of the reports for recordings that
// cannot be analysed.
#include <cmath>
#include <stdexcept>
#include <tuple>
#include <vector>

#include "check.hpp"
#include "gait/gait_analyzer.hpp"

using namespace gait;

namespace {

const double kPi = 3.14159265358979323846;

std::vector<LandmarkSample> landmarks(double hipX, double direction, double leftRelative, double rightRelative) {
    std::vector<LandmarkSample> points(PoseLandmarkIndex::COUNT, LandmarkSample{Vec3{hipX, 0.5, 0.0}, Vec3{0.0, 0.0, 0.0}, 1.0, 1.0});
    const auto set = [&](int index, double x, double y, Vec3 world) {
        points[index] = LandmarkSample{Vec3{x, y, 0.0}, world, 1.0, 1.0};
    };
    set(PoseLandmarkIndex::LEFT_SHOULDER, hipX, 0.30, Vec3{0.0, 0.5, 0.0});
    set(PoseLandmarkIndex::RIGHT_SHOULDER, hipX, 0.30, Vec3{0.0, 0.5, 0.0});
    set(PoseLandmarkIndex::LEFT_HIP, hipX, 0.50, Vec3{0.0, 0.0, 0.0});
    set(PoseLandmarkIndex::RIGHT_HIP, hipX, 0.50, Vec3{0.0, 0.0, 0.0});
    set(PoseLandmarkIndex::LEFT_KNEE, hipX + direction * leftRelative * 0.4, 0.68, Vec3{leftRelative, -0.4, 0.0});
    set(PoseLandmarkIndex::RIGHT_KNEE, hipX + direction * rightRelative * 0.4, 0.68, Vec3{rightRelative, -0.4, 0.0});
    set(PoseLandmarkIndex::LEFT_ANKLE, hipX + direction * leftRelative * 0.8, 0.86, Vec3{leftRelative * 1.5, -0.8, 0.0});
    set(PoseLandmarkIndex::RIGHT_ANKLE, hipX + direction * rightRelative * 0.8, 0.86, Vec3{rightRelative * 1.5, -0.8, 0.0});
    set(PoseLandmarkIndex::LEFT_FOOT_INDEX, hipX + direction * leftRelative, 0.90, Vec3{leftRelative * 2.0, -0.9, 0.0});
    set(PoseLandmarkIndex::RIGHT_FOOT_INDEX, hipX + direction * rightRelative, 0.90, Vec3{rightRelative * 2.0, -0.9, 0.0});
    return points;
}

// Eight seconds at 30 frames per second, one stride per second, legs half a cycle apart.
// stepPerFrame is the hips' travel across the picture per frame, as a share of its width.
// unevenness makes the strides differ in length (0 in the first tests: every stride alike).
std::vector<FrameLandmarks> syntheticWalk(double direction, int missingFrame = -1, int frameCount = 240, double stepPerFrame = 0.002,
                                          double unevenness = 0.0) {
    std::vector<FrameLandmarks> frames(frameCount);
    for (int frame = 0; frame < frameCount; ++frame) {
        const double hipX = direction > 0 ? 0.2 + frame * stepPerFrame : 0.8 - frame * stepPerFrame;
        const double phase = 2.0 * kPi * frame / 30.0 + unevenness * std::sin(2.0 * kPi * frame / 97.0);
        const double leftRelative = 0.09 * std::sin(phase);
        const double rightRelative = 0.09 * std::sin(phase + kPi);
        frames[frame].frameIndex = frame;
        frames[frame].timestampSeconds = frame / 30.0;
        frames[frame].imageWidth = 1280;
        frames[frame].imageHeight = 720;
        if (frame != missingFrame) frames[frame].landmarks = landmarks(hipX, direction, leftRelative, rightRelative);
    }
    return frames;
}

std::vector<std::tuple<int, Side, GaitEventType>> eventKeys(const AnalysisReport& report) {
    std::vector<std::tuple<int, Side, GaitEventType>> keys;
    for (const GaitEvent& e : report.events) keys.emplace_back(e.frameIndex, e.side, e.type);
    return keys;
}

}  // namespace

// Preserves time and computes the opposite-foot step time.
TEST(analyzer_preserves_time_and_computes_opposite_foot_step_time) {
    const AnalysisReport report = GaitAnalyzer().analyze(syntheticWalk(1.0, 100));

    CHECK(report.successful());
    CHECK(report.quality.interpolatedPoseFrames == 1);
    CHECK(report.cycles.size() >= 8);
    for (const CycleMetrics& cycle : report.cycles) {
        if (cycle.stepSeconds) CHECK(*cycle.stepSeconds >= 0.40 && *cycle.stepSeconds <= 0.60);
        const double stride = cycle.stanceSeconds + cycle.swingSeconds;
        CHECK(stride >= 0.90 && stride <= 1.10);
    }
}

// Walking direction normalisation produces equivalent event timing.
TEST(analyzer_walking_direction_normalization_produces_equivalent_event_timing) {
    const AnalysisReport forward = GaitAnalyzer().analyze(syntheticWalk(1.0));
    const AnalysisReport reverse = GaitAnalyzer().analyze(syntheticWalk(-1.0));

    CHECK(forward.direction == WalkingDirection::LeftToRight);
    CHECK(reverse.direction == WalkingDirection::RightToLeft);
    CHECK(!forward.events.empty());
    CHECK(eventKeys(forward) == eventKeys(reverse));
}

// The remaining tests were added in the C++ port.

TEST(analyzer_reports_a_clip_that_is_too_short) {
    const AnalysisReport report = GaitAnalyzer().analyze(syntheticWalk(1.0, -1, 33));
    CHECK(report.quality.status == AnalysisStatus::InsufficientData);
    CHECK(report.direction == WalkingDirection::Unknown);
    CHECK(report.quality.sourceFrames == 33);
    CHECK(report.quality.analyzedFrames == 0);
    CHECK(!report.quality.firstAnalyzedFrame);
    CHECK(!report.summary);
    CHECK(report.events.empty());
    CHECK_NEAR(30.0, report.framesPerSecond, 1e-9);
}

TEST(analyzer_reports_an_ambiguous_direction) {
    const AnalysisReport report = GaitAnalyzer().analyze(syntheticWalk(1.0, -1, 240, 0.0));  // walking on the spot
    CHECK(report.quality.status == AnalysisStatus::AmbiguousDirection);
    CHECK(report.quality.analyzedFrames == 240);
    CHECK(report.quality.firstAnalyzedFrame && *report.quality.firstAnalyzedFrame == 0);
    CHECK(report.quality.lastAnalyzedFrame && *report.quality.lastAnalyzedFrame == 239);

    AnalysisConfig config;
    config.walkingDirection = WalkingDirection::LeftToRight;
    CHECK(GaitAnalyzer().analyze(syntheticWalk(1.0, -1, 240, 0.0), config).successful());
}

TEST(analyzer_splits_at_a_gap_longer_than_a_fifth_of_a_second) {
    // At 30 frames per second a gap of 6 frames (0.2 s) is filled, a gap of 7 splits the walk.
    std::vector<FrameLandmarks> frames = syntheticWalk(1.0);
    for (int frame = 60; frame < 66; ++frame) frames[frame].landmarks.clear();
    AnalysisReport report = GaitAnalyzer().analyze(frames);
    CHECK(report.quality.analyzedFrames == 240);
    CHECK(report.quality.interpolatedPoseFrames == 6);

    frames[66].landmarks.clear();
    report = GaitAnalyzer().analyze(frames);
    CHECK(report.quality.firstAnalyzedFrame && *report.quality.firstAnalyzedFrame == 67);
    CHECK(report.quality.analyzedFrames == 173);
    CHECK(report.quality.interpolatedPoseFrames == 0);
    CHECK(report.quality.missingPoseFrames == 7);
}

TEST(analyzer_refuses_timestamps_that_do_not_increase) {
    std::vector<FrameLandmarks> frames = syntheticWalk(1.0);
    frames[50].timestampSeconds = frames[49].timestampSeconds;
    CHECK_THROWS(GaitAnalyzer().analyze(frames), std::invalid_argument);
}

TEST(analyzer_refuses_another_filter_than_the_papers) {
    AnalysisConfig config;
    config.normalizedCutoff = 0.2;
    CHECK_THROWS(GaitAnalyzer().analyze(syntheticWalk(1.0), config), std::invalid_argument);
}

TEST(analyzer_frames_carry_the_event_types) {
    const AnalysisReport report = GaitAnalyzer().analyze(syntheticWalk(1.0));
    std::size_t marked = 0;
    for (const FrameAnalysis& frame : report.frames) marked += frame.events.size();
    CHECK(report.frames.size() == 240);
    // In this walk the left heel strike and the right toe-off fall on the same frame, and so on.
    CHECK(marked == report.events.size());
    // A straight leg in world coordinates would be 0 degrees; the synthetic knee is always bent.
    for (const FrameAnalysis& frame : report.frames) CHECK(frame.leftKneeFlexionDegrees >= 0.0 && frame.leftKneeFlexionDegrees <= 180.0);
}

// A posture held still while the hips travel: the filter leaves constants and straight lines
// as they are, so the angles must come out as the geometry says. Knee: thigh straight down,
// shank 45 degrees forward of straight. Hip: thigh 45 degrees forward of the upright trunk.
TEST(analyzer_angles_follow_the_geometry) {
    for (const double direction : {1.0, -1.0}) {
        std::vector<FrameLandmarks> frames(120);
        for (int frame = 0; frame < 120; ++frame) {
            const double hipX = 0.5 + direction * (frame - 60) * 0.004;
            std::vector<LandmarkSample> points(PoseLandmarkIndex::COUNT, LandmarkSample{Vec3{hipX, 0.5, 0.0}, Vec3{}, 1.0, 1.0});
            for (const int offset : {0, 1}) {  // left, right
                points[PoseLandmarkIndex::LEFT_SHOULDER + offset] = LandmarkSample{Vec3{hipX, 0.3, 0.0}, Vec3{0.0, 0.5, 0.0}, 1.0, 1.0};
                points[PoseLandmarkIndex::LEFT_HIP + offset] = LandmarkSample{Vec3{hipX, 0.5, 0.0}, Vec3{0.0, 0.0, 0.0}, 1.0, 1.0};
                points[PoseLandmarkIndex::LEFT_KNEE + offset] = LandmarkSample{Vec3{hipX + direction * 0.1, 0.6, 0.0}, Vec3{0.0, -0.4, 0.0}, 1.0, 1.0};
                points[PoseLandmarkIndex::LEFT_ANKLE + offset] = LandmarkSample{Vec3{hipX, 0.8, 0.0}, Vec3{0.3, -0.7, 0.0}, 1.0, 1.0};
            }
            frames[frame].frameIndex = frame;
            frames[frame].timestampSeconds = frame / 25.0;
            frames[frame].imageWidth = 1920;
            frames[frame].imageHeight = 1080;
            frames[frame].landmarks = points;
        }
        const AnalysisReport report = GaitAnalyzer().analyze(frames);
        CHECK(report.direction == (direction > 0 ? WalkingDirection::LeftToRight : WalkingDirection::RightToLeft));
        CHECK(report.quality.status == AnalysisStatus::InsufficientData);  // feet do not move: no events
        CHECK(report.events.empty());
        CHECK(report.frames.size() == 120);
        for (const FrameAnalysis& frame : report.frames) {
            CHECK_NEAR(45.0, frame.leftKneeFlexionDegrees, 1e-9);
            CHECK_NEAR(45.0, frame.rightKneeFlexionDegrees, 1e-9);
            CHECK_NEAR(45.0, frame.leftHipAngleDegrees, 1e-9);
            CHECK_NEAR(45.0, frame.rightHipAngleDegrees, 1e-9);
            CHECK_NEAR(0.0, frame.leftSignalPixels, 1e-9);
        }
    }
}

// The summary must be the plain statistics of the cycles in the same report: means, sample
// standard deviations (n - 1) and asymmetry as a percentage of the mean of both sides.
TEST(analyzer_summary_is_the_statistics_of_its_cycles) {
    const AnalysisReport report = GaitAnalyzer().analyze(syntheticWalk(1.0, -1, 300, 0.002, 0.9));
    CHECK(report.successful());
    CHECK(report.summary.has_value());
    if (!report.summary) return;
    double means[2][2] = {};  // [side][stance, swing]
    for (const Side side : {Side::Left, Side::Right}) {
        std::vector<double> stance, swing, step;
        for (const CycleMetrics& cycle : report.cycles) {
            if (cycle.side != side) continue;
            stance.push_back(cycle.stanceSeconds);
            swing.push_back(cycle.swingSeconds);
            if (cycle.stepSeconds) step.push_back(*cycle.stepSeconds);
        }
        const auto mean = [](const std::vector<double>& v) {
            double sum = 0.0;
            for (const double x : v) sum += x;
            return sum / v.size();
        };
        const auto deviation = [&](const std::vector<double>& v) {
            double sum = 0.0;
            for (const double x : v) sum += (x - mean(v)) * (x - mean(v));
            return std::sqrt(sum / (v.size() - 1));
        };
        const SideSummary& summary = side == Side::Left ? report.summary->left : report.summary->right;
        CHECK(stance.size() >= 3);
        CHECK(summary.validCycles == static_cast<int>(stance.size()));
        CHECK(deviation(stance) > 0.01);  // the strides really differ, or this test says nothing
        CHECK_NEAR(mean(stance), summary.meanStanceSeconds.value_or(-1.0), 1e-12);
        CHECK_NEAR(mean(swing), summary.meanSwingSeconds.value_or(-1.0), 1e-12);
        CHECK_NEAR(mean(step), summary.meanStepSeconds.value_or(-1.0), 1e-12);
        CHECK_NEAR(deviation(stance), summary.stanceStandardDeviation.value_or(-1.0), 1e-12);
        CHECK_NEAR(deviation(swing), summary.swingStandardDeviation.value_or(-1.0), 1e-12);
        means[side == Side::Left ? 0 : 1][0] = mean(stance);
        means[side == Side::Left ? 0 : 1][1] = mean(swing);
    }
    const auto asymmetry = [](double left, double right) { return std::fabs(left - right) / ((left + right) / 2.0) * 100.0; };
    CHECK_NEAR(asymmetry(means[0][0], means[1][0]), report.summary->stanceAsymmetryPercent.value_or(-1.0), 1e-9);
    CHECK_NEAR(asymmetry(means[0][1], means[1][1]), report.summary->swingAsymmetryPercent.value_or(-1.0), 1e-9);
}
