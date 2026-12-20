#pragma once

// The click sweep's clock: one whole UI step, from the moment the scripted
// harness has injected the input to the end of the work that lands after
// the frame.
//
// The frame the profiler reports is not that step. The resize stall of
// 2026-12-20 hid half its cost after frame_end(), in catalog work no frame
// number could see (docs/perf/RESIZE.md), so a sweep that stopped its clock
// at end_drawing would certify the same defect in a new place. The marks
// here are, in order:
//
//   step_begin   the loop starts a step (harness dispatch included)
//   boundary     the harness has injected this frame's input; the app's
//                own systems start here, so a click_ui lookup over the
//                entity collection is the harness's milliseconds, not
//                the app's
//   systems_end  SystemManager::run returned
//   frame_end    end_drawing / end_frame returned
//   step_end     the post-frame catalog, menu pump and notification work
//                are done; this is the number a person waits for
//
// Thread CPU is the headline, for prof.h's reason: wall time on a shared
// Mac measures the machine. Wall rides along, because a step that blocks
// on a lock or a file is cheap in CPU and slow to a person, and the gap
// between the two is how that shows up.
//
// A script arms a label with perf_begin and closes it with perf_end (both
// in ecs/e2e_commands.h). The command frame itself is never measured: the
// handler runs inside a frame that is already rendering the old state, so
// the label takes effect at the next step boundary. Nothing is measured,
// allocated or printed while no label is armed.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "prof.h"

namespace hanabi::click_sweep {

struct State {
    std::string label;         // armed for the steps being measured
    std::string pending;       // takes effect at the next step boundary
    bool has_pending = false;
    int step = 0;
    // Marks for the step in flight.
    unsigned long long cpu_begin = 0, cpu_boundary = 0, cpu_systems = 0,
                       cpu_frame = 0;
    std::chrono::steady_clock::time_point wall_begin{}, wall_boundary{};
    unsigned long long allocs_boundary = 0;
    prof::Snapshot zones_boundary;
    bool in_step = false;
};

inline State& state() {
    static State s;
    return s;
}

inline bool armed() { return !state().label.empty(); }

// perf_begin / perf_end. Both land at the next boundary, so perf_end's own
// frame -- an ordinary frame with no input in it -- is not in the window.
inline void arm(std::string label) {
    state().pending = std::move(label);
    state().has_pending = true;
}
inline void disarm() { arm(std::string()); }

inline void step_begin() {
    State& s = state();
    if (s.has_pending) {
        s.label = std::move(s.pending);
        s.pending.clear();
        s.has_pending = false;
        s.step = 0;
    }
    if (s.label.empty()) return;
    s.in_step = true;
    s.cpu_boundary = s.cpu_systems = s.cpu_frame = 0;
    s.cpu_begin = prof::cpu_nanos();
    s.wall_begin = std::chrono::steady_clock::now();
}

// The harness is done injecting; the app starts. The zone snapshot goes
// before the timestamp, so copying the profiler's table is charged to the
// harness side of the line rather than to the app.
inline void boundary() {
    State& s = state();
    if (!s.in_step) return;
    s.zones_boundary = prof::snapshot();
    s.allocs_boundary = prof::alloc_count();
    s.wall_boundary = std::chrono::steady_clock::now();
    s.cpu_boundary = prof::cpu_nanos();
}

// A callback the frame policy declined to render is not a step.
inline void cancel() { state().in_step = false; }

inline void systems_end() {
    if (state().in_step) state().cpu_systems = prof::cpu_nanos();
}
inline void frame_end() {
    if (state().in_step) state().cpu_frame = prof::cpu_nanos();
}

inline void step_end() {
    State& s = state();
    if (!s.in_step) return;
    const unsigned long long cpu_end = prof::cpu_nanos();
    const auto wall_end = std::chrono::steady_clock::now();
    s.in_step = false;
    if (s.has_pending) return;  // perf_end's own frame: no input in it
    if (s.cpu_boundary == 0) return;  // no boundary system: not a scripted run
    if (s.cpu_systems == 0) s.cpu_systems = s.cpu_boundary;
    if (s.cpu_frame == 0) s.cpu_frame = s.cpu_systems;
    const auto ms = [](unsigned long long a, unsigned long long b) {
        return static_cast<double>(b >= a ? b - a : 0) / 1.0e6;
    };
    // Zones and counters the app moved in this step. Counters carry no
    // time, so prof::since sorts them last; ask for enough rows that a
    // scan_rebuild beside the timed phases still reaches the line.
    std::string zones = prof::zones_line(prof::since(s.zones_boundary, 24));
    for (char& c : zones)
        if (c == ' ') c = ',';
    std::printf("[click-sweep] label=%s step=%d cpu_ms=%.3f wall_ms=%.3f "
                "systems_ms=%.3f end_ms=%.3f post_ms=%.3f pre_ms=%.3f "
                "allocs=%llu zones=%s\n",
                s.label.c_str(), s.step, ms(s.cpu_boundary, cpu_end),
                std::chrono::duration<double, std::milli>(wall_end - s.wall_boundary)
                    .count(),
                ms(s.cpu_boundary, s.cpu_systems), ms(s.cpu_systems, s.cpu_frame),
                ms(s.cpu_frame, cpu_end), ms(s.cpu_begin, s.cpu_boundary),
                prof::alloc_count() - s.allocs_boundary,
                zones.empty() ? "-" : zones.c_str());
    std::fflush(stdout);
    ++s.step;
}

// The gate's known-bad: HANABI_CLICK_SWEEP_PLANT_MS burns that much thread
// CPU after the frame, where the resize stall lived. Test build only, and
// only inside a measured window, so the selftest proves the clock covers
// the post-frame work rather than proving a sleep is slow.
inline void plant_if_asked() {
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
    if (!state().in_step) return;
    static const double plant = [] {
        const char* v = std::getenv("HANABI_CLICK_SWEEP_PLANT_MS");
        return v != nullptr && *v != '\0' ? std::atof(v) : 0.0;
    }();
    if (plant <= 0.0) return;
    const unsigned long long until =
        prof::cpu_nanos() + static_cast<unsigned long long>(plant * 1.0e6);
    volatile unsigned long long sink = 0;
    while (prof::cpu_nanos() < until) sink += 1;
#else
    return;
#endif
}

// Whether this process is the sweep. The headless loop runs the shipping
// post-frame work on every frame when it is, settle included, so the
// caches a click meets are the ones a launch would have left.
inline bool enabled() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_CLICK_SWEEP");
        return v != nullptr && *v != '\0' && std::string(v) != "0";
    }();
    return on;
}

}  // namespace hanabi::click_sweep

