# Unit tests of dashboard/.  host: ctest --preset host   QNX: tools/qnx_run.sh build/qnx-x86_64/bin/dashboard_tests
add_executable(dashboard_tests dashboard_test.cpp)
target_include_directories(dashboard_tests PRIVATE ${CMAKE_SOURCE_DIR}/tests/gait_core)
target_link_libraries(dashboard_tests PRIVATE dashboard)
if(NOT CMAKE_CROSSCOMPILING)
    add_test(NAME dashboard_tests COMMAND dashboard_tests)
endif()

# A people directory of made-up people (random signatures, patterned pictures) for trying the
# dashboard on QNX without touching anybody's face: dashboard_fixture DIR
add_executable(dashboard_fixture dashboard_fixture.cpp)
target_link_libraries(dashboard_fixture PRIVATE people)
target_compile_definitions(dashboard_fixture PRIVATE $<$<PLATFORM_ID:QNX>:_QNX_SOURCE>)
