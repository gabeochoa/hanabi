#pragma once

#include <cstdio>
#include <cstdlib>
#include <limits>

#include "../keys.h"
#include "../menubar.h"
#include "../settings.h"
#include "../text_zoom.h"
#include "components.h"
#include "bug_report_open.h"
#include "surface_tabs.h"
#include "thread_model.h"
#include "ui_imports.h"

namespace ecs::commands {

// The thread Archive Current Conversation would archive: the focused pane's
// open conversation while a conversation is what the window shows, and only
// if it is not archived already. Empty means the command is disabled.
inline std::string archivable_on_screen(const AppComponent& app) {
    if (app.view != SmartView::Chat) return {};
    const auto& session = app.pane().openSession;
    if (!session) return {};
    const std::string& id = session->summary.id;
    if (id.empty() || model::surface_of(id)) return {};
    const api::SessionSummary* sum = app.find_summary(id);
    if (model::is_archived(sum != nullptr ? *sum : session->summary)) return {};
    return id;
}

inline void dispatch(hanabi::shortcuts::Command command, AppComponent& app,
                     LayoutComponent* layout) {
    using hanabi::shortcuts::Command;
    switch (command) {
        case Command::NewTask:
        case Command::NewTab:
            // Two names for one thing on purpose: Cmd+N and Cmd+T both open
            // the ONE New Thread surface. A second surface for "new tab" is
            // exactly the duplication this wave deleted.
            app.requestNewThread = true;
            break;
        case Command::ReopenClosedTab:
            app.requestReopenClosedTab = true;
            break;
        case Command::CloseTab:
            app.requestCloseActiveTab = true;
            break;
        case Command::CloseKeptTab:
            app.requestCloseKeptTab = true;
            break;
        case Command::ToggleSidebar:
            if (layout != nullptr) {
                layout->sidebarCollapsed = !layout->sidebarCollapsed;
                Settings::get().set_sidebar_collapsed(layout->sidebarCollapsed);
            }
            break;
        case Command::ToggleSplit:
            app.requestSplitToggle = true;
            break;
        case Command::FocusPreviousPane:
        case Command::FocusNextPane: {
            const int to = app.focusedPane + (command == Command::FocusNextPane ? 1 : -1);
            if (app.splitOpen && to >= 0 && to < static_cast<int>(app.active_pane_count())) {
                app.focusedPane = to;
                app.paneFocusPending = to;
            }
            break;
        }
        case Command::SplitRight:
            app.requestTile = model::TileRequest::SplitRight;
            break;
        case Command::SplitDown:
            app.requestTile = model::TileRequest::SplitDown;
            break;
        case Command::MovePaneLeft:
            app.requestTile = model::TileRequest::MovePaneLeft;
            break;
        case Command::MovePaneRight:
            app.requestTile = model::TileRequest::MovePaneRight;
            break;
        case Command::OpenSettings:
            // Settings is a tab: Cmd+, opens it, or focuses the one that
            // is already open (open_session_in_tab's own rule). Pressing it
            // again does not close it -- a tab closes by its ×, like any
            // other, which is the reference's behaviour too.
            if (std::getenv("HANABI_DUMP")) std::fprintf(stderr, "settings reopen: command\n");
            app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
            app.requestOpenTabKeep = true;
            break;
        case Command::OpenShortcuts:
            app.showShortcuts = !app.showShortcuts;
            if (!app.showShortcuts) app.shortcutRecording = -1;
            break;
        case Command::OpenPalette:
            app.paletteOpen = !app.paletteOpen;
            app.paletteQuery.clear();
            app.paletteIndex = 0;
            break;
        case Command::FindInThread:
            // An open artifact owns Cmd+F. Searching the transcript behind
            // a report would count matches nobody can see.
            if (!app.viewerImagePath.empty()) {
                app.viewerFindOpen = true;
                app.viewerFindFocusPending = true;
            } else if (app.pane().openSession) {
                app.pane().findOpen = true;
                app.pane().findFocusPending = true;
                // The reference's newest-first open: every Cmd+F starts the
                // search over from the newest match, not from wherever the
                // last one was left.
                if (Settings::get().get_find_newest_first()) {
                    app.pane().findCurrent = {};
                    app.pane().findIndex = -1;
                }
            }
            break;
        case Command::FindNext:
            if (!app.viewerImagePath.empty() && app.viewerFindOpen) ++app.viewerFindStep;
            else if (app.pane().findOpen) ++app.requestFindStep;
            break;
        case Command::FindPrevious:
            if (!app.viewerImagePath.empty() && app.viewerFindOpen) --app.viewerFindStep;
            else if (app.pane().findOpen) --app.requestFindStep;
            break;
        case Command::SearchThreads:
            // The six-row modal is deleted, not rebuilt: this chord opens
            // the query-keyed search panel tab the field and the Filter
            // menu also reach, carrying whatever the field holds.
            app.requestOpenTab = model::surface_tab_id(
                model::Surface::Search, app.searchQuery);
            app.requestOpenTabKeep = true;
            break;
        case Command::SearchSessions:
            // Cmd+Y focuses the sidebar field. It ends selection mode,
            // leaves Settings for Home, expands a collapsed rail, and
            // does not toggle off when pressed again.
            if (app.bulk.selecting) {
                app.bulk.requestEnd = true;
                app.bulk.endReason = "search";
            }
            if (layout != nullptr && layout->sidebarCollapsed) {
                layout->sidebarCollapsed = false;
                Settings::get().set_sidebar_collapsed(false);
            }
            if (app.showSettings) {
                app.sidebarPanel = "home";
                app.savedViewId.clear();
                app.view = SmartView::Home;
            }
            app.requestFocusSidebarSearch = true;
            break;
        case Command::ZoomIn:
            Settings::get().set_text_scale(hanabi::text_zoom::zoomed_in(Settings::get().get_text_scale()));
            break;
        case Command::ZoomOut:
            Settings::get().set_text_scale(hanabi::text_zoom::zoomed_out(Settings::get().get_text_scale()));
            break;
        case Command::ZoomActual:
            Settings::get().set_text_scale(hanabi::text_zoom::kDefault);
            break;
        case Command::SelectTab1:
        case Command::SelectTab2:
        case Command::SelectTab3:
        case Command::SelectTab4:
        case Command::SelectTab5:
        case Command::SelectTab6:
        case Command::SelectTab7:
        case Command::SelectTab8:
        case Command::SelectTab9:
            app.requestSelectTabSlot = hanabi::shortcuts::tab_slot_for(command);
            break;
        case Command::SelectWorkspace1:
        case Command::SelectWorkspace2:
        case Command::SelectWorkspace3:
        case Command::SelectWorkspace4:
        case Command::SelectWorkspace5:
        case Command::SelectWorkspace6:
        case Command::SelectWorkspace7:
        case Command::SelectWorkspace8:
        case Command::SelectWorkspace9:
            // Cmd+1-9 is the workspace chord under Station; in Classic it
            // keeps its long-standing tab meaning (the Settings help says
            // so), so the same command falls back to the tab slot there.
            if (Settings::get().get_station_layout())
                app.requestSelectWorkspaceSlot =
                    hanabi::shortcuts::workspace_slot_for(command);
            else
                app.requestSelectTabSlot =
                    hanabi::shortcuts::workspace_slot_for(command);
            break;
        case Command::ShowPreviousTab:
        case Command::ShowNextTab:
        case Command::CycleTabsBackward:
        case Command::CycleTabsForward:
        case Command::PreviousTab:
        case Command::NextTab: {
            const auto step = hanabi::shortcuts::tab_step_for(command);
            app.requestTabStep = step.delta;
            app.requestTabStepWraps = step.wraps;
            break;
        }
        case Command::ArchiveCurrentConversation:
            // The conversation on screen, archived where it sits: the tab
            // stays open, and the ordinary archive toast offers Undo. Never a
            // toggle -- the command is disabled on an archived thread, and
            // this re-checks so a stale chord cannot unarchive one.
            if (const auto id = archivable_on_screen(app); !id.empty())
                app.requestToggleArchive = id;
            break;
        case Command::ReportBug:
            open_bug_report(app, "menu");
            break;
        case Command::Count:
            break;
    }
}

struct System : afterhours::System<> {
    bool should_iterate() const override { return false; }

