#pragma once

#include <afterhours/src/core/key_codes.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace hanabi::shortcuts {

enum class Command : int {
    NewTask,
    NewTab,
    ReopenClosedTab,
    CloseTab,
    CloseKeptTab,
    ToggleSidebar,
    ToggleSplit,
    OpenSettings,
    OpenShortcuts,
    OpenPalette,
    FindInThread,
    FindNext,
    FindPrevious,
    SearchThreads,
    ZoomIn,
    ZoomOut,
    ZoomActual,
    SelectTab1,
    SelectTab2,
    SelectTab3,
    SelectTab4,
    SelectTab5,
    SelectTab6,
    SelectTab7,
    SelectTab8,
    SelectTab9,
    SelectWorkspace1,
    SelectWorkspace2,
    SelectWorkspace3,
    SelectWorkspace4,
    SelectWorkspace5,
    SelectWorkspace6,
    SelectWorkspace7,
    SelectWorkspace8,
    SelectWorkspace9,
    // Relative tab moves, the reference's Window menu rows in its order. The
    // Show pair steps and stops at either end; the two Cycle pairs wrap.
    ShowPreviousTab,
    ShowNextTab,
    CycleTabsBackward,
    CycleTabsForward,
    PreviousTab,
    NextTab,
    // File > Archive Current Conversation (the reference's 0.8.3). Unassigned by
    // default, like the reference: the user picks its key in Settings.
    ArchiveCurrentConversation,
    // File > Settle Thread. It earns a chord where archiving didn't,
    // because settling is the reversible filing: new activity undoes
    // it on its own, so a key pressed by mistake costs nothing.
    SettleThread,
    // Help > Report a Bug (the reference's 0.8.9 bug report). Unassigned.
    ReportBug,
    FocusPreviousPane,
    FocusNextPane,
    SplitRight,
    SplitDown,
    MovePaneLeft,
    MovePaneRight,
    SearchSessions,
    About,
    ExportAsMarkdown,
    CopyConversation,
    ChooseModel,
    // One effort step on the focused composer, through the current
    // model's own supported list. Control on the Mac too, because
    // Command-comma already opens Settings.
    DecreaseEffort,
    IncreaseEffort,
    PreviousDay,
    NextDay,
    // Edit > Previous Turn / Next Turn: step between the reader's own
    // prompts in a long thread. Unassigned, the way the commands this
    // answers ship elsewhere -- day jumping already holds the obvious
    // chords, and a reader who steps turns can record their own.
    PreviousTurn,
    NextTurn,
    PreviousConversation,
    NextConversation,
    PreviousUnread,
    NextUnread,
    ToggleCompanion,
    DockCompanion,
    NextView,
    PreviousView,
    GoToView1,
    GoToView2,
    GoToView3,
    GoToView4,
    GoToView5,
    GoToView6,
    GoToView7,
    GoToView8,
    GoToView9,
    Back,
    Forward,
    CycleToNextPane,
    CycleToPreviousPane,
    ResizePaneLeft,
    ResizePaneRight,
    ResizePaneUp,
    ResizePaneDown,
    ResizePaneLeftFine,
    ResizePaneRightFine,
    ResizePaneUpFine,
    ResizePaneDownFine,
    SelectPreviousWorkspace,
    CaptureIssue,
    // View > Catch Up… / Live Agents…, unassigned on purpose: the reference
    // gives neither a chord, because a chord is a claim on the reader's
    // hands a board the palette lists by name hasn't earned.
    CatchUp,
    LiveAgents,
    // Help > Welcome Tour. Unassigned: a tour somebody opens once
    // hasn't earned a chord, and the palette lists it by name.
    OpenWelcome,
    // View > Open Web Panel: the first configured panel, opened or found.
    // Unassigned, and disabled outright until the local file names a panel,
    // so the palette doesn't offer a page nobody configured. One command
    // rather than one per panel: these are an enum, and the reader's links
    // aren't, so the sidebar sections do the picking. It keeps the
    // "toggle_web_panel" id it shipped with.
    ToggleWebPanel,
    Count,
};

inline constexpr int kTabSlots = 9;

inline constexpr std::uint8_t CommandModifier = 1 << 0;
inline constexpr std::uint8_t ShiftModifier = 1 << 1;
inline constexpr std::uint8_t OptionModifier = 1 << 2;
inline constexpr std::uint8_t ControlModifier = 1 << 3;

inline constexpr unsigned long long PlatformShift = 1ULL << 17;
inline constexpr unsigned long long PlatformControl = 1ULL << 18;
inline constexpr unsigned long long PlatformOption = 1ULL << 19;
inline constexpr unsigned long long PlatformCommand = 1ULL << 20;
inline constexpr unsigned long long PlatformNumericPad = 1ULL << 21;
inline constexpr unsigned long long PlatformFunction = 1ULL << 23;

inline constexpr std::uint8_t modifiers_from_platform_flags(
    unsigned long long flags) {
    std::uint8_t out = 0;
    if (flags & PlatformCommand) out |= CommandModifier;
    if (flags & PlatformShift) out |= ShiftModifier;
    if (flags & PlatformOption) out |= OptionModifier;
    if (flags & PlatformControl) out |= ControlModifier;
    return out;
}

