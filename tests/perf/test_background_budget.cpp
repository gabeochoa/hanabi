// The backdrop's frame budget, at the window Gabe reported it on.
//
// Two kinds of assertion, because the defect was both. The counts are
// exact: every animated scene renders at a texel size chosen for its
// smallest feature, the pool hands back the newest field rather than a
// queue of stale ones, and parallel rows make the same picture one
// thread makes. The milliseconds are a ceiling on the MINIMUM of several
// thread-CPU readings -- contention only ever adds time, so the minimum
// is the least polluted estimate of what the field itself costs, and a
// shared box can't make a cheap field look expensive in every reading.
//
// The ceiling is per field on one thread, and the pool renders on four.
// A scene at the ceiling is therefore about a third of a 60 fps frame in
// wall time, which leaves the frame thread its own work and the machine
// its other lanes. The shipped evaluator fails this by a lot: at this
// size deep-current cost about 150 ms a field, flock 97, fogline 46 and
// smoke 30, all of them at a blanket 3-point texel, and none of them
// could have moved at the display's cadence however the frames were
// scheduled. docs/perf/BACKDROP.md has the table.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <time.h>

#include "../../src/frame_activity.h"
#include "../../src/ui/background_render.h"

#if defined(__APPLE__)
#include <pthread/qos.h>
#endif

namespace bg = hanabi::background;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

static unsigned long long cpu_ns() {
    struct timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<unsigned long long>(ts.tv_sec) * 1000000000ULL +
           static_cast<unsigned long long>(ts.tv_nsec);
}

// Gabe's window, and uniforms in the shape the shell files: a pointer in
// the pane so the pointer terms run, scroll and a stream rate so the
// scenes that read them aren't measured on their cheapest branch.
static bg::FieldJob job(bg::Preset preset, double time) {
    bg::Uniforms u;
    u.resolution[0] = 1709.0f;
    u.resolution[1] = 1050.0f;
    u.time = static_cast<float>(time);
    u.mouse[0] = 683.0f;
    u.mouse[1] = 420.0f;
    u.mouse_inside = true;
    u.scroll = 400.0f;
    u.stream_rate = 2.0f;
    u.accent = {0.42f, 0.55f, 1.0f, 1.0f};
    u.highlight = {0.7f, 0.5f, 0.95f, 1.0f};
    u.success = {0.25f, 0.75f, 0.45f, 1.0f};
    u.bubble = {0.15f, 0.25f, 0.35f, 1.0f};
    u.foreground = {0.9f, 0.9f, 0.92f, 1.0f};
    u.thread_hash = bg::hash_id("t2");
    u.background = {0.08f, 0.08f, 0.10f, 1.0f};
    u.attention = {0.95f, 0.45f, 0.10f, 1.0f};
    bg::FieldJob out;
    out.preset = preset;
    out.palette = {{0.08, 0.08, 0.10}, {0.42, 0.55, 1.0},
                   {0.9, 0.9, 0.92}, {0.5, 0.5, 0.55}, true};
    out.scene = bg::scene_for(preset, u);
    out.base = {0.08f, 0.08f, 0.10f, 1.0f};
    out.scrim = 0.32f;
    out.win_w = 1709.0f;
    out.win_h = 1050.0f;
    out.time = time;
    out.scale = 2.0f;
    return out;
}

