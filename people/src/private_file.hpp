// Shared by people.cpp and crossing_store.cpp.
#pragma once

#include <string>

namespace people {

// Replace a file in one step, readable by its owner only. The data is on the disk before the
// old file goes, so a power cut leaves the old or the new content.
// Throws std::runtime_error.
void writePrivate(const std::string& path, const std::string& data);

// Numbers in the files are hexadecimal floating point (%a): QNX's strtod is one unit in the last
// place off for about a quarter of decimal numbers with 17 digits (measured Nov 25, 2026), so
// decimals would drift with every restart. Hexadecimal comes back exactly.
std::string exactText(double v);
// A whole word as a finite number, hexadecimal or decimal.
bool parseNumber(const std::string& s, double& v);

}  // namespace people
