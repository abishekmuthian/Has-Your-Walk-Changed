// pose_clip: run the pose pipeline (pose/, TensorFlow Lite) over every frame of a recorded
// clip on QNX and save the landmarks, for comparison with MediaPipe on the host.
//
// Step 8 of PLAN.md. The clip is decoded here with our FFmpeg build, or arrives as raw RGB
// frames on standard input (frames decoded on the host by the same decoder that made the
// reference landmarks, so that a difference in the landmarks cannot come from the decoding).
// prototype/check_pose_clip.py feeds the frames and compares the result.
//
// Usage: pose_clip DETECTOR.tflite LANDMARKS.tflite SOURCE OUT.poseclip [options]
//   SOURCE            a video file (Matroska, MP4), or "-" with --raw
//   OUT.poseclip      landmarks of every frame; "-" writes to standard output
//   --raw WxH         SOURCE is "-": 8-bit RGB frames of this size on standard input
//   --fps F           frame rate for the timestamps (default: the file's; required with --raw)
//   --frames N        stop after N frames
//   --threads N       XNNPACK threads per model (default 2)
//   --no-tracking     run the person detector on every frame
//   --no-smoothing    no filtering over time
//   --gait-case FILE  also write the landmarks as one case for tests/gait_report
//   --dump-frame N FILE.ppm   save frame N as it goes into the pipeline
//
// Frame i gets the timestamp round(i * 1000 / fps) milliseconds, which is what
// prototype/extract_landmarks.py gave MediaPipe.
//
// OUT.poseclip: the format is described in pose/include/pose/poseclip.hpp.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" {
#include <libavutil/log.h>
}

#include "pose/pose_tracker.hpp"
#include "pose/poseclip.hpp"
#include "video/file_reader.hpp"

namespace {

using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

struct FrameSource {
    int width = 0, height = 0;
    double fps = 0;  // 0 if unknown
    std::vector<std::uint8_t> rgb;
    virtual ~FrameSource() = default;
    virtual bool next() = 0;  // fills rgb; false at the end
};

// Raw 8-bit RGB frames on standard input.
struct RawSource : FrameSource {
    RawSource(int w, int h) {
        width = w; height = h;
        rgb.resize(static_cast<std::size_t>(w) * h * 3);
    }
    bool next() override { return std::fread(rgb.data(), 1, rgb.size(), stdin) == rgb.size(); }
};

// A video file decoded with FFmpeg and converted to RGB (video::FileReader).
struct VideoSource : FrameSource {
    video::FileReader reader;
    explicit VideoSource(const std::string& path) : reader(path) {
        width = reader.width(); height = reader.height();
        fps = reader.fps();
    }
    bool next() override { return reader.next(rgb); }
};

using Record = pose::ClipFrame;

template <typename T>
void put(std::FILE* f, T value) {
    if (std::fwrite(&value, sizeof value, 1, f) != 1) throw std::runtime_error("write failed");
}

// One case in the format tests/gait_report reads: direction found automatically, two cycles
// per side, as the reference reports were made.
void writeGaitCase(const std::string& path, const std::string& name, const std::vector<Record>& records, int width, int height) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) throw std::runtime_error("cannot write " + path);
    std::fwrite("GAITCASE", 1, 8, f);
    put<std::int32_t>(f, 1);
    put<std::int32_t>(f, 1);
    put<std::int32_t>(f, static_cast<std::int32_t>(name.size()));
    std::fwrite(name.data(), 1, name.size(), f);
    put<std::int32_t>(f, 0);
    put<std::int32_t>(f, 2);
    put<std::int32_t>(f, static_cast<std::int32_t>(records.size()));
    put<std::int32_t>(f, width);
    put<std::int32_t>(f, height);
    for (const Record& r : records) {
        put<std::int32_t>(f, r.index);
        put<std::int32_t>(f, r.result.found ? 1 : 0);
        put<double>(f, r.seconds);
        if (!r.result.found) continue;
        for (int i = 0; i < pose::kLandmarkCount; ++i) {
            const pose::Landmark& n = r.result.image[i];
            const pose::Landmark& w = r.result.world[i];
            const double v[8] = {n.x, n.y, n.z, w.x, w.y, w.z, n.visibility, n.presence};
            if (std::fwrite(v, sizeof v, 1, f) != 1) throw std::runtime_error("write failed");
        }
    }
    if (std::fclose(f) != 0) throw std::runtime_error("cannot write " + path);
}

