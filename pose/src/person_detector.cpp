// The BlazePose person detector: MediaPipe's PoseDetectorGraph
// (tasks/cc/vision/pose_detector/pose_detector_graph.cc) on plain TensorFlow Lite.
// Moved out of pose_tracker.cpp unchanged, so that the detector can run on its own.
#include "pose/person_detector.hpp"

#include <utility>
#include <vector>

#include "model_common.hpp"

namespace pose {

using namespace detail;

namespace {

const int kDetectorSize = 224;     // detector input, pixels
const int kDetectorBoxes = 2254;   // anchors
const int kDetectorCoords = 12;    // box centre and size, then 4 keypoints

// SsdAnchorsCalculator for the pose detector: strides 8, 16, 32, 32, 32, two anchors per cell
// and layer, layers of equal stride merged, fixed anchor size (so only the centres matter).
std::vector<std::pair<float, float>> makeAnchors() {
    const int strides[5] = {8, 16, 32, 32, 32};
    std::vector<std::pair<float, float>> anchors;
    for (int layer = 0; layer < 5;) {
        int last = layer, perCell = 0;
        while (last < 5 && strides[last] == strides[layer]) { perCell += 2; ++last; }
        const int cells = (kDetectorSize + strides[layer] - 1) / strides[layer];
        for (int y = 0; y < cells; ++y)
            for (int x = 0; x < cells; ++x)
                for (int a = 0; a < perCell; ++a) anchors.emplace_back((x + 0.5f) / cells, (y + 0.5f) / cells);
        layer = last;
    }
    return anchors;
}

struct Detection {
    float score = 0;
    float xmin = 0, ymin = 0, xmax = 0, ymax = 0;  // fractions of the detector's square input
    float kx[4] = {0, 0, 0, 0}, ky[4] = {0, 0, 0, 0};  // 0 mid hip, 1 body size and rotation, 2 and 3 upper body
};

float overlap(const Detection& a, const Detection& b) {
    const float ix = std::fmin(a.xmax, b.xmax) - std::fmax(a.xmin, b.xmin);
    const float iy = std::fmin(a.ymax, b.ymax) - std::fmax(a.ymin, b.ymin);
    if (ix <= 0 || iy <= 0) return 0.0f;
    const float inter = ix * iy;
    const float uni = (a.xmax - a.xmin) * (a.ymax - a.ymin) + (b.xmax - b.xmin) * (b.ymax - b.ymin) - inter;
    return uni > 0 ? inter / uni : 0.0f;
}

// TensorsToDetectionsCalculator, then NonMaxSuppressionCalculator (weighted, overlap 0.3),
// keeping the strongest person: its box and keypoints are the score-weighted mean over all
// candidates that overlap the top-scoring one.
bool bestDetection(const float* boxes, const float* scores, const std::vector<std::pair<float, float>>& anchors,
                   float minScore, Detection& best, float& topScore) {
    std::vector<Detection> found;
    for (std::size_t i = 0; i < anchors.size(); ++i) {
        const float raw = std::fmin(100.0f, std::fmax(-100.0f, scores[i]));
        const float score = sigmoid(raw);
        topScore = std::fmax(topScore, score);
        if (score < minScore) continue;
        const float* b = boxes + i * kDetectorCoords;
        Detection d;
        d.score = score;
        const float xc = b[0] / kDetectorSize + anchors[i].first, yc = b[1] / kDetectorSize + anchors[i].second;
        const float w = b[2] / kDetectorSize, h = b[3] / kDetectorSize;
        d.xmin = xc - w / 2; d.xmax = xc + w / 2; d.ymin = yc - h / 2; d.ymax = yc + h / 2;
        for (int k = 0; k < 4; ++k) {
            d.kx[k] = b[4 + 2 * k] / kDetectorSize + anchors[i].first;
            d.ky[k] = b[5 + 2 * k] / kDetectorSize + anchors[i].second;
        }
        found.push_back(d);
    }
    if (found.empty()) return false;
    const Detection* top = &found[0];
    for (const Detection& d : found)
        if (d.score > top->score) top = &d;
    Detection sum;
    float total = 0;
    for (const Detection& d : found) {
        if (overlap(d, *top) <= 0.3f) continue;
        total += d.score;
        sum.xmin += d.xmin * d.score; sum.ymin += d.ymin * d.score;
        sum.xmax += d.xmax * d.score; sum.ymax += d.ymax * d.score;
        for (int k = 0; k < 4; ++k) { sum.kx[k] += d.kx[k] * d.score; sum.ky[k] += d.ky[k] * d.score; }
    }
    best.score = top->score;
    best.xmin = sum.xmin / total; best.ymin = sum.ymin / total;
    best.xmax = sum.xmax / total; best.ymax = sum.ymax / total;
    for (int k = 0; k < 4; ++k) { best.kx[k] = sum.kx[k] / total; best.ky[k] = sum.ky[k] / total; }
    return true;
}

}  // namespace

struct PersonDetector::Impl {
    Model model;
    std::vector<std::pair<float, float>> anchors = makeAnchors();
    float minScore = 0.5f;
};

PersonDetector::PersonDetector(const std::string& model, int threads, float minScore) : impl_(new Impl) {
    impl_->minScore = minScore;
    impl_->model.load(model, threads);
}

PersonDetector::~PersonDetector() = default;

// The whole picture, padded to a square with black, into the detector.
PersonDetection PersonDetector::detect(const ImageView& frame) {
    Impl& m = *impl_;
    PersonDetection result;
    const float side = static_cast<float>(std::max(frame.width, frame.height));
    Roi whole;
    whole.cx = frame.width / 2.0f; whole.cy = frame.height / 2.0f;
    whole.width = whole.height = side;
    warpToTensor(frame, whole, kDetectorSize, kDetectorSize, -1.0f, 1.0f, Border::Zero,
                 m.model.input(kDetectorSize * kDetectorSize * 3, "detector"));
    if (m.model.interpreter->Invoke() != kTfLiteOk) throw std::runtime_error("detector inference failed");
    const float* boxes = m.model.output(kDetectorBoxes * kDetectorCoords);
    const float* scores = m.model.output(kDetectorBoxes);
    if (!boxes || !scores) throw std::runtime_error("unexpected detector outputs");
    Detection d;
    if (!bestDetection(boxes, scores, m.anchors, m.minScore, d, result.topScore)) return result;
    result.found = true;
    result.score = d.score;
    // DetectionLetterboxRemovalCalculator: from the padded square back to the picture.
    const float padX = (side - frame.width) / 2.0f, padY = (side - frame.height) / 2.0f;
    result.roi = roiFromAlignmentPoints(d.kx[0] * side - padX, d.ky[0] * side - padY, d.kx[1] * side - padX, d.ky[1] * side - padY);
    result.hipX = result.roi.cx;
    result.hipY = result.roi.cy;
    return result;
}

}  // namespace pose
