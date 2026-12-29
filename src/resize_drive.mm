#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>
#import <MetalKit/MetalKit.h>
#import <objc/runtime.h>

#include "resize_drive.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <time.h>
#include <unistd.h>
#import <CoreGraphics/CoreGraphics.h>

#include <dlfcn.h>
#include <mach/mach.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <map>
#include <mutex>
#include <thread>

extern "C" unsigned metal_sync_draw_count(void);
extern "C" int metal_drive_one_frame(void);
extern "C" const void* sg_mtl_command_queue(void);

namespace {

// A sampler for the MAIN thread, from inside the process: `sample(1)` cannot
// examine this process on the build machine (sandboxed, no sudo), and
// Instruments is not on it. Every 2 ms a helper thread suspends the main
// thread, reads its ARM64 state, walks the frame-pointer chain, resumes it,
// and files the stack. dladdr names each frame by its nearest exported
// symbol -- exact for AppKit/Metal/QuartzCore, nearest-static for this
// binary. Enabled by HANABI_RESIZE_DRIVE_SAMPLE=1; the report is the top
// stacks by count, leaf first, and what fraction of samples the app's own
// frame accounted for.
struct Sampler {
    mach_port_t main_thread = MACH_PORT_NULL;
    std::thread worker;
    std::atomic<bool> stop{false};
    std::atomic<bool> in_app_frame{false};
    unsigned total = 0, in_frame = 0, failed = 0;

    std::map<uintptr_t, std::string> names;
    // Samples are written into storage RESERVED up front (kMaxSamples of
    // kDepth+2 words) while the main thread is suspended: no allocation,
    // no symbolization, no lock the suspended thread could hold. dladdr
    // and the string work happen in finish(), after the last resume.
    static constexpr std::size_t kDepth = 40;
    static constexpr std::size_t kMaxSamples = 20000;
    std::vector<uintptr_t> flat;       // [n, in_frame, pcs...] per sample
    std::size_t sample_count = 0;
    bool full = false;

    std::string name_of(uintptr_t pc) {
        auto it = names.find(pc);
        if (it != names.end()) return it->second;
        Dl_info info{};
        if (dladdr(reinterpret_cast<void*>(pc), &info) && info.dli_sname) {
            const char* img = info.dli_fname ? std::strrchr(info.dli_fname, '/') : nullptr;
            return std::string(img ? img + 1 : "?") + "`" + info.dli_sname;
        }
        char buf[32];
        std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(pc));
        return buf;
    }
    std::string named(uintptr_t pc) {
        auto it = names.find(pc);
        if (it == names.end()) it = names.emplace(pc, name_of(pc)).first;
        return it->second;
    }

    void take() {
        if (full) return;
        if (flat.size() + kDepth + 2 > flat.capacity()) { full = true; return; }
        if (thread_suspend(main_thread) != KERN_SUCCESS) { ++failed; return; }
        arm_thread_state64_t state{};
        mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
        uintptr_t pcs[kDepth];
        int n = 0;
        if (thread_get_state(main_thread, ARM_THREAD_STATE64, reinterpret_cast<thread_state_t>(&state), &count) == KERN_SUCCESS) {
            pcs[n++] = static_cast<uintptr_t>(arm_thread_state64_get_pc(state));
            uintptr_t fp = static_cast<uintptr_t>(arm_thread_state64_get_fp(state));
            uintptr_t lr = static_cast<uintptr_t>(arm_thread_state64_get_lr(state));
            if (lr) pcs[n++] = lr & 0x0000007fffffffffULL;
            // Frame pointers: [fp] = previous fp, [fp+8] = return address.
            for (int i = 0; i < 36 && fp && n < static_cast<int>(kDepth); ++i) {
                if (fp & 0xf) break;
                if (fp < 0x100000000ULL || fp > 0x0000800000000000ULL) break;
                const uintptr_t* f = reinterpret_cast<const uintptr_t*>(fp);
                const uintptr_t next = f[0];
                const uintptr_t ret = f[1] & 0x0000007fffffffffULL;
                if (!ret) break;
                if (n >= 2 && ret == pcs[n - 1]) { fp = next; continue; }
                pcs[n++] = ret;
                if (next <= fp) break;
                fp = next;
            }
        }
        const bool app = in_app_frame.load();
        thread_resume(main_thread);
        ++total;
        if (app) ++in_frame;
        // Within reserved capacity (checked above): no allocation.
        flat.push_back(static_cast<uintptr_t>(n));
        flat.push_back(app ? 1u : 0u);
        for (int i = 0; i < n; ++i) flat.push_back(pcs[i]);
        ++sample_count;
    }

    // Walk the flat samples: f(pcs, n, in_frame).
    template <class F>
    void each(F&& f) const {
        std::size_t i = 0;
        while (i + 2 <= flat.size()) {
            const std::size_t n = flat[i];
            const bool app = flat[i + 1] != 0;
            if (i + 2 + n > flat.size()) break;
            f(&flat[i + 2], n, app);
            i += 2 + n;
        }
    }

    void start(mach_port_t main) {
        main_thread = main;
        flat.reserve(kMaxSamples * (kDepth + 2));
        worker = std::thread([this] {
            while (!stop.load()) {
                take();
                std::this_thread::sleep_for(std::chrono::microseconds(500));
            }
        });
    }
    void report(const char* title, bool only_in_frame, int depth, unsigned limit) {
        std::map<std::string, unsigned> agg;
        unsigned pop = 0;
        each([&](const uintptr_t* pcs, std::size_t n, bool app) {
            if (only_in_frame && !app) return;
            ++pop;
            std::string key;
            for (std::size_t k = 0; k < n && k < static_cast<std::size_t>(depth); ++k) {
                if (!key.empty()) key += " < ";
                key += named(pcs[k]);
            }
            ++agg[key];
        });
        std::vector<std::pair<unsigned, std::string>> v;
        for (auto& [k, c] : agg) v.emplace_back(c, k);
        std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; });
        std::printf("[resize-drive] %s population=%u\n", title, pop);
        unsigned shown = 0;
        for (auto& [c, k] : v) {
            if (shown++ >= limit) break;
            std::printf("[resize-drive] %5u %5.1f%%  %s\n", c, pop ? 100.0 * c / pop : 0.0, k.c_str());
        }
    }
    // The app's own frame, by the first hanabi.exe function on the stack
    // above the libraries: where the frame's CPU goes, phase by phase.
    void report_app_functions(unsigned limit) {
        std::map<std::string, unsigned> agg;
        unsigned pop = 0;
        each([&](const uintptr_t* pcs, std::size_t n, bool app) {
            if (!app) return;
            ++pop;
            std::string leaf, owner;
            for (std::size_t k = 0; k < n; ++k) {
                const std::string nm = named(pcs[k]);
                if (leaf.empty()) leaf = nm;
                if (nm.rfind("hanabi.exe`", 0) == 0) { owner = nm; break; }
            }
            ++agg[owner.empty() ? leaf : owner + "   (leaf " + leaf + ")"];
        });
        std::vector<std::pair<unsigned, std::string>> v;
        for (auto& [k, c] : agg) v.emplace_back(c, k);
        std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; });
        std::printf("[resize-drive] APP-FRAME by first app function population=%u\n", pop);
        unsigned shown = 0;
        for (auto& [c, k] : v) {
            if (shown++ >= limit) break;
            std::printf("[resize-drive] %5u %5.1f%%  %s\n", c, pop ? 100.0 * c / pop : 0.0, k.c_str());
        }
    }
    void finish() {
        stop.store(true);
        if (worker.joinable()) worker.join();
        std::printf("[resize-drive] SAMPLES total=%u in_app_frame=%u (%.0f%%) failed=%u%s\n", total, in_frame,
                    total ? 100.0 * in_frame / total : 0.0, failed, full ? " (storage full, sampling stopped)" : "");
        report("MAIN-THREAD stacks (all samples, 14 deep)", false, 14, 12);
        report("APP-FRAME stacks (in-frame samples, 8 deep)", true, 8, 30);
        report_app_functions(30);
        std::fflush(stdout);
    }
};

Sampler* g_sampler = nullptr;

struct Pattern {
    enum class Kind { Grow, Hold } kind = Kind::Hold;
    int dw = 0, dh = 0, steps = 0;
};

struct Sample {
    double t_ms;       // since arm
    int win_w, win_h;  // NSWindow content size, points
    int fb_w, fb_h;    // drawable size, pixels
    double cpu_ms;     // thread CPU inside the app's frame
    double wall_ms;    // wall inside the app's frame
    bool live;         // inside windowWillStart..DidEndLiveResize
    unsigned notes;    // windowDidResize notifications since the last frame
    unsigned callbacks;  // backend frame callbacks since the last frame (incl. this one)
    // Wall time by phase. The frame's own CPU was never the whole resize
    // step: work before it (signals, shell window) and after it (menus,
    // catalog alerts) runs inside the same tracking-loop step, and
    // begin_drawing can wait on a drawable the CPU clock doesn't see.
    double pre_ms = 0, begin_ms = 0, systems_ms = 0, end_ms = 0, post_ms = 0;
    float view_w = 0, view_h = 0, res_w = 0, res_h = 0;
    float ws_right = 0, ws_bottom = 0, root_w = 0, root_h = 0;
    float panel_right = 0, panel_bottom = 0, sidebar_w = 0;
    bool has_layout = false;
};

