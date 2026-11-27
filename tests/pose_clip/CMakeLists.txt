# Step 8: the pose pipeline over a whole recorded clip, on QNX. Needs TFLite and FFmpeg
# (tools/build_tflite_qnx.sh, tools/build_ffmpeg_qnx.sh).
add_executable(pose_clip pose_clip.cpp)
target_link_libraries(pose_clip PRIVATE pose video)
