// Tests of the segment clock, the stance rule and the score (step 10 part 3).
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

#include "check.hpp"
#include "gait/baseline.hpp"
#include "gait/clock.hpp"
#include "gait/crossings.hpp"

using namespace gait;

namespace {

std::vector<std::int64_t> arrivals(int n, double fps) {
    std::vector<std::int64_t> t;
    for (int i = 0; i < n; ++i) t.push_back(67408138927241LL + static_cast<std::int64_t>(i / fps * 1e9));
    return t;
}

constexpr std::int64_t kMinute = 60000;

Walk walk(std::int64_t ms, const std::string& person = "p1", double speed = 0.4, double stride = 1.4, WalkingDirection d = WalkingDirection::LeftToRight) {
    Walk w;
    w.segment = "s" + std::to_string(ms);
    w.number = 1;
    w.milliseconds = ms;
    w.person = person;
    w.direction = d;
    w.speed = speed;
    w.cycles = {{Side::Left, 1.0, stride * 0.6, stride * 0.4, 0.2}, {Side::Right, 1.5, stride * 0.6, stride * 0.4, 0.2}};
    return w;
}

// n single crossings, one per hour, so each is a bout of its own.
void singles(std::vector<Walk>& w, int n, double speed = 0.4, double stride = 1.4, double spread = 0.01) {
    for (int i = 0; i < n; ++i) {
        const std::int64_t at = static_cast<std::int64_t>(w.size()) * 60 * kMinute;
        w.push_back(walk(at, "p1", speed + (i % 2 ? spread : -spread), stride + (i % 2 ? spread : -spread)));
    }
}
const ScoreCell& cell(const PersonScore& s, WalkingDirection d, WalkKind k) {
    for (const ScoreCell& c : s.cells)
        if (c.direction == d && c.kind == k) return c;
    throw std::runtime_error("no such cell");
}
const ScoreCell& single(const PersonScore& s) { return cell(s, WalkingDirection::LeftToRight, WalkKind::Single); }
const ScoreCell& spell(const PersonScore& s) { return cell(s, WalkingDirection::LeftToRight, WalkKind::Spell); }

// A side-on walk at 25 frames per second whose feet give strides of `strideFrames`.
std::vector<FrameLandmarks> walkFrames(int frames, double strideFrames) {
    std::vector<FrameLandmarks> out(frames);
    namespace L = PoseLandmarkIndex;
    for (int i = 0; i < frames; ++i) {
        const double x = 0.2 + i * 0.003, p = 2 * 3.14159265358979323846 * i / strideFrames;
        out[i].frameIndex = i;
        out[i].timestampSeconds = i / 25.0;
        out[i].imageWidth = 1920;
        out[i].imageHeight = 1080;
        out[i].landmarks.assign(L::COUNT, LandmarkSample{Vec3{x, 0.5, 0}, Vec3{}, 1, 1});
        const auto set = [&](int k, double dx, double y) { out[i].landmarks[k].normalized = Vec3{x + dx, y, 0}; };
        set(L::LEFT_SHOULDER, 0, 0.3);
        set(L::RIGHT_SHOULDER, 0, 0.3);
        set(L::LEFT_KNEE, 0.03 * std::sin(p), 0.68);
        set(L::RIGHT_KNEE, -0.03 * std::sin(p), 0.68);
        set(L::LEFT_ANKLE, 0.06 * std::sin(p), 0.86);
        set(L::RIGHT_ANKLE, -0.06 * std::sin(p), 0.86);
        set(L::LEFT_FOOT_INDEX, 0.08 * std::sin(p), 0.9);
        set(L::RIGHT_FOOT_INDEX, -0.08 * std::sin(p), 0.9);
    }
    return out;
}

}  // namespace

TEST(clock_fits_the_rate) {
    for (const double fps : {24.83, 25.0, 29.8})
        for (const int n : {34, 400, 2500}) {
            const ClockFit c = fitClock(arrivals(n, fps), 25);
            CHECK(c.fitted);
            CHECK_NEAR(fps, c.framesPerSecond, 1e-4);
        }
}

