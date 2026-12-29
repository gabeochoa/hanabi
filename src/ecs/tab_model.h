#pragma once

// Pure, graphics-free tab-flow logic (open / focus / close), extracted from
// TabBarSystem so it can be exercised headlessly in tests with the real
// afterhours entity system but no window / UIContext / graphics backend.
//
// The rendering system (tab_bar_system.h) delegates to these, so the tested
// logic IS the shipped logic.
//
// The layout document (layout_tree.h) is the layout, and this file is the
// bridge between it and what this client draws. Structural changes -- split,
// move, merge, close, reopen -- go through the document's one operation door
// and the panes and tab entities are rebuilt from its visible leaves. Opening
// and switching keep their shipped side effects (a new tab lands at the
// bottom, a switch keeps its reading position) and record the same change in
// the document. Panes in a row is a projection: a column, a group or another
// window in the tree survives being drawn this way.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cmath>
#include <map>
#include <optional>
#include <string>

#include <branding.h>

#include <afterhours/src/core/entity_helper.h>
#include <afterhours/src/core/entity_query.h>
#include "../entity_lookup.h"
#include "../util/format.h"
#include "../core/surface_tabs.h"
#include "../ui/design_tokens.h"
#include "components.h"
#include "../core/tab_groups.h"
#include "../core/tab_groups_json.h"
#include "../core/layout_json.h"
#include "shell_layout.h"
#include "web_panel_tabs.h"
#include "tab_keep_flash.h"
#include "ui_clock.h"
#include "../resize_drive.h"

