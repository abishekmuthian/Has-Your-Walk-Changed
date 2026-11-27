// people_tests: unit tests of people/. Synthetic signatures only.
#include "people/crossing_store.hpp"
#include "people/people.hpp"
#include "people/service.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check.hpp"

using people::People;
using people::Signature;

namespace {
// A unit vector along `axis`, turned towards `other` so that its similarity to the axis is c.
Signature sig(int axis, float c = 1, int other = 100) {
    Signature s{};
    s[axis] = c;
    s[other] += std::sqrt(1 - c * c);
    return s;
}
const std::int64_t kDay = 86400;

struct Dir {
    std::string path;
    Dir() {
        char t[] = "/tmp/people_testXXXXXX";
        path = std::string(mkdtemp(t)) + "/people";
    }
    ~Dir() {
        if (DIR* d = opendir(path.c_str())) {
            while (dirent* e = readdir(d)) unlink((path + "/" + e->d_name).c_str());
            closedir(d);
        }
        rmdir(path.c_str());
        rmdir(path.substr(0, path.rfind('/')).c_str());
    }
    std::string text() const { std::ifstream f(path + "/people.txt"); std::stringstream s; s << f.rdbuf(); return s.str(); }
    bool has(const std::string& f) const { struct stat st; return stat((path + "/" + f).c_str(), &st) == 0; }
    int mode(const std::string& f) const { struct stat st; return stat((path + "/" + f).c_str(), &st) == 0 ? st.st_mode & 0777 : -1; }
};
}  // namespace

TEST(new_person_is_confirmed_at_the_third_segment) {
    Dir d; People p(d.path);
    const auto a = p.see("s1", sig(0), 1000);
    CHECK(a.isNew && !a.confirmed && a.id == "p1");
    CHECK(!p.see("s2", sig(0), 1010).confirmed);
    const auto c = p.see("s3", sig(0), 1020);
    CHECK(c.confirmed && !c.isNew && c.id == "p1");
    CHECK(p.all().size() == 1 && p.all()[0].segments == 3);
    CHECK(p.all()[0].firstSeen == 1000 && p.all()[0].lastSeen == 1020);
}

TEST(match_limit_is_strict) {
    Dir d; People p(d.path);
    p.see("s1", sig(0), 1);
    CHECK(p.see("s2", sig(0, 0.39f), 2).id == "p2");
    Dir e; People q(e.path);
    q.see("s1", sig(0), 1);
    const auto near = q.see("s2", sig(0, 0.41f), 2);
    CHECK(near.id == "p1");
    CHECK_NEAR(0.41, near.similarity, 1e-5);
}

TEST(closest_person_wins_and_the_mean_moves) {
    Dir d; People p(d.path);
    p.see("s1", sig(0), 1);
    p.see("s2", sig(1), 2);
    Signature s{};
    s[0] = 0.6f; s[1] = 0.8f;
    const auto m = p.see("s3", s, 3);
    CHECK(m.id == "p2");
    CHECK_NEAR(0.8, m.similarity, 1e-6);
    // mean of (0,1) and (0.6,0.8): the same signature is now closer
    CHECK_NEAR((0.6 * 0.6 + 0.8 * 1.8) / std::hypot(0.6, 1.8), p.see("s4", s, 4).similarity, 1e-5);
}

TEST(same_segment_twice_changes_nothing_even_after_a_restart) {
    Dir d;
    std::string before;
    {
        People p(d.path);
        p.see("s1", sig(0), 1);
        p.see("s2", sig(0, 0.7f), 2);
        before = d.text();
    }
    People p(d.path);
    const auto again = p.see("s2", sig(0, 0.7f), 2);
    CHECK(again.id == "p1" && !again.isNew);
    CHECK(d.text() == before && p.all()[0].segments == 2);
}

TEST(everything_survives_a_restart) {
    Dir d;
    {
        People p(d.path);
        p.see("s1", sig(0, 0.9f), 5); p.see("s2", sig(1), 6);
        p.setName("p1", "Two words \xC3\xA9"); p.setHeight("p1", 1.63); p.setIgnored("p2", true);
    }
    People p(d.path);
    CHECK(p.all().size() == 2);
    CHECK(p.find("p1")->name == "Two words \xC3\xA9");
    CHECK_NEAR(1.63, p.find("p1")->heightMetres, 1e-12);
    CHECK(p.find("p2")->ignored && p.find("p2")->name.empty());
    CHECK_NEAR(0.9, p.find("p1")->sum[0], 1e-6);
    CHECK(p.see("s3", sig(5), 7).id == "p3");
}

