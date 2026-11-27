// Port of find_crossings and the gate (prototype/pool_crossings.py) and of the body-length
// walking speed (prototype/crossing_speed.py). The Python is the reference: same windows, same
// rounding (Python's round() rounds halves to even, as std::nearbyint does), same tie-breaking.
#include "gait/crossings.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace gait {
namespace {

using Run = std::pair<int, int>;
constexpr int kMinimumFrames = 34;  // the analyzer's PAD_LENGTH + 1
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

int pyRound(double x) { return static_cast<int>(std::nearbyint(x)); }

// Runs of true values, allowing up to maxGap false values inside a run.
std::vector<Run> runsOf(const std::vector<bool>& mask, int maxGap) {
    std::vector<Run> out;
    int start = -1, previous = -1;
    for (int i = 0; i < static_cast<int>(mask.size()); ++i) {
        if (!mask[i]) continue;
        if (start < 0) start = i;
        else if (i - previous - 1 > maxGap) { out.emplace_back(start, previous); start = i; }
        previous = i;
    }
    if (start >= 0) out.emplace_back(start, previous);
    return out;
}

// numpy.interp at 0..n-1 from known (position, value) pairs, held constant beyond the ends.
std::vector<double> interpolate(int n, const std::vector<int>& at, const std::vector<double>& values) {
    std::vector<double> out(static_cast<std::size_t>(n));
    std::size_t k = 0;
    for (int i = 0; i < n; ++i) {
        if (i <= at.front()) { out[i] = values.front(); continue; }
        if (i >= at.back()) { out[i] = values.back(); continue; }
        while (at[k + 1] < i) ++k;
        if (at[k + 1] == i) { out[i] = values[k + 1]; continue; }
        const double t = static_cast<double>(i - at[k]) / (at[k + 1] - at[k]);
        out[i] = values[k] + t * (values[k + 1] - values[k]);
    }
    return out;
}

// Centred moving average over k samples (k odd), the ends padded with the end values.
std::vector<double> movingAverage(const std::vector<double>& x, int k) {
    const int half = k / 2, n = static_cast<int>(x.size());
    std::vector<double> out(x.size());
    const double weight = 1.0 / k;
    for (int i = 0; i < n; ++i) {
        double sum = 0.0;
        for (int j = i - half; j <= i + half; ++j) sum += x[std::clamp(j, 0, n - 1)] * weight;
        out[i] = sum;
    }
    return out;
}

// numpy.gradient with unit spacing.
std::vector<double> gradient(const std::vector<double>& f) {
    const std::size_t n = f.size();
    std::vector<double> g(n, 0.0);
    if (n < 2) return g;
    g[0] = f[1] - f[0];
    g[n - 1] = f[n - 1] - f[n - 2];
    for (std::size_t i = 1; i + 1 < n; ++i) g[i] = (f[i + 1] - f[i - 1]) / 2.0;
    return g;
}

// numpy.percentile with linear interpolation.
double percentile(std::vector<double> v, double q) {
    std::sort(v.begin(), v.end());
    const double position = q / 100.0 * (v.size() - 1);
    const std::size_t below = static_cast<std::size_t>(std::floor(position));
    const std::size_t above = std::min(below + 1, v.size() - 1);
    return v[below] + (position - below) * (v[above] - v[below]);
}

bool hasPose(const FrameLandmarks& f) { return f.landmarks.size() == static_cast<std::size_t>(PoseLandmarkIndex::COUNT); }

double midHipX(const FrameLandmarks& f) {
    return (f.landmarks[PoseLandmarkIndex::LEFT_HIP].normalized.x + f.landmarks[PoseLandmarkIndex::RIGHT_HIP].normalized.x) / 2.0;
}

// Shoulder-to-hip plus hip-to-knee plus knee-to-ankle in pixels (legs averaged over the sides).
double bodyLengthPixels(const FrameLandmarks& f) {
    const double w = f.imageWidth, h = f.imageHeight;
    const auto px = [&](int i) { return std::pair<double, double>(f.landmarks[i].normalized.x * w, f.landmarks[i].normalized.y * h); };
    const auto dist = [&](int a, int b) {
        const auto p = px(a), q = px(b);
        return std::hypot(p.first - q.first, p.second - q.second);
    };
    namespace L = PoseLandmarkIndex;
    const auto ls = px(L::LEFT_SHOULDER), rs = px(L::RIGHT_SHOULDER), lh = px(L::LEFT_HIP), rh = px(L::RIGHT_HIP);
    const double torso = std::hypot((ls.first + rs.first) / 2 - (lh.first + rh.first) / 2, (ls.second + rs.second) / 2 - (lh.second + rh.second) / 2);
    const double legs = (dist(L::LEFT_HIP, L::LEFT_KNEE) + dist(L::LEFT_KNEE, L::LEFT_ANKLE) + dist(L::RIGHT_HIP, L::RIGHT_KNEE) +
                         dist(L::RIGHT_KNEE, L::RIGHT_ANKLE)) / 2;
    return torso + legs;
}

}  // namespace

