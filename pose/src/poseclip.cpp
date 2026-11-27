#include "pose/poseclip.hpp"

#include <cstdint>
#include <stdexcept>

namespace pose {
namespace {

template <typename T>
void put(std::FILE* f, T value) {
    if (std::fwrite(&value, sizeof value, 1, f) != 1) throw std::runtime_error("write failed");
}

}  // namespace

void writePoseClip(std::FILE* f, const std::vector<ClipFrame>& frames, int width, int height, double fps) {
    if (std::fwrite("POSECLIP", 1, 8, f) != 8) throw std::runtime_error("write failed");
    put<std::int32_t>(f, 1);
    put<std::int32_t>(f, static_cast<std::int32_t>(frames.size()));
    put<std::int32_t>(f, width);
    put<std::int32_t>(f, height);
    put<double>(f, fps);
    for (const ClipFrame& r : frames) {
        const Result& p = r.result;
        put<std::int32_t>(f, r.index);
        put<std::int32_t>(f, (p.found ? 1 : 0) | (p.detectorRan ? 2 : 0) | (p.landmarkModelRan ? 4 : 0));
        put<double>(f, r.seconds);
        const float values[10] = {p.detectionScore, p.presenceScore, p.roi.cx, p.roi.cy, p.roi.width, p.roi.rotation,
                                  static_cast<float>(r.frameMs), static_cast<float>(p.detectorMs),
                                  static_cast<float>(p.landmarkMs), static_cast<float>(p.otherMs)};
        if (std::fwrite(values, sizeof values, 1, f) != 1) throw std::runtime_error("write failed");
        for (const auto* set : {&p.image, &p.world})
            for (const Landmark& lm : *set) {
                const float v[5] = {lm.x, lm.y, lm.z, lm.visibility, lm.presence};
                if (std::fwrite(v, sizeof v, 1, f) != 1) throw std::runtime_error("write failed");
            }
    }
}

}  // namespace pose
