// gait-capture: watch one camera all the time and keep the stretches where someone walks.
//
// Step 9 of PLAN.md ("Step 9: continuous recording"). Runs unattended for days on QNX.
//
//   reader thread  (SCHED_FIFO, high)  RTSP over TCP, or a file at real-time pace (replay).
//                                      Stamps every packet with CLOCK_MONOTONIC on arrival,
//                                      keeps the last seconds of compressed video in a ring,
//                                      never waits for the disk or the detector.
//   detect thread  (normal)            decodes every frame; about 5 times per second runs the
//                                      person detector and decides when a walk starts and ends.
//   writer thread  (low)               copies the packets of a walk unchanged into a Matroska
//                                      file and writes one CSV row per frame.
//   main thread                        signals, and one heartbeat line per minute.
//
// A walk ("segment") starts after two positive checks in a row: a person found, whose
// mid-hip moved by at least --min-move of the picture width since about one second before
// (so somebody sitting still does not fill the disk). It begins with the ring as pre-roll,
// from a keyframe at least --preroll seconds back, ends --tail seconds after the last positive
// check (extended to the next keyframe), and is cut at the first keyframe after --max-segment
// seconds, where the next segment continues. Segments never overlap: a pre-roll stops at the
// end of the previous segment, and since segments end just before a keyframe, a walk that
// resumes soon after loses no frame. If it resumes before the end is written, the segment
// simply goes on.
//
// Output in DIR/segments/, written as *.part and renamed when complete:
//   seg_YYYYMMDD_HHMMSS_N.mkv   the camera's H.264, not re-encoded; timestamps are the QNX
//                               arrival times (milliseconds from the first packet), since the
//                               camera's own timestamps jump back and forth
//   seg_YYYYMMDD_HHMMSS_N.csv   per frame: frame, packet_index, camera_pts, camera_pts_s,
//                               arrival_ns (CLOCK_MONOTONIC), mkv_ms, keyframe,
//                               detector_score and walker (only on checked frames)
// DIR/status holds the last heartbeat line. Times in names and logs are UTC.
//
// When the camera goes away (no packet for 10 s, or no video packet for 10 s) the open segment
// ends at once and the reader tries again after 1, 2, 4, ... up to 30 s. The heartbeat says
// whether the camera is connected now, and the total and longest outage.
//
// The camera address holds a user name and password. It is read from a file that only its
// owner may read (default /data/gait/camera.conf, mode 600, written by
// tools/qnx_set_camera.sh), never from the command line, and never written to the log:
// FFmpeg's messages are masked, and the camera's host name is replaced by "<camera>". While the
// file does not exist yet (a new image), gait-capture waits for it, checking every 5 s.
//
// Usage: gait-capture [--camera-file PATH | --replay FILE [--loop]] [options]
//   --dir DIR            output directory (default /data/gait)
//   --models DIR         holds pose_detector.tflite (default /data/pose)
//   --keep-free-mb N     never let free space on DIR fall below N MB (default 100)
//   --preroll S          seconds kept before a walk starts (default 5)
//   --tail S             seconds after the last positive check (default 3)
//   --max-segment S      longest segment (default 120)
//   --check-hz F         detector checks per second (default 5)
//   --min-score F        detector score for "a person" (default 0.7; the empty room scored up to
//                        0.65 in tests, walkers mostly 0.8 to 0.97)
//   --min-move F         hip movement over about 1 s, fraction of the width (default 0.03; 0: off)
//   --heartbeat S        seconds between heartbeat lines (default 60)
//   --rt-priority N      reader thread priority, SCHED_FIFO (default 30; 0: no change)
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cinttypes>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <exception>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <dirent.h>
#include <pthread.h>
#include <sched.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include "pose/person_detector.hpp"
#include "video/decoder.hpp"
#include "video/ffmpeg_util.hpp"

