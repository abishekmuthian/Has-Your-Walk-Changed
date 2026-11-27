// Gait reports as JSON, in the field names of the reference reports. Shared by
// tests/gait_report and apps/analyse (gait-analyse). Numbers have 17 significant digits, which
// is enough to give back the same double; NaN, infinity and absent values become null.
#pragma once

#include <cstdio>
#include <optional>
#include <string>

#include "gait/crossings.hpp"
#include "gait/models.hpp"

namespace gait::json {

const char* name(Side side);
const char* name(GaitEventType type);
const char* name(WalkingDirection direction);
const char* name(AnalysisStatus status);

void number(std::FILE* out, double value);
void number(std::FILE* out, const std::optional<double>& value);
void number(std::FILE* out, const std::optional<int>& value);
void string(std::FILE* out, const std::string& text);

// One report as a JSON object, laid out over a few lines.
void report(std::FILE* out, const AnalysisReport& r);

// One assessed crossing as a JSON object; spans are given as positions in the frame vector.
// The full report of the side-on part is included when there is one.
void crossing(std::FILE* out, const CrossingAssessment& c);

}  // namespace gait::json
