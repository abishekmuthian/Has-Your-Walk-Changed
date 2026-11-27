// notify_wait: open a /dev/gait file and wait with select() until gait-resmgr says it has changed
// since it was opened (step 11). Prints "changed after S s" (exit 0) or "no change in S s" (exit 1).
// Usage: notify_wait FILE SECONDS [DELAY]   (DELAY: seconds between open and select)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <fcntl.h>
#include <sys/select.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc != 3 && argc != 4) { std::fprintf(stderr, "usage: notify_wait FILE SECONDS [DELAY]\n"); return 2; }
    const int fd = open(argv[1], O_RDONLY);
    if (fd < 0) { std::perror(argv[1]); return 2; }
    if (argc == 4) sleep(static_cast<unsigned>(std::atoi(argv[3])));
    timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    timeval limit{std::atoi(argv[2]), 0};
    const int n = select(fd + 1, &set, nullptr, nullptr, &limit);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    const double s = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    if (n < 0) { std::perror("select"); return 2; }
    std::printf(n > 0 ? "changed after %.2f s\n" : "no change in %.2f s\n", s);
    return n > 0 ? 0 : 1;
}
