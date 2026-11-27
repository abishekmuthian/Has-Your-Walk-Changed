# gait-core: the gait-timing maths (filter, spline, peak picking, event and cycle analysis).
# Also the crossing finder and gate of the pooling test, and the JSON report writer (step 9),
# the segment clock and the per-person score (step 10).
# Portable C++17 with no dependencies; builds for the host and for QNX.
add_library(gait_core STATIC
    src/butterworth_filter.cpp
    src/cubic_spline.cpp
    src/peak_detector.cpp
    src/gait_analyzer.cpp
    src/crossings.cpp
    src/clock.cpp
    src/baseline.cpp
    src/report_json.cpp
)
target_include_directories(gait_core PUBLIC include)
