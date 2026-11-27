// face_clip: the face models over recorded clips on QNX, for comparison with the same models
// on the host (prototype/check_faces.py).
//
// Usage: face_clip DETECTOR.tflite RECOGNISER.tflite OUT.faces VIDEO POSECLIP [VIDEO POSECLIP ...]
//   One record per frame with a face: int32 video number, int32 frame, float32 score, eye
//   distance, turn, box width, the 5 points (x y), then 128 signature numbers (all zero if the
//   face is not usable, see face::Limits). OUT.faces holds signatures: personal data.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" {
#include <libavutil/log.h>
}

#include "face/face.hpp"
#include "video/file_reader.hpp"

namespace {
using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

// The picture landmarks and pose flag of every frame, from a .poseclip (pose/poseclip.hpp).
struct Poses {
    std::vector<bool> valid;
    std::vector<std::vector<pose::Landmark>> image;
};
Poses readPoses(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) throw std::runtime_error("cannot read " + path);
    char head[32];
    Poses p;
    std::int32_t frames = 0;
    if (std::fread(head, 1, sizeof head, f) != sizeof head || std::memcmp(head, "POSECLIP", 8) != 0) { std::fclose(f); throw std::runtime_error("not a pose clip: " + path); }
    std::memcpy(&frames, head + 12, 4);
    const std::size_t kRecord = 4 + 4 + 8 + 4 + 4 + 16 + 16 + 2 * 33 * 5 * 4;
    std::vector<char> rec(kRecord);
    for (std::int32_t i = 0; i < frames; ++i) {
        if (std::fread(rec.data(), 1, kRecord, f) != kRecord) { std::fclose(f); throw std::runtime_error("short pose clip: " + path); }
        std::int32_t flags;
        std::memcpy(&flags, rec.data() + 4, 4);
        float v[33 * 5];
        std::memcpy(v, rec.data() + 56, sizeof v);
        std::vector<pose::Landmark> lm(33);
        for (int k = 0; k < 33; ++k) { lm[k].x = v[5 * k]; lm[k].y = v[5 * k + 1]; }
        p.valid.push_back((flags & 1) != 0);
        p.image.push_back(std::move(lm));
    }
    std::fclose(f);
    return p;
}

int run(int argc, char** argv) {
    if (argc < 6 || argc % 2 != 0) { std::fprintf(stderr, "usage: face_clip DETECTOR.tflite RECOGNISER.tflite OUT.faces VIDEO POSECLIP [VIDEO POSECLIP ...]\n"); return 2; }
    av_log_set_level(AV_LOG_ERROR);
    const Clock::time_point start = Clock::now();
    face::FaceReader reader(argv[1], argv[2]);
    std::fprintf(stderr, "models loaded in %.0f ms\n", msSince(start));
    std::FILE* out = std::fopen(argv[3], "wb");
    if (!out) throw std::runtime_error("cannot write the output");
    double detectMs = 0, signMs = 0;
    long detects = 0, signs = 0, faces = 0, frames = 0;
    for (int a = 4; a + 1 < argc; a += 2) {
        const Poses poses = readPoses(argv[a + 1]);
        video::FileReader video(argv[a]);
        std::vector<std::uint8_t> rgb;
        std::vector<float> chip;
        for (std::size_t i = 0; i < poses.valid.size() && video.next(rgb); ++i) {
            ++frames;
            if (!poses.valid[i]) continue;
            const pose::ImageView view{rgb.data(), video.width(), video.height(), video.width() * 3};
            face::Face f;
            Clock::time_point t = Clock::now();
            const bool found = reader.find(view, face::headRegion(poses.image[i].data(), view.width, view.height), f);
            detectMs += msSince(t);
            ++detects;
            if (!found) continue;
            ++faces;
            face::Signature s{};
            if (face::usable(f)) {
                t = Clock::now();
                reader.chip(view, f, chip);
                s = reader.signature(chip);
                signMs += msSince(t);
                ++signs;
            }
            const std::int32_t id[2] = {(a - 4) / 2, static_cast<std::int32_t>(i)};
            float v[14] = {f.score, f.eyeDistance, f.turn, f.width};
            for (int p = 0; p < 5; ++p) { v[4 + 2 * p] = f.x[p]; v[5 + 2 * p] = f.y[p]; }
            std::fwrite(id, sizeof id, 1, out);
            std::fwrite(v, sizeof v, 1, out);
            if (std::fwrite(s.data(), sizeof(float), s.size(), out) != s.size()) throw std::runtime_error("write failed");
        }
    }
    if (std::fclose(out) != 0) throw std::runtime_error("write failed");
    std::fprintf(stderr, "%ld frames, %ld searched at %.1f ms, %ld faces, %ld signatures at %.1f ms\n", frames, detects,
                 detects ? detectMs / detects : 0.0, faces, signs, signs ? signMs / signs : 0.0);
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    try { return run(argc, argv); }
    catch (const std::exception& e) { std::fprintf(stderr, "face_clip: %s\n", e.what()); return 1; }
}
