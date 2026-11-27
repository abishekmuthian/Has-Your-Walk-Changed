#include "video/ffmpeg_util.hpp"

#include <cstdarg>
#include <cstdio>

extern "C" {
#include <libavutil/error.h>
#include <libavutil/log.h>
}

namespace video {

std::string maskCredentials(std::string s) {
    size_t pos = 0;
    while ((pos = s.find("://", pos)) != std::string::npos) {
        pos += 3;
        size_t end = s.find_first_of("/ \t\r\n'\"", pos);
        size_t at = s.rfind('@', end == std::string::npos ? s.size() - 1 : end);
        if (at != std::string::npos && at >= pos && (end == std::string::npos || at < end))
            s.replace(pos, at - pos, "***:***");
    }
    return s;
}

std::string errorText(int err) {
    char buf[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(err, buf, sizeof buf);
    return buf;
}

namespace {

LineSink g_sink = nullptr;

void logMasked(void* avcl, int level, const char* fmt, va_list args) {
    if (level > av_log_get_level()) return;
    static int printPrefix = 1;
    char line[1024];
    av_log_format_line(avcl, level, fmt, args, line, sizeof line, &printPrefix);
    const std::string masked = maskCredentials(line);
    if (g_sink) g_sink(masked.c_str());
    else std::fputs(masked.c_str(), stderr);
}

}  // namespace

void useMaskedLogging(LineSink sink) {
    g_sink = sink;
    av_log_set_callback(logMasked);
}

}  // namespace video
