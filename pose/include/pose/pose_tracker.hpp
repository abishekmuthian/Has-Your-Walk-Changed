// Body pose from video frames with the two BlazePose models on TensorFlow Lite: MediaPipe's
// pose landmarker in video mode, rewritten for QNX, where MediaPipe itself does not build.
//
// Per frame: if the previous frame gave a pose, the landmark model looks where that pose
// says the person is now; otherwise the person detector searches the whole picture first.
// The 33 landmarks are refined from the model's heat maps, projected back to the picture and
// smoothed over time. The steps and constants follow MediaPipe's graphs
// (tasks/cc/vision/pose_landmarker and pose_detector); see pose_tracker.cpp.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "pose/types.hpp"

namespace pose {

constexpr int kLandmarkCount = 33;

struct Landmark {
    float x = 0, y = 0, z = 0;  // picture: fractions of width, height, width. World: metres
    float visibility = 0;       // 0..1: in the picture and not hidden
    float presence = 0;         // 0..1: in the picture
};

struct Options {
    int threads = 2;                       // XNNPACK threads per model
    float minDetectionConfidence = 0.5f;   // person detector score
    float minPresenceConfidence = 0.5f;    // "a person is in the region" from the landmark model
    bool tracking = true;                  // false: run the detector on every frame
    bool smoothing = true;                 // false: landmarks as the model gives them
};

struct Result {
    bool found = false;             // landmarks below are valid
    bool detectorRan = false;
    bool landmarkModelRan = false;  // false if the detector ran and found nobody
    float detectionScore = 0;       // 0 if the detector did not run
    float presenceScore = 0;
    Roi roi;                        // region given to the landmark model
    std::array<Landmark, kLandmarkCount> image;  // picture coordinates, normalised
    std::array<Landmark, kLandmarkCount> world;  // metres, origin between the hips
    double detectorMs = 0;          // prepare the input and run the detector
    double landmarkMs = 0;          // prepare the input and run the landmark model
    double otherMs = 0;             // decoding the outputs, refinement, projection, smoothing
};

class PoseTracker {
public:
    // Throws std::runtime_error if a model cannot be loaded.
    PoseTracker(const std::string& detectorModel, const std::string& landmarkModel, const Options& options = Options());
    ~PoseTracker();
    PoseTracker(const PoseTracker&) = delete;
    PoseTracker& operator=(const PoseTracker&) = delete;

    // Frames must come in order with increasing timestamps: the smoothing depends on them.
    Result process(const ImageView& frame, std::int64_t timestampMicroseconds);
    // Forget the person and the filter history, as before the first frame.
    void reset();
    double modelLoadMs() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pose
