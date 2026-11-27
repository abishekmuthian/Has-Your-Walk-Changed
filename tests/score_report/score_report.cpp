// score_report: the scores in a people directory, as JSON, by id (never a name).
// Reads only; People's constructor sets the directory's mode to 0700 as gait-analyse does.
//
// Usage: score_report DIR [--all] [--trend] [--settled-until MS]
//   --all            every id in DIR/crossings.txt as it is stored, without people.txt
//   --trend          the trend (/dev/gait/ID.trend's format) instead of the score
//   --settled-until  everything up to this time (ms since 1970) has been analysed; default: no limit
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <set>
#include <string>

#include "people/crossing_store.hpp"
#include "people/service.hpp"

int main(int argc, char** argv) {
    std::string dir;
    bool all = false, trend = false, ok = true;
    std::int64_t settled = gait::kNoLimit;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--all") == 0) all = true;
        else if (std::strcmp(argv[i], "--trend") == 0) trend = true;
        else if (std::strcmp(argv[i], "--settled-until") == 0 && i + 1 < argc) settled = std::atoll(argv[++i]);
        else if (argv[i][0] != '-' && dir.empty()) dir = argv[i];
        else ok = false;
    }
    if (!ok || dir.empty()) {
        std::fprintf(stderr, "usage: score_report DIR [--all] [--trend] [--settled-until MS]\n");
        return 2;
    }
    try {
        const people::CrossingStore store(dir);
        std::vector<gait::PersonScore> out;
        if (all) {
            std::set<std::string> ids;
            for (const gait::Walk& w : store.all())
                if (!w.person.empty()) ids.insert(w.person);
            for (const std::string& id : ids) out.push_back(gait::scorePerson(store.all(), id, settled));
        } else {
            out = people::scores(people::People(dir), store, settled);
        }
        std::printf("[");
        for (std::size_t k = 0; k < out.size(); ++k) {
            std::printf("%s", k ? ",\n" : "");
            std::fputs((trend ? people::trendJson(out[k]) : people::scoreJson(out[k])).c_str(), stdout);
        }
        std::printf("]\n");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "score_report: %s\n", e.what());
        return 1;
    }
    return 0;
}
