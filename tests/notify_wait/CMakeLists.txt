# Step 11: wait with select() for a /dev/gait file to change (checks gait-resmgr's io_notify). QNX.
add_executable(notify_wait notify_wait.cpp)
target_compile_definitions(notify_wait PRIVATE _QNX_SOURCE)