struct State {
    bool armed = false;
    bool installed = false;
    bool finished = false;
    std::vector<Pattern> patterns;
    std::size_t pattern_ix = 0;
    int step_ix = 0;
    bool mouse_down = false;
    NSPoint corner_screen{};      // where the pointer is, screen coords
    NSPoint start_corner_screen{};
    NSSize start_size{};
    int tick_ms = 8;
    std::chrono::steady_clock::time_point t0;
    std::atomic<unsigned> notes_since_frame{0};
    std::atomic<unsigned> notes_total{0};
    std::atomic<bool> live{false};
    unsigned live_starts = 0, live_ends = 0;
    int settle_ticks = 0;
    int rest_ticks = 0;
    std::atomic<unsigned> frames_since_live_end{0};
    std::vector<Sample> samples;
    std::atomic<unsigned> callbacks_total{0};
    std::atomic<unsigned> callbacks_since_frame{0};
    std::vector<double> callback_t;   // ms since arm, every callback
    std::vector<double> note_t;       // ms since arm, every windowDidResize
    std::vector<double> event_t;      // ms since arm, every posted drag event
    std::vector<double> presented_t;  // ms since arm, every drawable shown
    std::vector<double> drawable_t;   // ms since arm, every drawable handed out
    struct Shown { double handed, shown; int w, h; };
    std::vector<Shown> shown_sizes;
    double t0_uptime = 0;
    std::chrono::steady_clock::time_point callback_wall0;
    std::chrono::steady_clock::time_point phase_wall[3];
    double phase_pre_ms = 0;
    Sample pending_layout{};
    id last_drawable = nil;
    unsigned live_seen = 0;
    std::mutex times_mu;
    unsigned long long frame_cpu0 = 0;
    std::chrono::steady_clock::time_point frame_wall0;
    id observer = nil;
    std::thread driver;
    int events_posted = 0;
    unsigned frames_before_down = 0;
};

State& st() {
    static State s;
    return s;
}

unsigned long long thread_cpu_ns() {
    struct timespec ts {};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<unsigned long long>(ts.tv_sec) * 1000000000ULL +
           static_cast<unsigned long long>(ts.tv_nsec);
}

double ms_since(std::chrono::steady_clock::time_point a) {
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now() - a)
        .count();
}

bool parse(const char* spec, std::vector<Pattern>& out) {
    std::string s(spec);
    std::size_t i = 0;
    while (i < s.size()) {
        std::size_t j = s.find(',', i);
        if (j == std::string::npos) j = s.size();
        std::string part = s.substr(i, j - i);
        i = j + 1;
        Pattern p;
        int dw = 0, dh = 0, n = 0;
        if (std::sscanf(part.c_str(), "grow:%dx%d:%d", &dw, &dh, &n) == 3 && n > 0) {
            p.kind = Pattern::Kind::Grow;
            p.dw = dw;
            p.dh = dh;
            p.steps = n;
        } else if (std::sscanf(part.c_str(), "hold:%d", &n) == 1 && n > 0) {
            p.kind = Pattern::Kind::Hold;
            p.steps = n;
        } else {
            std::fprintf(stderr, "[resize-drive] bad pattern '%s'\n", part.c_str());
            return false;
        }
        out.push_back(p);
    }
    return !out.empty();
}

NSWindow* the_window() {
    NSWindow* w = [NSApp mainWindow];
    if (!w) w = [NSApp keyWindow];
    if (!w)
        for (NSWindow* c in [NSApp windows])
            if ([c isVisible]) return c;
    return w;
}

// HANABI_RESIZE_DRIVE_VIA=cg: post through the window server with
// CGEventPostToPid(getpid()) -- the path a real mouse's events take into the
// app -- instead of NSApp's queue. On a machine that has not granted this
// process Accessibility the events are dropped silently; the report's
// live_starts=0 says so.
bool via_cg() {
    static const bool v = [] {
        const char* e = std::getenv("HANABI_RESIZE_DRIVE_VIA");
        return e && std::strcmp(e, "cg") == 0;
    }();
    return v;
}

void post_mouse(NSEventType type, NSWindow* win, NSPoint screen_pt, int n) {
    if (via_cg()) {
        // CG uses a top-left origin on the main display.
        const CGFloat screenH = [[[NSScreen screens] firstObject] frame].size.height;
        const CGPoint p = CGPointMake(screen_pt.x, screenH - screen_pt.y);
        CGEventType t = kCGEventLeftMouseDragged;
        if (type == NSEventTypeLeftMouseDown) t = kCGEventLeftMouseDown;
        if (type == NSEventTypeLeftMouseUp) t = kCGEventLeftMouseUp;
        CGEventRef e = CGEventCreateMouseEvent(nullptr, t, p, kCGMouseButtonLeft);
        CGEventPostToPid(getpid(), e);
        CFRelease(e);
        if (type == NSEventTypeLeftMouseDragged) {
            State& s = st();
            std::lock_guard<std::mutex> g(s.times_mu);
            s.event_t.push_back(ms_since(s.t0));
        }
        return;
    }
    // Window base coordinates, bottom-left origin, from the CURRENT frame.
    NSRect wf = [win frame];
    NSPoint loc = NSMakePoint(screen_pt.x - wf.origin.x, screen_pt.y - wf.origin.y);
    NSEvent* e = [NSEvent mouseEventWithType:type
                                    location:loc
                               modifierFlags:0
                                   timestamp:[[NSProcessInfo processInfo] systemUptime]
                                windowNumber:[win windowNumber]
                                     context:nil
                                 eventNumber:n
                                  clickCount:1
                                    pressure:type == NSEventTypeLeftMouseUp ? 0.0f : 1.0f];
    [NSApp postEvent:e atStart:NO];
    if (type == NSEventTypeLeftMouseDragged) {
        State& s = st();
        std::lock_guard<std::mutex> g(s.times_mu);
        s.event_t.push_back(ms_since(s.t0));
    }
}

std::vector<double>& tick_gaps() { static std::vector<double> v; return v; }

double pct(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const double k = (p / 100.0) * static_cast<double>(v.size() - 1);
    const std::size_t lo = static_cast<std::size_t>(k);
    const std::size_t hi = std::min(lo + 1, v.size() - 1);
    return v[lo] + (v[hi] - v[lo]) * (k - static_cast<double>(lo));
}

