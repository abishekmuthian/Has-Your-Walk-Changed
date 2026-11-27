#include "face/face.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "model_common.hpp"

namespace face {

using namespace pose::detail;

namespace {
const int kInput = 320;                       // detector input, pixels
const int kStrides[3] = {8, 16, 32};
// Where OpenCV puts the five points in the 112 x 112 chip (face_recognize.cpp).
const double kChipX[5] = {38.2946, 73.5318, 56.0252, 41.5493, 70.7299};
const double kChipY[5] = {51.6963, 51.5014, 71.7366, 92.3655, 92.2041};
const double kChipMeanX = 56.0262, kChipMeanY = 71.9008;

// The output by its place in the model's list; cls and obj have the same size, so size alone
// cannot tell them apart.
const float* outputAt(const Model& m, int place, std::size_t elements) {
    const auto& list = m.interpreter->outputs();
    if (place >= static_cast<int>(list.size())) throw std::runtime_error("unexpected face detector outputs");
    const TfLiteTensor* t = m.interpreter->tensor(list[place]);
    if (t->type != kTfLiteFloat32 || t->bytes != elements * sizeof(float)) throw std::runtime_error("unexpected face detector output size");
    return t->data.f;
}

void normalise(Signature& s) {
    double n = 0;
    for (float v : s) n += static_cast<double>(v) * v;
    n = std::sqrt(n);
    if (n > 0) for (float& v : s) v = static_cast<float>(v / n);
}
}  // namespace

float similarity(const Signature& a, const Signature& b) {
    double s = 0;
    for (int i = 0; i < kSignatureSize; ++i) s += static_cast<double>(a[i]) * b[i];
    return static_cast<float>(s);
}

Signature meanOf(const std::vector<Signature>& all) {
    if (all.empty()) throw std::runtime_error("no signatures to average");
    Signature m{};
    for (const Signature& s : all)
        for (int i = 0; i < kSignatureSize; ++i) m[i] += s[i];
    normalise(m);
    return m;
}

pose::Roi headRegion(const pose::Landmark* n, int width, int height) {
    double x = 0, y = 0;
    for (int i = 0; i < 11; ++i) { x += n[i].x; y += n[i].y; }
    const double torso = std::fabs((n[11].y + n[12].y) - (n[23].y + n[24].y)) / 2.0 * height;
    pose::Roi r;
    r.cx = static_cast<float>(x / 11 * width);
    r.cy = static_cast<float>(y / 11 * height);
    r.width = r.height = static_cast<float>(2 * std::max(40.0, 0.75 * torso));
    return r;
}

struct FaceReader::Impl {
    Model detector, recogniser;
};

FaceReader::FaceReader(const std::string& detector, const std::string& recogniser, int threads) : impl_(new Impl) {
    impl_->detector.load(detector, threads);
    impl_->recogniser.load(recogniser, threads);
}

FaceReader::~FaceReader() = default;

bool FaceReader::find(const pose::ImageView& frame, const pose::Roi& head, Face& out, float minScore) {
    Model& m = impl_->detector;
    float* in = m.input(kInput * kInput * 3, "face detector");
    warpToTensor(frame, head, kInput, kInput, 0.0f, 255.0f, Border::Zero, in);
    for (int i = 0; i < kInput * kInput; ++i) std::swap(in[3 * i], in[3 * i + 2]);  // the detector wants BGR
    if (m.interpreter->Invoke() != kTfLiteOk) throw std::runtime_error("face detector inference failed");
    // Only the best face is wanted, so no non-maximum suppression: the top score always survives it.
    float best = minScore;
    bool found = false;
    for (int k = 0; k < 3; ++k) {
        const int cells = kInput / kStrides[k];
        const std::size_t n = static_cast<std::size_t>(cells) * cells;
        const float *cls = outputAt(m, k, n), *obj = outputAt(m, 3 + k, n), *box = outputAt(m, 6 + k, n * 4), *kps = outputAt(m, 9 + k, n * 10);
        for (int r = 0; r < cells; ++r)
            for (int c = 0; c < cells; ++c) {
                const std::size_t i = static_cast<std::size_t>(r) * cells + c;
                const float score = std::sqrt(std::clamp(cls[i], 0.0f, 1.0f) * std::clamp(obj[i], 0.0f, 1.0f));
                if (score < best || (found && score == best)) continue;
                best = score;
                found = true;
                const float s = static_cast<float>(kStrides[k]), toPicture = head.width / kInput;
                const auto px = [&](float v) { return head.cx - head.width / 2 + v * toPicture; };
                const auto py = [&](float v) { return head.cy - head.height / 2 + v * toPicture; };
                out.score = score;
                out.width = std::exp(box[i * 4 + 2]) * s * toPicture;
                out.height = std::exp(box[i * 4 + 3]) * s * toPicture;
                out.left = px((c + box[i * 4]) * s) - out.width / 2;
                out.top = py((r + box[i * 4 + 1]) * s) - out.height / 2;
                for (int p = 0; p < 5; ++p) {
                    out.x[p] = px((kps[i * 10 + 2 * p] + c) * s);
                    out.y[p] = py((kps[i * 10 + 2 * p + 1] + r) * s);
                }
            }
    }
    if (!found) return false;
    out.eyeDistance = std::hypot(out.x[1] - out.x[0], out.y[1] - out.y[0]);
    out.turn = std::fabs(out.x[2] - (out.x[0] + out.x[1]) / 2) / std::max(out.eyeDistance, 1e-3f);
    return true;
}

// The similarity transform (turn, scale, shift) that takes the five points closest to their
// places in the chip. In two dimensions the least-squares solution is closed form and the same
// as OpenCV's SVD. Its inverse is a turned square region of the picture.
void FaceReader::chip(const pose::ImageView& frame, const Face& f, std::vector<float>& out) const {
    double mx = 0, my = 0;
    for (int p = 0; p < 5; ++p) { mx += f.x[p] / 5.0; my += f.y[p] / 5.0; }
    double dot = 0, cross = 0, var = 0;
    for (int p = 0; p < 5; ++p) {
        const double sx = f.x[p] - mx, sy = f.y[p] - my, dx = kChipX[p] - kChipMeanX, dy = kChipY[p] - kChipMeanY;
        dot += sx * dx + sy * dy;
        cross += sx * dy - sy * dx;
        var += sx * sx + sy * sy;
    }
    const double a = dot / var, b = cross / var, n = a * a + b * b;  // chip = [a -b; b a] (picture - m) + chipMean
    const double ux = kChipSize / 2.0 - kChipMeanX, uy = kChipSize / 2.0 - kChipMeanY;
    pose::Roi r;
    r.cx = static_cast<float>(mx + (a * ux + b * uy) / n);
    r.cy = static_cast<float>(my + (-b * ux + a * uy) / n);
    r.width = r.height = static_cast<float>(kChipSize / std::sqrt(n));
    r.rotation = static_cast<float>(std::atan2(-b, a));
    out.resize(static_cast<std::size_t>(kChipSize) * kChipSize * 3);
    warpToTensor(frame, r, kChipSize, kChipSize, 0.0f, 255.0f, Border::Zero, out.data());
}

Signature FaceReader::signature(const std::vector<float>& c) {
    Model& m = impl_->recogniser;
    float* in = m.input(static_cast<std::size_t>(kChipSize) * kChipSize * 3, "face recogniser");
    std::copy(c.begin(), c.end(), in);
    if (m.interpreter->Invoke() != kTfLiteOk) throw std::runtime_error("face recogniser inference failed");
    const float* v = m.output(kSignatureSize);
    if (!v) throw std::runtime_error("unexpected face recogniser output");
    Signature s;
    std::copy(v, v + kSignatureSize, s.begin());
    normalise(s);
    return s;
}

}  // namespace face
