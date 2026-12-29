#pragma once

#include <cstdio>
#include <cstdlib>
#include <limits>

#include <afterhours/src/plugins/ui/ui_collection.h>

#include "../history_swipe_bridge.h"
#include "../keys.h"
#include "../menubar.h"
#include "../navigation_history.h"
#include "../settings.h"
#include "../text_zoom.h"
#include "components.h"
#include "catalog_board_data.h"
#include "bug_report_open.h"
#include "../core/surface_tabs.h"
#include "thread_model.h"
#include "ui_imports.h"
#include "../native_extras.h"
#include "../test_hooks.h"
#include "../ui/transcript_copy.h"
#include "../util/clipboard.h"
#include "companion_open.h"
#include "sidebar_buckets.h"
#include "../ui/link_detect.h"
#include <algorithm>
#include <fstream>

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


// The thread Settle Thread would settle: the conversation on screen,
// unless it's archived or settled already. Never a toggle, for the
// same reason archiving isn't -- a stale chord shouldn't bring a thread
// back, and the row and tab menus hold the way back by name.
inline std::string settleable_on_screen(const AppComponent& app) {
    const std::string id = archivable_on_screen(app);
    if (id.empty()) return {};
    const api::SessionSummary* sum = app.find_summary(id);
    if (sum == nullptr) return {};
    return settlement_of_thread(app, *sum).settled ? std::string() : id;
}

inline std::string conversation_on_screen(const AppComponent& app) {
    if (app.view != SmartView::Chat || !app.pane().openSession) return {};
    const std::string& id = app.pane().openSession->summary.id;
    return model::surface_of(id) ? std::string() : id;
}

inline void open_settings_pane(AppComponent& app, const char* slug) {
    app.settingsPane = slug;
    Settings::get().set_settings_pane(slug);
    app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
    app.requestOpenTabKeep = true;
}

// One shelf, selected the way the sidebar and the palette select it.
inline void select_view(AppComponent& app, LayoutComponent* layout,
                        const std::string& id) {
    const auto* view = Settings::get().saved_views().find(id);
    if (view == nullptr) return;
    if (view->builtIn) {
        if (id == "spaces") {
            if (!spaces_hold_data(app)) return;
            app.requestOpenTab = model::surface_tab_id(model::Surface::Spaces);
            app.requestOpenTabKeep = true;
            app.view = SmartView::Chat;
            return;
        }
        if (view->scope == hanabi::views::Scope::Pane) {
            // A pane shelf opens the surface it names and leaves the
            // sidebar selection alone, whichever door asked.
            app.requestOpenTab = view->surface;
            app.requestOpenTabKeep = true;
            app.view = SmartView::Chat;
            return;
        }
        if (id == "settings") {
            app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
            app.requestOpenTabKeep = true;
        } else {
            app.sidebarPanel = id;
            Settings::get().set_sidebar_panel(id);
            app.savedViewId.clear();
            Settings::get().set_selected_view("");
        }
    } else {
        app.savedViewId = id;
        Settings::get().set_selected_view(id);
        app.searchQuery.clear();
    }
    if (layout != nullptr && layout->sidebarCollapsed) {
        layout->sidebarCollapsed = false;
        Settings::get().set_sidebar_collapsed(false);
    }
}

inline std::string current_view_id(const AppComponent& app) {
    // A board leaves the sidebar selection alone, so the pane is what says
    // the reader is on Spaces. Without this, stepping forward landed on
    // Spaces for good.
    const auto showing = model::surface_of(app.pane().selectedId);
    if (showing == model::Surface::Spaces || showing == model::Surface::Space)
        return "spaces";
    if (showing == model::Surface::Artifacts) return "artifacts";
    return app.savedViewId.empty() ? app.sidebarPanel : app.savedViewId;
}

inline std::vector<const api::SessionSummary*> visible_roots(
    const AppComponent& app) {
    model::VisibilityRules rules;
    rules.showHidden = Settings::get().get_show_hidden_sessions();
    rules.hidePattern = Settings::get().get_hide_sessions_matching();
    rules.showAutomation = app.showAutomation;
    std::vector<const api::SessionSummary*> rows;
    for (const auto& s : app.sessions)
        if (s.parent_id.empty() && model::sidebar_visible(s, rules) &&
            !model::is_archived(s))
            rows.push_back(&s);
    return rows;
}