// people.txt is version 2: numbers as %a, so restarts change nothing (decimals drifted on QNX).
TEST(people_file_comes_back_exactly_after_restarts) {
    Dir d;
    std::array<double, people::kSignatureSize> sum{};
    float similarity = 0;
    {
        People p(d.path);
        for (int i = 0; i < 6; ++i) {
            Signature s = sig(0, 0.9f - 0.07f * i, 1 + i);
            s[7] = 1.0f / (3 + i);
            similarity = p.see("s" + std::to_string(i), s, 10 + i).similarity;
        }
        p.setHeight("p1", 1.63);
        sum = p.find("p1")->sum;
    }
    const std::string first = d.text();
    // %a: glibc writes 0x1.a1p+0, QNX 0xd.08p-3; both come back exactly
    CHECK(first.rfind("GAITPEOPLE 2\n", 0) == 0 && first.find(" 0x") != std::string::npos && first.find(" 1.63") == std::string::npos);
    for (int restart = 0; restart < 5; ++restart) {
        People p(d.path);
        p.setIgnored("p1", false);  // saves
        CHECK(d.text() == first);
        CHECK(p.find("p1")->sum == sum && p.find("p1")->heightMetres == 1.63);
    }
    People p(d.path);
    CHECK(p.see("s5", sig(0), 15).similarity == similarity);  // the last segment again, from the file
}

TEST(version_1_file_is_read_and_saved_as_version_2) {
    Dir d;
    { People p(d.path); p.see("s0", sig(0), 1); }  // makes the directory
    std::string sums = "sum";
    for (int i = 0; i < people::kSignatureSize; ++i) sums += i == 2 ? " 0.33333333333333331" : " 0";
    {
        std::ofstream f(d.path + "/people.txt");
        f << "GAITPEOPLE 1\nnext 4\nlast s9 p3 0.69999998807907104 0 1\nmerged p1 p3\n"
          << "person p3 5 100 200 1 1.6499999999999999 0.81999999284744263\nname Some One\n" << sums << "\nend\n";
    }
    People p(d.path);
    const people::Person* q = p.find("p1");
    CHECK(q && q->id == "p3" && q->name == "Some One" && q->ignored && q->segments == 5 && q->firstSeen == 100 && q->lastSeen == 200);
    CHECK_NEAR(1.65, q->heightMetres, 1e-12);
    CHECK_NEAR(0.82, q->portraitQuality, 1e-6);
    CHECK_NEAR(1.0 / 3, q->sum[2], 1e-15);
    CHECK(p.see("s9", sig(2), 300).id == "p3");  // the last segment, remembered
    p.setIgnored("p3", true);
    CHECK(d.text().rfind("GAITPEOPLE 2\nnext 4\nlast s9 p3 0x", 0) == 0 && d.text().find("0.333") == std::string::npos);
    CHECK(People(d.path).find("p3")->sum == q->sum);
    { std::ofstream f(d.path + "/people.txt"); f << "GAITPEOPLE 3\nnext 1\nend\n"; }
    CHECK_THROWS(People(d.path), std::runtime_error);
}

TEST(unnamed_people_expire_named_ones_stay) {
    Dir d; People p(d.path);
    p.see("s1", sig(0), 0);
    p.see("s2", sig(1), 0);
    p.setName("p2", "Kept");
    p.offerPortrait("p1", 1, std::vector<std::uint8_t>(12, 7), 2);
    CHECK(d.has("p1.ppm"));
    p.see("s3", sig(2), 7 * kDay);          // exactly 7 days: still there
    CHECK(p.find("p1") != nullptr);
    p.see("s4", sig(2), 7 * kDay + 1);
    CHECK(p.find("p1") == nullptr && p.find("p2") != nullptr);
    CHECK(!d.has("p1.ppm"));
    CHECK(d.text().find("person p1 ") == std::string::npos);
    CHECK(p.see("s5", sig(0), 7 * kDay + 2).id == "p4");  // ids are not used again
}

TEST(merge_joins_signatures_and_old_ids_still_lead_there) {
    Dir d;
    {
        People p(d.path);
        p.see("s1", sig(0), 10); p.see("s2", sig(1), 5); p.see("s3", sig(2), 20);
        p.setName("p2", "Name");
        p.merge("p2", "p1");
        CHECK(p.all().size() == 2 && p.find("p1")->segments == 2);
        CHECK(p.find("p1")->name == "Name" && p.find("p1")->firstSeen == 5);
        CHECK(p.resolve("p2") == "p1");
        CHECK(p.see("s4", sig(1), 21).id == "p1");
        p.merge("p1", "p3");
        CHECK(p.resolve("p2") == "p3");
        CHECK_THROWS(p.merge("p2", "p3"), std::invalid_argument);
    }
    People p(d.path);
    CHECK(p.resolve("p1") == "p3" && p.resolve("p2") == "p3" && p.resolve("p9").empty());
}

