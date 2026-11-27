// Gait timing from pose landmarks of a side-on walk: heel strikes, toe-offs, cycles and a
// summary. The method and its processing order follow Hii et al., "Automated Gait Analysis
// Based on a Marker-Free Pose Estimation Model", Sensors 23 (2023), 6489.
#pragma once

#include <vector>

#include "gait/models.hpp"

namespace gait {

class GaitAnalyzer {
public:
    // sourceFrames holds every frame of the recording in order, with empty landmarks where
    // no pose was found. Recordings that cannot be analysed come back as a report whose
    // status says why. Throws std::invalid_argument if frame indices or timestamps are not
    // strictly increasing, or if config asks for another filter than the paper's.
    AnalysisReport analyze(const std::vector<FrameLandmarks>& sourceFrames,
                           const AnalysisConfig& config = AnalysisConfig()) const;
};

}  // namespace gait