int main() {
    std::printf("=== test_background_budget ===\n");
#if defined(__APPLE__)
    // A windowed UI thread runs at user-interactive QoS; without it the
    // scheduler parks this on an efficiency core and the ceiling measures
    // the scheduler. The click sweep learned this the same way.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    const double ceiling = [] {
        const char* v = std::getenv("HANABI_BACKDROP_BUDGET_MS");
        return v != nullptr && *v != '\0' ? std::atof(v) : 32.0;
    }();

    int animated = 0;
    for (const auto& entry : bg::kPresets) {
        if (!bg::animated(entry.preset)) {
            CHECK(!bg::backdrop_animating(entry.preset, false, true, true, false));
            continue;
        }
        ++animated;
        // Moving only where a person can see it move.
        CHECK(bg::backdrop_animating(entry.preset, false, true, true, false));
        CHECK(!bg::backdrop_animating(entry.preset, true, true, true, false));
        CHECK(!bg::backdrop_animating(entry.preset, false, false, true, false));
        CHECK(!bg::backdrop_animating(entry.preset, false, true, false, false));
        CHECK(!bg::backdrop_animating(entry.preset, false, true, true, true));

        double best = 1e18;
        bg::FieldPixels field;
        for (int i = 0; i < 8; ++i) {
            const unsigned long long t0 = cpu_ns();
            field = bg::render_field(job(entry.preset, 100.0 + i * 0.37));
            const double ms = static_cast<double>(cpu_ns() - t0) / 1.0e6;
            if (i > 0) best = std::min(best, ms);  // the first warms the caches
        }
        const bg::FieldSize want = bg::field_size(entry.preset, 1709.0f, 1050.0f);
        std::printf("%-14s texel=%4.0fpt %4dx%-4d %6d texels  %6.2f ms/field "
                    "(min of 7, one thread)\n",
                    entry.key, static_cast<double>(bg::texel_points(entry.preset)),
                    field.w, field.h, field.w * field.h, best);
        CHECK(field.w == want.w && field.h == want.h);
        CHECK(field.pixels.size() ==
              static_cast<std::size_t>(field.w) * field.h * 4);
        CHECK(best < ceiling);
        // A field that paints one flat colour would be very fast and
        // entirely wrong, so the budget never stands on its own.
        int low = 255, high = 0;
        for (std::size_t i = 0; i + 3 < field.pixels.size(); i += 4) {
            low = std::min(low, static_cast<int>(field.pixels[i]));
            high = std::max(high, static_cast<int>(field.pixels[i]));
            CHECK(field.pixels[i + 3] == 255);
            if (failures > 20) break;
        }
        CHECK(high - low > 8);
    }
    // Fourteen scenes move, plus the diagnostic test card.
    CHECK(animated == 15);
    // The detailed scenes keep the texel they always had. This is the
    // assertion that stops a future speed pass from buying its numbers
    // with the birds.
    for (auto preset : {bg::Preset::Embers, bg::Preset::Flock, bg::Preset::Beach,
                        bg::Preset::Orbit, bg::Preset::DeepCurrent,
                        bg::Preset::TestCard})
        CHECK(bg::texel_points(preset) == 3.0f);

    // The pool: parallel rows make the picture one thread makes, and a
    // burst of requests collapses to the newest rather than queueing
    // stale fields behind each other.
    {
        bg::FieldWorker worker;
        const bg::FieldPixels alone = bg::render_field(job(bg::Preset::Flock, 40.0));
        worker.request(job(bg::Preset::Flock, 40.0));
        std::optional<bg::FieldPixels> got;
        for (int i = 0; i < 2000 && !got; ++i) {
            got = worker.take();
            if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(got.has_value());
        if (got) {
            CHECK(got->w == alone.w && got->h == alone.h);
            CHECK(got->pixels == alone.pixels);
        }
        // Sixty requests in a burst, as sixty frames would make them if
        // the machine stalled: what comes back is the last clock asked
        // for, and a handful of fields ever land, never sixty.
        for (int i = 0; i < 60; ++i) {
            bg::FieldJob j = job(bg::Preset::Flock, 100.0 + i);
            j.identity = 7;
            worker.request(std::move(j));
        }
        int landed = 0;
        double newest = 0;
        for (int i = 0; i < 4000 && newest < 159.0; ++i) {
            if (auto pixels = worker.take()) {
                ++landed;
                newest = pixels->time;
                CHECK(pixels->identity == 7);
                worker.recycle(std::move(pixels->pixels));
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        std::printf("burst of 60 requests: %d fields landed, newest t=%.0f\n",
                    landed, newest);
        CHECK(newest == 159.0);
        CHECK(landed <= 6);
    }

    // The cadence the policy gives a moving backdrop, in counts: ten
    // seconds of 120 Hz callbacks is about six hundred frames, where the
    // shipped policy -- which had no signal to read -- gave twenty.
    {
        const auto frames_in = [](bool backdrop) {
            hanabi::FrameActivityPolicy policy;
            int frames = 0;
            for (std::uint64_t now = 0; now < 10000000; now += 8333) {
                hanabi::FrameSignals s;
                s.backdrop = backdrop;
                if (policy.decide(now, s).render) {
                    ++frames;
                    policy.rendered(now);
                }
            }
            return frames;
        };
        std::printf("ten seconds: %d frames moving, %d still\n", frames_in(true),
                    frames_in(false));
        CHECK(frames_in(true) >= 580);
        CHECK(frames_in(false) <= 25);
    }

    if (failures == 0) std::printf("OK\n");
    else std::printf("%d FAILURE(S)\n", failures);
    return failures == 0 ? 0 : 1;
}