TEST(merge_keeps_the_better_portrait) {
    Dir d; People p(d.path);
    p.see("s1", sig(0), 1); p.see("s2", sig(1), 2);
    p.offerPortrait("p1", 1, std::vector<std::uint8_t>(12, 1), 2);
    p.offerPortrait("p2", 2, std::vector<std::uint8_t>(12, 2), 2);
    p.merge("p2", "p1");
    CHECK(!d.has("p2.ppm"));
    std::ifstream f(d.path + "/p1.ppm"); std::stringstream s; s << f.rdbuf();
    CHECK(s.str().back() == 2);
}

TEST(portrait_is_replaced_only_by_a_better_one) {
    Dir d; People p(d.path);
    p.see("s1", sig(0), 1);
    p.offerPortrait("p1", 5, std::vector<std::uint8_t>(12, 5), 2);
    p.offerPortrait("p1", 4, std::vector<std::uint8_t>(12, 4), 2);
    std::ifstream f(d.path + "/p1.ppm"); std::stringstream s; s << f.rdbuf();
    CHECK(s.str().back() == 5);
    CHECK_THROWS(p.offerPortrait("p1", 9, std::vector<std::uint8_t>(11), 2), std::invalid_argument);
}

TEST(remove_leaves_nothing_behind) {
    Dir d; People p(d.path);
    p.see("s1", sig(0), 1);
    p.setName("p1", "Secret");
    p.offerPortrait("p1", 1, std::vector<std::uint8_t>(12, 1), 2);
    p.remove("p1");
    CHECK(p.all().empty() && !d.has("p1.ppm"));
    CHECK(d.text().find("Secret") == std::string::npos && d.text().find("sum") == std::string::npos);
    CHECK_THROWS(p.remove("p1"), std::invalid_argument);
}

TEST(files_are_private) {
    Dir d;
    mkdir(d.path.c_str(), 0755);
    People p(d.path);
    p.see("s1", sig(0), 1);
    p.offerPortrait("p1", 1, std::vector<std::uint8_t>(12, 1), 2);
    CHECK(d.mode("people.txt") == 0600 && d.mode("p1.ppm") == 0600 && d.mode(".") == 0700);
}

TEST(bad_input_is_refused) {
    Dir d; People p(d.path);
    p.see("s1", sig(0), 1);
    CHECK_THROWS(p.setName("p1", "a\nperson p9 1 1 1 0 0 0"), std::invalid_argument);
    CHECK_THROWS(p.setName("p1", std::string(61, 'x')), std::invalid_argument);
    CHECK_THROWS(p.setHeight("p1", 3), std::invalid_argument);
    CHECK_THROWS(p.setHeight("p1", std::nan("")), std::invalid_argument);
    CHECK_THROWS(p.setName("p7", "x"), std::invalid_argument);
}

TEST(damaged_file_is_reported_and_left_alone) {
    Dir d;
    { People p(d.path); p.see("s1", sig(0), 1); }
    const std::string whole = d.text();
    for (std::size_t cut : {whole.size() - 4, whole.size() / 2, std::size_t(5)}) {
        { std::ofstream f(d.path + "/people.txt"); f << whole.substr(0, cut); }
        CHECK_THROWS(People(d.path), std::runtime_error);
        CHECK(d.text() == whole.substr(0, cut));
    }
}

// ---- crossings store ----

namespace {
gait::Walk walk(const std::string& segment, const std::string& person, std::int64_t ms = 0) {
    gait::Walk w;
    w.segment = segment;
    w.number = 1;
    w.milliseconds = ms;
    w.person = person;
    w.direction = gait::WalkingDirection::RightToLeft;
    w.speed = 1.0 / 3;
    w.cycles = {{gait::Side::Left, 0.1, 0.7, 0.4, 1.0 / 7}, {gait::Side::Right, 0.6, 0.8, 0.3, std::nullopt}};
    return w;
}
// p1 and p2, confirmed at `at`.
void twoPeople(People& p, std::int64_t at = 1000) {
    for (int i = 0; i < 3; ++i) {
        p.see("a" + std::to_string(i), sig(0), at + i);
        p.see("b" + std::to_string(i), sig(1), at + i);
    }
}
std::string storeText(const Dir& d) { std::ifstream f(d.path + "/crossings.txt"); std::stringstream s; s << f.rdbuf(); return s.str(); }
}  // namespace

