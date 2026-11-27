// gait_core_tests: unit tests of gait-core. Portable; runs on the host and on QNX.
//   host:  ctest --preset host        (or build/host/bin/gait_core_tests)
//   QNX:   tools/qnx_run.sh build/qnx-x86_64/bin/gait_core_tests
#include "check.hpp"

int main() { return check::runAll(); }
