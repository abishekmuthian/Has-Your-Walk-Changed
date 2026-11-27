# Step 9: gait-analyse, pose and gait reports for the segments gait-capture recorded.
# Needs TFLite (pose models) and FFmpeg (tools/build_tflite_qnx.sh, tools/build_ffmpeg_qnx.sh).
add_executable(gait-analyse analyse.cpp)
target_link_libraries(gait-analyse PRIVATE face people pose video gait_core)
target_include_directories(gait-analyse PRIVATE ${CMAKE_SOURCE_DIR}/apps/resmgr)  # gait_resmgr.hpp
# nanosleep, gmtime_r, sigaction and the pthread priority calls are hidden by strict C++17
# unless asked for.
target_compile_definitions(gait-analyse PRIVATE _QNX_SOURCE)
