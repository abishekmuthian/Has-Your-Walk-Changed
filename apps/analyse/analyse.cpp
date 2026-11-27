// gait-analyse: turn the walk segments that gait-capture recorded into landmarks and gait reports.
//
// Step 9 of PLAN.md ("Step 9: continuous recording", part 3). Runs next to gait-capture on QNX,
// at a lower priority than every gait-capture thread, so the camera reader and the detector
// never wait for it.
//
// Every --poll seconds it looks in DIR/segments for finished segments (NAME.mkv and NAME.csv,
// written by gait-capture, with no NAME.json yet) and takes them oldest first:
//   1. decodes NAME.mkv and runs the pose tracker (pose/, MediaPipe's video mode) on every
//      frame, frame i at i / --fps seconds, as in steps 8 and the pooling test;
//   2. splits the landmarks into crossings and assesses each with the gate agreed on Nov 16,
//      2026 (gait/crossings.hpp: side-on part, one complete cycle per side, alternating heel
//      strikes, leg visibility, hip travel), with the gait report of each side-on part. Times and
//      speed use the segment's own frame rate, fitted to the arrival times (gait/clock.hpp);
//      pose tracking and frame windows stay at --fps. Cycles with a stance share below 50% are
//      left out before the gate counts them;
//   3. writes NAME.poseclip (landmarks, the format of tests/pose_clip) and then NAME.json (the
//      result; its presence marks the segment as done, and gait-capture's disk guard deletes
//      only segments that have one);
//      Between 2 and 3 it also looks for the walker's face in every frame with a pose and turns
//      the best 8 usable faces into a signature (face/). The signature, the best face picture and
//      the passing crossings go to gait-resmgr (devctl on --gait/ctl, step 11), which owns the
//      people directory: it finds the person (people/), keeps the picture and stores the
//      crossings the scores are made of. NAME.json gets only the person's id; signatures, names
//      and pictures never reach it. A segment with fewer than 4 usable faces has no person. A
//      face failure is reported in NAME.json as faceError, a store failure as scoreError; the
//      gait report is written all the same. While --gait is not there (gait-resmgr restarting)
//      it waits, so that no walk is lost; sending a segment again is harmless.
//   4. deletes NAME.mkv unless a crossing passes the gate (decision of Nov 17, 2026; keep all
//      with --keep-all-video). NAME.csv stays: it holds the QNX arrival time of every frame,
//      keyed by the same frame numbers as the events in NAME.json.
// A segment that cannot be analysed (it does not decode, or gives fewer frames than CSV rows)
// gets a NAME.json with an "error" and keeps its video.
// DIR/analyse.status holds a one-line summary, rewritten after every segment and poll.
// SIGTERM or SIGINT stops at the next frame; the unfinished segment is done again next start.
//
// Usage: gait-analyse [options]
//   --dir DIR          gait-capture's output directory (default /data/gait)
//   --models DIR       holds pose_detector.tflite and pose_landmarks_detector.tflite (default /data/pose)
//   --faces DIR        holds face_detector.tflite and face_recogniser.tflite (default /data/face);
//                      without the two files people are not told apart
//   --gait PATH        gait-resmgr's directory (default /dev/gait); "none": analyse without people
//                      and without storing crossings (checks only)
//   --fps F            frame rate for the frame times (default 25)
//   --threads N        XNNPACK threads per model (default 2)
//   --priority N       priority of all threads (default 8; gait-capture's lowest is 9; 0: no change)
//   --poll S           seconds between looks for new segments (default 10)
//   --once             analyse what is there and exit
//   --keep-all-video   do not delete the video of segments without a passing crossing
//   --noise P          test only (default 0, off): change each colour value of every decoded frame
//                      by one step up or down with probability P before pose, as
//                      prototype/check_pose_clip.py frames --noise does (an invisible change; the
//                      spread of results between seeds is the pipeline's own error)
//   --seed S           test only: the noise's seed (default 1); each segment's noise also depends
//                      on its name, so a run can be repeated exactly
#include <algorithm>
#include <atomic>
#include <random>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <stdexcept>
#include <string>
#include <memory>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
#include <libavutil/log.h>
}

