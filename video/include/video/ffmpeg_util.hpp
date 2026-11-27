// Small helpers around our FFmpeg build, shared by the programs that read camera video.
#pragma once

#include <string>

namespace video {

// Replace "user:password@" in any address inside s with "***:***@".
std::string maskCredentials(std::string s);

// FFmpeg's error code as text.
std::string errorText(int err);

// Send FFmpeg's own messages through maskCredentials (they can quote the camera address),
// one whole line at a time, to `sink` (default: standard error).
using LineSink = void (*)(const char* line);
void useMaskedLogging(LineSink sink = nullptr);

}  // namespace video