namespace {

// ---------------------------------------------------------------------------------------
// Time and logging

std::int64_t monoNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::int64_t>(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

std::string utcText(const char* format) {
    const std::time_t now = std::time(nullptr);
    std::tm tm;
    gmtime_r(&now, &tm);
    char buf[64];
    std::strftime(buf, sizeof buf, format, &tm);
    return buf;
}

std::mutex g_logMutex;
std::string g_cameraHost;  // replaced by "<camera>" in every log line

void logLine(const std::string& text) {
    std::string line = video::maskCredentials(text);
    if (!g_cameraHost.empty())
        for (std::size_t p; (p = line.find(g_cameraHost)) != std::string::npos;) line.replace(p, g_cameraHost.size(), "<camera>");
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    std::lock_guard<std::mutex> lock(g_logMutex);
    std::printf("%s %s\n", utcText("%Y-%m-%d %H:%M:%S").c_str(), line.c_str());
    std::fflush(stdout);
}

void logMsg(const char* format, ...) __attribute__((format(printf, 1, 2)));
void logMsg(const char* format, ...) {
    char buf[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buf, sizeof buf, format, args);
    va_end(args);
    logLine(buf);
}

void ffmpegLine(const char* line) { logLine(std::string("ffmpeg: ") + line); }

void setPriority(const char* who, int policy, int priority) {
    sched_param param{};
    param.sched_priority = priority;
    const int err = pthread_setschedparam(pthread_self(), policy, &param);
    if (err) logMsg("%s thread: cannot set priority %d: %s", who, priority, std::strerror(err));
}

// ---------------------------------------------------------------------------------------
// Settings

struct Settings {
    std::string cameraFile = "/data/gait/camera.conf";
    std::string replay;
    bool loop = false;
    std::string dir = "/data/gait";
    std::string models = "/data/pose";
    double keepFreeMb = 100;
    double preroll = 5, tail = 3, maxSegment = 120;
    double checkHz = 5, minScore = 0.7, minMove = 0.03;
    double heartbeat = 60;
    int rtPriority = 30;
};

std::atomic<bool> g_stop{false};

// ---------------------------------------------------------------------------------------
// Counters for the heartbeat. Totals since start; "minute" values are reset by each heartbeat.

struct Counters {
    std::atomic<std::int64_t> packets{0}, packetsMinute{0};
    std::atomic<std::int64_t> gaps{0}, gapsMinute{0};          // arrival gaps over 200 ms
    std::atomic<std::int64_t> maxGapMsMinute{0};
    std::atomic<std::int64_t> ptsNotForward{0}, ptsNotForwardMinute{0};
    std::atomic<std::int64_t> connects{0}, connectFailures{0}, connectionsLost{0};
    // Outages: from the last video packet before a loss to the next successful connection.
    std::atomic<std::int64_t> outageMsTotal{0}, longestOutageMs{0};
    // Now: exactly one of these is non-zero once the first connection has been tried.
    std::atomic<std::int64_t> connectedSinceNs{0}, disconnectedSinceNs{0}, attemptsNow{0};
    std::atomic<std::int64_t> decodeDrops{0}, decodeErrors{0};
    std::atomic<std::int64_t> checks{0}, checksMinute{0}, positivesMinute{0};
    std::atomic<std::int64_t> detectUsMinute{0};
    std::atomic<std::int64_t> segments{0}, segmentsSkipped{0}, segmentsFailed{0}, segmentsDeleted{0};
};
Counters g_count;

void atomicMax(std::atomic<std::int64_t>& a, std::int64_t v) {
    std::int64_t old = a.load();
    while (v > old && !a.compare_exchange_weak(old, v)) {}
}

// ---------------------------------------------------------------------------------------
// Data passed between the threads

struct Packet {
    AVPacket* pkt = nullptr;
    std::int64_t index = 0;       // counts all video packets since start
    std::int64_t arrivalNs = 0;   // CLOCK_MONOTONIC when av_read_frame returned it
    std::int64_t pts = AV_NOPTS_VALUE;
    bool key = false;
    ~Packet() { av_packet_free(&pkt); }
};
using PacketPtr = std::shared_ptr<Packet>;

struct StreamInfo {
    AVCodecParameters* par = avcodec_parameters_alloc();
    AVRational timeBase{1, 90000};
    double fps = 25;
    int connection = 0;
    ~StreamInfo() { avcodec_parameters_free(&par); }
};
using StreamPtr = std::shared_ptr<StreamInfo>;

struct DecodeItem {
    PacketPtr packet;
    StreamPtr stream;   // a new connection: open a new decoder
    bool flush = false; // packets were dropped before this one
    bool end = false;
};

struct WriteItem {
    enum Kind { Start, Data, End } kind = Data;
    PacketPtr packet;
    StreamPtr stream;
    std::int64_t segment = 0;
    std::string reason;
};

struct Check {
    std::int64_t index = 0;
    float score = 0;
    bool positive = false;
};

// Shared state, all under one mutex.
class Hub {
public:
    explicit Hub(const Settings& s)
        : ringNs_(static_cast<std::int64_t>((s.preroll + 3) * 1e9)),
          prerollNs_(static_cast<std::int64_t>(s.preroll * 1e9)),
          maxSegmentNs_(static_cast<std::int64_t>(s.maxSegment * 1e9)) {}

    // Reader: a new connection (or the replay file opened).
    void newStream(const StreamPtr& stream) {
        std::lock_guard<std::mutex> lock(m_);
        endLocked("the connection was renewed");
        pendingStart_ = false;
        ring_.clear();
        stream_ = stream;
        decodeQ_.push_back(DecodeItem{nullptr, stream, false, false});
        dropping_ = false;
        decodeCv_.notify_one();
    }

    // Reader: the connection is lost. The open segment ends now, not at the next connection,
    // which may be minutes away; nothing can start until a new stream arrives.
    void connectionLost(const std::string& reason) {
        std::lock_guard<std::mutex> lock(m_);
        endLocked(reason);
        pendingStart_ = false;
        ring_.clear();
        stream_.reset();
    }

    // Reader: one video packet, already stamped.
    void push(const PacketPtr& p) {
        std::lock_guard<std::mutex> lock(m_);
        ring_.push_back(p);
        while (ring_.size() > 1 && p->arrivalNs - ring_.front()->arrivalNs > ringNs_) ring_.pop_front();

        // The detector thread must never hold up the reader. If it falls 4 s behind, skip
        // packets up to the next keyframe; the decoder starts clean from there.
        if (dropping_ && p->key) dropping_ = false, flushNext_ = true;
        if (!dropping_ && decodeQ_.size() >= kMaxDecodeQueue) dropping_ = true;
        if (dropping_) {
            g_count.decodeDrops++;
        } else {
            decodeQ_.push_back(DecodeItem{p, nullptr, flushNext_, false});
            flushNext_ = false;
            decodeCv_.notify_one();
        }

        // Segments end just before a keyframe, so that the next one can start exactly where
        // this one stopped. An ending segment whose walker starts again simply goes on.
        if (pendingStart_ && p->key) {
            pendingStart_ = false;
            beginLocked(ring_.size() - 1);
        } else if (recording_ && p->key && ending_) {
            endLocked(endReason_);
        } else if (recording_ && p->key && p->arrivalNs - segmentStartNs_ > maxSegmentNs_) {
            endLocked("longest segment reached");
            beginLocked(ring_.size() - 1);  // the walk goes on in the next segment, no frame lost
        } else if (recording_) {
            writeLocked(WriteItem{WriteItem::Data, p, nullptr, segment_, {}});
            lastWrittenIndex_ = p->index;
        }
    }

    // Detector: someone walks. The segment starts at a keyframe at least `preroll` before the
    // newest packet, or at the oldest keyframe kept, or at the next keyframe if none is kept.
    // It never reaches back into the previous segment: no frame is written twice, so a
    // crossing cannot be counted twice.
    void startSegment() {
        std::lock_guard<std::mutex> lock(m_);
        if (recording_ && ending_) ending_ = false;  // walking again before the end: go on
        if (recording_ || pendingStart_ || finished_ || !stream_) return;
        const std::int64_t target = ring_.empty() ? 0 : ring_.back()->arrivalNs - prerollNs_;
        long chosen = -1;
        for (std::size_t i = 0; i < ring_.size(); ++i) {
            if (!ring_[i]->key || ring_[i]->index <= lastWrittenIndex_) continue;
            if (chosen < 0 || ring_[i]->arrivalNs <= target) chosen = static_cast<long>(i);
            if (ring_[i]->arrivalNs > target) break;
        }
        if (chosen < 0) pendingStart_ = true;
        else beginLocked(static_cast<std::size_t>(chosen));
    }

    // Detector: nobody walks any more. The segment ends before the next keyframe.
    void endSegment(const std::string& reason) {
        std::lock_guard<std::mutex> lock(m_);
        pendingStart_ = false;
        if (recording_) { ending_ = true; endReason_ = reason; }
    }

    bool recordingOrPending() {
        std::lock_guard<std::mutex> lock(m_);
        return recording_ || pendingStart_;
    }

    // Reader: no more packets.
    void finishReader(const std::string& reason) {
        std::lock_guard<std::mutex> lock(m_);
        pendingStart_ = false;
        endLocked(reason);
        finished_ = true;
        decodeQ_.push_back(DecodeItem{nullptr, nullptr, false, true});
        decodeCv_.notify_one();
    }

    DecodeItem popDecode() {
        std::unique_lock<std::mutex> lock(m_);
        decodeCv_.wait(lock, [&] { return !decodeQ_.empty(); });
        DecodeItem item = std::move(decodeQ_.front());
        decodeQ_.pop_front();
        return item;
    }

    void finishDetector() {
        std::lock_guard<std::mutex> lock(m_);
        detectorDone_ = true;
        writeCv_.notify_one();
    }

    // Writer: false when everything is written and nothing more can come.
    bool popWrite(WriteItem& item) {
        std::unique_lock<std::mutex> lock(m_);
        writeCv_.wait(lock, [&] { return !writeQ_.empty() || (finished_ && detectorDone_); });
        if (writeQ_.empty()) return false;
        item = std::move(writeQ_.front());
        writeQ_.pop_front();
        return true;
    }

    void addCheck(const Check& c) {
        std::lock_guard<std::mutex> lock(m_);
        checks_.push_back(c);
        while (checks_.size() > 4000) checks_.pop_front();  // 13 minutes at 5 per second
    }
    std::unordered_map<std::int64_t, Check> checksBetween(std::int64_t first, std::int64_t last) {
        std::lock_guard<std::mutex> lock(m_);
        std::unordered_map<std::int64_t, Check> out;
        for (const Check& c : checks_)
            if (c.index >= first && c.index <= last) out[c.index] = c;
        return out;
    }

    void queueSizes(std::size_t& decode, std::size_t& write, std::size_t& ring) {
        std::lock_guard<std::mutex> lock(m_);
        decode = decodeQ_.size(); write = writeQ_.size(); ring = ring_.size();
    }
    bool recording() {
        std::lock_guard<std::mutex> lock(m_);
        return recording_;
    }

private:
    static constexpr std::size_t kMaxDecodeQueue = 100;

    void writeLocked(WriteItem item) {
        writeQ_.push_back(std::move(item));
        writeCv_.notify_one();
    }
    void beginLocked(std::size_t from) {
        ++segment_;
        recording_ = true;
        segmentStartNs_ = ring_[from]->arrivalNs;
        writeLocked(WriteItem{WriteItem::Start, nullptr, stream_, segment_, {}});
        for (std::size_t i = from; i < ring_.size(); ++i) writeLocked(WriteItem{WriteItem::Data, ring_[i], nullptr, segment_, {}});
        lastWrittenIndex_ = ring_.back()->index;
    }
    void endLocked(const std::string& reason) {
        ending_ = false;
        if (!recording_) return;
        recording_ = false;
        writeLocked(WriteItem{WriteItem::End, nullptr, nullptr, segment_, reason});
    }

    std::mutex m_;
    std::condition_variable decodeCv_, writeCv_;
    std::deque<PacketPtr> ring_;
    std::deque<DecodeItem> decodeQ_;
    std::deque<WriteItem> writeQ_;
    std::deque<Check> checks_;
    StreamPtr stream_;
    const std::int64_t ringNs_, prerollNs_, maxSegmentNs_;
    std::int64_t segment_ = 0, segmentStartNs_ = 0, lastWrittenIndex_ = -1;
    bool recording_ = false, pendingStart_ = false, ending_ = false, dropping_ = false, flushNext_ = false;
    std::string endReason_;
    bool finished_ = false, detectorDone_ = false;
};

// ---------------------------------------------------------------------------------------
// Reader thread

std::int64_t g_readDeadlineNs = 0;
int interruptRead(void*) { return g_stop.load() || monoNs() > g_readDeadlineNs; }

void sleepInterruptible(double seconds) {
    const std::int64_t until = monoNs() + static_cast<std::int64_t>(seconds * 1e9);
    while (!g_stop.load() && monoNs() < until) usleep(100000);
}

void sleepUntil(std::int64_t ns) {
    timespec ts{static_cast<time_t>(ns / 1000000000), static_cast<long>(ns % 1000000000)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}
}

// Back-off between connection attempts: 1 s, doubling up to 30 s; back to 1 s after 30 s
// connected. While the camera is away that is one TCP connection attempt every 30 s, and once
// it is back capture resumes within 30 s at most.
constexpr double kMaxBackoff = 30;
// A connection that delivers no video packet for this long is treated as lost, even if other
// packets (audio) still arrive.
constexpr std::int64_t kNoVideoNs = 10 * 1000000000LL;

void readerThread(const Settings& s, const std::string& source, Hub& hub) {
    if (s.rtPriority > 0) setPriority("reader", SCHED_FIFO, s.rtPriority);
    const bool live = s.replay.empty();
    const char* what = live ? "camera" : "replay";
    double backoff = 1;
    std::int64_t index = 0, prevArrival = 0, prevPts = AV_NOPTS_VALUE;
    std::int64_t lastVideoNs = 0;  // arrival of the last video packet before the current outage
    int connection = 0, attempts = 0;
    std::string endReason = "stopped";
    g_count.disconnectedSinceNs = monoNs();

    while (!g_stop.load()) {
        g_count.attemptsNow = ++attempts;
        AVFormatContext* fmt = avformat_alloc_context();
        fmt->interrupt_callback.callback = interruptRead;
        g_readDeadlineNs = monoNs() + 20 * 1000000000LL;
        AVDictionary* opts = nullptr;
        if (live) {
            av_dict_set(&opts, "rtsp_transport", "tcp", 0);
            av_dict_set(&opts, "timeout", "10000000", 0);  // socket timeout, microseconds
        }
        int err = avformat_open_input(&fmt, source.c_str(), nullptr, &opts);
        av_dict_free(&opts);
        if (err >= 0) err = avformat_find_stream_info(fmt, nullptr);
        int vs = err >= 0 ? av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0) : err;
        if (err < 0 || vs < 0) {
            if (g_stop.load()) { avformat_close_input(&fmt); break; }
            g_count.connectFailures++;
            logMsg("cannot open the %s (attempt %d): %s; next try in %.0f s", live ? "camera" : "replay file", attempts,
                   video::errorText(err < 0 ? err : vs).c_str(), backoff);
            avformat_close_input(&fmt);
            if (!live) { endReason = "replay file unreadable"; break; }
            sleepInterruptible(backoff);
            backoff = std::min(backoff * 2, kMaxBackoff);
            continue;
        }
        for (unsigned i = 0; i < fmt->nb_streams; i++)
            if (static_cast<int>(i) != vs) fmt->streams[i]->discard = AVDISCARD_ALL;
        AVStream* st = fmt->streams[vs];
        auto stream = std::make_shared<StreamInfo>();
        avcodec_parameters_copy(stream->par, st->codecpar);
        stream->timeBase = st->time_base;
        stream->fps = av_q2d(st->avg_frame_rate) > 0 ? av_q2d(st->avg_frame_rate) : av_q2d(st->r_frame_rate) > 0 ? av_q2d(st->r_frame_rate) : 25;
        stream->connection = ++connection;
        g_count.connects++;
        const std::int64_t connectedNs = monoNs();
        char after[96] = "";
        if (lastVideoNs) {  // back after an outage
            const std::int64_t outageMs = (connectedNs - lastVideoNs) / 1000000;
            g_count.outageMsTotal += outageMs;
            atomicMax(g_count.longestOutageMs, outageMs);
            std::snprintf(after, sizeof after, " after %.1f s without video, %d attempt%s", outageMs / 1e3, attempts, attempts == 1 ? "" : "s");
        }
        g_count.connectedSinceNs = connectedNs;
        g_count.disconnectedSinceNs = 0;
        g_count.attemptsNow = 0;
        attempts = 0;
        logMsg("connected (%s, connection %d)%s: %s %dx%d, %.2f fps, time base %d/%d, extradata %d bytes", what, connection, after,
               avcodec_get_name(st->codecpar->codec_id), st->codecpar->width, st->codecpar->height, stream->fps, st->time_base.num,
               st->time_base.den, st->codecpar->extradata_size);
        hub.newStream(stream);

        AVPacket* pkt = av_packet_alloc();
        bool waitKey = true;
        std::int64_t replayStartNs = 0, replayFrame = 0;
        lastVideoNs = connectedNs;
        prevArrival = 0; prevPts = AV_NOPTS_VALUE;
        for (;;) {
            g_readDeadlineNs = monoNs() + 10 * 1000000000LL;
            err = av_read_frame(fmt, pkt);
            if (err >= 0 && monoNs() > g_readDeadlineNs) {
                // The deadline passed inside the read: FFmpeg hands back the frame its parser still
                // held, which arrived before the stall. Its arrival time would be wrong by 10 s.
                av_packet_unref(pkt);
                err = AVERROR(ETIMEDOUT);
            }
            if (err >= 0 && pkt->stream_index != vs) {
                av_packet_unref(pkt);
                if (monoNs() - lastVideoNs <= kNoVideoNs) continue;
                err = AVERROR(ETIMEDOUT);  // other packets still come, but no video
            }
            if (err < 0) {
                if (g_stop.load()) break;
                if (!live && err == AVERROR_EOF) {
                    if (!s.loop) { endReason = "end of the replay file"; g_stop = true; break; }
                    av_seek_frame(fmt, vs, 0, AVSEEK_FLAG_BACKWARD);
                    replayStartNs = 0; replayFrame = 0;
                    continue;
                }
                const std::int64_t lostNs = monoNs();
                g_count.connectionsLost++;
                g_count.connectedSinceNs = 0;
                g_count.disconnectedSinceNs = lastVideoNs;
                char reason[160];
                std::snprintf(reason, sizeof reason, "connection %d lost: %s", connection, video::errorText(err).c_str());
                logMsg("%s, after %.0f s connected, %.1f s after the last video packet", reason, (lostNs - connectedNs) / 1e9,
                       (lostNs - lastVideoNs) / 1e9);
                hub.connectionLost(reason);
                break;
            }
            if (!live) {  // replay at the file's frame rate, timed like a camera
                if (replayStartNs == 0) replayStartNs = monoNs();
                sleepUntil(replayStartNs + static_cast<std::int64_t>(replayFrame++ * 1e9 / stream->fps));
            }
            const std::int64_t arrival = monoNs();
            lastVideoNs = arrival;
            const bool key = pkt->flags & AV_PKT_FLAG_KEY;
            if (waitKey && !key) { av_packet_unref(pkt); continue; }  // nothing decodes before the first keyframe
            waitKey = false;
            if (live && arrival - connectedNs > 30 * 1000000000LL) backoff = 1;

            g_count.packets++; g_count.packetsMinute++;
            if (prevArrival) {
                const std::int64_t gapMs = (arrival - prevArrival) / 1000000;
                atomicMax(g_count.maxGapMsMinute, gapMs);
                if (gapMs > 200) { g_count.gaps++; g_count.gapsMinute++; }
            }
            if (prevPts != AV_NOPTS_VALUE && pkt->pts != AV_NOPTS_VALUE && pkt->pts <= prevPts) { g_count.ptsNotForward++; g_count.ptsNotForwardMinute++; }
            prevArrival = arrival; prevPts = pkt->pts;

            auto p = std::make_shared<Packet>();
            p->pkt = av_packet_alloc();
            av_packet_move_ref(p->pkt, pkt);
            p->index = index++;
            p->pkt->opaque = reinterpret_cast<void*>(static_cast<std::intptr_t>(p->index));  // the decoder copies it to the frame
            p->arrivalNs = arrival;
            p->pts = p->pkt->pts;
            p->key = key;
            hub.push(p);
        }
        av_packet_free(&pkt);
        avformat_close_input(&fmt);
        if (g_stop.load()) break;
        logMsg("reconnecting in %.0f s", backoff);
        sleepInterruptible(backoff);
        backoff = std::min(backoff * 2, kMaxBackoff);
    }
    hub.finishReader(endReason);
}

// ---------------------------------------------------------------------------------------
// Detector thread

struct HipSeen {
    std::int64_t arrivalNs;
    float x, y;  // fractions of the width
};

void detectorThread(const Settings& s, pose::PersonDetector& detector, Hub& hub) {
    setPriority("detector", SCHED_RR, 10);
    std::unique_ptr<video::Decoder> decoder;
    video::RgbConverter converter;
    std::vector<std::uint8_t> rgb;
    AVFrame* frame = av_frame_alloc();
    std::unordered_map<std::int64_t, std::int64_t> arrivalOf;  // packet index -> arrival
    std::deque<HipSeen> hips;
    const std::int64_t checkEveryNs = static_cast<std::int64_t>(1e9 / s.checkHz);
    const std::int64_t tailNs = static_cast<std::int64_t>(s.tail * 1e9);
    std::int64_t nextCheckNs = 0, lastPositiveNs = 0;
    int positivesInRow = 0;
    bool open = false;

    for (;;) {
        DecodeItem item = hub.popDecode();
        if (item.end) break;
        if (item.stream) {
            try {
                decoder.reset(new video::Decoder(item.stream->par, 1));
            } catch (const std::exception& e) {
                logMsg("detector: %s", e.what());
                decoder.reset();
            }
            arrivalOf.clear(); hips.clear(); positivesInRow = 0; open = false;
            continue;
        }
        if (!decoder) continue;
        if (item.flush) { decoder->flush(); arrivalOf.clear(); }
        const Packet& p = *item.packet;
        arrivalOf[p.index] = p.arrivalNs;
        if (decoder->send(p.pkt) < 0) { g_count.decodeErrors++; arrivalOf.erase(p.index); continue; }
        while (decoder->receive(frame) >= 0) {
            const std::int64_t index = reinterpret_cast<std::intptr_t>(frame->opaque);
            const auto found = arrivalOf.find(index);
            const std::int64_t arrival = found != arrivalOf.end() ? found->second : p.arrivalNs;
            for (auto it = arrivalOf.begin(); it != arrivalOf.end();) it = it->first <= index ? arrivalOf.erase(it) : std::next(it);
            if (frame->decode_error_flags) g_count.decodeErrors++;
            if (arrival < nextCheckNs) { av_frame_unref(frame); continue; }
            nextCheckNs = arrival + checkEveryNs;

            const std::int64_t t0 = monoNs();
            converter.convert(frame, rgb);
            const pose::ImageView view{rgb.data(), frame->width, frame->height, frame->width * 3};
            const pose::PersonDetection d = detector.detect(view);
            g_count.detectUsMinute += (monoNs() - t0) / 1000;
            g_count.checks++; g_count.checksMinute++;

            // Walking, not just present: the hip moved since about one second ago.
            bool positive = d.found;
            if (d.found && s.minMove > 0) {
                const float x = d.hipX / frame->width, y = d.hipY / frame->width;
                float moved = -1;
                for (const HipSeen& h : hips) {
                    const std::int64_t age = arrival - h.arrivalNs;
                    if (age >= 500000000 && age <= 1500000000) moved = std::max(moved, std::hypot(x - h.x, y - h.y));
                }
                positive = moved >= s.minMove;
                hips.push_back(HipSeen{arrival, x, y});
            }
            while (!hips.empty() && arrival - hips.front().arrivalNs > 1500000000) hips.pop_front();
            hub.addCheck(Check{index, d.topScore, positive});
            av_frame_unref(frame);

            if (positive) { positivesInRow++; lastPositiveNs = arrival; g_count.positivesMinute++; }
            else positivesInRow = 0;
            if (open && !hub.recordingOrPending()) open = false;  // ended by the reader (length cap, reconnect)
            if (!open && positivesInRow >= 2) {
                hub.startSegment();
                open = true;
            } else if (open && arrival - lastPositiveNs > tailNs) {
                char reason[64];
                std::snprintf(reason, sizeof reason, "nobody walking for %.0f s", s.tail);
                hub.endSegment(reason);
                open = false;
            }
        }
    }
    av_frame_free(&frame);
    hub.finishDetector();
}

// ---------------------------------------------------------------------------------------
// Writer thread

double freeMb(const std::string& dir) {
    struct statvfs v;
    if (statvfs(dir.c_str(), &v) != 0) return -1;
    return static_cast<double>(v.f_bavail) * v.f_frsize / 1e6;
}

// Delete the oldest segment that gait-analyse has finished with (it writes NAME.json),
// all files of that name. False if there is none.
bool deleteOldestAnalysed(const std::string& segDir) {
    DIR* d = opendir(segDir.c_str());
    if (!d) return false;
    std::vector<std::string> names;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        if (n.size() > 5 && n.compare(n.size() - 5, 5, ".json") == 0 && n.rfind("seg_", 0) == 0) names.push_back(n.substr(0, n.size() - 5));
    }
    closedir(d);
    if (names.empty()) return false;
    std::sort(names.begin(), names.end());  // names start with the UTC time
    for (const char* ext : {".mkv", ".csv", ".poseclip", ".json"}) unlink((segDir + "/" + names.front() + ext).c_str());
    // On QNX's power-safe file system (qnx6) the freed space shows in statvfs only after the next
    // snapshot. Without this the guard would see no gain and go on deleting every analysed
    // segment (measured Nov 18, 2026: 30 MB deleted, free space unchanged until sync).
    sync();
    g_count.segmentsDeleted++;
    logMsg("disk guard: deleted analysed segment %s", names.front().c_str());
    return true;
}