TEST(clock_is_not_tilted_by_a_stall_or_a_burst) {
    std::vector<std::int64_t> t = arrivals(400, 24.9);
    for (int i = 0; i < 15; ++i) t[i] += static_cast<std::int64_t>((15 - i) * 60e6);  // a burst at the start
    for (int i = 200; i < 215; ++i) t[i] += 600000000;                                // a stall, caught up
    CHECK_NEAR(24.9, fitClock(t, 25).framesPerSecond, 0.02);
}

TEST(clock_falls_back) {
    CHECK(!fitClock({}, 25).fitted && fitClock({}, 25).framesPerSecond == 25);
    CHECK(!fitClock(arrivals(33, 29.8), 25).fitted);
    CHECK(!fitClock(arrivals(400, 41), 25).fitted && fitClock(arrivals(400, 41), 25).framesPerSecond == 25);
    CHECK(!fitClock(arrivals(400, 9.9), 25).fitted);
    CHECK(!fitClock(std::vector<std::int64_t>(400, 5), 25).fitted);
}

TEST(clock_changes_times_and_speed_but_not_events) {
    const std::vector<FrameLandmarks> f = walkFrames(200, 30);
    const std::vector<Crossing> found = findCrossings(f, 25);
    CHECK(found.size() == 1);
    const CrossingAssessment a = assessCrossing(f, found[0], 25), b = assessCrossing(f, found[0], 25, GateConfig(), 24.0);
    const CrossingAssessment same = assessCrossing(f, found[0], 25, GateConfig(), 25.0);
    CHECK(a.report && b.report && !a.report->cycles.empty() && a.report->cycles.size() == b.report->cycles.size() && a.report->events.size() == b.report->events.size());
    CHECK(same.bodySpeed == a.bodySpeed && same.report->cycles[0].stanceSeconds == a.report->cycles[0].stanceSeconds);
    CHECK_NEAR(a.bodySpeed * 24 / 25, b.bodySpeed, 1e-12);
    for (std::size_t k = 0; k < a.report->events.size(); ++k) {
        CHECK(a.report->events[k].frameIndex == b.report->events[k].frameIndex);
        CHECK_NEAR(a.report->events[k].frameIndex / 24.0, b.report->events[k].timestampSeconds, 1e-12);
    }
    CHECK_NEAR(a.report->cycles[0].stanceSeconds * 25 / 24, b.report->cycles[0].stanceSeconds, 1e-9);
}

TEST(stance_rule_leaves_cycles_out_and_keeps_the_report) {
    const std::vector<FrameLandmarks> f = walkFrames(200, 30);
    const Crossing c = findCrossings(f, 25).at(0);
    const CrossingAssessment off = assessCrossing(f, c, 25);
    CHECK(off.leftOutCycles.empty() && off.cyclesLeft > 0 && off.cyclesRight > 0);
    GateConfig gate;
    gate.minimumStanceShare = 0.99;
    const CrossingAssessment all = assessCrossing(f, c, 25, gate);
    CHECK(all.leftOutCycles.size() == off.report->cycles.size() && all.report->cycles.size() == off.report->cycles.size());
    CHECK(all.cyclesLeft == 0 && all.cyclesRight == 0 && !all.passes);
}

TEST(stance_rule_keeps_a_cycle_exactly_at_the_limit) {
    // Every cycle's own share as the limit, at clocks whose rounding differs: never left out.
    const std::vector<FrameLandmarks> f = walkFrames(200, 30);
    const Crossing c = findCrossings(f, 25).at(0);
    GateConfig gate;
    for (const double fps : {24.0, 24.83, 24.91, 25.0, 25.04, 29.8}) {
        const CrossingAssessment a = assessCrossing(f, c, 25, gate, fps);
        for (std::size_t k = 0; k < a.report->cycles.size(); ++k) {
            const CycleMetrics& m = a.report->cycles[k];
            GateConfig exact;
            exact.minimumStanceShare = std::nextafter(m.stanceSeconds / (m.stanceSeconds + m.swingSeconds), 1.0);
            for (const int left : assessCrossing(f, c, 25, exact, fps).leftOutCycles) CHECK(left != static_cast<int>(k));
            exact.minimumStanceShare += 1e-6;
            bool out = false;
            for (const int left : assessCrossing(f, c, 25, exact, fps).leftOutCycles) out = out || left == static_cast<int>(k);
            CHECK(out);
        }
    }
}

