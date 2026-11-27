# Minimal FFmpeg for QNX (RTSP, H.264 decoder, swscale), installed by tools/build_ffmpeg_qnx.sh.
#
# Defines the interface target `ffmpeg` and sets FFMPEG_QNX_FOUND. The libraries are static
# and LGPL; they are built on the developer's machine and are not part of this repository.
#
#   QNX_WORKSPACE     where the build script put sources and build (default ~/qnx_workspace)
#   FFMPEG_QNX_DIR    default ${QNX_WORKSPACE}/ffmpeg-x86_64 (holds include/ and lib/)

if(NOT DEFINED QNX_WORKSPACE)
    if(DEFINED ENV{QNX_WORKSPACE})
        set(QNX_WORKSPACE "$ENV{QNX_WORKSPACE}")
    else()
        set(QNX_WORKSPACE "$ENV{HOME}/qnx_workspace")
    endif()
endif()
set(FFMPEG_QNX_DIR "${QNX_WORKSPACE}/ffmpeg-x86_64" CACHE PATH "FFmpeg install tree for QNX x86_64")

set(FFMPEG_QNX_FOUND FALSE)
if(EXISTS "${FFMPEG_QNX_DIR}/lib/libavcodec.a" AND EXISTS "${FFMPEG_QNX_DIR}/include/libavformat/avformat.h")
    add_library(ffmpeg INTERFACE)
    target_include_directories(ffmpeg SYSTEM INTERFACE "${FFMPEG_QNX_DIR}/include")
    # Order matters for static libraries: users first, libavutil last. libsocket holds the
    # BSD socket calls on QNX.
    target_link_libraries(ffmpeg INTERFACE
        "${FFMPEG_QNX_DIR}/lib/libavformat.a"
        "${FFMPEG_QNX_DIR}/lib/libavcodec.a"
        "${FFMPEG_QNX_DIR}/lib/libswscale.a"
        "${FFMPEG_QNX_DIR}/lib/libavutil.a"
        socket atomic m)
    # With nasm, FFmpeg's assembly objects carry a "stack not executable" note and QNX's GCC
    # objects carry none; the linker then makes the whole stack executable (and warns about
    # crtn.o). Ask for a non-executable stack explicitly.
    target_link_options(ffmpeg INTERFACE "LINKER:-z,noexecstack")
    message(STATUS "FFmpeg for QNX: ${FFMPEG_QNX_DIR}")
    set(FFMPEG_QNX_FOUND TRUE)
else()
    message(STATUS "FFmpeg for QNX not found in ${FFMPEG_QNX_DIR}: programs that need it are skipped. Run tools/build_ffmpeg_qnx.sh")
endif()
