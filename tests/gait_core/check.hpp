// A very small test harness, so the unit tests need nothing but the C++ library and build
// the same way for the host and for QNX.
//
//   TEST(name) { CHECK(condition); CHECK_NEAR(expected, actual, tolerance); }
//
// A failed check prints where and what, marks the test as failed and lets it go on.
#pragma once

#include <cmath>
#include <cstdio>
#include <exception>
#include <vector>

namespace check {

struct Case {
    const char* name;
    void (*run)();
};

inline std::vector<Case>& cases() {
    static std::vector<Case> all;
    return all;
}

inline int& failures() {
    static int count = 0;
    return count;
}

struct Registrar {
    Registrar(const char* name, void (*run)()) { cases().push_back({name, run}); }
};

inline void fail(const char* file, int line, const char* what) {
    std::printf("    %s:%d: %s\n", file, line, what);
    ++failures();
}

inline void near(const char* file, int line, const char* what, double expected, double actual, double tolerance) {
    if (std::fabs(expected - actual) <= tolerance) return;  // false for NaN, which fails
    std::printf("    %s:%d: %s: expected %.17g, got %.17g (tolerance %g)\n", file, line, what, expected, actual, tolerance);
    ++failures();
}

// Runs every registered test; returns the process exit status.
inline int runAll() {
    int failed = 0;
    for (const Case& c : cases()) {
        const int before = failures();
        try {
            c.run();
        } catch (const std::exception& e) {
            std::printf("    unexpected exception: %s\n", e.what());
            ++failures();
        }
        const bool ok = failures() == before;
        std::printf("%s  %s\n", ok ? "ok  " : "FAIL", c.name);
        if (!ok) ++failed;
    }
    std::printf("%zu tests, %d failed\n", cases().size(), failed);
    return failed == 0 ? 0 : 1;
}

}  // namespace check

#define TEST(name)                                                  \
    static void name();                                             \
    static const check::Registrar registrar_##name(#name, &name);   \
    static void name()

#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) check::fail(__FILE__, __LINE__, "CHECK(" #condition ")"); \
    } while (0)

#define CHECK_NEAR(expected, actual, tolerance) \
    check::near(__FILE__, __LINE__, #actual, (expected), (actual), (tolerance))

#define CHECK_THROWS(expression, exception_type)                                            \
    do {                                                                                    \
        bool thrown = false;                                                                \
        try {                                                                               \
            (void)(expression);                                                             \
        } catch (const exception_type&) {                                                   \
            thrown = true;                                                                  \
        }                                                                                   \
        if (!thrown) check::fail(__FILE__, __LINE__, "expected " #exception_type " from " #expression); \
    } while (0)