TEST(spell_needs_ten_within_ten_minutes) {
    std::vector<Walk> w;
    for (int i = 0; i < 9; ++i) w.push_back(walk(i * kMinute));
    CHECK(single(scorePerson(w, "p1")).baseline.crossings == 9);
    w.push_back(walk(10 * kMinute));  // the tenth, exactly 10 minutes from the first
    CHECK(spell(scorePerson(w, "p1")).baseline.crossings == 10 && single(scorePerson(w, "p1")).baseline.crossings == 0);
    w.back().milliseconds += 1;       // now the first has only 8 others
    const PersonScore s = scorePerson(w, "p1");
    CHECK(single(s).baseline.crossings == 2 && spell(s).baseline.crossings == 8);
}

TEST(spell_counts_own_and_faceless_but_nobody_else) {
    std::vector<Walk> w;
    for (int i = 0; i < 5; ++i) w.push_back(walk(i * kMinute));
    for (int i = 5; i < 10; ++i) w.push_back(walk(i * kMinute, ""));
    PersonScore s = scorePerson(w, "p1");
    CHECK(spell(s).baseline.crossings == 5 && s.crossings == 5);
    w[7].person = "p2";
    s = scorePerson(w, "p1");
    CHECK(spell(s).baseline.crossings == 0 && single(s).baseline.crossings == 5);
    CHECK(scorePerson(w, "").crossings == 0);  // faceless walks are nobody's
}

TEST(label_waits_for_the_ten_minutes_after) {
    std::vector<Walk> w{walk(0), walk(kMinute)};
    const PersonScore s = scorePerson(w, "p1", 10 * kMinute);
    CHECK(s.crossings == 2 && s.waiting == 1 && single(s).baseline.crossings == 1);
    CHECK(scorePerson(w, "p1", 10 * kMinute - 1).waiting == 2);
    CHECK(scorePerson(w, "p1", 11 * kMinute).waiting == 0);
}

TEST(bout_ends_after_sixty_seconds) {
    std::vector<Walk> w{walk(0), walk(60000), walk(120001), walk(200000, "p2"), walk(181000, "")};
    // 0-60 one bout; 120.001 a new one; the faceless one at 181 s is 60.999 s after it: a third bout,
    // but not p1's; p2's does not take part.
    CHECK(single(scorePerson(w, "p1")).baseline.bouts == 2);
    w.push_back(walk(90000, ""));  // a faceless crossing in between joins the two
    CHECK(single(scorePerson(w, "p1")).baseline.bouts == 1);
}

TEST(order_of_the_rows_does_not_matter) {
    std::vector<Walk> w;
    singles(w, 45);
    const PersonScore a = scorePerson(w, "p1");
    const std::vector<Walk> back(w.rbegin(), w.rend());
    const PersonScore b = scorePerson(back, "p1");
    CHECK(*single(a).baseline.metrics[kSpeed].low == *single(b).baseline.metrics[kSpeed].low && *single(a).recent.metrics[kStride].value == *single(b).recent.metrics[kStride].value);
}

TEST(baseline_is_the_first_twenty_and_recent_the_latest_twenty) {
    std::vector<Walk> w;
    singles(w, 20, 0.40, 1.4, 0);
    singles(w, 30, 0.10, 1.4, 0);  // neither baseline nor among the latest
    singles(w, 20, 0.50, 1.4, 0);
    const PersonScore score = scorePerson(w, "p1");
    const ScoreCell& c = single(score);
    CHECK(c.baseline.crossings == 20 && c.recent.crossings == 20);
    CHECK_NEAR(0.40, *c.baseline.metrics[kSpeed].value, 1e-12);
    CHECK_NEAR(0.50, *c.recent.metrics[kSpeed].value, 1e-12);
}

TEST(baseline_and_recent_never_overlap) {
    std::vector<Walk> w;
    singles(w, 25);
    const PersonScore score = scorePerson(w, "p1");
    CHECK(single(score).baseline.crossings == 20 && single(score).recent.crossings == 5 && single(score).recent.state == ScoreState::NotEnough);
}

