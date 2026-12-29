#pragma once

// Spaces, one Space, Nodes and one conversation's sub-agents, as panes.
//
// Each of these is a reserved tab the layout document already knew how to
// carry; what was missing was anything behind it. They read the cached
// derivation in catalog_board_data.h and make no membership decision of
// their own, which is what keeps a board from disagreeing with the sidebar
// about what exists. Lists that can run to thousands of rows build only the
// rows on screen, with spacers holding the scroller's extent.
//
// Two parts of the reference's Spaces cards aren't here, and the reason is
// the same for both: pin and hide are writes whose wire this client's
// evidence doesn't state. The card shows the pin the Spaces list reported
// rather than offering a toggle that would have to guess a mutation.

#include <algorithm>
#include <cstddef>
#include <future>
#include <string>
#include <variant>
#include <vector>

#include "../util/format.h"
#include "catalog_board_ui.h"
#include "components.h"
#include "../core/surface_tabs.h"
#include "ui_imports.h"

namespace ecs {

namespace board_pane_detail {

using namespace board_ui;

// Open a thread somewhere other than the pane asking, so the board stays
// where it is. Another open pane takes it; alone, it lands in a split
// beside the board rather than over it.
inline void open_elsewhere(AppComponent& app, int from, const std::string& id) {
    for (int i = 0; i < static_cast<int>(app.active_pane_count()); ++i) {
        if (i == from) continue;
        app.requestOpenTab = id;
        app.requestOpenTabPane = i;
        app.requestOpenTabKeep = true;
        app.view = SmartView::Chat;
        return;
    }
    app.focusedPane = from;
    app.requestSplitOpen = id;
    app.view = SmartView::Chat;
}

// A roster row, where the reader said sub-agents go. Beside keeps
// the roster where it is; the main pane takes the child itself.
inline void open_subagent(AppComponent& app, int from, const std::string& id) {
    if (Settings::get().get_subagents_open_in() != "main") {
        open_elsewhere(app, from, id);
        return;
    }
    app.focusedPane = from;
    app.requestOpenTab = id;
    app.requestOpenTabPane = from;
    app.requestOpenTabKeep = true;
    app.view = SmartView::Chat;
}

inline std::string joined(const std::vector<std::string>& parts) {
    std::string out;
    for (const std::string& part : parts) {
        if (part.empty()) continue;
        if (!out.empty()) out += "  \xc2\xb7  ";
        out += part;
    }
    return out;
}

}  // namespace board_pane_detail

inline void render_spaces_pane(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app, float paneW, float paneH) {
    using namespace board_ui;
    namespace B = hanabi::boards;
    auto& boards = catalog_boards(app);
    const std::string detail =
        app.spacesLoaded
            ? std::to_string(boards.spaces.size()) +
                  (boards.spaces.size() == 1 ? " Space" : " Spaces")
            : "";
    Entity& wrap = pane(ctx, parent, 86, paneW, paneH, "Spaces", detail,
                        "spaces_pane");
    if (!app.spacesLoaded) {
        note(ctx, wrap, 2,
             app.spacesError.empty() ? "Loading your Spaces\xe2\x80\xa6"
                                     : "Couldn\xe2\x80\x99t load your Spaces.",
             paneW, "spaces_unanswered");
        return;
    }
    if (boards.spaces.empty()) {
        empty_state(ctx, wrap, 2, paneW, paneH - kHeaderH, "folder_grid",
                    "No Spaces yet",
                    "Spaces group related conversations and the people working "
                    "on them. When you join or create one, it will appear here.",
                    "spaces_empty");
        return;
    }
    const float bodyW = std::max(40.0f, paneW - 2.0f * kPad);
    const float bodyH = paneH - kHeaderH - 12.0f;
    Entity& scroll = scroller(ctx, wrap, 2, bodyW, bodyH, "spaces_scroll",
                              &boards.spacesScroll, 1);
    // Cards, not rows: a Space is a place with a name, a size and a role, and
    // the list caps at a hundred, so the grid is bounded before it starts.
    const int cols = std::clamp(static_cast<int>(bodyW / 264.0f), 1, 4);
    const float gap = 12.0f;
    const float cardW =
        (bodyW - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    constexpr float kCardH = 104.0f;
    int slot = 1;
    for (std::size_t at = 0; at < boards.spaces.size();
         at += static_cast<std::size_t>(cols)) {
        auto strip = div(ctx, mk(scroll, slot++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(bodyW), pixels(kCardH + gap)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("spaces_row"));
        for (int col = 0; col < cols; ++col) {
            const std::size_t i = at + static_cast<std::size_t>(col);
            if (i >= boards.spaces.size()) break;
            const B::SpaceCard& card = boards.spaces[i];
            const api::spaces::Space& s = *card.space;
            const std::string dbg = "space_card_" + s.id;
            auto box = div(ctx, mk(strip.ent(), col + 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(cardW), pixels(kCardH)})
                    .with_margin(Margin{.right = pixels(col + 1 == cols ? 0.0f : gap)})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_padding(Padding{.top = pixels(10), .left = pixels(12),
                                          .bottom = pixels(10), .right = pixels(12)})
                    .with_custom_background(theme::surface())
                    .with_border(theme::hairline_on(theme::surface()),
                                 pixels(theme::stroke::kHairline))
                    .with_corner_radius(theme::radius::kCard)
                    .with_debug_name(dbg));
            auto titleRow = div(ctx, mk(box.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(cardW - 24.0f), pixels(28)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_debug_name(dbg + "_head"));
            if (s.pinned)
                div(ctx, mk(titleRow.ent(), 1),
                    ComponentConfig{}

                        .with_size(ComponentSize{pixels(18), pixels(18)})
                        .with_transparent_bg()
                        .with_on_draw_fg([](RectangleType r) {
                            hanabi::icons::draw_at(
                                "pin", r.x + r.width * 0.5f,
                                r.y + r.height * 0.5f, 12.0f,
                                theme::text_secondary());
                        })
                        .with_debug_name(dbg + "_pinned"));
            auto open = button(ctx, mk(titleRow.ent(), 2),
                ComponentConfig{}
                    .with_label(s.name.empty() ? "Space" : s.name)
                    .with_size(ComponentSize{
                        pixels(cardW - 24.0f - (s.pinned ? 18.0f : 0.0f)),
                        pixels(28)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::surface()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::HEADING)
                    .with_font_weight(theme::type::EMPHASIS)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_debug_name(dbg + "_open"));
            hanabi::a11y::set_name(open.ent(), s.name);
            if (open) {
                app.requestOpenTab = model::surface_tab_id(model::Surface::Space, s.id);
                app.requestOpenTabKeep = true;
                app.view = SmartView::Chat;
            }
            label(ctx, box.ent(), 2,
                  board_pane_detail::joined({B::chat_count(card.chats.size()),
                                             B::space_role(s),
                                             B::space_visibility(s)}),
                  cardW - 24.0f, 20.0f, theme::text_faint(),
                  theme::type::CHROME_BODY, dbg + "_detail");
            auto actions = div(ctx, mk(box.ent(), 3),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(cardW - 24.0f), pixels(36)})
                    .with_margin(Margin{.top = pixels(6)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_debug_name(dbg + "_actions"));
            if (text_button(ctx, actions.ent(), 1, "Settings\xe2\x80\xa6", 96.0f,
                            dbg + "_settings"))
                app.open_space_settings(s.id);
        }
    }
}

inline void render_space_pane(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app, const std::string& tabId,
                              float paneW, float paneH) {
    using namespace board_ui;
    namespace B = hanabi::boards;
    const auto ref = model::surface_ref_of(tabId);
    const std::string id = ref ? ref->payload : "";
    auto& boards = catalog_boards(app);
    const B::SpaceCard* card = nullptr;
    for (const auto& c : boards.spaces)
        if (c.space->id == id) card = &c;
    if (card == nullptr) {
        Entity& wrap = pane(ctx, parent, 87, paneW, paneH, "Space", "", "space_pane");
        note(ctx, wrap, 2,
             !app.spacesLoaded
                 ? (app.spacesError.empty() ? "Loading your Spaces\xe2\x80\xa6"
                                            : "Couldn\xe2\x80\x99t load your Spaces.")
                 : "This Space is no longer in your list.",
             paneW, "space_missing");
        return;
    }
    const api::spaces::Space& s = *card->space;
    Entity& wrap = pane(
        ctx, parent, 87, paneW, paneH, s.name.empty() ? "Space" : s.name,
        board_pane_detail::joined({B::space_visibility(s),
                                   B::chat_count(card->chats.size()),
                                   B::space_role(s)}),
        "space_pane");
    auto tools = div(ctx, mk(wrap, 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(40)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(kPad), .right = pixels(kPad)})
            .with_transparent_bg()
            .with_debug_name("space_tools"));
    // Back to the grid, which kept its scroll place, so the reader lands
    // where they left it rather than at the top of a hundred cards.
    if (text_button(ctx, tools.ent(), 1, "All Spaces", 104.0f, "space_back")) {
        app.requestOpenTab = model::surface_tab_id(model::Surface::Spaces);
        app.requestOpenTabKeep = true;
    }
    div(ctx, mk(tools.ent(), 7),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(8), pixels(1)})
            .with_transparent_bg()
            .with_debug_name("space_tools_gap"));
    if (text_button(ctx, tools.ent(), 2, "Settings\xe2\x80\xa6", 96.0f,
                    "space_settings_open"))
        app.open_space_settings(s.id);
    if (card->chats.empty()) {
        // Only an answered list says this, and reaching here means it answered.
        empty_state(ctx, wrap, 3, paneW, paneH - kHeaderH - 40.0f,
                    "folder_grid", "No chats in this Space",
                    "File a conversation into this Space from its right-click "
                    "menu, and everyone here will find it in this list.",
                    "space_empty");
        return;
    }
    const float bodyW = std::max(40.0f, paneW - 2.0f * kPad);
    const float bodyH = paneH - kHeaderH - 40.0f - 12.0f;
    Entity& scroll = scroller(ctx, wrap, 3, bodyW, bodyH, "space_scroll",
                              &boards.spaceScroll, memory_key(id));
    const Window w = window_for(scroll, card->chats.size(), kRowH, bodyH);
    spacer(ctx, scroll, 1, w.first, kRowH, "space_spacer_above");
    for (std::size_t i = w.first; i < w.last; ++i) {
        const api::SessionSummary& chat = *card->chats[i];
        if (thread_row(ctx, scroll, 100 + static_cast<int>(i - w.first), chat,
                       boards.options, bodyW, "space_chat_" + chat.id)) {
            app.requestOpenTab = chat.id;
            app.view = SmartView::Chat;
        }
    }
    spacer(ctx, scroll, 2, card->chats.size() - w.last, kRowH,
           "space_spacer_below");
}

inline void render_nodes_pane(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app, int paneIndex, float paneW,
                              float paneH) {
    using namespace board_ui;
    namespace B = hanabi::boards;
    // A restored tab may be the first thing that ever asked for the roster.
    if (!app.nodeRosterLoaded && !app.nodeRosterFuture.valid() && app.client) {
        std::shared_ptr<api::Client> c = app.client;
        app.nodeRosterFuture =
            std::async(std::launch::async, [c] { return c->list_nodes(); });
    }
    auto& boards = catalog_boards(app, true);
    Entity& wrap = pane(ctx, parent, 88, paneW, paneH, "Nodes",
                        boards.nodes.empty()
                            ? ""
                            : std::to_string(boards.nodes.size()) +
                                  (boards.nodes.size() == 1 ? " node" : " nodes"),
                        "nodes_pane");
    auto tools = div(ctx, mk(wrap, 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(40)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(kPad), .right = pixels(kPad)})
            .with_transparent_bg()
            .with_debug_name("nodes_tools"));
    const bool reading = app.nodeRosterFuture.valid();
    const std::string read =
        reading ? "Reading the roster\xe2\x80\xa6"
        : !app.nodeRosterError.empty()
            ? "The roster didn\xe2\x80\x99t answer."
            : app.nodeRosterReadAt > 0
                  ? "Read at " + fmtutil::clock_time_12(app.nodeRosterReadAt)
                  : "";
    label(ctx, tools.ent(), 1, read, std::max(12.0f, paneW - 2.0f * kPad - 104.0f),
          18.0f, theme::text_faint(), theme::type::CHROME_BODY, "nodes_read_at");
    if (text_button(ctx, tools.ent(), 2, "Refresh", 96.0f, "nodes_refresh",
                    false, !reading && app.client != nullptr)) {
        std::shared_ptr<api::Client> c = app.client;
        app.nodeRosterFuture =
            std::async(std::launch::async, [c] { return c->list_nodes(); });
    }
    if (boards.nodes.empty()) {
        if (reading)
            note(ctx, wrap, 3, "Looking for your nodes\xe2\x80\xa6", paneW,
                 "nodes_empty");
        else
            empty_state(ctx, wrap, 3, paneW, paneH - kHeaderH - 40.0f, "node",
                        "No nodes to show",
                        "No machine is announcing itself, and no thread in the "
                        "catalog holds one. Refresh after a node comes online.",
                        "nodes_empty");
        return;
    }