// Remove half-written segment files left by a run that was killed (SIGKILL, power loss): a
// clean stop always finishes or removes them. Only one gait-capture writes to a directory.
void removeLeftovers(const std::string& segDir) {
    DIR* d = opendir(segDir.c_str());
    if (!d) return;
    std::vector<std::string> names;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        const auto endsWith = [&](const char* tail) {
            const std::size_t k = std::strlen(tail);
            return n.size() > k && n.compare(n.size() - k, k, tail) == 0;
        };
        if (n.rfind("seg_", 0) == 0 && (endsWith(".mkv.part") || endsWith(".csv.part"))) names.push_back(n);
    }
    closedir(d);
    for (const std::string& n : names) unlink((segDir + "/" + n).c_str());
    if (!names.empty()) logMsg("removed %zu half-written files of a run that did not stop cleanly", names.size());
}

struct Row {
    std::int64_t index, pts, arrivalNs, mkvMs;
    bool key;
};

class SegmentWriter {
public:
    SegmentWriter(const Settings& s, Hub& hub) : s_(s), hub_(hub), segDir_(s.dir + "/segments") {}

    void start(const StreamInfo& stream, std::int64_t segment) {
        close(false, "");
        skip_ = false;
        if (!ensureSpace()) {
            g_count.segmentsSkipped++;
            logMsg("segment %" PRId64 " skipped: less than %.0f MB free in %s", segment, s_.keepFreeMb, s_.dir.c_str());
            skip_ = true;
            return;
        }
        name_ = "seg_" + utcText("%Y%m%d_%H%M%S") + "_" + std::to_string(segment);
        base_ = segDir_ + "/" + name_;
        timeBase_ = stream.timeBase;
        rows_.clear();
        lastMs_ = -1;
        int err = avformat_alloc_output_context2(&oc_, nullptr, "matroska", (base_ + ".mkv.part").c_str());
        AVStream* st = err >= 0 ? avformat_new_stream(oc_, nullptr) : nullptr;
        if (st) {
            avcodec_parameters_copy(st->codecpar, stream.par);
            st->codecpar->codec_tag = 0;
            st->time_base = AVRational{1, 1000};
            err = avio_open(&oc_->pb, (base_ + ".mkv.part").c_str(), AVIO_FLAG_WRITE);
            if (err >= 0) err = avformat_write_header(oc_, nullptr);
        } else if (err >= 0) {
            err = AVERROR(ENOMEM);
        }
        if (err < 0) fail("cannot start " + name_ + ".mkv: " + video::errorText(err));
        else logMsg("segment %s started", name_.c_str());
    }

