# video: decoding and FFmpeg helpers shared by the programs that read camera video
# (tests/rtsp_frame, tests/pose_clip, apps/capture, apps/analyse). Needs the `ffmpeg` target
# (cmake/ffmpeg_qnx.cmake), so it builds for QNX only.
add_library(video STATIC
    src/ffmpeg_util.cpp
    src/decoder.cpp
    src/file_reader.cpp
)
target_include_directories(video PUBLIC include)
target_link_libraries(video PUBLIC ffmpeg)
