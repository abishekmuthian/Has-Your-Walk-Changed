# Unit tests of people/.  host: ctest --preset host   QNX: tools/qnx_run.sh build/qnx-x86_64/bin/people_tests
add_executable(people_tests people_test.cpp)
target_include_directories(people_tests PRIVATE ${CMAKE_SOURCE_DIR}/tests/gait_core)
target_link_libraries(people_tests PRIVATE people)
target_compile_definitions(people_tests PRIVATE $<$<PLATFORM_ID:QNX>:_QNX_SOURCE>)
if(NOT CMAKE_CROSSCOMPILING)
    add_test(NAME people_tests COMMAND people_tests)
endif()
