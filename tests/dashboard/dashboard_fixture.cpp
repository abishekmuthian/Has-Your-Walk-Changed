// dashboard_fixture DIR: a people directory of four made-up people, for trying the dashboard and
// gait-resmgr on QNX without anybody's face or walks. Signatures are unit vectors along different
// axes; the pictures are patterns (gradient, checks, stripes). Seen in the last few hours, so
// nobody expires: p1 (4 segments, confirmed), p2 (3, confirmed), p3 (2, not yet), p4 (1, no picture).
//
// Made-up walks for the trend chart (dashboard part 2b), in DIR/crossings.txt:
//   p1  height 1.70 m. 21 days, one evening spell a day of 12 crossings 30 s apart (both
//       directions) plus two faceless ones; speed about 0.42 body lengths/s (R>L 0.44) with a
//       little day-to-day wobble, slowing to about 0.33 over the last 6 days, so a change shows.
//       A single crossing every other noon (faster, about 0.56): 11 L>R singles, provisional.
//   p2  no height. Single crossings only: 12 L>R (provisional), 4 R>L (not enough walks).
// Everything ends a day before now, so it is all settled.
#include <cmath>
#include <cstdio>
#include <ctime>
#include <exception>
#include <string>
#include <vector>

#include "people/crossing_store.hpp"
#include "people/people.hpp"

namespace {

std::string segmentName(std::int64_t seconds, int n) {
    std::time_t t = static_cast<std::time_t>(seconds);
    std::tm tm;
    gmtime_r(&t, &tm);
    char name[64];
    std::strftime(name, sizeof name, "seg_%Y%m%d_%H%M%S", &tm);
    return std::string(name) + "_" + std::to_string(n);
}

// A crossing with one cycle per side; a slower walk has longer strides.
gait::Walk crossing(std::int64_t seconds, const std::string& person, gait::WalkingDirection d, double speed) {
    gait::Walk w;
    w.number = 1;
    w.milliseconds = seconds * 1000 + 1500;
    w.person = person;
    w.direction = d;
    w.speed = speed;
    const double stride = 1.15 * 0.42 / speed;
    w.cycles = {{gait::Side::Left, 0.4, stride * 0.62, stride * 0.38, stride * 0.12},
                {gait::Side::Right, 0.4 + stride / 2, stride * 0.62, stride * 0.38, stride * 0.12}};
    return w;
}

// A wobble in -1..1 that is the same every run.
double wobble(int k) { return std::sin(k * 2.399963) * std::cos(k * 0.7); }

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: dashboard_fixture DIR\n"); return 2; }
    try {
        people::People p(argv[1]);
        const std::int64_t now = std::time(nullptr);
        const int side = 112;
        const auto picture = [&](int kind) {
            std::vector<std::uint8_t> rgb(side * side * 3);
            for (int y = 0; y < side; ++y)
                for (int x = 0; x < side; ++x) {
                    std::uint8_t* px = &rgb[(y * side + x) * 3];
                    if (kind == 0) { px[0] = static_cast<std::uint8_t>(x * 2); px[1] = static_cast<std::uint8_t>(y * 2); px[2] = 160; }
                    else if (kind == 1) { const bool on = ((x / 14) + (y / 14)) % 2; px[0] = on ? 230 : 40; px[1] = on ? 120 : 40; px[2] = on ? 40 : 90; }
                    else { const bool on = (x / 8) % 2; px[0] = 40; px[1] = on ? 190 : 90; px[2] = on ? 120 : 60; }
                }
            return rgb;
        };
        const int segments[4] = {4, 3, 2, 1};
        int n = 0;
        for (int person = 0; person < 4; ++person)
            for (int k = 0; k < segments[person]; ++k) {
                people::Signature s{};
                s[person * 10] = 1;
                const std::int64_t at = now - 3600 * (4 - person) + 60 * k;
                const people::Sighting seen = p.see(segmentName(at, ++n), s, at);
                if (person < 3) p.offerPortrait(seen.id, 0.5f + 0.1f * k, picture(person), side);
            }
        p.setHeight("p1", 1.70);

        people::CrossingStore store(argv[1]);
        const auto add = [&](std::int64_t at, const std::string& person, gait::WalkingDirection d, double speed) {
            gait::Walk w = crossing(at, person, d, speed);
            w.segment = segmentName(at, ++n);
            store.add(w.segment, {w}, &p);
        };
        const std::int64_t lastDay = (now / 86400 - 1) * 86400;  // midnight UTC a day ago
        const int days = 21;
        int k = 0;
        for (int day = 0; day < days; ++day) {
            const std::int64_t midnight = lastDay - (days - 1 - day) * 86400;
            const double slower = day < days - 6 ? 1.0 : 0.79;
            for (int i = 0; i < 12; ++i) {
                const bool leftToRight = i % 2 == 0;
                const double base = leftToRight ? 0.42 : 0.44;
                add(midnight + 18 * 3600 + i * 30, "p1", leftToRight ? gait::WalkingDirection::LeftToRight : gait::WalkingDirection::RightToLeft,
                    base * slower + 0.012 * wobble(++k));
            }
            for (int i = 0; i < 2; ++i) add(midnight + 18 * 3600 + 360 + i * 30, "", gait::WalkingDirection::LeftToRight, 0.40 + 0.01 * wobble(++k));
            if (day % 2 == 0) add(midnight + 12 * 3600, "p1", gait::WalkingDirection::LeftToRight, 0.56 + 0.015 * wobble(++k));
        }
        for (int i = 0; i < 16; ++i) {
            const std::int64_t at = lastDay - (15 - i) * 86400 + 9 * 3600;
            add(at, "p2", i < 12 ? gait::WalkingDirection::LeftToRight : gait::WalkingDirection::RightToLeft, 0.55 + 0.015 * wobble(++k));
        }
        std::printf("made %zu people and %zu crossings in %s\n", p.all().size(), store.all().size(), argv[1]);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "dashboard_fixture: %s\n", e.what());
        return 1;
    }
}
