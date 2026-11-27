# Step 7: gait-core on recorded landmarks, printed as JSON, for comparison with the Python
# prototype (prototype/check_cpp_port.py). Portable; runs on the host and on QNX.
add_executable(gait_report gait_report.cpp)
target_link_libraries(gait_report PRIVATE gait_core)
