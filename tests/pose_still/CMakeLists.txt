# Step 5: both BlazePose models on one still frame, on QNX. Needs TFLite (tools/build_tflite_qnx.sh).
add_executable(pose_still pose_still.cpp)
target_link_libraries(pose_still PRIVATE tflite)
