#pragma once

// ---------------------------------------------------------------------------
// The main menu, as one table every reader walks.
//
// The reference reads its palette, its shortcuts pane and its cheat sheet off
// the live menu, so a command can't exist in one and not the others. This app
// can't do that literally -- the headless harness has no NSMenu, and a
// palette that only worked windowed would be a worse app -- so the menu
// itself is a table, and the native menu is built from it the same way the
// palette, the pane and the sheet are. Adding a menu item is still the one
// edit that puts a command everywhere, which was the point.
//
// System conventions carry their selector rather than only a title. The
// shortcuts pane hides them by selector, because a French menu shouldn't
// offer three unbindable rows, while their chords stay in conflict detection
// through shortcuts.h's reserved sentences. Separators are rows too: the
// shape of a menu is part of the menu.
//
// What isn't here isn't an oversight. New Conversation in New Window, Move
// Tab to New Window, Close Window, mini windows and terminals need windows
// this client doesn't have; Chat List, Task board, Briefing and the
// composer lock need their surfaces. A menu item over
// nothing would be a promise the app can't keep, so those arrive with their
// commands.

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "shortcuts.h"

namespace hanabi::menu_catalog {

using shortcuts::Command;

struct Item {
    enum class Kind { Command, System, Separator, Services };
    Kind kind = Kind::Separator;
    Command command = Command::Count;
    // System rows only. "{app}" stands for the product name, which branding
    // decides and this table must not.
    std::string_view title;
    std::string_view selector;
    shortcuts::Shortcut chord;
};

inline constexpr Item cmd(Command c) { return {Item::Kind::Command, c, "", "", {}}; }
inline constexpr Item sys(std::string_view title, std::string_view selector,
                          shortcuts::Shortcut chord = {}) {
    return {Item::Kind::System, Command::Count, title, selector, chord};
}
inline constexpr Item sep() { return {}; }
inline constexpr Item services() { return {Item::Kind::Services, Command::Count, "", "", {}}; }

namespace key = afterhours::keys;
using shortcuts::CommandModifier;
using shortcuts::OptionModifier;
using shortcuts::ShiftModifier;

struct Menu {
    std::string_view title;  // "{app}" for the application menu
    std::vector<Item> items;
};

inline const std::vector<Menu>& menus() {
    static const std::vector<Menu> all = [] {
        std::vector<Menu> out;
        out.push_back({"{app}",
                       {cmd(Command::About), sep(), cmd(Command::OpenSettings), sep(),
                        services(), sep(),
                        sys("Hide {app}", "hide:", {key::H, CommandModifier}),
                        sys("Hide Others", "hideOtherApplications:",
                            {key::H, static_cast<std::uint8_t>(CommandModifier |
                                                               OptionModifier)}),
                        sys("Show All", "unhideAllApplications:"), sep(),
                        sys("Quit {app}", "onQuit:", {key::Q, CommandModifier})}});
        // Cmd+N is a new conversation in this window and Cmd+T is the same
        // surface as a tab, because this client has one New Conversation and
        // a second surface would be the duplication it deleted.
        out.push_back({"File",
                       {cmd(Command::NewTask), cmd(Command::NewTab), sep(),
                        cmd(Command::CloseTab), cmd(Command::CloseKeptTab), sep(),
                        cmd(Command::ExportAsMarkdown), cmd(Command::CopyConversation),
                        sep(), cmd(Command::SettleThread),
                        cmd(Command::ArchiveCurrentConversation)}});
        out.push_back({"Edit",
                       {sys("Undo", "undo:", {key::Z, CommandModifier}),
                        sys("Redo", "redo:",
                            {key::Z, static_cast<std::uint8_t>(CommandModifier |
                                                               ShiftModifier)}),
                        sep(),
                        sys("Cut", "cut:", {key::X, CommandModifier}),
                        sys("Copy", "copy:", {key::C, CommandModifier}),
                        sys("Paste", "paste:", {key::V, CommandModifier}),
                        sys("Select All", "selectAll:", {key::A, CommandModifier}),
                        sep(),
                        cmd(Command::FindInThread),
                        cmd(Command::FindNext),
                        cmd(Command::FindPrevious),
                        sep(),
                        cmd(Command::PreviousDay),
                        cmd(Command::NextDay),
                        cmd(Command::PreviousTurn),
                        cmd(Command::NextTurn),
                        sep(),
                        cmd(Command::CopyThreadReference),
                        cmd(Command::CiteSelection),
                        sep(),
                        cmd(Command::ChooseModel),
                       }});
        Menu view{"View",
                  {cmd(Command::OpenPalette), cmd(Command::CatchUp),
                   cmd(Command::LiveAgents), cmd(Command::SearchSessions),
                   cmd(Command::SearchThreads), sep(),
                   cmd(Command::PreviousConversation), cmd(Command::NextConversation),
                   cmd(Command::PreviousUnread), cmd(Command::NextUnread), sep(),
                   cmd(Command::ToggleSidebar), cmd(Command::ToggleSplit),
                   cmd(Command::ToggleCompanion), cmd(Command::DockCompanion),
                   cmd(Command::ToggleWebPanel), sep(),
                   cmd(Command::NextView), cmd(Command::PreviousView)}};
        for (int slot = 1; slot <= 9; ++slot)
            view.items.push_back(cmd(shortcuts::command_for_view_slot(slot)));
        view.items.push_back(sep());
        view.items.push_back(cmd(Command::ZoomIn));
        view.items.push_back(cmd(Command::ZoomOut));
        view.items.push_back(cmd(Command::ZoomActual));
        out.push_back(std::move(view));

        Menu window{"Window",
                    {sys("Minimize", "performMiniaturize:", {key::M, CommandModifier}),
                     sys("Zoom", "performZoom:"), sep()}};
        for (const Command c :
             {Command::ShowPreviousTab, Command::ShowNextTab, Command::CycleTabsBackward,
              Command::CycleTabsForward, Command::PreviousTab, Command::NextTab})
            window.items.push_back(cmd(c));
        window.items.push_back(sep());
        for (int slot = 1; slot <= shortcuts::kTabSlots; ++slot)
            window.items.push_back(cmd(shortcuts::command_for_tab_slot(slot)));
        window.items.push_back(sep());
        window.items.push_back(cmd(Command::Back));
        window.items.push_back(cmd(Command::Forward));
        window.items.push_back(sep());
        for (const Command c :
             {Command::FocusPreviousPane, Command::FocusNextPane, Command::CycleToNextPane,
              Command::CycleToPreviousPane, Command::SplitRight, Command::SplitDown,
              Command::MovePaneLeft, Command::MovePaneRight, Command::ResizePaneLeft,
              Command::ResizePaneRight, Command::ResizePaneUp, Command::ResizePaneDown,
              Command::ResizePaneLeftFine, Command::ResizePaneRightFine,
              Command::ResizePaneUpFine, Command::ResizePaneDownFine})
            window.items.push_back(cmd(c));
        window.items.push_back(sep());
        window.items.push_back(cmd(Command::ReopenClosedTab));
        window.items.push_back(cmd(Command::SelectPreviousWorkspace));
        for (int slot = 1; slot <= 9; ++slot)
            window.items.push_back(cmd(shortcuts::command_for_workspace_slot(slot)));
        window.items.push_back(sep());
        window.items.push_back(sys("Bring All to Front", "arrangeInFront:"));
        out.push_back(std::move(window));

        out.push_back({"Help",
                       {cmd(Command::OpenWelcome), cmd(Command::OpenShortcuts),
                        cmd(Command::CaptureIssue),
                        cmd(Command::ReportBug)}});
        return out;
    }();
    return all;
}

inline std::string named(std::string_view title, std::string_view app) {
    std::string out(title);
    if (const std::size_t at = out.find("{app}"); at != std::string::npos)
        out.replace(at, 5, app);
    return out;
}

inline std::string title_of(const Item& item, std::string_view app = "Hanabi") {
    if (item.kind == Item::Kind::Command)
        return std::string(shortcuts::definition(item.command).title);
    return named(item.title, app);
}

// A command's menu and its path, for a palette detail that says where the
// command lives rather than repeating its section.
inline std::string path_of(Command command, std::string_view app = "Hanabi") {
    for (const Menu& m : menus())
        for (const Item& i : m.items)
            if (i.kind == Item::Kind::Command && i.command == command)
                return named(m.title, app);
    return {};
}

inline bool in_menu(Command command) { return !path_of(command).empty(); }

// The selectors the system owns. A shortcuts pane that offered Undo would be
// offering a chord AppKit answers before the app ever sees it.
inline bool system_convention(std::string_view selector) {
    for (const std::string_view s :
         {"undo:", "redo:", "cut:", "copy:", "paste:", "selectAll:", "hide:",
          "hideOtherApplications:", "unhideAllApplications:", "onQuit:",
          "performMiniaturize:", "performZoom:", "arrangeInFront:"})
        if (s == selector) return true;
    return false;
}

// What the palette takes from the menu: commands that can act now. Hidden,
// separator, disabled and system-convention rows drop out, so a command with
// no current target is absent rather than greyed.
template <typename Enabled>
std::vector<Command> palette_commands(Enabled enabled) {
    std::vector<Command> out;
    out.reserve(128);  // the palette asks this every frame it stands open
    for (const Menu& m : menus())
        for (const Item& i : m.items)
            if (i.kind == Item::Kind::Command && enabled(i.command))
                out.push_back(i.command);
    return out;
}

// The shortcuts pane files rows by purpose, with exact paths winning over
// whole menus: a tab slot is navigation wherever the menu keeps it, and
// Settings is the app's even though a reader reaches it like a command.
inline std::string_view purpose_of(Command c) {
    using C = Command;
    switch (c) {
        case C::NewTask:
        case C::ExportAsMarkdown:
        case C::CopyConversation:
        case C::CopyThreadReference:
        case C::CiteSelection:
        case C::ArchiveCurrentConversation:
        case C::SettleThread:
        case C::FindInThread:
        case C::FindNext:
        case C::FindPrevious:
        case C::PreviousDay:
        case C::NextDay:
        case C::PreviousTurn:
        case C::NextTurn:
        case C::ChooseModel:
        case C::PreviousConversation:
        case C::NextConversation:
        case C::PreviousUnread:
        case C::NextUnread:
            return "Conversation";
        case C::About:
        case C::OpenSettings:
        case C::OpenShortcuts:
        case C::ReportBug:
        case C::CaptureIssue:
        case C::OpenWelcome:
            return "App & Help";
        default:
            return "navigation & View";
    }
}

inline constexpr std::array<std::string_view, 3> kPurposes{"Conversation",
                                                           "navigation & View",
                                                           "App & Help"};

// Menu commands in menu order, filed under one purpose.
inline std::vector<Command> commands_for(std::string_view purpose) {
    std::vector<Command> out;
    for (const Menu& m : menus())
        for (const Item& i : m.items)
            if (i.kind == Item::Kind::Command && purpose_of(i.command) == purpose)
                out.push_back(i.command);
    return out;
}

// The cheat sheet's filter: every typed word has to match, so "pane tab"
// narrows rather than widening.
inline bool filter_matches(std::string_view haystack, std::string_view query) {
    const auto low = [](std::string_view s) {
        std::string out(s);
        for (char& c : out)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return out;
    };
    const std::string hay = low(haystack);
    std::size_t from = 0;
    while (from < query.size()) {
        while (from < query.size() && query[from] == ' ') ++from;
        std::size_t to = from;
        while (to < query.size() && query[to] != ' ') ++to;
        if (to > from && hay.find(low(query.substr(from, to - from))) == std::string::npos)
            return false;
        from = to;
    }
    return true;
}

}  // namespace hanabi::menu_catalog
