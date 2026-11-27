# Step 11: gait-resmgr, the /dev/gait resource manager. QNX only (dispatch, resmgr, iofunc);
# what it does is in people/ (service.hpp), which is tested on the host.
add_executable(gait-resmgr resmgr.cpp)
target_link_libraries(gait-resmgr PRIVATE people)
# gmtime_r, sigaction and clock_gettime are hidden by strict C++17 unless asked for.
target_compile_definitions(gait-resmgr PRIVATE _QNX_SOURCE)
