#pragma once

namespace hanabi::activate {

enum class Intent {
    None,
    Palette,
    SidebarSearch,
    Settings,
    Ask,
    ListCursor,
    ContextMenu,
    BoardPanel,
};

struct Surfaces {
    bool palette = false;
    bool sidebarSearch = false;
    bool contextMenu = false;
    bool rename = false;
    bool viewer = false;
    bool recordingShortcut = false;
    bool shortcuts = false;
    bool settings = false;
    bool auth = false;
    bool find = false;
    bool slashMenu = false;
    bool picker = false;
    bool askFocused = false;
    bool boardPanel = false;  // a floating board holding the keyboard
};

inline Intent resolve(const Surfaces& s) {
    if (s.palette) return Intent::Palette;
    if (s.sidebarSearch) return Intent::SidebarSearch;
    if (s.contextMenu) return Intent::ContextMenu;
    if (s.rename) return Intent::None;
    if (s.viewer) return Intent::None;
    if (s.recordingShortcut) return Intent::None;
    if (s.shortcuts) return Intent::None;
    if (s.auth) return Intent::None;
    if (s.boardPanel) return Intent::BoardPanel;
    if (s.settings) return Intent::Settings;
    if (s.find) return Intent::None;
    if (s.slashMenu) return Intent::None;
    if (s.picker) return Intent::None;
    if (s.askFocused) return Intent::Ask;
    return Intent::ListCursor;
}

inline const char* intent_name(Intent i) {
    switch (i) {
        case Intent::None: return "none";
        case Intent::Palette: return "palette";
        case Intent::SidebarSearch: return "sidebar_search";
        case Intent::Settings: return "settings";
        case Intent::Ask: return "ask";
        case Intent::ListCursor: return "list_cursor";
        case Intent::ContextMenu: return "context_menu";
        case Intent::BoardPanel: return "board_panel";
    }
    return "none";
}

}  // namespace hanabi::activate