#include "face/face.hpp"
#include "gait/clock.hpp"
#include "gait/crossings.hpp"
#include "gait/report_json.hpp"
#include "gait_resmgr.hpp"
#include "people/service.hpp"
#include "pose/pose_tracker.hpp"
#include "pose/poseclip.hpp"
#include "video/ffmpeg_util.hpp"
#include "video/file_reader.hpp"

namespace {

std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }

std::string utcText(const char* format) {
    const std::time_t now = std::time(nullptr);
    std::tm tm;
    gmtime_r(&now, &tm);
    char buf[64];
    std::strftime(buf, sizeof buf, format, &tm);
    return buf;
}

void logMsg(const char* format, ...) {
    char text[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    std::printf("%s %s\n", utcText("%Y-%m-%d %H:%M:%S").c_str(), video::maskCredentials(text).c_str());
}

void ffmpegLine(const char* line) {
    std::string text = line;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    logMsg("ffmpeg: %s", text.c_str());
}

using Clock = std::chrono::steady_clock;
double secondsSince(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

bool exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

struct Settings {
    std::string dir = "/data/gait";
    std::string models = "/data/pose";
    std::string faces = "/data/face";
    std::string gait = "/dev/gait";  // "none": no people, nothing stored
    double fps = 25.0;
    int threads = 2;
    int priority = 8;
    double poll = 10.0;
    bool once = false;
    bool keepAllVideo = false;
    double noise = 0;           // test only: share of colour values changed by one step
    std::uint64_t seed = 1;
};

struct Totals {
    long withPerson = 0;
    long analysed = 0, failed = 0, crossings = 0, passing = 0, videoDeleted = 0;
    double busySeconds = 0;
    std::string last;
};

// Segments ready for analysis (NAME.mkv and NAME.csv, no NAME.json), oldest first.
std::vector<std::string> pendingSegments(const std::string& segDir) {
    std::vector<std::string> names;
    DIR* d = opendir(segDir.c_str());
    if (!d) return names;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        if (n.rfind("seg_", 0) != 0 || n.size() < 9 || n.compare(n.size() - 4, 4, ".mkv") != 0) continue;
        const std::string name = n.substr(0, n.size() - 4);
        if (exists(segDir + "/" + name + ".csv") && !exists(segDir + "/" + name + ".json")) names.push_back(name);
    }
    closedir(d);
    std::sort(names.begin(), names.end());  // names start with the UTC time
    return names;
}

// Rows of gait-capture's CSV, the arrival times and the mean frame rate (frames per second of QNX clock).
struct CsvInfo {
    long rows = 0;
    std::vector<std::int64_t> arrivalNs;
    double arrivalFps = 0;
};
CsvInfo readCsv(const std::string& path) {
    CsvInfo info;
    std::FILE* f = std::fopen(path.c_str(), "r");
    if (!f) throw std::runtime_error("cannot read " + path);
    char line[512];
    long long first = 0, last = 0;
    bool header = true;
    while (std::fgets(line, sizeof line, f)) {
        if (header) { header = false; continue; }
        // frame,packet_index,camera_pts,camera_pts_s,arrival_ns,...
        const char* p = line;
        for (int comma = 0; comma < 4 && p; ++comma) {
            p = std::strchr(p, ',');
            if (p) ++p;
        }
        if (!p) continue;
        const long long arrival = std::atoll(p);
        if (info.rows == 0) first = arrival;
        last = arrival;
        info.arrivalNs.push_back(arrival);
        ++info.rows;
    }
    std::fclose(f);
    if (info.rows > 1 && last > first) info.arrivalFps = (info.rows - 1) / ((last - first) / 1e9);
    return info;
}

// Remove half-written results of a run that was killed; the segment is simply analysed again.
void removeLeftovers(const std::string& segDir) {
    DIR* d = opendir(segDir.c_str());
    if (!d) return;
    std::vector<std::string> names;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        for (const char* tail : {".poseclip.part", ".json.part"}) {
            const std::size_t k = std::strlen(tail);
            if (n.rfind("seg_", 0) == 0 && n.size() > k && n.compare(n.size() - k, k, tail) == 0) names.push_back(n);
        }
    }
    closedir(d);
    for (const std::string& n : names) unlink((segDir + "/" + n).c_str());
    if (!names.empty()) logMsg("removed %zu half-written files of a run that did not stop cleanly", names.size());
}

