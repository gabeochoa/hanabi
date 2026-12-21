#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hanabi::stretch {

enum class Kind : std::uint8_t {
    Step,        // a tool call that belongs to a run (consecutive Steps are one run)
    Wake,        // the delivery that woke the session
    Thinking,
    Compaction,
    Done,        // a run's "completed" outcome with nothing to say
    Boundary,    // everything the reader must see: ends a stretch
};

inline bool routine(Kind k) { return k != Kind::Boundary; }

inline constexpr int kFloor = 2;

struct Block {
    std::size_t lo = 0, hi = 0;  // [lo, hi)
    int items = 0;
    int runs = 0;
    [[nodiscard]] bool empty() const { return hi <= lo; }
};

template <class KindAt>
Block block_at(std::size_t lo, std::size_t n, KindAt&& kind_at) {
    Block b;
    b.lo = lo;
    if (lo >= n || !routine(kind_at(lo))) {
        b.hi = lo;
        return b;
    }
    std::size_t e = lo;
    bool inRun = false;
    for (; e < n && routine(kind_at(e)); ++e) {
        const Kind k = kind_at(e);
        if (k == Kind::Step) {
            if (!inRun) {
                ++b.runs;
                ++b.items;
                inRun = true;
            }
        } else {
            inRun = false;
            ++b.items;
        }
    }
    b.hi = e;
    return b;
}

inline bool folds(const Block& b, std::size_t n, bool live_tail) {
    if (b.empty() || b.runs < 1 || b.items < kFloor) return false;
    if (live_tail && b.hi == n) return false;
    return true;
}

struct Facts {
    int runs = 0;
    int steps = 0;
    int wakes = 0;
    int attributed_wakes = 0;  // runs with a wake of their own
    int errors = 0;
    int cancelled = 0;
    std::int64_t active_ms = 0;   // run spans, waits excluded
    std::int64_t span_ms = 0;     // newest stamp minus oldest, wall clock
    std::int64_t waiting_ms = 0;  // age of an unfinished wait, 0 = not waiting
    bool streaming = false;
    // The run's own clock, as stamps rather than a sum somebody already
    // decided: where its first row stands, where its last call started,
    // and whether a boundary after it closed the header. run_line reads
    // these, because a live run and a settled one don't price time the
    // same way.
    std::int64_t first_ms = 0;
    std::int64_t last_start_ms = 0;
    std::int64_t now_ms = 0;
    bool closed = false;
    bool has_running = false;
};

inline std::string duration_label(std::int64_t ms) {
    if (ms <= 0) return "0s";
    const std::int64_t s = ms / 1000;
    if (s < 60) return std::to_string(s) + "s";
    const std::int64_t m = s / 60;
    if (m < 60) {
        const std::int64_t rs = s % 60;
        return std::to_string(m) + "m " + (rs < 10 ? "0" : "") +
               std::to_string(rs) + "s";
    }
    const std::int64_t h = m / 60;
    const std::int64_t rm = m % 60;
    if (h < 48) return rm ? std::to_string(h) + "h " + std::to_string(rm) + "m" : std::to_string(h) + "h";
    return std::to_string(h / 24) + "d " + std::to_string(h % 24) + "h";
}

inline std::string count(int n, const char* one, const char* many) {
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

inline std::string trouble(const Facts& f) {
    std::string out;
    if (f.errors > 0) out += " \xc2\xb7 " + count(f.errors, "error", "errors");
    if (f.cancelled > 0) out += " \xc2\xb7 " + std::to_string(f.cancelled) + " cancelled";
    return out;
}

// One run's header, in the tense it's actually in. A run inside an
// unfinished wait says "Waiting" with the wait's age, because claiming
// the run worked for that long would be a lie about a call that's asleep.
//
// Three clocks, and each one answers the question its state asks. A run
// that's still the newest thing in the thread is working, and its clock
// runs from its first row to now -- summing finished calls and the
// running call's age left out the thinking and the gaps, so a run a
// reader had watched for eighty seconds claimed seventy. A boundary
// after the run closes the header even when a call inside it never
// settled, the way the reference closes it once a reply lands below;
// that header runs through the moment its last call started, rather
// than inventing a duration for a call that has none. A run where
// everything settled keeps the active sum, which is what stops a
// stretch of hourly work claiming it worked all afternoon.
inline std::string run_line(const Facts& f) {
    if (f.waiting_ms > 0 && !f.closed)
        return "Waiting \xc2\xb7 " + duration_label(f.waiting_ms) + " \xe2\x80\x94 " +
               count(f.steps, "step", "steps") + trouble(f);
    const bool live = f.streaming && !f.closed;
    std::int64_t ms = 0;
    if (live && f.now_ms > f.first_ms && f.first_ms > 0)
        ms = f.now_ms - f.first_ms;
    else if (f.closed && f.has_running && f.last_start_ms > f.first_ms &&
             f.first_ms > 0)
        ms = f.last_start_ms - f.first_ms;
    else if (f.active_ms > 0)
        ms = f.active_ms;
    else
        ms = f.span_ms;
    std::string text = live ? "Working" : "Worked";
    if (ms > 0) text += " for " + duration_label(ms);
    return text + " \xe2\x80\x94 " + count(f.steps, "step", "steps") + trouble(f);
}

inline std::string summary(const Facts& f) {
    std::string text = f.streaming && !f.closed ? "Working" : "Worked";
    const bool haveActive = f.active_ms > 0;
    if (haveActive) text += " for " + duration_label(f.active_ms);
    if (f.span_ms > f.active_ms && f.span_ms > 0)
        text += std::string(haveActive ? " across " : " for ") + duration_label(f.span_ms);
    std::string counts;
    if (f.wakes > 0) counts += count(f.wakes, "wake", "wakes") + " \xc2\xb7 ";
    counts += count(f.runs, "run", "runs") + " \xc2\xb7 " + count(f.steps, "step", "steps");
    return text + " \xe2\x80\x94 " + counts + trouble(f);
}

// A stretch with wake rows reads as wakes, and it counts the wake rows
// it actually has. The run count isn't evidence of wakes the page didn't
// carry: a run here is a group of tool rows, so a thought between calls
// splits one hourly run in two, and the first run in a stretch may be
// the one the reader asked for. Flooring wakes at runs therefore told a
// reader "Woke up 3 times" over two wake rows. A wake the page didn't
// carry may well have happened, but nothing in these facts says so, and
// the header shouldn't either. "For N subagents" is earned only when
// every run has a wake attributed to it.
inline std::string wake_header(const Facts& f) {
    if (f.wakes == 0) return {};
    const int n = f.wakes;
    std::string text =
        f.runs > 0 && f.attributed_wakes >= f.runs
            ? "Woke up for " + count(n, "subagent", "subagents")
            : "Woke up " + count(n, "time", "times");
    if (!(f.streaming && !f.closed) && f.span_ms > 0) text += " across " + duration_label(f.span_ms);
    if (f.steps > 0)
        text += " \xe2\x80\x94 " + count(f.runs, "run", "runs") + " \xc2\xb7 " +
                count(f.steps, "step", "steps");
    text += trouble(f);
    if (f.streaming && !f.closed && f.active_ms > 0)
        text += " \xc2\xb7 working for " + duration_label(f.active_ms);
    return text;
}

inline std::string line(const Facts& f) {
    const std::string wakes = wake_header(f);
    if (!wakes.empty()) return wakes;
    // One ordinary run reads as the reference's header does, without a run
    // count or a wall-clock span nobody asked about.
    if (f.runs <= 1) return run_line(f);
    return summary(f);
}

}  // namespace hanabi::stretch