void summarize() {
    State& s = st();
    std::vector<double> cpu, wall, gaps;
    unsigned missed_sizes = 0;  // notifications beyond one per frame
    unsigned live_frames = 0;
    for (std::size_t i = 0; i < s.samples.size(); ++i) {
        const Sample& x = s.samples[i];
        if (!x.live) continue;
        ++live_frames;
        cpu.push_back(x.cpu_ms);
        wall.push_back(x.wall_ms);
        if (x.notes > 1) missed_sizes += x.notes - 1;
        if (i > 0 && s.samples[i - 1].live) gaps.push_back(x.t_ms - s.samples[i - 1].t_ms);
    }
    // Cadence of the three clocks during the drag: how often the backend
    // called back, how often AppKit applied a size, how often we posted.
    std::vector<double> cb_gaps, note_gaps, ev_gaps;
    {
        std::lock_guard<std::mutex> g(s.times_mu);
        for (std::size_t i = 1; i < s.callback_t.size(); ++i) cb_gaps.push_back(s.callback_t[i] - s.callback_t[i - 1]);
        for (std::size_t i = 1; i < s.note_t.size(); ++i) note_gaps.push_back(s.note_t[i] - s.note_t[i - 1]);
        for (std::size_t i = 1; i < s.event_t.size(); ++i) ev_gaps.push_back(s.event_t[i] - s.event_t[i - 1]);
    }
    std::printf("[resize-drive] CADENCE callbacks=%u (gap p50=%.1f p95=%.1f max=%.1f) "
                "resize_notes=%zu (gap p50=%.1f p95=%.1f max=%.1f) "
                "drag_events=%zu (gap p50=%.1f p95=%.1f max=%.1f)\n",
                s.callbacks_total.load(), pct(cb_gaps, 50), pct(cb_gaps, 95),
                cb_gaps.empty() ? 0.0 : *std::max_element(cb_gaps.begin(), cb_gaps.end()),
                s.note_t.size(), pct(note_gaps, 50), pct(note_gaps, 95),
                note_gaps.empty() ? 0.0 : *std::max_element(note_gaps.begin(), note_gaps.end()),
                s.event_t.size(), pct(ev_gaps, 50), pct(ev_gaps, 95),
                ev_gaps.empty() ? 0.0 : *std::max_element(ev_gaps.begin(), ev_gaps.end()));
    // The settled size is read from the WINDOW now, not from the last frame:
    // a mouse-up ends the live resize without a size change, so the last
    // rendered frame can predate it.
    int finalW = 0, finalH = 0;
    if (NSWindow* win = the_window()) {
        const NSSize cs = [[win contentView] frame].size;
        finalW = static_cast<int>(cs.width);
        finalH = static_cast<int>(cs.height);
    }
    unsigned frames_after_live_end = 0;
    for (auto it = s.samples.rbegin(); it != s.samples.rend() && !it->live; ++it) ++frames_after_live_end;
    const Sample* last = s.samples.empty() ? nullptr : &s.samples.back();
    std::printf(
        "[resize-drive] SUMMARY frames_live=%u notes=%u live_starts=%u live_ends=%u "
        "events=%d cpu_p50=%.2f cpu_p95=%.2f cpu_p99=%.2f cpu_max=%.2f "
        "wall_p50=%.2f wall_p95=%.2f wall_max=%.2f gap_p50=%.2f gap_p95=%.2f gap_max=%.2f "
        "sizes_skipped=%u final=%dx%d last_frame=%dx%d fb=%dx%d settle_frames=%u sync_draws=%u tick_p50=%.1f tick_p95=%.1f tick_max=%.1f\n",
        live_frames, s.notes_total.load(), s.live_starts, s.live_ends, s.events_posted,
        pct(cpu, 50), pct(cpu, 95), pct(cpu, 99), cpu.empty() ? 0.0 : *std::max_element(cpu.begin(), cpu.end()),
        pct(wall, 50), pct(wall, 95), wall.empty() ? 0.0 : *std::max_element(wall.begin(), wall.end()),
        pct(gaps, 50), pct(gaps, 95), gaps.empty() ? 0.0 : *std::max_element(gaps.begin(), gaps.end()),
        missed_sizes, finalW, finalH, last ? last->win_w : 0, last ? last->win_h : 0, last ? last->fb_w : 0,
        last ? last->fb_h : 0, frames_after_live_end, metal_sync_draw_count(),
        pct(tick_gaps(), 50), pct(tick_gaps(), 95),
        tick_gaps().empty() ? 0.0 : *std::max_element(tick_gaps().begin(), tick_gaps().end()));
    {
        std::vector<double> pre, begin, systems, end, post, step;
        double live0 = -1, live1 = -1;
        for (const Sample& x : s.samples) if (x.live) {
            if (live0 < 0) live0 = x.t_ms - x.wall_ms;
            live1 = x.t_ms;
            pre.push_back(x.pre_ms); begin.push_back(x.begin_ms);
            systems.push_back(x.systems_ms); end.push_back(x.end_ms);
            post.push_back(x.post_ms);
            step.push_back(x.pre_ms + x.wall_ms + x.post_ms);
        }
        std::vector<double> shown, shown_gaps, handed;
        std::size_t total_drawables = 0, total_presented = 0;
        {
            std::lock_guard<std::mutex> g(s.times_mu);
            total_drawables = s.drawable_t.size();
            total_presented = s.presented_t.size();
            for (double t : s.presented_t)
                if (live0 >= 0 && t >= live0 - 20 && t <= live1 + 250) shown.push_back(t);
            for (double t : s.drawable_t)
                if (live0 >= 0 && t >= live0 - 20 && t <= live1 + 20) handed.push_back(t);
        }
        std::sort(shown.begin(), shown.end());
        for (std::size_t i = 1; i < shown.size(); ++i) shown_gaps.push_back(shown[i] - shown[i-1]);
        const double span = shown.size() > 1 ? shown.back() - shown.front() : 0;
        std::printf("[resize-drive] PHASES live pre_p50=%.2f begin_p50=%.2f systems_p50=%.2f end_p50=%.2f post_p50=%.2f post_p95=%.2f step_p50=%.2f step_p95=%.2f\n",
            pct(pre,50), pct(begin,50), pct(systems,50), pct(end,50), pct(post,50), pct(post,95), pct(step,50), pct(step,95));
        std::printf("[resize-drive] PRESENTED total_drawables=%zu total_presented=%zu drawables=%zu live_presented=%zu presented_hz=%.1f gap_p50=%.1f gap_p95=%.1f gap_max=%.1f first_lag=%.1f last_lag=%.1f\n",
            total_drawables, total_presented, handed.size(), shown.size(), span > 0 ? (shown.size()-1) * 1000.0 / span : 0.0,
            pct(shown_gaps,50), pct(shown_gaps,95), shown_gaps.empty()?0.0:*std::max_element(shown_gaps.begin(),shown_gaps.end()),
            shown.empty()?0.0:shown.front()-live0, shown.empty()?0.0:shown.back()-live1);
        double view_e = 0, res_e = 0, ws_e = 0, root_e = 0, panel_e = 0;
        unsigned layout_frames = 0, stale = 0;
        for (const Sample& x : s.samples) if (x.live && x.has_layout) {
            ++layout_frames;
            auto grow = [](double& m, double v) { m = std::max(m, std::abs(v)); };
            grow(view_e, x.view_w - x.win_w); grow(view_e, x.view_h - x.win_h);
            grow(res_e, x.res_w - x.win_w); grow(res_e, x.res_h - x.win_h);
            grow(ws_e, x.ws_right - (x.win_w - 8)); grow(ws_e, x.ws_bottom - (x.win_h - 8));
            grow(root_e, x.root_w - x.win_w); grow(root_e, x.root_h - x.win_h);
            if (x.panel_right > 0) {
                grow(panel_e, x.panel_right - (x.win_w - 8));
                grow(panel_e, x.panel_bottom - (x.win_h - 8));
            }
            if (std::abs(x.view_w - x.win_w) > 1 || std::abs(x.view_h - x.win_h) > 1 ||
                std::abs(x.ws_right - (x.win_w - 8)) > 1 ||
                (x.panel_right > 0 && std::abs(x.panel_right - (x.win_w - 8)) > 1))
                ++stale;
        }
        std::printf("[resize-drive] LAYOUT frames=%u stale=%u view_err=%.1f res_err=%.1f workspace_err=%.1f root_err=%.1f panel_err=%.1f\n",
            layout_frames, stale, view_e, res_e, ws_e, root_e, panel_e);
        std::vector<double> lag, size_e;
        unsigned lagged = 0;
        {
            std::lock_guard<std::mutex> g(s.times_mu);
            for (const auto& d : s.shown_sizes) {
                if (live0 < 0 || d.handed < live0 - 20 || d.handed > live1 + 20) continue;
                lag.push_back(d.shown - d.handed);
                // Window size when this drawable reached the screen: the
                // latest frame at or before that moment.
                const Sample* at = nullptr;
                for (const Sample& x : s.samples) if (x.t_ms <= d.shown) at = &x;
                if (at != nullptr && at->live) {
                    const double e = std::max(std::abs(d.w / 2.0 - at->win_w),
                                              std::abs(d.h / 2.0 - at->win_h));
                    size_e.push_back(e);
                    if (e > 1) ++lagged;
                }
            }
        }
        std::printf("[resize-drive] VISUAL presented=%zu lag_p50=%.1f lag_p95=%.1f lag_max=%.1f size_err_p50=%.1f size_err_p95=%.1f size_err_max=%.1f lagged=%u/%zu\n",
            lag.size(), pct(lag,50), pct(lag,95), lag.empty()?0.0:*std::max_element(lag.begin(),lag.end()),
            pct(size_e,50), pct(size_e,95), size_e.empty()?0.0:*std::max_element(size_e.begin(),size_e.end()), lagged, size_e.size());
    }
    std::fflush(stdout);
}

using NextDrawableFn = id (*)(id, SEL);
inline NextDrawableFn& orig_next_drawable() { static NextDrawableFn f = nullptr; return f; }
inline id probed_next_drawable(id layer, SEL sel) {
    id drawable = orig_next_drawable()(layer, sel);
    State& s = st();
    if (drawable != nil && s.installed) {
        s.last_drawable = drawable;
        const double handed = ms_since(s.t0);
        id<MTLTexture> tex = [(id<CAMetalDrawable>)drawable texture];
        const int dw = (int)[tex width], dh = (int)[tex height];
        { std::lock_guard<std::mutex> g(s.times_mu); s.drawable_t.push_back(handed); }
        [(id<MTLDrawable>)drawable addPresentedHandler:^(id<MTLDrawable> d) {
            State& st2 = st();
            std::lock_guard<std::mutex> g(st2.times_mu);
            (void)d;  // presentedTime is on a different clock; arrival is ours
            const double at = ms_since(st2.t0);
            st2.presented_t.push_back(at);
            st2.shown_sizes.push_back({handed, at, dw, dh});
        }];
    }
    return drawable;
}
inline void install_presented_probe(NSWindow* win) {
    static bool done = false;
    if (done) return;
    done = true;
    Method m = class_getInstanceMethod([CAMetalLayer class], @selector(nextDrawable));
    if (m == nullptr) return;
    orig_next_drawable() = reinterpret_cast<NextDrawableFn>(method_getImplementation(m));
    method_setImplementation(m, reinterpret_cast<IMP>(probed_next_drawable));
    if (CALayer* layer = [[win contentView] layer]; [layer isKindOfClass:[CAMetalLayer class]]) {
        CAMetalLayer* ml = (CAMetalLayer*)layer;
        if (std::getenv("HANABI_RESIZE_CAPTURE_DIR") != nullptr) ml.framebufferOnly = NO;
        NSView* v = [win contentView];
        std::printf("[resize-drive] LAYER presentsWithTransaction=%d displaySyncEnabled=%d maximumDrawableCount=%lu drawableSize=%.0fx%.0f contentsScale=%.2f autoResizeDrawable=%d preferredFPS=%ld enableSetNeedsDisplay=%d framebufferOnly=%d\n",
            (int)ml.presentsWithTransaction, (int)ml.displaySyncEnabled,
            (unsigned long)ml.maximumDrawableCount, ml.drawableSize.width, ml.drawableSize.height,
            ml.contentsScale, [v isKindOfClass:[MTKView class]] ? (int)[(MTKView*)v autoResizeDrawable] : -1,
            [v isKindOfClass:[MTKView class]] ? (long)[(MTKView*)v preferredFramesPerSecond] : -1L,
            [v isKindOfClass:[MTKView class]] ? (int)[(MTKView*)v enableSetNeedsDisplay] : -1,
            (int)ml.framebufferOnly);
        std::fflush(stdout);
    }
}

