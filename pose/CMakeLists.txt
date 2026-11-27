# pose: body landmarks from video frames with the two BlazePose models on TensorFlow Lite
# (MediaPipe's pose landmarker in video mode, rewritten, since MediaPipe has no QNX build).
# Needs the `tflite` target (cmake/tflite_qnx.cmake), so it builds for QNX only.
add_library(pose STATIC
    src/smoothing.cpp
    src/person_detector.cpp
    src/pose_tracker.cpp
    src/poseclip.cpp
)
target_include_directories(pose PUBLIC include)
target_link_libraries(pose PRIVATE tflite)
