// Smoke test for the QNX target: proves the C++17 toolchain and the C++ runtime on the
// image work together (standard library, threads, monotonic clock).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

static std::optional<int> parse(const std::string& s) {
    try { return std::stoi(s); } catch (...) { return std::nullopt; }
}

int main() {
    const auto start = std::chrono::steady_clock::now();
    std::vector<int> results(4, 0);
    std::vector<std::thread> workers;
    for (int i = 0; i < 4; ++i) workers.emplace_back([&results, i] { results[i] = (i + 1) * (i + 1); });
    for (auto& w : workers) w.join();

    const std::map<std::string, int> squares{{"one", results[0]}, {"two", results[1]}, {"three", results[2]}, {"four", results[3]}};
    int sum = 0;
    for (const auto& [name, value] : squares) sum += value;        // structured bindings (C++17)

    const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
    std::printf("C++%ld, 4 threads, sum of squares %d, parse(\"42\") = %d, took %lld us\n",
                __cplusplus / 100 % 100, sum, parse("42").value_or(-1), static_cast<long long>(micros));
    return (sum == 30 && parse("42") == 42 && !parse("x")) ? EXIT_SUCCESS : EXIT_FAILURE;
}
