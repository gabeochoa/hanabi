#pragma once

// ---------------------------------------------------------------------------
// The workspace areas F6 walks, and where each one was left.
//
// Tab walks every control in the window, which is the right tool inside a
// form and the wrong one for getting from the sidebar to the composer: a
// long sidebar puts hundreds of rows between the two. F6 is the coarse
// move desktop apps agree on. It steps between the handful of areas the
// window is made of -- the sidebar, the tab strip, the pane, the composer,
// and a panel when one is open -- and each area remembers the control the
// reader last had, so coming back lands where they left rather than at
// the top of the area again.
//
// An area is read off the widget tree rather than declared by every
// renderer. The tree already says where a control lives: the sidebar,
// the main pane, Settings and a panel are named roots, the composer is
// a named bar inside the pane, and the strip's controls sit at the root
// under their own names because they are placed by geometry. Asking the
// tree means a new control joins its area by being drawn in it, with no
// registry to keep in step. Anything the rules don't claim -- a sheet, a
// menu, the palette -- is no area at all, which is what we want: those
// surfaces own the keyboard while they are up, and F6 doesn't walk
// behind them.
//
// Pure, so the walking and the remembering are assertable with no window.
// ---------------------------------------------------------------------------

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace ecs::model {

enum class WorkspaceArea { None, Sidebar, Tabs, Pane, Composer, Panel };

inline constexpr std::array<WorkspaceArea, 5> kWorkspaceAreas{
    WorkspaceArea::Sidebar, WorkspaceArea::Tabs, WorkspaceArea::Pane,
    WorkspaceArea::Composer, WorkspaceArea::Panel};

[[nodiscard]] inline constexpr int workspace_area_index(WorkspaceArea area) {
    return static_cast<int>(area) - 1;  // None answers -1
}

[[nodiscard]] inline std::string_view workspace_area_name(WorkspaceArea area) {
    switch (area) {
        case WorkspaceArea::Sidebar: return "sidebar";
        case WorkspaceArea::Tabs: return "tabs";
        case WorkspaceArea::Pane: return "pane";
        case WorkspaceArea::Composer: return "composer";
        case WorkspaceArea::Panel: return "panel";
        case WorkspaceArea::None: return "";
    }
    return "";
}

// Which area a control belongs to, from its own name and its ancestors'
// (nearest first, though the order doesn't matter: the checks run from
// the innermost claim outwards, because the composer bar sits inside
// the main pane and a panel can sit over both).
[[nodiscard]] inline WorkspaceArea workspace_area_of(
    const std::vector<std::string_view>& names) {
    const auto any = [&](auto&& pred) {
        for (const std::string_view name : names)
            if (pred(name)) return true;
        return false;
    };
    const auto starts = [](std::string_view name, std::string_view prefix) {
        return name.substr(0, prefix.size()) == prefix;
    };
    // A menu is nobody's area, whatever it was opened from. The strip's
    // menu carries the strip's prefix, so this has to come first.
    if (any([&](std::string_view n) {
            return starts(n, "tab_menu") || starts(n, "row_menu") ||
                   starts(n, "message_menu");
        }))
        return WorkspaceArea::None;
    if (any([&](std::string_view n) { return starts(n, "companion_"); }))
        return WorkspaceArea::Panel;
    if (any([](std::string_view n) {
            return n == "composer_bar" || n == "composer_bar_other";
        }))
        return WorkspaceArea::Composer;
    if (any([](std::string_view n) { return n == "settings_panel"; }))
        return WorkspaceArea::Pane;
    if (any([](std::string_view n) { return n == "sidebar"; }))
        return WorkspaceArea::Sidebar;
    if (any([&](std::string_view n) {
            return starts(n, "tab_") || starts(n, "mini_tab_") ||
                   starts(n, "workspace_") || starts(n, "session_chip_");
        }))
        return WorkspaceArea::Tabs;
    // A chat pane is its own absolute column, not a child of the main
    // pane the digests draw in, so both shapes name the area.
    if (any([&](std::string_view n) {
            return n == "main_pane" || n == "main_content" ||
                   starts(n, "split_") || starts(n, "mini_pane_");
        }))
        return WorkspaceArea::Pane;
    return WorkspaceArea::None;
}

// The next area that is actually on screen, wrapping at both ends. An
// area with nothing focusable in it isn't a stop: a folded-away panel
// or a pane with no composer shouldn't cost a keystroke that lands
// nowhere visible. From nowhere -- startup, or a sheet that just closed
// -- forward starts at the first area and backward at the last.
[[nodiscard]] inline WorkspaceArea workspace_area_step(
    WorkspaceArea from, int delta, const std::array<bool, 5>& present) {
    const int count = static_cast<int>(kWorkspaceAreas.size());
    const int step = delta < 0 ? -1 : 1;
    const int at = workspace_area_index(from);
    if (at < 0) {
        for (int i = 0; i < count; ++i) {
            const int index = step > 0 ? i : count - 1 - i;
            if (present[static_cast<std::size_t>(index)])
                return kWorkspaceAreas[static_cast<std::size_t>(index)];
        }
        return WorkspaceArea::None;
    }
    for (int i = 1; i <= count; ++i) {
        const int index = ((at + step * i) % count + count) % count;
        if (present[static_cast<std::size_t>(index)])
            return kWorkspaceAreas[static_cast<std::size_t>(index)];
    }
    return WorkspaceArea::None;
}

// Where an area was left. The entity is the first answer because it
// tells two rows with one name apart; the name is the fallback for a
// widget that was rebuilt under a new id while the reader was away.
struct RememberedFocus {
    long long entity = -1;
    std::string name;
};

struct WorkspaceFocus {
    WorkspaceArea current = WorkspaceArea::None;
    std::array<RememberedFocus, 5> remembered{};
    // A step a chord asked for, serviced once the tree it has to walk
    // has been built. A count rather than a flag, so two quick presses
    // in one frame still mean two areas.
    int pendingSteps = 0;

    // The reader is in this area now, however they got there -- a click
    // counts exactly as much as a keystroke, or F6 would bring them back
    // to a control they left by mouse an hour ago.
    void observe(WorkspaceArea area, long long entity, std::string_view name) {
        if (area == WorkspaceArea::None) return;
        current = area;
        remembered[static_cast<std::size_t>(workspace_area_index(area))] =
            RememberedFocus{entity, std::string(name)};
    }

    [[nodiscard]] const RememberedFocus& of(WorkspaceArea area) const {
        static const RememberedFocus none;
        const int at = workspace_area_index(area);
        return at < 0 ? none : remembered[static_cast<std::size_t>(at)];
    }
};

// Where an area nobody has visited yet puts the keyboard: the control
// the area is for, not whichever one the tree happens to hold first.
// An empty list, or a list whose names aren't on screen, falls back to
// the area's first focusable control.
[[nodiscard]] inline std::vector<std::string_view> workspace_area_doors(
    WorkspaceArea area) {
    switch (area) {
        case WorkspaceArea::Sidebar:
            return {"sb_search_text", "rail_search", "sb_new_chat"};
        case WorkspaceArea::Tabs:
            return {"tab_active", "tab_new"};
        case WorkspaceArea::Pane:
            return {"settings_search", "pane_header_search"};
        case WorkspaceArea::Composer:
            return {"composer_reply_input"};
        case WorkspaceArea::Panel:
        case WorkspaceArea::None:
            return {};
    }
    return {};
}

}  // namespace ecs::model