void tick() {
    State& s = st();
    if (s.finished) return;
    {
        static std::chrono::steady_clock::time_point last{};
        const auto now = std::chrono::steady_clock::now();
        if (last.time_since_epoch().count() != 0)
            tick_gaps().push_back(std::chrono::duration<double, std::milli>(now - last).count());
        last = now;
    }
    NSWindow* win = the_window();
    if (!win) return;
    if (s.pattern_ix >= s.patterns.size()) {
        if (s.mouse_down) {
            post_mouse(NSEventTypeLeftMouseUp, win, s.corner_screen, ++s.events_posted);
            s.mouse_down = false;
            s.settle_ticks = 0;
            return;
        }
        // The settle: wait for AppKit to end the live resize (the mouse-up
        // has to be dequeued and processed), then for a frame drawn after
        // it, then a beat more so the summary reads the settled window.
        // Bounded: 2 s of ticks, after which the summary says live_ends=0.
        ++s.settle_ticks;
        const bool ended = !s.live.load();
        const bool framed = ended && s.frames_since_live_end.load() >= 2;
        if (!(framed || s.settle_ticks * s.tick_ms >= 2000)) return;
        s.finished = true;
        if (g_sampler) g_sampler->finish();
        summarize();
        return;
    }
    Pattern& p = s.patterns[s.pattern_ix];
    if (p.kind == Pattern::Kind::Grow) {
        if (!s.mouse_down) {
            // The bottom-right corner, three points inside the frame: the
            // theme frame's resize zone.
            NSRect wf = [win frame];
            s.start_corner_screen = NSMakePoint(NSMaxX(wf) - 3.0, NSMinY(wf) + 3.0);
            s.corner_screen = s.start_corner_screen;
            s.start_size = [[win contentView] frame].size;
            post_mouse(NSEventTypeLeftMouseDown, win, s.corner_screen, ++s.events_posted);
            s.mouse_down = true;
            s.step_ix = 0;
            return;
        }
        if (s.step_ix >= p.steps && s.rest_ticks < 3) {
            ++s.rest_ticks;
            post_mouse(NSEventTypeLeftMouseDragged, win, s.corner_screen, ++s.events_posted);
            return;
        }
        if (s.step_ix >= p.steps) {
            s.rest_ticks = 0;
            ++s.pattern_ix;
            if (s.pattern_ix < s.patterns.size() && s.patterns[s.pattern_ix].kind == Pattern::Kind::Grow) {
                s.start_corner_screen = s.corner_screen;
                s.step_ix = 0;
            }
            return;
        }
        ++s.step_ix;
        const double f = static_cast<double>(s.step_ix) / static_cast<double>(p.steps);
        // Bottom-right corner: +dw moves right, +dh moves DOWN (lower screen y).
        s.corner_screen = NSMakePoint(s.start_corner_screen.x + p.dw * f,
                                      s.start_corner_screen.y - p.dh * f);
        post_mouse(NSEventTypeLeftMouseDragged, win, s.corner_screen, ++s.events_posted);
        // At the last step the pointer rests there for three more ticks
        // (posted again above) before the pattern advances: the tracking
        // loop applies the size of the last DRAG it processed and a mouse-up
        // moves nothing, so a final position posted once can be the step it
        // coalesced past (measured: 1099x760 for a 1100x760 pointer).
        return;
    }
    // Hold: keep the button state as it is (a pause mid-drag). The settle
    // after the last pattern is handled above, once the patterns run out.
    if (++s.step_ix >= p.steps) {
        ++s.pattern_ix;
        s.step_ix = 0;
        if (s.pattern_ix < s.patterns.size() && s.patterns[s.pattern_ix].kind == Pattern::Kind::Grow) {
            // A grow after a hold starts a fresh press.
            if (s.mouse_down) {
                post_mouse(NSEventTypeLeftMouseUp, win, s.corner_screen, ++s.events_posted);
                s.mouse_down = false;
            }
        }
    }
}

}  // namespace

@interface HanabiResizeDriveObserver : NSObject
@end

@implementation HanabiResizeDriveObserver
- (void)willStart:(NSNotification*)n {
    (void)n;
    st().live.store(true);
    ++st().live_starts;
}
- (void)didEnd:(NSNotification*)n {
    (void)n;
    st().live.store(false);
    st().frames_since_live_end.store(0);
    ++st().live_ends;
}
- (void)didResize:(NSNotification*)n {
    (void)n;
    State& s = st();
    s.notes_since_frame.fetch_add(1);
    s.notes_total.fetch_add(1);
    std::lock_guard<std::mutex> g(s.times_mu);
    s.note_t.push_back(ms_since(s.t0));
}
@end

namespace hanabi::resize_drive {

bool armed() {
    static const bool a = [] {
        const char* v = std::getenv("HANABI_RESIZE_DRIVE");
        if (!v || !*v) return false;
        State& s = st();
        if (!parse(v, s.patterns)) return false;
        if (const char* t = std::getenv("HANABI_RESIZE_DRIVE_TICK_MS"); t && *t)
            s.tick_ms = std::max(1, std::atoi(t));
        s.armed = true;
        return true;
    }();
    return a;
}

void install() {
    if (!armed()) return;
    State& s = st();
    if (s.installed) return;
    NSWindow* win = the_window();
    if (!win) return;
    s.installed = true;
    s.t0 = std::chrono::steady_clock::now();
    s.t0_uptime = [[NSProcessInfo processInfo] systemUptime];
    install_presented_probe(win);
    HanabiResizeDriveObserver* o = [[HanabiResizeDriveObserver alloc] init];
    NSNotificationCenter* c = [NSNotificationCenter defaultCenter];
    [c addObserver:o selector:@selector(willStart:) name:NSWindowWillStartLiveResizeNotification object:win];
    [c addObserver:o selector:@selector(didEnd:) name:NSWindowDidEndLiveResizeNotification object:win];
    [c addObserver:o selector:@selector(didResize:) name:NSWindowDidResizeNotification object:win];
    s.observer = o;
    // A thread, not an NSTimer: measured on this machine an 8 ms NSTimer in
    // common modes fired every 29 ms (p50) with the app idle, 37 ms inside the
    // tracking loop -- coalesced -- which made the driver the slowest part of
    // the drag. A real mouse's events arrive on the window server port from
    // outside the run loop; a thread posting them does the same
    // (postEvent:atStart: is documented callable from any thread).
    s.driver = std::thread([] {
        // A mouse is user-interactive; without this the thread's sleeps are
        // coalesced (measured: 33-50 ms slop under nice -n 10) and the
        // "8 ms" cadence is fiction.
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
        auto next = std::chrono::steady_clock::now();
        while (!st().finished) {
            next += std::chrono::milliseconds(st().tick_ms);
            std::this_thread::sleep_until(next);
            @autoreleasepool { tick(); }
        }
    });
    if (const char* sm = std::getenv("HANABI_RESIZE_DRIVE_SAMPLE"); sm && *sm && std::strcmp(sm, "0") != 0) {
        g_sampler = new Sampler();
        g_sampler->start(pthread_mach_thread_np(pthread_self()));
    }
    const NSSize cs = [[win contentView] frame].size;
    std::printf("[resize-drive] armed window=%dx%d tick=%dms patterns=%zu sampler=%d\n",
                static_cast<int>(cs.width), static_cast<int>(cs.height), s.tick_ms,
                s.patterns.size(), g_sampler ? 1 : 0);
    std::fflush(stdout);
}

void callback() {
    if (!armed()) return;
    State& s = st();
    if (!s.installed) return;
    s.callback_wall0 = std::chrono::steady_clock::now();
    s.callbacks_total.fetch_add(1);
    s.callbacks_since_frame.fetch_add(1);
    std::lock_guard<std::mutex> g(s.times_mu);
    s.callback_t.push_back(ms_since(s.t0));
}

void frame_begin() {
    if (!armed()) return;
    State& s = st();
    s.frame_cpu0 = thread_cpu_ns();
    s.frame_wall0 = std::chrono::steady_clock::now();
    s.phase_pre_ms = std::chrono::duration<double, std::milli>(s.frame_wall0 - s.callback_wall0).count();
    s.phase_wall[0] = s.phase_wall[1] = s.phase_wall[2] = s.frame_wall0;
    if (g_sampler) g_sampler->in_app_frame.store(true);
}

void frame_end() {
    if (!armed()) return;
    State& s = st();
    if (!s.installed) return;
    NSWindow* win = the_window();
    if (!win) return;
    if (g_sampler) g_sampler->in_app_frame.store(false);
    {
        static std::string lastMode;
        NSString* m = [[NSRunLoop currentRunLoop] currentMode];
        std::string mode = m ? [m UTF8String] : "(none)";
        if (mode != lastMode) {
            std::printf("[resize-drive] frames now drawn in run loop mode %s\n", mode.c_str());
            lastMode = mode;
        }
    }
    Sample x{};
    x.t_ms = ms_since(s.t0);
    const NSSize cs = [[win contentView] frame].size;
    x.win_w = static_cast<int>(cs.width);
    x.win_h = static_cast<int>(cs.height);
    // The drawable size, from the Metal layer sokol renders into.
    CGSize ds = CGSizeZero;
    if (CALayer* layer = [[win contentView] layer]; [layer isKindOfClass:[CAMetalLayer class]])
        ds = [(CAMetalLayer*)layer drawableSize];
    x.fb_w = static_cast<int>(ds.width);
    x.fb_h = static_cast<int>(ds.height);
    x.cpu_ms = static_cast<double>(thread_cpu_ns() - s.frame_cpu0) / 1e6;
    x.wall_ms = ms_since(s.frame_wall0);
    x.live = s.live.load();
    if (!x.live && s.live_ends > 0) s.frames_since_live_end.fetch_add(1);
    x.pre_ms = s.phase_pre_ms;
    x.begin_ms = std::chrono::duration<double, std::milli>(s.phase_wall[0] - s.frame_wall0).count();
    x.systems_ms = std::chrono::duration<double, std::milli>(s.phase_wall[1] - s.phase_wall[0]).count();
    x.end_ms = std::chrono::duration<double, std::milli>(s.phase_wall[2] - s.phase_wall[1]).count();
    if (s.pending_layout.has_layout) {
        x.view_w = s.pending_layout.view_w; x.view_h = s.pending_layout.view_h;
        x.res_w = s.pending_layout.res_w; x.res_h = s.pending_layout.res_h;
        x.ws_right = s.pending_layout.ws_right; x.ws_bottom = s.pending_layout.ws_bottom;
        x.root_w = s.pending_layout.root_w; x.root_h = s.pending_layout.root_h;
        x.panel_right = s.pending_layout.panel_right; x.panel_bottom = s.pending_layout.panel_bottom;
        x.sidebar_w = s.pending_layout.sidebar_w; x.has_layout = true;
        s.pending_layout.has_layout = false;
    }
    x.notes = s.notes_since_frame.exchange(0);
    x.callbacks = s.callbacks_since_frame.exchange(0);
    s.samples.push_back(x);
    if (const char* dir = std::getenv("HANABI_RESIZE_CAPTURE_DIR");
        dir != nullptr && x.live && s.last_drawable != nil && (++s.live_seen % 10 == 5)) {
        id<MTLTexture> src = [(id<CAMetalDrawable>)s.last_drawable texture];
        MTLTextureDescriptor* desc = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:[src pixelFormat]
                                         width:[src width] height:[src height] mipmapped:NO];
        desc.usage = MTLTextureUsageShaderRead;
        desc.storageMode = MTLStorageModeShared;
        id<MTLTexture> shared = [[src device] newTextureWithDescriptor:desc];
        id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)sg_mtl_command_queue();
        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
        [blit copyFromTexture:src sourceSlice:0 sourceLevel:0
                 sourceOrigin:MTLOriginMake(0,0,0)
                   sourceSize:MTLSizeMake([src width],[src height],1)
                    toTexture:shared destinationSlice:0 destinationLevel:0
            destinationOrigin:MTLOriginMake(0,0,0)];
        [blit endEncoding]; [cmd commit]; [cmd waitUntilCompleted];
        const NSUInteger w=[src width], h=[src height];
        NSMutableData* px=[NSMutableData dataWithLength:w*h*4];
        [shared getBytes:[px mutableBytes] bytesPerRow:w*4
              fromRegion:MTLRegionMake2D(0,0,w,h) mipmapLevel:0];
        unsigned char* b=(unsigned char*)[px mutableBytes];
        for (NSUInteger i=0;i<w*h;i++) std::swap(b[i*4],b[i*4+2]);
        NSBitmapImageRep* rep=[[NSBitmapImageRep alloc]
            initWithBitmapDataPlanes:&b pixelsWide:w pixelsHigh:h bitsPerSample:8
            samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
            bytesPerRow:w*4 bitsPerPixel:32];
        NSString* path=[NSString stringWithFormat:@"%s/live-%03u-%dx%d.png",dir,s.live_seen,x.win_w,x.win_h];
        [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}]
            writeToFile:path atomically:YES];
        std::printf("[resize-drive] CAPTURE %s drawable=%lux%lu panel=%.1f,%.1f\n",
            [path UTF8String],(unsigned long)w,(unsigned long)h,x.panel_right,x.panel_bottom);
    }
    std::printf("[resize-drive] frame %zu t=%.1f win=%dx%d fb=%dx%d cpu=%.2f wall=%.2f live=%d notes=%u callbacks=%u view=%.0fx%.0f res=%.0fx%.0f ws=%.1f,%.1f root=%.1fx%.1f panel=%.1f,%.1f side=%.1f\n",
                s.samples.size(), x.t_ms, x.win_w, x.win_h, x.fb_w, x.fb_h, x.cpu_ms, x.wall_ms,
                x.live ? 1 : 0, x.notes, x.callbacks, x.view_w, x.view_h, x.res_w, x.res_h,
                x.ws_right, x.ws_bottom, x.root_w, x.root_h, x.panel_right, x.panel_bottom, x.sidebar_w);
}

