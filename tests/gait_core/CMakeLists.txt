# Step 7: unit tests of gait-core, with SciPy reference values.
#   host:  ctest --preset host
#   QNX:   tools/qnx_run.sh build/qnx-x86_64/bin/gait_core_tests
add_executable(gait_core_tests
    main.cpp
    butterworth_filter_test.cpp
    cubic_spline_test.cpp
    peak_detector_test.cpp
    gait_analyzer_test.cpp
    score_test.cpp
)
target_link_libraries(gait_core_tests PRIVATE gait_core)
if(NOT CMAKE_CROSSCOMPILING)
    add_test(NAME gait_core_tests COMMAND gait_core_tests)
endif()