    void add(const Packet& p) {
        if (skip_ || !oc_) return;
        if (rows_.empty()) firstArrivalNs_ = p.arrivalNs;
        std::int64_t ms = (p.arrivalNs - firstArrivalNs_ + 500000) / 1000000;
        if (ms <= lastMs_) ms = lastMs_ + 1;  // strictly increasing in the file
        lastMs_ = ms;
        AVPacket* out = av_packet_clone(p.pkt);
        AVStream* st = oc_->streams[0];
        out->stream_index = 0;
        out->pts = out->dts = av_rescale_q(ms, AVRational{1, 1000}, st->time_base);
        out->duration = 0;
        out->pos = -1;
        const int err = av_write_frame(oc_, out);
        av_packet_free(&out);
        if (err < 0) { fail("cannot write " + name_ + ".mkv: " + video::errorText(err)); return; }
        rows_.push_back(Row{p.index, p.pts, p.arrivalNs, ms, p.key});
        if (rows_.size() % 250 == 0 && freeMb(s_.dir) < s_.keepFreeMb / 2) end("disk nearly full");
    }

    void end(const std::string& reason) { close(true, reason); }

private:
    bool ensureSpace() {
        mkdir(s_.dir.c_str(), 0700);
        mkdir(segDir_.c_str(), 0700);
        while (freeMb(s_.dir) < s_.keepFreeMb)
            if (!deleteOldestAnalysed(segDir_)) return false;
        return true;
    }

