#pragma once

// ---------------------------------------------------------------------------
// Notices the reader didn't just cause, stacked instead of overwriting
// each other.
//
// The window already had one transient bar, and that bar is a receipt: it
// names the act the reader just took and holds the one Undo (or Retry, or
// Copy) that takes it back. That bar keeps its job and its shape here.
// Everything the reader didn't cause -- a run finishing behind another
// tab, an update landing on disk, a keybinding the loader dropped, a
// setting that didn't apply at launch -- used to compete for the same
// single slot, so two of them arriving together meant the second erased
// the first and, worse, an acknowledgement could be erased by news.
//
// This file is the other half: a small stack that stands above the receipt
// bar and never displaces it. The rules that matter are all here and all
// pure, because the interesting cases (a fleet trickling in over a minute,
// a sixth notice while four are up, a Sensitive thread inside a batch) are
// exactly the ones a wall-clock screenshot cannot reach:
//
//   * A key names what a notice is about. A second update toast refreshes
//     the standing one instead of stacking a duplicate, and thread events
//     of one kind merge into the standing card -- the count grows, the
//     clock starts again so the new count can be read, and the subtitle
//     is rebuilt through notify::subtitle_of, so a Sensitive thread still
//     contributes its number and never its name.
//   * How many cards stand at once has a ceiling. The rest queue with
//     their clocks unstarted; a notice shouldn't spend its life behind
//     the ones in front of it.
//   * Sounds coalesce per channel, not per event. Completion and
//     input-needed are different sounds with different clocks, so a fleet
//     finishing at once is one chime and a blocked run in the same minute
//     still gets heard -- once, however many of its friends blocked with
//     it. The gate counts what it swallowed, because "coalesced" should
//     be a fact a test can read rather than a word in a comment.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "notify_events.h"

namespace hanabi::toast_stack {

inline constexpr std::size_t kVisible = 4;
inline constexpr float kThreadSeconds = 8.0f;
inline constexpr float kAppSeconds = 12.0f;
inline constexpr double kSoundWindowSeconds = 5.0;

enum class Action {
    None,          // words and a way to dismiss them
    OpenThreads,   // the threads the card names (notify::route_tap decides)
    RestartUpdate, // the same restart the sidebar strip offers
    OpenSettings,  // `settings_pane` says where the problem can be fixed
};

struct Notice {
    std::string key;
    std::string title;
    std::string detail;
    Action action = Action::None;
    std::string settings_pane;
    // Thread cards carry their events, not just their ids: merging a
    // later refresh into a standing card has to rebuild the subtitle
    // under the same privacy rules the banner used, and ids alone can't
    // say which of them were Sensitive.
    std::vector<notify::Event> events;
    float seconds = kThreadSeconds;      // what a fresh or merged card gets
    float seconds_left = kThreadSeconds;

    [[nodiscard]] std::vector<std::string> ids() const {
        std::vector<std::string> out;
        for (const auto& e : events) out.push_back(e.id);
        return out;
    }
    // One thread can be muted from its card; a batch can't, because
    // "mute these six" is a bigger act than a card should offer by
    // accident, and the rows are where that decision belongs.
    [[nodiscard]] bool mutable_thread() const {
        return action == Action::OpenThreads && events.size() == 1;
    }
};

inline std::string thread_key(const notify::Event& e) {
    // A finish the reader explicitly watched for stands alone, the same
    // cut the banners make: they asked about that thread by name, so it
    // doesn't dissolve into a count.
    if (e.one_shot) return "thread:watched:" + e.id;
    return "thread:" + notify::category_of(e.kind, e.child);
}

inline Notice thread_notice(const std::vector<notify::Event>& events) {
    Notice n;
    n.key = thread_key(events.front());
    n.title = notify::title_of(events.front().kind);
    n.detail = notify::subtitle_of(events);
    if (n.detail.empty()) n.detail = "A Sensitive thread";
    n.action = Action::OpenThreads;
    n.events = events;
    return n;
}

inline Notice app_notice(std::string key, std::string title, std::string detail,
                         Action action = Action::None, std::string settings_pane = {}) {
    Notice n;
    n.key = std::move(key);
    n.title = std::move(title);
    n.detail = std::move(detail);
    n.action = action;
    n.settings_pane = std::move(settings_pane);
    n.seconds = n.seconds_left = kAppSeconds;
    return n;
}

struct Stack {
    std::vector<Notice> visible;  // oldest first; the newest stands lowest
    std::vector<Notice> queued;

