// Picture and region types shared by the person detector and the pose tracker.
#pragma once

#include <cstdint>

namespace pose {

// A square region of the picture, possibly rotated. Pixels; rotation in radians, clockwise.
struct Roi {
    float cx = 0, cy = 0, width = 0, height = 0, rotation = 0;
};

// 8-bit RGB picture, rows `stride` bytes apart. Not owned.
struct ImageView {
    const std::uint8_t* rgb = nullptr;
    int width = 0, height = 0, stride = 0;
};

}  // namespace pose