TEST(store_keeps_every_number_and_is_private) {
    Dir d; People p(d.path); twoPeople(p);
    people::CrossingStore(d.path).add("s1", {walk("s1", "p1", 1795624460426LL), walk("s1", "")}, &p);
    const people::CrossingStore again(d.path);
    CHECK(again.all().size() == 2 && d.mode("crossings.txt") == 0600);
    const gait::Walk& w = again.all()[0];
    CHECK(w.segment == "s1" && w.number == 1 && w.milliseconds == 1795624460426LL && w.person == "p1" && w.direction == gait::WalkingDirection::RightToLeft);
    CHECK(w.speed == 1.0 / 3 && w.cycles.size() == 2 && w.cycles[0].side == gait::Side::Left && w.cycles[1].side == gait::Side::Right);
    CHECK(w.cycles[0].heelStrikeSeconds == 0.1 && w.cycles[0].stanceSeconds == 0.7 && w.cycles[0].swingSeconds == 0.4);
    CHECK(w.cycles[0].doubleSupportSeconds == 1.0 / 7 && !w.cycles[1].doubleSupportSeconds);
    CHECK(again.all()[1].person.empty());
    CHECK(storeText(d).find("p1.ppm") == std::string::npos);
}

TEST(store_replaces_a_segment_analysed_again) {
    Dir d; People p(d.path); twoPeople(p);
    people::CrossingStore s(d.path);
    s.add("s1", {walk("s1", "p1"), walk("s1", "p1")}, &p);
    s.add("s2", {walk("s2", "p1")}, &p);
    s.add("s1", {walk("s1", "p1")}, &p);
    CHECK(s.all().size() == 2 && people::CrossingStore(d.path).all().size() == 2);
    s.add("s1", {}, &p);
    CHECK(people::CrossingStore(d.path).all().size() == 1);
}

TEST(store_follows_merges) {
    Dir d; People p(d.path); twoPeople(p);
    people::CrossingStore s(d.path);
    s.add("s1", {walk("s1", "p1")}, &p);
    s.add("s2", {walk("s2", "p2")}, &p);
    p.merge("p2", "p1");
    s.add("s3", {walk("s3", "")}, &p);
    CHECK(s.all().size() == 3);
    const auto all = people::scores(p, s, gait::kNoLimit);
    CHECK(all.size() == 1 && all[0].id == "p1" && all[0].crossings == 2);
}

TEST(store_drops_rows_of_removed_people) {
    Dir d; People p(d.path); twoPeople(p);
    people::CrossingStore s(d.path);
    s.add("s1", {walk("s1", "p1")}, &p);
    s.add("s2", {walk("s2", "p2")}, &p);
    s.add("s3", {walk("s3", "")}, &p);
    p.remove("p2");
    CHECK(s.resolved(p).size() == 2);  // hidden at once, gone from the file at the next add
    s.add("s4", {walk("s4", "p1")}, &p);
    CHECK(s.all().size() == 3 && storeText(d).find(" p2 ") == std::string::npos);
}

TEST(store_drops_rows_of_expired_people) {
    Dir d; People p(d.path); twoPeople(p);
    people::CrossingStore s(d.path);
    s.add("s1", {walk("s1", "p1")}, &p);
    s.add("s2", {walk("s2", "p2")}, &p);
    p.setName("p1", "x");
    p.see("late", sig(2), 1000 + 8 * kDay);  // p2 has no name and goes
    s.add("s3", {walk("s3", "p3")}, &p);
    CHECK(s.all().size() == 2 && s.all()[0].person == "p1");
}

TEST(store_drops_nothing_while_people_are_off) {
    Dir d; People p(d.path); twoPeople(p);
    people::CrossingStore s(d.path);
    s.add("s1", {walk("s1", "p1")}, &p);
    s.add("s2", {walk("s2", "")}, nullptr);
    CHECK(s.all().size() == 2 && s.all()[0].person == "p1");
}

TEST(scores_only_of_confirmed_people_who_are_not_ignored) {
    Dir d; People p(d.path); twoPeople(p);
    p.see("c0", sig(2), 1000);  // p3, one segment
    people::CrossingStore s(d.path);
    s.add("s1", {walk("s1", "p1")}, &p);
    s.add("s2", {walk("s2", "p2")}, &p);
    s.add("s3", {walk("s3", "p3")}, &p);
    p.setIgnored("p2", true);
    CHECK(people::scores(p, s, gait::kNoLimit).size() == 1);
    p.setIgnored("p2", false);
    p.see("c1", sig(2), 1001);
    p.see("c2", sig(2), 1002);  // confirmed now; the earlier walk counts
    const auto all = people::scores(p, s, gait::kNoLimit);
    CHECK(all.size() == 3 && all[1].crossings == 1 && all[2].id == "p3" && all[2].crossings == 1);
    CHECK(people::scores(p, s, 0)[0].waiting == 1);
}