gait::FrameLandmarks toGait(const pose::ClipFrame& f, int width, int height) {
    gait::FrameLandmarks out;
    out.frameIndex = f.index;
    out.timestampSeconds = f.seconds;
    out.imageWidth = width;
    out.imageHeight = height;
    if (!f.result.found) return out;
    out.landmarks.resize(pose::kLandmarkCount);
    for (int i = 0; i < pose::kLandmarkCount; ++i) {
        const pose::Landmark& n = f.result.image[i];
        const pose::Landmark& w = f.result.world[i];
        gait::LandmarkSample& s = out.landmarks[i];
        s.normalized = gait::Vec3{n.x, n.y, n.z};
        s.world = gait::Vec3{w.x, w.y, w.z};
        s.visibility = n.visibility;
        s.presence = n.presence;
    }
    return out;
}

// Write `path` through PATH.part and a rename, so a reader never sees half a file.
template <typename Fill>
void writeFile(const std::string& path, const char* mode, Fill fill) {
    const std::string part = path + ".part";
    std::FILE* f = std::fopen(part.c_str(), mode);
    if (!f) throw std::runtime_error("cannot write " + part + ": " + std::strerror(errno));
    try {
        fill(f);
    } catch (...) {
        std::fclose(f);
        unlink(part.c_str());
        throw;
    }
    if (std::fclose(f) != 0 || std::rename(part.c_str(), path.c_str()) != 0) {
        unlink(part.c_str());
        throw std::runtime_error("cannot write " + path + ": " + std::strerror(errno));
    }
}

void writeError(const std::string& base, const std::string& name, const std::string& what) {
    writeFile(base + ".json", "w", [&](std::FILE* f) {
        std::fprintf(f, "{\"segment\":");
        gait::json::string(f, name);
        std::fprintf(f, ",\"program\":\"gait-analyse\",\"analysedUtc\":\"%s\",\"error\":", utcText("%Y-%m-%dT%H:%M:%SZ").c_str());
        gait::json::string(f, what);
        std::fprintf(f, ",\"videoKept\":true}\n");
    });
}

const double kMinimumStanceShare = 0.5;  // "Rules for the score", item 5
const int kBestFaces = 8;     // faces averaged into a segment's signature
const int kMinFaces = 4;      // usable faces needed

// Seconds since 1970 from "seg_YYYYMMDD_HHMMSS_N" (UTC), or now if the name is different.
std::int64_t segmentTime(const std::string& name) {
    const std::int64_t t = people::segmentSeconds(name);
    return t >= 0 ? t : std::time(nullptr);
}

struct PersonResult {
    bool tried = false;       // the face models are there
    int usable = 0;           // usable faces in the segment
    bool found = false;
    people::Sighting sighting;
    std::string error;
};

// The face part of one segment. Nothing it does may stop the gait report.
class SegmentFaces {
public:
    explicit SegmentFaces(face::FaceReader* reader) : reader_(reader) { result_.tried = reader != nullptr; }

    void look(const pose::ImageView& view, const pose::Result& r) {
        if (!reader_ || !r.found || !result_.error.empty()) return;
        try {
            face::Face f;
            if (!reader_->find(view, face::headRegion(r.image.data(), view.width, view.height), f) || !face::usable(f)) return;
            ++result_.usable;
            const float quality = f.eyeDistance * f.score;
            std::size_t place = best_.size();
            if (best_.size() == static_cast<std::size_t>(kBestFaces)) {
                place = 0;
                for (std::size_t k = 1; k < best_.size(); ++k)
                    if (best_[k].quality < best_[place].quality) place = k;
                if (quality <= best_[place].quality) return;
            } else {
                best_.emplace_back();
            }
            best_[place].quality = quality;
            reader_->chip(view, f, best_[place].chip);
        } catch (const std::exception& e) {
            result_.error = e.what();
        }
    }