namespace ecs::model {

// The December strip's numbers: tabs share width uniformly from 212 down to
// a 98 floor (72 of title, 20 of padding, 6 of spacing), then the strip
// scrolls. The selected tab is taller and merges into its pane.
inline constexpr float kTabMinWidth = theme::geometry::tabs::kMinWidth;
inline constexpr float kTabMaxWidth = theme::geometry::tabs::kMaxWidth;
inline constexpr float kTabGap = theme::geometry::tabs::kSpacing;
inline constexpr float kTabSelectedH = theme::geometry::tabs::kSelectedHeight;
inline constexpr float kTabUnselectedH = theme::geometry::tabs::kUnselectedHeight;
inline constexpr float kTabStripInset = theme::geometry::tabs::kStripLeadingInset;   // the foot's reach
inline constexpr float kTabGlyphShedW = theme::geometry::tabs::kGlyphShedWidth;
inline constexpr float kNewTabColumnW = theme::geometry::tabs::kNewTabColumn;

// Graphics-free equivalent of ui_imports.h's find_singleton_entity<Tab,
// ActiveTab>() — the render header keeps its own; this one has no UI deps.
inline afterhours::Entity* active_tab_entity() {
    return hanabi::first_entity_with<Tab, ActiveTab>();
}

// Defined with the rest of the bridge below; opening and closing need them.
inline void sync_layout_from_ui(const TabStripComponent& strip, AppComponent& app);

// The zoom the shell draws: the stored path while either switch is on, the
// whole window while neither is. The path itself stays either way, so
// turning the switch back on returns the reader to where they were.
inline PaneZoomPath effective_pane_zoom(const AppComponent& app) {
    if (!app.paneZoomEnabled) return {};
    return pane_zoom_trim(app.paneZoom.path, app.layoutDocument);
}
inline void materialize_layout(TabStripComponent& strip, AppComponent& app,
                               bool refresh = false, bool showChat = true);

inline void switch_to_tab(AppComponent& app, afterhours::Entity& newTab) {
    // Even with one top-level pane: the keyboard may be in a Multiplex
    // cell past it, and writing this tab into that cell let the next
    // materialisation put the cell's own thread back, so the open the
    // reader asked for quietly never happened.
    const int group = newTab.get<Tab>().group;
    if (group >= 0 && group < app.groupCount && group != app.focusedPane) {
        app.focusedPane = group;
        app.paneFocusPending = group;
    }
    auto& pane = app.pane();
    pane.supersede_transcript_loads();
    if (auto* old = active_tab_entity()) old->removeComponent<ActiveTab>();
    newTab.addComponent<ActiveTab>();
    auto& tab = newTab.get<Tab>();
    pane.selectedId = tab.sessionId;
    pane.requestOpenId = tab.sessionId;
    app.view = SmartView::Chat;
    if (!app.layoutDocumentPending) layout_select(app.layoutDocument, tab.sessionId);
}

// A tab's caption: the thread's title, or the raw id while the list has not
// caught up. A thread the user just started is created locally and only appears
// in the session list on the next refresh, so at open time there is no title
// and the tab used to be stuck reading its id ("new1") for the rest of the
// session. Resolved fresh on every render instead.
inline std::string_view tab_label_view_for(const AppComponent& app,
                                           const std::string& id) {
    // A surface tab (Settings) names itself: there is no thread behind it to
    // read a title from, and its id is a scheme, not something to show.
    if (is_group_tab(id)) {
        const LayoutPlace place = layout_place_of(app.layoutDocument, id);
        if (place.found)
            if (const LayoutWindow* window = app.layoutDocument.window(place.window))
                if (const LayoutNode* group = layout_find(window->root, place.node))
                    return group->name;
    }
    if (const std::string_view reserved = reserved_tab_title(id); !reserved.empty())
        return reserved;
    const auto* sum = app.find_summary(id);
    if (sum && !sum->title.empty()) {
        // A thread this client created untitled, while the server may
        // still be naming it, draws the pending label instead of the
        // untitled fallback (iss-xxxx; the reference's GeneratedTitleWait).
        if (app.generatedTitleWait.is_pending(
                id, sum->title,
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                    .count()))
            return api::generated_title_wait::kPendingLabel;
        return fmtutil::display_title_view(sum->title);
    }
    for (const auto& pane : app.panes) {
        if (pane.openSession && pane.openSession->summary.id == id &&
            !pane.openSession->summary.title.empty())
            return fmtutil::display_title_view(pane.openSession->summary.title);
    }
    // The title the layout itself stored, which is what an imported tab has
    // until the catalog names it -- and all it may ever have while the
    // backend won't attach it. The catalog above wins whenever it answers,
    // so a rename isn't held back by somebody else's snapshot.
    if (const LayoutItem* item = app.layoutDocument.item(id);
        item != nullptr && item->extra.is_object() && item->extra.contains("title") &&
        item->extra["title"].is_string()) {
        const std::string& stored = item->extra["title"].get_ref<const std::string&>();
        if (!stored.empty()) return fmtutil::display_title_view(stored);
    }
    return id;
}

// A Browser tab's name is composed from the local file -- the panel, then
// the link, then which copy -- so it's a string rather than a view of
// anything that outlives the call. It has to come before the reserved
// title, or every page a reader opens is a chip that says "Browser".
inline std::string tab_label_for(const AppComponent& app,
                                 const std::string& id) {
    // The reader's own name for a panel tab wins over the kind and over a
    // page's configured name. It lives in the document, so restore, reopen
    // and a mini strip all read the same words.
    if (std::string chosen = layout_tab_name(app.layoutDocument, id);
        !chosen.empty())
        return chosen;
    if (is_web_panel_tab(id))
        return resolve_web_panel_tab(app.backendSettings, id).title;
    std::string title(tab_label_view_for(app, id));
    if (const int copy = panel_copy_number(id); copy > 1)
        title += " (" + std::to_string(copy) + ")";
    return title;
}

inline const std::string& refresh_tab_label(const AppComponent& app, Tab& tab) {
    // Only a composed caption needs a string built each frame. An ordinary
    // thread title is still a view of the catalog's own words.
    if (is_web_panel_tab(tab.sessionId) || panel_copy_number(tab.sessionId) > 1 ||
        !layout_tab_name(app.layoutDocument, tab.sessionId).empty()) {
        const std::string title = tab_label_for(app, tab.sessionId);
        if (tab.label != title) {
            tab.label = title;
            tab.accessibleLabel.clear();
            tab.closeAccessibleLabel.clear();
        }
        return tab.label;
    }
    const std::string_view title = tab_label_view_for(app, tab.sessionId);
    if (tab.label != title) {
        tab.label.assign(title);
        tab.accessibleLabel.clear();
        tab.closeAccessibleLabel.clear();
    }
    return tab.label;
}

inline const std::string& tab_close_accessible_label(Tab& tab) {
    if (tab.closeAccessibleLabel.empty()) {
        tab.closeAccessibleLabel.reserve(tab.label.size() + 11);
        tab.closeAccessibleLabel.append("Close tab: ").append(tab.label);
    }
    return tab.closeAccessibleLabel;
}

inline const std::string& tab_accessible_label(Tab& tab, bool active,
                                               bool selected = false) {
    if (tab.accessibleLabel.empty() || tab.accessiblePinned != tab.pinned ||
        tab.accessibleActive != active || tab.accessibleSelected != selected) {
        tab.accessibleLabel.clear();
        tab.accessibleLabel.reserve(tab.label.size() + 24);
        tab.accessibleLabel.append("Tab: ").append(tab.label);
        if (tab.pinned) tab.accessibleLabel.append(", pinned");
        if (active) tab.accessibleLabel.append(", active");
        if (selected) tab.accessibleLabel.append(", selected");
        tab.accessiblePinned = tab.pinned;
        tab.accessibleActive = active;
        tab.accessibleSelected = selected;
    }
    return tab.accessibleLabel;
}

// The one tab currently showing a PREVIEW, or nullptr. There is never more than
// one: opening a second preview reuses this tab instead of adding another.
inline afterhours::Entity* preview_tab_entity(const TabStripComponent& strip) {
    // Merge first, then look up: a tab created earlier in the same frame is not
    // in the entity map yet, and finding exactly that tab is what this is for.
    // active_tab_entity's query forces the same merge.
    const auto& tabs = hanabi::entities_with<Tab>();
    for (auto tabId : strip.tabOrder) {
        for (const auto& ref : tabs) {
            afterhours::Entity& e = *ref;
            if (e.id == tabId && !e.get<Tab>().keptOpen &&
                can_hold_preview_slot(e.get<Tab>().sessionId))
                return &e;
        }
    }
    return nullptr;
}

// Commit to a tab: it stops being a glance and becomes one the user is using.
// Idempotent, so "keep it" can be said on every path that means it without any
// caller having to check first.
inline void keep_tab(afterhours::Entity& tabEntity) {
    if (tabEntity.has<Tab>()) tabEntity.get<Tab>().keptOpen = true;
}

inline void set_tab_pinned(Tab& tab, bool pinned) {
    tab.pinned = pinned;
    tab.accessibleLabel.clear();
    if (pinned) tab.keptOpen = true;
}

// Commit to every tab there is, previews included. The document sweep
// reaches a preview in a mini cell or another window, which has no tab
// entity here; the entity sweep covers the drawn ones, and a caller opening
// a tab next runs this first so that open's sync writes kept rather than
// restoring the mark it found.
inline void keep_every_tab(TabStripComponent& strip, AppComponent& app) {
    for (auto tabId : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(tabId);
        if (opt.valid() && opt->has<Tab>()) keep_tab(opt.asE());
    }
    std::vector<std::string> previews;
    for (const auto& [itemId, item] : app.layoutDocument.items)
        if (item.preview) previews.push_back(itemId);
    for (const std::string& itemId : previews)
        layout_keep(app.layoutDocument, itemId);
}

// Open `id` in a tab: focus if already open, else create a new tab.
// `keep` false means this is a PREVIEW — a sidebar row clicked once. A preview
// REUSES the existing preview tab rather than opening another, so browsing a
// list never leaves a trail of tabs behind. Only a backend thread can be
// that glance, though: a provider chat always opens kept, in a panel of
// its own, whatever the row click asked for (can_hold_preview_slot).
// Asking for a thread that is already open always keeps it: the second
// look is the commitment.
// `pinned` applies to a NEWLY created tab only. It is a parameter rather than
// something the caller sets afterwards because an entity created here cannot be
// found by EntityHelper::getEntityForID until the ECS merges at the end of the
// frame — a restore loop that opened tabs and then looked them up by id to
// stamp state on them silently stamped nothing (see FRICTION_LOG).
inline void open_session_in_tab(TabStripComponent& strip, AppComponent& app,
                                const std::string& id, bool keep = true,
                                bool pinned = false, int group = -1) {
    keep = keep || !can_hold_preview_slot(id);
    sync_layout_from_ui(strip, app);
    for (auto tabId : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(tabId);
        if (opt.valid() && opt->has<Tab>() && opt->get<Tab>().sessionId == id) {
            keep_tab(opt.asE());
            switch_to_tab(app, opt.asE());
            return;
        }
    }
    // A thread the strip has no entity for is not necessarily closed: a
    // mini cell's tabs and another window's are in the document alone.
    // Creating a top-level entity for one put the same conversation in the
    // window twice and left the bridge to reconcile a duplicate it had
    // never agreed to. Showing it where it lives is the second look, and
    // the pane that ends up holding it takes the keyboard.
    if (!app.layoutDocumentPending && layout_place_of(app.layoutDocument, id).found) {
        layout_keep(app.layoutDocument, id);
        layout_select(app.layoutDocument, id);
        materialize_layout(strip, app);
        for (std::size_t i = 0; i < app.active_pane_count(); ++i)
            if (app.panes[i].selectedId == id) {
                app.focusedPane = static_cast<int>(i);
                app.paneFocusPending = app.focusedPane;
                break;
            }
        app.view = SmartView::Chat;
        return;
    }
    // The reader is working in a mini cell. That cell's strip is where a
    // new thread belongs, and it is a strip only the document knows: the
    // entity path below would stamp the new tab with the cell's pane
    // index as its group, which names no top-level pane at all, so the
    // tab drew nowhere and the next sync read the window as having that
    // many panes. Open it in the document and materialise.
    if (!app.layoutDocumentPending && group < 0 &&
        app.focusedPane >= app.groupCount &&
        app.focusedPane < static_cast<int>(app.panes.size()) &&
        !app.panes[static_cast<std::size_t>(app.focusedPane)].layoutTabs.empty()) {
        LayoutOpen how;
        how.preview = !keep;
        how.pinned = pinned;
        how.tabs = app.panes[static_cast<std::size_t>(app.focusedPane)].layoutTabs;
        if (layout_open(app.layoutDocument, id, how)) {
            materialize_layout(strip, app);
            for (std::size_t i = 0; i < app.active_pane_count(); ++i)
                if (app.panes[i].selectedId == id) {
                    app.focusedPane = static_cast<int>(i);
                    app.paneFocusPending = app.focusedPane;
                    app.panes[i].scrollBottomPending = id;
                    break;
                }
            app.view = SmartView::Chat;
            return;
        }
    }
    // New tab.
    if (auto* old = active_tab_entity()) old->removeComponent<ActiveTab>();

    afterhours::Entity* e = nullptr;
    if (!keep) {
        // Reuse the tab already holding a preview: same slot in tabOrder, same
        // entity, new thread — which is what makes clicking down a list feel
        // like one pane changing rather than tabs accumulating.
        e = preview_tab_entity(strip);
    }
    if (e == nullptr) {
        e = &afterhours::EntityHelper::createEntity();
        e->addComponent<Tab>();
        e->get<Tab>().group =
            std::clamp(group >= 0 ? group : app.focusedPane, 0,
                       std::max(0, app.groupCount - 1));
        strip.tabOrder.push_back(e->id);
    }
    if (std::getenv("HANABI_DUMP"))
        std::fprintf(stderr, "open_session_in_tab: %s keep=%d pinned=%d tabs=%zu (restoreDone=%d)\n",
                     id.c_str(), keep ? 1 : 0, pinned ? 1 : 0, strip.tabOrder.size(),
                     app.restoreDone ? 1 : 0);
    auto& tab = e->get<Tab>();
    const std::string nextLabel = tab_label_for(app, id);
    const bool identityChanged = tab.sessionId != id || tab.label != nextLabel;
    tab.sessionId = id;
    tab.label = nextLabel;
    if (identityChanged) {
        tab.accessibleLabel.clear();
        tab.closeAccessibleLabel.clear();
    }
    tab.keptOpen = keep;
    tab.pinned = pinned;
    e->addComponentIfMissing<ActiveTab>();

    if (tab.group >= 0 && tab.group < app.groupCount &&
        tab.group != app.focusedPane) {
        app.focusedPane = tab.group;
        app.paneFocusPending = tab.group;
    }
    auto& pane = app.pane();
    pane.supersede_transcript_loads();
    pane.selectedId = id;
    pane.requestOpenId = id;  // loader fetches the transcript
    // First time this thread is opened (a NEW tab) -> land at the bottom
    // (newest message). Switching to an already-open tab returns above and
    // never sets this, so its scroll position is preserved.
    pane.scrollBottomPending = id;
    app.view = SmartView::Chat;
    // The same open, in the document: its preview slot is this strip's, so a
    // reused preview panel is the panel that was already there.
    LayoutOpen how;
    how.preview = !keep;
    how.pinned = pinned;
    if (const LayoutWindow* window = app.layoutDocument.live_window()) {
        const auto panes = layout_panes(*window);
        if (tab.group >= 0 && tab.group < static_cast<int>(panes.size()))
            how.tabs = panes[static_cast<std::size_t>(tab.group)].tabs;
    }
    // Before the first frame has materialised it, the tree still holds the
    // restored focus. An open that lands there joins it quietly rather than
    // deciding where the reader was.
    if (app.layoutDocumentPending) {
        if (!layout_place_of(app.layoutDocument, id).found) {
            how.background = true;
            how.preview = false;
            how.tabs.clear();
            layout_open(app.layoutDocument, id, how);
        }
    } else {
        layout_open(app.layoutDocument, id, how);
    }
}

// ---------------------------------------------------------------------------
// Drag-to-reorder (pure logic, unit-tested headlessly).
//
// The tab strip lays tabs out left-to-right in uniform-width slots. While a
// tab is dragged, its "center" follows the cursor; the target drop index is
// the slot whose center the dragged center has passed. We compute that purely
// from geometry so the reorder decision is testable without a live mouse:
//   * stripX / slotStride: the x of the first slot and the per-tab advance
//     (uniform tab width + inter-tab gap).
//   * draggedCenterX: the current center-x of the dragged tab.
//   * count: number of tabs.
// Returns a clamped insertion index in [0, count-1].
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// Chrome-style overflow width (pure, unit-tested).
//
// Chrome keeps every open tab visible by SHRINKING them to share the strip,
// down to a comfortable floor. Below that floor it stops shrinking (tabs would
// become illegible) and instead lets the strip SCROLL. We model exactly that:
//
//   compute_tab_width(stripW, count, minW, maxW, gap):
//     * 0 tabs            -> maxW (unused, but well-defined).
//     * fits at <= maxW   -> uniform share (stripW split evenly), capped at
//                            maxW so a couple of tabs don't stretch huge.
//     * would go < minW   -> CLAMP at minW; the tabs now overflow and the
//                            strip must scroll (see compute_max_scroll).
//   The returned width is the SAME for every tab (uniform), which keeps the
//   existing drag-reorder slot math (slotStride) valid.
// ---------------------------------------------------------------------------
inline float compute_tab_width(float stripW, size_t count, float minW,
                               float maxW, float gap) {
    if (count == 0) return maxW;
    float totalGap = gap * static_cast<float>(count - 1);
    float perTab = (stripW - totalGap) / static_cast<float>(count);
    return std::clamp(perTab, minW, maxW);
}

// Total pixel width the tabs+gaps occupy at width `tabW`. (count-1 gaps.)
inline float compute_content_width(size_t count, float tabW, float gap) {
    if (count == 0) return 0.0f;
    return static_cast<float>(count) * tabW +
           gap * static_cast<float>(count - 1);
}

// How far the strip can scroll horizontally: content width beyond the visible
// strip, floored at 0 (never scroll when everything fits).
inline float compute_max_scroll(float stripW, size_t count, float tabW,
                                float gap) {
    float content = compute_content_width(count, tabW, gap);
    return std::max(0.0f, content - stripW);
}

// The padding a tab of this width can actually carry. A strip clips the
// tab at its edge to whatever sliver is left, and both strips kept asking
// for their whole-tab padding inside that sliver: a 2pt mini tab with 24pt
// of padding, warned about once per cell per fold. The left inset keeps
// what it can and the close reserve sheds first, because a tab that narrow
// already gave up its close mark. A tab with room gets exactly what it
// asked for, so no settled geometry moves.
struct TabPadding {
    float left = 0.0f;
    float right = 0.0f;
};
inline TabPadding tab_padding(float width, float left, float right) {
    const float room = std::max(0.0f, width);
    const float keptLeft = std::clamp(left, 0.0f, room);
    return {keptLeft, std::clamp(right, 0.0f, room - keptLeft)};
}

// The part of a tab the strip can actually show: its span intersected
// with the run's own edges. The strip used to clamp only a tab's right
// edge and merely flag one that straddled the left, so everything after
// that flag -- the fill, the title inside it, the pin, the hover -- still
// measured from a left edge under the sidebar, and a scrolled strip
// painted a partial tab's title across the sidebar header. Hit-testing
// and the mini strip each clamped their own way besides. This is the one
// intersection they all read, so the tab a reader can see is exactly the
// tab that's drawn and pressable. A tab that only touches an edge shows
// nothing, and a degenerate tab or run doesn't invent a sliver.
struct VisibleTabSpan {
    float x = 0.0f;
    float width = 0.0f;
    bool visible = false;
    bool clippedLeft = false;
    bool clippedRight = false;
    bool clipped() const { return clippedLeft || clippedRight; }
};
inline VisibleTabSpan visible_tab_span(float x, float width, float left,
                                       float right) {
    if (width <= 0.0f || right <= left) return {};
    VisibleTabSpan span;
    span.clippedLeft = x < left;
    span.clippedRight = x + width > right;
    span.x = std::max(x, left);
    span.width = std::min(x + width, right) - span.x;
    if (span.width <= 0.0f) return {};
    span.visible = true;
    return span;
}

// Clamp a proposed scroll offset into [0, maxScroll].
inline float clamp_scroll(float offset, float maxScroll) {
    if (maxScroll <= 0.0f) return 0.0f;
    return std::clamp(offset, 0.0f, maxScroll);
}

inline float horizontal_scroll_delta(float wheelX, float wheelY, bool overStrip,
                                     bool shiftDown) {
    if (overStrip && wheelX != 0.0f) return wheelX;
    if ((overStrip || shiftDown) && wheelY != 0.0f) return wheelY;
    return 0.0f;
}

// Given the currently-active tab's index, return a scroll offset that makes
// that tab FULLY visible (Chrome scrolls a freshly-selected off-screen tab
// into view). If the tab's left edge is left of the viewport, scroll so its
// left aligns to the strip's left; if its right edge is past the viewport,
// scroll so its right aligns to the strip's right. Otherwise keep `offset`.
// slotStride == tabW + gap. Result is clamped to [0, maxScroll].
inline float scroll_to_show(size_t activeIndex, float offset, float stripW,
                            float tabW, float gap, size_t count) {
    if (count == 0) return 0.0f;
    float slotStride = tabW + gap;
    float tabLeft = slotStride * static_cast<float>(activeIndex);
    float tabRight = tabLeft + tabW;
    float maxScroll = compute_max_scroll(stripW, count, tabW, gap);
    float out = offset;
    if (tabLeft < offset) {
        out = tabLeft;  // scroll left to reveal
    } else if (tabRight > offset + stripW) {
        out = tabRight - stripW;  // scroll right to reveal
    }
    return clamp_scroll(out, maxScroll);
}

inline size_t compute_drop_index(float draggedCenterX, float stripX,
                                 float slotStride, size_t count) {
    if (count <= 1 || slotStride <= 0.0f) return 0;
    // Which slot does the dragged center sit over? slot i's center is at
    // stripX + slotStride*i + slotStride/2, i.e. index = round to nearest slot
    // by (center - stripX) / stride.
    float rel = (draggedCenterX - stripX) / slotStride;
    long idx = static_cast<long>(std::floor(rel));
    if (idx < 0) idx = 0;
    if (idx > static_cast<long>(count) - 1) idx = static_cast<long>(count) - 1;
    return static_cast<size_t>(idx);
}

// Move the tab currently at `from` to sit at `to` (stable erase+insert). No-op
// if indices are equal, out of range, or fewer than 2 tabs. Order-only: it
// never touches the ActiveTab marker or any app selection, so the active tab
// and its content stay exactly as they were — only the visual order changes.
inline void reorder_tab(TabStripComponent& strip, size_t from, size_t to) {
    const size_t n = strip.tabOrder.size();
    if (n < 2 || from >= n || to >= n || from == to) return;
    auto id = strip.tabOrder[from];
    strip.tabOrder.erase(strip.tabOrder.begin() + static_cast<long>(from));
    // After erasing, indices > from shift left by one; `to` was computed
    // against the pre-erase layout's slot centers, so it already refers to the
    // desired final position. Clamp to the post-erase size and insert.
    size_t insertAt = to;
    if (insertAt > strip.tabOrder.size()) insertAt = strip.tabOrder.size();
    strip.tabOrder.insert(strip.tabOrder.begin() + static_cast<long>(insertAt),
                          id);
}

inline bool session_is_open(const TabStripComponent& strip,
                            const std::string& sessionId) {
    if (sessionId.empty()) return false;
    for (auto tabId : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(tabId);
        if (opt.valid() && opt->has<Tab>() &&
            opt->get<Tab>().sessionId == sessionId)
            return true;
    }
    return false;
}

inline void retarget_split_pane(Pane& target, const std::string& id) {
    target.supersede_transcript_loads();
    target.selectedId = id;
    target.requestOpenId = id;
    target.scrollBottomPending = id;
}

inline void release_pane(Pane& closed) {
    closed.supersede_transcript_loads();
    closed.openSession.reset();
    closed.transcriptState = LoadState::Idle;
    closed.transcriptError.clear();
    closed.transcriptLoadingId.clear();
    closed.requestOpenId.clear();
    closed.findOpen = false;
    closed.findQuery.clear();
    closed.findIndex = 0;
    closed.findCurrent = {};
    closed.findSyncedId.clear();
    closed.findSynced = {};
    if (!closed.selectedId.empty())
        closed.scrollBottomPending = closed.selectedId;
}

inline void reset_pane_to(Pane& pane, const std::string& sessionId) {
    pane.supersede_transcript_loads();
    pane.selectedId = sessionId;
    pane.requestOpenId = sessionId;
    pane.openSession.reset();
    pane.transcriptState = LoadState::Idle;
    pane.transcriptError.clear();
    pane.transcriptLoadingId.clear();
    pane.scrollBottomPending.clear();
    pane.hasMoreOlder = false;
    pane.requestLoadOlder = false;
    pane.loadingOlder = false;
    pane.anchorPending.clear();
    pane.findCount = 0;
    pane.findScrollPending = false;
}

inline void reconcile_panes_with_tabs(const TabStripComponent& strip,
                                      AppComponent& app,
                                      const std::string& fallbackId) {
    // A Multiplex cell's tabs live in the document alone, with no tab
    // entity in the strip. Asking only the strip therefore read every
    // cell as showing a closed conversation, and closing any outer tab
    // reset each cell to that close's neighbour -- the strips kept
    // their own titles while every body, composer and theme became
    // the neighbour's. The document is where a tab stands, so it gets
    // the question beside the strip's hand-built entities.
    const auto open = [&](const std::string& id) {
        return session_is_open(strip, id) ||
               layout_place_of(app.layoutDocument, id).found;
    };
    for (auto& pane : app.panes) {
        if (!pane.requestOpenId.empty() && !open(pane.requestOpenId))
            pane.requestOpenId.clear();
        if (!pane.scrollBottomPending.empty() &&
            !open(pane.scrollBottomPending))
            pane.scrollBottomPending.clear();
        if (!pane.selectedId.empty() && !open(pane.selectedId))
            reset_pane_to(pane, fallbackId);
    }
    if (strip.tabOrder.empty()) {
        app.splitOpen = false;
        app.groupCount = 1;
        app.focusedPane = 0;
        app.view = SmartView::Home;
    }
}

// --- The document and what is drawn ---------------------------------------
//
// `materialize_layout` rebuilds the tab entities and the panes from the live
// window's leaves. `sync_layout_from_ui` takes back the things only the drawn
// side knows as they happen -- a drag's new order, a pin, which pane a click
// focused, where a divider ended up -- and it does it leaf by leaf, so taking
// them back never flattens a column or empties a group. Only a pane count the
// tree cannot account for rebuilds the root, and nothing shipped produces one.

inline std::vector<std::pair<std::string, const Tab*>> ui_tabs(const TabStripComponent& strip) {
    std::vector<std::pair<std::string, const Tab*>> out;
    for (const auto id : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(id);
        if (opt.valid() && opt->has<Tab>()) out.push_back({opt->get<Tab>().sessionId, &opt->get<Tab>()});
    }
    return out;
}

inline void sync_layout_from_ui(const TabStripComponent& strip, AppComponent& app) {
    if (app.layoutDocumentPending) return;
    LayoutDocument& doc = app.layoutDocument;
    normalize_document(doc);
    LayoutWindow* window = doc.live_window();
    if (window == nullptr) return;
    const auto drawn = ui_tabs(strip);
    int groupCount = std::max(app.groupCount, 1);
    for (const auto& [id, tab] : drawn) groupCount = std::max(groupCount, tab->group + 1);
    if (drawn.empty()) groupCount = 1;
    std::vector<std::vector<std::string>> wanted(static_cast<std::size_t>(groupCount));
    for (const auto& [id, tab] : drawn)
        wanted[static_cast<std::size_t>(std::clamp(tab->group, 0, groupCount - 1))].push_back(id);

    auto panes = layout_panes(*window);
    const bool sameShape = panes.size() == wanted.size() &&
                           [&] {
                               for (std::size_t i = 0; i < panes.size(); ++i)
                                   if (panes[i].tabIds != wanted[i]) return false;
                               return true;
                           }();
    if (!sameShape) {
        // Keep every node the tree already has, wherever it sat: a group
        // dragged between strips is the same group, not a new panel.
        std::map<std::string, LayoutNode> held;
        for (const LayoutNode* leaf : layout_leaves(window->root))
            for (const LayoutNode& child : leaf->children) held[layout_tab_id(child)] = child;
        const auto node_for = [&](const std::string& id) {
            const auto it = held.find(id);
            return it != held.end() ? it->second : layout_panel(doc.mint("panel"), id);
        };
        if (panes.size() == wanted.size()) {
            for (std::size_t i = 0; i < panes.size(); ++i) {
                LayoutNode* tabs = layout_find(window->root, panes[i].tabs);
                if (tabs == nullptr) continue;
                const std::string selected = tabs->selected;
                tabs->children.clear();
                for (const std::string& id : wanted[i]) tabs->children.push_back(node_for(id));
                tabs->selected = selected;
            }
        } else {
            std::vector<LayoutNode> strips;
            for (const auto& group : wanted) {
                std::vector<LayoutNode> children;
                for (const std::string& id : group) children.push_back(node_for(id));
                strips.push_back(layout_tabs(doc.mint("tabs"), std::move(children)));
            }
            window->root = strips.size() < 2
                               ? std::move(strips.front())
                               : layout_split(doc.mint("split"),
                                              app.splitAxis == SplitAxis::Vertical
                                                  ? LayoutAxis::Column
                                                  : LayoutAxis::Row,
                                              std::move(strips));
        }
        normalize_document(doc);
        window = doc.live_window();
        panes = layout_panes(*window);
    }
    for (const auto& [id, tab] : drawn) {
        if (is_group_tab(id) || is_unknown_tab(id)) continue;
        LayoutItem& item = doc.items.try_emplace(id, layout_item_for(id)).first->second;
        item.pinned = tab->pinned;
        item.preview = !tab->keptOpen && can_hold_preview_slot(id);
    }
    for (std::size_t i = 0; i < panes.size() && i < app.panes.size(); ++i)
        layout_note_selection(doc, panes[i].tabs, app.panes[i].selectedId,
                              static_cast<int>(i) == app.focusedPane);
    // The cells too, or a click into a Multiplex never reaches the
    // document and the next materialisation has to guess whether the
    // reader is still in there. A strip that went away notes nothing.
    for (std::size_t i = panes.size(); i < app.panes.size(); ++i)
        if (!app.panes[i].layoutTabs.empty())
            layout_note_selection(doc, app.panes[i].layoutTabs,
                                  app.panes[i].selectedId,
                                  static_cast<int>(i) == app.focusedPane);
    if (panes.size() > 1) {
        std::vector<double> shares;
        if (panes.size() == 2) {
            shares = {app.splitRatio, 1.0 - app.splitRatio};
        } else {
            for (float share : normalized_shares(app.paneShares, static_cast<int>(panes.size())))
                shares.push_back(share);
        }
        bool moved = false;
        for (std::size_t i = 0; i < panes.size(); ++i)
            moved = moved || std::abs(panes[i].share - shares[i]) > 1e-6;
        if (moved) layout_adopt_leaf_shares(doc, shares);
    }
}

inline void materialize_layout(TabStripComponent& strip, AppComponent& app, bool refresh,
                               bool showChat) {
    LayoutDocument& doc = app.layoutDocument;
    normalize_document(doc);
    const LayoutWindow* window = doc.live_window();
    if (window == nullptr) return;
    const auto panes = layout_panes(*window);

    std::map<std::string, afterhours::EntityID> held;
    for (const auto id : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(id);
        if (opt.valid() && opt->has<Tab>()) held.try_emplace(opt->get<Tab>().sessionId, id);
    }
    std::vector<afterhours::EntityID> order;
    for (std::size_t i = 0; i < panes.size(); ++i) {
        for (const std::string& id : panes[i].tabIds) {
            afterhours::Entity* entity = nullptr;
            if (const auto it = held.find(id); it != held.end()) {
                auto opt = afterhours::EntityHelper::getEntityForID(it->second);
                if (opt.valid() && opt->has<Tab>()) entity = &opt.asE();
                held.erase(it);
            }
            if (entity == nullptr) {
                entity = &afterhours::EntityHelper::createEntity();
                entity->addComponent<Tab>();
                entity->get<Tab>().sessionId = id;
            }
            Tab& tab = entity->get<Tab>();
            tab.sessionId = id;
            tab.group = static_cast<int>(i);
            if (const LayoutItem* item = doc.item(id)) {
                tab.pinned = item->pinned;
                tab.keptOpen = !item->preview;
            }
            refresh_tab_label(app, tab);
            order.push_back(entity->id);
        }
    }
    for (const auto& [id, entityId] : held) {
        auto opt = afterhours::EntityHelper::getEntityForID(entityId);
        if (opt.valid()) opt.asE().cleanup = true;
    }
    strip.tabOrder = std::move(order);
    app.groupCount = std::max<std::size_t>(panes.size(), 1);
    app.splitOpen = panes.size() > 1;
    app.splitAxis = window->root.kind == LayoutNode::Kind::Split &&
                            window->root.axis == LayoutAxis::Column
                        ? SplitAxis::Vertical
                        : SplitAxis::Horizontal;
    app.paneShares.clear();
    for (const LayoutPane& pane : panes) app.paneShares.push_back(static_cast<float>(pane.share));
    if (panes.size() == 2) app.splitRatio = static_cast<float>(panes.front().share);
    while (app.panes.size() < std::max<std::size_t>(panes.size(), 2)) app.panes.emplace_back();
    for (std::size_t i = 0; i < panes.size(); ++i) {
        Pane& pane = app.panes[i];
        if (panes[i].selected.empty()) reset_pane_to(pane, "");
        else if (pane.selectedId != panes[i].selected)
            retarget_split_pane(pane, panes[i].selected);
        else if (!pane.openSession && pane.requestOpenId.empty() &&
                 pane.transcriptLoadingId.empty())
            retarget_split_pane(pane, panes[i].selected);
        // Only the warm-opened cached thread needs its background refresh; a
        // pane that loaded normally in these frames does not need reloading
        // under the reader.
        else if (refresh && pane.openSession && panes[i].selected == app.restoreActiveId)
            pane.requestOpenId = panes[i].selected;
    }
    // The cells of every selected Multiplex, after the top leaves and in
    // the order shell_layout.h numbers them, plus any strip only the zoom
    // root shows. A cell keeps its pane across materialisations by its
    // strip's node id, so a tab switch elsewhere doesn't reload the mini
    // window -- and neither does zooming into it, which is the same pane
    // standing in a bigger rect.
    std::vector<const LayoutNode*> cells;
    {
        const ShellPaneOrder order =
            shell_pane_order(doc, *window, effective_pane_zoom(app));
        for (std::size_t i = panes.size(); i < order.size(); ++i)
            if (const LayoutNode* node = layout_find(window->root, order[i]))
                cells.push_back(node);
    }
    while (app.panes.size() < panes.size() + cells.size()) app.panes.emplace_back();
    for (std::size_t i = 0; i < panes.size(); ++i) app.panes[i].layoutTabs = panes[i].tabs;
    for (std::size_t k = 0; k < cells.size(); ++k) {
        const std::size_t at = panes.size() + k;
        // Find the pane that drew this cell before, wherever it sat.
        for (std::size_t j = panes.size(); j < app.panes.size(); ++j)
            if (j != at && app.panes[j].layoutTabs == cells[k]->id) {
                std::swap(app.panes[at], app.panes[j]);
                break;
            }
        Pane& pane = app.panes[at];
        pane.layoutTabs = cells[k]->id;
        const LayoutNode* shown = layout_selected_child(*cells[k]);
        const std::string selected = shown != nullptr ? layout_tab_id(*shown) : std::string();
        if (selected.empty() || is_empty_cell(selected)) reset_pane_to(pane, selected);
        else if (pane.selectedId != selected) retarget_split_pane(pane, selected);
        else if (!pane.openSession && pane.requestOpenId.empty() &&
                 pane.transcriptLoadingId.empty())
            retarget_split_pane(pane, selected);
    }
    app.visiblePaneCount = static_cast<int>(panes.size() + cells.size());
    for (std::size_t i = panes.size() + cells.size(); i < app.panes.size(); ++i) {
        release_pane(app.panes[i]);
        app.panes[i].layoutTabs.clear();
    }

    const int previousFocus = app.focusedPane;
    app.focusedPane = static_cast<int>(layout_focused_pane(*window));
    // The document names the focused node, so the pane is the deepest
    // visible strip on the way to it. Keeping the old index whenever it
    // stayed in range couldn't do this: a split puts the keyboard in a
    // cell that didn't exist a frame ago, and a close owes the reader
    // the cell that took the closed one's place. A focused Multiplex
    // itself means its first cell, since the host pane draws no body
    // of its own.
    {
        const std::vector<std::string> path =
            layout_path(window->root, window->info.focused);
        for (int i = 0; i < app.visiblePaneCount; ++i)
            if (std::find(path.begin(), path.end(),
                          app.panes[static_cast<std::size_t>(i)].layoutTabs) !=
                path.end())
                app.focusedPane = i;
        const LayoutNode* focused = layout_find(window->root, window->info.focused);
        if (focused != nullptr && focused->kind == LayoutNode::Kind::Group)
            for (int i = static_cast<int>(panes.size()); i < app.visiblePaneCount; ++i) {
                const std::vector<std::string> cell = layout_path(
                    window->root, app.panes[static_cast<std::size_t>(i)].layoutTabs);
                if (std::find(cell.begin(), cell.end(), focused->id) != cell.end()) {
                    app.focusedPane = i;
                    break;
                }
            }
    }
    if (app.focusedPane != previousFocus) app.paneFocusPending = app.focusedPane;
    if (auto* old = active_tab_entity()) old->removeComponent<ActiveTab>();
    const std::string& shown = panes[layout_focused_pane(*window)].selected;
    for (const auto id : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(id);
        if (opt.valid() && opt->has<Tab>() && opt->get<Tab>().sessionId == shown) {
            opt->addComponentIfMissing<ActiveTab>();
            break;
        }
    }
    if (strip.tabOrder.empty()) app.view = SmartView::Home;
    else if (showChat) app.view = SmartView::Chat;
}

// A frame's cheap check that the drawn panes still are the tree's leaves. It
// only does work when something changed the tree without materialising it.
//
// A selection is exactly that thing, and it is the common one. Showing a
// Multiplex brings its cells on screen and hiding one takes them away, but
// a click, a pin, a sidebar open and a tab chord all reach the document
// through switch_to_tab, which moves a selection and rebuilds nothing. The
// check this replaces counted top-level panes and top-level tabs and
// returned early on a single pane, so it could not see a cell appear or
// vanish at all: the shell went on numbering mini panes the app had never
// made, a click on one set focusedPane past the end of the panes, and
// every composer in between drew from state keyed by a pane that was not
// there. Measured before the fix, clicking a cell of a Multiplex that was
// unselected at restore left focusedPane=7 over two panes.
//
// So the leaves are compared whole -- top strips, then selected cells, in
// the order shell_layout.h numbers them -- along with the tab entities'
// own groups, and a single pane is not a reason to skip it.
inline void repair_groups(TabStripComponent& strip, AppComponent& app) {
    if (app.layoutDocumentPending) return;
    const LayoutWindow* window = app.layoutDocument.live_window();
    if (window == nullptr) return;
    const auto panes = layout_panes(*window);
    const auto leaves =
        shell_pane_order(app.layoutDocument, *window, effective_pane_zoom(app));
    bool same = static_cast<int>(panes.size()) == app.groupCount &&
                app.visiblePaneCount == static_cast<int>(leaves.size()) &&
                leaves.size() <= app.panes.size();
    for (std::size_t i = 0; same && i < leaves.size(); ++i)
        same = app.panes[i].layoutTabs == leaves[i];
    std::size_t tabs = 0;
    for (const LayoutPane& pane : panes) tabs += pane.tabIds.size();
    same = same && tabs == strip.tabOrder.size();
    for (const auto id : strip.tabOrder) {
        if (!same) break;
        auto opt = afterhours::EntityHelper::getEntityForID(id);
        same = opt.valid() && opt->has<Tab>() && opt->get<Tab>().group >= 0 &&
               opt->get<Tab>().group < std::max(1, app.groupCount);
    }
    if (same) {
        // A cell's strip is drawn from the document, so a cell pane
        // showing something else is a body under the wrong title, not
        // a selection the document hasn't caught up with. Outer panes
        // draw their own selection and sync later; cells get repaired
        // from the document here, without a sync that would first
        // write the wrong body back into it. The tab fuzzer found a
        // drag that left one this way.
        for (std::size_t i = panes.size(); i < leaves.size(); ++i) {
            const LayoutNode* tabs = layout_find(window->root, leaves[i]);
            const LayoutNode* shown =
                tabs != nullptr ? layout_selected_child(*tabs) : nullptr;
            const std::string want =
                shown != nullptr ? layout_tab_id(*shown) : std::string();
            if (app.panes[i].selectedId != want) {
                materialize_layout(strip, app, false, false);
                break;
            }
        }
        return;
    }
    sync_layout_from_ui(strip, app);
    materialize_layout(strip, app, false, false);
}

inline std::string tab_id_of(afterhours::EntityID tab) {
    auto opt = afterhours::EntityHelper::getEntityForID(tab);
    return opt.valid() && opt->has<Tab>() ? opt->get<Tab>().sessionId : std::string();
}

inline LayoutDirection direction_for(SplitAxis axis, bool after) {
    if (axis == SplitAxis::Vertical) return after ? LayoutDirection::Down : LayoutDirection::Up;
    return after ? LayoutDirection::Right : LayoutDirection::Left;
}

// Split one panel in half, by tab id. This is the one door the chords,
// the Window menu, the palette, the tab menu, the header buttons and the
// scripted commands all come through, so none of them can cut the
// window while another makes a Multiplex.
inline bool split_panel(TabStripComponent& strip, AppComponent& app,
                        const std::string& id, LayoutDirection direction) {
    sync_layout_from_ui(strip, app);
    if (id.empty() || !layout_split_panel(app.layoutDocument, id, direction))
        return false;
    materialize_layout(strip, app);
    return true;
}

// Split a tab to the side `index` names. The index is the flat model's
// spelling, kept because the menu and the scripted commands speak it;
// what it means now is only a side of the panel itself.
inline bool split_tab(TabStripComponent& strip, AppComponent& app, afterhours::EntityID tab,
                      int index, SplitAxis axis) {
    const std::string id = tab_id_of(tab);
    auto opt = afterhours::EntityHelper::getEntityForID(tab);
    if (id.empty() || !opt.valid()) return false;
    const int from = opt->get<Tab>().group;
    return split_panel(strip, app, id, direction_for(axis, index > from));
}

// A tab dropped on a half of a pane: it takes the new half of the panel
// that pane shows, whether or not it lived there.
inline bool split_tab_beside(TabStripComponent& strip, AppComponent& app, afterhours::EntityID tab,
                             int pane, bool before) {
    sync_layout_from_ui(strip, app);
    const std::string id = tab_id_of(tab);
    if (id.empty() || pane < 0 || pane >= static_cast<int>(app.active_pane_count()) ||
        app.panes[static_cast<std::size_t>(pane)].layoutTabs.empty())
        return false;
    if (!layout_split_pane_with(app.layoutDocument, id,
                                app.panes[static_cast<std::size_t>(pane)].layoutTabs,
                                before ? LayoutDirection::Left : LayoutDirection::Right))
        return false;
    materialize_layout(strip, app);
    return true;
}

// The focused panel, cells included. Clamping the focus to the outer
// panes split the last of those instead, so a chord pressed inside a
// Multiplex cut a pane the reader wasn't even looking at.
inline bool split_focused(TabStripComponent& strip, AppComponent& app, SplitAxis axis) {
    return split_panel(strip, app, app.pane().selectedId, direction_for(axis, true));
}

// Cmd+\, which has to undo what it made. Inside a Multiplex it gives
// the tabs back in reading order; anywhere else it splits the focused
// panel. It no longer merges the window's panes, because splitting a
// panel was never what made those.
inline bool toggle_split(TabStripComponent& strip, AppComponent& app) {
    sync_layout_from_ui(strip, app);
    const std::string group = layout_group_of(app.layoutDocument, app.pane().selectedId);
    if (!group.empty()) {
        const std::string shown = app.pane().selectedId;
        if (!layout_ungroup(app.layoutDocument, group)) return false;
        if (!is_group_tab(shown)) layout_select(app.layoutDocument, shown);
        materialize_layout(strip, app);
        return true;
    }
    return split_focused(strip, app, SplitAxis::Horizontal);
}

inline bool move_pane(TabStripComponent& strip, AppComponent& app, int delta) {
    sync_layout_from_ui(strip, app);
    const auto panes = layout_panes(*app.layoutDocument.live_window());
    if (app.focusedPane < 0 || app.focusedPane >= static_cast<int>(panes.size())) return false;
    // The keyboard stays in the pane that moved, which is the pane the reader
    // was typing into before they moved it.
    const std::string shown = panes[static_cast<std::size_t>(app.focusedPane)].selected;
    if (!layout_move_pane(app.layoutDocument, panes[static_cast<std::size_t>(app.focusedPane)].tabs,
                          delta))
        return false;
    layout_select(app.layoutDocument, shown);
    materialize_layout(strip, app);
    return true;
}

inline bool merge_panes(TabStripComponent& strip, AppComponent& app) {
    sync_layout_from_ui(strip, app);
    if (!layout_merge(app.layoutDocument)) return false;
    materialize_layout(strip, app);
    return true;
}

// Show a thread in the new half of the focused panel. A thread that
// already has a tab moves there, exactly as a drag onto the panel's
// side would move it; returning early for one left every split of an
// open thread a silent no-op.
inline bool open_in_split(TabStripComponent& strip, AppComponent& app, const std::string& id,
                          bool keepFocus) {
    if (strip.tabOrder.empty()) {
        open_session_in_tab(strip, app, id);
        return false;
    }
    sync_layout_from_ui(strip, app);
    const Pane& focused = app.pane();
    const std::string target = focused.selectedId;
    const std::string tabs = focused.layoutTabs;
    if (target == id) return false;
    const bool done =
        layout_place_of(app.layoutDocument, id).found
            ? layout_split_panel_with(app.layoutDocument, id, target,
                                      LayoutDirection::Right, 0.5, keepFocus)
            : layout_open_in_split(app.layoutDocument, id, tabs, LayoutDirection::Right,
                                   keepFocus);
    if (!done) return false;
    materialize_layout(strip, app);
    return true;
}

inline void move_tab_to_group(TabStripComponent& strip, AppComponent& app, afterhours::EntityID tab,
                              int group) {
    sync_layout_from_ui(strip, app);
    const std::string id = tab_id_of(tab);
    const auto panes = layout_panes(*app.layoutDocument.live_window());
    if (id.empty() || group < 0 || group > static_cast<int>(panes.size())) return;
    // One past the end is a pane of its own, which is what the flat model made
    // of it.
    const bool done = group == static_cast<int>(panes.size())
                          ? layout_split_beside(app.layoutDocument, id, panes.back().tabs,
                                                LayoutDirection::Right)
                          : layout_move_to_tabs(app.layoutDocument, id,
                                                panes[static_cast<std::size_t>(group)].tabs);
    if (done) materialize_layout(strip, app);
}

// Reopen the newest closed node where it came from. The entity comes back
// with the materialization, so a group reopens as a group rather than as the
// chats that were in it.
inline bool reopen_closed(TabStripComponent& strip, AppComponent& app) {
    sync_layout_from_ui(strip, app);
    if (!layout_reopen(app.layoutDocument)) return false;
    materialize_layout(strip, app);
    return true;
}

enum class CloseIntent { Aimed, Forced };
enum class CloseOutcome { Closed, Refused, Absent };

// A close the reader asked for just landed. If it took the last tab the
// save would keep, say so: that provenance is the only thing that lets an
// empty document replace tabs on disk, and the save clears it as soon as
// the document holds tabs again.
inline void note_reader_close(AppComponent& app) {
    if (!layout_has_tabs(layout_document_for_save(app.layoutDocument)))
        app.layoutEmptyIsReaders = true;
}

inline bool tab_host_is_key() {
    if (hanabi::ui_clock::headless_run()) return true;
    return hanabi_native_tab_host_is_key() != 0;
}

inline const Tab* active_tab(const TabStripComponent& strip) {
    for (const auto id : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(id);
        if (opt.valid() && opt->has<ActiveTab>() && opt->has<Tab>()) return &opt->get<Tab>();
    }
    return nullptr;
}

inline CloseOutcome request_close(TabStripComponent& strip, AppComponent& app,
                                  const std::string& sessionId, CloseIntent intent) {
    size_t index = strip.tabOrder.size();
    afterhours::OptEntity opt;
    for (size_t i = 0; i < strip.tabOrder.size(); ++i) {
        auto candidate = afterhours::EntityHelper::getEntityForID(strip.tabOrder[i]);
        if (candidate.valid() && candidate->has<Tab>() && candidate->get<Tab>().sessionId == sessionId) {
            index = i;
            opt = candidate;
            break;
        }
    }
    if (index == strip.tabOrder.size()) {
        // A Multiplex cell's tab has no entity, and Cmd+W in a cell -- or
        // zoomed into one -- still has to close the tab the reader is in.
        // It used to fall back to whichever outer tab carried the active
        // marker, so the chord closed a conversation off screen.
        sync_layout_from_ui(strip, app);
        const LayoutItem* item = app.layoutDocument.item(sessionId);
        if (!layout_place_of(app.layoutDocument, sessionId).found) {
            if (std::getenv("HANABI_DUMP"))
                std::fprintf(stderr, "request_close: %s absent (tabs=%zu)\n",
                             sessionId.c_str(), strip.tabOrder.size());
            return CloseOutcome::Absent;
        }
        if (intent == CloseIntent::Aimed &&
            hanabi::tab_keep_flash::store().refuse_close(
                sessionId, item != nullptr && item->pinned,
                hanabi::ui_clock::now_seconds(), hanabi::ui_clock::reduce_motion()))
            return CloseOutcome::Refused;
        hanabi::tab_keep_flash::store().forget(sessionId);
        app.findStates.forget(sessionId);
        if (!layout_close(app.layoutDocument, sessionId)) return CloseOutcome::Absent;
        note_reader_close(app);
        materialize_layout(strip, app);
        return CloseOutcome::Closed;
    }
    const Tab& tab = opt->get<Tab>();
    if (intent == CloseIntent::Aimed &&
        hanabi::tab_keep_flash::store().refuse_close(sessionId, tab.pinned, hanabi::ui_clock::now_seconds(),
                                                     hanabi::ui_clock::reduce_motion())) {
        if (std::getenv("HANABI_DUMP"))
            std::fprintf(stderr, "request_close: %s refused (pinned=%d)\n", sessionId.c_str(),
                         tab.pinned ? 1 : 0);
        return CloseOutcome::Refused;
    }
    if (std::getenv("HANABI_DUMP"))
        std::fprintf(stderr, "request_close: %s closing (active=%d tabs=%zu)\n", sessionId.c_str(),
                     opt->has<ActiveTab>() ? 1 : 0, strip.tabOrder.size());
    hanabi::tab_keep_flash::store().forget(sessionId);
    app.findStates.forget(sessionId);
    // The neighbour a stray pane falls back to: a pane the tree does not
    // hold can still be showing this tab in hand-built state, and it should
    // not keep pointing at a conversation that closed.
    std::string fallback;
    if (strip.tabOrder.size() > 1) {
        const std::size_t at = index + 1 < strip.tabOrder.size() ? index + 1 : index - 1;
        fallback = tab_id_of(strip.tabOrder[at]);
    }
    sync_layout_from_ui(strip, app);
    // The document banks the node and where it came from, picks what the strip
    // shows next, and collapses a pane that emptied. One close rule now, where
    // the flat model had one for a split and another for a single pane.
    if (!layout_close(app.layoutDocument, sessionId)) return CloseOutcome::Absent;
    note_reader_close(app);
    materialize_layout(strip, app);
    reconcile_panes_with_tabs(strip, app, fallback);
    return CloseOutcome::Closed;
}

// A selection only stands while its tabs do, and only in one strip. Closing,
// a drag into another pane or a layout repair can all move the ground under
// it, so the strip asks again rather than trusting ids it collected earlier.
inline void prune_tab_selection(TabStripComponent& strip) {
    int group = -1;
    std::vector<std::string> kept;
    for (const std::string& id : strip.selectedTabIds) {
        for (const auto tabId : strip.tabOrder) {
            auto opt = afterhours::EntityHelper::getEntityForID(tabId);
            if (!opt.valid() || !opt->has<Tab>() || opt->get<Tab>().sessionId != id)
                continue;
            if (group < 0) group = opt->get<Tab>().group;
            if (opt->get<Tab>().group == group &&
                std::find(kept.begin(), kept.end(), id) == kept.end())
                kept.push_back(id);
            break;
        }
    }
    strip.selectedTabIds = std::move(kept);
}

// One modified click in one strip. Shift takes every tab between the anchor
// and the click; Command toggles the click alone. Both go through the
// sidebar's selection rule, so the two lists can't teach different gestures.
// `shown` is the anchor a reader hasn't established yet: the tab in front of
// them is where a first Shift-click plainly starts.
inline void apply_tab_selection(TabStripComponent& strip,
                                const std::vector<std::string>& run,
                                const std::string& clicked, bool extend,
                                const std::string& shown) {
    const auto inRun = [&](const std::string& id) {
        return std::find(run.begin(), run.end(), id) != run.end();
    };
    if (!inRun(clicked)) return;
    if (!std::all_of(strip.selectedTabIds.begin(), strip.selectedTabIds.end(),
                     inRun))
        strip.selectedTabIds.clear();
    std::string anchor = strip.selectionAnchorId;
    if (!inRun(anchor)) anchor = inRun(shown) ? shown : clicked;
    const hanabi::bulk::Selected before(strip.selectedTabIds.begin(),
                                        strip.selectedTabIds.end());
    const hanabi::bulk::Applied next = hanabi::bulk::apply(
        extend ? hanabi::bulk::Gesture::Extend : hanabi::bulk::Gesture::Toggle,
        clicked, before, anchor, extend ? run : std::vector<std::string>{});
    strip.selectedTabIds = hanabi::bulk::actionable(next.selected, run);
    strip.selectionAnchorId = next.anchor;
}

// The reference's bulk closes are a LOOP over one close per eligible tab --
// every tab after `keepId` in strip order for "to the right", every other tab
// for "others" -- skipping pinned tabs, and each close picks its own
// replacement the way a single close does. So these are that loop over the
// document's close, which also means each victim is banked on its own and
// reopening walks them back one at a time. A selected range and Close All
// Tabs are the same loop with different victims, not the whole-window wipe
// `close_all` below performs for a backend switch. Drafts are per-session
// pane state and are not touched by a tab going away.
inline void close_tab_ids(TabStripComponent& strip, AppComponent& app,
                          const std::vector<std::string>& victims, int group,
                          const std::string& fallbackHint = {}) {
    if (victims.empty()) return;
    // Each close re-picks the neighbour of the slot it erased; over a run of
    // closes that walk lands on the first survivor at or after the active
    // tab's place, else the last survivor. Naming it first keeps an
    // intermediate replacement that is itself about to close from deciding.
    std::string landing;
    const auto survivor = [&](std::size_t at) {
        auto candidate = afterhours::EntityHelper::getEntityForID(strip.tabOrder[at]);
        return candidate.valid() && candidate->has<Tab>() &&
                       candidate->get<Tab>().group == group &&
                       std::find(victims.begin(), victims.end(),
                                 candidate->get<Tab>().sessionId) == victims.end()
                   ? candidate->get<Tab>().sessionId
                   : std::string();
    };
    for (std::size_t i = 0; i < strip.tabOrder.size(); ++i) {
        auto opt = afterhours::EntityHelper::getEntityForID(strip.tabOrder[i]);
        if (!opt.valid() || !opt->has<ActiveTab>() || !opt->has<Tab>()) continue;
        if (std::find(victims.begin(), victims.end(), opt->get<Tab>().sessionId) ==
            victims.end())
            break;
        for (std::size_t at = i + 1; at < strip.tabOrder.size() && landing.empty(); ++at)
            landing = survivor(at);
        for (std::size_t at = i; at-- > 0 && landing.empty();) landing = survivor(at);
        break;
    }
    // A stray pane's fallback, kept apart from the landing: closing tabs in
    // a pane the reader isn't in must not take the keyboard there.
    std::string fallback = fallbackHint;
    if (fallback.empty())
        for (std::size_t i = 0; i < strip.tabOrder.size() && fallback.empty(); ++i)
            fallback = survivor(i);

    sync_layout_from_ui(strip, app);
    for (const std::string& id : victims) {
        hanabi::tab_keep_flash::store().forget(id);
        app.findStates.forget(id);
        layout_close(app.layoutDocument, id);
    }
    note_reader_close(app);
    if (!landing.empty()) layout_select(app.layoutDocument, landing);
    materialize_layout(strip, app);
    reconcile_panes_with_tabs(strip, app, fallback);
    prune_tab_selection(strip);
}

inline void close_bulk(TabStripComponent& strip, AppComponent& app,
                       const std::string& keepId, bool rightOnly) {
    std::size_t keepAt = strip.tabOrder.size();
    for (std::size_t i = 0; i < strip.tabOrder.size(); ++i) {
        auto opt = afterhours::EntityHelper::getEntityForID(strip.tabOrder[i]);
        if (opt.valid() && opt->has<Tab>() && opt->get<Tab>().sessionId == keepId) {
            keepAt = i;
            break;
        }
    }
    if (keepAt == strip.tabOrder.size()) return;
    const int keepGroup =
        afterhours::EntityHelper::getEntityForID(strip.tabOrder[keepAt])->get<Tab>().group;
    // Snapshot the ids before closing: the strip shrinks under the loop.
    std::vector<std::string> victims;
    for (std::size_t i = rightOnly ? keepAt + 1 : 0; i < strip.tabOrder.size(); ++i) {
        if (i == keepAt) continue;
        auto opt = afterhours::EntityHelper::getEntityForID(strip.tabOrder[i]);
        if (!opt.valid() || !opt->has<Tab>()) continue;
        if (opt->get<Tab>().pinned) continue;
        if (opt->get<Tab>().group != keepGroup) continue;
        victims.push_back(opt->get<Tab>().sessionId);
    }
    close_tab_ids(strip, app, victims, keepGroup, keepId);
}

inline void close_to_right(TabStripComponent& strip, AppComponent& app,
                           const std::string& keepId) {
    close_bulk(strip, app, keepId, /*rightOnly=*/true);
}

inline void close_others(TabStripComponent& strip, AppComponent& app,
                         const std::string& keepId) {
    close_bulk(strip, app, keepId, /*rightOnly=*/false);
}

// Every tab the menu's strip can close. A kept tab stays, for the same reason
// Close Other Tabs spares one: keeping it open was a promise, and a broader
// verb isn't a quieter way to break it. Each closed tab is banked, so
// Reopen Closed Tab walks the strip back.
inline void close_all_in_strip(TabStripComponent& strip, AppComponent& app,
                               const std::string& tabId) {
    int group = -1;
    for (const auto id : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(id);
        if (opt.valid() && opt->has<Tab>() && opt->get<Tab>().sessionId == tabId)
            group = opt->get<Tab>().group;
    }
    if (group < 0) return;
    std::vector<std::string> victims;
    for (const auto id : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(id);
        if (opt.valid() && opt->has<Tab>() && opt->get<Tab>().group == group &&
            !opt->get<Tab>().pinned)
            victims.push_back(opt->get<Tab>().sessionId);
    }
    strip.clear_tab_selection();
    close_tab_ids(strip, app, victims, group);
}

[[nodiscard]] inline std::size_t closable_in_strip(const TabStripComponent& strip,
                                                   const std::string& tabId) {
    int group = -1;
    for (const auto id : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(id);
        if (opt.valid() && opt->has<Tab>() && opt->get<Tab>().sessionId == tabId)
            group = opt->get<Tab>().group;
    }
    std::size_t n = 0;
    for (const auto id : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(id);
        if (opt.valid() && opt->has<Tab>() && group >= 0 &&
            opt->get<Tab>().group == group && !opt->get<Tab>().pinned)
            ++n;
    }
    return n;
}

// The selected tabs, less any the reader kept open. The selection ends with
// the act either way: leaving the kept remainder selected would invite a
// second press that can do nothing.
inline void close_selected_tabs(TabStripComponent& strip, AppComponent& app) {
    prune_tab_selection(strip);
    int group = -1;
    std::vector<std::string> victims;
    for (const std::string& id : strip.selectedTabIds)
        for (const auto tabId : strip.tabOrder) {
            auto opt = afterhours::EntityHelper::getEntityForID(tabId);
            if (!opt.valid() || !opt->has<Tab>() || opt->get<Tab>().sessionId != id)
                continue;
            group = opt->get<Tab>().group;
            if (!opt->get<Tab>().pinned) victims.push_back(id);
            break;
        }
    strip.clear_tab_selection();
    if (group >= 0) close_tab_ids(strip, app, victims, group);
}

// Another Search or web page beside the original. Search takes the query,
// filters and expansions its tab was holding; a page takes the address its
// view is actually on, through the same same-origin rule Open another uses.
// A reader-chosen name comes across with its copy number, because two tabs
// with exactly one custom name would undo the naming.
inline bool duplicate_panel_tab(TabStripComponent& strip, AppComponent& app,
                                const std::string& tabId) {
    if (!can_duplicate_panel_tab(tabId)) return false;
    sync_layout_from_ui(strip, app);
    std::string fresh;
    int number = 2;
    if (is_web_panel_tab(tabId)) {
        const WebPanelTab tab = resolve_web_panel_tab(app.backendSettings, tabId);
        if (!tab.payload) return false;
        const auto held = app.webMountStates.find(web_mount_key(tabId));
        fresh = fresh_web_tab_id(
            app.layoutDocument,
            web_copy_base(tab, held == app.webMountStates.end()
                                   ? std::string()
                                   : held->second.url));
        if (const auto payload = web_payload_of(fresh)) number = payload->instance;
    } else {
        std::vector<std::string> taken;
        for (const auto& [id, item] : app.layoutDocument.items) taken.push_back(id);
        fresh = fresh_panel_copy_id(tabId, taken);
        number = panel_copy_number(fresh);
    }
    if (fresh.empty()) return false;
    std::string copyName;
    if (const std::string chosen = layout_tab_name(app.layoutDocument, tabId);
        !chosen.empty()) {
        // "Release notes (2)" copied again is (3), never (2) (2).
        std::string stem = chosen;
        if (stem.size() > 4 && stem.back() == ')') {
            const std::size_t open = stem.rfind(" (");
            if (open != std::string::npos &&
                stem.find_first_not_of("0123456789", open + 2) == stem.size() - 1)
                stem.erase(open);
        }
        copyName = stem + " (" + std::to_string(number) + ")";
        if (!clean_tab_name(copyName)) copyName.clear();
    }
    if (!layout_duplicate_tab(app.layoutDocument, tabId, fresh, copyName))
        return false;
    if (surface_of(tabId) == Surface::Search) {
        if (const auto it = app.searchPanels.find(tabId); it != app.searchPanels.end())
            app.searchPanels[fresh] = it->second;
    }
    strip.clear_tab_selection();
    strip.selectionAnchorId = fresh;
    materialize_layout(strip, app);
    app.view = SmartView::Chat;
    return true;
}

// How many tabs "Close Tabs to the Right" would close: the menu disables the
// item when this is zero, so a row that can do nothing is never offered.
[[nodiscard]] inline std::size_t closable_to_right(const TabStripComponent& strip,
                                                   const std::string& keepId) {
    std::size_t keepAt = strip.tabOrder.size();
    for (std::size_t i = 0; i < strip.tabOrder.size(); ++i) {
        auto opt = afterhours::EntityHelper::getEntityForID(strip.tabOrder[i]);
        if (opt.valid() && opt->has<Tab>() && opt->get<Tab>().sessionId == keepId) {
            keepAt = i;
            break;
        }
    }
    std::size_t n = 0;
    int keepGroup = 0;
    if (keepAt < strip.tabOrder.size())
        keepGroup = afterhours::EntityHelper::getEntityForID(strip.tabOrder[keepAt])->get<Tab>().group;
    for (std::size_t i = keepAt + 1; i < strip.tabOrder.size(); ++i) {
        auto opt = afterhours::EntityHelper::getEntityForID(strip.tabOrder[i]);
        if (opt.valid() && opt->has<Tab>() && !opt->get<Tab>().pinned &&
            opt->get<Tab>().group == keepGroup)
            ++n;
    }
    return n;
}

// How many tabs "Close Other Tabs" would close (pinned ones stay).
[[nodiscard]] inline std::size_t closable_others(const TabStripComponent& strip,
                                                 const std::string& keepId) {
    std::size_t n = 0;
    int keepGroup = 0;
    for (auto tabId : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(tabId);
        if (opt.valid() && opt->has<Tab>() && opt->get<Tab>().sessionId == keepId)
            keepGroup = opt->get<Tab>().group;
    }
    for (auto tabId : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(tabId);
        if (!opt.valid() || !opt->has<Tab>()) continue;
        const Tab& t = opt->get<Tab>();
        if (t.sessionId != keepId && !t.pinned && t.group == keepGroup) ++n;
    }
    return n;
}

// The tab menu's Pin, as the reference defines it (TabModel
// setThreadPinned + keepOpen): ONE act that writes the THREAD's pin -- the
// sidebar's starred/PINNED membership, persisted through Settings -- and
// the tab's kept-open flag together, moves the tab to the strip's pinned
// prefix (unpinning puts it right after that prefix), and SELECTS the tab
// when pinning ("a pin says you are keeping this thread"), never when
// unpinning. `app.apply_starred` is the same write the sidebar's star uses,
// so the PINNED shelf, the row's star and the tab agree. Closing a tab does
// not unpin the thread (the reference's iss-xxxx rule): the tab flag dies
// with the tab, the thread pin lives on in Settings.
inline void pin_thread_tab(TabStripComponent& strip, AppComponent& app,
                           afterhours::Entity& tabEntity, bool pinned) {
    if (!tabEntity.has<Tab>()) return;
    Tab& tab = tabEntity.get<Tab>();
    const std::string id = tab.sessionId;
    if (!is_surface_tab(id)) {
        app.apply_starred(id, pinned);
        Settings::get().set_starred(id, pinned);
        app.queue_pin_write(id, pinned);
    }
    sync_layout_from_ui(strip, app);
    set_tab_pinned(tab, pinned);
    layout_set_pinned(app.layoutDocument, id, pinned);
    materialize_layout(strip, app, false, false);
    if (pinned)
        if (auto opt = afterhours::EntityHelper::getEntityForID(tabEntity.id); opt.valid())
            switch_to_tab(app, opt.asE());
}

inline bool set_thread_pinned(AppComponent& app, TabStripComponent* strip,
                              const std::string& id, bool pinned) {
    if (strip != nullptr) {
        for (auto tabId : strip->tabOrder) {
            auto tab = afterhours::EntityHelper::getEntityForID(tabId);
            if (!tab.valid() || !tab->has<Tab>() || tab->get<Tab>().sessionId != id) continue;
            pin_thread_tab(*strip, app, tab.asE(), pinned);
            return true;
        }
    }
    if (!is_surface_tab(id)) {
        app.apply_starred(id, pinned);
        Settings::get().set_starred(id, pinned);
        app.queue_pin_write(id, pinned);
    }
    return false;
}

inline void close_all(TabStripComponent& strip, AppComponent& app) {
    for (auto tabId : strip.tabOrder) {
        auto opt = afterhours::EntityHelper::getEntityForID(tabId);
        if (opt.valid() && opt->has<Tab>()) {
            hanabi::tab_keep_flash::store().forget(opt->get<Tab>().sessionId);
            app.findStates.forget(opt->get<Tab>().sessionId);
        }
    }
    layout_apply(app.layoutDocument, [](LayoutDocument& next) {
        LayoutWindow* window = next.live_window();
        if (window == nullptr) return false;
        window->root = layout_tabs(next.mint("tabs"));
        window->info.focused.clear();
        return true;
    });
    materialize_layout(strip, app);
    for (auto& pane : app.panes) reset_pane_to(pane, "");
}

inline std::string web_base_for(const std::string& configured) {
    std::size_t b = 0, e = configured.size();
    while (b < e && configured[b] == ' ') ++b;
    while (e > b && (configured[e - 1] == ' ' || configured[e - 1] == '/')) --e;
    std::string base = configured.substr(b, e - b);
    std::string lowered = base;
    for (char& c : lowered) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const bool web = lowered.rfind("https://", 0) == 0 || lowered.rfind("http://", 0) == 0;
    if (!web) return {};
    const std::size_t hostAt = base.find("://") + 3;
    if (hostAt >= base.size()) return {};
    return base;
}
inline bool has_web_base(const std::string& configured) {
    return !web_base_for(configured).empty();
}
inline std::string web_url_for(const std::string& configured, const std::string& sessionId) {
    // A provider chat has no page on the backend, and its id shouldn't
    // be pasted into one either.
    if (api::chat_provider::is_id(sessionId)) return {};
    const std::string base = web_base_for(configured);
    if (base.empty()) return {};
    return base + "/" + sessionId;
}
// The web app's own PAGE for an artifact: the session with the artifact
// docked beside its transcript, at the version the row names (the
// reference's ArtifactContent.webAppDockURL -- `?dock=artifact:<id>[:<v>]`,
// the address the web app's own artifact links use). Not the content proxy,
// which serves the bytes as a download. "" when no web base is configured.
inline std::string artifact_web_url_for(const std::string& configured,
                                        const std::string& sessionId,
                                        const std::string& artifactId,
                                        const std::string& version) {
    if (artifactId.empty()) return {};
    const std::string session = web_url_for(configured, sessionId);
    if (session.empty()) return {};
    std::string dock = "artifact:" + artifactId;
    if (!version.empty()) dock += ":" + version;
    return session + "?dock=" + dock;
}
inline std::string deep_link_for(const std::string& sessionId) {
    return std::string(product_branding::kUrlScheme) + "://thread/" + sessionId;
}

}  // namespace ecs::model
