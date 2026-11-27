# face: find the walker's face in the head region and turn it into a signature, with YuNet and
# SFace on TensorFlow Lite. Shares the model wrapper and the picture sampling with pose.
add_library(face STATIC src/face.cpp)
target_include_directories(face PUBLIC include PRIVATE ${CMAKE_SOURCE_DIR}/pose/src)
target_link_libraries(face PUBLIC pose PRIVATE tflite)