// Conversation stepping walks the visible roots in the list's own order and
// stops at the ends; the unread pair skips to the next thread with something
// the reader hasn't seen, which is what makes it worth a chord of its own.
inline void step_conversation(AppComponent& app, int delta, bool unread_only) {
    std::vector<const api::SessionSummary*> rows = visible_roots(app);
    std::sort(rows.begin(), rows.end(), model::sidebar_before<>);
    if (rows.empty()) return;
    const std::string here = app.pane().selectedId;
    int at = -1;
    for (int i = 0; i < static_cast<int>(rows.size()); ++i)
        if (rows[static_cast<std::size_t>(i)]->id == here) at = i;
    const auto unread = [](const api::SessionSummary& s) {
        return s.updated_at > Settings::get().get_last_read(s.id);
    };
    for (int i = at + delta; i >= 0 && i < static_cast<int>(rows.size()); i += delta) {
        if (unread_only && !unread(*rows[static_cast<std::size_t>(i)])) continue;
        app.requestOpenTab = rows[static_cast<std::size_t>(i)]->id;
        return;
    }
    if (at < 0 && !unread_only)
        app.requestOpenTab = rows[delta > 0 ? 0 : rows.size() - 1]->id;
}

// The journey each pane has taken, capped at fifty. Tracking it here rather
// than at every open door means a tab opened by a banner, a link or a click
// all count, because the pane's own selection is what changed.
inline void note_journey(AppComponent& app) {
    for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
        const std::string& id = app.panes[i].selectedId;
        if (id.empty()) continue;
        const int pane = static_cast<int>(i);
        auto& journey = app.paneJourney[pane];
        int& at = app.paneJourneyAt[pane];
        if (at >= 0 && at < static_cast<int>(journey.size()) &&
            journey[static_cast<std::size_t>(at)] == id)
            continue;
        if (at + 1 < static_cast<int>(journey.size()))
            journey.erase(journey.begin() + at + 1, journey.end());
        journey.push_back(id);
        if (journey.size() > 50) journey.erase(journey.begin());
        at = static_cast<int>(journey.size()) - 1;
    }
}

inline void walk_journey(AppComponent& app, int delta) {
    const int pane = app.clamp_pane(app.focusedPane);
    auto& journey = app.paneJourney[pane];
    int& at = app.paneJourneyAt[pane];
    const int next = at + delta;
    if (next < 0 || next >= static_cast<int>(journey.size())) return;
    at = next;
    app.requestOpenTab = journey[static_cast<std::size_t>(at)];
    app.requestOpenTabPane = pane;
    app.requestOpenTabKeep = true;
}

// The thread on screen is the most recent one, whoever opened it. Noting
// it here, beside the journey, means a thread reached by a link, a banner
// or a restored tab counts the same as one clicked in the sidebar. Only
// the focused pane counts: a split can show four threads, and the reader
// is reading one of them.
inline void note_recent_thread(AppComponent& app) {
    const std::string& id = app.pane().selectedId;
    if (id.empty() || model::surface_of(id) || app.find_summary(id) == nullptr)
        return;
    const auto& recent = Settings::get().get_recent_threads();
    if (!recent.empty() && recent.front() == id) return;
    std::vector<std::string> next = recent;
    hanabi::navigation::note_recent(next, id);
    Settings::get().set_recent_threads(std::move(next));
}

// Ten is what the panel can show without scrolling, and a switcher you
// have to scroll has stopped being a switcher.
inline constexpr std::size_t kSwitcherRows = 10;

inline bool step_recent_switcher(AppComponent& app, int delta,
                                 hanabi::shortcuts::Shortcut chord) {
    auto& switcher = app.recentSwitcher;
    if (switcher.open) {
        switcher.index = hanabi::navigation::recent_index_after(
            switcher.index, static_cast<int>(switcher.ids.size()), delta);
        return true;
    }
    std::vector<std::string> ids;
    for (const auto& id : Settings::get().get_recent_threads())
        if (app.find_summary(id) != nullptr && ids.size() < kSwitcherRows)
            ids.push_back(id);
    const std::string here = app.pane().selectedId;
    int at = -1;
    for (int i = 0; i < static_cast<int>(ids.size()); ++i)
        if (ids[static_cast<std::size_t>(i)] == here) at = i;
    if (ids.empty() || (ids.size() == 1 && at == 0)) return false;
    switcher.ids = std::move(ids);
    switcher.index =
        at < 0 ? (delta > 0 ? 0 : static_cast<int>(switcher.ids.size()) - 1)
               : hanabi::navigation::recent_index_after(
                     at, static_cast<int>(switcher.ids.size()), delta);
    switcher.pane = app.clamp_pane(app.focusedPane);
    // Shift is how the reader turned the chord around, not part of the
    // hold. Requiring it would commit the switcher the moment they let
    // Shift go to tap the chord forward again.
    switcher.hold = static_cast<std::uint8_t>(
        chord.modifiers & ~hanabi::shortcuts::ShiftModifier);
    switcher.open = true;
    // A chord with nothing to hold -- a function key a reader bound, say
    // -- can't keep a panel up, so it simply goes there.
    if (switcher.hold == 0) {
        switcher.open = false;
        app.requestOpenTab = switcher.ids[static_cast<std::size_t>(switcher.index)];
        app.requestOpenTabPane = switcher.pane;
    }
    return true;
}