    [[nodiscard]] bool empty() const { return visible.empty() && queued.empty(); }

    // Raise a notice, merging into a standing or queued one with the
    // same key. Thread cards merge their events (a thread that moved
    // twice counts once, under its latest facts); app cards take the new
    // words, because the second update build is the one on disk now.
    void raise(Notice notice) {
        for (auto* list : {&visible, &queued})
            for (auto& held : *list) {
                if (held.key != notice.key) continue;
                if (!held.events.empty() && !notice.events.empty()) {
                    for (const auto& e : notice.events) {
                        const auto at = std::find_if(
                            held.events.begin(), held.events.end(),
                            [&](const notify::Event& h) { return h.id == e.id; });
                        if (at == held.events.end()) held.events.push_back(e);
                        else *at = e;
                    }
                    held.detail = notify::subtitle_of(held.events);
                    if (held.detail.empty()) held.detail = "A Sensitive thread";
                } else {
                    held.title = notice.title;
                    held.detail = notice.detail;
                    held.action = notice.action;
                    held.settings_pane = notice.settings_pane;
                }
                // Fresh news earns a fresh clock, even when it lands on
                // an old card: the count the reader has to read just
                // changed under them.
                held.seconds_left = held.seconds;
                return;
            }
        if (visible.size() < kVisible) visible.push_back(std::move(notice));
        else queued.push_back(std::move(notice));
    }

    // Thread events in, one card per banner group out. This is the same
    // grouping the system banners use, so the window and the banner
    // never disagree about how many things just happened.
    void raise_threads(const std::vector<notify::Event>& events) {
        std::vector<std::vector<notify::Event>> groups;
        for (const auto& e : events) {
            const auto at = std::find_if(groups.begin(), groups.end(),
                                         [&](const std::vector<notify::Event>& g) {
                                             return thread_key(g.front()) == thread_key(e);
                                         });
            if (at == groups.end()) groups.push_back({e});
            else at->push_back(e);
        }
        for (const auto& group : groups) raise(thread_notice(group));
    }
    void dismiss(const std::string& key) {
        const auto drop = [&](std::vector<Notice>& list) {
            list.erase(std::remove_if(list.begin(), list.end(),
                                      [&](const Notice& n) { return n.key == key; }),
                       list.end());
        };
        drop(visible);
        drop(queued);
        promote();
    }

    // One frame of clocks. `held` is the reader's pointer resting on the
    // stack: a card being read doesn't expire out from under the eyes
    // reading it.
    void tick(float dt, bool held = false) {
        if (!held)
            for (auto& n : visible) n.seconds_left -= dt;
        visible.erase(std::remove_if(visible.begin(), visible.end(),
                                     [](const Notice& n) { return n.seconds_left <= 0.0f; }),
                      visible.end());
        promote();
    }

    void promote() {
        while (visible.size() < kVisible && !queued.empty()) {
            visible.push_back(std::move(queued.front()));
            queued.erase(queued.begin());
            visible.back().seconds_left = visible.back().seconds;
        }
    }
};

// ---- Sounds ----------------------------------------------------------------
// Two channels, because the reader should know which kind of thing
// happened without looking: a run finishing is good news and a run
// waiting is a request, and one sound for both teaches them to ignore
// both. Each channel admits one sound per window. Events inside one
// refresh already batch before they reach here; the window is for the
// refreshes that follow, which is where a fleet actually trickles in.

enum class SoundChannel : std::size_t { Completion = 0, InputNeeded = 1 };

inline SoundChannel channel_of(notify::Event::Kind kind) {
    return kind == notify::Event::Kind::Finished ? SoundChannel::Completion
                                                  : SoundChannel::InputNeeded;
}

struct SoundGate {
    // Far enough in the past that the first sound always goes through,
    // whatever clock the caller keeps.
    double last[2] = {-1e9, -1e9};
    int coalesced[2] = {0, 0};

    bool admit(SoundChannel channel, double now,
               double window = kSoundWindowSeconds) {
        const auto at = static_cast<std::size_t>(channel);
        if (now - last[at] < window) {
            ++coalesced[at];
            return false;
        }
        last[at] = now;
        return true;
    }
    [[nodiscard]] int swallowed(SoundChannel channel) const {
        return coalesced[static_cast<std::size_t>(channel)];
    }
};

}  // namespace hanabi::toast_stack
