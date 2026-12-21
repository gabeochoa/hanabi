#pragma once

// What one frame asked Sokol to draw, and whether Sokol took all of it.
//
// Sokol's immediate-mode buffers are fixed -- 262,144 vertices, 65,536
// commands -- and a frame that overruns one doesn't fail. It drops the
// rest of the frame in silence, so the window keeps whatever drew early
// and loses the chrome that draws late. That's a defect no geometry
// assertion can see: every widget was built, laid out and "painted" as
// far as the app knows.
//
// So the frame loop records the counts here before it presents, and the
// windowed gate reads them back. Production keeps the same numbers and
// says so once in the log if a frame ever overruns again.

#include <cstdint>

namespace hanabi::draw_budget {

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