TEST(damaged_store_is_reported_and_left_alone) {
    Dir d; People p(d.path); twoPeople(p);
    people::CrossingStore(d.path).add("s1", {walk("s1", "p1"), walk("s1", "")}, &p);
    const std::string whole = storeText(d);
    std::vector<std::string> broken{"", whole + "row", whole.substr(0, whole.size() - 4), whole.substr(0, whole.size() / 2)};
    std::string t = whole;
    t.replace(t.find(" R "), 3, " X ");
    broken.push_back(t);
    for (const char* bad : {"nan", "inf", "0x1.8zp+0", "-"}) {  // in place of the first number, the speed
        t = whole;
        const std::size_t at = t.find("0x");
        t.replace(at, t.find(' ', at) - at, bad);
        broken.push_back(t);
    }
    for (const std::string& b : broken) {
        { std::ofstream f(d.path + "/crossings.txt"); f << b; }
        CHECK_THROWS(people::CrossingStore(d.path), std::runtime_error);
        CHECK(storeText(d) == b);
    }
}

TEST(store_stays_as_it_was_if_it_cannot_be_written) {
    Dir d; People p(d.path); twoPeople(p);
    people::CrossingStore s(d.path);
    s.add("s1", {walk("s1", "p1")}, &p);
    mkdir((d.path + "/crossings.txt.part").c_str(), 0700);  // a directory in the way
    CHECK_THROWS(s.add("s2", {walk("s2", "p1")}, &p), std::runtime_error);
    rmdir((d.path + "/crossings.txt.part").c_str());
    CHECK(s.all().size() == 1 && people::CrossingStore(d.path).all().size() == 1);
    CHECK_THROWS(s.add("s3", {walk("s2", "p1")}, &p), std::invalid_argument);
}

TEST(height_reaches_the_score) {
    Dir d; People p(d.path); twoPeople(p);
    people::CrossingStore s(d.path);
    for (int i = 0; i < 40; ++i) {
        const std::string n = "s" + std::to_string(i);
        gait::Walk w = walk(n, "p1", i * 3600000LL);
        w.speed = (i < 20 ? 0.40 : 0.322) + (i % 2 ? 0.01 : -0.01);
        s.add(n, {w}, &p);
    }
    const auto count = [&] {
        const auto all = people::scores(p, s, gait::kNoLimit);
        std::size_t n = 0;
        for (const auto& c : all[0].cells) n += c.changes.size();
        return n;
    };
    CHECK(count() == 0);
    p.setHeight("p1", 1.7);
    CHECK(count() == 1);
}

// ---- the service behind /dev/gait (step 11) ----

namespace {
people::SegmentRequest request(const std::string& segment, std::int64_t seconds, const Signature* signature, int walks = 1) {
    people::SegmentRequest r;
    r.segment = segment;
    r.seconds = seconds;
    if (signature) r.signature = *signature;
    for (int k = 0; k < walks; ++k) {
        gait::Walk w = walk(segment, "", seconds * 1000 + k);
        w.number = k + 1;
        r.walks.push_back(w);
    }
    return r;
}
std::string rows(const std::vector<gait::Walk>& all) {
    std::string o;
    for (const gait::Walk& w : all) o += people::rowText(w) + "\n";
    return o;
}
struct SegDir {
    std::string path;
    SegDir() { char t[] = "/tmp/seg_testXXXXXX"; path = mkdtemp(t); }
    ~SegDir() {
        if (DIR* d = opendir(path.c_str())) {
            while (dirent* e = readdir(d)) unlink((path + "/" + e->d_name).c_str());
            closedir(d);
        }
        rmdir(path.c_str());
    }
    void touch(const std::string& f) const { std::ofstream(path + "/" + f) << "x"; }
};
}  // namespace

TEST(segment_seconds_from_the_name) {
    CHECK(people::segmentSeconds("seg_20261126_025952_7") == 1795661992LL);
    CHECK(people::segmentSeconds("seg_20240229_000000_1.mkv.part") == 1709164800LL);
    CHECK(people::segmentSeconds("seg_20261326_025952_7") == -1);
    CHECK(people::segmentSeconds("s1") == -1);
}