// Releasing the modifier is the commit, the way it is in every switcher
// a reader already knows. Landing back where they started opens nothing,
// so a full turn of the list costs no tab and no journey entry.
inline void commit_recent_switcher(AppComponent& app) {
    auto& switcher = app.recentSwitcher;
    if (!switcher.open) return;
    if ((hanabi::keys::shortcut_modifiers() & switcher.hold) == switcher.hold)
        return;
    switcher.open = false;
    const std::string& id = switcher.ids[static_cast<std::size_t>(switcher.index)];
    if (id == app.panes[static_cast<std::size_t>(switcher.pane)].selectedId)
        return;
    app.requestOpenTab = id;
    app.requestOpenTabPane = switcher.pane;
}

// A digit lands on a thread whether or not it has a tab yet, which is
// the part Command's digits couldn't do: those name tabs, workspaces and
// views, so everything they reach was already open. The roots come in
// the sidebar's own sort, pinned first. Sections don't renumber them:
// the digits follow that one order rather than the carve on screen, the
// same way conversation stepping already walks the roots. Nine means
// ninth here, not last -- the tab strip's last-tab rule makes sense for
// a strip of three and none at all for a catalog.
inline bool jump_to_thread(AppComponent& app, int slot) {
    std::vector<const api::SessionSummary*> rows = visible_roots(app);
    if (slot < 1 || slot > static_cast<int>(rows.size())) return false;
    std::sort(rows.begin(), rows.end(),
              model::sidebar_order_for(Settings::get().get_sort_order()));
    app.requestOpenTab = rows[static_cast<std::size_t>(slot - 1)]->id;
    return true;
}

// A sheet owns app chords too. Cmd+N/W and the palette used to fire from
// inside rename and the bug report, and only shortcut recording stood the
// command system down (triage/global recording didn't). The palette and
// shortcuts sheet keep their own toggle chord; an open artifact is not in
// this list because Cmd+F/G belong to it.
inline bool command_blocked_by_sheet(const AppComponent& app,
                                     hanabi::shortcuts::Command command) {
    using C = hanabi::shortcuts::Command;
    if (app.shortcutRecording >= 0 || app.triageRecording >= 0 ||
        app.globalRecording >= 0)
        return true;
    if (app.renameOpen || app.viewEditor.open || app.spaceSettings.open ||
        app.showBugReport || app.showAuth || app.markupOpen)
        return true;
    if (app.paletteOpen) return command != C::OpenPalette;
    if (app.showShortcuts) return command != C::OpenShortcuts;
    return false;
}


// A history swipe, from the bridge's events to a step of the journey.
//
// The gesture has to earn the claim. It locks only when horizontal wins
// clearly, and even then it gives the gesture back if it started over
// something that can still scroll sideways -- a wide table or code block
// is what a horizontal scroll over it means, and navigating away from
// the thread somebody was trying to read would be the worst version of
// this feature. The check runs once, when the axis locks, because the
// rendered views it scans are the previous frame's and a gesture doesn't
// need that question asked sixty times.
struct HistorySwipeInput {
    hanabi::navigation::SwipeTracker tracker;
    double startX = 0.0;
    double startY = 0.0;
    bool claimChecked = false;

