// MediaPipe's pose landmarker in video mode, on plain TensorFlow Lite.
//
// Each step names the MediaPipe calculator it replaces. Sources read for this (Apache 2.0):
//   tasks/cc/vision/pose_landmarker/pose_landmarker_graph.cc            the tracking loop
//   tasks/cc/vision/pose_landmarker/pose_landmarks_detector_graph.cc    landmarks, smoothing
//   tasks/cc/vision/pose_detector/pose_detector_graph.cc                the person detector
//   calculators/tensor/image_to_tensor_converter_opencv.cc and the util calculators named below
#include "pose/pose_tracker.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <vector>

#include "model_common.hpp"
#include "pose/person_detector.hpp"
#include "pose/smoothing.hpp"

namespace pose {

using namespace detail;

namespace {

const int kLandmarkSize = 256;     // landmark model input, pixels
const int kModelLandmarks = 39;    // 33 body landmarks, 2 for the next region, 4 unused
const int kHeatmapSize = 64;

// RefineLandmarksFromHeatmapCalculator (kernel 7, minimum confidence 0.5): replace the
// regressed position by the confidence-weighted mean position in the landmark's heat map
// around it, if the heat map is confident there. x and y are fractions of the crop.
void refineFromHeatmap(const float* heatmap, int landmark, float& x, float& y) {
    const int size = kHeatmapSize, reach = 3;
    const int col = static_cast<int>(x * size), row = static_cast<int>(y * size);
    if (col < 0 || row < 0 || col >= size || row >= size) return;
    float sum = 0, peak = 0, wx = 0, wy = 0;
    for (int r = std::max(0, row - reach); r < std::min(size, row + reach + 1); ++r) {
        for (int c = std::max(0, col - reach); c < std::min(size, col + reach + 1); ++c) {
            const float conf = sigmoid(heatmap[(r * size + c) * kModelLandmarks + landmark]);
            sum += conf; peak = std::max(peak, conf); wx += c * conf; wy += r * conf;
        }
    }
    if (peak >= 0.5f && sum > 0) {
        x = wx / size / sum;
        y = wy / size / sum;
    }
}

}  // namespace

struct PoseTracker::Impl {
    Options options;
    std::unique_ptr<PersonDetector> detector;
    Model landmarks;
    double loadMs = 0;

    // Where to look in the next frame; empty when nobody is being tracked.
    std::optional<Roi> nextRoi;
    int lastWidth = 0, lastHeight = 0;

    // Video-mode smoothing, constants from pose_landmarks_detector_graph.cc.
    std::vector<LowPassFilter> imageVisibility, worldVisibility;  // alpha 0.1
    LandmarkSmoother imageSmoother{0.05f, 80.0f, 1.0f};
    LandmarkSmoother worldSmoother{0.1f, 40.0f, 1.0f};

