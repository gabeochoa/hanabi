#pragma once

#include "../keys.h"
#include "../ui/activation.h"
#include "components.h"
#include "keyboard_focus.h"
#include "ui_imports.h"

namespace ecs {

inline hanabi::activate::Surfaces activate_surfaces(const AppComponent& app,
                                                    bool tabMenuOpen) {
    hanabi::activate::Surfaces out;
    out.palette = app.paletteOpen;
    out.sidebarSearch = app.searchFieldFocused;
    out.contextMenu = app.rowMenuOpen || app.messageMenuOpen || app.composerMenuOpen || tabMenuOpen;
    // Sheets that own Enter by doing nothing with it: the view editor and
    // Space settings save through buttons, so Enter must not fall through
    // to the list or the draft behind them.
    out.rename = app.renameOpen || app.viewEditor.open || app.spaceSettings.open ||
                 app.connectService.open;
    out.viewer = app.companionCovers;
    out.recordingShortcut = app.shortcutRecording >= 0 || app.triageRecording >= 0 ||
                            app.globalRecording >= 0;
    out.shortcuts = app.showShortcuts || app.showBugReport || app.markupOpen;
    out.settings = app.showSettings;
    out.auth = app.showAuth;
    out.find = app.any_find_open();
    out.slashMenu = app.slashMenuOpen;
    out.picker = app.modelPopoverOpen || app.contextPopoverOpen ||
                 app.planPopoverOpen || app.foldPopoverOpen ||
                 app.nodePopoverOpen || app.changesPopoverOpen;
    out.askFocused = app.askFocused;
    // A board panel holds the keyboard only while no text field does:
    // opening a stop hands it to the thread, which is where catching up
    // actually happens.
    out.boardPanel = (app.boards.catchOpen && app.boards.catchKeyboard) &&
                     !any_text_field_focused();
    return out;
}

struct ActivateSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>&, float) override {
        auto* app = find_singleton<AppComponent>();
        if (!app) return;

        app->activate = ActivateIntent::None;
        app->menuLateral = 0;
        const bool left = hanabi::keys::pressed(hanabi::keys::kLeft);
        const bool right = hanabi::keys::pressed(hanabi::keys::kRight);
        if (left != right) {
            const auto* lateralStrip = find_singleton<TabStripComponent>();
            if (app->rowMenuOpen || app->messageMenuOpen || app->composerMenuOpen ||
                (lateralStrip != nullptr && lateralStrip->menuOpen))
                app->menuLateral = right ? 1 : -1;
        }
        if (!hanabi::keys::pressed(hanabi::keys::kEnter)) return;

        const auto* strip = find_singleton<TabStripComponent>();
        const auto surfaces =
            activate_surfaces(*app, strip != nullptr && strip->menuOpen);
        switch (hanabi::activate::resolve(surfaces)) {
            case hanabi::activate::Intent::None:
                app->activate = ActivateIntent::None;
                break;
            case hanabi::activate::Intent::Palette:
                app->activate = ActivateIntent::Palette;
                break;
            case hanabi::activate::Intent::SidebarSearch:
                app->activate = ActivateIntent::SidebarSearch;
                break;
            case hanabi::activate::Intent::Settings:
                app->activate = ActivateIntent::Settings;
                break;
            case hanabi::activate::Intent::Ask:
                app->activate = ActivateIntent::Ask;
                break;
            case hanabi::activate::Intent::ListCursor:
                app->activate = ActivateIntent::ListCursor;
                break;
            case hanabi::activate::Intent::ContextMenu:
                app->activate = ActivateIntent::ContextMenu;
                break;
            case hanabi::activate::Intent::BoardPanel:
                app->activate = ActivateIntent::BoardPanel;
                break;
        }
    }
};

}  // namespace ecs
