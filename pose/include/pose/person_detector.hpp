// The BlazePose person detector on its own: finds the most likely person in a whole picture
// and the region the landmark model should look at. MediaPipe's pose detector graph
// (tasks/cc/vision/pose_detector), rewritten on TensorFlow Lite; see person_detector.cpp.
//
// PoseTracker uses it to start a track. gait-capture (apps/capture) uses it alone, a few
// times per second, to notice that someone is in the room: it costs about 8 ms per picture,
// against about 30 ms for the landmark model.
#pragma once

#include <memory>
#include <string>

#include "pose/types.hpp"

namespace pose {

struct PersonDetection {
    bool found = false;   // a person scored at least the minimum; roi and hip are valid
    float score = 0;      // score of the best person if found, else 0
    float topScore = 0;   // highest score of any candidate, also below the minimum
    Roi roi;              // region for the landmark model, pixels
    float hipX = 0, hipY = 0;  // the detector's mid-hip keypoint, pixels (the region's centre)
};

class PersonDetector {
public:
    // Throws std::runtime_error if the model cannot be loaded.
    PersonDetector(const std::string& model, int threads = 2, float minScore = 0.5f);
    ~PersonDetector();
    PersonDetector(const PersonDetector&) = delete;
    PersonDetector& operator=(const PersonDetector&) = delete;

    PersonDetection detect(const ImageView& frame);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pose
