#pragma once

// Filing a thread, as one act with one way back.
//
// Pinning, settling, snoozing and archiving used to be four gestures with
// four different receipts: a pin could be taken back, an archive only if
// it happened to be part of a bulk selection, and a settle or a snooze
// not at all. This is the shared arithmetic behind doing them the same
// way. Whether a thread IS settled still belongs entirely to
// core/thread_settlement.h; the caller asks it and hands the answer in,
// because a second copy of those rules is how a row and its undo would
// come to disagree about where a thread was before you touched it.
//
// An act is a verb over however many threads the gesture named -- one row,
// a dragged range, a whole selection -- and it leaves exactly one notice
// for five seconds. Undo restores the snapshot taken before the act
// rather than running an inverse verb, which is the part that matters
// for a mixed selection: un-archiving is not the opposite of an act that
// also woke a snooze, and settling a thread that was settled by the idle
// rule has to give back the rule's thread, not a manual record.

#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "thread_settlement.h"

namespace hanabi::lifecycle {

inline constexpr float kUndoSeconds = 5.0f;

enum class Verb {
    Pin,
    Unpin,
    Settle,
    Unsettle,
    Snooze,
    Wake,
    Archive,
    Unarchive,
    // Dropping a row on a section. These say where the thread should
    // end up rather than which flag to flip, because a settled pin
    // dropped on the live list needs both halves undone before it is
    // anywhere the reader can see it.
    FilePinned,
    FileActive,
    FileSettled,
    ToggleRead,
};

// What the caller found, one thread at a time.
struct Facts {
    bool known = false;
    bool pinned = false;
    bool settled = false;
    bool snoozed = false;
    bool archived = false;
};

inline bool changes(Verb verb, const Facts& f, std::optional<std::int64_t> until,
                    std::optional<std::int64_t> snoozed_until) {
    if (!f.known) return false;
    switch (verb) {
        case Verb::Pin: return !f.pinned;
        case Verb::Unpin: return f.pinned;
        case Verb::Settle: return !f.settled && !f.archived;
        case Verb::Unsettle: return f.settled;
        case Verb::Snooze: return until.has_value() && snoozed_until != until;
        case Verb::Wake: return f.snoozed;
        case Verb::Archive: return !f.archived;
        case Verb::Unarchive: return f.archived;
        case Verb::FilePinned:
            return !f.pinned || f.settled || f.snoozed || f.archived;
        case Verb::FileActive:
            return f.pinned || f.settled || f.snoozed || f.archived;
        case Verb::FileSettled: return !f.settled || f.snoozed || f.archived;
        case Verb::ToggleRead: return true;
    }
    return false;
}

inline const char* done_word(Verb verb) {
    switch (verb) {
        case Verb::Pin:
        case Verb::FilePinned: return "pinned";
        case Verb::Unpin: return "unpinned";
        case Verb::Settle:
        case Verb::FileSettled: return "settled";
        case Verb::Unsettle: return "un-settled";
        case Verb::Snooze: return "snoozed";
        case Verb::Wake: return "woken";
        case Verb::Archive: return "archived";
        case Verb::Unarchive: return "unarchived";
        case Verb::FileActive: return "back in the live list";
        case Verb::ToggleRead: return "updated";
    }
    return "updated";
}

inline std::string notice(Verb verb, int count) {
    if (verb == Verb::FileActive)
        return count == 1 ? "Thread is back in the live list"
                          : std::to_string(count) + " threads are back in the live list";
    return count == 1 ? "Thread " + std::string(done_word(verb))
                      : std::to_string(count) + " threads " + done_word(verb);
}

// What the notice says once you take the act back. A plain verb gets its
// opposite by name, because "Thread unpinned" is clearer than
// "restored"; a drop that moved several flags at once has no single
// opposite, so it says the thread went back where it was.
inline std::string restored_notice(Verb verb, int count) {
    const auto say = [count](const char* word) {
        return count == 1 ? "Thread " + std::string(word)
                          : std::to_string(count) + " threads " + word;
    };
    switch (verb) {
        case Verb::Pin: return say("unpinned");
        case Verb::Unpin: return say("pinned");
        case Verb::Settle: return say("un-settled");
        case Verb::Unsettle: return say("settled");
        case Verb::Snooze: return say("woken");
        case Verb::Wake: return say("snoozed");
        case Verb::Archive: return say("unarchived");
        case Verb::Unarchive: return say("archived");
        default: return say("restored");
    }
}

inline const char* verb_word(Verb verb) {
    switch (verb) {
        case Verb::Pin: return "Pin";
        case Verb::Unpin: return "Unpin";
        case Verb::Settle: return "Settle";
        case Verb::Unsettle: return "Un-settle";
        case Verb::Snooze: return "Snooze";
        case Verb::Wake: return "Wake";
        case Verb::Archive: return "Archive";
        case Verb::Unarchive: return "Unarchive";
        case Verb::FilePinned: return "Move to Pinned";
        case Verb::FileActive: return "Move to the live list";
        case Verb::FileSettled: return "Move to Settled";
        case Verb::ToggleRead: return "Toggle read";
    }
    return "";
}

inline std::string act_label(Verb verb, int count) {
    return std::string(verb_word(verb)) + " " + std::to_string(count) +
           (count == 1 ? " thread" : " threads");
}

// One thread as it stood before an act. The settlement record rides
// whole rather than as a settled-or-not flag: a thread the idle rule
// filed usually has no record at all, and putting that nothing back is
// the only way the rule keeps owning it.
struct Snapshot {
    std::string id;
    bool pinned = false;
    settlement::Record settlement;
    bool archived = false;
    std::optional<std::int64_t> snoozed_until;
};

struct Undo {
    Verb verb = Verb::Settle;
    std::vector<Snapshot> before;
};

struct Act {
    Verb verb = Verb::Settle;
    std::vector<std::string> ids;
    std::optional<std::int64_t> until;
    bool confirmed = false;
    // The selection the act came from: threads it changed leave the
    // selection, the way a bulk archive already lets its successes go.
    bool from_selection = false;
};

// Where a dragged row can land. Needs you and the status sections aren't
// here, and neither are Spaces or folders: those are derived from the
// work or owned by the backend's filing, and a drop that quietly meant
// "unsettle this" while pointing at a Space would be a lie about what
// the gesture did.
enum class Section { None, Pinned, Active, Settled, Snoozed, Archived };

inline Section section_of(std::string_view key) {
    if (key == "pinned") return Section::Pinned;
    if (key == "settled") return Section::Settled;
    if (key == "snoozed") return Section::Snoozed;
    if (key == "archived") return Section::Archived;
    if (key == "recent" || key == "personal" || key == "threads" ||
        key == "ungrouped" || key == "custom")
        return Section::Active;
    return Section::None;
}

inline std::optional<Verb> drop_verb(Section from, Section to) {
    if (to == Section::None || to == Section::Snoozed ||
        to == Section::Archived || from == to)
        return std::nullopt;
    switch (to) {
        case Section::Pinned: return Verb::FilePinned;
        case Section::Active:
            return from == Section::Snoozed ? Verb::Wake : Verb::FileActive;
        case Section::Settled: return Verb::FileSettled;
        default: return std::nullopt;
    }
}

// A section as it drew last frame, header included. The drop asks last
// frame's geometry because the sections below the one being dragged
// from haven't rendered yet on the release frame, and a gesture that
// only knew about the top half of the list would drop rows into it.
struct Band {
    std::string key;
    float top = 0.0f;
    float bottom = 0.0f;
};

inline const Band* band_at(const std::vector<Band>& bands, float y) {
    for (const Band& b : bands)
        if (y >= b.top && y < b.bottom) return &b;
    return nullptr;
}

// The contiguous parents between the row a range started on and the
// visual row under the pointer. Children are blanks in `visual`: they
// take up room on screen but they aren't filing targets, so a drag
// across an open family still prices its range in rows the reader sees.
inline std::vector<std::string> range_ids(const std::vector<std::string>& visual,
                                          const std::string& anchor,
                                          int hover_visual) {
    const auto at = std::find(visual.begin(), visual.end(), anchor);
    if (at == visual.end() || visual.empty()) return {};
    const int from = static_cast<int>(at - visual.begin());
    const int to = std::clamp(hover_visual, 0, static_cast<int>(visual.size()) - 1);
    std::vector<std::string> out;
    for (int i = std::min(from, to); i <= std::max(from, to); ++i)
        if (!visual[static_cast<std::size_t>(i)].empty())
            out.push_back(visual[static_cast<std::size_t>(i)]);
    return out;
}

inline int visual_row_at(float y, float rows_top, float row_h, int rows) {
    if (rows <= 0 || row_h <= 0.0f) return 0;
    return std::clamp(static_cast<int>((y - rows_top) / row_h), 0, rows - 1);
}

// A range drag in flight, from a row's hover button.
struct Range {
    std::string section;
    std::string anchor;
    Verb verb = Verb::Settle;
    std::vector<std::string> ids;
    bool cancelled = false;
    [[nodiscard]] bool active() const { return !anchor.empty(); }
    [[nodiscard]] bool holds(const std::string& id) const {
        return active() &&
               std::find(ids.begin(), ids.end(), id) != ids.end();
    }
};

struct SnoozeWrite {
    std::string id;
    std::optional<std::int64_t> until;
};

struct ReadWrite {
    std::string id;
    bool read = true;
};

struct State {
    // Acts other systems asked for. The bulk system drains these at the
    // top of a frame, before the sidebar draws, so a tab menu or a
    // Settings row doesn't need to know how filing works.
    std::vector<Act> requests;
    std::optional<Undo> undo;
    bool undo_requested = false;
    std::optional<Act> pending_confirm;
    Range range;
    std::vector<Band> bands_shown;
    std::vector<Band> bands;
    // What a live row drag would do if it ended here, recomputed each
    // frame the pointer moves. The pill and the drop read the same
    // answer, so they can't promise different things.
    std::optional<Verb> drop;
    std::string drop_section;
    // Snooze and read writes wait their turn. The inbox driver takes one
    // request at a time and refuses a second write for a thread it is
    // still saving, both of which a bulk snooze and its undo would hit
    // immediately if they wrote straight through.
    std::deque<SnoozeWrite> snooze_writes;
    std::deque<ReadWrite> read_writes;
    // Threads the reader marked unread on purpose, by the sequence they
    // were marked at. An open pane marks its thread read whenever the
    // end is on screen, so without this the chord would undo itself on
    // the next frame. New activity past the sequence hands the thread
    // back to the ordinary rule.
    std::map<std::string, std::int64_t> unread_held;

    void ask(Verb verb, std::vector<std::string> ids,
             std::optional<std::int64_t> until = std::nullopt,
             bool from_selection = false) {
        if (ids.empty()) return;
        requests.push_back(Act{verb, std::move(ids), until, false, from_selection});
    }
    void ask_one(Verb verb, const std::string& id,
                 std::optional<std::int64_t> until = std::nullopt) {
        ask(verb, {id}, until);
    }
    // A snooze pick from any menu: a time means snooze, no time means
    // the same row read "Snoozed until ..." and picking it wakes it.
    void ask_snooze(const std::string& id, std::optional<std::int64_t> until) {
        ask_one(until ? Verb::Snooze : Verb::Wake, id, until);
    }
    [[nodiscard]] bool holds_unread(const std::string& id,
                                    std::int64_t newest_seq) const {
        const auto it = unread_held.find(id);
        return it != unread_held.end() && newest_seq <= it->second;
    }
};

}  // namespace hanabi::lifecycle
