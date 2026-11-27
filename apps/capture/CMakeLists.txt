# Step 9: gait-capture, the long-running camera reader that keeps the walks.
# Needs TFLite (person detector) and FFmpeg (tools/build_tflite_qnx.sh, tools/build_ffmpeg_qnx.sh).
add_executable(gait-capture capture.cpp)
target_link_libraries(gait-capture PRIVATE pose video Threads::Threads)
# POSIX and QNX calls (clock_nanosleep, statvfs, sigtimedwait, ...) are hidden by strict C++17
# unless asked for.
target_compile_definitions(gait-capture PRIVATE _QNX_SOURCE)