    // One flat list of fixed-pitch rows: a section, a node with its first
    // holder level with the name, then the rest of its holders.
    struct Item {
        const B::NodeRow* node = nullptr;
        const api::SessionSummary* holder = nullptr;  // a holder past the first
        std::string section;
    };
    std::vector<Item> items;
    std::string sectionWas;
    for (const B::NodeRow& n : boards.nodes) {
        const std::string title = B::node_section_title(n.section);
        if (title != sectionWas) {
            sectionWas = title;
            items.push_back({nullptr, nullptr, title});
        }
        items.push_back({&n, nullptr, {}});
        for (std::size_t i = 1; i < n.holders.size(); ++i)
            items.push_back({&n, n.holders[i], {}});
    }
    constexpr float kFootH = 36.0f;
    const float bodyW = std::max(40.0f, paneW - 2.0f * kPad);
    const float bodyH = paneH - kHeaderH - 40.0f - kFootH;
    Entity& scroll = scroller(ctx, wrap, 3, bodyW, bodyH, "nodes_scroll",
                              &boards.nodesScroll, 1);
    const Window w = window_for(scroll, items.size(), kRowH, bodyH);
    spacer(ctx, scroll, 1, w.first, kRowH, "nodes_spacer_above");
    const float leftW = bodyW < 300.0f ? bodyW : std::min(320.0f, std::max(140.0f, bodyW * 0.44f));
    for (std::size_t i = w.first; i < w.last; ++i) {
        const Item& item = items[i];
        const int slot = 100 + static_cast<int>(i - w.first);
        if (!item.section.empty()) {
            section(ctx, scroll, slot, item.section, bodyW,
                    "nodes_section_" + item.section);
            continue;
        }
        if (item.holder != nullptr) {
            if (thread_row(ctx, scroll, slot, *item.holder, boards.options, bodyW,
                           "nodes_holder_" + item.holder->id, leftW - 8.0f))
                board_pane_detail::open_elsewhere(app, paneIndex, item.holder->id);
            continue;
        }
        const B::NodeRow& n = *item.node;
        auto row = div(ctx, mk(scroll, slot),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(bodyW), pixels(kRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_debug_name("nodes_node_" + n.id));
        auto name = div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(leftW), pixels(kRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(8), .right = pixels(8)})
                .with_transparent_bg()
                .with_debug_name("nodes_node_name_" + n.id));
        div(ctx, mk(name.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(18), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([](RectangleType r) {
                    hanabi::icons::draw_at("node", r.x + r.width * 0.5f,
                                           r.y + r.height * 0.5f, 12.0f,
                                           theme::text_secondary());
                })
                .with_debug_name("nodes_node_icon"));
        const std::string facts =
            n.node == nullptr
                ? ""
                : board_pane_detail::joined({n.node->os, n.node->host_class});
        label(ctx, name.ent(), 2,
              facts.empty() ? n.id : n.id + "  \xc2\xb7  " + facts,
              leftW - 34.0f, 18.0f, theme::text_primary(),
              theme::type::CHROME_BODY, "nodes_node_words_" + n.id,
              TextAlignment::Left, true);
        if (bodyW < 300.0f) {
            // The node itself is the row at this width; holders return
            // when there's room to name one whole.
        } else if (n.holders.empty()) {
            label(ctx, row.ent(), 2, "No thread holds it", bodyW - leftW, 16.0f,
                  theme::text_faint(), theme::type::CAPTION,
                  "nodes_unheld_" + n.id);
        } else if (thread_row(ctx, row.ent(), 2, *n.holders.front(),
                              boards.options, bodyW - leftW,
                              "nodes_holder_" + n.holders.front()->id)) {
            board_pane_detail::open_elsewhere(app, paneIndex,
                                              n.holders.front()->id);
        }
    }
    spacer(ctx, scroll, 2, items.size() - w.last, kRowH, "nodes_spacer_below");
    auto foot = div(ctx, mk(wrap, 4),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(kFootH)})
            .with_padding(Padding{.left = pixels(kPad), .right = pixels(kPad),
                                  .top = pixels(8)})
            .with_transparent_bg()
            .with_debug_name("nodes_foot"));
    label(ctx, foot.ent(), 1,
          "Threads come from the conversation catalog this Mac has read. A node "
          "held only by a thread outside that catalog isn\xe2\x80\x99t shown here.",
          paneW - 2.0f * kPad, 28.0f, theme::text_faint(), theme::type::CAPTION,
          "nodes_scope");
}