TEST(segment_message_comes_back_exactly) {
    Signature g = sig(3, 0.6f, 9);
    g[5] = 1.0f / 3;
    people::SegmentRequest r = request("seg_20261126_025952_7", 1795661992LL, &g, 2);
    r.walks[0].person = "p9";  // gait-analyse does not know the person; it is cleared
    r.portraitSide = 4;
    r.portraitQuality = 0.1f;
    for (int k = 0; k < 48; ++k) r.portrait.push_back(static_cast<std::uint8_t>(k * 5 + 7));
    const people::SegmentRequest back = people::decodeRequest(people::encode(r));
    CHECK(back.segment == r.segment && back.seconds == r.seconds);
    CHECK(back.signature && *back.signature == g);
    CHECK(back.portrait == r.portrait && back.portraitSide == 4 && back.portraitQuality == 0.1f);
    r.walks[0].person.clear();
    CHECK(rows(back.walks) == rows(r.walks));
    const people::SegmentRequest none = people::decodeRequest(people::encode(request("s1", 5, nullptr, 0)));
    CHECK(!none.signature && none.portrait.empty() && none.walks.empty() && none.seconds == 5);
}

TEST(damaged_segment_message_is_refused) {
    const Signature g = sig(0);
    const std::string whole = people::encode(request("s1", 5, &g, 2));
    for (std::size_t cut : {whole.size() - 1, whole.size() - 5, whole.size() / 2, std::size_t(20), std::size_t(0)})
        CHECK_THROWS(people::decodeRequest(whole.substr(0, cut)), std::invalid_argument);
    std::string other = whole;
    other.replace(other.find("row s1"), 6, "row s2");
    CHECK_THROWS(people::decodeRequest(other), std::invalid_argument);
    CHECK_THROWS(people::decodeRequest(whole + "row s1 1 0 - L 0x1p+0 0\n"), std::invalid_argument);
    people::SegmentRequest bad = request("two words", 5, nullptr, 0);
    CHECK_THROWS(people::encode(bad), std::invalid_argument);
}

TEST(segment_reply_comes_back) {
    people::SegmentReply r;
    r.found = true;
    r.sighting = {"p12", 0.7f, false, true};
    r.faceError = "line one\nline two";
    const people::SegmentReply back = people::decodeReply(people::encode(r));
    CHECK(back.found && back.sighting.id == "p12" && back.sighting.similarity == 0.7f && !back.sighting.isNew && back.sighting.confirmed);
    CHECK(back.faceError == "line one line two" && back.scoreError.empty());
    const people::SegmentReply none = people::decodeReply(people::encode(people::SegmentReply()));
    CHECK(!none.found && none.faceError.empty());
    CHECK_THROWS(people::decodeReply("GAITREPLY 1\nperson -\n"), std::invalid_argument);
}

// The service must leave exactly the files gait-analyse left when it did the work itself.
TEST(service_does_what_gait_analyse_did) {
    Dir direct, served;
    SegDir segs;
    People p(direct.path);
    people::CrossingStore s(direct.path);
    people::Service service(served.path, segs.path);
    const Signature a = sig(0), b = sig(1), a2 = sig(0, 0.9f);
    struct Step { const char* segment; const Signature* face; int walks; };
    const Step steps[] = {{"s1", &a, 1}, {"s2", &b, 2}, {"s3", nullptr, 1}, {"s4", &a2, 0}, {"s5", &a, 1}, {"s6", &b, 1}, {"s7", &b, 1}};
    std::int64_t t = 1000;
    for (const Step& st : steps) {
        people::SegmentRequest r = request(st.segment, t, st.face, st.walks);
        r.portraitSide = 1;
        r.portraitQuality = static_cast<float>(t % 7);
        r.portrait = {1, 2, static_cast<std::uint8_t>(t)};
        const people::SegmentReply got = service.segment(people::decodeRequest(people::encode(r)));
        // the old way
        std::string id;
        if (st.face) {
            const people::Sighting want = p.see(st.segment, *st.face, t);
            p.offerPortrait(want.id, r.portraitQuality, r.portrait, 1);
            CHECK(got.found && got.sighting.id == want.id && got.sighting.similarity == want.similarity && got.sighting.confirmed == want.confirmed);
            id = want.id;
        } else {
            CHECK(!got.found);
        }
        std::vector<gait::Walk> walks = r.walks;
        for (gait::Walk& w : walks) w.person = id;
        if (!walks.empty()) s.add(st.segment, walks, &p);
        CHECK(got.faceError.empty() && got.scoreError.empty());
        t += 600;
    }
    CHECK(direct.text() == served.text());
    CHECK(storeText(direct) == storeText(served));
    CHECK(direct.has("p1.ppm") && served.has("p1.ppm") && served.mode("crossings.txt") == 0600);
    CHECK(service.version() == 7);
}