std::vector<Crossing> findCrossings(const std::vector<FrameLandmarks>& frames, double fps) {
    const int n = static_cast<int>(frames.size());
    std::vector<bool> valid(frames.size());
    for (int i = 0; i < n; ++i) valid[i] = hasPose(frames[i]);
    const int half = std::max(1, pyRound(0.2 * fps));  // velocity over 0.4 s
    const int turnGap = pyRound(0.3 * fps);
    std::vector<Crossing> found;
    for (const Run& run : runsOf(valid, pyRound(0.2 * fps))) {
        const int a = run.first, b = run.second, length = b - a + 1;
        if (length < kMinimumFrames) continue;
        std::vector<int> at;
        std::vector<double> hip;
        for (int i = a; i <= b; ++i)
            if (valid[i]) { at.push_back(i - a); hip.push_back(midHipX(frames[i])); }
        const std::vector<double> smooth = movingAverage(interpolate(length, at, hip), 2 * half + 1);
        std::vector<double> velocity = gradient(smooth);  // picture widths per second
        for (double& v : velocity) v *= fps;
        for (const double s : {1.0, -1.0}) {  // one direction at a time
            std::vector<bool> way(velocity.size());
            for (std::size_t i = 0; i < velocity.size(); ++i) way[i] = std::abs(velocity[i]) > 0.02 && (velocity[i] > 0) == (s > 0);
            for (const Run& r : runsOf(way, turnGap)) {
                const int p = r.first, q = r.second;
                if (q - p + 1 < kMinimumFrames) continue;
                Crossing c;
                c.whole = FrameSpan{a + p, a + q};
                c.direction = s > 0 ? WalkingDirection::LeftToRight : WalkingDirection::RightToLeft;
                c.travel = std::abs(smooth[q] - smooth[p]);
                double sum = 0.0;
                int count = 0;
                for (int i = a + p; i <= a + q; ++i) {
                    if (!valid[i]) continue;
                    for (int lm = 25; lm < 33; ++lm) { sum += frames[i].landmarks[lm].visibility; ++count; }
                }
                c.legVisibility = count ? sum / count : kNaN;
                std::vector<double> speed(velocity.begin() + p, velocity.begin() + q + 1);
                for (double& v : speed) v = std::abs(v);
                const double threshold = 0.5 * percentile(speed, 90.0);
                std::vector<bool> fast(speed.size());
                for (std::size_t i = 0; i < speed.size(); ++i) fast[i] = speed[i] >= threshold;
                const std::vector<Run> fastRuns = runsOf(fast, turnGap);
                const Run* longest = nullptr;
                for (const Run& f : fastRuns)
                    if (!longest || f.second - f.first > longest->second - longest->first) longest = &f;
                if (longest) c.sideOn = FrameSpan{a + p + longest->first, a + p + longest->second};
                found.push_back(c);
            }
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const Crossing& x, const Crossing& y) { return x.whole.first < y.whole.first; });
    return found;
}

