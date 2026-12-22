#pragma once

// What one frame asked Sokol to draw, and whether Sokol took all of it.
//
// Sokol's immediate-mode buffers are fixed, and a frame that overruns
// one doesn't fail. It drops the rest of the frame in silence, so the window keeps whatever drew early
// and loses the chrome that draws late. That's a defect no geometry
// assertion can see: every widget was built, laid out and "painted" as
// far as the app knows.
//
// So the frame loop records the counts here before it presents, and the
// windowed gate reads them back. Production keeps the same numbers and
// says so once in the log if a frame ever overruns again.

#include <cstdint>

namespace hanabi::draw_budget {

// The sizes Hanabi asks for, in src/sokol_impl.mm. The library fixes
// the window's at 262,144 vertices and 65,536 commands with no way to
// say otherwise (afterhours_gaps.md #652), while Sokol's own default
// for an offscreen context is 65,536 vertices -- which the measured
// layout already overran headless, at 105,651 vertices in a 1710x1074
// window. Neither constant was sized from a frame, and no constant can
// be right for a laptop and a 1890x3360 display at once, so these are
// the floor and the buffers follow the window's area from there.
// Growing also happens after any frame that still overran, because an
// area estimate is a guess and losing the tail of every following
// frame isn't an acceptable way to be wrong.
inline constexpr int kFloorVertices = 163840;
inline constexpr int kFloorCommands = 8192;

struct Sizes {
    int vertices = kFloorVertices;
    int commands = kFloorCommands;
    // Sokol aligns every uniform block to 256 bytes in its per-frame
    // ring, and the backdrop passes spend some of that ring before the
    // UI opens: a lava palette's block is about 14 KB and twelve
    // palettes can stand at once. The ring therefore follows the
    // command cap plus that room, because a ring sized from the cap
    // alone would overflow on exactly the frame the cap allows.
    int uniform_bytes() const { return commands * 256 + 512 * 1024; }
    bool operator==(const Sizes&) const = default;
};

// What a window of this many points gets. The rates come from the
// densest layout anyone has measured -- the RAM fixture's four panes
// of long transcripts, 105,651 vertices and 3,058 commands at
// 1710x1074 -- with room over them, rather than from a live window
// whose panes happened to be quiet. Text columns cap their width, so a
// huge window shouldn't need quite its area's share; the overflow
// growth below is what covers the estimate being wrong anyway.
inline Sizes sizes_for_points(long long width, long long height) {
    const long long area = width > 0 && height > 0 ? width * height : 0;
    const auto rounded = [](long long value, long long step, int floor) {
        const long long up = (value + step - 1) / step * step;
        return static_cast<int>(up > floor ? up : floor);
    };
    return {rounded(area / 20, 16384, kFloorVertices),
            rounded(area / 384, 1024, kFloorCommands)};
}

// Half again, for the frame after one that overran.
inline Sizes grown(Sizes sizes) {
    return {sizes.vertices + sizes.vertices / 2,
            sizes.commands + sizes.commands / 2};
}

struct Counts {
    std::int64_t frames = 0;
    std::int64_t overflow_frames = 0;
    int max_vertices = 0;
    int max_commands = 0;
    int last_vertices = 0;
    int last_commands = 0;
};

inline Counts& counts() {
    static Counts c;
    return c;
}

inline void record(int vertices, int commands, bool overflow) {
    Counts& c = counts();
    ++c.frames;
    if (overflow) ++c.overflow_frames;
    if (vertices > c.max_vertices) c.max_vertices = vertices;
    if (commands > c.max_commands) c.max_commands = commands;
    c.last_vertices = vertices;
    c.last_commands = commands;
}

inline void reset() { counts() = Counts{}; }

}  // namespace hanabi::draw_budget
