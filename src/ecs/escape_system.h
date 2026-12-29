#pragma once

// ---------------------------------------------------------------------------
// One owner for Esc.
//
// Esc was polled in four places — the find bar, the transcript selection, the
// composer field, and each of the three overlays. afterhours' injector is
// multi-reader (a press stays readable for the whole frame), so they ALL fired
// on one keystroke: dismissing the settings sheet also dropped your selection
// and wiped the draft you had typed.
//
// So the key is read exactly once, here, and resolved into a single intent by
// what is on top: the rename modal draws over the shortcuts sheet, which draws
// over settings, which draws over the find bar, which sits over the composer's
// own menus (slash commands, the model picker, the effort picker), which sit
// over the transcript. The auth overlay is deliberately absent — login gates
// the app and Esc must not dismiss it.
//
// The composer is the LAST rung and gets ClearTranscript: it owns a two-step
// rule of its own (ecs/composer_escape.h) and only ever sees a press nothing
// above it wanted. There is no new-task sheet rung any more — the new-thread
// surface is a pane, not an overlay, so Escape reaches the composer there
// exactly as it does in a thread.
//
// Registered ahead of every consumer, so the intent is already resolved by the
// time a UI system reads it.
// ---------------------------------------------------------------------------

#include "../keys.h"
#include "components.h"
#include "ui_imports.h"
#include "keyboard_focus.h"
#include "../ui/text_select.h"

namespace ecs {

struct EscapeSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>&, float) override {
        auto* app = find_singleton<AppComponent>();
        if (!app) return;

        app->escape = EscapeIntent::None;
        if (!hanabi::keys::pressed(hanabi::keys::kEscape)) return;

        if (app->companionRosterOpen)
            app->companionRosterOpen = false;
        else if (!app->viewerImagePath.empty() && app->viewerFindOpen)
            app->viewerFindOpen = false;  // one press for find, the next for the file
        else if (!app->viewerImagePath.empty())
            app->escape = EscapeIntent::CloseArtifactViewer;
        else if (app->paletteOpen)
            app->escape = EscapeIntent::ClosePalette;
        else if (!any_text_field_focused() &&
                 ((app->boards.catchOpen && app->boards.catchKeyboard) ||
                  (app->boards.liveOpen && app->boards.liveKeyboard)))
            app->escape = EscapeIntent::CloseBoardPanel;
        else if (app->rowMenuOpen || app->messageMenuOpen ||
                 (find_singleton<TabStripComponent>() &&
                  find_singleton<TabStripComponent>()->menuOpen))
            app->escape = EscapeIntent::CloseContextMenu;
        else if (app->viewEditor.open)
            app->escape = EscapeIntent::CloseRename;
        else if (app->renameOpen && !app->renamePending)
            app->escape = EscapeIntent::CloseRename;
        else if (app->spaceSettings.open && app->spaceSettings.busy.empty())
            app->escape = EscapeIntent::CloseSpaceSettings;
        else if (app->connectService.open)
            // Busy means the press goes nowhere: Escape must not fall
            // through the sheet and close Settings behind it.
            app->escape = app->connectService.work == 0
                              ? EscapeIntent::CloseConnectService
                              : EscapeIntent::None;
        else if (app->shortcutRecording >= 0 || app->triageRecording >= 0 ||
                 app->globalRecording >= 0)
            app->escape = EscapeIntent::CancelShortcutRecording;
        else if (app->showShortcuts)
            app->escape = EscapeIntent::CloseShortcuts;
        else if (app->showBugReport)
            app->escape = EscapeIntent::CloseBugReport;
        else if (app->captureHelperOpen)
            app->escape = EscapeIntent::CloseCaptureHelper;
        else if (app->markupOpen)
            app->escape = EscapeIntent::CloseMarkup;
        else if (app->companion.open)
            app->escape = EscapeIntent::CloseCompanion;
        else if (app->showSettings)
            app->escape = EscapeIntent::CloseSettings;
        else if (app->searchFieldFocused)
            app->escape = EscapeIntent::SidebarSearch;
        else if (app->any_find_open())
            app->escape = EscapeIntent::CloseFind;
        else if (app->slashMenuOpen)
            app->escape = EscapeIntent::CloseSlashMenu;
        else if (app->modelPopoverOpen)
            app->escape = EscapeIntent::CloseModelPicker;
        else if (app->planPopoverOpen)
            app->escape = EscapeIntent::ClosePlanPicker;
        else if (app->changesPopoverOpen)
            app->escape = EscapeIntent::CloseChangesPanel;
        else if (app->contextPopoverOpen)
            app->escape = EscapeIntent::CloseContextPopover;
        else if (app->threadDetailsOpen) {
            // Closed here rather than through an intent: the pane that
            // drew the panel may be showing another thread by now, and
            // a press nothing consumes would be eaten for good.
            app->threadDetailsOpen = false;
            app->threadDetailsArranging = false;
            app->threadDetailsDrag.live = false;
        }
        else if (app->foldPopoverOpen)
            app->escape = EscapeIntent::CloseFoldPicker;
        else if (app->nodePopoverOpen)
            app->escape = EscapeIntent::CloseNodePicker;
        else if (app->folderPopoverOpen || app->optionsPopoverOpen ||
                 app->newChatSpacePickerOpen)
            app->escape = EscapeIntent::CloseLaunchPicker;
        else if (app->serverDrafts.open)
            app->escape = EscapeIntent::CloseDraftsPicker;
        else if (Settings::get().get_escape_stops() &&
                 app->client_for(app->pane().selectedId) &&
                 app->client_for(app->pane().selectedId)->supports_interrupt() &&
                 !app->interruptPending &&
                 (app->should_steer_open() ||
                  (app->streamActive &&
                   app->streamSessionId == app->pane().selectedId)))
            app->escape = EscapeIntent::StopTurn;
        else if (app->askFocused && any_text_field_focused())
            app->escape = EscapeIntent::None;
        else if (app->askFocused)
            app->escape = EscapeIntent::DeclineAsk;
        // Zoom, last but one. Everything above keeps the press -- a menu, a
        // sheet, find, a running turn -- and so does a composer holding
        // words or a live selection, because those are things a reader
        // presses Escape to put away. Only an unclaimed press steps out,
        // and it steps out one level rather than clearing the path.
        else if (Settings::get().pane_zoom_enabled() &&
                 !model::pane_zoom_trim(app->paneZoom.path, app->layoutDocument)
                      .nodes.empty() &&
                 !app->composerHasContent &&
                 !hanabi::text_select::state().has_range())
            app->escape = EscapeIntent::ZoomOut;
        else
            app->escape = EscapeIntent::ClearTranscript;
    }
};

}  // namespace ecs
