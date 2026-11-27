// Faces from a walker's head region: YuNet finds the face, SFace turns it into a signature of
// 128 numbers. Both models come from the OpenCV zoo (YuNet MIT, SFace Apache 2.0), converted
// to TensorFlow Lite by tools/fetch_face_models.sh. The steps around them follow OpenCV's
// face_detect.cpp and face_recognize.cpp.
//
// A signature is personal data: it belongs in root-only files on the device, never in git, in
// a log or off the image.
#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "pose/pose_tracker.hpp"
#include "pose/types.hpp"

namespace face {

constexpr int kSignatureSize = 128;
constexpr int kChipSize = 112;
using Signature = std::array<float, kSignatureSize>;  // unit length; same person: high dot product

struct Face {
    float score = 0;                    // detector, 0..1
    float x[5] = {}, y[5] = {};         // right eye, left eye, nose, right and left mouth corner (the person's own), picture pixels
    float left = 0, top = 0, width = 0, height = 0;  // box, picture pixels
    float eyeDistance = 0;              // pixels
    float turn = 0;                     // nose off the middle of the eyes, in eye distances: 0 = frontal
};

// Faces good enough to compare (limits from the host test of Nov 25, 2026, PLAN.md "Face test").
struct Limits {
    float minEyeDistance = 12, maxTurn = 0.35f, minScore = 0.85f;
};
inline bool usable(const Face& f, const Limits& l = Limits()) {
    return f.eyeDistance >= l.minEyeDistance && f.turn <= l.maxTurn && f.score >= l.minScore;
}

float similarity(const Signature& a, const Signature& b);
// Mean direction of several signatures, unit length. Needs at least one.
Signature meanOf(const std::vector<Signature>& all);

// The square around the head, from pose landmarks: centred on the 11 face landmarks, half side
// 0.75 of the shoulder-to-hip height, at least 40 pixels.
pose::Roi headRegion(const pose::Landmark* image, int width, int height);

class FaceReader {
public:
    // Throws std::runtime_error if a model cannot be loaded.
    FaceReader(const std::string& detector, const std::string& recogniser, int threads = 1);
    ~FaceReader();
    FaceReader(const FaceReader&) = delete;
    FaceReader& operator=(const FaceReader&) = delete;

    // The best-scoring face in the head region; false if none scores at least minScore.
    bool find(const pose::ImageView& frame, const pose::Roi& head, Face& out, float minScore = 0.7f);
    // The face turned and scaled to the recogniser's input (RGB, 0..255, kChipSize^2 * 3 floats).
    void chip(const pose::ImageView& frame, const Face& face, std::vector<float>& out) const;
    Signature signature(const std::vector<float>& chip);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace face