void phase(int n) {
    if (!armed()) return;
    State& s = st();
    if (n >= 0 && n < 3) s.phase_wall[n] = std::chrono::steady_clock::now();
}

void post_end() {
    if (!armed()) return;
    State& s = st();
    if (s.samples.empty()) return;
    Sample& x = s.samples.back();
    if (x.post_ms != 0) return;
    x.post_ms = ms_since(s.t0) - x.t_ms;
}

void layout_sample(float view_w, float view_h, float res_w, float res_h,
                   float ws_right, float ws_bottom, float root_w, float root_h,
                   float panel_right, float panel_bottom, float sidebar_w) {
    if (!armed()) return;
    Sample& x = st().pending_layout;
    x.view_w = view_w; x.view_h = view_h; x.res_w = res_w; x.res_h = res_h;
    x.ws_right = ws_right; x.ws_bottom = ws_bottom;
    x.root_w = root_w; x.root_h = root_h;
    x.panel_right = panel_right; x.panel_bottom = panel_bottom;
    x.sidebar_w = sidebar_w; x.has_layout = true;
}

bool finished() {
    State& s = st();
    if (s.finished && s.driver.joinable()) s.driver.join();
    return s.finished;
}

void presented_probe_install() {
    State& s = st();
    NSWindow* win = the_window();
    if (!win) return;
    if (!s.installed) {
        // Only the probe is wanted, not the driver: the clock and the
        // installed flag are what probed_next_drawable reads, and every
        // driving entry point checks armed() first.
        s.installed = true;
        s.t0 = std::chrono::steady_clock::now();
        s.t0_uptime = [[NSProcessInfo processInfo] systemUptime];
    }
    install_presented_probe(win);
}

std::vector<double> presented_ms() {
    State& s = st();
    std::lock_guard<std::mutex> g(s.times_mu);
    return s.presented_t;
}

void drawable_pixels_install() {
    presented_probe_install();
    // The probe may already have been in: say it here too, or the
    // drawables it hands out stay unreadable.
    NSWindow* win = the_window();
    if (win && [[win contentView] layer] != nil &&
        [[[win contentView] layer] isKindOfClass:[CAMetalLayer class]])
        ((CAMetalLayer*)[[win contentView] layer]).framebufferOnly = NO;
}

namespace {
bool& capture_wanted() { static bool v = false; return v; }
bool& capture_ready() { static bool v = false; return v; }
DrawablePixels& capture_pixels() { static DrawablePixels v; return v; }
std::string& capture_why() { static std::string v; return v; }
}  // namespace

void request_drawable_pixels() {
    capture_ready() = false;
    capture_wanted() = true;
}
bool take_drawable_pixels(DrawablePixels& out, std::string& why) {
    if (!capture_ready()) return false;
    capture_ready() = false;
    out = std::move(capture_pixels());
    why = capture_why();
    return why.empty();
}
void service_drawable_pixels() {
    if (!capture_wanted()) return;
    capture_wanted() = false;
    DrawablePixels& out = capture_pixels();
    std::string& why = capture_why();
    why.clear();
    // Every early exit below still answers the script, with the reason.
    struct Answer { ~Answer() { capture_ready() = true; } } answer;
    State& s = st();
    if (s.last_drawable == nil) {
        why = "the presented probe hasn't seen a drawable yet";
        return;
    }
    id<MTLTexture> src = [(id<CAMetalDrawable>)s.last_drawable texture];
    if (src == nil || [src width] == 0 || [src height] == 0) {
        why = "the last drawable has no texture";
        return;
    }
    MTLTextureDescriptor* desc = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:[src pixelFormat]
                                     width:[src width] height:[src height] mipmapped:NO];
    desc.usage = MTLTextureUsageShaderRead;
    desc.storageMode = MTLStorageModeShared;
    id<MTLTexture> shared = [[src device] newTextureWithDescriptor:desc];
    id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)sg_mtl_command_queue();
    if (shared == nil || queue == nil) {
        why = "couldn't make the shared texture or find Sokol's queue";
        return;
    }
    id<MTLCommandBuffer> cmd = [queue commandBuffer];
    id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
    [blit copyFromTexture:src sourceSlice:0 sourceLevel:0
             sourceOrigin:MTLOriginMake(0,0,0)
               sourceSize:MTLSizeMake([src width],[src height],1)
                toTexture:shared destinationSlice:0 destinationLevel:0
        destinationOrigin:MTLOriginMake(0,0,0)];
    [blit endEncoding]; [cmd commit]; [cmd waitUntilCompleted];
    if ([cmd error] != nil) {
        const char* msg = [[[cmd error] localizedDescription] UTF8String];
        why = msg ? msg : "the blit failed";
        return;
    }
    out.w = (int)[src width];
    out.h = (int)[src height];
    out.rgba.assign((std::size_t)out.w * out.h * 4, 0);
    [shared getBytes:out.rgba.data() bytesPerRow:(NSUInteger)out.w * 4
          fromRegion:MTLRegionMake2D(0,0,(NSUInteger)out.w,(NSUInteger)out.h)
         mipmapLevel:0];
    // The drawable is BGRA; callers shouldn't have to know.
    for (std::size_t i = 0; i + 2 < out.rgba.size(); i += 4)
        std::swap(out.rgba[i], out.rgba[i + 2]);
    return;
}

}  // namespace hanabi::resize_drive

