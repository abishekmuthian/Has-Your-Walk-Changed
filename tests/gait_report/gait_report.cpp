// gait_report: run gait-core on recorded pose landmarks and print the reports as JSON.
//
// Step 7 of PLAN.md: the check that the C++ port computes what the Python prototype
// (prototype/gait.py, built on SciPy) computes from the same landmarks, on the host and on
// QNX. prototype/check_cpp_port.py writes the input file and compares the output.
//
// Usage: gait_report [--crossings] CASES.bin     (or "-" to read the cases from standard input)
//   --crossings  instead of one report per case, split each case into crossings and assess
//                each one with the gate (gait/crossings.hpp; step 9), for comparison with
//                prototype/pool_crossings.py and crossing_speed.py (prototype/check_crossings.py).
//                The frame rate is 1 / the median interval of the case's timestamps.
//
// Input, little-endian: "GAITCASE", int32 version (1), int32 number of cases; then per case
//   int32 name length, name bytes
//   int32 walking direction (0 automatic, 1 left to right, 2 right to left)
//   int32 minimum cycles per side, int32 frame count, int32 picture width, int32 picture height
//   per frame: int32 frame index, int32 has pose (0 or 1), float64 timestamp in seconds,
//              and if it has a pose 33 landmarks of 8 float64 each:
//              normalised x y z, world x y z, visibility, presence
// Output: a JSON array with one object per case. Numbers are printed with 17 significant
// digits, which is enough to give back the same double.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "gait/crossings.hpp"
#include "gait/gait_analyzer.hpp"
#include "gait/report_json.hpp"

using namespace gait;

namespace {

struct Reader {
    std::FILE* file;

    void bytes(void* destination, std::size_t size) {
        if (size != 0 && std::fread(destination, 1, size, file) != size) throw std::runtime_error("input ends too early");
    }
    std::int32_t int32() {
        std::int32_t value;
        bytes(&value, sizeof value);
        return value;
    }
    double float64() {
        double value;
        bytes(&value, sizeof value);
        return value;
    }
};

struct Case {
    std::string name;
    AnalysisConfig config;
    std::vector<FrameLandmarks> frames;
};

Case readCase(Reader& in) {
    Case c;
    const std::int32_t nameLength = in.int32();
    if (nameLength < 0 || nameLength > 4096) throw std::runtime_error("bad case name length");
    c.name.resize(static_cast<std::size_t>(nameLength));
    in.bytes(c.name.data(), c.name.size());
    const std::int32_t direction = in.int32();
    if (direction < 0 || direction > 2) throw std::runtime_error("bad walking direction");
    const WalkingDirection directions[] = {WalkingDirection::Auto, WalkingDirection::LeftToRight, WalkingDirection::RightToLeft};
    c.config.walkingDirection = directions[direction];
    c.config.minimumCyclesPerSide = in.int32();
    const std::int32_t frameCount = in.int32();
    const std::int32_t width = in.int32();
    const std::int32_t height = in.int32();
    if (frameCount < 0 || frameCount > 10000000) throw std::runtime_error("bad frame count");
    c.frames.resize(static_cast<std::size_t>(frameCount));
    for (FrameLandmarks& frame : c.frames) {
        frame.frameIndex = in.int32();
        const bool hasPose = in.int32() != 0;
        frame.timestampSeconds = in.float64();
        frame.imageWidth = width;
        frame.imageHeight = height;
        if (!hasPose) continue;
        frame.landmarks.resize(PoseLandmarkIndex::COUNT);
        for (LandmarkSample& s : frame.landmarks) {
            double v[8];
            in.bytes(v, sizeof v);
            s.normalized = Vec3{v[0], v[1], v[2]};
            s.world = Vec3{v[3], v[4], v[5]};
            s.visibility = v[6];
            s.presence = v[7];
        }
    }
    return c;
}

// Frame rate from the timestamps, as GaitAnalyzer finds it: 1 / the median interval.
double framesPerSecond(const std::vector<FrameLandmarks>& frames) {
    std::vector<double> d;
    for (std::size_t i = 1; i < frames.size(); ++i) d.push_back(frames[i].timestampSeconds - frames[i - 1].timestampSeconds);
    if (d.empty()) throw std::runtime_error("a case needs two frames for --crossings");
    std::sort(d.begin(), d.end());
    return 1.0 / d[d.size() / 2];
}

void printCrossings(const Case& c) {
    const double fps = framesPerSecond(c.frames);
    std::printf(",\"framesPerSecond\":");
    json::number(stdout, fps);
    std::printf(",\"crossings\":[");
    const std::vector<Crossing> crossings = findCrossings(c.frames, fps);
    for (std::size_t k = 0; k < crossings.size(); ++k) {
        std::printf("%s\n {\"assessment\":", k ? "," : "");
        json::crossing(stdout, assessCrossing(c.frames, crossings[k], fps));
        std::printf("}");
    }
    std::printf("]");
}

}  // namespace

int main(int argc, char** argv) {
    const bool crossings = argc == 3 && std::strcmp(argv[1], "--crossings") == 0;
    if (argc != 2 && !crossings) {
        std::fprintf(stderr, "usage: gait_report [--crossings] CASES.bin   (\"-\" reads standard input)\n");
        return 2;
    }
    const char* path = argv[argc - 1];
    std::FILE* file = std::strcmp(path, "-") == 0 ? stdin : std::fopen(path, "rb");
    if (!file) {
        std::fprintf(stderr, "gait_report: cannot open %s\n", path);
        return 1;
    }
    try {
        Reader in{file};
        char magic[8];
        in.bytes(magic, sizeof magic);
        if (std::memcmp(magic, "GAITCASE", 8) != 0 || in.int32() != 1) throw std::runtime_error("not a gait case file, version 1");
        const std::int32_t caseCount = in.int32();
        std::printf("[");
        for (std::int32_t i = 0; i < caseCount; ++i) {
            const Case c = readCase(in);
            std::printf("%s\n {\"name\":", i ? "," : "");
            json::string(stdout, c.name);
            // A recording the analyzer refuses outright is reported, not fatal: the checker compares that too.
            try {
                if (crossings) {
                    printCrossings(c);
                } else {
                    const AnalysisReport report = GaitAnalyzer().analyze(c.frames, c.config);
                    std::printf(",\"report\":");
                    json::report(stdout, report);
                }
            } catch (const std::invalid_argument& e) {
                std::printf(",\"error\":");
                json::string(stdout, e.what());
            }
            std::printf("}");
        }
        std::printf("\n]\n");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "gait_report: %s\n", e.what());
        return 1;
    }
    return 0;
}
