# Smoke tests for the toolchain and the image. Copy to the target and run:
#   tools/qnx_run.sh build/qnx-x86_64/bin/hello_qnx
add_executable(hello_qnx hello_qnx.c)
add_executable(hello_cxx17 hello_cxx17.cpp)