// ---------------------------------------------------------------------------
// Native input bridge (see resize_drive.h). Content-space -> window base:
// AppKit's window base has its origin at the BOTTOM-left of the window frame;
// the contentView sits at contentView.frame within it. A content point (x, y)
// with y from the top is base (cv.origin.x + x, cv.origin.y + cv.height - y).
namespace {
NSPoint content_to_base(NSWindow* win, float cx, float cy) {
    const NSRect cv = [[win contentView] frame];
    return NSMakePoint(cv.origin.x + cx, cv.origin.y + cv.size.height - cy);
}
void post_native_mouse(NSEventType type, float cx, float cy) {
    NSWindow* win = the_window();
    if (!win) return;
    static int n = 1000;
    const NSPoint loc = content_to_base(win, cx, cy);
    NSEvent* e = [NSEvent mouseEventWithType:type
                                    location:loc
                               modifierFlags:0
                                   timestamp:[[NSProcessInfo processInfo] systemUptime]
                                windowNumber:[win windowNumber]
                                     context:nil
                                 eventNumber:++n
                                  clickCount:1
                                    pressure:(type == NSEventTypeLeftMouseUp ||
                                              type == NSEventTypeRightMouseUp)
                                                 ? 0.0f
                                                 : 1.0f];
    [NSApp postEvent:e atStart:NO];
}
}  // namespace

extern "C" void hanabi_native_activate(void) {
    NSWindow* win = the_window();
    [NSApp activateIgnoringOtherApps:YES];
    if (win) [win makeKeyAndOrderFront:nil];
    if (const char* v = getenv("HANABI_DBG_NATIVE"); v && *v && *v != '0')
        fprintf(stderr,
                "[DBG native] active=%d keyWindow=%d main=%d policy=%ld "
                "firstResponder=%s\n",
                (int)[NSApp isActive], (int)([NSApp keyWindow] != nil),
                (int)([NSApp mainWindow] != nil),
                (long)[NSApp activationPolicy],
                win ? [[[win firstResponder] className] UTF8String] : "-");
}

extern "C" void hanabi_native_mouse_move(float cx, float cy) {
    post_native_mouse(NSEventTypeMouseMoved, cx, cy);
}
extern "C" void hanabi_native_mouse_down(float cx, float cy, int right) {
    post_native_mouse(right ? NSEventTypeRightMouseDown : NSEventTypeLeftMouseDown, cx, cy);
}
extern "C" void hanabi_native_mouse_up(float cx, float cy, int right) {
    post_native_mouse(right ? NSEventTypeRightMouseUp : NSEventTypeLeftMouseUp, cx, cy);
}
extern "C" void hanabi_native_content_size(float* w, float* h) {
    NSWindow* win = the_window();
    if (!win) { if (w) *w = 0; if (h) *h = 0; return; }
    const NSSize cs = [[win contentView] frame].size;
    if (w) *w = static_cast<float>(cs.width);
    if (h) *h = static_cast<float>(cs.height);
}
extern "C" void hanabi_native_window_origin(float* x, float* y) {
    NSWindow* win = the_window();
    if (!win) { if (x) *x = 0; if (y) *y = 0; return; }
    if (x) *x = static_cast<float>(win.frame.origin.x);
    if (y) *y = static_cast<float>(win.frame.origin.y);
}
extern "C" void hanabi_native_drag_resize(int dw, int dh, int steps) {
    NSWindow* win = the_window();
    if (!win || steps < 1) return;
    const NSRect wf = [win frame];
    // Three points inside the frame's bottom-right corner: the theme frame's
    // resize zone. Window base coordinates, as post_mouse (the driver) uses.
    NSPoint corner = NSMakePoint(NSMaxX(wf) - 3.0, NSMinY(wf) + 3.0);
    static int n = 5000;
    const auto post = [&](NSEventType t, NSPoint screen) {
        const NSRect f = [win frame];
        NSEvent* e = [NSEvent mouseEventWithType:t
                                        location:NSMakePoint(screen.x - f.origin.x, screen.y - f.origin.y)
                                   modifierFlags:0
                                       timestamp:[[NSProcessInfo processInfo] systemUptime]
                                    windowNumber:[win windowNumber]
                                         context:nil
                                     eventNumber:++n
                                      clickCount:1
                                        pressure:t == NSEventTypeLeftMouseUp ? 0.0f : 1.0f];
        [NSApp postEvent:e atStart:NO];
    };
    post(NSEventTypeLeftMouseDown, corner);
    for (int i = 1; i <= steps; ++i) {
        const double f = static_cast<double>(i) / steps;
        post(NSEventTypeLeftMouseDragged,
             NSMakePoint(corner.x + dw * f, corner.y - dh * f));
    }
    // The final position twice more, then the up: the tracking loop sizes
    // from the last drag it processed and a mouse-up moves nothing.
    post(NSEventTypeLeftMouseDragged, NSMakePoint(corner.x + dw, corner.y - dh));
    post(NSEventTypeLeftMouseDragged, NSMakePoint(corner.x + dw, corner.y - dh));
    post(NSEventTypeLeftMouseUp, NSMakePoint(corner.x + dw, corner.y - dh));
}
extern "C" int hanabi_native_has_window(void) { return the_window() != nil; }
extern "C" int hanabi_native_tab_host_is_key(void) {
    NSWindow* w = the_window();
    return w != nil && [NSApp keyWindow] == w;
}

namespace {
struct Mod { unsigned bit; unsigned short code; NSEventModifierFlags flag; };
constexpr Mod kMods[] = {{1u, 56, NSEventModifierFlagShift},     // kVK_Shift
                         {2u, 59, NSEventModifierFlagControl},   // kVK_Control
                         {4u, 58, NSEventModifierFlagOption},    // kVK_Option
                         {8u, 55, NSEventModifierFlagCommand}};  // kVK_Command
NSEventModifierFlags g_heldMods = 0;
void post_flags_changed(NSWindow* win, unsigned short code,
                        NSEventModifierFlags f) {
    NSEvent* e = [NSEvent keyEventWithType:NSEventTypeFlagsChanged
                                  location:NSZeroPoint
                             modifierFlags:f
                                 timestamp:[[NSProcessInfo processInfo] systemUptime]
                              windowNumber:[win windowNumber]
                                   context:nil
                                characters:@""
               charactersIgnoringModifiers:@""
                                 isARepeat:NO
                                   keyCode:code];
    [NSApp postEvent:e atStart:NO];
}
}  // namespace

extern "C" void hanabi_native_mods_down(unsigned mods) {
    NSWindow* win = the_window();
    if (!win) return;
    for (const Mod& m : kMods)
        if (mods & m.bit) {
            g_heldMods |= m.flag;
            post_flags_changed(win, m.code, g_heldMods);
        }
}

extern "C" void hanabi_native_mods_up(unsigned mods) {
    NSWindow* win = the_window();
    if (!win) return;
    for (int i = 3; i >= 0; --i) {
        const Mod& m = kMods[i];
        if (!(mods & m.bit)) continue;
        g_heldMods &= ~m.flag;
        post_flags_changed(win, m.code, g_heldMods);
    }
}

extern "C" void hanabi_native_key(unsigned short key_code, const char* chars,
                                  unsigned /*mods*/) {
    NSWindow* win = the_window();
    if (!win) return;
    NSString* c = chars ? [NSString stringWithUTF8String:chars] : @"";
    // The modifiers are held by the caller across frames
    // (hanabi_native_mods_down / _up); the flags on this key event carry them
    // for AppKit's own key-equivalent matching.
    NSEventModifierFlags flags = g_heldMods;
    for (NSEventType t : {NSEventTypeKeyDown, NSEventTypeKeyUp}) {
        NSEvent* e = [NSEvent keyEventWithType:t
                                      location:NSZeroPoint
                                 modifierFlags:flags
                                     timestamp:[[NSProcessInfo processInfo] systemUptime]
                                  windowNumber:[win windowNumber]
                                       context:nil
                                    characters:c
                   charactersIgnoringModifiers:c
                                     isARepeat:NO
                                       keyCode:key_code];
        [NSApp postEvent:e atStart:NO];
    }
}

extern "C" void hanabi_native_key_flags_only(unsigned short key_code,
                                               const char* chars, unsigned mods) {
    NSWindow* win = the_window();
    if (!win) return;
    NSString* c = chars ? [NSString stringWithUTF8String:chars] : @"";
    NSEventModifierFlags flags = 0;
    for (const Mod& m : kMods)
        if (mods & m.bit) flags |= m.flag;
    for (NSEventType t : {NSEventTypeKeyDown, NSEventTypeKeyUp}) {
        NSEvent* e = [NSEvent keyEventWithType:t
                                      location:NSZeroPoint
                                 modifierFlags:flags
                                     timestamp:[[NSProcessInfo processInfo] systemUptime]
                                  windowNumber:[win windowNumber]
                                       context:nil
                                    characters:c
                   charactersIgnoringModifiers:c
                                     isARepeat:NO
                                       keyCode:key_code];
        [NSApp postEvent:e atStart:NO];
    }
}

// ---------------------------------------------------------------------------
// Sheets and modal panels (see resize_drive.h).
namespace {
NSTimer* g_modal_heartbeat = nil;

void collect_sheet_views(NSView* view, NSMutableArray<NSButton*>* buttons,
                         NSMutableArray<NSString*>* texts) {
    if ([view isKindOfClass:[NSButton class]]) {
        NSButton* button = (NSButton*)view;
        if (button.title.length > 0) [buttons addObject:button];
    } else if ([view isKindOfClass:[NSTextField class]]) {
        NSString* text = ((NSTextField*)view).stringValue;
        if (text.length > 0) [texts addObject:text];
    }
    for (NSView* child in view.subviews) collect_sheet_views(child, buttons, texts);
}

NSWindow* attached_sheet(int* count) {
    NSWindow* first = nil;
    int seen = 0;
    for (NSWindow* w in [NSApp windows]) {
        if (w.attachedSheet == nil) continue;
        if (first == nil) first = w.attachedSheet;
        ++seen;
    }
    if (count != nullptr) *count = seen;
    return first;
}
}  // namespace