TEST(service_segment_sent_again_changes_nothing) {
    Dir d;
    SegDir segs;
    people::Service service(d.path, segs.path);
    const Signature a = sig(0);
    const people::SegmentRequest r = request("s1", 1000, &a, 2);
    const people::SegmentReply first = service.segment(r);
    const std::string peopleText = d.text(), store = storeText(d);
    // as after a restart of gait-resmgr between saving and replying
    people::Service again(d.path, segs.path);
    const people::SegmentReply second = again.segment(r);
    CHECK(second.found && second.sighting.id == first.sighting.id && second.sighting.isNew == first.sighting.isNew);
    CHECK(d.text() == peopleText && storeText(d) == store);
}

TEST(service_commands) {
    Dir d;
    SegDir segs;
    people::Service service(d.path, segs.path);
    const Signature a = sig(0), b = sig(1);
    for (int i = 0; i < 3; ++i) {
        service.segment(request("a" + std::to_string(i), 1000 + i, &a));
        service.segment(request("b" + std::to_string(i), 1000 + i, &b));
    }
    const long v = service.version();
    CHECK(service.command("name p1   Ada  Lovelace \n") == "");
    CHECK(service.command("height p1 1.65") == "");
    CHECK(service.command("ignore p2") == "");
    CHECK(service.command("unignore p2") == "");
    CHECK(service.version() == v + 4);
    People back(d.path);
    // exactly what the command read: QNX's strtod("1.65") may differ from the literal 1.65
    CHECK(back.find("p1")->name == "Ada  Lovelace" && back.find("p1")->heightMetres == std::strtod("1.65", nullptr) && !back.find("p2")->ignored);
    CHECK(service.peopleJson().find("\"name\":\"Ada  Lovelace\"") != std::string::npos);
    // refused, and nothing changes
    CHECK(service.command("name p7 X") == "no such person: p7");
    CHECK(service.command("height p1 3") != "");
    CHECK(service.command("height p1 tall") == "usage: height ID METRES");
    CHECK(service.command("ignore") == "usage: ignore ID");
    CHECK(service.command("merge p1") == "usage: merge FROM INTO");
    CHECK(service.command("name p1 A\nremove p1") == "one command per write");
    CHECK(service.command("rename p1 X").rfind("unknown command", 0) == 0);
    CHECK(service.command("name p1 tab\there") == "control character in name");
    CHECK(service.version() == v + 4);
    CHECK(service.scoredIds() == (std::vector<std::string>{"p1", "p2"}));
    CHECK(service.command("merge p2 p1") == "");
    CHECK(service.scoredIds() == std::vector<std::string>{"p1"});
    CHECK(!service.personJson("p2", 0) && service.personJson("p1", 0));
    CHECK(!service.trendJson("p2", 0) && service.trendJson("p1", 0) && !service.trendJson("p9", 0));
    CHECK(service.command("remove p1") == "" && service.scoredIds().empty());
    CHECK(service.scoresJson(0) == "[]\n");
}

TEST(service_scores_are_score_report_s) {
    Dir d;
    SegDir segs;
    people::Service service(d.path, segs.path);
    const Signature a = sig(0);
    for (int i = 0; i < 25; ++i) service.segment(request("s" + std::to_string(i), 1000 + i * 3600, &a));
    People p(d.path);
    people::CrossingStore s(d.path);
    const auto all = people::scores(p, s, gait::kNoLimit);
    CHECK(all.size() == 1);
    CHECK(service.scoresJson(gait::kNoLimit) == "[" + people::scoreJson(all[0]) + "]\n");
    CHECK(*service.personJson("p1", gait::kNoLimit) == people::scoreJson(all[0]) + "\n");
    // the trend: ids and numbers, one point per bout, the scores unchanged by it
    const std::string t = *service.trendJson("p1", gait::kNoLimit);
    CHECK(t == people::trendJson(all[0]) + "\n");
    CHECK(t.rfind("{\"id\":\"p1\",\"crossings\":", 0) == 0 && t.find("\"points\":[{\"ms\":") != std::string::npos && t.find("\"part\":\"baseline\"") != std::string::npos);
    std::size_t points = 0, crossings = 0;
    for (const gait::ScoreCell& c : all[0].cells) {
        points += c.points.size();
        for (const gait::TrendPoint& x : c.points) crossings += static_cast<std::size_t>(x.crossings);
    }
    CHECK(points > 0 && crossings == static_cast<std::size_t>(all[0].crossings - all[0].waiting));
    std::size_t found = 0;
    for (std::size_t at = t.find("\"ms\":"); at != std::string::npos; at = t.find("\"ms\":", at + 1)) ++found;
    CHECK(found == points);
    CHECK(service.trendJson("p1", 0)->find("\"points\":[]") != std::string::npos);  // nothing settled yet
}

