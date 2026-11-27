#!/bin/bash
# Cross-build TensorFlow Lite (with XNNPACK) for QNX SDP 8.0, x86_64, as static libraries.
#
# Uses the QNX port: toolchain file and patches from qnx-ports/build-files (ports/tensorflow)
# and the qnx-ports/tensorflow fork (branch qnx_v2.16.1). Unlike the port's own Makefile this
# builds only the C++ library: no Python wrapper, no numpy, no kernel tests, and nothing is
# installed into the SDP ($QNX_TARGET is left untouched).
#
# Usage:  source ~/qnx800/qnxsdp-env.sh && tools/build_tflite_qnx.sh
# Output: $QNX_WORKSPACE/tflite-x86_64/   (build tree; our CMake links against it)
# Needs:  git, cmake, make, patch. cmake itself downloads about a dozen dependencies, so an
#         application firewall must allow /usr/bin/cmake. Sources and build go in
#         $QNX_WORKSPACE (default ~/qnx_workspace), outside this repository: about 1.5 GB.
set -eu
: "${QNX_HOST:?Run: source ~/qnx800/qnxsdp-env.sh}" "${QNX_TARGET:?Run: source ~/qnx800/qnxsdp-env.sh}"
ws=${QNX_WORKSPACE:-$HOME/qnx_workspace}
jobs=${JOBS:-$(nproc)}
mkdir -p "$ws" && cd "$ws"

[ -d build-files ] || git clone --depth 1 https://github.com/qnx-ports/build-files.git
[ -d tensorflow ]  || git clone --depth 1 -b qnx_v2.16.1 https://github.com/qnx-ports/tensorflow.git

port=$ws/build-files/ports/tensorflow
build=$ws/tflite-x86_64
# -funsafe-math-optimizations from the port's flags is left out on purpose: the port's README
# lists kernel tests that fail with it, and we compare landmarks against a reference.
flags="-D_QNX_SOURCE -DFARMHASH_LITTLE_ENDIAN -D__LITTLE_ENDIAN__ -Wno-ignored-attributes"

# CMake 4 refuses projects that ask for compatibility below 3.5; several dependencies still do.
export CMAKE_POLICY_VERSION_MINIMUM=3.5

cmake -S "$ws/tensorflow/tensorflow/lite" -B "$build" \
    -DCMAKE_TOOLCHAIN_FILE="$port/qnx.nto.toolchain.cmake" \
    -DCMAKE_SYSTEM_PROCESSOR=x86_64 \
    -DCPUVARDIR=x86_64 \
    -DCMAKE_BUILD_TYPE=Release \
    -DEXTRA_CMAKE_C_FLAGS="$flags" \
    -DEXTRA_CMAKE_CXX_FLAGS="$flags" \
    -DBUILD_SHARED_LIBS=OFF \
    -DTFLITE_ENABLE_XNNPACK=ON \
    -DXNNPACK_ENABLE_ASSEMBLY=OFF \
    -DTFLITE_ENABLE_INSTALL=OFF \
    -DTFLITE_KERNEL_TEST=OFF \
    -DQNX_PATCH_DIR="$port/patches" \
    -DOVERRIDABLE_FETCH_CONTENT_cpuinfo_GIT_REPOSITORY=https://github.com/qnx-ports/cpuinfo \
    -DOVERRIDABLE_FETCH_CONTENT_cpuinfo_GIT_TAG=qnx \
    -DOVERRIDABLE_FETCH_CONTENT_ruy_GIT_REPOSITORY=https://github.com/qnx-ports/ruy \
    -DOVERRIDABLE_FETCH_CONTENT_ruy_GIT_TAG=master \
    -DOVERRIDABLE_FETCH_CONTENT_abseil-cpp_GIT_REPOSITORY=https://github.com/qnx-ports/abseil-cpp.git \
    -DOVERRIDABLE_FETCH_CONTENT_abseil-cpp_GIT_TAG=qnx_20230802.1 \
    -DOVERRIDABLE_FETCH_CONTENT_farmhash_GIT_REPOSITORY=https://github.com/qnx-ports/farmhash.git \
    -DOVERRIDABLE_FETCH_CONTENT_farmhash_GIT_TAG=qnx \
    -DOVERRIDABLE_FETCH_CONTENT_eigen_GIT_REPOSITORY=https://github.com/qnx-ports/eigen.git \
    -DOVERRIDABLE_FETCH_CONTENT_eigen_GIT_TAG=qnx_v3.4.1

cmake --build "$build" --target tensorflow-lite -j "$jobs"
echo "TFLite for QNX x86_64 built in $build"
