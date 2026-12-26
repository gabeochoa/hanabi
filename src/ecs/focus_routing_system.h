#pragma once

// The frame around ecs/focus_routing.h's rules: read who owns the keyboard,
// serve the pane a click left pending, and park the characters typed at a
// transcript so the composer built later THIS frame adopts them. Parking is
// what keeps the first letter: the field does not have the caret yet on the
// frame the first character arrives.

#include <algorithm>
#include <string>

#include "../keys.h"
#include "components.h"
#include "focus_routing.h"
#include "keyboard_focus.h"
#include "../core/surface_tabs.h"
#include "ui_imports.h"

namespace ecs {

struct FocusRoutingSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr) return;
        auto* strip = find_singleton<TabStripComponent>();

        model::FocusRouting in;
        in.typingLive =
            composer_typing_live(*app, strip != nullptr && strip->menuOpen);
        in.textFieldFocused = any_text_field_focused();
        // A caret already in a COMPOSER does not withdraw the pane click's
        // offer: with a composer under each split pane, the caret a pane
        // click finds is usually the other pane's, and the offer is how it
        // comes across. Only the OFFER reads this; the typing rule below
        // keeps the plain "a field is focused", or it would swallow the
        // keystrokes meant for the field that has the caret.
        const bool caretInComposer = caret_in_composer(ctx.focus_id);
        in.chatView = app->view == SmartView::Chat;
        in.modifierHeld =
            hanabi::keys::cmd_or_ctrl_down() || hanabi::keys::option_down();

        const int pending = app->paneFocusPending;
        app->paneFocusPending = -1;
        // A pane showing a SURFACE has no composer, so a click in one must
        // not leave a focus request standing for the next conversation to
        // collect. For a page it's plainer than that: WebKit took the click
        // and holds the keyboard, and Hanabi only moved its own focus.
        const bool surface = model::is_surface_tab(app->pane().selectedId) &&
                             !model::is_new_panel(app->pane().selectedId);
        if (!surface && pending >= 0 &&
            pending == app->clamp_pane(app->focusedPane) &&
            (model::pane_click_takes_caret(in) ||
             (in.typingLive && in.chatView && caretInComposer)))
            app->request_composer_focus();

        // A keystroke here would be stashed for the new-thread composer and
        // appear in a box the reader is not looking at, the next time they
        // open one.
        if (surface) return;

        // A row click has asked for another thread and the tab system has
        // not consumed it yet: characters typed in that gap belong to the
        // thread the reader is going to, so park them for its composer even
        // though the old field still has the caret.
        if (app->requestOpenTab.empty() && !ctx.mouse.just_released &&
            !model::composer_takes_typing(in))
            return;
        if ((!app->requestOpenTab.empty() || ctx.mouse.just_released) &&
            (in.modifierHeld || !in.typingLive || !in.chatView ||
             (in.textFieldFocused && !caretInComposer)))
            return;

        model::TypedRun run;
        for (int c = afterhours::input::get_char_pressed(); c > 0;
             c = afterhours::input::get_char_pressed())
            run.offer(c);
        if (run.text.empty()) return;

        app->typedSeed += run.text;
        app->request_composer_focus();
    }
};

// CHARACTERS TYPED AT A SHEET ARE THE SHEET'S, OR NOBODY'S. The character
// queue is not frame-scoped (afterhours_gaps.md #609): a character no field
// reads waits in it, and a disabled field -- every card field while a sheet,
// menu or popover owns the keyboard -- neither reads nor drains it. So what
// was typed at the card under the Shortcuts sheet came out in the card's
// field the moment the sheet closed. Registered after every surface has
// drawn: a sheet's own field has already taken what was its, and the rest is
// dropped here. Only while something ABOVE the composer owns the keyboard --
// with nothing up, a run typed at a waiting card is kept on purpose until its
// field is clicked (main_pane_system.h, the claim-edge drain).
struct CharBacklogSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>&, float) override {
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr) return;
        auto* strip = find_singleton<TabStripComponent>();
        if (ask_input_live(*app, strip != nullptr && strip->menuOpen)) return;
        while (afterhours::input::get_char_pressed() > 0) {
        }
    }
};

struct KeyboardClaimSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr) return;
        auto* strip = find_singleton<TabStripComponent>();
        app->keyboardClaim.observe(
            keyboard_surfaces_up(*app, strip != nullptr && strip->menuOpen),
            caret_in_composer(ctx.focus_id),
            caret_in_other_field(ctx.focus_id),
            focus_claimed_on_purpose(ctx.focus_source));
    }
};

}  // namespace ecs