struct Shortcut {
    int key = 0;
    std::uint8_t modifiers = 0;
    constexpr bool operator==(const Shortcut&) const = default;
    constexpr bool empty() const { return key == 0; }
};

struct Definition {
    Command command;
    std::string_view key;
    std::string_view title;
    std::string_view section;
    Shortcut shortcut;
};

inline constexpr std::array<Definition,
                            static_cast<std::size_t>(Command::Count)>
    kDefinitions{{
        {Command::NewTask,
         "new_task",
         "New Conversation",
         "File",
         {afterhours::keys::N, CommandModifier},},
        {Command::NewTab,
         "new_tab",
         "New Tab",
         "File",
         {afterhours::keys::T, CommandModifier},},
        {Command::ReopenClosedTab,
         "reopen_closed_tab",
         "Reopen Closed Tab",
         "File",
         {afterhours::keys::T,
          static_cast<std::uint8_t>(CommandModifier | ShiftModifier)},},
        {Command::CloseTab,
         "close_tab",
         "Close Tab",
         "File",
         {afterhours::keys::W, CommandModifier},},
        {Command::CloseKeptTab,
         "close_kept_tab",
         "Close Kept Tab",
         "File",
         {afterhours::keys::W,
          static_cast<std::uint8_t>(CommandModifier | ShiftModifier)},},
        {Command::ToggleSidebar,
         "toggle_sidebar",
         "Toggle Sidebar",
         "View",
         {afterhours::keys::B, CommandModifier},},
        {Command::ToggleSplit,
         "toggle_split",
         "Toggle Split",
         "View",
         {afterhours::keys::BACKSLASH, CommandModifier},},
        {Command::OpenSettings,
         "open_settings",
         "Settings\xe2\x80\xa6",
         "Application",
         {afterhours::keys::COMMA, CommandModifier},},
        {Command::OpenShortcuts,
         "open_shortcuts",
         "Keyboard Shortcuts",
         "Help",
         {afterhours::keys::SLASH, CommandModifier},},
        {Command::OpenPalette,
         "open_palette",
         "Command Palette\xe2\x80\xa6",
         "View",
         {afterhours::keys::K, CommandModifier},},
        {Command::FindInThread,
         "find_in_thread",
         "Find in Conversation\xe2\x80\xa6",
         "Edit",
         {afterhours::keys::F, CommandModifier},},
        {Command::FindNext,
         "find_next",
         "Find Next",
         "Edit",
         {afterhours::keys::G, CommandModifier},},
        {Command::FindPrevious,
         "find_previous",
         "Find Previous",
         "Edit",
         {afterhours::keys::G,
          static_cast<std::uint8_t>(CommandModifier | ShiftModifier)},},
        {Command::SearchThreads,
         "search_threads",
         "Search Conversations",
         "View",
         {},},
        {Command::ZoomIn,
         "zoom_in",
         "Zoom In",
         "View",
         {afterhours::keys::EQUAL, CommandModifier},},
        {Command::ZoomOut,
         "zoom_out",
         "Zoom Out",
         "View",
         {afterhours::keys::MINUS, CommandModifier},},
        {Command::ZoomActual,
         "zoom_actual",
         "Actual Size",
         "View",
         {afterhours::keys::ZERO, CommandModifier},},
        {Command::SelectTab1,
         "select_tab_1",
         "Go to Pane Tab 1",
         "Window",
         {afterhours::keys::ONE, static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::SelectTab2,
         "select_tab_2",
         "Go to Pane Tab 2",
         "Window",
         {afterhours::keys::TWO, static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::SelectTab3,
         "select_tab_3",
         "Go to Pane Tab 3",
         "Window",
         {afterhours::keys::THREE, static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::SelectTab4,
         "select_tab_4",
         "Go to Pane Tab 4",
         "Window",
         {afterhours::keys::FOUR, static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::SelectTab5,
         "select_tab_5",
         "Go to Pane Tab 5",
         "Window",
         {afterhours::keys::FIVE, static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::SelectTab6,
         "select_tab_6",
         "Go to Pane Tab 6",
         "Window",
         {afterhours::keys::SIX, static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::SelectTab7,
         "select_tab_7",
         "Go to Pane Tab 7",
         "Window",
         {afterhours::keys::SEVEN, static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::SelectTab8,
         "select_tab_8",
         "Go to Pane Tab 8",
         "Window",
         {afterhours::keys::EIGHT, static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::SelectTab9,
         "select_tab_9",
         "Go to Pane Tab 9",
         "Window",
         {afterhours::keys::NINE, static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::SelectWorkspace1,
         "select_workspace_1",
         "Select Workspace 1",
         "Window",
         {afterhours::keys::ONE, CommandModifier},},
        {Command::SelectWorkspace2,
         "select_workspace_2",
         "Select Workspace 2",
         "Window",
         {afterhours::keys::TWO, CommandModifier},},
        {Command::SelectWorkspace3,
         "select_workspace_3",
         "Select Workspace 3",
         "Window",
         {afterhours::keys::THREE, CommandModifier},},
        {Command::SelectWorkspace4,
         "select_workspace_4",
         "Select Workspace 4",
         "Window",
         {afterhours::keys::FOUR, CommandModifier},},
        {Command::SelectWorkspace5,
         "select_workspace_5",
         "Select Workspace 5",
         "Window",
         {afterhours::keys::FIVE, CommandModifier},},
        {Command::SelectWorkspace6,
         "select_workspace_6",
         "Select Workspace 6",
         "Window",
         {afterhours::keys::SIX, CommandModifier},},
        {Command::SelectWorkspace7,
         "select_workspace_7",
         "Select Workspace 7",
         "Window",
         {afterhours::keys::SEVEN, CommandModifier},},
        {Command::SelectWorkspace8,
         "select_workspace_8",
         "Select Workspace 8",
         "Window",
         {afterhours::keys::EIGHT, CommandModifier},},
        {Command::SelectWorkspace9,
         "select_workspace_9",
         "Select Workspace 9",
         "Window",
         {afterhours::keys::NINE, CommandModifier},},
        {Command::ShowPreviousTab,
         "show_previous_tab",
         "Show Previous Tab",
         "Window",
         {afterhours::keys::LEFT_BRACKET, CommandModifier},},
        {Command::ShowNextTab,
         "show_next_tab",
         "Show Next Tab",
         "Window",
         {afterhours::keys::RIGHT_BRACKET, CommandModifier},},
        {Command::CycleTabsBackward,
         "cycle_tabs_backward",
         "Cycle Tabs Backward",
         "Window",
         {afterhours::keys::LEFT,
          static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::CycleTabsForward,
         "cycle_tabs_forward",
         "Cycle Tabs Forward",
         "Window",
         {afterhours::keys::RIGHT,
          static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::PreviousTab,
         "previous_tab",
         "Previous Tab",
         "Window",
         {afterhours::keys::TAB,
          static_cast<std::uint8_t>(ControlModifier | ShiftModifier)},},
        {Command::NextTab,
         "next_tab",
         "Next Tab",
         "Window",
         {afterhours::keys::TAB, ControlModifier},},
        {Command::ArchiveCurrentConversation,
         "archive_current_conversation",
         "Archive Current Conversation",
         "File",
         {},},
        {Command::SettleThread,
         "thread.settle",
         "Settle Thread",
         "File",
         {afterhours::keys::S,
          static_cast<std::uint8_t>(CommandModifier | ShiftModifier)},},
        {Command::ReportBug,
         "report_bug",
         "Report a Bug\xe2\x80\xa6",
         "Help",
         {},},
        {Command::FocusPreviousPane,
         "focus_previous_pane",
         "Focus Previous Pane",
         "Window",
         {afterhours::keys::LEFT,
          static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::FocusNextPane,
         "focus_next_pane",
         "Focus Next Pane",
         "Window",
         {afterhours::keys::RIGHT,
          static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::SplitRight,
         "split_right",
         "Split Panel Right",
         "Window",
         {afterhours::keys::BACKSLASH,
          static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::SplitDown,
         "split_down",
         "Split Panel Down",
         "Window",
         {afterhours::keys::BACKSLASH,
          static_cast<std::uint8_t>(CommandModifier | OptionModifier | ShiftModifier)},},
        {Command::MovePaneLeft,
         "move_pane_left",
         "Move Pane Left",
         "Window",
         {afterhours::keys::LEFT,
          static_cast<std::uint8_t>(CommandModifier | ControlModifier | OptionModifier)},},
        {Command::MovePaneRight,
         "move_pane_right",
         "Move Pane Right",
         "Window",
         {afterhours::keys::RIGHT,
          static_cast<std::uint8_t>(CommandModifier | ControlModifier | OptionModifier)},},
        {Command::SearchSessions,
         "search_sessions",
         "Search Sessions\xe2\x80\xa6",
         "View",
         {afterhours::keys::Y, CommandModifier},},
        {Command::About,
         "about",
         "About Hanabi",
         "Application",
         {},},
        {Command::ExportAsMarkdown,
         "export_as_markdown",
         "Export as Markdown\xe2\x80\xa6",
         "File",
         {afterhours::keys::E, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)},},
        {Command::CopyConversation,
         "copy_conversation",
         "Copy Conversation",
         "File",
         {afterhours::keys::C, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)},},
        {Command::ChooseModel,
         "choose_model",
         "Choose Model\xe2\x80\xa6",
         "Edit",
         {afterhours::keys::M, ControlModifier},},
        {Command::DecreaseEffort,
         "decrease_effort",
         "Decrease Effort",
         "Edit",
         {afterhours::keys::COMMA,
          static_cast<std::uint8_t>(ControlModifier | ShiftModifier)},},
        {Command::IncreaseEffort,
         "increase_effort",
         "Increase Effort",
         "Edit",
         {afterhours::keys::PERIOD,
          static_cast<std::uint8_t>(ControlModifier | ShiftModifier)},},
        {Command::PreviousDay,
         "previous_day",
         "Previous Day",
         "Edit",
         {afterhours::keys::UP, static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::NextDay,
         "next_day",
         "Next Day",
         "Edit",
         {afterhours::keys::DOWN, static_cast<std::uint8_t>(CommandModifier | OptionModifier)},},
        {Command::PreviousTurn,
         "previous_turn",
         "Previous Turn",
         "Edit",
         {},},
        {Command::NextTurn,
         "next_turn",
         "Next Turn",
         "Edit",
         {},},
        {Command::PreviousConversation,
         "previous_conversation",
         "Previous Conversation",
         "View",
         {afterhours::keys::UP, OptionModifier},},
        {Command::NextConversation,
         "next_conversation",
         "Next Conversation",
         "View",
         {afterhours::keys::DOWN, OptionModifier},},
        {Command::PreviousUnread,
         "previous_unread",
         "Previous Unread Conversation",
         "View",
         {afterhours::keys::UP, static_cast<std::uint8_t>(OptionModifier | ShiftModifier)},},
        {Command::NextUnread,
         "next_unread",
         "Next Unread Conversation",
         "View",
         {afterhours::keys::DOWN, static_cast<std::uint8_t>(OptionModifier | ShiftModifier)},},
        {Command::ToggleCompanion,
         "companion",
         "Companion",
         "View",
         {},},
        {Command::DockCompanion,
         "dock_companion",
         "Dock Companion",
         "View",
         {},},
        {Command::NextView,
         "next_view",
         "Next View",
         "View",
         {afterhours::keys::RIGHT_BRACKET, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::PreviousView,
         "previous_view",
         "Previous View",
         "View",
         {afterhours::keys::LEFT_BRACKET, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::GoToView1,
         "go_to_view_1",
         "Go to View 1",
         "View",
         {afterhours::keys::ONE, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::GoToView2,
         "go_to_view_2",
         "Go to View 2",
         "View",
         {afterhours::keys::TWO, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::GoToView3,
         "go_to_view_3",
         "Go to View 3",
         "View",
         {afterhours::keys::THREE, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::GoToView4,
         "go_to_view_4",
         "Go to View 4",
         "View",
         {afterhours::keys::FOUR, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::GoToView5,
         "go_to_view_5",
         "Go to View 5",
         "View",
         {afterhours::keys::FIVE, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::GoToView6,
         "go_to_view_6",
         "Go to View 6",
         "View",
         {afterhours::keys::SIX, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::GoToView7,
         "go_to_view_7",
         "Go to View 7",
         "View",
         {afterhours::keys::SEVEN, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::GoToView8,
         "go_to_view_8",
         "Go to View 8",
         "View",
         {afterhours::keys::EIGHT, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::GoToView9,
         "go_to_view_9",
         "Go to View 9",
         "View",
         {afterhours::keys::NINE, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::Back,
         "back",
         "Back",
         "Window",
         {afterhours::keys::LEFT_BRACKET, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)},},
        {Command::Forward,
         "forward",
         "Forward",
         "Window",
         {afterhours::keys::RIGHT_BRACKET, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)},},
        {Command::CycleToNextPane,
         "cycle_to_next_pane",
         "Cycle to Next Pane",
         "Window",
         {afterhours::keys::TAB, OptionModifier},},
        {Command::CycleToPreviousPane,
         "cycle_to_previous_pane",
         "Cycle to Previous Pane",
         "Window",
         {afterhours::keys::TAB, static_cast<std::uint8_t>(OptionModifier | ShiftModifier)},},
        {Command::ResizePaneLeft,
         "resize_pane_left",
         "Resize Pane Left",
         "Window",
         {afterhours::keys::LEFT, static_cast<std::uint8_t>(ControlModifier | OptionModifier)},},
        {Command::ResizePaneRight,
         "resize_pane_right",
         "Resize Pane Right",
         "Window",
         {afterhours::keys::RIGHT, static_cast<std::uint8_t>(ControlModifier | OptionModifier)},},
        {Command::ResizePaneUp,
         "resize_pane_up",
         "Resize Pane Up",
         "Window",
         {afterhours::keys::UP, static_cast<std::uint8_t>(ControlModifier | OptionModifier)},},
        {Command::ResizePaneDown,
         "resize_pane_down",
         "Resize Pane Down",
         "Window",
         {afterhours::keys::DOWN, static_cast<std::uint8_t>(ControlModifier | OptionModifier)},},
        {Command::ResizePaneLeftFine,
         "resize_pane_left_fine",
         "Resize Pane Left (Fine)",
         "Window",
         {afterhours::keys::LEFT, static_cast<std::uint8_t>(ControlModifier | OptionModifier | ShiftModifier)},},
        {Command::ResizePaneRightFine,
         "resize_pane_right_fine",
         "Resize Pane Right (Fine)",
         "Window",
         {afterhours::keys::RIGHT, static_cast<std::uint8_t>(ControlModifier | OptionModifier | ShiftModifier)},},
        {Command::ResizePaneUpFine,
         "resize_pane_up_fine",
         "Resize Pane Up (Fine)",
         "Window",
         {afterhours::keys::UP, static_cast<std::uint8_t>(ControlModifier | OptionModifier | ShiftModifier)},},
        {Command::ResizePaneDownFine,
         "resize_pane_down_fine",
         "Resize Pane Down (Fine)",
         "Window",
         {afterhours::keys::DOWN, static_cast<std::uint8_t>(ControlModifier | OptionModifier | ShiftModifier)},},
        {Command::SelectPreviousWorkspace,
         "select_previous_workspace",
         "Select Previous Workspace",
         "Window",
         {afterhours::keys::ZERO, static_cast<std::uint8_t>(CommandModifier | ControlModifier)},},
        {Command::CaptureIssue,
         "capture_issue",
         "Capture an Issue",
         "Help",
         {afterhours::keys::F, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)},},
        {Command::CatchUp,
         "catch_up",
         "Catch Up\xe2\x80\xa6",
         "View",
         {},},
        {Command::LiveAgents,
         "live_agents",
         "Live Agents\xe2\x80\xa6",
         "View",
         {},},
        {Command::OpenWelcome,
         "open_welcome",
         "Welcome Tour",
         "Help",
         {},},
        {Command::ToggleWebPanel,
         "toggle_web_panel",
         "Open Web Panel",
         "View",
         {},},
    }};

// The commands that ship with NO key. Every other default must be non-empty
// and unique; these are empty on purpose until the user records one.
inline constexpr bool unassigned_by_default(Command command) {
    return command == Command::ArchiveCurrentConversation ||
           command == Command::ReportBug ||
           command == Command::PreviousTurn ||
           command == Command::NextTurn ||
           command == Command::SearchThreads ||
           command == Command::About ||
           command == Command::ToggleCompanion ||
           command == Command::DockCompanion ||
           command == Command::CatchUp ||
           command == Command::LiveAgents ||
           command == Command::OpenWelcome ||
           command == Command::ToggleWebPanel;
}

using Bindings = std::array<Shortcut, kDefinitions.size()>;

inline constexpr std::size_t index(Command command) {
    return static_cast<std::size_t>(command);
}

inline constexpr const Definition& definition(Command command) {
    return kDefinitions[index(command)];
}

inline constexpr std::optional<Shortcut> shifted_alias(Command command, Shortcut bound) {
    if (command != Command::ZoomIn) return std::nullopt;
    if (!(bound == definition(command).shortcut)) return std::nullopt;
    return Shortcut{bound.key, static_cast<std::uint8_t>(bound.modifiers | ShiftModifier)};
}

inline constexpr Bindings defaults() {
    Bindings out{};
    for (const auto& item : kDefinitions)
        out[index(item.command)] = item.shortcut;
    return out;
}

inline const Definition* definition_for_key(std::string_view key) {
    for (const auto& item : kDefinitions)
        if (item.key == key) return &item;
    return nullptr;
}

// 1..9 for the tab-index commands, 0 for everything else.
inline constexpr int tab_slot_for(Command command) {
    const int at = static_cast<int>(command);
    const int first = static_cast<int>(Command::SelectTab1);
    if (at < first || at > static_cast<int>(Command::SelectTab9)) return 0;
    return at - first + 1;
}

inline constexpr int workspace_slot_for(Command command) {
    const int at = static_cast<int>(command);
    const int first = static_cast<int>(Command::SelectWorkspace1);
    if (at < first || at > static_cast<int>(Command::SelectWorkspace9)) return 0;
    return at - first + 1;
}
inline constexpr Command command_for_workspace_slot(int slot) {
    return static_cast<Command>(static_cast<int>(Command::SelectWorkspace1) + slot - 1);
}

inline constexpr int view_slot_for(Command command) {
    const int at = static_cast<int>(command);
    const int first = static_cast<int>(Command::GoToView1);
    if (at < first || at > static_cast<int>(Command::GoToView9)) return 0;
    return at - first + 1;
}
inline constexpr Command command_for_view_slot(int slot) {
    return static_cast<Command>(static_cast<int>(Command::GoToView1) + slot - 1);
}

// A relative tab move: how far, and whether running off an end comes round to
// the other one. delta 0 for every command that is not a relative move.
struct TabStep {
    int delta = 0;
    bool wraps = false;
};

inline constexpr TabStep tab_step_for(Command command) {
    switch (command) {
        case Command::ShowPreviousTab:
            return {-1, false};
        case Command::ShowNextTab:
            return {1, false};
        case Command::CycleTabsBackward:
        case Command::PreviousTab:
            return {-1, true};
        case Command::CycleTabsForward:
        case Command::NextTab:
            return {1, true};
        default:
            return {};
    }
}

// Where a relative move from `at` lands on a strip of `count`, or -1 when it
// lands nowhere new: no strip, no current tab, a single tab, or a
// non-wrapping step already at that end. "Nowhere new" is -1 rather than `at`
// so the caller never re-commits the tab it is already on.
inline constexpr int tab_index_after_step(int at, int count, TabStep step) {
    if (count <= 1 || at < 0 || at >= count || step.delta == 0) return -1;
    int next = at + step.delta;
    if (next < 0 || next >= count) {
        if (!step.wraps) return -1;
        next = ((next % count) + count) % count;
    }
    return next == at ? -1 : next;
}

inline constexpr Command command_for_tab_slot(int slot) {
    return static_cast<Command>(static_cast<int>(Command::SelectTab1) + slot -
                                1);
}

// Which tab a slot names, or -1 when it names none. The last slot is the LAST
// tab whatever the count, which is what every browser does with Cmd 9 and what
// makes the chord useful on a strip of three.
inline constexpr int tab_index_for_slot(int slot, int count) {
    if (count <= 0 || slot < 1 || slot > kTabSlots) return -1;
    if (slot == kTabSlots) return count - 1;
    return slot - 1 < count ? slot - 1 : -1;
}

inline std::string key_name(int key) {
    using namespace afterhours::keys;
    if (key >= A && key <= Z) return std::string(1, static_cast<char>(key));
    if (key >= ZERO && key <= NINE)
        return std::string(1, static_cast<char>(key));
    switch (key) {
        case APOSTROPHE:
            return "'";
        case COMMA:
            return ",";
        case MINUS:
            return "-";
        case PERIOD:
            return ".";
        case SLASH:
            return "/";
        case SEMICOLON:
            return ";";
        case EQUAL:
            return "=";
        case LEFT_BRACKET:
            return "[";
        case BACKSLASH:
            return "\\";
        case RIGHT_BRACKET:
            return "]";
        case GRAVE:
            return "`";
        case SPACE:
            return "Space";
        case TAB:
            return "Tab";
        case ENTER:
            return "Return";
        case BACKSPACE:
            return "Delete";
        case DELETE_KEY:
            return "Forward Delete";
        case LEFT:
            return "Left";
        case RIGHT:
            return "Right";
        case UP:
            return "Up";
        case DOWN:
            return "Down";
        case HOME:
            return "Home";
        case END:
            return "End";
        case PAGE_UP:
            return "Page Up";
        case PAGE_DOWN:
            return "Page Down";
        default:
            break;
    }
    if (key >= F1 && key <= F12) return "F" + std::to_string(key - F1 + 1);
    return "Unknown";
}

inline int key_from_token(std::string token) {
    std::transform(
        token.begin(), token.end(), token.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (token.size() == 1) {
        const unsigned char c = static_cast<unsigned char>(token[0]);
        if (c >= 'a' && c <= 'z') return afterhours::keys::A + c - 'a';
        if (c >= '0' && c <= '9') return afterhours::keys::ZERO + c - '0';
        switch (c) {
            case '\'':
                return afterhours::keys::APOSTROPHE;
            case ',':
                return afterhours::keys::COMMA;
            case '-':
                return afterhours::keys::MINUS;
            case '.':
                return afterhours::keys::PERIOD;
            case '/':
                return afterhours::keys::SLASH;
            case ';':
                return afterhours::keys::SEMICOLON;
            case '=':
                return afterhours::keys::EQUAL;
            case '[':
                return afterhours::keys::LEFT_BRACKET;
            case '\\':
                return afterhours::keys::BACKSLASH;
            case ']':
                return afterhours::keys::RIGHT_BRACKET;
            case '`':
                return afterhours::keys::GRAVE;
            default:
                break;
        }
    }
    if (token == "space") return afterhours::keys::SPACE;
    if (token == "tab") return afterhours::keys::TAB;
    if (token == "return") return afterhours::keys::ENTER;
    if (token == "delete") return afterhours::keys::BACKSPACE;
    if (token == "forward-delete") return afterhours::keys::DELETE_KEY;
    if (token == "left") return afterhours::keys::LEFT;
    if (token == "right") return afterhours::keys::RIGHT;
    if (token == "up") return afterhours::keys::UP;
    if (token == "down") return afterhours::keys::DOWN;
    if (token == "home") return afterhours::keys::HOME;
    if (token == "end") return afterhours::keys::END;
    if (token == "page-up" || token == "page up") return afterhours::keys::PAGE_UP;
    if (token == "page-down" || token == "page down") return afterhours::keys::PAGE_DOWN;
    if (token.size() >= 2 && token[0] == 'f') {
        const int n = std::atoi(token.c_str() + 1);
        if (n >= 1 && n <= 12) return afterhours::keys::F1 + n - 1;
    }
    return 0;
}

inline std::string display(Shortcut shortcut) {
    if (shortcut.empty()) return "Unassigned";
    std::string out;
    const auto add = [&out](std::string_view value) {
        if (!out.empty()) out += " ";
        out += value;
    };
    if (shortcut.modifiers & ControlModifier) add("Ctrl");
    if (shortcut.modifiers & OptionModifier) add("Opt");
    if (shortcut.modifiers & ShiftModifier) add("Shift");
    if (shortcut.modifiers & CommandModifier) add("Cmd");
    add(key_name(shortcut.key));
    return out;
}

inline std::string serialize(Shortcut shortcut) {
    if (shortcut.empty()) return "";
    std::string out;
    const auto add = [&out](std::string_view value) {
        if (!out.empty()) out += "+";
        out += value;
    };
    if (shortcut.modifiers & CommandModifier) add("cmd");
    if (shortcut.modifiers & ControlModifier) add("ctrl");
    if (shortcut.modifiers & OptionModifier) add("opt");
    if (shortcut.modifiers & ShiftModifier) add("shift");
    std::string key = key_name(shortcut.key);
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (key == "forward delete") key = "forward-delete";
    if (key == "page up") key = "page-up";
    if (key == "page down") key = "page-down";
    add(key);
    return out;
}

inline std::optional<Shortcut> parse(std::string_view encoded) {
    Shortcut out;
    std::size_t from = 0;
    while (from <= encoded.size()) {
        const std::size_t at = encoded.find('+', from);
        std::string token(encoded.substr(from, at == std::string_view::npos
                                                   ? encoded.size() - from
                                                   : at - from));
        std::transform(
            token.begin(), token.end(), token.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (token == "cmd")
            out.modifiers |= CommandModifier;
        else if (token == "ctrl")
            out.modifiers |= ControlModifier;
        else if (token == "opt")
            out.modifiers |= OptionModifier;
        else if (token == "shift")
            out.modifiers |= ShiftModifier;
        else {
            if (out.key != 0) return std::nullopt;
            out.key = key_from_token(token);
            if (out.key == 0) return std::nullopt;
        }
        if (at == std::string_view::npos) break;
        from = at + 1;
    }
    if (out.empty()) return std::nullopt;
    return out;
}

struct Validation {
    bool ok = false;
    std::string explanation;
};

// One chord in one spelling for collision checks. Cmd+Shift+= is Cmd++,
// and Zoom In's shipped Cmd+= already answers both, so recording either
// against another command has to collide with it.
inline constexpr Shortcut canonical(Shortcut s) {
    if (s.key == afterhours::keys::EQUAL)
        s.modifiers = static_cast<std::uint8_t>(s.modifiers & ~ShiftModifier);
    return s;
}

// Whether a chord may be bound at all, apart from who else holds it.
// Contextual rules (keybindings.h) layer on a chord another command
// already answers on purpose, so they ask this half and not the
// collision half below; the recorder asks both.
inline Validation validate_chord(Shortcut candidate) {
    using namespace afterhours::keys;
    if (candidate.empty())
        return {false, "Press a letter, number, or supported key."};
    // Ctrl Tab (and Ctrl Shift Tab) is the one Command-less chord admitted:
    // it types nothing and moves nothing a text field owns, and it is the
    // tab chord every browser and the reference answer.
    // The reference's Command-less families: Control Tab, Option Tab and
    // arrows, Control-Option divider nudges, and Control M for the model.
    // None of them types anything a field owns. Other chords still need
    // Command, so a recorder can't take a letter off typing.
    const bool controlTab =
        candidate.key == TAB &&
        (candidate.modifiers & (ControlModifier | OptionModifier)) != 0 &&
        (candidate.modifiers & CommandModifier) == 0;
    const bool arrow = candidate.key == LEFT || candidate.key == RIGHT ||
                       candidate.key == UP || candidate.key == DOWN;
    const bool optionArrow = arrow && (candidate.modifiers & OptionModifier) != 0 &&
                             (candidate.modifiers & CommandModifier) == 0;
    const bool controlModel = candidate.key == M &&
                              candidate.modifiers == ControlModifier;
    // The effort pair is admitted by its exact shape. Control with a
    // punctuation key generally still belongs to typing.
    const bool controlEffort =
        (candidate.key == COMMA || candidate.key == PERIOD) &&
        candidate.modifiers ==
            static_cast<std::uint8_t>(ControlModifier | ShiftModifier);
    const bool functionKey = candidate.key >= F1 && candidate.key <= F12;
    if ((candidate.modifiers & CommandModifier) == 0 && !controlTab &&
        !optionArrow && !controlModel && !controlEffort && !functionKey)
        return {
            false,
            "Include Command so normal typing and navigation stay unchanged."};

    const auto exact = [&](int key, std::uint8_t modifiers) {
        return candidate.key == key && candidate.modifiers == modifiers;
    };
    if (exact(Q, CommandModifier))
        return {false, "Cmd Q is reserved for Quit."};
    if (exact(Q, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)) ||
        exact(Q, static_cast<std::uint8_t>(CommandModifier | ShiftModifier |
                                           OptionModifier)))
        return {false, "That chord is reserved for logging out of macOS."};
    if (exact(H, CommandModifier))
        return {false, "Cmd H is reserved for Hide."};
    if (exact(H, static_cast<std::uint8_t>(CommandModifier | OptionModifier)))
        return {false, "Opt Cmd H is reserved for Hide Others."};
    if (exact(M, CommandModifier))
        return {false, "Cmd M is reserved for Minimize."};
    if (exact(D, static_cast<std::uint8_t>(CommandModifier | OptionModifier)))
        return {false, "Opt Cmd D is reserved for the Dock."};
    if (exact(F, static_cast<std::uint8_t>(CommandModifier | ControlModifier)))
        return {false, "Ctrl Cmd F is reserved for full screen."};
    if (exact(SPACE, CommandModifier))
        return {false, "Cmd Space is reserved for Spotlight."};
    if (exact(SPACE,
              static_cast<std::uint8_t>(CommandModifier | ControlModifier)))
        return {false, "Ctrl Cmd Space is reserved for emoji and symbols."};
    if (exact(THREE,
              static_cast<std::uint8_t>(CommandModifier | ShiftModifier)) ||
        exact(FOUR,
              static_cast<std::uint8_t>(CommandModifier | ShiftModifier)) ||
        exact(FIVE, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)))
        return {false, "That chord is reserved for macOS screenshots."};
    if (exact(TAB, CommandModifier))
        return {false, "Cmd Tab is reserved for switching apps."};
    if (exact(GRAVE, CommandModifier))
        return {false, "Cmd ` is reserved for switching windows."};
    if (exact(Q, static_cast<std::uint8_t>(CommandModifier | ControlModifier)))
        return {false, "Ctrl Cmd Q is reserved for locking the Mac."};
    if (exact(ESCAPE,
              static_cast<std::uint8_t>(CommandModifier | OptionModifier)))
        return {false, "Opt Cmd Esc is reserved for Force Quit."};
    if (exact(N, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)) ||
        exact(K, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)))
        return {false,
                "That chord is reserved by Hanabi's focus-gated desktop "
                "shortcuts."};
    if ((candidate.modifiers == CommandModifier &&
         (candidate.key == A || candidate.key == C || candidate.key == V ||
          candidate.key == X || candidate.key == Z)) ||
        exact(Z, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)))
        return {false, "That chord is reserved for standard text editing."};

    return {true, ""};
}

inline Validation validate(Command command, Shortcut candidate,
                           const Bindings& bindings) {
    if (const Validation chord = validate_chord(candidate); !chord.ok)
        return chord;
    for (const auto& item : kDefinitions) {
        if (item.command == command) continue;
        if (!bindings[index(item.command)].empty() &&
            canonical(bindings[index(item.command)]) == canonical(candidate))
            return {false, "Already used by " + std::string(item.title) + "."};
    }
    return {true, ""};
}

inline std::string native_key_equivalent(Shortcut shortcut) {
    using namespace afterhours::keys;
    // AppKit matches the character the key produced, and a lowercase
    // equivalent claims the unshifted chord whatever the mask says:
    // Copy Conversation (Shift+Cmd+C, spelled "c") ate plain Cmd+C in a
    // real window and copied the whole conversation, while Redo never
    // matched at all. Shift gets the shifted character, everywhere.
    const bool shift = (shortcut.modifiers & ShiftModifier) != 0;
    if (shortcut.key >= A && shortcut.key <= Z)
        return std::string(1, static_cast<char>((shift ? 'A' : 'a') + shortcut.key - A));
    if (shortcut.key >= ZERO && shortcut.key <= NINE)
        return shift ? std::string(1, ")!@#$%^&*("[shortcut.key - ZERO])
                     : std::string(1, static_cast<char>('0' + shortcut.key - ZERO));
    if (shift) {
        switch (shortcut.key) {
            case APOSTROPHE: return "\"";
            case COMMA: return "<";
            case MINUS: return "_";
            case PERIOD: return ">";
            case SLASH: return "?";
            case SEMICOLON: return ":";
            case EQUAL: return "+";
            case LEFT_BRACKET: return "{";
            case BACKSLASH: return "|";
            case RIGHT_BRACKET: return "}";
            case GRAVE: return "~";
            default: break;
        }
    }
    switch (shortcut.key) {
        case APOSTROPHE:
            return "'";
        case COMMA:
            return ",";
        case MINUS:
            return "-";
        case PERIOD:
            return ".";
        case SLASH:
            return "/";
        case SEMICOLON:
            return ";";
        case EQUAL:
            return "=";
        case LEFT_BRACKET:
            return "[";
        case BACKSLASH:
            return "\\";
        case RIGHT_BRACKET:
            return "]";
        case GRAVE:
            return "`";
        // AppKit matches a key equivalent against the characters the key
        // produced: Shift Tab produces backtab (U+0019), not Tab, so an item
        // carrying "\t" with Shift would never match.
        case TAB:
            return (shortcut.modifiers & ShiftModifier) ? "\x19" : "\t";
        // NSLeftArrowFunctionKey .. NSDownArrowFunctionKey, as UTF-8.
        case LEFT:
            return "\xef\x9c\x82";
        case RIGHT:
            return "\xef\x9c\x83";
        case UP:
            return "\xef\x9c\x80";
        case DOWN:
            return "\xef\x9c\x81";
        // NSHomeFunctionKey, NSEndFunctionKey, NSPageUp/DownFunctionKey, and
        // NSF1FunctionKey onward -- the key itself, never a letter standing in.
        case HOME:
            return "\xef\x9c\xaa";
        case END:
            return "\xef\x9c\xab";
        case PAGE_UP:
            return "\xef\x9c\xac";
        case PAGE_DOWN:
            return "\xef\x9c\xad";
        case ENTER:
            return "\r";
        case SPACE:
            return " ";
        case BACKSPACE:
            return "\x7f";
        case DELETE_KEY:
            return "\xef\x9c\xa8";
        default:
            break;
    }
    if (shortcut.key >= F1 && shortcut.key <= F12) {
        // U+F704 + n, as UTF-8.
        const unsigned cp = 0xF704u + static_cast<unsigned>(shortcut.key - F1);
        std::string out;
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        return out;
    }
    return "";
}

}  // namespace hanabi::shortcuts
