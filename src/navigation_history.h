#pragma once

// Recent threads and the history swipe, as values.
//
// Neither of these needed a new idea about where a reader has been. The
// command system already notes each pane's journey for Back and Forward,
// and a thread becomes recent simply by being the one on screen. What
// lives here is the arithmetic those facts feed: how a most-recent-first
// list moves when a thread is read again, how a held switcher wraps, and
// when a horizontal trackpad scroll has become a swipe back rather than
// scrolling that happened to drift sideways.
//
// The tracker speaks in finger points, with the reader's fingers moving
// right as positive. The native bridge has already taken the operating
// system's natural-scrolling choice out of AppKit's delta, so this file
// never has to know which way somebody set that switch. Fingers right
// pulls the previous place in from the left, the way it does in a browser;
// fingers left goes forward again.
//
// A swipe commits when the fingers lift, not when the threshold passes.
// That keeps the whole gesture takeable back: swipe most of the way, change
// your mind, come back, and nothing moved. Momentum never reaches this file
// at all, because momentum is the trackpad finishing a gesture the reader
// has already ended, and letting it count would let one flick walk several
// steps of history.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::navigation {

// Enough threads to be worth switching among, few enough that the list
// stays a record of this sitting rather than a second catalog.
inline constexpr std::size_t kRecentCap = 24;

// Note a thread as the one being read now. Reading a thread again moves
// it to the front instead of naming it twice, which is the whole point of
// a recent list: the thread you keep coming back to stays one step away.
inline void note_recent(std::vector<std::string>& recent,
                        const std::string& id) {
    if (id.empty()) return;
    std::erase(recent, id);
    recent.insert(recent.begin(), id);
    if (recent.size() > kRecentCap) recent.resize(kRecentCap);
}

// One step through the switcher's list, wrapping at either end. A list
// with nothing to step to keeps its place, so the caller can ask without
// first proving there's somewhere to go.
inline constexpr int recent_index_after(int at, int count, int delta) {
    if (count <= 1 || delta == 0) return at;
    const int next = (at + delta) % count;
    return next < 0 ? next + count : next;
}

// The command id a jump slot names, and back again. The ids are the
// registry's public spelling, so both directions live beside each other
// rather than one in the registry and one in the command system.
inline std::string jump_command(int slot) {
    return "thread.jump." + std::to_string(slot);
}

inline constexpr int jump_slot_of(std::string_view id) {
    constexpr std::string_view prefix = "thread.jump.";
    if (!id.starts_with(prefix) || id.size() != prefix.size() + 1) return 0;
    const char digit = id.back();
    return digit >= '1' && digit <= '9' ? digit - '0' : 0;
}

enum class SwipePhase { Began, Changed, Ended, Cancelled };

// How far fingers travel before the gesture picks an axis, and how far
// before lifting them walks the history. Twelve points is past the drift
// a deliberate vertical scroll makes and short enough that the indicator
// arrives while the fingers are still deciding; seventy-two is a swipe
// somebody meant, with room to come back from it.
inline constexpr double kSwipeLockPoints = 12.0;
inline constexpr double kSwipeCommitPoints = 72.0;

struct SwipeTracker {
    bool live = false;    // fingers are down and the gesture is still ours
    bool locked = false;  // the axis came out horizontal
    double x = 0.0;       // finger points since the gesture began
    double y = 0.0;

    void reset() { *this = {}; }

    // The gesture turned out to belong to something else -- a code block
    // that can still scroll sideways, say. It stays dead until the fingers
    // lift, so the second half of one scroll can't re-litigate the first.
    void surrender() {
        locked = false;
        x = 0.0;
        y = 0.0;
        live = true;
        surrendered_ = true;
    }

    [[nodiscard]] bool surrendered() const { return surrendered_; }

    // Which way lifting now would walk: -1 back, 1 forward, 0 nowhere.
    // The indicator asks this every frame, so it has to answer for a
    // gesture that hasn't locked yet as well.
    [[nodiscard]] int direction() const {
        if (!live || !locked || x == 0.0) return 0;
        return x > 0.0 ? -1 : 1;
    }

    [[nodiscard]] double progress() const {
        return direction() == 0
                   ? 0.0
                   : std::min(1.0, std::abs(x) / kSwipeCommitPoints);
    }

    [[nodiscard]] bool armed() const {
        return direction() != 0 && std::abs(x) >= kSwipeCommitPoints;
    }

    // One event. The answer is the history step to walk, and it only ever
    // comes back on the lift at the end of a gesture that locked horizontal
    // and travelled far enough. A cancelled gesture walks nothing, however
    // far it got.
    std::optional<int> feed(double dx, double dy, SwipePhase phase) {
        if (phase == SwipePhase::Began) {
            reset();
            live = true;
        }
        if (!live) return std::nullopt;
        if (phase == SwipePhase::Cancelled) {
            reset();
            return std::nullopt;
        }
        if (!surrendered_) {
            x += dx;
            y += dy;
            if (!locked) {
                // Horizontal has to win clearly. A diagonal scroll through
                // a transcript is a scroll, and claiming it would make
                // reading feel like it might navigate at any moment.
                if (std::abs(x) >= kSwipeLockPoints &&
                    std::abs(x) > std::abs(y) * 1.5)
                    locked = true;
                else if (std::abs(y) >= kSwipeLockPoints &&
                         std::abs(y) >= std::abs(x))
                    surrender();
            }
        }
        if (phase != SwipePhase::Ended) return std::nullopt;
        const std::optional<int> step =
            armed() ? std::optional<int>(direction()) : std::nullopt;
        reset();
        return step;
    }

   private:
    bool surrendered_ = false;
};

}  // namespace hanabi::navigation
