// Moved here from tests/gait_report (step 7) so that gait-analyse writes the same reports.
#include "gait/report_json.hpp"

#include <cmath>

namespace gait::json {
namespace {

void field(std::FILE* out, const char* key, double value, const char* end = ",") {
    std::fprintf(out, "\"%s\":", key);
    number(out, value);
    std::fputs(end, out);
}
void field(std::FILE* out, const char* key, const std::optional<double>& value, const char* end = ",") {
    std::fprintf(out, "\"%s\":", key);
    number(out, value);
    std::fputs(end, out);
}

void side(std::FILE* out, const char* key, const SideSummary& s) {
    std::fprintf(out, "\"%s\":{\"side\":\"%s\",\"validCycles\":%d,", key, name(s.side), s.validCycles);
    field(out, "meanStanceSeconds", s.meanStanceSeconds);
    field(out, "meanSwingSeconds", s.meanSwingSeconds);
    field(out, "meanStepSeconds", s.meanStepSeconds);
    field(out, "meanDoubleSupportSeconds", s.meanDoubleSupportSeconds);
    field(out, "stanceStandardDeviation", s.stanceStandardDeviation);
    field(out, "swingStandardDeviation", s.swingStandardDeviation, "},");
}

void span(std::FILE* out, const char* key, const std::optional<FrameSpan>& s) {
    if (s) std::fprintf(out, "\"%s\":[%d,%d],", key, s->first, s->last);
    else std::fprintf(out, "\"%s\":null,", key);
}

}  // namespace

const char* name(Side side) { return side == Side::Left ? "LEFT" : "RIGHT"; }
const char* name(GaitEventType type) { return type == GaitEventType::HeelStrike ? "HEEL_STRIKE" : "TOE_OFF"; }
const char* name(WalkingDirection direction) {
    switch (direction) {
        case WalkingDirection::Auto: return "AUTO";
        case WalkingDirection::LeftToRight: return "LEFT_TO_RIGHT";
        case WalkingDirection::RightToLeft: return "RIGHT_TO_LEFT";
        default: return "UNKNOWN";
    }
}
const char* name(AnalysisStatus status) {
    switch (status) {
        case AnalysisStatus::Success: return "SUCCESS";
        case AnalysisStatus::InsufficientData: return "INSUFFICIENT_DATA";
        default: return "AMBIGUOUS_DIRECTION";
    }
}

void number(std::FILE* out, double value) {
    if (std::isfinite(value)) std::fprintf(out, "%.17g", value);
    else std::fputs("null", out);
}
void number(std::FILE* out, const std::optional<double>& value) {
    if (value) number(out, *value);
    else std::fputs("null", out);
}
void number(std::FILE* out, const std::optional<int>& value) {
    if (value) std::fprintf(out, "%d", *value);
    else std::fputs("null", out);
}

void string(std::FILE* out, const std::string& text) {
    std::fputc('"', out);
    for (const char ch : text) {
        if (ch == '"' || ch == '\\') std::fprintf(out, "\\%c", ch);
        else if (static_cast<unsigned char>(ch) < 0x20) std::fprintf(out, "\\u%04x", ch);
        else std::fputc(ch, out);
    }
    std::fputc('"', out);
}

void report(std::FILE* out, const AnalysisReport& r) {
    const QualityReport& q = r.quality;
    std::fprintf(out, "{\"schemaVersion\":%d,", r.schemaVersion);
    field(out, "framesPerSecond", r.framesPerSecond);
    std::fprintf(out, "\"direction\":\"%s\",", name(r.direction));
    std::fprintf(out, "\"quality\":{\"status\":\"%s\",\"sourceFrames\":%d,\"analyzedFrames\":%d,", name(q.status), q.sourceFrames, q.analyzedFrames);
    std::fputs("\"firstAnalyzedFrame\":", out);
    number(out, q.firstAnalyzedFrame);
    std::fputs(",\"lastAnalyzedFrame\":", out);
    number(out, q.lastAnalyzedFrame);
    std::fprintf(out, ",\"missingPoseFrames\":%d,\"interpolatedPoseFrames\":%d,", q.missingPoseFrames, q.interpolatedPoseFrames);
    field(out, "lowVisibilityFraction", q.lowVisibilityFraction);
    std::fputs("\"warnings\":[", out);
    for (std::size_t i = 0; i < q.warnings.size(); ++i) {
        if (i) std::fputc(',', out);
        string(out, q.warnings[i]);
    }
    std::fputs("]},\n  \"events\":[", out);
    for (std::size_t i = 0; i < r.events.size(); ++i) {
        const GaitEvent& e = r.events[i];
        std::fprintf(out, "%s\n   {\"frameIndex\":%d,", i ? "," : "", e.frameIndex);
        field(out, "timestampSeconds", e.timestampSeconds);
        std::fprintf(out, "\"side\":\"%s\",\"type\":\"%s\",", name(e.side), name(e.type));
        field(out, "signalPixels", e.signalPixels, "}");
    }
    std::fputs("],\n  \"cycles\":[", out);
    for (std::size_t i = 0; i < r.cycles.size(); ++i) {
        const CycleMetrics& c = r.cycles[i];
        std::fprintf(out, "%s\n   {\"cycleIndex\":%d,\"side\":\"%s\",", i ? "," : "", c.cycleIndex, name(c.side));
        field(out, "heelStrikeSeconds", c.heelStrikeSeconds);
        field(out, "toeOffSeconds", c.toeOffSeconds);
        field(out, "nextHeelStrikeSeconds", c.nextHeelStrikeSeconds);
        field(out, "stanceSeconds", c.stanceSeconds);
        field(out, "swingSeconds", c.swingSeconds);
        field(out, "stepSeconds", c.stepSeconds);
        field(out, "doubleSupportSeconds", c.doubleSupportSeconds);
        field(out, "kneeFlexionMinDegrees", c.kneeFlexionMinDegrees);
        field(out, "kneeFlexionMaxDegrees", c.kneeFlexionMaxDegrees);
        field(out, "hipAngleMinDegrees", c.hipAngleMinDegrees);
        field(out, "hipAngleMaxDegrees", c.hipAngleMaxDegrees, "}");
    }
    std::fputs("],\n  \"frames\":[", out);
    for (std::size_t i = 0; i < r.frames.size(); ++i) {
        const FrameAnalysis& f = r.frames[i];
        std::fprintf(out, "%s\n   {\"frameIndex\":%d,", i ? "," : "", f.frameIndex);
        field(out, "timestampSeconds", f.timestampSeconds);
        field(out, "leftSignalPixels", f.leftSignalPixels);
        field(out, "rightSignalPixels", f.rightSignalPixels);
        field(out, "leftKneeFlexionDegrees", f.leftKneeFlexionDegrees);
        field(out, "rightKneeFlexionDegrees", f.rightKneeFlexionDegrees);
        field(out, "leftHipAngleDegrees", f.leftHipAngleDegrees);
        field(out, "rightHipAngleDegrees", f.rightHipAngleDegrees);
        std::fputs("\"events\":[", out);
        for (std::size_t k = 0; k < f.events.size(); ++k) std::fprintf(out, "%s\"%s\"", k ? "," : "", name(f.events[k]));
        std::fputs("]}", out);
    }
    std::fputs("],\n  \"summary\":", out);
    if (r.summary) {
        std::fputc('{', out);
        side(out, "left", r.summary->left);
        side(out, "right", r.summary->right);
        field(out, "stanceAsymmetryPercent", r.summary->stanceAsymmetryPercent);
        field(out, "swingAsymmetryPercent", r.summary->swingAsymmetryPercent);
        field(out, "stepAsymmetryPercent", r.summary->stepAsymmetryPercent, "}");
    } else {
        std::fputs("null", out);
    }
    std::fputc('}', out);
}

void crossing(std::FILE* out, const CrossingAssessment& c) {
    const Crossing& x = c.crossing;
    std::fputc('{', out);
    span(out, "whole", x.whole);
    span(out, "sideOn", x.sideOn);
    std::fprintf(out, "\"direction\":\"%s\",", name(x.direction));
    field(out, "travel", x.travel);
    field(out, "legVisibility", x.legVisibility);
    field(out, "bodySpeed", c.bodySpeed);
    std::fprintf(out, "\"cyclesLeft\":%d,\"cyclesRight\":%d,\"heelStrikesAlternate\":%s,\"passes\":%s,\"rejectedBecause\":[", c.cyclesLeft,
                 c.cyclesRight, c.heelStrikesAlternate ? "true" : "false", c.passes ? "true" : "false");
    for (std::size_t i = 0; i < c.rejectedBecause.size(); ++i) {
        if (i) std::fputc(',', out);
        string(out, c.rejectedBecause[i]);
    }
    std::fputs("],\"leftOutCycles\":[", out);
    for (std::size_t i = 0; i < c.leftOutCycles.size(); ++i) std::fprintf(out, "%s%d", i ? "," : "", c.leftOutCycles[i]);
    std::fputs("],\n  \"report\":", out);
    if (c.report) report(out, *c.report);
    else std::fputs("null", out);
    std::fputc('}', out);
}

}  // namespace gait::json
