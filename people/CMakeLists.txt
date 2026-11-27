# people: who was seen, by face signature, and the crossings their scores are made of.
# Portable; tested on the host and on QNX.
add_library(people STATIC src/people.cpp src/crossing_store.cpp src/private_file.cpp src/service.cpp)
target_include_directories(people PUBLIC include)
target_link_libraries(people PUBLIC gait_core)
target_compile_definitions(people PRIVATE $<$<PLATFORM_ID:QNX>:_QNX_SOURCE>)