    static bool over_sideways_scroll(double x, double y) {
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::HasScrollView>() ||
                !e->has<afterhours::ui::UIComponent>())
                continue;
            const auto& sv = e->get<afterhours::ui::HasScrollView>();
            if (!sv.horizontal_enabled || !sv.needs_scroll_x()) continue;
            const auto& cmp = e->get<afterhours::ui::UIComponent>();
            const auto rect = cmp.rect();
            if (cmp.was_rendered_to_screen && !cmp.should_hide && x >= rect.x &&
                y >= rect.y && x < rect.x + rect.width &&
                y < rect.y + rect.height)
                return true;
        }
        return false;
    }

    static std::string target(AppComponent& app, int direction) {
        const int pane = app.clamp_pane(app.focusedPane);
        const auto& journey = app.paneJourney[pane];
        const int next = app.paneJourneyAt[pane] + direction;
        if (direction == 0 || next < 0 ||
            next >= static_cast<int>(journey.size()))
            return {};
        return journey[static_cast<std::size_t>(next)];
    }

    void feed(AppComponent& app, const hanabi::history_swipe_bridge::Event& event) {
        using Phase = hanabi::history_swipe_bridge::Phase;
        if (event.phase == Phase::Began) {
            startX = event.x;
            startY = event.y;
            claimChecked = false;
        }
        const auto phase = event.phase == Phase::Began
                               ? hanabi::navigation::SwipePhase::Began
                           : event.phase == Phase::Ended
                               ? hanabi::navigation::SwipePhase::Ended
                           : event.phase == Phase::Cancelled
                               ? hanabi::navigation::SwipePhase::Cancelled
                               : hanabi::navigation::SwipePhase::Changed;
        auto step = tracker.feed(event.dx, event.dy, phase);
        if ((tracker.locked || step) && !claimChecked) {
            claimChecked = true;
            if (over_sideways_scroll(startX, startY)) {
                tracker.surrender();
                step.reset();
            }
        }
        // The indicator names where lifting would land, and shows nothing
        // when there's nowhere that way: an edge pill that promises a
        // thread the journey doesn't hold is worse than no pill.
        app.historySwipe = {};
        if (const std::string id = target(app, tracker.direction());
            !id.empty())
            app.historySwipe = {tracker.direction(),
                                static_cast<float>(tracker.progress()),
                                tracker.armed(), id};
        if (step && !target(app, *step).empty()) walk_journey(app, *step);
    }
};