inline void render_roster_pane(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app, const std::string& tabId,
                               int paneIndex, float paneW, float paneH) {
    using namespace board_ui;
    namespace B = hanabi::boards;
    const auto ref = model::surface_ref_of(tabId);
    const std::string id = ref ? ref->payload : "";
    auto& state = board_roster(app, id);
    auto& boards = app.boards;
    const api::SessionSummary* owner = app.find_summary(id);
    // A tab restored before its parent re-attached still has the catalog's
    // half, so the title comes from there and the roster draws either way.
    Entity& wrap = pane(
        ctx, parent, 89, paneW, paneH, "Sub-agents",
        owner != nullptr ? owner->title : std::string(), "roster_pane");
    if (state.roster.total() == 0) {
        if (app.subagentListState == LoadState::Loaded ||
            app.subagentListState == LoadState::Idle)
            empty_state(ctx, wrap, 2, paneW, paneH - kHeaderH, "layers",
                        "No sub-agents yet",
                        "This conversation hasn't spawned any lanes. When it "
                        "does, their status and transcripts will collect here.",
                        "roster_empty");
        else
            note(ctx, wrap, 2,
                 app.subagentListState == LoadState::Loading
                     ? "Loading sub-agents\xe2\x80\xa6"
                     : "Couldn\xe2\x80\x99t load the sub-agent catalog.",
                 paneW, "roster_empty");
        return;
    }
    struct Item {
        const B::RosterEntry* entry = nullptr;
        std::string section;
        bool toggle = false;
        bool working = false;
    };
    std::vector<Item> items;
    const auto add = [&](const char* title, const std::vector<B::RosterEntry>& group,
                         bool shown, bool toggle, bool working = false) {
        if (group.empty()) return;
        items.push_back({nullptr,
                         std::string(title) + " (" + std::to_string(group.size()) + ")",
                         toggle, working});
        if (!shown) return;
        for (const B::RosterEntry& e : group)
            items.push_back({&e, {}, false, working});
    };
    // Failed never collapses. Finished starts collapsed behind its count,
    // because a thousand settled holders are exactly what hid the lanes.
    add("Failed", state.roster.failed, true, false);
    add("Working", state.roster.working, true, false, true);
    add("Finished", state.roster.finished, state.finishedOpen, true);

    const float bodyW = std::max(40.0f, paneW - 2.0f * kPad);
    // What kind of children these rows are, said once where the rows
    // start. Every row here is a delegated catalog session -- its own
    // transcript, composer and asks -- because the read-only hosted
    // kind reaches this client only as event names with no recorded
    // fields. Drawing a hosted row would mean inventing its identity,
    // title and state, so the pane says which half it holds instead.
    constexpr float kScopeH = 36.0f;
    auto scope = div(ctx, mk(wrap, 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(kScopeH)})
            .with_padding(Padding{.left = pixels(kPad), .right = pixels(kPad)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("roster_scope_row"));
    div(ctx, mk(scope.ent(), 1),
        ComponentConfig{}
            .with_label("Delegated children, each with its own composer. "
                        "Read-only hosted agents aren\xe2\x80\x99t listed here.")
            .with_size(ComponentSize{pixels(bodyW), pixels(kScopeH)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_faint())
            .with_font_size(theme::type::CAPTION)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Wrap)
            .with_roundness(0.0f)
            .with_debug_name("roster_scope"));
    const float bodyH = paneH - kHeaderH - kScopeH - 12.0f;
    Entity& scroll = scroller(ctx, wrap, 3, bodyW, bodyH, "roster_scroll",
                              &boards.rosterScroll, memory_key(id));
    const Window w = window_for(scroll, items.size(), kRowH, bodyH);
    spacer(ctx, scroll, 1, w.first, kRowH, "roster_spacer_above");
    for (std::size_t i = w.first; i < w.last; ++i) {
        const Item& item = items[i];
        const int slot = 100 + static_cast<int>(i - w.first);
        if (!item.section.empty()) {
            if (!item.toggle) {
                section(ctx, scroll, slot, item.section, bodyW,
                        "roster_section_" + item.section);
                continue;
            }
            auto head = button(ctx, mk(scroll, slot),
                ComponentConfig{}
                    .with_label(std::string(state.finishedOpen ? "Hide " : "Show ") +
                                item.section)
                    .with_size(ComponentSize{pixels(bodyW), pixels(kRowH)})
                    .with_custom_background(theme::over_opacity(
                        theme::roles().tab_ink, theme::panel_bg(), 0.05))
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_font_weight(theme::type::EMPHASIS)
                    .with_alignment(TextAlignment::Left)
                    // section()'s own 8pt child padding plus the label
                    // inset its label then takes, so the toggle lines up
                    // with the headings above it.
                    .with_text_inset(8.0f + afterhours::ui::kTextInset,
                                     afterhours::ui::kTextInset)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.0f)
                    .with_debug_name("roster_finished_toggle"));
            if (head) state.finishedOpen = !state.finishedOpen;
            continue;
        }
        const B::RosterEntry& e = *item.entry;
        const float indent =
            static_cast<float>(std::min(e.depth - 1, 4)) * 16.0f;
        // Per-child halt, through the verb that already exists. The
        // transport attaches to the child itself, reads `halt_v1` off
        // that hello and waits for the durable echo, so the roster
        // doesn't need the child open to offer it -- and a child this
        // connection may not halt answers with that refusal rather
        // than a button that guessed. There is no delete beside it:
        // the delete acknowledgement isn't contracted, and a guess
        // there destroys local state for a live thread.
        const api::Client* childOwner = app.client_for(e.row->id);
        const bool mayHalt = item.working && childOwner != nullptr &&
                             childOwner->supports_halt() && bodyW >= 240.0f;
        if (!mayHalt) {
            if (thread_row(ctx, scroll, slot, *e.row, boards.options, bodyW,
                           "roster_row_" + e.row->id, indent))
                board_pane_detail::open_subagent(app, paneIndex, e.row->id);
            continue;
        }
        constexpr float kHaltW = 72.0f;
        auto line = div(ctx, mk(scroll, slot),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(bodyW), pixels(kRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("roster_line_" + e.row->id));
        if (thread_row(ctx, line.ent(), 1, *e.row, boards.options,
                       bodyW - kHaltW - 8.0f, "roster_row_" + e.row->id, indent))
            board_pane_detail::open_subagent(app, paneIndex, e.row->id);
        if (text_button(ctx, line.ent(), 2, "Halt", kHaltW,
                        "roster_halt_" + e.row->id, false,
                        !app.halt_in_flight_for(e.row->id)))
            app.request_halt(e.row->id, hanabi::halt::Intent::Halt, paneIndex);
    }
    spacer(ctx, scroll, 2, items.size() - w.last, kRowH, "roster_spacer_below");
}

}  // namespace ecs
