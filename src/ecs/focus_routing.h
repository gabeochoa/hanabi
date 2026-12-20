#pragma once

// ---------------------------------------------------------------------------
// Where a bare keystroke and a pane click put the caret.
//
// Three entry points meant to land in one place -- the focused pane's composer
// -- and only one of them did. New Thread already routes through the focused
// pane (new_thread.h). A pane CLICK moved the focus edge and left the caret
// wherever it was, and a keystroke at a transcript went nowhere at all: the
// character queue is drained by whatever field has focus, and when none does,
// by nothing.
//
// THE RANKING IS NOT NEW. Everything the escape ladder puts above the composer
// (escape_system.h) -- a sheet, a menu, a popover, the find bar, a card holding
// the keyboard -- outranks it here too, and `typingLive` is that same question
// asked once (components.h composer_typing_live). A second opinion about who
// owns the keyboard is how two systems come to answer one keystroke.
//
// WHY A CLICK IS ANSWERED A FRAME LATE. A click that lands in a field inside
// the pane focuses that field during the same frame's build, and an offer made
// before the build cannot know that. So the click records a pending pane and
// the offer is made on the next frame, when `textFieldFocused` is the answer to
// "did the click land in a field" and the offer can be withdrawn.
//
// Pure, so the routing is assertable with no window and no ECS.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <vector>
#include <string>

#include "pane_layout.h"

namespace ecs::model {

struct FocusRouting {
    bool typingLive = false;
    bool textFieldFocused = false;
    bool chatView = false;
    bool modifierHeld = false;
};

[[nodiscard]] inline bool pane_click_takes_caret(const FocusRouting& in) {
    return in.typingLive && in.chatView && !in.textFieldFocused;
}

// A chord is not typing: Cmd B folds the sidebar, and without this it would
// also leave a "b" in the draft.
[[nodiscard]] inline bool composer_takes_typing(const FocusRouting& in) {
    return pane_click_takes_caret(in) && !in.modifierHeld;
}

inline constexpr unsigned kSurfaceModalSheet = 1u << 0;
inline constexpr unsigned kSurfaceRecordingShortcut = 1u << 1;
inline constexpr unsigned kSurfaceSessionSearch = 1u << 2;
inline constexpr unsigned kSurfaceRowMenu = 1u << 3;
inline constexpr unsigned kSurfaceTabMenu = 1u << 4;
inline constexpr unsigned kSurfaceFind = 1u << 5;
inline constexpr unsigned kSurfaceAskFocused = 1u << 6;
inline constexpr unsigned kSurfaceAskWaiting = 1u << 7;

// THREE CLAIMANTS, ONE LADDER.
//
// A surface from the set above is one claimant and the composer is another,
// and the third is any OTHER text field. Most fields are already covered by a
// surface -- settings, the palette, rename and cross-session search each live
// inside one, the find bar has kSurfaceFind, and a card's answer boxes are
// under kSurfaceAskWaiting -- but the sidebar's search is covered by nothing,
// and presence cannot cover it either, because it is on screen in every frame
// the sidebar is unfolded. So a field claims the keyboard the same way the
// composer does, by taking the caret on purpose, and the newest claim wins.
// Without the third claimant the composer counted as the holder while the
// reader was typing in the search box, and the seam that puts a yielded caret
// BACK in the composer took it out from under them the moment the surface it
// had yielded to went away: the keystrokes after that landed in the draft.
//
// A caret is in one place, so caretInComposer and caretInField are never both
// true; both are read off the same focus id (ecs/keyboard_focus.h).
struct KeyboardClaim {
    unsigned issued = 0;
    unsigned surfaces = 0;
    unsigned surfaceClaimedAt = 0;
    unsigned composerClaimedAt = 0;
    unsigned fieldClaimedAt = 0;
    bool caretInComposer = false;
    bool caretInField = false;

    void observe(unsigned surfacesNow, bool caretInComposerNow,
                 bool caretInFieldNow, bool claimedOnPurpose) {
        if ((surfacesNow & ~surfaces) != 0) surfaceClaimedAt = ++issued;
        if (caretInComposerNow && !caretInComposer && claimedOnPurpose)
            composerClaimedAt = ++issued;
        if (caretInFieldNow && !caretInField && claimedOnPurpose)
            fieldClaimedAt = ++issued;
        surfaces = surfacesNow;
        caretInComposer = caretInComposerNow;
        caretInField = caretInFieldNow;
    }
};

// A claim outranks the composer only while the thing that made it is still
// there: a surface that has gone hands the keyboard back, and so does a field
// the caret has left. The composer holds it when nothing live outranks it,
// which is also the state the app starts in.
[[nodiscard]] inline bool composer_holds_keyboard(const KeyboardClaim& claim) {
    if (claim.surfaces != 0 && claim.surfaceClaimedAt > claim.composerClaimedAt)
        return false;
    if (claim.caretInField && claim.fieldClaimedAt > claim.composerClaimedAt)
        return false;
    return true;
}

inline constexpr int kNoYieldedPane = -1;

struct ComposerIds {
    long long field = -1;
    long long container = -1;
};

[[nodiscard]] inline bool caret_in_this_composer(long long focusId, const ComposerIds& ids) {
    return focusId >= 0 && (focusId == ids.field || focusId == ids.container);
}

struct CaretYield {
    int pane = kNoYieldedPane;