// The pane a focus chord lands on, or -1 when there isn't one that
// way. A Multiplex's host pane isn't a stop -- it draws a stage, not a
// body, so the keyboard would go nowhere visible -- and its cells are,
// which they never were while the chords asked whether the window was
// split before they asked anything else.
inline int pane_beside(const AppComponent& app, int delta, bool wrap) {
    const int count = static_cast<int>(app.active_pane_count());
    if (count <= 1) return -1;
    const int from = app.clamp_pane(app.focusedPane);
    for (int step = 1; step < count; ++step) {
        int to = from + delta * step;
        if (wrap) to = ((to % count) + count) % count;
        else if (to < 0 || to >= count) return -1;
        if (!model::is_group_tab(app.panes[static_cast<std::size_t>(to)].selectedId))
            return to;
    }
    return -1;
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
            const int to = pane_beside(app, command == Command::FocusNextPane ? 1 : -1, false);
            if (to >= 0) {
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
            // stays open, and one thread gets no archive toast. Never a
            // toggle -- the command is disabled on an archived thread, and
            // this re-checks so a stale chord cannot unarchive one.
            if (const auto id = archivable_on_screen(app); !id.empty())
                app.requestToggleArchive = id;
            break;
        case Command::SettleThread:
            // The tab stays open, the way archiving one thread leaves it:
            // settling says the work finished, not that the reader is
            // done looking at it.
            if (const auto id = settleable_on_screen(app); !id.empty())
                if (const auto* s = app.find_summary(id)) settle_thread(*s);
            break;
        case Command::ReportBug:
            open_bug_report(app, "menu");
            break;
        case Command::About:
            open_settings_pane(app, "about");
            break;
        case Command::ExportAsMarkdown:
        case Command::CopyConversation: {
            const std::string id = conversation_on_screen(app);
            const api::SessionSummary* sum = app.find_summary(id);
            const auto payload = hanabi::transcript_copy::export_clipboard_payload(
                app.session_with_messages(id), sum, id);
            if (!payload) break;
            if (command == Command::CopyConversation) {
                hanabi::clipboard::set_text(*payload);
                hanabi::test_hooks::record_clipboard_text(*payload);
                app.raise_toast("Conversation copied", "", AppComponent::ToastUndo::None);
                break;
            }
            std::string dest;
            if (const char* test = std::getenv("HANABI_SAVE_FILE_TEST"); test && *test) {
                dest = test;
            } else if (!hanabi::links::headless()) {
                const std::string name =
                    hanabi::transcript_copy::export_title(sum, nullptr, id) + ".md";
                char chosen[4096] = {};
                if (!native_save_file(name.c_str(), chosen, sizeof chosen)) break;
                dest = chosen;
            }
            if (dest.empty()) break;
            std::ofstream out(dest, std::ios::trunc);
            if (out.good()) {
                out << *payload;
                app.raise_toast("Exported as Markdown", "", AppComponent::ToastUndo::None);
            } else {
                app.raise_toast("That conversation couldn't be written there", "",
                                AppComponent::ToastUndo::None);
            }
            break;
        }
        case Command::ChooseModel:
            if (app.view == SmartView::Chat) app.modelPopoverOpen = !app.modelPopoverOpen;
            break;
        case Command::PreviousDay:
            app.requestDayStep = -1;
            break;
        case Command::NextDay:
            app.requestDayStep = 1;
            break;
        case Command::PreviousTurn:
            app.requestTurnStep = -1;
            break;
        case Command::NextTurn:
            app.requestTurnStep = 1;
            break;
        case Command::PreviousConversation: step_conversation(app, -1, false); break;
        case Command::NextConversation: step_conversation(app, 1, false); break;
        case Command::PreviousUnread: step_conversation(app, -1, true); break;
        case Command::NextUnread: step_conversation(app, 1, true); break;
        case Command::ToggleCompanion:
            if (!conversation_on_screen(app).empty())
                app.companionRosterOpen = !app.companionRosterOpen;
            break;
        case Command::DockCompanion: {
            const std::string id = conversation_on_screen(app);
            if (auto* record = id.empty() ? nullptr : companion_open::record(app, id);
                record != nullptr && record->open) {
                using companion_container::Posture;
                record->posture = record->posture == Posture::Overlay ? Posture::Split
                                                                       : Posture::Overlay;
                companion_open::persist(app);
            }
            break;
        }
        case Command::NextView:
        case Command::PreviousView: {
            const auto& shelves = Settings::get().saved_views().shelves();
            if (shelves.empty()) break;
            const std::string here = current_view_id(app);
            int at = -1;
            for (int i = 0; i < static_cast<int>(shelves.size()); ++i)
                if (shelves[static_cast<std::size_t>(i)].id == here) at = i;
            const int delta = command == Command::NextView ? 1 : -1;
            // Forward from a view no longer listed lands first, back lands
            // last; otherwise the shelves wrap.
            const int next = at < 0
                                 ? (delta > 0 ? 0 : static_cast<int>(shelves.size()) - 1)
                                 : (at + delta + static_cast<int>(shelves.size())) %
                                       static_cast<int>(shelves.size());
            select_view(app, layout, std::string(shelves[static_cast<std::size_t>(next)].id));
            break;
        }
        case Command::Back: walk_journey(app, -1); break;
        case Command::Forward: walk_journey(app, 1); break;
        case Command::CycleToNextPane:
        case Command::CycleToPreviousPane: {
            const int to = pane_beside(app, command == Command::CycleToNextPane ? 1 : -1, true);
            if (to < 0) break;
            app.focusedPane = to;
            app.paneFocusPending = to;
            break;
        }
        case Command::SelectPreviousWorkspace:
            if (app.workspaces.valid(app.workspaces.previousIndex))
                app.requestSelectWorkspaceSlot = app.workspaces.previousIndex + 1;
            break;
        case Command::CaptureIssue:
            // Cmd+Shift+F captures here now, the way the reference has it.
            // Search kept Cmd+Y and its panel kept a menu row; what it lost
            // was a chord two apps disagreed about.
            open_bug_report(app, "capture");
            break;
        case Command::CatchUp:
            // The command is disabled while the queue is empty, and this
            // re-checks so a stale chord can't open an empty board. A walk
            // already under way keeps its place; a fresh open starts one.
            if (catch_up_holds_data(app)) {
                if (!app.boards.catchOpen) app.boards.walk.start();
                app.boards.catchOpen = true;
                app.boards.catchKeyboard = true;
                app.boards.liveKeyboard = false;
            }
            break;
        case Command::LiveAgents:
            if (live_agents_holds_data(app)) {
                app.boards.liveOpen = true;
                app.boards.liveKeyboard = true;
                app.boards.catchKeyboard = false;
            }
            break;
        case Command::OpenWelcome:
            app.requestOpenTab = model::surface_tab_id(model::Surface::Welcome);
            app.requestOpenTabKeep = true;
            break;
        case Command::ToggleWebPanel: {
            // The first configured panel, opened or found where its tab
            // already lives. The sidebar sections are the picker now, and
            // the tab strip is what closes a page, so there's nothing left
            // for a toggle to toggle. The command keeps its shortcut id,
            // since a chord somebody recorded for it still means this.
            const auto& panels = app.backendSettings.web_panels;
            if (!panels.empty())
                model::request_open_web_tab(app,
                                            model::web_entrance_tab_id(panels.front()));
            break;
        }
        case Command::Count:
            break;
        default: {
            if (const int slot = hanabi::shortcuts::view_slot_for(command); slot > 0) {
                const auto& shelves = Settings::get().saved_views().shelves();
                if (slot <= static_cast<int>(shelves.size()))
                    select_view(app, layout, std::string(shelves[static_cast<std::size_t>(slot - 1)].id));
                break;
            }
            // The eight divider nudges. The shell frame owns the dividers, so
            // the chord leaves a request and the renderer moves the one
            // enclosing the focused pane.
            const bool fine = command >= Command::ResizePaneLeftFine &&
                              command <= Command::ResizePaneDownFine;
            const float points = fine ? 6.0f : 24.0f;
            const Command base = fine ? static_cast<Command>(
                                            static_cast<int>(command) - 4)
                                      : command;
            if (base == Command::ResizePaneLeft)
                app.requestPaneNudge = AppComponent::PaneNudge{true, -points};
            else if (base == Command::ResizePaneRight)
                app.requestPaneNudge = AppComponent::PaneNudge{true, points};
            else if (base == Command::ResizePaneUp)
                app.requestPaneNudge = AppComponent::PaneNudge{false, -points};
            else if (base == Command::ResizePaneDown)
                app.requestPaneNudge = AppComponent::PaneNudge{false, points};
            break;
        }
    }
}