    std::optional<Roi> detect(const ImageView& frame, Result& result);
    void landmarksInRoi(const ImageView& frame, const Roi& roi, std::int64_t timestampMicroseconds, Result& result);
    void smooth(std::int64_t timestampNanoseconds, const Roi& next, int width, int height, Result& result);
};

// PoseDetectorGraph (person_detector.cpp): where to look for the landmarks, if anyone is there.
std::optional<Roi> PoseTracker::Impl::detect(const ImageView& frame, Result& result) {
    const PersonDetection d = detector->detect(frame);
    if (!d.found) return std::nullopt;
    result.detectionScore = d.score;
    return d.roi;
}

// SinglePoseLandmarksDetectorGraph.
void PoseTracker::Impl::landmarksInRoi(const ImageView& frame, const Roi& roi, std::int64_t timestampMicroseconds, Result& result) {
    Clock::time_point start = Clock::now();
    // Outside the picture the edge pixels are repeated (MediaPipe's default border mode;
    // only the detector asks for black).
    warpToTensor(frame, roi, kLandmarkSize, kLandmarkSize, 0.0f, 1.0f, Border::Replicate,
                 landmarks.input(kLandmarkSize * kLandmarkSize * 3, "landmark"));
    if (landmarks.interpreter->Invoke() != kTfLiteOk) throw std::runtime_error("landmark inference failed");
    result.landmarkMs = msSince(start);
    result.landmarkModelRan = true;
    result.roi = roi;
    start = Clock::now();

    const float* raw = landmarks.output(kModelLandmarks * 5);
    const float* presence = landmarks.output(1);
    const float* world = landmarks.output(kModelLandmarks * 3);
    const float* heatmap = landmarks.output(kHeatmapSize * kHeatmapSize * kModelLandmarks);
    if (!raw || !presence || !world || !heatmap) throw std::runtime_error("unexpected landmark model outputs");

    // ThresholdingCalculator and GateCalculator: no person in the region, no landmarks.
    result.presenceScore = presence[0];
    if (!(presence[0] > options.minPresenceConfidence)) {
        result.otherMs = msSince(start);
        return;
    }

    // TensorsToLandmarksCalculator, RefineLandmarksFromHeatmapCalculator, LandmarkProjectionCalculator:
    // crop pixels to fractions of the crop, refine, then turn and scale back into the picture.
    const float c = std::cos(roi.rotation), s = std::sin(roi.rotation);
    float px[kLandmarkCount + 2], py[kLandmarkCount + 2];  // picture pixels; the last two are the alignment landmarks
    for (int i = 0; i < kLandmarkCount + 2; ++i) {
        const float* p = raw + i * 5;
        float fx = p[0] / kLandmarkSize, fy = p[1] / kLandmarkSize;
        refineFromHeatmap(heatmap, i, fx, fy);
        const float lx = fx - 0.5f, ly = fy - 0.5f;
        px[i] = (c * lx - s * ly) * roi.width + roi.cx;
        py[i] = (s * lx + c * ly) * roi.height + roi.cy;
        if (i >= kLandmarkCount) continue;
        Landmark& lm = result.image[i];
        lm.x = px[i] / frame.width;
        lm.y = py[i] / frame.height;
        lm.z = p[2] / kLandmarkSize * (roi.width / frame.width);  // depth on the scale of x
        lm.visibility = sigmoid(p[3]);
        lm.presence = sigmoid(p[4]);
        // World landmarks: metres as the model gives them, turned by the region's rotation
        // (WorldLandmarkProjectionCalculator), visibility and presence copied over.
        Landmark& w = result.world[i];
        const float* q = world + i * 3;
        w.x = c * q[0] - s * q[1];
        w.y = s * q[0] + c * q[1];
        w.z = q[2];
        w.visibility = lm.visibility;
        w.presence = lm.presence;
    }
    result.found = true;

    // The region for the next frame comes from the two alignment landmarks of this frame,
    // before smoothing.
    const Roi next = roiFromAlignmentPoints(px[kLandmarkCount], py[kLandmarkCount], px[kLandmarkCount + 1], py[kLandmarkCount + 1]);
    if (options.tracking) nextRoi = next;
    if (options.smoothing) smooth(timestampMicroseconds * 1000, next, frame.width, frame.height, result);
    result.otherMs = msSince(start);
}

// VisibilitySmoothingCalculator (alpha 0.1), then LandmarksSmoothingCalculator (one-euro).
void PoseTracker::Impl::smooth(std::int64_t timestampNanoseconds, const Roi& next, int width, int height, Result& result) {
    if (imageVisibility.empty()) imageVisibility.assign(kLandmarkCount, LowPassFilter(0.1f));
    if (worldVisibility.empty()) worldVisibility.assign(kLandmarkCount, LowPassFilter(0.1f));
    float xyz[kLandmarkCount * 3];

    // Picture landmarks are filtered in pixels (z on the scale of x). Speeds are measured in
    // units of the person's size, taken as the side of the next frame's region.
    for (int i = 0; i < kLandmarkCount; ++i) {
        Landmark& lm = result.image[i];
        lm.visibility = imageVisibility[i].apply(lm.visibility);
        xyz[i * 3] = lm.x * width; xyz[i * 3 + 1] = lm.y * height; xyz[i * 3 + 2] = lm.z * width;
    }
    const float objectScale = (next.width + next.height) / 2.0f;
    if (!(objectScale < 1e-6f)) {
        imageSmoother.apply(timestampNanoseconds, 1.0f / objectScale, xyz, kLandmarkCount);
        for (int i = 0; i < kLandmarkCount; ++i) {
            Landmark& lm = result.image[i];
            lm.x = xyz[i * 3] / width; lm.y = xyz[i * 3 + 1] / height; lm.z = xyz[i * 3 + 2] / width;
        }
    }

    // World landmarks are filtered in metres, with no scaling of the speed.
    for (int i = 0; i < kLandmarkCount; ++i) {
        Landmark& w = result.world[i];
        w.visibility = worldVisibility[i].apply(w.visibility);
        xyz[i * 3] = w.x; xyz[i * 3 + 1] = w.y; xyz[i * 3 + 2] = w.z;
    }
    worldSmoother.apply(timestampNanoseconds, 1.0f, xyz, kLandmarkCount);
    for (int i = 0; i < kLandmarkCount; ++i) {
        Landmark& w = result.world[i];
        w.x = xyz[i * 3]; w.y = xyz[i * 3 + 1]; w.z = xyz[i * 3 + 2];
    }
}

PoseTracker::PoseTracker(const std::string& detectorModel, const std::string& landmarkModel, const Options& options)
    : impl_(new Impl) {
    impl_->options = options;
    const Clock::time_point start = Clock::now();
    impl_->detector.reset(new PersonDetector(detectorModel, options.threads, options.minDetectionConfidence));
    impl_->landmarks.load(landmarkModel, options.threads);
    impl_->loadMs = msSince(start);
}

PoseTracker::~PoseTracker() = default;

double PoseTracker::modelLoadMs() const { return impl_->loadMs; }

void PoseTracker::reset() {
    impl_->nextRoi.reset();
    impl_->imageVisibility.clear();
    impl_->worldVisibility.clear();
    impl_->imageSmoother.reset();
    impl_->worldSmoother.reset();
}

// PoseLandmarkerGraph in stream mode with one pose: the detector runs only when the
// previous frame left no region to look in.
Result PoseTracker::process(const ImageView& frame, std::int64_t timestampMicroseconds) {
    Impl& m = *impl_;
    Result result;
    if (frame.width != m.lastWidth || frame.height != m.lastHeight) {
        // LandmarksSmoothingCalculator starts again when the picture size changes.
        m.imageSmoother.reset();
        m.lastWidth = frame.width; m.lastHeight = frame.height;
    }

    std::optional<Roi> roi;
    if (m.options.tracking) roi = m.nextRoi;
    m.nextRoi.reset();
    if (!roi) {
        const Clock::time_point start = Clock::now();
        result.detectorRan = true;
        roi = m.detect(frame, result);
        result.detectorMs = msSince(start);
    }
    if (roi) m.landmarksInRoi(frame, *roi, timestampMicroseconds, result);

    // A frame without a pose restarts the filter of the picture landmarks. The visibility
    // filters and the world-landmark filter keep their history: in MediaPipe's graph those
    // calculators have the landmarks as their only input and are not run at all for such a
    // frame, so they are never told to start again.
    if (!result.found) m.imageSmoother.reset();
    return result;
}

}  // namespace pose