TEST(groups_grow_until_they_hold_three_bouts) {
    // Spells of 15 crossings 20 s apart, so 20 crossings lie in 2 bouts and 31 in 3.
    std::vector<Walk> w;
    for (int b = 0; b < 6; ++b)
        for (int i = 0; i < 15; ++i) w.push_back(walk(b * 60 * kMinute + i * 20000));
    const PersonScore score = scorePerson(w, "p1");
    const ScoreCell& c = spell(score);
    CHECK(c.baseline.crossings == 31 && c.baseline.bouts == 3 && c.baseline.state == ScoreState::Full);
    CHECK(c.recent.crossings == 31 && c.recent.bouts == 3);
}

TEST(states) {
    const auto state = [](int n) { std::vector<Walk> w; singles(w, n); return single(scorePerson(w, "p1")).baseline.state; };
    CHECK(state(9) == ScoreState::NotEnough && state(10) == ScoreState::Provisional && state(19) == ScoreState::Provisional && state(20) == ScoreState::Full);
    std::vector<Walk> one;  // 40 crossings in one bout: not full, and no range
    for (int i = 0; i < 40; ++i) one.push_back(walk(i * 20000));
    const PersonScore score = scorePerson(one, "p1");
    CHECK(spell(score).baseline.crossings == 40 && spell(score).baseline.state == ScoreState::Provisional && !spell(score).baseline.metrics[kSpeed].low);
}

TEST(pooled_values) {
    std::vector<Walk> w{walk(0), walk(60 * kMinute)};
    w[0].speed = 0.3;
    w[1].speed = 0.5;
    w[0].cycles = {{Side::Left, 0, 0.8, 0.4, 0.2}, {Side::Left, 1.2, 1.0, 0.4, std::nullopt}, {Side::Right, 0, 0.9, 0.5, 0.3}};
    w[1].cycles = {};
    const WalkGroup g = single(scorePerson(w, "p1")).baseline;
    const double stride = ((1.2 + 1.4) / 2 + 1.4) / 2;
    CHECK_NEAR(0.4, *g.metrics[kSpeed].value, 1e-12);
    CHECK_NEAR(stride, *g.metrics[kStride].value, 1e-12);
    CHECK_NEAR((0.9 + 0.9) / 2 / stride * 100, *g.metrics[kStancePercent].value, 1e-12);
    CHECK_NEAR((0.2 + 0.3) / 2 / stride * 100, *g.metrics[kDoubleSupportPercent].value, 1e-12);
    CHECK(g.stridePairs == 1);  // the two left cycles; they follow each other
    CHECK_NEAR(0.2 / std::sqrt(2.0), *g.strideToStrideSeconds, 1e-12);
    w[0].cycles[1].heelStrikeSeconds = 1.3;  // a cycle between them was left out
    CHECK(single(scorePerson(w, "p1")).baseline.stridePairs == 0);
}

TEST(value_of_one_side_only) {
    std::vector<Walk> w{walk(0)};
    w[0].cycles = {{Side::Left, 0, 0.8, 0.4, std::nullopt}};
    const WalkGroup g = single(scorePerson(w, "p1")).baseline;
    CHECK_NEAR(1.2, *g.metrics[kStride].value, 1e-12);
    CHECK(!g.metrics[kDoubleSupportPercent].value);
}

TEST(range_holds_the_value_and_narrows_with_less_spread) {
    std::vector<Walk> wide, narrow;
    singles(wide, 20, 0.4, 1.4, 0.1);
    singles(narrow, 20, 0.4, 1.4, 0.01);
    const PersonScore sa = scorePerson(wide, "p1"), sb = scorePerson(narrow, "p1");
    const PooledValue a = single(sa).baseline.metrics[kSpeed], b = single(sb).baseline.metrics[kSpeed];
    CHECK(*a.low < *a.value && *a.value < *a.high && *a.high - *a.low > 5 * (*b.high - *b.low));
    CHECK_NEAR(4 * 0.1 / std::sqrt(20.0), *a.high - *a.low, 0.02);  // about +-2 standard errors
}

TEST(change_needs_twenty_percent_in_speed) {
    const auto changed = [](double to, double height = 0) {
        std::vector<Walk> w;
        singles(w, 20, 0.40);
        singles(w, 20, to);
        return single(scorePerson(w, "p1", kNoLimit, height)).changes;
    };
    CHECK(changed(0.40).empty() && changed(0.33).empty() && changed(0.47).empty());  // -17.5%, +17.5%
    CHECK(changed(0.31).size() == 1 && changed(0.31)[0].metric == kSpeed && changed(0.49).size() == 1);
    CHECK_NEAR(-22.5, changed(0.31)[0].percent, 1e-9);
    // With a height of 1.7 m, 0.1 m/s is 0.0754 body lengths per second, 18.9% of 0.40.
    CHECK(changed(0.322, 1.7).size() == 1 && changed(0.327, 1.7).empty() && changed(0.322).empty());
}