    [[nodiscard]] bool should_yield(long long focusId, const ComposerIds& ids, bool caretInAnyComposer,
                                    bool composerOwnsInput) const {
        return caretInAnyComposer && !composerOwnsInput && caret_in_this_composer(focusId, ids);
    }
    void yield(int paneIndex) { pane = paneIndex; }
    [[nodiscard]] bool should_restore(int paneIndex, bool composerOwnsInput,
                                      bool caretInAnyComposer) const {
        return pane == paneIndex && composerOwnsInput && !caretInAnyComposer;
    }
    [[nodiscard]] bool yielded() const { return pane != kNoYieldedPane; }
    void settled() { pane = kNoYieldedPane; }
    void pane_gone(int paneIndex) {
        if (pane == paneIndex) pane = kNoYieldedPane;
    }
    struct ReconcileInputs {
        bool splitView = false;
        int settingsPane = -1;
        bool settingsTab = false;
        int focusedPane = 0;
        long long focusIdAtStart = -1;
        bool composerOwnsInput = false;
        int paneCount = 2;
        std::vector<ComposerIds> ids;
    };
    void reconcile(const ReconcileInputs& in) {
        if (pane == kNoYieldedPane) return;
        const int count = std::min(std::max(in.paneCount, 0),
                                   static_cast<int>(in.ids.size()));
        for (int i = 0; i < count; ++i)
            if (!composer_draws(in.splitView, i, in.settingsPane, in.settingsTab, in.focusedPane)) pane_gone(i);
        if (pane == kNoYieldedPane) return;
        int owner = kNoYieldedPane;
        for (int i = 0; i < count && owner == kNoYieldedPane; ++i)
            if (caret_in_this_composer(in.focusIdAtStart, in.ids[static_cast<std::size_t>(i)])) owner = i;
        if (owner == kNoYieldedPane) return;
        if (owner != pane || in.composerOwnsInput) pane = kNoYieldedPane;
    }

    [[nodiscard]] static bool composer_draws(bool splitView, int paneIndex, int settingsPane, bool settingsTab,
                                             int focusedPane) {
        if (splitView) return paneIndex != settingsPane;
        return !settingsTab && paneIndex == focusedPane;
    }
};

[[nodiscard]] inline constexpr bool is_high_surrogate(int unit) {
    return unit >= 0xD800 && unit <= 0xDBFF;
}

[[nodiscard]] inline constexpr bool is_low_surrogate(int unit) {
    return unit >= 0xDC00 && unit <= 0xDFFF;
}

[[nodiscard]] inline constexpr bool is_surrogate(int unit) {
    return is_high_surrogate(unit) || is_low_surrogate(unit);
}

[[nodiscard]] inline bool typed_char_is_text(int codepoint) {
    return codepoint >= 32 && codepoint != 127 && !is_surrogate(codepoint);
}

inline void append_utf8(std::string& out, int codepoint) {
    if (codepoint < 0x80) {
        out += static_cast<char>(codepoint);
    } else if (codepoint < 0x800) {
        out += static_cast<char>(0xC0 | (codepoint >> 6));
        out += static_cast<char>(0x80 | (codepoint & 0x3F));
    } else if (codepoint < 0x10000) {
        out += static_cast<char>(0xE0 | (codepoint >> 12));
        out += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (codepoint & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (codepoint >> 18));
        out += static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (codepoint & 0x3F));
    }
}

struct TypedRun {
    std::string text;
    int high = 0;

    void offer(int unit) {
        if (high != 0) {
            const int pending = high;
            high = 0;
            if (is_low_surrogate(unit)) {
                append_utf8(text, 0x10000 + ((pending - 0xD800) << 10) +
                                      (unit - 0xDC00));
                return;
            }
        }
        if (is_high_surrogate(unit)) {
            high = unit;
            return;
        }
        if (!typed_char_is_text(unit)) return;
        append_utf8(text, unit);
    }
};

}  // namespace ecs::model
