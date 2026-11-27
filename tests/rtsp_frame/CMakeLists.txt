# Step 6: read an RTSP camera (or a recorded file) and decode H.264 on QNX.
# Needs FFmpeg (tools/build_ffmpeg_qnx.sh).
add_executable(rtsp_frame rtsp_frame.cpp)
target_link_libraries(rtsp_frame PRIVATE video)