    void fail(const std::string& why) {
        logMsg("%s; segment dropped", why.c_str());
        g_count.segmentsFailed++;
        if (oc_) {
            if (oc_->pb) avio_closep(&oc_->pb);
            avformat_free_context(oc_);
            oc_ = nullptr;
        }
        unlink((base_ + ".mkv.part").c_str());
        skip_ = true;
    }

    void close(bool keep, const std::string& reason) {
        if (!oc_) return;
        int err = av_write_trailer(oc_);
        if (oc_->pb) {
            const int cerr = avio_closep(&oc_->pb);
            if (err >= 0) err = cerr;
        }
        avformat_free_context(oc_);
        oc_ = nullptr;
        if (err < 0) { fail("cannot finish " + name_ + ".mkv: " + video::errorText(err)); return; }
        if (!keep || rows_.empty()) { unlink((base_ + ".mkv.part").c_str()); return; }

        const auto checks = hub_.checksBetween(rows_.front().index, rows_.back().index);
        const std::string csv = base_ + ".csv";
        std::FILE* f = std::fopen((csv + ".part").c_str(), "w");
        bool ok = f != nullptr;
        if (f) {
            std::fprintf(f, "frame,packet_index,camera_pts,camera_pts_s,arrival_ns,mkv_ms,keyframe,detector_score,walker\n");
            for (std::size_t i = 0; i < rows_.size(); ++i) {
                const Row& r = rows_[i];
                char pts[64] = "", ptsS[64] = "", score[32] = "", walker[4] = "";
                if (r.pts != AV_NOPTS_VALUE) {
                    std::snprintf(pts, sizeof pts, "%" PRId64, r.pts);
                    std::snprintf(ptsS, sizeof ptsS, "%.6f", r.pts * av_q2d(timeBase_));
                }
                const auto c = checks.find(r.index);
                if (c != checks.end()) {
                    std::snprintf(score, sizeof score, "%.4f", c->second.score);
                    std::snprintf(walker, sizeof walker, "%d", c->second.positive ? 1 : 0);
                }
                std::fprintf(f, "%zu,%" PRId64 ",%s,%s,%" PRId64 ",%" PRId64 ",%d,%s,%s\n", i, r.index, pts, ptsS, r.arrivalNs, r.mkvMs,
                             r.key ? 1 : 0, score, walker);
            }
            ok = std::fclose(f) == 0 && ok;
        }
        if (!ok || std::rename((csv + ".part").c_str(), csv.c_str()) != 0 ||
            std::rename((base_ + ".mkv.part").c_str(), (base_ + ".mkv").c_str()) != 0) {
            logMsg("cannot finish %s (CSV or rename failed); segment dropped", name_.c_str());
            unlink((csv + ".part").c_str()); unlink(csv.c_str()); unlink((base_ + ".mkv.part").c_str());
            g_count.segmentsFailed++;
            return;
        }
        g_count.segments++;
        struct stat st{};
        stat((base_ + ".mkv").c_str(), &st);
        logMsg("segment %s written: %zu frames, %.1f s, %.1f MB, %zu checks; ended: %s", name_.c_str(), rows_.size(),
             (rows_.back().arrivalNs - rows_.front().arrivalNs) / 1e9, st.st_size / 1e6, checks.size(), reason.c_str());
    }

