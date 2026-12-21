#pragma once

// Which shape a status wears, decided without graphics.
//
// Colour alone was carrying too much here. Waiting drew Done's check in a
// different ink, a cancelled tool call looked exactly like a completed one,
// and badges were words on a tint. A reader who can't separate those inks
// couldn't separate the states at all, which is why the reference gives
// every status a shape of its own (tokens §2.5: check-circle passed, filled
// disc-check done, info-circle, clock pending, x-circle failed, ring
// neutral, question mark unknown).
//
// This file is only the decision. ui/status_glyph_draw.h draws it, and the
// test can hold the decision without a window.

#include <cctype>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>

#include "../ecs/thread_model.h"

namespace hanabi::status_glyph {

enum class Shape {
    CheckCircle,  // passed
    DiscCheck,    // done, filled
    InfoCircle,
    Clock,        // pending, waiting
    XCircle,      // failed
    SlashCircle,  // cancelled: stopped, not broken
    Ring,         // neutral
    Question,     // asking, or a state nobody named
    Bang,         // blocked, warning
    Check,        // the bare review check
    Cross,        // the bare failed X
    Dot,
    Dial,         // the working arc
    Bars,         // paused
    Snowflake,    // frozen
};

inline const char* name_of(Shape s) {
    switch (s) {
        case Shape::CheckCircle: return "check_circle";
        case Shape::DiscCheck: return "disc_check";
        case Shape::InfoCircle: return "info_circle";
        case Shape::Clock: return "clock";
        case Shape::XCircle: return "x_circle";
        case Shape::SlashCircle: return "slash_circle";
        case Shape::Ring: return "ring";
        case Shape::Question: return "question";
        case Shape::Bang: return "bang";
        case Shape::Check: return "check";
        case Shape::Cross: return "cross";
        case Shape::Dot: return "dot";
        case Shape::Dial: return "dial";
        case Shape::Bars: return "bars";
        case Shape::Snowflake: return "snowflake";
    }
    return "ring";
}

// A thread's mark. Three shapes where there used to be one check in two
// inks: asking is a question mark because a question is really parked
// there, waiting is a clock, and only review keeps the check. A failed run
// is a cross rather than the blocked bang, since it stopped instead of
// asking for anything.
inline Shape for_thread(ecs::model::StatusGlyph g, bool failed = false) {
    using G = ecs::model::StatusGlyph;
    if (failed && (g == G::Blocked || g == G::Asking)) return Shape::Cross;
    switch (g) {
        case G::Running: return Shape::Dial;
        case G::Asking: return Shape::Question;
        case G::Blocked: return Shape::Bang;
        case G::Waiting: return Shape::Clock;
        case G::Done: return Shape::Check;
        case G::Paused: return Shape::Bars;
        case G::Frozen: return Shape::Snowflake;
        case G::Idle: return Shape::Dot;
    }
    return Shape::Dot;
}

namespace detail {
inline std::string lowered(std::string_view raw) {
    std::string v;
    v.reserve(raw.size());
    for (char ch : raw) {
        const char c =
            static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        v += (c == '_' || c == '-') ? ' ' : c;
    }
    return v;
}
inline bool has(const std::string& v, std::string_view s) {
    return v.find(s) != std::string::npos;
}
}  // namespace detail

// A badge's shape, from the words it already shows and the tone behind
// them. The words win where they name a state, because "Pending" on an
// accent tint is a clock and not an info mark; the tone decides the rest,
// and a label neither can place gets the question mark the reference keeps
// for an unnamed state.
inline Shape for_badge(std::string_view label, std::string_view tone) {
    const std::string v = detail::lowered(label);
    using detail::has;
    if (has(v, "cancel") || has(v, "abandon") || has(v, "stopped") ||
        has(v, "interrupted") || has(v, "skipped") || has(v, "won't fix") ||
        has(v, "wontfix") || has(v, "invalid"))
        return Shape::SlashCircle;
    if (has(v, "fail") || has(v, "error") || has(v, "rejected") ||
        has(v, "broken") || has(v, "blocked") || has(v, "changes") ||
        has(v, "needs revision") || has(v, "ubn"))
        return has(v, "blocked") ? Shape::Bang : Shape::XCircle;
    if (has(v, "passed") || has(v, "passing") || has(v, "accepted") ||
        has(v, "approved") || has(v, "green"))
        return Shape::CheckCircle;
    if (has(v, "done") || has(v, "landed") || has(v, "closed") ||
        has(v, "resolved") || has(v, "complete") || has(v, "merged") ||
        has(v, "shipped") || has(v, "success"))
        return Shape::DiscCheck;
    if (has(v, "pending") || has(v, "waiting") || has(v, "queued") ||
        has(v, "planned") || has(v, "backlog") || has(v, "in preparation") ||
        has(v, "scheduled") || has(v, "snoozed"))
        return Shape::Clock;
    if (has(v, "in progress") || has(v, "running") || has(v, "working") ||
        has(v, "landing") || has(v, "needs review") || has(v, "in review") ||
        has(v, "review") || has(v, "open") || has(v, "active"))
        return Shape::Dial;
    if (has(v, "warn") || has(v, "attention") || has(v, "high") ||
        has(v, "p0") || has(v, "p1"))
        return Shape::Bang;
    if (has(v, "unknown") || has(v, "unnamed") || v.empty())
        return Shape::Question;
    if (tone == "success" || tone == "ok" || tone == "settled")
        return Shape::CheckCircle;
    if (tone == "danger" || tone == "wrong") return Shape::XCircle;
    if (tone == "warning" || tone == "warn" || tone == "attention")
        return Shape::Bang;
    if (tone == "info" || tone == "accent" || tone == "active")
        return Shape::InfoCircle;
    if (tone == "neutral" || tone == "quiet") return Shape::Ring;
    // A priority word the tables above didn't claim ("Mid", "Low", "P2")
    // is neither good nor bad, and a ring says that without pretending
    // the state is unknown.
    if (has(v, "mid") || has(v, "low") || has(v, "wish") || has(v, "medium") ||
        has(v, "p2") || has(v, "p3") || has(v, "p4") || has(v, "normal"))
        return Shape::Ring;
    return Shape::Question;
}

// What a tool call came to. The row used to know only failure, so a call
// somebody cancelled wore the same nothing as a call that finished.
enum class Outcome { Running, Completed, Failed, Cancelled, Unknown };

inline Outcome tool_outcome(std::string_view status, bool failed) {
    const std::string v = detail::lowered(status);
    using detail::has;
    if (has(v, "cancel") || has(v, "interrupted") || has(v, "stopped") ||
        has(v, "aborted") || has(v, "killed"))
        return Outcome::Cancelled;
    if (failed || has(v, "fail") || has(v, "error") || has(v, "rejected") ||
        has(v, "denied") || has(v, "timeout") || has(v, "timed out"))
        return Outcome::Failed;
    if (has(v, "running") || has(v, "pending") || has(v, "queued") ||
        has(v, "working") || has(v, "started"))
        return Outcome::Running;
    if (has(v, "completed") || has(v, "complete") || has(v, "success") ||
        has(v, "done") || has(v, "passed") || has(v, "settled") ||
        has(v, "delivered") || has(v, "ended"))
        return Outcome::Completed;
    return Outcome::Unknown;
}

// A running word is a claim about now, and the session around it can
// refute that claim. A foreground call in a settled thread never
// reported finishing, so it gets the unknown ring instead of a dot
// grid that pulses forever and a clock that keeps counting. A
// background call really can outlive its turn, so its word stands.
inline Outcome settled_tool_outcome(std::string_view status, bool failed,
                                    bool session_running, bool background) {
    const Outcome o = tool_outcome(status, failed);
    return o == Outcome::Running && !session_running && !background
               ? Outcome::Unknown
               : o;
}

inline Shape for_outcome(Outcome o) {
    switch (o) {
        case Outcome::Running: return Shape::Clock;
        case Outcome::Completed: return Shape::CheckCircle;
        case Outcome::Failed: return Shape::XCircle;
        case Outcome::Cancelled: return Shape::SlashCircle;
        case Outcome::Unknown: return Shape::Ring;
    }
    return Shape::Ring;
}

inline const char* name_of(Outcome o) {
    switch (o) {
        case Outcome::Running: return "running";
        case Outcome::Completed: return "completed";
        case Outcome::Failed: return "failed";
        case Outcome::Cancelled: return "cancelled";
        case Outcome::Unknown: return "unknown";
    }
    return "unknown";
}

// Where a spinner's arc starts, in degrees clockwise from three o'clock.
//
// One turn a second, read off a continuous clock. The element Spinner used
// to read a whole-seconds clock, so it jumped four radians once a second
// and sat still in between; the loading rings had no clock at all. Reduce
// Motion parks the arc at the top, where a capture (anim_time's frozen
// zero) photographs it too.
inline constexpr double kSpinnerPeriodSeconds = 1.0;
inline constexpr float kSpinnerArcDegrees = 110.0f;
inline float spinner_angle(double seconds, bool reduce_motion = false) {
    if (reduce_motion) return -90.0f;
    double turn = std::fmod(seconds / kSpinnerPeriodSeconds, 1.0);
    if (turn < 0.0) turn += 1.0;
    return -90.0f + static_cast<float>(turn * 360.0);
}

// The live marks. A row that's still arriving wears a 3x3 dot grid in
// the slot its outcome will take, and a row that's only waiting for a
// page wears three dots in a line. Both are measured off the reference
// film: 2pt dots on a 4pt pitch for the grid, 4pt dots on a 6pt pitch
// for the ellipsis. Centres are offsets from the mark's own centre, so
// a caller can't put the grid in the wrong slot by arithmetic.
struct DotCentre { float x = 0.0f; float y = 0.0f; };
inline constexpr float kDotGridPitch = 4.0f;
inline constexpr float kDotGridRadius = 1.0f;
inline constexpr DotCentre kDotGrid[9] = {
    {-4, -4}, {0, -4}, {4, -4}, {-4, 0}, {0, 0},
    {4, 0},   {-4, 4}, {0, 4},  {4, 4}};
inline constexpr float kEllipsisPitch = 6.0f;
inline constexpr float kEllipsisRadius = 2.0f;
inline constexpr DotCentre kEllipsis[3] = {{-6, 0}, {0, 0}, {6, 0}};
// The connecting banner's ellipsis is punctuation, not the paging row's
// mark: 3pt dots on a 4pt pitch, down where a baseline would put them.
inline constexpr float kBannerEllipsisRadius = 1.5f;
inline constexpr DotCentre kBannerEllipsis[3] = {{-4, 0}, {0, 0}, {4, 0}};

// One dot's share of the pulse, 0..1. The wave runs diagonally across
// the grid (and along the ellipsis), and a frozen capture phase or
// Reduce Motion leaves every dot at the same resting share, which is
// what the reference film caught.
inline float dot_pulse(DotCentre c, double seconds, bool reduce_motion = false) {
    if (reduce_motion || seconds == 0.0) return 0.5f;
    return 0.5f + 0.5f * static_cast<float>(
                      std::sin(seconds * 4.0 - (c.x + c.y) * 0.35));
}

// Which tool outcomes change under Faces. Only success does, and it takes
// the small smile; a failure keeping its circled cross is the point,
// because a face in the alarm ink would say less than the cross does.
inline bool faces_outcome(Outcome o) { return o == Outcome::Completed; }

// Element icons the atlas doesn't honestly carry. Calendar was a clock,
// person was a hand, warning and error shared a no-entry sign, and
// delete, edit, undo and reopen all drew the same X.
enum class Icon { Calendar, Person, Warning, Error, Delete, Edit, Undo, Reopen };

inline std::optional<Icon> drawn_icon(std::string_view name) {
    if (name == "calendar") return Icon::Calendar;
    if (name == "person" || name == "user" || name == "owner") return Icon::Person;
    if (name == "warning" || name == "alert") return Icon::Warning;
    if (name == "error" || name == "failed") return Icon::Error;
    if (name == "delete" || name == "trash" || name == "remove") return Icon::Delete;
    if (name == "edit" || name == "pencil") return Icon::Edit;
    if (name == "undo") return Icon::Undo;
    if (name == "reopen" || name == "restore" || name == "retry") return Icon::Reopen;
    return std::nullopt;
}

}  // namespace hanabi::status_glyph
