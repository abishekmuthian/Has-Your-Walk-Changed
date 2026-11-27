#!/bin/bash
# Cross-build a minimal FFmpeg for QNX SDP 8.0, x86_64, as static libraries: just enough to
# read an RTSP camera (or a recorded file), decode H.264 to RGB, and save stretches of the
# camera's compressed video unchanged as Matroska files (apps/capture).
#
# What is in it: libavformat (RTSP over TCP or UDP, Matroska, MP4, raw H.264), libavcodec
# (H.264 parser and decoder only), the Matroska muxer, libswscale, libavutil. No programs, no encoders, no
# filters, no audio codecs, no external libraries. Without --enable-gpl / --enable-nonfree
# the result is LGPL 2.1 or later. Nothing is installed into the SDP.
#
# The FFmpeg package for QNX (qnx-ports/aports, extra/ffmpeg) is built with the H.264 decoder
# switched off, which is why this script exists. FFmpeg 8.0 needs no patches for QNX.
#
# Usage:  source ~/qnx800/qnxsdp-env.sh && tools/build_ffmpeg_qnx.sh
# Output: $QNX_WORKSPACE/ffmpeg-x86_64/{include,lib}   (our CMake links against it)
# Needs:  curl, tar, make, sha512sum. nasm is optional: with it the x86 SIMD code is built
#         (faster decoding); without it the C code is used. Sources and build go in
#         $QNX_WORKSPACE (default ~/qnx_workspace), outside this repository: about 250 MB.
set -eu
: "${QNX_HOST:?Run: source ~/qnx800/qnxsdp-env.sh}" "${QNX_TARGET:?Run: source ~/qnx800/qnxsdp-env.sh}"
ws=${QNX_WORKSPACE:-$HOME/qnx_workspace}
jobs=${JOBS:-$(nproc)}
ver=8.0
sha512=96f01fc3b881e208e8d35d858b2f60627f298b06103195e3e753b1c6429810d7a484d4daeebad6d0810172616383d103dfb5fcadc4512726c3719800d24a3fde
cross=x86_64-pc-nto-qnx8.0.0-
src=$ws/ffmpeg-$ver
build=$ws/ffmpeg-x86_64-build
prefix=$ws/ffmpeg-x86_64

mkdir -p "$ws/ffmpeg-dl" && cd "$ws"
tarball=$ws/ffmpeg-dl/ffmpeg-$ver.tar.xz
[ -f "$tarball" ] || curl -fL -o "$tarball" "https://ffmpeg.org/releases/ffmpeg-$ver.tar.xz"
echo "$sha512  $tarball" | sha512sum -c - >/dev/null || { echo "checksum mismatch: $tarball"; exit 1; }
[ -d "$src" ] || tar -xf "$tarball" -C "$ws"

asm=()
command -v nasm >/dev/null || { asm=(--disable-x86asm); echo "nasm not found: building without x86 SIMD assembly (slower decoding)"; }

mkdir -p "$build" && cd "$build"
"$src/configure" \
    --prefix="$prefix" \
    --enable-cross-compile --target-os=qnx --arch=x86_64 --cross-prefix="$cross" \
    --pkg-config=false \
    --enable-static --disable-shared --enable-pic --enable-pthreads \
    --disable-debug --disable-doc --disable-programs --disable-autodetect \
    --disable-avdevice --disable-avfilter --disable-swresample \
    --disable-everything \
    --enable-network \
    --enable-protocol=file,tcp,udp,rtp \
    --enable-demuxer=rtsp,matroska,mov,h264 \
    --enable-muxer=matroska \
    --enable-parser=h264 \
    --enable-decoder=h264 \
    "${asm[@]}"

make -j "$jobs"
make install
echo "FFmpeg $ver for QNX x86_64 installed in $prefix"
