#pragma once

// Inbox triage keys, one command at a time (parity ST-20).
//
// With nothing switched on this reads no key at all, which is the reference's
// "no monitor is installed" in an immediate-mode app. Each command that is on
// answers its own binding, sequences get their full second and claim the next
// key whatever it is, and the layer stands down for text, sheets, menus, the
// palette, recorders and a waiting ask. The cursor it moves is still the main
// list's, because the sidebar keyboard cursor is another lane's work; what
// changed here is that every command exists, ships off by itself, and can be
// rebound without a master switch throwing the rest away.

#include <string>

#include "../keys.h"
#include "../settings.h"
#include "../ui/inbox_triage.h"
#include "../ui/snooze_presets.h"
#include "../util/capture_clock.h"
#include "command_system.h"
#include "components.h"
#include "keyboard_focus.h"
#include "ui_imports.h"

namespace ecs {

struct InboxTriageSystem : afterhours::System<UIContext<InputAction>> {
    std::string pendingPrefix_;
    float pendingSeconds_ = 0.0f;
    static constexpr float kSequenceSeconds = 1.0f;

    void for_each_with(Entity&, UIContext<InputAction>&, float dt) override {
        auto* app = find_singleton<AppComponent>();
        if (!app) return;
        if (!Settings::get().get_inbox_triage()) {
            pendingPrefix_.clear();
            return;
        }
        if (!pendingPrefix_.empty()) {
            pendingSeconds_ += dt;
            if (pendingSeconds_ > kSequenceSeconds) pendingPrefix_.clear();
        }
        const auto* strip = find_singleton<TabStripComponent>();
        const bool listHasTheKeyboard =
            !app->rowMenuOpen && !app->messageMenuOpen &&
            !(strip != nullptr && strip->menuOpen) && !app->paletteOpen &&
            !any_text_field_focused() && !app->renameOpen &&
            !app->showShortcuts && !app->showBugReport && !app->showTriage && !app->markupOpen &&
            !app->companionCovers && !app->showAuth && !app->askFocused &&
            app->shortcutRecording < 0 && app->globalRecording < 0 &&
            app->triageRecording < 0 && app->view != SmartView::Chat;
        if (!listHasTheKeyboard) {
            pendingPrefix_.clear();
            return;
        }
        // Return, digits and punctuation read the same way letters do. The
        // reader this replaced knew A-Z and "/", so the shipped Return
        // binding could never fire and no recorder could have put it back.
        const std::string key = hanabi::keys::triage_token_pressed();
        if (key.empty()) return;
        const auto binding_of = [](hanabi::triage::Command c) {
            const auto& d = hanabi::triage::definition(c);
            if (!Settings::get().get_triage_enabled(std::string(d.key)))
                return hanabi::triage::Binding{};
            return hanabi::triage::parse_binding(
                Settings::get().get_triage_binding(std::string(d.key)));
        };
        const bool hadPrefix = !pendingPrefix_.empty();
        const auto r = hanabi::triage::resolve(key, pendingPrefix_, binding_of);
        pendingPrefix_.clear();
        if (r.pending_prefix) {
            pendingPrefix_ = key;
            pendingSeconds_ = 0.0f;
            return;
        }
        if (!r.matched()) {
            (void)hadPrefix;  // a sequence claimed this key, matched or not
            return;
        }
        using hanabi::triage::Command;
        auto* layout = find_singleton<LayoutComponent>();
        const bool recovers = r.command == Command::Search ||
                              r.command == Command::GoHome ||
                              r.command == Command::GoPinned ||
                              r.command == Command::GoArchived ||
                              r.command == Command::GoSnoozed;
        if (!recovers && (app->showSettings ||
                          (layout != nullptr && layout->sidebarCollapsed)))
            return;
        // Search and the go-to commands recover from a collapsed rail or
        // Settings; row commands need the list the reader can see.
        const auto recover = [&] {
            if (layout != nullptr && layout->sidebarCollapsed) {
                layout->sidebarCollapsed = false;
                Settings::get().set_sidebar_collapsed(false);
            }
        };
        const auto go = [&](const char* panel) {
            recover();
            app->sidebarPanel = panel;
            Settings::get().set_sidebar_panel(panel);
            app->savedViewId.clear();
            Settings::get().set_selected_view("");
            app->showSettings = false;
            // Changing shelf clears the cursor and the selection: both named
            // rows on a list that isn't showing any more.
            app->listCursorId.clear();
            if (app->bulk.selecting) {
                app->bulk.requestEnd = true;
                app->bulk.endReason = "triage";
            }
        };
        switch (r.command) {
            case Command::Next:
                app->arrow = ArrowIntent::List;
                app->arrowDelta = 1;
                break;
            case Command::Previous:
                app->arrow = ArrowIntent::List;
                app->arrowDelta = -1;
                break;
            case Command::Open:
                // The cursor row only, with no first-row fallback.
                if (!app->listCursorId.empty()) app->requestOpenTab = app->listCursorId;
                break;
            case Command::Archive:
                // The checked selection while selecting and non-empty, else
                // the cursor row. Bulk archive carries its own undo.
                if (app->bulk.selecting && !app->bulk.selected.empty())
                    app->bulk.request = hanabi::bulk::Action::archive();
                else if (!app->listCursorId.empty())
                    app->requestToggleArchive = app->listCursorId;
                break;
            case Command::Pin:
                if (!app->listCursorId.empty()) app->requestToggleStar = app->listCursorId;
                break;
            case Command::Select: {
                if (app->listCursorId.empty()) break;
                auto& b = app->bulk;
                b.selecting = true;
                const auto next = hanabi::bulk::apply(
                    hanabi::bulk::Gesture::Toggle, app->listCursorId, b.selected,
                    b.anchor, {});
                b.selected = next.selected;
                b.anchor = next.anchor;
                break;
            }
            case Command::Search:
                // The same recovery Cmd+Y makes, through the same command.
                commands::dispatch(hanabi::shortcuts::Command::SearchSessions, *app,
                                   layout);
                break;
            case Command::Snooze: {
                if (app->listCursorId.empty() || !app->snooze_available()) break;
                const std::int64_t now = capture_clock::inbox_now();
                for (const auto& option : hanabi::snooze_presets::options(now)) {
                    if (option.choice != hanabi::snooze_presets::Choice::Tomorrow8am)
                        continue;
                    hanabi::inbox_sync::SnoozeRequest req;
                    req.session_id = app->listCursorId;
                    req.until = option.until;
                    app->inbox.request = req;
                    break;
                }
                break;
            }
            case Command::GoHome: go("home"); break;
            case Command::GoPinned: go("pinned"); break;
            case Command::GoArchived: go("archived"); break;
            case Command::GoSnoozed: go("snoozed"); break;
            case Command::Count: break;
        }
    }
};

}  // namespace ecs
