# dashboard: the web dashboard's requests, password and pictures, without the sockets.
# Portable; tested on the host and on QNX (tests/dashboard). Served by apps/dashboard.
add_library(dashboard STATIC src/dashboard.cpp)
target_include_directories(dashboard PUBLIC include)
