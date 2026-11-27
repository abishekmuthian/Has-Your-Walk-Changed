# TensorFlow Lite for QNX, from the build tree made by tools/build_tflite_qnx.sh.
#
# Defines the interface target `tflite` and sets TFLITE_QNX_FOUND. The TFLite build is static
# and is not installed, so this links every archive in the build tree as one group and takes
# headers from the TensorFlow source tree.
#
#   QNX_WORKSPACE           where the build script put sources and build (default ~/qnx_workspace)
#   TFLITE_BUILD_DIR        default ${QNX_WORKSPACE}/tflite-x86_64
#   TENSORFLOW_SOURCE_DIR   default ${QNX_WORKSPACE}/tensorflow

if(DEFINED ENV{QNX_WORKSPACE})
    set(_qnx_workspace_default "$ENV{QNX_WORKSPACE}")
else()
    set(_qnx_workspace_default "$ENV{HOME}/qnx_workspace")
endif()
set(QNX_WORKSPACE "${_qnx_workspace_default}" CACHE PATH "Workspace used by tools/build_tflite_qnx.sh")
set(TFLITE_BUILD_DIR "${QNX_WORKSPACE}/tflite-x86_64" CACHE PATH "TFLite build tree for QNX x86_64")
set(TENSORFLOW_SOURCE_DIR "${QNX_WORKSPACE}/tensorflow" CACHE PATH "qnx-ports/tensorflow checkout")

set(TFLITE_QNX_FOUND FALSE)
if(EXISTS "${TFLITE_BUILD_DIR}/libtensorflow-lite.a" AND EXISTS "${TENSORFLOW_SOURCE_DIR}/tensorflow/lite/interpreter.h")
    file(GLOB_RECURSE _tflite_archives "${TFLITE_BUILD_DIR}/*.a")
    add_library(tflite INTERFACE)
    target_include_directories(tflite SYSTEM INTERFACE
        "${TENSORFLOW_SOURCE_DIR}"
        "${TFLITE_BUILD_DIR}/flatbuffers/include")
    target_link_libraries(tflite INTERFACE -Wl,--start-group ${_tflite_archives} -Wl,--end-group m)
    list(LENGTH _tflite_archives _tflite_count)
    message(STATUS "TFLite for QNX: ${TFLITE_BUILD_DIR} (${_tflite_count} static libraries)")
    set(TFLITE_QNX_FOUND TRUE)
else()
    message(STATUS "TFLite for QNX not found in ${TFLITE_BUILD_DIR}: programs that need it are skipped. Run tools/build_tflite_qnx.sh")
endif()
