#pragma once

// A click that starts and ends between two rendered frames still counts.
//
// The backend records real edges (mouse_pressed / mouse_released), but the
// UI derives just_pressed / just_released from the button's LEVEL on
// rendered frames (afterhours mouse_pointer.h). When a press and its
// release are both delivered before the next frame samples the level --
// a trackpad tap, a quick click, or any click that lands inside one slow
// frame -- the level never reads down, so the UI sees neither edge and
// the button does nothing. Scripted clicks cannot show this: injected
// clicks write the UI's own state, and the native harness holds the
// button across frames on purpose.
//
// This latch sits between the backend and the frame loop. observe()
// turns the edges the backend collected since the last callback into a
// short queue of level transitions per button; present() releases at
// most one transition per button into a frame that is actually going to
// render. A tap therefore becomes a press frame followed by a release
// frame, an ordinary click is unchanged (its one transition presents in
// the same frame it arrived), and a drag keeps every level it had. The
// library should sample edges rather than levels; until it does, this
// is the app-side guarantee that no completed click is dropped.
//
// The level alone is not enough, and reading it as enough is what made
// tab drags snap back under load. A press that lands during a slow
// frame is presented on the next rendered frame, by which time the
// backend's pointer is wherever the hand has dragged it to -- so the
// UI hit-tested the press hundreds of points from the tab, recorded no
// candidate, and the rest of the gesture dragged nothing. Headless
// scripts cannot show that: they hold the press at its own point for a
// whole frame before they move. observe_edge() therefore carries the
// point each real edge happened at, taken from the event itself, and
// present() hands that point back for the frame that shows the edge.
// The frame after it reads the live pointer again, which is what makes
// the same gesture a drag rather than a click at a stale point.

#include <array>
#include <deque>
#include <optional>
#include <utility>

namespace hanabi {

struct LatchedButton {
    bool down = false;
    bool pressed = false;
    bool released = false;
};

class ClickLatch {
   public:
    static constexpr int kButtons = 3;

    // Fold one callback's backend edges into the queues. The buttons
    // come back showing the level the UI last saw, with no edges, so
    // nothing between here and present() can act on a half-delivered
    // click.
    void observe(std::array<LatchedButton, kButtons>& buttons) {
        for (int i = 0; i < kButtons; ++i) {
            LatchedButton& b = buttons[i];
            const bool start = physical_[i];
            // With no edge this callback, the level in the backend is
            // the one present() last wrote there, not the person's:
            // after a tap it reads down while the button is up. Only
            // an edge makes the level new information.
            const bool final = (b.pressed || b.released) ? b.down : start;
            if (b.pressed && b.released) {
                // At least one whole click happened since the last
                // callback. Its direction follows from where the button
                // started; a final level that disagrees with the pair
                // is one more transition (the next click has begun).
                queue_[i].push_back({!start});
                queue_[i].push_back({start});
                if (final != start) queue_[i].push_back({final});
            } else if (b.pressed) {
                queue_[i].push_back({true});
            } else if (b.released) {
                queue_[i].push_back({false});
            }
            physical_[i] = final;
            b.down = presented_[i];
            b.pressed = false;
            b.released = false;
        }
    }

    // One real edge, at the point it happened. The native monitor
    // filters to presses the content view would have taken, so an edge
    // here is an edge sokol's view also saw; a repeat of the level the
    // button already holds (a release whose press a menu took) is not
    // a transition and queues nothing.
    void observe_edge(int button, bool down, float x, float y) {
        if (button < 0 || button >= kButtons || physical_[button] == down) return;
        physical_[button] = down;
        queue_[button].push_back({down, x, y, true});
    }

    // The buttons as the UI last saw them, for a callback whose edges
    // arrived through observe_edge() rather than the backend's flags.
    void hold(std::array<LatchedButton, kButtons>& buttons) const {
        for (int i = 0; i < kButtons; ++i) {
            buttons[i].down = presented_[i];
            buttons[i].pressed = false;
            buttons[i].released = false;
        }
    }

    [[nodiscard]] bool pending() const {
        for (const auto& q : queue_)
            if (!q.empty()) return true;
        return false;
    }

    // Release one transition per button into a frame that will render,
    // with the point the first of those transitions happened at. One
    // pointer can only be in one place, and the left button's edge is
    // the one a drag is made of, so it wins where two land together.
    std::optional<std::pair<float, float>> present(
        std::array<LatchedButton, kButtons>& buttons) {
        std::optional<std::pair<float, float>> at;
        for (int i = 0; i < kButtons; ++i) {
            LatchedButton& b = buttons[i];
            b.pressed = false;
            b.released = false;
            if (!queue_[i].empty()) {
                const Transition next = queue_[i].front();
                queue_[i].pop_front();
                if (next.down != presented_[i]) {
                    b.pressed = next.down;
                    b.released = !next.down;
                    presented_[i] = next.down;
                    if (next.has_position && !at) at = {{next.x, next.y}};
                }
            }
            b.down = presented_[i];
        }
        return at;
    }

   private:
    struct Transition {
        bool down = false;
        float x = 0.0f, y = 0.0f;
        bool has_position = false;
    };
    std::deque<Transition> queue_[kButtons];
    bool physical_[kButtons] = {};
    bool presented_[kButtons] = {};
};

}  // namespace hanabi