double bodySpeed(const std::vector<FrameLandmarks>& frames, FrameSpan span, double fps) {
    if (span.last <= span.first) return kNaN;
    std::vector<int> at;
    std::vector<double> hipPx, size;
    for (int i = span.first; i <= span.last; ++i) {
        if (!hasPose(frames[i])) continue;
        at.push_back(i - span.first);
        hipPx.push_back(midHipX(frames[i]) * frames[i].imageWidth);
        size.push_back(bodyLengthPixels(frames[i]));
    }
    if (at.empty()) return kNaN;
    const auto oddWindow = [](int k) { return k | 1; };
    const std::vector<double> x = movingAverage(interpolate(span.size(), at, hipPx), oddWindow(static_cast<int>(0.4 * fps)));
    const std::vector<double> s = movingAverage(interpolate(span.size(), at, size), oddWindow(static_cast<int>(0.5 * fps)));
    double sum = 0.0;
    for (std::size_t i = 1; i < x.size(); ++i) sum += std::abs(x[i] - x[i - 1]) / ((s[i] + s[i - 1]) / 2);
    return sum / ((span.last - span.first) / fps);
}

CrossingAssessment assessCrossing(const std::vector<FrameLandmarks>& frames, const Crossing& crossing, double fps, const GateConfig& gate, double clockFps) {
    CrossingAssessment out;
    out.crossing = crossing;
    const bool otherClock = clockFps > 0 && clockFps != fps;
    out.bodySpeed = crossing.sideOn ? bodySpeed(frames, *crossing.sideOn, fps) : kNaN;
    if (otherClock) out.bodySpeed *= clockFps / fps;
    if (crossing.sideOn && crossing.sideOn->size() >= kMinimumFrames) {
        std::vector<FrameLandmarks> part(frames.begin() + crossing.sideOn->first, frames.begin() + crossing.sideOn->last + 1);
        if (otherClock)
            for (FrameLandmarks& f : part) f.timestampSeconds = f.frameIndex / clockFps;
        AnalysisConfig config;
        config.walkingDirection = crossing.direction;
        config.minimumCyclesPerSide = 1;
        out.report = GaitAnalyzer().analyze(part, config);
    }
    if (out.report && out.report->summary) {
        for (std::size_t k = 0; k < out.report->cycles.size(); ++k) {
            const CycleMetrics& c = out.report->cycles[k];
            if (c.stanceSeconds / (c.stanceSeconds + c.swingSeconds) < gate.minimumStanceShare - 1e-9) {
                out.leftOutCycles.push_back(static_cast<int>(k));
                continue;
            }
            (c.side == Side::Left ? out.cyclesLeft : out.cyclesRight)++;
        }
        std::vector<Side> heelStrikes;
        for (const GaitEvent& e : out.report->events)
            if (e.type == GaitEventType::HeelStrike) heelStrikes.push_back(e.side);
        out.heelStrikesAlternate = std::adjacent_find(heelStrikes.begin(), heelStrikes.end()) == heelStrikes.end();
    }
    auto& why = out.rejectedBecause;
    if (!crossing.sideOn) why.push_back("no side-on part");
    if (!(crossing.travel >= gate.minimumTravel)) why.push_back("hip travel below the minimum");
    if (!(crossing.legVisibility >= gate.minimumLegVisibility)) why.push_back("legs not visible enough");
    if (std::min(out.cyclesLeft, out.cyclesRight) < gate.minimumCyclesPerSide) why.push_back("too few complete cycles on a side");
    if (gate.heelStrikesMustAlternate && !out.heelStrikesAlternate) why.push_back("heel strikes do not alternate");
    out.passes = why.empty();
    return out;
}

}  // namespace gait