void writePpm(const std::string& path, const FrameSource& source) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) throw std::runtime_error("cannot write " + path);
    std::fprintf(f, "P6\n%d %d\n255\n", source.width, source.height);
    std::fwrite(source.rgb.data(), 1, source.rgb.size(), f);
    std::fclose(f);
}

struct Spread {
    double mean = 0, median = 0, p95 = 0, max = 0;
    int count = 0;
};
Spread spread(std::vector<double> v) {
    Spread s;
    s.count = static_cast<int>(v.size());
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    for (double x : v) s.mean += x;
    s.mean /= v.size();
    s.median = v[v.size() / 2];
    s.p95 = v[std::min(v.size() - 1, static_cast<std::size_t>(v.size() * 0.95))];
    s.max = v.back();
    return s;
}
int run(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr, "usage: pose_clip DETECTOR.tflite LANDMARKS.tflite SOURCE|- OUT.poseclip|- [--raw WxH] [--fps F] [--frames N]\n"
                             "                 [--threads N] [--no-tracking] [--no-smoothing] [--gait-case FILE] [--dump-frame N FILE.ppm]\n");
        return 2;
    }
    const std::string sourcePath = argv[3], outPath = argv[4];
    pose::Options options;
    int rawWidth = 0, rawHeight = 0, maxFrames = -1, dumpFrame = -1;
    double fps = 0;
    std::string gaitCasePath, dumpPath;
    for (int i = 5; i < argc; i++) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--raw" && more) {
            if (std::sscanf(argv[++i], "%dx%d", &rawWidth, &rawHeight) != 2 || rawWidth < 1 || rawHeight < 1) { std::fprintf(stderr, "--raw wants WIDTHxHEIGHT\n"); return 2; }
        } else if (a == "--fps" && more) fps = std::atof(argv[++i]);
        else if (a == "--frames" && more) maxFrames = std::atoi(argv[++i]);
        else if (a == "--threads" && more) options.threads = std::atoi(argv[++i]);
        else if (a == "--no-tracking") options.tracking = false;
        else if (a == "--no-smoothing") options.smoothing = false;
        else if (a == "--gait-case" && more) gaitCasePath = argv[++i];
        else if (a == "--dump-frame" && i + 2 < argc) { dumpFrame = std::atoi(argv[++i]); dumpPath = argv[++i]; }
        else { std::fprintf(stderr, "unknown or incomplete option: %s\n", a.c_str()); return 2; }
    }
    const bool raw = rawWidth > 0;
    if (raw != (sourcePath == "-")) { std::fprintf(stderr, "SOURCE \"-\" and --raw WxH go together\n"); return 2; }

    // Everything for people goes to standard error, so OUT may be standard output.
    std::FILE* log = stderr;
    av_log_set_level(AV_LOG_WARNING);
    std::unique_ptr<FrameSource> source;
    if (raw) source.reset(new RawSource(rawWidth, rawHeight));
    else source.reset(new VideoSource(sourcePath));
    if (fps <= 0) fps = source->fps;
    if (!(fps > 0)) { std::fprintf(stderr, "frame rate unknown: give --fps\n"); return 2; }

    pose::PoseTracker tracker(argv[1], argv[2], options);
    std::fprintf(log, "source: %s, %dx%d, %.3f frames per second; models loaded in %.0f ms; %d threads; tracking %s, smoothing %s\n",
                 raw ? "raw RGB frames on standard input" : sourcePath.c_str(), source->width, source->height, fps,
                 tracker.modelLoadMs(), options.threads, options.tracking ? "on" : "off", options.smoothing ? "on" : "off");

    std::vector<Record> records;
    const Clock::time_point begin = Clock::now();
    for (int index = 0; maxFrames < 0 || index < maxFrames; ++index) {
        const Clock::time_point start = Clock::now();
        if (!source->next()) break;
        Record r;
        r.index = index;
        r.frameMs = msSince(start);
        r.seconds = index / fps;
        if (index == dumpFrame) writePpm(dumpPath, *source);
        const pose::ImageView view{source->rgb.data(), source->width, source->height, source->width * 3};
        const std::int64_t milliseconds = static_cast<std::int64_t>(std::nearbyint(index * 1000.0 / fps));
        r.result = tracker.process(view, milliseconds * 1000);
        records.push_back(r);
    }
    const double wallMs = msSince(begin);
    if (records.empty()) { std::fprintf(stderr, "no frames\n"); return 1; }

    std::FILE* out = outPath == "-" ? stdout : std::fopen(outPath.c_str(), "wb");
    if (!out) { std::fprintf(stderr, "cannot write %s\n", outPath.c_str()); return 1; }
    pose::writePoseClip(out, records, source->width, source->height, fps);
    if ((out == stdout ? std::fflush(out) : std::fclose(out)) != 0) { std::fprintf(stderr, "cannot write %s\n", outPath.c_str()); return 1; }
    if (!gaitCasePath.empty()) {
        const std::size_t slash = sourcePath.find_last_of('/');
        writeGaitCase(gaitCasePath, raw ? "standard input" : sourcePath.substr(slash == std::string::npos ? 0 : slash + 1),
                      records, source->width, source->height);
    }

    int poses = 0, detectorRuns = 0, detectorMisses = 0, lost = 0;
    std::vector<double> frameMs, detectorMs, landmarkMs, otherMs, totalMs;
    for (const Record& r : records) {
        const pose::Result& p = r.result;
        poses += p.found;
        detectorRuns += p.detectorRan;
        detectorMisses += p.detectorRan && !p.landmarkModelRan;
        lost += p.landmarkModelRan && !p.found;
        frameMs.push_back(r.frameMs);
        if (p.detectorRan) detectorMs.push_back(p.detectorMs);
        if (p.landmarkModelRan) { landmarkMs.push_back(p.landmarkMs); otherMs.push_back(p.otherMs); }
        totalMs.push_back(r.frameMs + p.detectorMs + p.landmarkMs + p.otherMs);
    }
    const int frames = static_cast<int>(records.size());
    std::fprintf(log, "%d frames, %d with a pose; detector ran on %d frames (found nobody on %d); landmark model rejected its region on %d frames\n",
                 frames, poses, detectorRuns, detectorMisses, lost);
    const auto line = [&](const char* what, const Spread& s) {
        if (s.count == 0) std::fprintf(log, "  %-34s not run\n", what);
        else std::fprintf(log, "  %-34s %5d times: mean %6.1f ms, median %6.1f, 95%% under %6.1f, slowest %6.1f\n", what, s.count, s.mean, s.median, s.p95, s.max);
    };
    line(raw ? "read a frame" : "decode and convert a frame", spread(frameMs));
    line("detector (with its input)", spread(detectorMs));
    line("landmark model (with its input)", spread(landmarkMs));
    line("after the landmark model", spread(otherMs));
    line("whole frame", spread(totalMs));
    std::fprintf(log, "  %.1f s for %d frames: %.1f frames per second (the clip has %.1f)\n", wallMs / 1000, frames, frames * 1000.0 / wallMs, fps);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "pose_clip: %s\n", e.what());
        return 1;
    }
}