    const Settings& s_;
    Hub& hub_;
    const std::string segDir_;
    AVFormatContext* oc_ = nullptr;
    std::string name_, base_;
    AVRational timeBase_{1, 90000};
    std::vector<Row> rows_;
    std::int64_t firstArrivalNs_ = 0, lastMs_ = -1;
    bool skip_ = false;
};

void writerThread(const Settings& s, Hub& hub) {
    setPriority("writer", SCHED_RR, 9);
    SegmentWriter writer(s, hub);
    WriteItem item;
    while (hub.popWrite(item)) {
        switch (item.kind) {
            case WriteItem::Start: writer.start(*item.stream, item.segment); break;
            case WriteItem::Data: writer.add(*item.packet); break;
            case WriteItem::End: writer.end(item.reason); break;
        }
        item = WriteItem{};
    }
}

// ---------------------------------------------------------------------------------------
// Start-up

// The address from a file that only its owner can read: first line that is not empty or a comment.
std::string readCameraFile(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) throw std::runtime_error("no camera file " + path + " (write it with tools/qnx_set_camera.sh)");
    if ((st.st_mode & 077) != 0 || st.st_uid != geteuid())
        throw std::runtime_error("camera file " + path + " must belong to this user and be readable by it only (chmod 600)");
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && std::strchr(" \t\r\n", line.back())) line.pop_back();
        const std::size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos || line[start] == '#') continue;
        line = line.substr(start);
        if (line.rfind("rtsp://", 0) != 0) throw std::runtime_error("camera file " + path + ": the address must start with rtsp://");
        return line;
    }
    throw std::runtime_error("camera file " + path + " holds no address");
}

