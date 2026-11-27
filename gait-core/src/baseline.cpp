// Port of score() in prototype/score_reference.py: same order of operations, same random numbers.
#include "gait/baseline.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace gait {
namespace {

constexpr std::int64_t kSpellMs = 600000, kBoutMs = 60000;
constexpr int kSpellCount = 10, kProvisional = 10, kFull = 20, kBouts = 3, kResamples = 1000;
constexpr double kSpeedLimit = 0.20, kStrideLimit = 0.15, kSpeedLimitMetres = 0.10;
constexpr double kBodyLengthPerHeight = 0.78;  // unchecked, see PLAN.md
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

struct Labelled {
    const Walk* walk;
    int bout;
    bool spell;
};
using Group = std::vector<Labelled>;
using Values = std::array<double, kMetricCount>;

class SplitMix64 {
public:
    std::uint64_t next() {
        state_ += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = state_;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

private:
    std::uint64_t state_ = 1;
};

struct Mean {
    double sum = 0;
    int n = 0;
    void add(double v) { sum += v; ++n; }
    double get() const { return n ? sum / n : kNaN; }
};

// Mean of the two sides, or the one there is.
double both(double a, double b) { return std::isnan(a) ? b : std::isnan(b) ? a : (a + b) / 2; }

Values pooled(const Group& g) {
    Mean speed, stride[2], stance[2], support[2];
    for (const Labelled& l : g) {
        speed.add(l.walk->speed);
        for (const WalkCycle& c : l.walk->cycles) {
            const int s = c.side == Side::Left ? 0 : 1;
            stride[s].add(c.stanceSeconds + c.swingSeconds);
            stance[s].add(c.stanceSeconds);
            if (c.doubleSupportSeconds) support[s].add(*c.doubleSupportSeconds);
        }
    }
    const double t = both(stride[0].get(), stride[1].get());
    return {speed.get(), t, both(stance[0].get(), stance[1].get()) / t * 100, both(support[0].get(), support[1].get()) / t * 100};
}

// Bouts of g[first, last). g is in order of time, so the bouts never go back.
int countBouts(const Group& g, std::size_t first, std::size_t last) {
    int n = 0;
    for (std::size_t i = first; i < last; ++i)
        if (i == first || g[i].bout != g[i - 1].bout) ++n;
    return n;
}

// numpy.percentile with linear interpolation; v sorted.
double percentile(const std::vector<double>& v, double q) {
    const double at = q / 100 * static_cast<double>(v.size() - 1);
    const std::size_t below = static_cast<std::size_t>(std::floor(at)), above = std::min(below + 1, v.size() - 1);
    return v[below] + (at - static_cast<double>(below)) * (v[above] - v[below]);
}

WalkGroup describe(const Group& g) {
    WalkGroup out;
    out.crossings = static_cast<int>(g.size());
    out.bouts = countBouts(g, 0, g.size());
    out.state = out.crossings >= kFull && out.bouts >= kBouts ? ScoreState::Full : out.crossings >= kProvisional ? ScoreState::Provisional : ScoreState::NotEnough;
    if (g.empty()) return out;
    const Values v = pooled(g);
    for (int m = 0; m < kMetricCount; ++m)
        if (std::isfinite(v[m])) out.metrics[m].value = v[m];
    if (out.bouts >= kBouts) {
        std::vector<Group> units;  // in order of time, as g is
        for (const Labelled& l : g) {
            if (units.empty() || units.back().front().bout != l.bout) units.emplace_back();
            units.back().push_back(l);
        }
        SplitMix64 random;
        std::array<std::vector<double>, kMetricCount> all;
        for (int k = 0; k < kResamples; ++k) {
            Group pick;
            for (std::size_t u = 0; u < units.size(); ++u) {
                const Group& one = units[random.next() % units.size()];
                for (const Labelled& l : one) pick.push_back(l);
            }
            const Values w = pooled(pick);
            for (int m = 0; m < kMetricCount; ++m)
                if (std::isfinite(w[m])) all[m].push_back(w[m]);
        }
        for (int m = 0; m < kMetricCount; ++m) {
            if (all[m].empty()) continue;
            std::sort(all[m].begin(), all[m].end());
            out.metrics[m].low = percentile(all[m], 2.5);
            out.metrics[m].high = percentile(all[m], 97.5);
        }
    }
    Mean squares;
    for (const Labelled& l : g)
        for (const Side side : {Side::Left, Side::Right}) {
            const WalkCycle* before = nullptr;
            for (const WalkCycle& c : l.walk->cycles) {
                if (c.side != side) continue;
                if (before && std::fabs(before->heelStrikeSeconds + before->stanceSeconds + before->swingSeconds - c.heelStrikeSeconds) < 1e-6) {
                    const double d = c.stanceSeconds + c.swingSeconds - before->stanceSeconds - before->swingSeconds;
                    squares.add(d * d);
                }
                before = &c;
            }
        }
    out.stridePairs = squares.n;
    if (squares.n) out.strideToStrideSeconds = std::sqrt(squares.get() / 2);
    return out;
}

std::vector<Change> changes(const WalkGroup& baseline, const WalkGroup& recent, double height) {
    std::vector<Change> out;
    if (baseline.state != ScoreState::Full || recent.state != ScoreState::Full) return out;
    for (const Metric m : {kSpeed, kStride}) {
        const PooledValue &x = baseline.metrics[m], &y = recent.metrics[m];
        if (!x.value || !y.value || !x.low || (*x.low <= *y.value && *y.value <= *x.high)) continue;
        const double difference = *y.value - *x.value, share = difference / *x.value;
        const bool big = m == kSpeed && height > 0 ? std::fabs(kBodyLengthPerHeight * height * difference) >= kSpeedLimitMetres
                                                   : std::fabs(share) >= (m == kSpeed ? kSpeedLimit : kStrideLimit);
        if (big) out.push_back({m, share * 100});
    }
    return out;
}

// How many of g from its start or its end: kFull, or more until they lie in kBouts bouts;
// everything if that is not enough.
std::size_t enough(const Group& g, bool fromTheEnd) {
    std::size_t n = std::min<std::size_t>(kFull, g.size());
    while (n < g.size() && (fromTheEnd ? countBouts(g, g.size() - n, g.size()) : countBouts(g, 0, n)) < kBouts) ++n;
    return n;
}

Group part(const Group& g, std::size_t first, std::size_t last) {
    Group out;
    for (std::size_t i = first; i < last; ++i) out.push_back(g[i]);
    return out;
}

}  // namespace

PersonScore scorePerson(const std::vector<Walk>& walks, const std::string& person, std::int64_t settledUntil, double heightMetres) {
    PersonScore out;
    out.id = person;
    Group company;
    for (const Walk& w : walks)
        if (w.person == person || w.person.empty()) company.push_back({&w, 0, false});
    std::sort(company.begin(), company.end(), [](const Labelled& a, const Labelled& b) {
        return std::tie(a.walk->milliseconds, a.walk->segment, a.walk->number) < std::tie(b.walk->milliseconds, b.walk->segment, b.walk->number);
    });
    Group ready;
    std::size_t from = 0, to = 0;  // the company within +-10 minutes is [from, to)
    for (std::size_t i = 0; i < company.size(); ++i) {
        Labelled& l = company[i];
        const std::int64_t ms = l.walk->milliseconds;
        if (i > 0) l.bout = company[i - 1].bout + (ms - company[i - 1].walk->milliseconds > kBoutMs ? 1 : 0);
        while (ms - company[from].walk->milliseconds > kSpellMs) ++from;
        while (to < company.size() && company[to].walk->milliseconds - ms <= kSpellMs) ++to;
        l.spell = to - from >= static_cast<std::size_t>(kSpellCount);
        if (person.empty() || l.walk->person != person) continue;
        out.crossings++;
        if (ms + kSpellMs <= settledUntil) ready.push_back(l);
        else out.waiting++;
    }
    for (const WalkingDirection direction : {WalkingDirection::LeftToRight, WalkingDirection::RightToLeft})
        for (const WalkKind kind : {WalkKind::Spell, WalkKind::Single}) {
            Group g;
            for (const Labelled& l : ready)
                if (l.walk->direction == direction && l.spell == (kind == WalkKind::Spell)) g.push_back(l);
            ScoreCell cell;
            cell.direction = direction;
            cell.kind = kind;
            const std::size_t n = enough(g, false);
            const Group after = part(g, n, g.size());
            const std::size_t recentFrom = n + after.size() - enough(after, true);
            cell.baseline = describe(part(g, 0, n));
            cell.recent = describe(part(g, recentFrom, g.size()));
            cell.changes = changes(cell.baseline, cell.recent, heightMetres);
            // One point per bout and part (a bout can straddle the end of the baseline).
            for (std::size_t i = 0; i < g.size(); ++i) {
                const TrendPart p = i < n ? TrendPart::Baseline : i < recentFrom ? TrendPart::Between : TrendPart::Recent;
                if (i == 0 || g[i].bout != g[i - 1].bout || p != cell.points.back().part) cell.points.push_back({g[i].walk->milliseconds, 0, 0, p});
                TrendPoint& t = cell.points.back();
                t.speed += g[i].walk->speed;
                t.crossings++;
            }
            for (TrendPoint& t : cell.points) t.speed /= t.crossings;
            out.cells.push_back(cell);
        }
    return out;
}

const char* name(ScoreState s) { return s == ScoreState::Full ? "full" : s == ScoreState::Provisional ? "provisional" : "not enough walks"; }
const char* name(WalkKind k) { return k == WalkKind::Spell ? "spell" : "single"; }
const char* name(Metric m) {
    const char* names[] = {"speed", "stride", "stancePercent", "doubleSupportPercent"};
    return names[m];
}
const char* name(TrendPart p) { return p == TrendPart::Baseline ? "baseline" : p == TrendPart::Between ? "between" : "recent"; }

}  // namespace gait
