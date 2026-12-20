#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ui/work_stretch.h"

namespace ws = hanabi::stretch;
using K = ws::Kind;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

static ws::Block block(const std::vector<K>& v, std::size_t lo) {
    return ws::block_at(lo, v.size(), [&](std::size_t i) { return v[i]; });
}

int main() {
    std::printf("=== test_work_stretch ===\n");
    {
        const std::vector<K> v{K::Step, K::Step, K::Step, K::Step, K::Boundary};
        const ws::Block b = block(v, 0);
        CHECK(b.lo == 0 && b.hi == 4 && b.runs == 1 && b.items == 1);
        CHECK(!ws::folds(b, v.size(), false));
    }
    {
        const std::vector<K> v{K::Step, K::Step, K::Done, K::Step, K::Boundary, K::Step};
        const ws::Block b = block(v, 0);
        CHECK(b.hi == 4 && b.runs == 2 && b.items == 3);
        CHECK(ws::folds(b, v.size(), false));
        CHECK(block(v, 5).runs == 1 && !ws::folds(block(v, 5), v.size(), false));
    }
    {
        const std::vector<K> v{K::Wake, K::Step, K::Boundary};
        CHECK(ws::folds(block(v, 0), v.size(), false));
        const std::vector<K> w{K::Wake, K::Thinking, K::Boundary};
        CHECK(!ws::folds(block(w, 0), w.size(), false));
    }
    {
        const std::vector<K> v{K::Boundary, K::Step, K::Wake, K::Step};
        CHECK(block(v, 0).empty());
        const ws::Block b = block(v, 1);
        CHECK(b.lo == 1 && b.hi == 4 && b.runs == 2 && b.items == 3);
    }
    {
        const std::vector<K> v{K::Boundary, K::Wake, K::Step, K::Step, K::Done, K::Step};
        const ws::Block b = block(v, 1);
        CHECK(b.hi == 6);
        CHECK(!ws::folds(b, v.size(), true));
        CHECK(ws::folds(b, v.size(), false));
        const std::vector<K> w{K::Boundary, K::Wake, K::Step, K::Done, K::Step, K::Boundary};
        CHECK(ws::folds(block(w, 1), w.size(), true));
    }
    CHECK(ws::duration_label(0) == "0s");
    CHECK(ws::duration_label(42'000) == "42s");
    CHECK(ws::duration_label(252'000) == "4m 12s");
    CHECK(ws::duration_label(44'100'000) == "12h 15m");
    CHECK(ws::duration_label(3'600'000) == "1h");
    {
        ws::Facts f;
        f.runs = 15; f.steps = 61; f.wakes = 14; f.active_ms = 252'000; f.span_ms = 44'100'000;
        CHECK(ws::summary(f) == "Worked for 4m 12s across 12h 15m \xe2\x80\x94 14 wakes \xc2\xb7 15 runs \xc2\xb7 61 steps");
        f.errors = 1;
        CHECK(ws::summary(f).ends_with("61 steps \xc2\xb7 1 error"));
        ws::Facts g;
        g.runs = 1; g.steps = 1; g.span_ms = 5'000;
        CHECK(ws::summary(g) == "Worked for 5s \xe2\x80\x94 1 run \xc2\xb7 1 step");
        ws::Facts h;
        h.runs = 2; h.steps = 3;
        CHECK(ws::summary(h) == "Worked \xe2\x80\x94 2 runs \xc2\xb7 3 steps");
        ws::Facts onlyWakes;
        onlyWakes.wakes = 3;
        CHECK(ws::line(onlyWakes) == "Woke up 3 times");
        // The header counts wake rows, never runs. A run is a group of
        // tool rows -- a thought splits one hourly run in two, and the
        // first run may be the one the reader asked for -- so flooring
        // wakes at runs invented wakes on screen: this stretch has 14
        // wake rows and says 14, however many runs stand beside them.
        CHECK(ws::line(f).starts_with("Woke up 14 times"));
        ws::Facts split;
        split.runs = 3; split.steps = 5; split.wakes = 2;
        split.span_ms = 4'860'000;
        CHECK(ws::line(split) ==
              "Woke up 2 times across 1h 21m \xe2\x80\x94 3 runs \xc2\xb7 5 steps");
        // No wake row, no wake sentence, even with nothing else to say.
        ws::Facts none;
        CHECK(ws::wake_header(none).empty());
    }

    {
        // The live run the film caught: thinking at -80s, a read and an
        // edit that settled, a command that started at -64s and hasn't.
        // On its own the run is working and its clock runs from its first
        // row; once a reply lands below it the header closes through the
        // moment the last call started. Summing calls said 1m 10s in both
        // frames, which was wrong twice.
        ws::Facts f;
        f.runs = 1; f.steps = 4; f.errors = 1;
        f.active_ms = 70'000; f.streaming = true; f.has_running = true;
        f.first_ms = 0; f.last_start_ms = 16'000; f.now_ms = 80'000;
        // first_ms 0 is "no stamp" in the facts, so the fixture stands on
        // a real instant the way a transcript does.
        f.first_ms = 1'000'000; f.last_start_ms += f.first_ms; f.now_ms += f.first_ms;
        CHECK(ws::run_line(f) == "Working for 1m 20s \xe2\x80\x94 4 steps \xc2\xb7 1 error");
        f.closed = true;
        CHECK(ws::run_line(f) == "Worked for 16s \xe2\x80\x94 4 steps \xc2\xb7 1 error");
        // A settled run keeps its active sum, boundary or not: an hour of
        // gaps between two quick calls isn't an hour of work.
        ws::Facts g;
        g.runs = 1; g.steps = 3; g.active_ms = 2'000; g.closed = true;
        g.first_ms = 1'000'000; g.last_start_ms = g.first_ms + 3'600'000;
        g.now_ms = g.last_start_ms + 60'000;
        CHECK(ws::run_line(g) == "Worked for 2s \xe2\x80\x94 3 steps");
        // A closed wait isn't waiting any more.
        g.waiting_ms = 90'000;
        CHECK(ws::run_line(g).starts_with("Worked"));
        g.closed = false;
        CHECK(ws::run_line(g).starts_with("Waiting"));
    }

    if (failures == 0) std::printf("OK\n");
    else std::printf("%d FAILURE(S)\n", failures);
    return failures == 0 ? 0 : 1;
}