TEST(change_needs_fifteen_percent_in_stride) {
    const auto changed = [](double to) {
        std::vector<Walk> w;
        singles(w, 20, 0.4, 1.4);
        singles(w, 20, 0.4, to);
        return single(scorePerson(w, "p1")).changes;
    };
    CHECK(changed(1.4 * 1.14).empty() && changed(1.4 * 0.86).empty());
    CHECK(changed(1.4 * 1.16).size() == 1 && changed(1.4 * 1.16)[0].metric == kStride && changed(1.4 * 0.84).size() == 1);
}

TEST(change_must_lie_outside_the_persons_own_range) {
    std::vector<Walk> w;
    singles(w, 20, 0.40, 1.4, 0.3);  // range about 0.27 to 0.53
    singles(w, 20, 0.49);
    CHECK(single(scorePerson(w, "p1")).changes.empty());
}

TEST(change_needs_both_full) {
    std::vector<Walk> w;
    singles(w, 20, 0.40);
    singles(w, 19, 0.20);
    CHECK(single(scorePerson(w, "p1")).changes.empty());
    singles(w, 1, 0.20);
    CHECK(single(scorePerson(w, "p1")).changes.size() == 1);
}

TEST(directions_and_people_are_kept_apart) {
    std::vector<Walk> w;
    singles(w, 12);
    singles(w, 12);
    for (int i = 12; i < 24; ++i) w[i].direction = WalkingDirection::RightToLeft;
    w[3].person = "p2";
    const PersonScore s = scorePerson(w, "p1");
    CHECK(s.crossings == 23 && single(s).baseline.crossings == 11 && cell(s, WalkingDirection::RightToLeft, WalkKind::Single).baseline.crossings == 12);
}

TEST(trend_points_one_per_bout_and_part) {
    // 9 spells of 15 crossings 20 s apart, one every hour. The baseline (31) ends one crossing
    // into the third bout and the recent window (31) starts one crossing before the end of the
    // seventh, so each of those two bouts gives two points; 73 crossings lie between.
    std::vector<Walk> w;
    for (int b = 0; b < 9; ++b)
        for (int i = 0; i < 15; ++i) w.push_back(walk(b * 60 * kMinute + i * 20000, "p1", 0.4 + b * 0.01));
    const PersonScore score = scorePerson(w, "p1");
    const ScoreCell& c = spell(score);
    int counts[3] = {0, 0, 0};
    std::int64_t last = -1;
    for (const TrendPoint& t : c.points) {
        counts[static_cast<int>(t.part)] += t.crossings;
        CHECK(t.milliseconds > last);
        last = t.milliseconds;
    }
    CHECK(counts[0] == c.baseline.crossings && counts[2] == c.recent.crossings && counts[0] + counts[1] + counts[2] == 135);
    CHECK(c.points.size() == 11);  // 9 bouts, two of them cut by the end of the baseline and the start of the recent window
    CHECK(c.points[2].part == TrendPart::Baseline && c.points[2].crossings == 1 && c.points[3].part == TrendPart::Between && c.points[3].crossings == 14);
    CHECK(c.points[3].milliseconds == 2 * 60 * kMinute + 20000);
    CHECK_NEAR(0.42, c.points[3].speed, 1e-12);
    // the points change nothing in the score
    CHECK(single(scorePerson(w, "p1")).points.empty());
}

TEST(trend_points_leave_out_waiting_and_other_people) {
    std::vector<Walk> w;
    singles(w, 5);
    w.push_back(walk(10 * 60 * kMinute, "p2"));
    w.push_back(walk(11 * 60 * kMinute, ""));
    const PersonScore score = scorePerson(w, "p1", 4 * 60 * kMinute + 10 * kMinute - 1);
    const ScoreCell& c = single(score);  // the fifth is waiting
    CHECK(c.points.size() == 4);
    for (const TrendPoint& t : c.points) CHECK(t.crossings == 1 && t.part == TrendPart::Baseline);
}
