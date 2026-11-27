// The .poseclip file: pose landmarks of every frame of a clip, as tests/pose_clip writes them
// and prototype/check_pose_clip.py reads them. Moved out of tests/pose_clip so that
// apps/analyse (gait-analyse) writes the same format.
//
// Little-endian: "POSECLIP", int32 version (1), int32 frames, int32 width, int32 height,
// float64 fps; then per frame
//   int32 frame index, int32 flags (1 pose found, 2 detector ran, 4 landmark model ran),
//   float64 timestamp in seconds, float32 detection score, float32 presence score,
//   float32 region centre x, centre y, side, rotation (pixels, radians),
//   float32 milliseconds: get the frame, detector, landmark model, everything else,
//   33 x 5 float32 picture landmarks (x y z visibility presence, normalised),
//   33 x 5 float32 world landmarks (metres).
#pragma once

#include <cstdio>
#include <vector>

#include "pose/pose_tracker.hpp"

namespace pose {

struct ClipFrame {
    int index = 0;
    double seconds = 0;
    double frameMs = 0;  // time to get the frame (decode and convert, or read)
    Result result;
};

// Throws std::runtime_error if writing fails.
void writePoseClip(std::FILE* out, const std::vector<ClipFrame>& frames, int width, int height, double fps);

}  // namespace pose