TEST(service_settled_until) {
    Dir d;
    SegDir segs;
    people::Service service(d.path, segs.path);
    const std::int64_t now = 1795670000000LL;
    CHECK(service.settledUntil(now) == now);
    segs.touch("seg_20261126_025952_7.csv");
    segs.touch("seg_20261126_025952_7.json");
    segs.touch("seg_20261126_031818_9.csv");   // not analysed yet
    CHECK(service.settledUntil(now) == people::segmentSeconds("seg_20261126_031818_9") * 1000);
    segs.touch("seg_20261126_025000_1.mkv.part");  // still being recorded
    CHECK(service.settledUntil(now) == people::segmentSeconds("seg_20261126_025000_1") * 1000);
    CHECK(service.settledUntil(1000) == 1000);
    CHECK(service.status(now).find("settled until 2026-11-26 02:50:00 UTC") != std::string::npos);
    people::Service nowhere(d.path, segs.path + "/missing");
    CHECK(nowhere.settledUntil(now) == now);
}

TEST(service_serves_pictures_as_stored) {
    Dir d;
    SegDir segs;
    people::Service service(d.path, segs.path);
    const Signature a = sig(0), b = sig(1), c = sig(2);
    people::SegmentRequest r = request("a1", 1000, &a);
    r.portraitSide = 2;
    r.portraitQuality = 0.5f;
    r.portrait = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 255};
    service.segment(r);
    r = request("b1", 1010, &b);
    r.portraitSide = 1;
    r.portraitQuality = 0.9f;
    r.portrait = {'\n', 'P', '6'};
    service.segment(r);
    service.segment(request("c1", 1020, &c));  // a face, but no picture
    CHECK(service.pictureIds() == (std::vector<std::string>{"p1", "p2"}));
    const std::string want = std::string("P6\n2 2\n255\n") + std::string("\0\1\2\3\4\5\6\7\x08\x09\x0a\xff", 12);
    CHECK(service.picture("p1") && *service.picture("p1") == want);
    std::ifstream f(d.path + "/p1.ppm", std::ios::binary);
    std::stringstream stored;
    stored << f.rdbuf();
    CHECK(stored.str() == want);
    CHECK(*service.picture("p2") == std::string("P6\n1 1\n255\n\nP6"));
    CHECK(!service.picture("p3") && !service.picture("p9") && !service.picture("../people") && !service.picture(""));
    CHECK(service.peopleJson().find("\"id\":\"p3\",\"name\":\"\",\"heightMetres\":0,\"ignored\":false,\"confirmed\":false,\"picture\":false") != std::string::npos);
    CHECK(service.peopleJson().find("\"id\":\"p1\",\"name\":\"\",\"heightMetres\":0,\"ignored\":false,\"confirmed\":false,\"picture\":true") != std::string::npos);
    // p2's picture is better, so it moves to p1; the old id has none
    CHECK(service.command("merge p2 p1") == "");
    CHECK(service.pictureIds() == std::vector<std::string>{"p1"});
    CHECK(*service.picture("p1") == std::string("P6\n1 1\n255\n\nP6") && !service.picture("p2"));
    CHECK(service.command("remove p1") == "" && service.pictureIds().empty() && !service.picture("p1"));
}

TEST(service_with_damaged_people_file_still_stores_crossings) {
    Dir d;
    SegDir segs;
    { People p(d.path); p.see("s0", sig(0), 1); }
    { std::ofstream f(d.path + "/people.txt"); f << "GAITPEOPLE 1\nbroken"; }
    people::Service service(d.path, segs.path);
    CHECK(service.status(0).rfind("people off: ", 0) == 0);
    const Signature a = sig(0);
    const people::SegmentReply r = service.segment(request("s1", 1000, &a));
    CHECK(!r.found && r.faceError.rfind("people off: ", 0) == 0 && r.scoreError.empty());
    CHECK(people::CrossingStore(d.path).all().size() == 1);
    CHECK(service.command("name p1 X").rfind("people off: ", 0) == 0);
    CHECK(service.peopleJson() == "[]\n" && service.scoresJson(0) == "[]\n");
    CHECK(service.pictureIds().empty() && !service.picture("p1"));
}

int main() { return check::runAll(); }