    // The signature and the best picture into the request; the person comes from gait-resmgr.
    PersonResult finish(people::SegmentRequest& request) {
        if (!reader_ || !result_.error.empty() || result_.usable < kMinFaces) return result_;
        try {
            std::vector<face::Signature> all;
            for (const Candidate& c : best_) all.push_back(reader_->signature(c.chip));
            request.signature = face::meanOf(all);
            const Candidate& top = *std::max_element(best_.begin(), best_.end(), [](const Candidate& a, const Candidate& b) { return a.quality < b.quality; });
            request.portrait.clear();
            request.portrait.reserve(top.chip.size());
            for (float v : top.chip) request.portrait.push_back(static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 255.0f))));
            request.portraitQuality = top.quality;
            request.portraitSide = face::kChipSize;
        } catch (const std::exception& e) {
            request.signature.reset();
            request.portrait.clear();
            result_.error = e.what();
        }
        return result_;
    }

private:
    struct Candidate {
        float quality = 0;
        std::vector<float> chip;
    };
    face::FaceReader* reader_;
    std::vector<Candidate> best_;
    PersonResult result_;
};

// The crossings that pass the gate, as the store keeps them (the person is gait-resmgr's to fill in).
std::vector<gait::Walk> passingWalks(const std::string& segment, const std::vector<gait::CrossingAssessment>& assessed, double clockFps) {
    std::vector<gait::Walk> walks;
    for (std::size_t k = 0; k < assessed.size(); ++k) {
        const gait::CrossingAssessment& a = assessed[k];
        if (!a.passes) continue;
        gait::Walk w;
        w.segment = segment;
        w.number = static_cast<int>(k) + 1;
        const double middle = (a.crossing.sideOn->first + a.crossing.sideOn->last) / 2.0;
        w.milliseconds = segmentTime(segment) * 1000 + std::llround(middle / clockFps * 1000);
        w.direction = a.crossing.direction;
        w.speed = a.bodySpeed;
        for (std::size_t c = 0; c < a.report->cycles.size(); ++c) {
            if (std::find(a.leftOutCycles.begin(), a.leftOutCycles.end(), static_cast<int>(c)) != a.leftOutCycles.end()) continue;
            const gait::CycleMetrics& m = a.report->cycles[c];
            w.cycles.push_back({m.side, m.heelStrikeSeconds, m.stanceSeconds, m.swingSeconds, m.doubleSupportSeconds});
        }
        walks.push_back(std::move(w));
    }
    return walks;
}

// The connection to gait-resmgr (/dev/gait/ctl).
class Resmgr {
public:
    explicit Resmgr(const std::string& path) : ctl_(path + "/ctl") {}
    ~Resmgr() { if (fd_ >= 0) close(fd_); }

    // Sends the segment, waiting while gait-resmgr is not there and sending again if it went
    // away meanwhile (harmless: it remembers the last segment and replaces a segment's rows).
    // False only if stopped by a signal.
    bool deliver(const people::SegmentRequest& request, people::SegmentReply& reply) {
        for (;;) {
            if (g_stop) return false;
            if (fd_ < 0 && (fd_ = open(ctl_.c_str(), O_RDWR)) < 0) {
                if (!waiting_) logMsg("waiting for %s: %s", ctl_.c_str(), std::strerror(errno));
                waiting_ = true;
                for (int k = 0; k < 5 && !g_stop; ++k) {
                    timespec t{0, 200000000};
                    nanosleep(&t, nullptr);
                }
                continue;
            }
            if (waiting_) logMsg("%s is there", ctl_.c_str());
            waiting_ = false;
            const int err = gait_resmgr::sendSegment(fd_, request, reply);
            if (err == EOK) return true;
            if (err == EINVAL || err == E2BIG || err == EPERM || err == EACCES || err == EOVERFLOW || err == EBADMSG || err == ENOSYS) {
                reply = people::SegmentReply();
                const std::string why = std::string("gait-resmgr refused the segment: ") + std::strerror(err);
                if (request.signature) reply.faceError = why;
                reply.scoreError = why;
                return true;
            }
            if (err != EINTR) logMsg("%s: %s; sending again", ctl_.c_str(), std::strerror(err));
            close(fd_);
            fd_ = -1;
        }
    }

private:
    std::string ctl_;
    int fd_ = -1;
    bool waiting_ = false;
};