// What a `when` clause can ask about, read off live state at the
// moment a chord lands. Every key here is something the app already
// tracks for its own reasons; none is kept just for rules, so none
// can drift from what the reader sees. A key that isn't here reads
// false (keybindings.h), which is how a rule naming some other
// build's surface stays quiet instead of misfiring.
inline hanabi::keybindings::Context keybinding_context(
    AppComponent& app, LayoutComponent* layout) {
    hanabi::keybindings::Context out;
    const bool composer = app.keyboardClaim.caretInComposer;
    const bool field = app.keyboardClaim.caretInField;
    const bool find = app.pane().findOpen || app.viewerFindOpen;
    const auto* record = companion_open::record(app, companion_open::focused_session(app));
    out.set("composerFocus", composer);
    out.set("editableFocus", composer || field);
    out.set("findOpen", find);
    // The find bar's field isn't the composer, so a caret in some
    // other field while find is up is find's caret in every state the
    // reader can actually reach without clicking away first.
    out.set("findFocus", find && field);
    out.set("panelOpen", (record != nullptr && record->open) ||
                             !app.viewerImagePath.empty());
    out.set("viewerOpen", !app.viewerImagePath.empty());
    out.set("paletteOpen", app.paletteOpen);
    out.set("switcherOpen", app.recentSwitcher.open);
    out.set("listCursor", !app.listCursorId.empty());
    out.set("chatOpen", !conversation_on_screen(app).empty());
    out.set("draftThread", model::is_new_panel(app.pane().selectedId));
    out.set("composerEmpty", !app.composerHasContent);
    out.set("turnRunning",
            app.pane().openSession &&
                (app.pane().openSession->summary.state == api::ThreadState::Running ||
                 app.pane().openSession->summary.state == api::ThreadState::Working));
    out.set("sidebarOpen", layout == nullptr || !layout->sidebarCollapsed);
    out.set("isMac", true);
    return out;
}

// The registry commands with no menu row. Each re-checks its own
// target, the way the menu dispatch does, so a rule that fires in a
// context its author didn't picture no-ops rather than acting on
// whatever happens to be nearby.
inline bool dispatch_extra(std::string_view id, AppComponent& app,
                           hanabi::shortcuts::Shortcut chord = {}) {
    if (id == "thread.recent.next") return step_recent_switcher(app, 1, chord);
    if (id == "thread.recent.previous")
        return step_recent_switcher(app, -1, chord);
    if (const int slot = hanabi::navigation::jump_slot_of(id); slot > 0)
        return jump_to_thread(app, slot);
    if (id == "close_panel") {
        const auto* record =
            companion_open::record(app, companion_open::focused_session(app));
        if ((record == nullptr || !record->open) && app.viewerImagePath.empty())
            return false;
        companion_open::close_panel(app);
        return true;
    }
    if (id == "close_find") {
        if (!app.pane().findOpen && !app.viewerFindOpen) return false;
        app.pane().findOpen = false;
        app.viewerFindOpen = false;
        app.refocusComposer = true;
        return true;
    }
    if (id == "focus_composer") {
        app.request_composer_focus();
        app.refocusComposer = true;
        return true;
    }
    if (id == "show_row_menu") {
        if (app.listCursorId.empty() || app.listCursorRectW <= 0.0f) return false;
        app.close_row_menu();
        app.rowMenuOpen = true;
        app.rowMenuSessionId = app.listCursorId;
        // From the row, not from a pointer that may be anywhere: the
        // menu drops from the cursor row's lower left, and the menu
        // placement keeps it on screen from there.
        app.rowMenuX = app.listCursorRectX + 24.0f;
        app.rowMenuY = app.listCursorRectY + app.listCursorRectH;
        return true;
    }
    if (id == "star_current_conversation") {
        const std::string here = conversation_on_screen(app);
        if (here.empty()) return false;
        app.requestToggleStar = here;
        return true;
    }
    return false;
}