std::string hostOf(const std::string& url) {
    std::size_t start = url.find("://");
    if (start == std::string::npos) return {};
    start += 3;
    const std::size_t end = url.find_first_of("/", start);
    std::string auth = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    const std::size_t at = auth.rfind('@');
    if (at != std::string::npos) auth = auth.substr(at + 1);
    const std::size_t colon = auth.rfind(':');
    if (colon != std::string::npos && auth.find(']') == std::string::npos) auth = auth.substr(0, colon);
    return auth;
}

int usage() {
    std::fprintf(stderr,
                 "usage: gait-capture [--camera-file PATH | --replay FILE [--loop]] [--dir DIR] [--models DIR]\n"
                 "                    [--keep-free-mb N] [--preroll S] [--tail S] [--max-segment S] [--check-hz F]\n"
                 "                    [--min-score F] [--min-move F] [--heartbeat S] [--rt-priority N]\n");
    return 2;
}

void heartbeat(const Settings& s, Hub& hub, std::int64_t startNs) {
    std::size_t dq, wq, ring;
    hub.queueSizes(dq, wq, ring);
    const std::int64_t checks = g_count.checksMinute.exchange(0);
    const std::int64_t detectUs = g_count.detectUsMinute.exchange(0);
    const std::int64_t now = monoNs(), connectedSince = g_count.connectedSinceNs.load(), disconnectedSince = g_count.disconnectedSinceNs.load();
    const char* source = s.replay.empty() ? "camera" : "replay";
    char state[160];
    if (connectedSince)
        std::snprintf(state, sizeof state, "%s connected for %.2f h", source, (now - connectedSince) / 3.6e12);
    else
        std::snprintf(state, sizeof state, "%s DISCONNECTED for %.0f s (%" PRId64 " attempts)", source,
                      disconnectedSince ? (now - disconnectedSince) / 1e9 : 0.0, g_count.attemptsNow.load());
    char line[1024];
    std::snprintf(line, sizeof line,
                  "heartbeat: up %.1f h; %s; outages total %.1f s, longest %.1f s; frames %" PRId64 " (last minute %" PRId64 ", longest gap %" PRId64 " ms, gaps over 200 ms %" PRId64
                  ", camera pts not forward %" PRId64 "); totals: gaps %" PRId64 ", connects %" PRId64 ", connection failures %" PRId64
                  ", connections lost %" PRId64 ", decode drops %" PRId64 ", decode errors %" PRId64 "; checks %" PRId64 " (%.1f ms each, %" PRId64
                  " walking); segments written %" PRId64 ", skipped %" PRId64 ", failed %" PRId64 ", deleted %" PRId64
                  "; recording %s; queues decode %zu, write %zu, ring %zu; free %.0f MB",
                  (now - startNs) / 3.6e12, state, g_count.outageMsTotal.load() / 1e3, g_count.longestOutageMs.load() / 1e3, g_count.packets.load(), g_count.packetsMinute.exchange(0), g_count.maxGapMsMinute.exchange(0),
                  g_count.gapsMinute.exchange(0), g_count.ptsNotForwardMinute.exchange(0), g_count.gaps.load(), g_count.connects.load(),
                  g_count.connectFailures.load(), g_count.connectionsLost.load(), g_count.decodeDrops.load(), g_count.decodeErrors.load(), checks,
                  checks ? detectUs / 1000.0 / checks : 0.0, g_count.positivesMinute.exchange(0), g_count.segments.load(),
                  g_count.segmentsSkipped.load(), g_count.segmentsFailed.load(), g_count.segmentsDeleted.load(), hub.recording() ? "yes" : "no", dq,
                  wq, ring, freeMb(s.dir));
    logLine(line);
    const std::string status = s.dir + "/status";
    if (std::FILE* f = std::fopen((status + ".part").c_str(), "w")) {
        std::fprintf(f, "%s %s\n", utcText("%Y-%m-%d %H:%M:%S").c_str(), line);
        if (std::fclose(f) == 0) std::rename((status + ".part").c_str(), status.c_str());
    }
}