extern "C" void hanabi_native_modal_heartbeat(int on) {
    if (!on) {
        [g_modal_heartbeat invalidate];
        g_modal_heartbeat = nil;
        return;
    }
    if (g_modal_heartbeat != nil) return;
    g_modal_heartbeat = [NSTimer timerWithTimeInterval:(1.0 / 60.0)
                                                repeats:YES
                                                  block:^(NSTimer*) {
                                                      metal_drive_one_frame();
                                                  }];
    NSRunLoop* loop = [NSRunLoop mainRunLoop];
    [loop addTimer:g_modal_heartbeat forMode:NSModalPanelRunLoopMode];
    [loop addTimer:g_modal_heartbeat forMode:NSDefaultRunLoopMode];
}

extern "C" int hanabi_native_sheet_state(char* out, int cap) {
    int sheets = 0;
    NSWindow* sheet = attached_sheet(&sheets);
    NSMutableArray<NSButton*>* buttons = [NSMutableArray array];
    NSMutableArray<NSString*>* texts = [NSMutableArray array];
    if (sheet != nil) collect_sheet_views(sheet.contentView, buttons, texts);
    NSMutableArray<NSString*>* titles = [NSMutableArray array];
    for (NSButton* b in buttons) [titles addObject:b.title];
    NSString* line = [NSString
        stringWithFormat:@"sheets=%d modal_window=%d sheet_visible=%d buttons=[%@] texts=[%@]",
                         sheets, [NSApp modalWindow] != nil ? 1 : 0,
                         sheet != nil && [sheet isVisible] ? 1 : 0,
                         [titles componentsJoinedByString:@"|"],
                         [texts componentsJoinedByString:@"|"]];
    if (out != nullptr && cap > 0) {
        std::strncpy(out, line.UTF8String, static_cast<std::size_t>(cap - 1));
        out[cap - 1] = '\0';
    }
    return sheets;
}

extern "C" int hanabi_native_sheet_press(const char* title) {
    if (title == nullptr) return 0;
    NSWindow* sheet = attached_sheet(nullptr);
    if (sheet == nil) return 0;
    NSMutableArray<NSButton*>* buttons = [NSMutableArray array];
    NSMutableArray<NSString*>* texts = [NSMutableArray array];
    collect_sheet_views(sheet.contentView, buttons, texts);
    NSString* want = [NSString stringWithUTF8String:title];
    for (NSButton* b in buttons) {
        if (![b.title isEqualToString:want] || !b.enabled) continue;
        [b performClick:nil];
        return 1;
    }
    return 0;
}

extern "C" void hanabi_native_abort_modal(void) {
    if ([NSApp modalWindow] != nil) [NSApp abortModal];
}

// ---------------------------------------------------------------------------
// Real drags (see resize_drive.h): the cursor through CGEvent, and a drag
// source in another process.
#include <spawn.h>
#include <signal.h>
#include <sys/wait.h>
#include <mach-o/dyld.h>

extern char** environ;

namespace {
NSPoint content_to_screen(NSWindow* win, float cx, float cy) {
    const NSPoint base = content_to_base(win, cx, cy);
    return NSMakePoint(win.frame.origin.x + base.x, win.frame.origin.y + base.y);
}
CGPoint screen_to_cg(NSPoint screen) {
    // AppKit measures up from the primary screen's bottom-left corner;
    // CoreGraphics measures down from its top-left. The primary screen is
    // screens[0], not whichever one happens to hold the key window.
    const CGFloat height = [NSScreen screens].firstObject.frame.size.height;
    return CGPointMake(screen.x, height - screen.y);
}
bool g_cg_saved = false;
NSPoint g_cg_cursor = {0, 0};
void cg_post(int phase, NSPoint screen) {
    if (!g_cg_saved) {
        g_cg_saved = true;
        g_cg_cursor = [NSEvent mouseLocation];
    }
    const CGEventType types[4] = {kCGEventMouseMoved, kCGEventLeftMouseDown,
                                  kCGEventLeftMouseDragged, kCGEventLeftMouseUp};
    CGEventRef e = CGEventCreateMouseEvent(nullptr, types[phase & 3],
                                           screen_to_cg(screen), kCGMouseButtonLeft);
    CGEventSetIntegerValueField(e, kCGMouseEventClickState, 1);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}
pid_t g_source_pid = 0;
std::string g_source_ready, g_source_result;
pid_t g_destination_pid = 0;
std::string g_destination_ready;
}  // namespace

extern "C" void hanabi_native_raise_window(void) {
    NSWindow* win = the_window();
    if (!win) return;
    win.level = NSFloatingWindowLevel - 1;
    [NSApp activateIgnoringOtherApps:YES];
    [win makeKeyAndOrderFront:nil];
}
extern "C" int hanabi_native_cg_can_post(void) {
    return CGPreflightPostEventAccess() ? 1 : 0;
}
extern "C" void hanabi_native_cg_mouse(int phase, float cx, float cy) {
    NSWindow* win = the_window();
    if (!win) return;
    if (getenv("HANABI_DRAG_LOG") && phase != 2)
        std::printf("[native-drag] cg phase=%d at %.0f,%.0f key=%d main=%d active=%d "
                    "front=%s\n", phase, cx, cy, (int)([NSApp keyWindow] == win),
                    (int)([NSApp mainWindow] == win), (int)[NSApp isActive],
                    [[[NSWorkspace sharedWorkspace] frontmostApplication] localizedName].UTF8String);
    cg_post(phase, content_to_screen(win, cx, cy));
}
extern "C" void hanabi_native_cg_restore_cursor(void) {
    if (!g_cg_saved) return;
    cg_post(0, g_cg_cursor);
    g_cg_saved = false;
}

extern "C" void hanabi_native_drop_destination_report(float cx, float cy) {
    NSWindow* win = the_window();
    if (!win) {
        std::printf("[native-drag] destination: no window\n");
        return;
    }
    NSView* cv = [win contentView];
    // hitTest: takes superview coordinates. The content view's superview is
    // the theme frame, whose coordinates are window base, so the point goes
    // in as base -- the same space AppKit resolves a drag in.
    const NSPoint base = content_to_base(win, cx, cy);
    NSView* hit = [win.contentView.superview hitTest:base];
    std::printf("[native-drag] destination window=%s key=%d main=%d active=%d "
                "content=%s content_registered=%s window_registered=%s "
                "hit_at_%.0f,%.0f=%s content_frame=%.0f,%.0f,%.0fx%.0f "
                "window_frame=%.0f,%.0f,%.0fx%.0f entered=%p perform=%p\n",
                [win.className UTF8String], (int)([NSApp keyWindow] == win),
                (int)([NSApp mainWindow] == win), (int)[NSApp isActive],
                [cv.className UTF8String],
                [[cv.registeredDraggedTypes componentsJoinedByString:@","] UTF8String],
                // NSWindow keeps its own registration private; the method
                // still answers, and an empty answer is the point here.
                [win respondsToSelector:@selector(registeredDraggedTypes)]
                    ? [[[win performSelector:@selector(registeredDraggedTypes)]
                           componentsJoinedByString:@","] UTF8String]
                    : "(private)",
                cx, cy, hit ? [hit.className UTF8String] : "(nil)",
                cv.frame.origin.x, cv.frame.origin.y, cv.frame.size.width,
                cv.frame.size.height, win.frame.origin.x, win.frame.origin.y,
                win.frame.size.width, win.frame.size.height,
                (void*)[cv methodForSelector:@selector(draggingEntered:)],
                (void*)[cv methodForSelector:@selector(performDragOperation:)]);
    std::fflush(stdout);
}

extern "C" int hanabi_native_file_source_start(const char* paths, float cx,
                                               float cy) {
    NSWindow* win = the_window();
    if (!win || paths == nullptr || *paths == '\0') return 0;
    char self[4096] = {};
    uint32_t size = sizeof(self);
    if (_NSGetExecutablePath(self, &size) != 0) return 0;
    const std::string stem = "/tmp/hanabi-drag-source-" +
                             std::to_string(getpid()) + "-" +
                             std::to_string((long long)time(nullptr));
    g_source_ready = stem + ".ready";
    g_source_result = stem + ".result";
    const NSPoint centre = content_to_screen(win, cx, cy);
    std::vector<std::string> args = {self, "--hanabi-drag-source", g_source_ready,
                                     g_source_result, std::to_string(centre.x),
                                     std::to_string(centre.y)};
    for (const char* at = paths; *at;) {
        const char* end = std::strchr(at, '\n');
        args.emplace_back(at, end ? end : at + std::strlen(at));
        if (!end) break;
        at = end + 1;
    }
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    g_source_pid = 0;
    return posix_spawn(&g_source_pid, self, nullptr, nullptr, argv.data(), environ) == 0;
}
extern "C" int hanabi_native_file_source_ready(void) {
    return !g_source_ready.empty() && access(g_source_ready.c_str(), F_OK) == 0;
}
extern "C" int hanabi_native_file_source_finished(char* out, int cap) {
    FILE* f = g_source_result.empty() ? nullptr : std::fopen(g_source_result.c_str(), "r");
    if (!f) return 0;
    const std::size_t n = out && cap > 1 ? std::fread(out, 1, (std::size_t)cap - 1, f) : 0;
    std::fclose(f);
    if (out && cap > 0) out[n] = '\0';
    if (g_source_pid > 0) {
        int status = 0;
        if (waitpid(g_source_pid, &status, WNOHANG) == g_source_pid) g_source_pid = 0;
    }
    return 1;
}
extern "C" void hanabi_native_file_source_stop(void) {
    if (g_source_pid > 0) {
        kill(g_source_pid, SIGTERM);
        int status = 0;
        waitpid(g_source_pid, &status, 0);
        g_source_pid = 0;
    }
    if (!g_source_ready.empty()) unlink(g_source_ready.c_str());
    if (!g_source_result.empty()) unlink(g_source_result.c_str());
    g_source_ready.clear();
    g_source_result.clear();
}