// Run one registry command if the app can run it now. Menu commands
// keep every gate the polling loop always applied -- a sheet owns the
// keyboard, a switched-off chord stays off, a command with no current
// target doesn't act. The rest answer to the sheet gate and their own
// target check. False means nothing ran.
inline bool dispatch_registered(const hanabi::keybindings::CommandInfo& command,
                                AppComponent& app, LayoutComponent* layout,
                                hanabi::shortcuts::Shortcut chord = {}) {
    // While the switcher is up, the keyboard is its. Another chord
    // landing under the held modifier would act on a thread the reader
    // is in the middle of leaving.
    if (app.recentSwitcher.open && command.id != "thread.recent.next" &&
        command.id != "thread.recent.previous")
        return false;
    if (command.menu) {
        if (command_blocked_by_sheet(app, *command.menu)) return false;
        if (!Settings::get().get_shortcut_enabled(*command.menu)) return false;
        if (!menubar_command_enabled(static_cast<int>(*command.menu))) return false;
        dispatch(*command.menu, app, layout);
        return true;
    }
    if (command_blocked_by_sheet(app, hanabi::shortcuts::Command::Count))
        return false;
    return dispatch_extra(command.id, app, chord);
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
            registry_ = hanabi::keybindings::build(Settings::get().get_shortcuts(),
                                                    Settings::get().keybinding_rules());
            chords_ = registry_.chords();
            // A dropped rule says so once, where the reader will see
            // it; Settings > Keyboard keeps the full list. Silence
            // here would read as the chord simply not working.
            if (!warned_ && !Settings::get().keybinding_warnings().empty()) {
                warned_ = true;
                app->raise_toast(Settings::get().keybinding_warnings().front(), "",
                                 AppComponent::ToastUndo::None);
            }
        }
        if (const int hint = menubar_take_quit_hint(); hint != 0)
            app->raise_toast(hint == 1 ? "Keep holding Cmd+Q to quit"
                                       : "Press Cmd+Q again to quit",
                             "", AppComponent::ToastUndo::None);

        menubar_set_command_enabled(
            static_cast<int>(hanabi::shortcuts::Command::ArchiveCurrentConversation),
            !archivable_on_screen(*app).empty());
        menubar_set_command_enabled(
            static_cast<int>(hanabi::shortcuts::Command::SettleThread),
            !settleable_on_screen(*app).empty());
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::FocusPreviousPane),
                                    pane_beside(*app, -1, false) >= 0);
        const auto* tileStrip = find_singleton<TabStripComponent>();
        // One tab is enough now: a lone panel splits into a Multiplex
        // with an empty half, so the rows stop asking for a second tab
        // to leave behind. An empty cell is the one panel with nothing
        // to split.
        const bool canSplit = app->view == SmartView::Chat && tileStrip != nullptr &&
                              !tileStrip->tabOrder.empty() &&
                              !model::is_empty_cell(app->pane().selectedId) &&
                              !app->pane().selectedId.empty();
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::SplitRight), canSplit);
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::SplitDown), canSplit);
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::MovePaneLeft),
                                    app->groupCount > 1 && app->focusedPane > 0);
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::MovePaneRight),
                                    app->groupCount > 1 && app->focusedPane + 1 < app->groupCount);
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::FocusNextPane),
                                    pane_beside(*app, 1, false) >= 0);

        note_journey(*app);
        note_recent_thread(*app);
        if (menubar_take_modified_escape()) app->recentSwitcher.open = false;
        commit_recent_switcher(*app);
        {
            // Content only. The sidebar and the tab strip keep their own
            // horizontal scroll, a sheet owns the window while it's up,
            // and the artifact viewer keeps whatever gesture it has.
            const bool armed =
                layout != nullptr && app->view == SmartView::Chat &&
                app->viewerImagePath.empty() && !app->showAuth &&
                !app->recentSwitcher.open &&
                !command_blocked_by_sheet(*app,
                                          hanabi::shortcuts::Command::Count);
            if (layout != nullptr)
                hanabi::history_swipe_bridge::configure(
                    armed, layout->main.x, layout->main.y, layout->main.width,
                    layout->main.height);
            for (const auto& event : hanabi::history_swipe_bridge::take())
                if (armed || swipe_.tracker.live) swipe_.feed(*app, event);
        }
        {
            const bool conversation = !conversation_on_screen(*app).empty();
            const auto enable = [](hanabi::shortcuts::Command c, bool on) {
                menubar_set_command_enabled(static_cast<int>(c), on);
            };
            using C = hanabi::shortcuts::Command;
            enable(C::ExportAsMarkdown, conversation);
            enable(C::CopyConversation, conversation);
            enable(C::ChooseModel, app->view == SmartView::Chat);
            enable(C::PreviousDay, conversation);
            enable(C::NextDay, conversation);
            enable(C::PreviousTurn, conversation);
            enable(C::NextTurn, conversation);
            enable(C::ToggleCompanion, conversation);
            enable(C::ToggleWebPanel, !app->backendSettings.web_panels.empty());
            const std::string id = conversation_on_screen(*app);
            const auto* record = id.empty() ? nullptr : companion_open::record(*app, id);
            enable(C::DockCompanion, record != nullptr && record->open);
            const int pane = app->clamp_pane(app->focusedPane);
            const int at = app->paneJourneyAt[pane];
            enable(C::Back, at > 0);
            enable(C::Forward,
                   at + 1 < static_cast<int>(app->paneJourney[pane].size()));
            const bool panes = pane_beside(*app, 1, true) >= 0;
            enable(C::CycleToNextPane, panes);
            enable(C::CycleToPreviousPane, panes);
            for (const C c : {C::ResizePaneLeft, C::ResizePaneRight, C::ResizePaneUp,
                              C::ResizePaneDown, C::ResizePaneLeftFine,
                              C::ResizePaneRightFine, C::ResizePaneUpFine,
                              C::ResizePaneDownFine})
                enable(c, panes);
            enable(C::SelectPreviousWorkspace,
                   app->workspaces.valid(app->workspaces.previousIndex) &&
                       app->workspaces.previousIndex != app->workspaces.activeIndex);
            // A board with nothing in it isn't a command that can act, so
            // the menu greys it and the palette leaves it out entirely.
            // One ask, because the board key walks the snoozes and the
            // asks to say whether anything moved, and this runs on every
            // frame the backdrop draws.
            const auto& boards = catalog_boards(*app);
            enable(C::CatchUp, !boards.catchQueue.empty());
            enable(C::LiveAgents, !boards.live.empty());
            const auto& shelves = Settings::get().saved_views().shelves();
            for (int slot = 1; slot <= 9; ++slot)
                enable(hanabi::shortcuts::command_for_view_slot(slot),
                       slot <= static_cast<int>(shelves.size()));
        }

        int nativeCommand = -1;
        if (menubar_take_command(&nativeCommand) && nativeCommand >= 0 &&
            nativeCommand < static_cast<int>(hanabi::shortcuts::Command::Count))
            if (!command_blocked_by_sheet(
                    *app, static_cast<hanabi::shortcuts::Command>(nativeCommand)))
                dispatch(static_cast<hanabi::shortcuts::Command>(nativeCommand),
                         *app, layout);

        if (app->shortcutRecording >= 0 || app->triageRecording >= 0 ||
            app->globalRecording >= 0) {
            // A chord pressed at a recorder belongs to the recorder.
            // Dropping the monitor's copy here keeps it from firing
            // when the recording ends.
            int droppedKey = 0;
            unsigned char droppedModifiers = 0;
            (void)menubar_take_rule_chord(&droppedKey, &droppedModifiers);
            return;
        }
        // A Cmd chord the reader's rules claim, taken by the native
        // monitor before the menu could answer it (menubar.mm). The
        // registry decides what it means here, defaults included, so
        // a clause that doesn't hold falls back to the menu command
        // the chord always had.
        int ruleKey = 0;
        unsigned char ruleModifiers = 0;
        if (menubar_take_rule_chord(&ruleKey, &ruleModifiers)) {
            const auto context = keybinding_context(*app, layout);
            if (const auto* command =
                    registry_.resolve({ruleKey, ruleModifiers}, context))
                dispatch_registered(*command, *app, layout,
                                    {ruleKey, ruleModifiers});
            return;
        }
        for (const auto chord : chords_) {
            // Poll before the enabled checks: a switched-off or currently
            // unavailable chord is read and refused, not invisible.
            if (!hanabi::keys::shortcut_pressed(chord)) continue;
            const auto context = keybinding_context(*app, layout);
            const auto* command = registry_.resolve(chord, context);
            if (command != nullptr &&
                dispatch_registered(*command, *app, layout, chord))
                break;
        }
    }

   private:
    std::uint64_t shortcutRevision_ = std::numeric_limits<std::uint64_t>::max();
    hanabi::keybindings::Registry registry_;
    std::vector<hanabi::shortcuts::Shortcut> chords_;
    bool warned_ = false;
    HistorySwipeInput swipe_;
};

}  // namespace ecs::commands