int run(int argc, char** argv) {
    Settings s;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--camera-file" && more) s.cameraFile = argv[++i];
        else if (a == "--replay" && more) s.replay = argv[++i];
        else if (a == "--loop") s.loop = true;
        else if (a == "--dir" && more) s.dir = argv[++i];
        else if (a == "--models" && more) s.models = argv[++i];
        else if (a == "--keep-free-mb" && more) s.keepFreeMb = std::atof(argv[++i]);
        else if (a == "--preroll" && more) s.preroll = std::atof(argv[++i]);
        else if (a == "--tail" && more) s.tail = std::atof(argv[++i]);
        else if (a == "--max-segment" && more) s.maxSegment = std::atof(argv[++i]);
        else if (a == "--check-hz" && more) s.checkHz = std::atof(argv[++i]);
        else if (a == "--min-score" && more) s.minScore = std::atof(argv[++i]);
        else if (a == "--min-move" && more) s.minMove = std::atof(argv[++i]);
        else if (a == "--heartbeat" && more) s.heartbeat = std::atof(argv[++i]);
        else if (a == "--rt-priority" && more) s.rtPriority = std::atoi(argv[++i]);
        else { std::fprintf(stderr, "unknown or incomplete option: %s\n", a.c_str()); return usage(); }
    }
    if (s.checkHz <= 0 || s.preroll < 0 || s.tail <= 0 || s.maxSegment <= 0 || s.heartbeat <= 0) return usage();
    if (s.loop && s.replay.empty()) return usage();

    std::string source;
    if (s.replay.empty()) {
        // A new image has no camera yet: wait for tools/qnx_set_camera.sh rather than exit and be
        // restarted again and again (by slm or gait-run.sh). SIGTERM still ends it here.
        struct stat st;
        if (stat(s.cameraFile.c_str(), &st) != 0) {
            logMsg("no camera file %s yet (tools/qnx_set_camera.sh); waiting for it", s.cameraFile.c_str());
            while (stat(s.cameraFile.c_str(), &st) != 0) sleep(5);
            sleep(2);  // tools/qnx_set_camera.sh gives it to this program's user just after writing it
        }
        source = readCameraFile(s.cameraFile);
        g_cameraHost = hostOf(source);
    } else {
        source = s.replay;
    }

    av_log_set_level(AV_LOG_WARNING);
    video::useMaskedLogging(ffmpegLine);
    avformat_network_init();
    pose::PersonDetector detector(s.models + "/pose_detector.tflite", 1, static_cast<float>(s.minScore));
    mkdir(s.dir.c_str(), 0700);
    mkdir((s.dir + "/segments").c_str(), 0700);
    removeLeftovers(s.dir + "/segments");
    logMsg("gait-capture started: %s; output %s/segments; pre-roll %.0f s, tail %.0f s, longest segment %.0f s, %.1f checks per second, "
         "min score %.2f, min move %.3f, keep %.0f MB free",
         s.replay.empty() ? "camera from the camera file" : ("replay of " + s.replay + (s.loop ? ", looped" : "")).c_str(), s.dir.c_str(),
         s.preroll, s.tail, s.maxSegment, s.checkHz, s.minScore, s.minMove, s.keepFreeMb);

    // Only the main thread takes SIGINT and SIGTERM; the others start with them blocked.
    sigset_t sigs;
    sigemptyset(&sigs);
    sigaddset(&sigs, SIGINT);
    sigaddset(&sigs, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &sigs, nullptr);
    std::signal(SIGPIPE, SIG_IGN);

    Hub hub(s);
    const std::int64_t startNs = monoNs();
    std::thread writer(writerThread, std::cref(s), std::ref(hub));
    std::thread detect(detectorThread, std::cref(s), std::ref(detector), std::ref(hub));
    std::thread reader(readerThread, std::cref(s), std::cref(source), std::ref(hub));

    std::int64_t nextBeat = startNs + static_cast<std::int64_t>(s.heartbeat * 1e9);
    while (!g_stop.load()) {
        timespec wait{0, 200000000};
        const int sig = sigtimedwait(&sigs, nullptr, &wait);
        if (sig == SIGINT || sig == SIGTERM) {
            logMsg("signal %d: finishing the current segment and stopping", sig);
            g_stop = true;
        }
        if (monoNs() >= nextBeat) {
            heartbeat(s, hub, startNs);
            // One line, not one per missed interval, after the clock jumps (the host
            // suspended with the VM paused: 774 lines at once on Nov 18, 2026).
            const std::int64_t step = static_cast<std::int64_t>(s.heartbeat * 1e9);
            while (nextBeat <= monoNs()) nextBeat += step;
        }
    }
    reader.join();
    detect.join();
    writer.join();
    heartbeat(s, hub, startNs);
    logMsg("gait-capture stopped");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        logMsg("gait-capture: %s", e.what());
        return 1;
    }
}
