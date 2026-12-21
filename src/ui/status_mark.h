#pragma once

#include <string>
#include <unordered_map>

// The status mark, drawn.
//
// One picture per status, in one place, because two surfaces draw it: the
// sidebar row and the tab strip. "The same status in both places" is a promise
// about the PICTURE as much as about the classification, so the geometry lives
// here rather than being copied into each.
//
// The classification is ecs::model::status_glyph (src/ecs/thread_model.h),
// which is graphics-free and unit-tested; this is only its ink.

#include "../ecs/thread_model.h"
#include "icons.h"
#include "faces.h"
#include "face_marks.h"
#include "status_glyph_draw.h"
#include <optional>
#include "theme.h"
#include "viewport.h"

namespace hanabi::status_mark {

using Glyph = ecs::model::StatusGlyph;

// The Faces set (Settings > Appearance > Icons; reference_gaps.md D51). Which
// face a status wears, and whether it moves, is ui/face_marks.h. The motion
// state is refreshed once a frame by whoever draws marks: the clock (frame dt,
// so a scripted run is deterministic), Reduce Motion, and whether the app is
// in front / its window can be seen.
inline bool& faces_on() {
    static bool on = false;
    return on;
}
struct FaceMotion {
    double clock = 0.0;
    bool reduceMotion = false;
    bool appActive = true;
    bool windowVisible = true;
    // A face's clock jumps the gap to the frame that draws it (main.cpp):
    // faces animate on frames drawn for another reason and never wake the
    // loop themselves (iss-xxxx).
    unsigned long movedDraws = 0;   // every moving draw, for scripted checks
};
inline FaceMotion& faces_motion() {
    static FaceMotion m;
    return m;
}
// What each sidebar row's Faces mark was last frame, by session id, and
// whether it was moving (scripted checks only: written under E2E builds).
struct RowMarkSeen {
    faces::Mark mark;
    bool moving = false;
};
inline std::unordered_map<std::string, RowMarkSeen>& row_marks_seen() {
    static std::unordered_map<std::string, RowMarkSeen> m;
    return m;
}
inline std::unordered_map<std::string, RowMarkSeen>& header_marks_seen() {
    static std::unordered_map<std::string, RowMarkSeen> m;
    return m;
}
// At the start of a drawn frame: the clock moves.
inline void faces_advance(double dt) {
    auto& m = faces_motion();
    m.clock += dt;
}

// A face's cells, `h` tall measured on the ROW box (faces::kRow*: room for
// every frame, so nothing is cut; the reference's 8pt, D123456789 / iss-xxxx),
// centred on (cx, cy).
inline void draw_cells(const faces::Cell* cells, std::size_t n, float cx, float cy, float h,
                       theme::Color c) {
    const float scale = h / faces::kRowH;
    const float x0 = cx - (faces::kRowX + faces::kRowW * 0.5f) * scale;
    const float y0 = cy - (faces::kRowY + faces::kRowH * 0.5f) * scale;
    for (std::size_t i = 0; i < n; ++i) {
        const faces::Cell& k = cells[i];
        afterhours::draw_rectangle(
            RectangleType{x0 + k.x * scale, y0 + k.y * scale, k.w * scale, k.h * scale}, c);
    }
}
inline void draw_face(faces::Face f, float cx, float cy, float h, theme::Color c) {
    const auto cells = faces::cells(f);
    draw_cells(cells.data, cells.size, cx, cy, h, c);
}
// A face in its own box (chrome: the shelf), `h` tall, centred on (cx, cy).
inline void draw_face_boxed(faces::Face f, float cx, float cy, float h, theme::Color c) {
    const faces::Box b = faces::box_of(f);
    const float scale = h / b.h;
    const float x0 = cx - (b.x + b.w * 0.5f) * scale;
    const float y0 = cy - (b.y + b.h * 0.5f) * scale;
    const auto cells = faces::cells(f);
    for (std::size_t i = 0; i < cells.size; ++i) {
        const faces::Cell& k = cells.data[i];
        afterhours::draw_rectangle(
            RectangleType{x0 + k.x * scale, y0 + k.y * scale, k.w * scale, k.h * scale}, c);
    }
}
// A mark: its moving frame when it plays, else its still face.
// Cells in an explicit box (chrome draws an animation in its face's own box).
inline void draw_cells_in(const faces::Cell* cells, std::size_t n, faces::Box b, float cx, float cy, float h,
                          theme::Color c) {
    const float scale = h / b.h;
    const float x0 = cx - (b.x + b.w * 0.5f) * scale;
    const float y0 = cy - (b.y + b.h * 0.5f) * scale;
    for (std::size_t i = 0; i < n; ++i) {
        const faces::Cell& k = cells[i];
        afterhours::draw_rectangle(RectangleType{x0 + k.x * scale, y0 + k.y * scale, k.w * scale, k.h * scale}, c);
    }
}

// The frame a moving mark shows now, and when it next changes. A finish wave
// is a once-play on its own clock; everything else loops on the shared one.
struct MovingFrame {
    std::size_t frame = 0;
    double nextChangeIn = 1e9;
};
inline MovingFrame moving_frame(const faces::Mark& m, const faces::Anim& a, double clock) {
    if (m.once) {
        MovingFrame f{faces::frame_once(a, m.onceT), 1e9};
        if (m.onceT < a.duration)
            f.nextChangeIn = std::min(faces::next_change_in(a, m.onceT, 0.0), a.duration - m.onceT);
        return f;
    }
    const double rest = faces::rest_for(a, m.urgent);
    return {faces::frame_at(a, clock, rest), faces::next_change_in(a, clock, rest)};
}

inline void draw_faces(const faces::Mark& m, float cx, float cy, float h, theme::Color c) {
    FaceMotion& mo = faces_motion();
    if (faces::plays(m, mo.reduceMotion, mo.appActive, mo.windowVisible)) {
        const faces::Anim a = faces::anim(*m.moves);
        const MovingFrame f = moving_frame(m, a, mo.clock);
        const auto cells = faces::frame_cells(a, f.frame);
        draw_cells(cells.data, cells.size, cx, cy, h, c);
        ++mo.movedDraws;
        return;
    }
    draw_face(m.still, cx, cy, h, c);
}

// A VIEWS-list face (chrome): Home and Pinned blink calmly in their face's
// own box (D123456789); every other shelf face is still.
inline void draw_shelf_face(faces::Face f, float cx, float cy, float h, theme::Color c) {
    FaceMotion& mo = faces_motion();
    if (const auto motion = faces::shelf_motion(f)) {
        const faces::Mark m{f, motion};
        if (faces::plays(m, mo.reduceMotion, mo.appActive, mo.windowVisible)) {
            const faces::Anim a = faces::anim(*motion);
            const MovingFrame fr = moving_frame(m, a, mo.clock);
            const auto cells = faces::frame_cells(a, fr.frame);
            draw_cells_in(cells.data, cells.size, a.box, cx, cy, h, c);
            ++mo.movedDraws;
            return;
        }
    }
    draw_face_boxed(f, cx, cy, h, c);
}

inline theme::Color color_for(Glyph glyph) {
    switch (glyph) {
        case Glyph::Running: return theme::accent();
        // A question and a clock share the attention ink in the reference.
        // Their shapes are what tell them apart, which is the whole point
        // of drawing shapes at all.
        case Glyph::Asking: return theme::warning();
        case Glyph::Blocked: return theme::status_blocked();
        case Glyph::Waiting: return theme::warning();
        case Glyph::Done: return theme::highlight();  // the review check is violet
        // A brake is not an alarm. Both read as quiet-and-stopped rather
        // than as something wanting the reader.
        case Glyph::Frozen: return theme::text_faint();
        case Glyph::Paused: return theme::text_faint();
        case Glyph::Idle: return theme::text_faint();
    }
    return theme::text_faint();
}

// The mark's own extent, from the reference's sidebar measurements: asking
// and blocked stand tallest because a question mark and a bang need the
// height to read at all, the clock, check, cross, pause and dial sit at 11,
// and idle is a 9 dot. Font points there aren't ink here -- a 16 question
// mark inks about 13 -- so the tall pair keeps the height the bang was
// already measured at.
inline float size_for(status_glyph::Shape shape) {
    using S = status_glyph::Shape;
    switch (shape) {
        case S::Question: return 13.0f;
        case S::Bang: return 13.0f;
        case S::Snowflake: return 12.0f;
        case S::Dot: return 9.0f;
        default: return 11.0f;
    }
}

// An Faces face's frame height in a mark slot, on a row and a tab alike -- the
// height of the ROW box, so the face itself is ~6.5pt and the box ~9.9pt wide,
// inside the 10pt slot (the reference's Size.facesFace, D123456789 / iss-xxxx).
inline constexpr float kFaceH = 8.0f;

// Where the mark's centre sits relative to the slot's own. The reference
// draws it above the row's midline; without this every glyph reads a
// row-half low.
inline constexpr float kMarkDx = 0.0f;
inline constexpr float kMarkDy = -1.0f;

// Draw the status mark centered inside `rect`. Every row draws SOMETHING
// here -- a settled row gets the plain dot, never a blank -- so no row
// reads as unlabeled or second-class, and every state has a shape of its
// own (ui/status_glyph.h decides, ui/status_glyph_draw.h draws).
//
// Waiting used to wear Done's exact check geometry in a different ink,
// under a comment claiming it shared Blocked's bang. Nothing asserted the
// drawn shape, so the check had no way to fail; tests/unit/test_status_glyph.cpp
// holds the shapes now.
//
// `bg` is what this row is actually painting on: the bang is drawn with
// hand-composited antialiasing and the idle dot is pre-blended to 35%, and
// either one against the wrong colour is a visible halo. The row's own fill
// changes under the pointer, so the caller passes it rather than this
// assuming the sidebar's.
inline void draw(RectangleType rect, Glyph glyph,
             theme::Color bg, bool failed = false, const faces::Moment& moment = {}) {
    const float cx = rect.x + rect.width * 0.5f + hanabi::viewport::px(kMarkDx);
    const float cy = rect.y + rect.height * 0.5f + hanabi::viewport::px(kMarkDy);
    theme::Color c = color_for(glyph);
    if (faces_on()) {
        if (const auto mark = faces::mark_for(glyph, failed, moment)) {
            draw_faces(*mark, cx, cy, hanabi::viewport::px(kFaceH), c);
            return;
        }
    }
    const status_glyph::Shape shape = status_glyph::for_thread(glyph, failed);
    if (shape == status_glyph::Shape::Cross) c = theme::danger();
    // Idle is muted at 35% in the reference, not a full-strength dot
    // competing with the marks that mean something. Pre-blended, because a
    // primitive can't alpha-blend here.
    if (shape == status_glyph::Shape::Dot)
        c = theme::over(theme::Color{c.r, c.g, c.b, 89}, bg);
    status_glyph::draw(shape, cx, cy, size_for(shape), c, bg);
}

}  // namespace hanabi::status_mark
