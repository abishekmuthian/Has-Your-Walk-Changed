# gait-dashboard: the web dashboard on QNX (port 8080), a client of /dev/gait. Plain POSIX
# sockets, so it also builds on the host (there --gait can point at a directory of files).
# The page and script in web/ are built into the program.
set(WEB_FILES ${CMAKE_CURRENT_SOURCE_DIR}/web/index.html ${CMAKE_CURRENT_SOURCE_DIR}/web/app.js)
set(WEB_HEADER ${CMAKE_CURRENT_BINARY_DIR}/web_assets.hpp)
add_custom_command(
    OUTPUT ${WEB_HEADER}
    COMMAND ${CMAKE_COMMAND} -DOUT=${WEB_HEADER} -DINDEX=${CMAKE_CURRENT_SOURCE_DIR}/web/index.html
            -DAPP=${CMAKE_CURRENT_SOURCE_DIR}/web/app.js -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_web.cmake
    DEPENDS ${WEB_FILES} ${CMAKE_CURRENT_SOURCE_DIR}/embed_web.cmake
    COMMENT "Embedding the dashboard page")
add_executable(gait-dashboard dashboard.cpp ${WEB_HEADER})
target_include_directories(gait-dashboard PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(gait-dashboard PRIVATE dashboard)
if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
    target_link_libraries(gait-dashboard PRIVATE socket)
    # gmtime_r, sigaction and the socket calls are hidden by strict C++17 unless asked for.
    target_compile_definitions(gait-dashboard PRIVATE _QNX_SOURCE)
endif()