// The other process. Deliberately plain: one small window, one view that
// begins a dragging session with the files it was handed when a real press
// lands on it, and one line of result when AppKit says the session ended.
// It never touches a setting, a store or a backend, and it leaves on its own
// if nobody drags it, so a failed gate doesn't strand a window on the box.
@interface HanabiDragSourceView : NSView <NSDraggingSource>
@property(nonatomic, strong) NSArray<NSURL*>* files;
@property(nonatomic, strong) NSString* resultPath;
@end
@implementation HanabiDragSourceView
- (BOOL)acceptsFirstMouse:(NSEvent*)event { (void)event; return YES; }
- (void)drawRect:(NSRect)rect {
    [[NSColor windowBackgroundColor] setFill];
    NSRectFill(rect);
    [@"files" drawAtPoint:NSMakePoint(12, 30)
           withAttributes:@{NSForegroundColorAttributeName : [NSColor labelColor]}];
}
- (NSDragOperation)draggingSession:(NSDraggingSession*)session
    sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
    (void)session; (void)context;
    return NSDragOperationCopy;
}
- (void)draggingSession:(NSDraggingSession*)session
           endedAtPoint:(NSPoint)point
              operation:(NSDragOperation)operation {
    (void)session;
    NSString* line = [NSString stringWithFormat:@"operation=%lu ended=%.0f,%.0f files=%lu\n",
                                                (unsigned long)operation, point.x, point.y,
                                                (unsigned long)self.files.count];
    [line writeToFile:self.resultPath atomically:YES encoding:NSUTF8StringEncoding error:nil];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC),
                   dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
}
- (void)mouseDown:(NSEvent*)event {
    NSMutableArray<NSDraggingItem*>* items = [NSMutableArray array];
    for (NSURL* url in self.files) {
        NSDraggingItem* item = [[NSDraggingItem alloc] initWithPasteboardWriter:url];
        [item setDraggingFrame:NSMakeRect(0, 0, 64, 20) contents:nil];
        [items addObject:item];
    }
    [self beginDraggingSessionWithItems:items event:event source:self];
}
@end

extern "C" int hanabi_native_drag_source_main(int argc, char* argv[]) {
    // --hanabi-drag-source <ready> <result> <screen x> <screen y> <path...>
    if (argc < 7) return 2;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        const CGFloat cx = atof(argv[4]), cy = atof(argv[5]);
        NSWindow* win = [[NSWindow alloc]
            initWithContentRect:NSMakeRect(cx - 70, cy - 40, 140, 80)
                      styleMask:NSWindowStyleMaskBorderless
                        backing:NSBackingStoreBuffered
                          defer:NO];
        win.level = NSFloatingWindowLevel;
        win.hasShadow = YES;
        HanabiDragSourceView* view =
            [[HanabiDragSourceView alloc] initWithFrame:NSMakeRect(0, 0, 140, 80)];
        NSMutableArray<NSURL*>* files = [NSMutableArray array];
        for (int i = 6; i < argc; ++i)
            [files addObject:[NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[i]]]];
        view.files = files;
        view.resultPath = [NSString stringWithUTF8String:argv[3]];
        win.contentView = view;
        [win makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        NSString* ready = [NSString stringWithUTF8String:argv[2]];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 150 * NSEC_PER_MSEC),
                       dispatch_get_main_queue(), ^{
                           [@"ready\n" writeToFile:ready atomically:YES
                                          encoding:NSUTF8StringEncoding error:nil];
                       });
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC),
                       dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
        [NSApp run];
    }
    return 0;
}

extern "C" int hanabi_native_drop_destination_start(const char* directory,
                                                     float cx, float cy) {
    NSWindow* win = the_window();
    if (!win || directory == nullptr || *directory == '\0') return 0;
    char self[4096] = {};
    uint32_t size = sizeof(self);
    if (_NSGetExecutablePath(self, &size) != 0) return 0;
    g_destination_ready = "/tmp/hanabi-drag-destination-" +
                          std::to_string(getpid()) + "-" +
                          std::to_string((long long)time(nullptr)) + ".ready";
    const NSPoint centre = content_to_screen(win, cx, cy);
    std::vector<std::string> args = {self, "--hanabi-drag-destination",
                                     g_destination_ready, directory,
                                     std::to_string(centre.x),
                                     std::to_string(centre.y)};
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    g_destination_pid = 0;
    return posix_spawn(&g_destination_pid, self, nullptr, nullptr, argv.data(),
                       environ) == 0;
}
extern "C" int hanabi_native_drop_destination_ready(void) {
    return !g_destination_ready.empty() &&
           access(g_destination_ready.c_str(), F_OK) == 0;
}
extern "C" void hanabi_native_drop_destination_stop(void) {
    if (g_destination_pid > 0) {
        kill(g_destination_pid, SIGTERM);
        int status = 0;
        waitpid(g_destination_pid, &status, 0);
        g_destination_pid = 0;
    }
    if (!g_destination_ready.empty()) unlink(g_destination_ready.c_str());
    g_destination_ready.clear();
}

// The destination process. One plain window that takes file URLs and
// copies them where it was told, highlighting while a drag is over it the
// way a folder does. It leaves on its own if nobody drops anything.
@interface HanabiDragDestinationView : NSView <NSDraggingDestination>
@property(nonatomic, strong) NSString* directory;
@property(nonatomic, assign) BOOL over;
@property(nonatomic, strong) NSString* landed;
@end
@implementation HanabiDragDestinationView
- (void)drawRect:(NSRect)rect {
    [(self.over ? [NSColor selectedContentBackgroundColor]
                : [NSColor windowBackgroundColor]) setFill];
    NSRectFill(rect);
    NSString* words = self.landed.length > 0 ? self.landed : @"Drop files here";
    NSColor* ink = self.over ? [NSColor whiteColor] : [NSColor labelColor];
    NSDictionary* attrs = @{
        NSForegroundColorAttributeName : ink,
        NSFontAttributeName : [NSFont systemFontOfSize:15 weight:NSFontWeightSemibold],
    };
    const NSSize size = [words sizeWithAttributes:attrs];
    [words drawAtPoint:NSMakePoint((rect.size.width - size.width) / 2,
                                   (rect.size.height - size.height) / 2)
        withAttributes:attrs];
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    (void)sender;
    self.over = YES;
    [self setNeedsDisplay:YES];
    return NSDragOperationCopy;
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
    (void)sender;
    return NSDragOperationCopy;
}
- (void)draggingExited:(id<NSDraggingInfo>)sender {
    (void)sender;
    self.over = NO;
    [self setNeedsDisplay:YES];
}
- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)sender {
    (void)sender;
    return YES;
}
- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    self.over = NO;
    NSPasteboard* board = [sender draggingPasteboard];
    NSArray<NSURL*>* urls = [board
        readObjectsForClasses:@[ [NSURL class] ]
                      options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    NSFileManager* files = [NSFileManager defaultManager];
    [files createDirectoryAtPath:self.directory
     withIntermediateDirectories:YES
                      attributes:nil
                           error:nil];
    int copied = 0;
    for (NSURL* url in urls) {
        NSString* dest = [self.directory
            stringByAppendingPathComponent:[url lastPathComponent]];
        [files removeItemAtPath:dest error:nil];
        if ([files copyItemAtPath:[url path] toPath:dest error:nil]) {
            ++copied;
            self.landed = [url lastPathComponent];
        }
    }
    [self setNeedsDisplay:YES];
    return copied > 0;
}
@end

extern "C" int hanabi_native_drag_destination_main(int argc, char* argv[]) {
    // --hanabi-drag-destination <ready> <directory> <screen x> <screen y>
    if (argc < 6) return 2;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        const CGFloat cx = atof(argv[4]), cy = atof(argv[5]);
        NSWindow* win = [[NSWindow alloc]
            initWithContentRect:NSMakeRect(cx - 130, cy - 90, 260, 180)
                      styleMask:(NSWindowStyleMaskTitled |
                                 NSWindowStyleMaskClosable)
                        backing:NSBackingStoreBuffered
                          defer:NO];
        win.title = @"Filed pictures";
        win.level = NSFloatingWindowLevel;
        win.hasShadow = YES;
        HanabiDragDestinationView* view =
            [[HanabiDragDestinationView alloc] initWithFrame:NSMakeRect(0, 0, 260, 180)];
        view.directory = [NSString stringWithUTF8String:argv[3]];
        [view registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
        win.contentView = view;
        [win makeKeyAndOrderFront:nil];
        NSString* ready = [NSString stringWithUTF8String:argv[2]];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 150 * NSEC_PER_MSEC),
                       dispatch_get_main_queue(), ^{
                           [@"ready\n" writeToFile:ready atomically:YES
                                          encoding:NSUTF8StringEncoding error:nil];
                       });
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC),
                       dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
        [NSApp run];
    }
    return 0;
}