    void once(float) override {
        auto* app = find_singleton<AppComponent>();
        auto* layout = find_singleton<LayoutComponent>();
        if (app == nullptr) return;

        menubar_set_shortcut_recording(app->shortcutRecording);
        const auto revision = Settings::get().shortcut_revision();
        if (revision != shortcutRevision_) {
            shortcutRevision_ = revision;
            menubar_refresh_shortcuts();
        }

        menubar_set_command_enabled(
            static_cast<int>(hanabi::shortcuts::Command::ArchiveCurrentConversation),
            !archivable_on_screen(*app).empty());
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::FocusPreviousPane),
                                    app->splitOpen && app->focusedPane > 0);
        const auto* tileStrip = find_singleton<TabStripComponent>();
        const bool canSplit = app->view == SmartView::Chat && tileStrip != nullptr &&
                              tileStrip->tabOrder.size() > 1;
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::SplitRight), canSplit);
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::SplitDown), canSplit);
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::MovePaneLeft),
                                    app->groupCount > 1 && app->focusedPane > 0);
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::MovePaneRight),
                                    app->groupCount > 1 && app->focusedPane + 1 < app->groupCount);
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::FocusNextPane),
                                    app->splitOpen && app->focusedPane + 1 < static_cast<int>(app->active_pane_count()));

        int nativeCommand = -1;
        if (menubar_take_command(&nativeCommand) && nativeCommand >= 0 &&
            nativeCommand < static_cast<int>(hanabi::shortcuts::Command::Count))
            dispatch(static_cast<hanabi::shortcuts::Command>(nativeCommand),
                     *app, layout);

        if (app->shortcutRecording >= 0) return;
        for (const auto& item : hanabi::shortcuts::kDefinitions) {
            const auto bound = Settings::get().get_shortcut(item.command);
            if (bound.empty()) continue;
            const auto alias = hanabi::shortcuts::shifted_alias(item.command, bound);
            // Poll before the enabled checks: a switched-off or currently
            // unavailable chord is read and refused, not invisible.
            const bool pressed = hanabi::keys::shortcut_pressed(bound) ||
                                 (alias && hanabi::keys::shortcut_pressed(*alias));
            if (!pressed) continue;
            if (!Settings::get().get_shortcut_enabled(item.command)) continue;
            if (!menubar_command_enabled(static_cast<int>(item.command))) continue;
            dispatch(item.command, *app, layout);
            break;
        }
    }

   private:
    std::uint64_t shortcutRevision_ = std::numeric_limits<std::uint64_t>::max();
};

}  // namespace ecs::commands