// False if stopped by a signal before the end (nothing is written then).
bool analyseSegment(const Settings& s, pose::PoseTracker& tracker, face::FaceReader* faceReader, Resmgr* resmgr, const std::string& name,
                    Totals& totals) {
    const std::string base = s.dir + "/segments/" + name;
    const Clock::time_point start = Clock::now();
    const CsvInfo csv = readCsv(base + ".csv");
    video::FileReader reader(base + ".mkv");
    const int width = reader.width(), height = reader.height();
    tracker.reset();

    std::vector<pose::ClipFrame> frames;
    std::vector<std::uint8_t> rgb;
    SegmentFaces faces(faceReader);
    int poses = 0;
    // --noise (test only): the gaps between changed values are geometric, which is the same as
    // asking each value with probability P, without a random number per value.
    std::uint64_t nameHash = 1469598103934665603ULL;  // FNV-1a
    for (const char c : name) nameHash = (nameHash ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    std::mt19937_64 random(s.seed ^ nameHash);
    std::geometric_distribution<long long> gap(s.noise > 0 ? s.noise : 0.5);
    long long nextChange = s.noise > 0 ? gap(random) : -1;  // position in the stream of colour values
    long long streamAt = 0;
    for (int index = 0;; ++index) {
        if (g_stop) return false;
        const Clock::time_point t0 = Clock::now();
        if (!reader.next(rgb)) break;
        if (s.noise > 0) {
            const long long size = static_cast<long long>(rgb.size());
            while (nextChange < streamAt + size) {
                std::uint8_t& v = rgb[static_cast<std::size_t>(nextChange - streamAt)];
                const bool up = random() & 1;
                if (up && v < 255) ++v;
                else if (!up && v > 0) --v;
                nextChange += 1 + gap(random);
            }
            streamAt += size;
        }
        pose::ClipFrame f;
        f.index = index;
        f.seconds = index / s.fps;
        f.frameMs = secondsSince(t0) * 1000;
        const pose::ImageView view{rgb.data(), width, height, width * 3};
        const std::int64_t milliseconds = static_cast<std::int64_t>(std::nearbyint(index * 1000.0 / s.fps));
        f.result = tracker.process(view, milliseconds * 1000);
        poses += f.result.found;
        faces.look(view, f.result);
        frames.push_back(f);
    }
    if (frames.empty()) throw std::runtime_error("no frames decoded");
    // Every packet gait-capture wrote is one frame and one CSV row. Fewer frames means the file
    // is damaged or did not decode to the end; its frame numbers could not be trusted.
    if (static_cast<long>(frames.size()) != csv.rows)
        throw std::runtime_error(std::to_string(frames.size()) + " frames decoded, but the CSV has " + std::to_string(csv.rows) + " rows");

    std::vector<gait::FrameLandmarks> landmarks;
    landmarks.reserve(frames.size());
    for (const pose::ClipFrame& f : frames) landmarks.push_back(toGait(f, width, height));
    std::vector<gait::CrossingAssessment> assessed;
    const gait::ClockFit clock = gait::fitClock(csv.arrivalNs, s.fps);
    gait::GateConfig gate;
    gate.minimumStanceShare = kMinimumStanceShare;
    for (const gait::Crossing& c : gait::findCrossings(landmarks, s.fps)) assessed.push_back(gait::assessCrossing(landmarks, c, s.fps, gate, clock.framesPerSecond));
    const long passing = std::count_if(assessed.begin(), assessed.end(), [](const gait::CrossingAssessment& a) { return a.passes; });
    const bool keepVideo = passing > 0 || s.keepAllVideo;
    people::SegmentRequest request;
    request.segment = name;
    request.seconds = segmentTime(name);
    PersonResult person = faces.finish(request);
    request.walks = passingWalks(name, assessed, clock.framesPerSecond);
    std::string scoreError = "not stored (--gait none)";
    if (resmgr) {
        people::SegmentReply reply;
        if (!resmgr->deliver(request, reply)) return false;
        person.found = reply.found;
        person.sighting = reply.sighting;
        if (person.error.empty()) person.error = reply.faceError;
        scoreError = reply.scoreError;
        if (!scoreError.empty()) logMsg("%s: crossings not stored: %s", name.c_str(), scoreError.c_str());
    }
    const double seconds = secondsSince(start);

    writeFile(base + ".poseclip", "wb", [&](std::FILE* f) { pose::writePoseClip(f, frames, width, height, s.fps); });
    writeFile(base + ".json", "w", [&](std::FILE* f) {
        std::fprintf(f, "{\"segment\":");
        gait::json::string(f, name);
        std::fprintf(f, ",\"program\":\"gait-analyse\",\"analysedUtc\":\"%s\",\"frames\":%zu,\"csvRows\":%ld,\"width\":%d,\"height\":%d,",
                     utcText("%Y-%m-%dT%H:%M:%SZ").c_str(), frames.size(), csv.rows, width, height);
        std::fprintf(f, "\"framesPerSecond\":");
        gait::json::number(f, s.fps);
        std::fprintf(f, ",\"arrivalFramesPerSecond\":");
        gait::json::number(f, csv.arrivalFps);
        std::fprintf(f, ",\"clockFramesPerSecond\":");
        gait::json::number(f, clock.framesPerSecond);
        std::fprintf(f, ",\"clockFitted\":%s", clock.fitted ? "true" : "false");
        std::fprintf(f, ",\"timing\":\"pose and frame windows: frame i at i / framesPerSecond; events, cycles and speed: frame i at i / clockFramesPerSecond; the QNX arrival time of every frame is in the CSV, same frame numbers\","
                        "\"posesFound\":%d,\"secondsToAnalyse\":%.1f,\"crossingsPassing\":%ld,\"videoKept\":%s,\n ",
                     poses, seconds, passing, keepVideo ? "true" : "false");
        if (person.tried) {
            std::fprintf(f, "\"usableFaces\":%d,\"person\":", person.usable);
            if (person.found) {
                std::fprintf(f, "{\"id\":");
                gait::json::string(f, person.sighting.id);
                std::fprintf(f, ",\"similarity\":%.3f,\"isNew\":%s}", static_cast<double>(person.sighting.similarity), person.sighting.isNew ? "true" : "false");
            } else {
                std::fprintf(f, "null");
            }
            if (!person.error.empty()) {
                std::fprintf(f, ",\"faceError\":");
                gait::json::string(f, person.error);
            }
            std::fprintf(f, ",\n ");
        }
        if (!scoreError.empty()) {
            std::fprintf(f, "\"scoreError\":");
            gait::json::string(f, scoreError);
            std::fprintf(f, ",\n ");
        }
        std::fprintf(f, "\"crossings\":[");
        for (std::size_t k = 0; k < assessed.size(); ++k) {
            std::fprintf(f, "%s\n  ", k ? "," : "");
            gait::json::crossing(f, assessed[k]);
        }
        std::fprintf(f, "]}\n");
    });
    if (!keepVideo && unlink((base + ".mkv").c_str()) == 0) totals.videoDeleted++;

    totals.analysed++;
    totals.withPerson += person.found;
    totals.crossings += static_cast<long>(assessed.size());
    totals.passing += passing;
    totals.busySeconds += seconds;
    totals.last = name;
    std::string detail;
    for (const gait::CrossingAssessment& a : assessed) {
        char one[160];
        std::snprintf(one, sizeof one, "%s%s %d-%d %s", detail.empty() ? "" : "; ",
                      a.crossing.direction == gait::WalkingDirection::LeftToRight ? "L>R" : "R>L", a.crossing.whole.first, a.crossing.whole.last,
                      a.passes ? "passes" : ("rejected: " + (a.rejectedBecause.empty() ? std::string() : a.rejectedBecause.front())).c_str());
        detail += one;
    }
    char who[200];
    if (!person.tried) std::snprintf(who, sizeof who, "people off");
    else if (!person.error.empty()) std::snprintf(who, sizeof who, "face error: %s", person.error.c_str());
    else if (!person.found) std::snprintf(who, sizeof who, "nobody known (%d usable faces)", person.usable);
    else std::snprintf(who, sizeof who, "%s%s (%.2f, %d usable faces)", person.sighting.id.c_str(), person.sighting.isNew ? ", new" : person.sighting.confirmed ? "" : ", not confirmed yet",
                       static_cast<double>(person.sighting.similarity), person.usable);
    logMsg("%s analysed: %zu frames, %d with a pose, %s, %zu crossings, %ld pass the gate, video %s; %.1f s (%.1f frames per second)%s%s",
           name.c_str(), frames.size(), poses, who, assessed.size(), passing,
           keepVideo ? "kept" : "deleted", seconds, frames.size() / seconds, detail.empty() ? "" : ": ", detail.c_str());
    return true;
}

void writeStatus(const Settings& s, const Totals& t, std::size_t pending, Clock::time_point started) {
    char line[512];
    std::snprintf(line, sizeof line,
                  "gait-analyse: up %.1f h; segments analysed %ld, with a face %ld, failed %ld, waiting %zu; crossings %ld, passing the gate %ld; "
                  "videos deleted %ld; busy %.0f s; last %s",
                  secondsSince(started) / 3600, t.analysed, t.withPerson, t.failed, pending, t.crossings, t.passing, t.videoDeleted, t.busySeconds,
                  t.last.empty() ? "-" : t.last.c_str());
    const std::string path = s.dir + "/analyse.status";
    if (std::FILE* f = std::fopen((path + ".part").c_str(), "w")) {
        std::fprintf(f, "%s %s\n", utcText("%Y-%m-%d %H:%M:%S").c_str(), line);
        if (std::fclose(f) == 0) std::rename((path + ".part").c_str(), path.c_str());
    }
}

// Lower this thread's priority, keeping its policy. Threads it creates afterwards (TFLite's
// XNNPACK pool) inherit it.
void setPriority(int priority) {
    if (priority <= 0) return;
    int policy;
    sched_param param;
    pthread_getschedparam(pthread_self(), &policy, &param);
    param.sched_priority = priority;
    const int err = pthread_setschedparam(pthread_self(), policy, &param);
    if (err != 0) throw std::runtime_error(std::string("cannot set priority: ") + std::strerror(err));
}

int usage() {
    std::fprintf(stderr,
                 "usage: gait-analyse [--dir DIR] [--models DIR] [--faces DIR] [--gait PATH|none] [--fps F] [--threads N] [--priority N] [--poll S] [--once]\n"
                 "                    [--keep-all-video] [--noise P --seed S]\n");
    return 2;
}

int run(int argc, char** argv) {
    Settings s;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--dir" && more) s.dir = argv[++i];
        else if (a == "--models" && more) s.models = argv[++i];
        else if (a == "--faces" && more) s.faces = argv[++i];
        else if (a == "--gait" && more) s.gait = argv[++i];
        else if (a == "--fps" && more) s.fps = std::atof(argv[++i]);
        else if (a == "--threads" && more) s.threads = std::atoi(argv[++i]);
        else if (a == "--priority" && more) s.priority = std::atoi(argv[++i]);
        else if (a == "--poll" && more) s.poll = std::atof(argv[++i]);
        else if (a == "--once") s.once = true;
        else if (a == "--keep-all-video") s.keepAllVideo = true;
        else if (a == "--noise" && more) s.noise = std::atof(argv[++i]);
        else if (a == "--seed" && more) s.seed = std::strtoull(argv[++i], nullptr, 10);
        else { std::fprintf(stderr, "unknown or incomplete option: %s\n", a.c_str()); return usage(); }
    }
    if (!(s.fps > 0) || s.threads < 1 || !(s.poll > 0) || s.priority < 0 || s.gait.empty() || !(s.noise >= 0 && s.noise < 1)) return usage();

    struct sigaction sa{};
    sa.sa_handler = onSignal;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    setPriority(s.priority);
    av_log_set_level(AV_LOG_WARNING);
    video::useMaskedLogging(ffmpegLine);

    pose::Options options;
    options.threads = s.threads;
    pose::PoseTracker tracker(s.models + "/pose_detector.tflite", s.models + "/pose_landmarks_detector.tflite", options);
    logMsg("gait-analyse started: segments in %s/segments, %.2f frames per second, %d threads, priority %d, poll %.0f s%s%s", s.dir.c_str(), s.fps,
           s.threads, s.priority, s.poll, s.once ? ", once" : "", s.keepAllVideo ? ", keeping all video" : "");
    if (s.noise > 0) logMsg("TEST: noise %g on every frame, seed %llu (results are not the camera's)", s.noise, static_cast<unsigned long long>(s.seed));

    // People are an extra: without the face models gait goes on, and so it does when gait-resmgr
    // has people off (it says so in each reply).
    std::unique_ptr<Resmgr> resmgr;
    if (s.gait == "none") logMsg("people off and crossings not stored (--gait none)");
    else resmgr.reset(new Resmgr(s.gait));
    std::unique_ptr<face::FaceReader> faceReader;
    const std::string faceDetector = s.faces + "/face_detector.tflite", faceRecogniser = s.faces + "/face_recogniser.tflite";
    if (!resmgr) {
        // --gait none: no one to give signatures to, so faces are not looked for
    } else if (!exists(faceDetector) || !exists(faceRecogniser)) {
        logMsg("people off: no face models in %s; crossings still go to %s", s.faces.c_str(), s.gait.c_str());
    } else {
        try {
            faceReader.reset(new face::FaceReader(faceDetector, faceRecogniser));
            logMsg("people on: faces from %s, people and crossings in %s", s.faces.c_str(), s.gait.c_str());
        } catch (const std::exception& e) {
            faceReader.reset();
            logMsg("people off: %s", e.what());
        }
    }

    removeLeftovers(s.dir + "/segments");
    const Clock::time_point started = Clock::now();
    Totals totals;
    while (!g_stop) {
        std::vector<std::string> pending = pendingSegments(s.dir + "/segments");
        for (std::size_t k = 0; k < pending.size() && !g_stop; ++k) {
            const std::string& name = pending[k];
            try {
                if (!analyseSegment(s, tracker, faceReader.get(), resmgr.get(), name, totals)) break;
            } catch (const std::exception& e) {
                totals.failed++;
                logMsg("%s not analysed: %s; video kept", name.c_str(), e.what());
                try {
                    writeError(s.dir + "/segments/" + name, name, e.what());
                } catch (const std::exception& e2) {
                    logMsg("%s", e2.what());
                }
            }
            writeStatus(s, totals, pending.size() - k - 1, started);
        }
        writeStatus(s, totals, pendingSegments(s.dir + "/segments").size(), started);
        if (s.once) break;
        for (double waited = 0; waited < s.poll && !g_stop; waited += 0.2) {
            timespec t{0, 200000000};
            nanosleep(&t, nullptr);
        }
    }
    logMsg("gait-analyse stopped%s: %ld segments analysed, %ld failed", g_stop ? " by a signal" : "", totals.analysed, totals.failed);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        logMsg("gait-analyse: %s", e.what());
        return 1;
    }
}
