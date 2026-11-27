# Face models over recorded clips, on QNX. Needs TFLite, FFmpeg and tools/fetch_face_models.sh.
add_executable(face_clip face_clip.cpp)
target_link_libraries(face_clip PRIVATE face video)
