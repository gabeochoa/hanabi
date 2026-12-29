// The recursive layout document: tree operations, the codec, the migration
// from the flat model, and the geometry a renderer and a drag share.
//
// This is the core evidence for the container, because most of what it can
// hold -- a column inside a row, a group as a tab, a second window, a kind
// this build has never heard of -- has nowhere to be drawn yet. What has to
// hold now is that it saves, restores, splits, merges and drags right.

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../../src/core/layout_geometry.h"
#include "../../src/core/layout_json.h"
#include "../../src/ecs/shell_layout.h"

static int failures = 0;
#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);        \
            ++failures;                                                        \
        }                                                                      \
    } while (0)
#define CHECK_EQ(got, want)                                                    \
    do {                                                                       \
        const auto gotValue = (got);                                           \
        if (!(gotValue == (want))) {                                           \
            std::printf("FAIL %s:%d %s is '%s', want '%s'\n", __FILE__,       \
                        __LINE__, #got, std::string(gotValue).c_str(),         \
                        std::string(want).c_str());                            \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

namespace M = ecs::model;
using M::LayoutDirection;

static std::string panes(const M::LayoutDocument& doc) {
    std::string out;
    for (const M::LayoutPane& pane : M::layout_panes(*doc.live_window())) {
        if (!out.empty()) out += "|";
        for (std::size_t i = 0; i < pane.tabIds.size(); ++i) out += (i ? "," : "") + pane.tabIds[i];
    }
    return out;
}
static std::string shown(const M::LayoutDocument& doc) {
    std::string out;
    for (const M::LayoutPane& pane : M::layout_panes(*doc.live_window()))
        out += (out.empty() ? "" : ",") + pane.selected;
    return out;
}
static std::string tabs_at(const M::LayoutDocument& doc, std::size_t i) {
    return M::layout_panes(*doc.live_window())[i].tabs;
}
static bool near(double a, double b) { return std::abs(a - b) < 1e-9; }


static std::string shape(const M::LayoutNode& node) {
    const auto joined = [&](const char* name) {
        std::string out = std::string(name) + "(";
        for (std::size_t i = 0; i < node.children.size(); ++i)
            out += (i ? "," : "") + shape(node.children[i]);
        return out + ")";
    };
    switch (node.kind) {
        case M::LayoutNode::Kind::Panel:
            return M::is_empty_cell(node.item) ? "empty" : node.item;
        case M::LayoutNode::Kind::Tabs: return joined("tabs");
        case M::LayoutNode::Kind::Split:
            return joined(node.axis == M::LayoutAxis::Row ? "row" : "column");
        case M::LayoutNode::Kind::Group: return joined("group");
        case M::LayoutNode::Kind::Unknown: return "unknown";
    }
    return "?";
}
static std::string shape(const M::LayoutDocument& doc) {
    return shape(doc.live_window()->root);
}
static std::string focused_tab(const M::LayoutDocument& doc) {
    const M::LayoutNode* node =
        M::layout_find(doc.live_window()->root, doc.live_window()->info.focused);
    if (node == nullptr) return {};
    if (node->kind == M::LayoutNode::Kind::Panel && M::is_empty_cell(node->item))
        return "empty";
    return M::layout_tab_id(*node);
}

static M::LayoutDocument chats(std::vector<std::string> ids) {
    M::LayoutDocument doc = M::empty_layout_document();
    for (const std::string& id : ids) M::layout_open(doc, id);
    if (!ids.empty()) M::layout_select(doc, ids.front());
    return doc;
}

static void test_one_preview_for_the_whole_document() {
    M::LayoutDocument doc = chats({"a", "b"});
    M::LayoutOpen preview;
    preview.preview = true;
    CHECK(M::layout_open(doc, "p1", preview));
    CHECK_EQ(panes(doc), "a,b,p1");
    CHECK(M::layout_split(doc, "b", LayoutDirection::Right));
    // The next plain open takes the preview's place where it sits, in the
    // other pane, rather than adding a tab to the focused one.
    CHECK(M::layout_open(doc, "p2", preview));
    CHECK_EQ(panes(doc), "a,p2|b");
    CHECK(M::layout_focused_pane(*doc.live_window()) == 0);
    // The second look keeps it.
    CHECK(M::layout_open(doc, "p2"));
    CHECK(!doc.item("p2")->preview);
    // A surface and a background open never spend the slot.
    M::LayoutOpen surface = preview;
    CHECK(M::layout_open(doc, M::surface_tab_id(M::Surface::Nodes), surface));
    CHECK(!doc.item(M::surface_tab_id(M::Surface::Nodes))->preview);
    M::LayoutOpen behind = preview;
    behind.background = true;
    const std::string before = shown(doc);
    CHECK(M::layout_open(doc, "z", behind));
    CHECK(!doc.item("z")->preview);
    CHECK_EQ(shown(doc), before);
    // A preview is not somewhere the reader asked to come back to.
    CHECK(M::layout_open(doc, "p3", preview));
    CHECK(M::layout_document_for_save(doc).items.count("p3") == 0);
}

static void test_a_provider_chat_always_gets_its_own_panel() {
    // A provider chat is never a glance. Opening one while a backend
    // thread holds the preview slot has to add a panel beside that
    // thread, and opening a second provider chat can't take the first
    // one's panel either -- the reader clicked a different conversation,
    // not a replacement for the one they were reading.
    M::LayoutDocument doc = chats({"a"});
    M::LayoutOpen preview;
    preview.preview = true;
    CHECK(M::layout_open(doc, "p1", preview));
    CHECK_EQ(panes(doc), "a,p1");
    CHECK(M::layout_open(doc, "cp4_muse_c1", preview));
    CHECK_EQ(panes(doc), "a,p1,cp4_muse_c1");
    CHECK(doc.item("p1") != nullptr && doc.item("p1")->preview);
    CHECK(doc.item("cp4_muse_c1") != nullptr &&
          !doc.item("cp4_muse_c1")->preview);
    CHECK(M::layout_open(doc, "cp4_muse_c2", preview));
    CHECK_EQ(panes(doc), "a,p1,cp4_muse_c1,cp4_muse_c2");
    CHECK(doc.item("cp4_muse_c2") != nullptr &&
          !doc.item("cp4_muse_c2")->preview);
    // Asking for one that's already open shows its own panel again. It
    // doesn't duplicate the chat, and it doesn't spend the preview slot
    // the backend thread is still holding.
    CHECK(M::layout_open(doc, "cp4_muse_c1", preview));
    CHECK_EQ(panes(doc), "a,p1,cp4_muse_c1,cp4_muse_c2");
    CHECK_EQ(shown(doc), "cp4_muse_c1");
    CHECK(doc.item("p1") != nullptr && doc.item("p1")->preview);
    // Backend glances keep their old bargain between themselves: the
    // next one takes p1's slot and leaves both provider chats alone.
    CHECK(M::layout_open(doc, "p2", preview));
    CHECK_EQ(panes(doc), "a,p2,cp4_muse_c1,cp4_muse_c2");
    // A document an older build wrote could name a provider chat as the
    // preview. Normalizing keeps that chat, so the next glance has no
    // claim on its panel.
    doc.items["p2"].preview = false;
    doc.items["cp4_muse_c1"].preview = true;
    M::normalize_document(doc);
    CHECK(doc.item("cp4_muse_c1") != nullptr &&
          !doc.item("cp4_muse_c1")->preview);
    CHECK(M::layout_open(doc, "p3", preview));
    CHECK_EQ(panes(doc), "a,p2,cp4_muse_c1,cp4_muse_c2,p3");
}

static void test_splits_nest_in_either_axis() {
    M::LayoutDocument doc = chats({"a", "b", "c", "d"});
    CHECK(M::layout_split(doc, "b", LayoutDirection::Right));
    CHECK_EQ(panes(doc), "a,c,d|b");
    CHECK(M::layout_split(doc, "c", LayoutDirection::Down));
    CHECK_EQ(panes(doc), "a,d|c|b");
    const M::LayoutNode& root = doc.live_window()->root;
    CHECK(root.kind == M::LayoutNode::Kind::Split && root.axis == M::LayoutAxis::Row);
    CHECK(root.children.front().kind == M::LayoutNode::Kind::Split);
    CHECK(root.children.front().axis == M::LayoutAxis::Column);
    CHECK(M::layout_depth(root) == 2);
    // Same axis again is not a nesting anyone could see, so it flattens and
    // the fractions come across.
    CHECK(M::layout_split(doc, "d", LayoutDirection::Right));
    CHECK_EQ(panes(doc), "a|d|c|b");
    double total = 0.0;
    for (double share : M::layout_leaf_shares(doc.live_window()->root)) total += share;
    CHECK(near(total, 1.0));
    // A lone tab has nowhere to split to, and a refusal changes nothing.
    const std::string held = panes(doc);
    CHECK(!M::layout_split(doc, "b", LayoutDirection::Right));
    CHECK_EQ(panes(doc), held);
    CHECK(M::layout_merge(doc));
    CHECK_EQ(panes(doc), "a,d,c,b");
    CHECK(!M::layout_merge(doc));
}

static void test_a_refused_operation_keeps_the_old_document() {
    M::LayoutDocument doc = chats({"a", "b", "c"});
    doc.settings.maxDepth = 1;
    CHECK(M::layout_split(doc, "b", LayoutDirection::Right));
    const auto before = M::layout_document_json(doc);
    CHECK(!M::layout_split(doc, "c", LayoutDirection::Down));
    CHECK(M::layout_document_json(doc) == before);
    CHECK(!M::layout_close(doc, "missing"));
    CHECK(!M::layout_move_to_tabs(doc, "a", "missing"));
    CHECK(M::layout_document_json(doc) == before);
}

static void test_closing_returns_you_and_banks_the_node() {
    M::LayoutDocument doc = chats({"a", "b", "c", "d"});
    CHECK(M::layout_select(doc, "a"));
    CHECK(M::layout_select(doc, "c"));
    CHECK(M::layout_close(doc, "c"));
    CHECK_EQ(shown(doc), "a");  // the one you came from
    CHECK(doc.closed.size() == 1);
    CHECK(doc.closed.front().origin.index == 2);
    CHECK(M::layout_reopen(doc));
    CHECK_EQ(panes(doc), "a,b,c,d");
    CHECK_EQ(shown(doc), "c");
    // Unshown close leaves the selection alone.
    CHECK(M::layout_close(doc, "a"));
    CHECK_EQ(shown(doc), "c");
    // The stack is capped, oldest first out.
    for (int i = 0; i < 60; ++i) {
        const std::string id = "x" + std::to_string(i);
        M::layout_open(doc, id);
        M::layout_close(doc, id);
    }
    CHECK(doc.closed.size() == M::kMaxClosedEntries);
}

static void test_reopen_rebuilds_a_pane_that_went_with_its_tab() {
    M::LayoutDocument doc = chats({"a", "b", "c"});
    CHECK(M::layout_split(doc, "b", LayoutDirection::Down, 0.25));
    CHECK_EQ(panes(doc), "a,c|b");
    CHECK(M::layout_close(doc, "b"));
    CHECK_EQ(panes(doc), "a,c");
    CHECK(M::layout_reopen(doc));
    CHECK_EQ(panes(doc), "a,c|b");
    const M::LayoutNode& root = doc.live_window()->root;
    CHECK(root.axis == M::LayoutAxis::Column);
    CHECK(near(root.sizes[1], 0.25));
    // A closed mini returns its chat to the strip it was popped from.
    CHECK(M::layout_close(doc, "c", "mini"));
    CHECK(doc.closed.back().origin.how == "mini");
    CHECK(M::layout_reopen(doc));
    CHECK_EQ(panes(doc), "a,c|b");
    // Something open again already is shown, not duplicated.
    CHECK(M::layout_close(doc, "c"));
    CHECK(M::layout_open(doc, "c"));
    const std::size_t closedBefore = doc.closed.size();
    CHECK(M::layout_reopen(doc));
    CHECK(doc.closed.size() == closedBefore - 1);
    CHECK_EQ(panes(doc), "a,c|b");
}

static void test_reopen_uses_the_sibling_in_its_own_split() {
    // The next pane in reading order belongs to another column. Reopening
    // beside it would put the pane somewhere the reader never had it.
    M::LayoutDocument doc = chats({"a", "b", "c", "d"});
    CHECK(M::layout_split(doc, "b", LayoutDirection::Right));
    CHECK(M::layout_split(doc, "c", LayoutDirection::Down));
    CHECK(M::layout_close(doc, "c"));
    CHECK(M::layout_reopen(doc));
    const M::LayoutNode& root = doc.live_window()->root;
    CHECK(root.children.front().axis == M::LayoutAxis::Column);
    CHECK_EQ(panes(doc), "a,d|c|b");
}

static void test_drag_operations() {
    M::LayoutDocument doc = chats({"a", "b", "c", "d"});
    CHECK(M::layout_split(doc, "d", LayoutDirection::Right));
    // Centre drop: joins the end of that pane's tabs.
    CHECK(M::layout_move_to_tabs(doc, "a", tabs_at(doc, 1)));
    CHECK_EQ(panes(doc), "b,c|d,a");
    // Strip drop, counted after the tab leaves.
    CHECK(M::layout_move_to_tabs(doc, "a", tabs_at(doc, 0), 1));
    CHECK_EQ(panes(doc), "b,a,c|d");
    CHECK(M::layout_reorder(doc, "b", 2));
    CHECK_EQ(panes(doc), "a,c,b|d");
    // A side of a pane the tab does not live in.
    CHECK(M::layout_split_beside(doc, "a", tabs_at(doc, 1), LayoutDirection::Down));
    CHECK_EQ(panes(doc), "c,b|d|a");
    // Its own pane, with only itself in it, is not a target.
    CHECK(!M::layout_split_beside(doc, "a", tabs_at(doc, 2), LayoutDirection::Right));
    // Panes swap places; the shape they sat in stays.
    const auto shape = doc.live_window()->root.children.size();
    CHECK(M::layout_move_pane(doc, tabs_at(doc, 2), -1));
    CHECK_EQ(panes(doc), "c,b|a|d");
    CHECK(doc.live_window()->root.children.size() == shape);
    CHECK(!M::layout_move_pane(doc, tabs_at(doc, 0), -1));
}

static void test_dividers_and_shares() {
    M::LayoutDocument doc = chats({"a", "b", "c", "d"});
    CHECK(M::layout_split(doc, "b", LayoutDirection::Right));
    CHECK(M::layout_split(doc, "c", LayoutDirection::Down));
    // Panes in a row is all this client draws, so its divider numbers have to
    // come back into the tree without flattening the column.
    CHECK(M::layout_adopt_leaf_shares(doc, {0.2, 0.2, 0.6}));
    const auto shares = M::layout_leaf_shares(doc.live_window()->root);
    CHECK(near(shares[0], 0.2) && near(shares[1], 0.2) && near(shares[2], 0.6));
    CHECK(doc.live_window()->root.children.front().axis == M::LayoutAxis::Column);
    // One divider moves its two neighbours and nothing else.
    M::LayoutDocument row = chats({"a", "b", "c"});
    CHECK(M::layout_split(row, "b", LayoutDirection::Right));
    CHECK(M::layout_split(row, "c", LayoutDirection::Right));
    const std::string split = row.live_window()->root.id;
    const double third = row.live_window()->root.sizes[2];
    CHECK(M::layout_resize_split(row, split, 0, 0.1));
    CHECK(near(row.live_window()->root.sizes[2], third));
    CHECK(row.live_window()->root.sizes[0] >= 0.1 - 1e-9);
}

static void test_groups_grids_and_empty_cells() {
    M::LayoutDocument doc = chats({"a", "b", "c"});
    std::string group;
    CHECK(M::layout_convert_to_group(doc, "b", "", &group));
    CHECK(M::is_group_tab(group));
    CHECK(!M::layout_convert_to_group(doc, group));
    CHECK(M::layout_open(doc, "d", {.tabs = M::layout_leaves(doc.live_window()->root).front()->id}));
    CHECK(M::layout_move_to_tabs(
        doc, "c",
        M::layout_nodes_of(doc.live_window()->root, M::LayoutNode::Kind::Group).front()->children.front().id));
    CHECK(M::layout_rename_group(doc, group, "Morning"));
    // A 2x2 grid with two chats: cells keep their shape and say they are empty.
    CHECK(M::layout_set_grid(doc, group, 2, 2));
    const M::LayoutNode* made =
        M::layout_nodes_of(doc.live_window()->root, M::LayoutNode::Kind::Group).front();
    CHECK(made->name == "Morning");
    CHECK(M::layout_leaves(made->children.front()).size() == 4);
    std::string empty;
    for (const M::LayoutNode* leaf : M::layout_leaves(made->children.front()))
        for (const M::LayoutNode& child : leaf->children)
            if (M::is_empty_cell(child.item)) empty = child.item;
    CHECK(!empty.empty());
    CHECK(M::panel_placeholder(empty, true)->title == "Nothing here yet");
    CHECK(M::layout_replace_tab(doc, empty, "new:1"));
    // Closing a group banks the group, and reopening gives the group back.
    CHECK(M::layout_close(doc, group));
    CHECK(doc.closed.back().node.kind == M::LayoutNode::Kind::Group);
    CHECK(M::layout_reopen(doc));
    CHECK(M::layout_place_of(doc, group).found);
    // Overflow becomes tabs in the last cell.
    CHECK(M::layout_set_grid(doc, group, 1, 1));
    const M::LayoutNode* small =
        M::layout_nodes_of(doc.live_window()->root, M::LayoutNode::Kind::Group).front();
    CHECK(M::layout_leaves(small->children.front()).front()->children.size() == 3);
    CHECK(M::layout_ungroup(doc, group));
    CHECK(M::layout_place_of(doc, "b").found);
}

static void test_windows_the_client_cannot_draw_yet() {
    M::LayoutDocument doc = chats({"a", "b", "c"});
    std::string window;
    CHECK(M::layout_tear_off(doc, "c", &window, M::LayoutFrame{10, 20, 800, 600}));
    CHECK(doc.windows.size() == 2);
    // A surface with a window of its own does not tear off.
    CHECK(M::layout_open(doc, M::surface_tab_id(M::Surface::Companion)));
    CHECK(!M::layout_tear_off(doc, M::surface_tab_id(M::Surface::Companion)));
    // Across windows is the same move, and the undrawn window keeps its frame.
    const std::string otherTabs = M::layout_panes(*doc.window(window)).front().tabs;
    CHECK(M::layout_move_to_tabs(doc, "b", otherTabs));
    CHECK(M::layout_panes(*doc.window(window)).front().tabIds.size() == 2);
    const auto back = M::layout_document_from_json(M::layout_document_json(doc));
    CHECK(back && back->windows.size() == 2);
    CHECK(back->window(window)->info.frame->width == 800);
    // Docking is an outer split at the remembered size.
    CHECK(M::layout_dock(doc, "a", LayoutDirection::Right, 0.3));
    CHECK(doc.live_window()->root.kind == M::LayoutNode::Kind::Split);
    CHECK(M::layout_close_window(doc, window));
    CHECK(doc.windows.size() == 1);
    CHECK(M::layout_reopen(doc));
    CHECK(doc.windows.size() == 2);
}

static void test_the_codec_keeps_what_it_does_not_know() {
    M::LayoutDocument doc = chats({"a", "b"});
    CHECK(M::layout_split(doc, "b", LayoutDirection::Down));
    doc.sidebar.collapsed = true;
    doc.extra["future"] = {{"kept", 1}};
    doc.live_window()->info.frame = M::LayoutFrame{1, 2, 1100, 760};
    doc.live_window()->root.extra["zoomedPanel"] = "b";
    auto json = M::layout_document_json(doc);
    // A node and an item from a newer build.
    json["windows"][0]["root"]["children"][0]["children"].push_back(
        {{"kind", "hologram"}, {"id", "node-holo"}, {"depth", 3}, {"tint", "blue"}});
    json["items"]["hanabi:surface/hologram"] = {{"kind", "hologram"}, {"pinned", true}};
    json["windows"][0]["root"]["children"][0]["children"].push_back(
        {{"kind", "panel"}, {"id", "panel-holo"}, {"item", "hanabi:surface/hologram"}});
    const auto back = M::layout_document_from_json(json);
    CHECK(back.has_value());
    CHECK(back->sidebar.collapsed);
    CHECK(back->extra["future"]["kept"] == 1);
    CHECK(back->live_window()->root.extra["zoomedPanel"] == "b");
    CHECK(back->item("hanabi:surface/hologram")->kind == "hologram");
    CHECK(back->item("hanabi:surface/hologram")->pinned);
    const M::LayoutNode* unknown = M::layout_find(back->live_window()->root, std::string_view("node-holo"));
    CHECK(unknown != nullptr && unknown->kind == M::LayoutNode::Kind::Unknown);
    CHECK(unknown->raw["tint"] == "blue");
    CHECK(M::layout_document_json(*back) == json);
    CHECK(M::panel_placeholder("hanabi:surface/hologram", true)->title == "Needs a newer Hanabi");
    // Shape, though, is strict.
    CHECK(!M::layout_document_from_json(nlohmann::json::object()));
    CHECK(!M::layout_document_from_json({{"windows", nlohmann::json::array()}}));
    CHECK(!M::layout_document_from_json(
        nlohmann::json::parse(R"({"windows":[{"root":{"kind":"panel"}}]})")));
    // A duplicate conversation is placed once.
    auto dup = M::layout_document_json(chats({"a", "b"}));
    dup["windows"][0]["root"]["children"].push_back(
        {{"kind", "panel"}, {"id", "again"}, {"item", "a"}});
    const auto deduped = M::layout_document_from_json(dup);
    CHECK(deduped && panes(*deduped) == "a,b");
}

static void test_a_rejected_file_keeps_its_backup() {
    const auto dir = std::filesystem::temp_directory_path() / "hanabi-layout-test";
    std::filesystem::remove_all(dir);
    const auto path = dir / "layout-document.json";
    CHECK(M::save_layout_document(path, chats({"a"})));
    CHECK(M::save_layout_document(path, chats({"a", "b"})));
    CHECK(M::load_layout_document(path.string() + ".bak").document->items.count("b") == 0);
    { std::ofstream(path) << "{ not json"; }
    CHECK(M::load_layout_document(path).rejected);
    CHECK(M::save_layout_document(path, chats({"c"})));
    // The corrupt file did not become the backup.
    CHECK(M::load_layout_document(path.string() + ".bak").document->items.count("a") == 1);
    CHECK(M::load_layout_document(path).document->items.count("c") == 1);
    std::filesystem::remove_all(dir);
}

static void test_an_empty_document_never_takes_the_tabs_or_the_backup() {
    const auto dir = std::filesystem::temp_directory_path() / "hanabi-layout-empty-test";
    std::filesystem::remove_all(dir);
    const auto path = dir / "layout-document.json";
    const auto backup = path.string() + ".bak";

    // A first save with tabs leaves the backup behind at once. Waiting for
    // a second save is how a layout saved exactly once had no copy.
    CHECK(M::save_layout_document(path, chats({"a", "b"})));
    CHECK_EQ(panes(*M::load_layout_document(backup).document), "a,b");

    // The December shape, twice: the app arrives at an empty document on
    // its own and saves it, then something ordinary saves again. The
    // first may not take the tabs, and the second may not refresh the
    // backup from an empty file, which is what made that loss permanent.
    CHECK(M::save_layout_document_outcome(path, M::empty_layout_document()) ==
          M::LayoutSave::KeptSavedTabs);
    CHECK(M::save_layout_document_outcome(path, M::empty_layout_document()) ==
          M::LayoutSave::KeptSavedTabs);
    CHECK_EQ(panes(*M::load_layout_document(path).document), "a,b");
    CHECK_EQ(panes(*M::load_layout_document(backup).document), "a,b");

    // Settings standing alone is the same empty document wearing a tab:
    // a backend switch rebuilds the layout around it, so it may not save
    // over the conversations the switch closed either.
    M::LayoutDocument settingsOnly = M::empty_layout_document();
    M::layout_open(settingsOnly, M::surface_tab_id(M::Surface::Settings));
    CHECK(!M::layout_has_tabs(settingsOnly));
    CHECK(M::save_layout_document_outcome(path, settingsOnly) ==
          M::LayoutSave::KeptSavedTabs);
    CHECK_EQ(panes(*M::load_layout_document(path).document), "a,b");

    // A rejected file isn't an invitation to put nothing there.
    { std::ofstream(path) << "{ not json"; }
    CHECK(M::save_layout_document_outcome(path, M::empty_layout_document()) ==
          M::LayoutSave::KeptSavedTabs);
    CHECK(M::load_layout_document(path).rejected);
    CHECK_EQ(panes(*M::load_layout_document(backup).document), "a,b");
    CHECK(M::save_layout_document(path, chats({"a", "b"})));

    // Closing the last tab is the reader's instruction, though, and it
    // sticks. The backup still holds what they closed, and another empty
    // save afterwards can't take that copy down with it.
    CHECK(M::save_layout_document(path, M::empty_layout_document(), true));
    CHECK(!M::layout_has_tabs(*M::load_layout_document(path).document));
    CHECK_EQ(panes(*M::load_layout_document(backup).document), "a,b");
    CHECK(M::save_layout_document(path, M::empty_layout_document()));
    CHECK_EQ(panes(*M::load_layout_document(backup).document), "a,b");

    // Nothing on disk is not a loss to protect: a fresh install may save
    // its empty home, and tabs opened later replace it normally.
    std::filesystem::remove_all(dir);
    CHECK(M::save_layout_document(path, M::empty_layout_document()));
    CHECK(M::save_layout_document(path, chats({"c"})));
    CHECK_EQ(panes(*M::load_layout_document(path).document), "c");
    CHECK_EQ(panes(*M::load_layout_document(backup).document), "c");
    std::filesystem::remove_all(dir);
}

static void test_migration_from_the_flat_model() {
    M::LegacyLayout legacy;
    legacy.openTabs = {"t1", "t2", "t3", "t4"};
    legacy.pinnedTabs = {"t1"};
    legacy.activeTab = "t3";
    legacy.tabLayout = nlohmann::json::parse(
        R"({"groups":[{"tabs":["t1","t4"],"kept":["t1"],"selected":"t4"},)"
        R"({"tabs":["t2","t3"],"kept":[],"selected":"t3"}],"active":"t3","axis":"horizontal"})");
    legacy.splitRatio = 0.65;
    legacy.sidebarCollapsed = true;
    M::LayoutDocument doc = M::layout_migrate_legacy(legacy);
    CHECK_EQ(panes(doc), "t1,t4|t2,t3");
    CHECK_EQ(shown(doc), "t4,t3");
    CHECK(M::layout_focused_pane(*doc.live_window()) == 1);
    CHECK(doc.item("t1")->pinned);
    CHECK(near(doc.live_window()->root.sizes[0], 0.65));
    CHECK(doc.sidebar.collapsed);
    // Round trip through the file shape changes nothing.
    CHECK_EQ(panes(*M::layout_document_from_json(M::layout_document_json(doc))), "t1,t4|t2,t3");

    // Three panes with shares, and a vertical axis the old renderer ignored.
    legacy.tabLayout = nlohmann::json::parse(
        R"({"groups":[{"tabs":["t1"],"selected":"t1"},{"tabs":["t2"],"selected":"t2"},)"
        R"({"tabs":["t3","t4"],"selected":"t4"}],"active":"t2","axis":"vertical"})");
    legacy.shares = {0.5, 0.3, 0.2};
    legacy.activeTab = "t2";
    doc = M::layout_migrate_legacy(legacy);
    CHECK(doc.live_window()->root.axis == M::LayoutAxis::Column);
    CHECK(near(doc.live_window()->root.sizes[1], 0.3));

    // Behind the groups record: the two-pane record, the tab list, the last
    // session, and an empty home.
    M::LegacyLayout older;
    older.openTabs = {"t1", "t2", "t3"};
    older.splitOpen = true;
    older.left = "t1";
    older.right = "t3";
    older.focusedPane = 1;
    older.splitRatio = 0.4;
    CHECK_EQ(panes(M::layout_migrate_legacy(older)), "t1,t2|t3");
    older.splitOpen = false;
    older.activeTab = "t2";
    doc = M::layout_migrate_legacy(older);
    CHECK_EQ(panes(doc), "t1,t2,t3");
    CHECK_EQ(shown(doc), "t2");
    // The focused pane could be another pane than the active tab's.
    older.splitOpen = true;
    older.activeTab = "t1";
    doc = M::layout_migrate_legacy(older);
    CHECK(M::layout_focused_pane(*doc.live_window()) == 1);
    M::LegacyLayout last;
    last.lastSession = "t9";
    CHECK_EQ(panes(M::layout_migrate_legacy(last)), "t9");
    CHECK(M::layout_migrate_legacy(M::LegacyLayout{}).windows.size() == 1);
    // A tab the groups record never placed still opens; a preview it named
    // does not.
    legacy.tabLayout = nlohmann::json::parse(
        R"({"groups":[{"tabs":["t1","ghost"],"selected":"t1"}],"active":"t1"})");
    legacy.openTabs = {"t1", "t2"};
    legacy.activeTab = "t1";
    legacy.shares.clear();
    CHECK_EQ(panes(M::layout_migrate_legacy(legacy)), "t1,t2");
}

static void test_geometry_and_drops() {
    // Floors: the larger of a tenth and 140, and equal shares past that.
    CHECK(M::layout_child_extents({0.9, 0.1}, 1000)[1] == 140.0);
    const auto tight = M::layout_child_extents({0.8, 0.1, 0.1}, 300);
    CHECK(near(tight[0], 100.0) && near(tight[2], 100.0));
    M::LayoutDocument doc = chats({"a", "b", "c"});
    CHECK(M::layout_split(doc, "b", LayoutDirection::Right));
    CHECK(M::layout_split(doc, "c", LayoutDirection::Down));
    const auto rects = M::layout_rects(doc, *doc.live_window(), {8, 8, 1000, 700});
    const M::LayoutRect left = rects.at(tabs_at(doc, 0));
    const M::LayoutRect below = rects.at(tabs_at(doc, 1));
    const M::LayoutRect right = rects.at(tabs_at(doc, 2));
    CHECK(near(below.y - (left.y + left.height), M::kLayoutGutter));
    CHECK(near(right.x - (left.x + left.width), M::kLayoutGutter));
    CHECK(near(right.height, 700.0));

    const std::vector<M::LayoutStripFrame> strips = {
        {"w", "tabs-1", {0, 0, 400, 41}, {{"n1", {0, 0, 100, 41}}, {"n2", {100, 0, 100, 41}}, {"n3", {200, 0, 100, 41}}}}};
    const std::vector<M::LayoutPanelFrame> panels = {
        {"w", "tabs-1", "n1", {0, 0, 400, 400}},
        {"w", "tabs-2", "n9", {400, 0, 400, 400}},
        {"w", "tabs-3", "n8", {450, 100, 100, 100}}};
    // The strip wins, and the dragged header is not counted.
    auto drop = M::layout_resolve_drop(260, 20, strips, panels, "n1");
    CHECK(drop.kind == M::LayoutDrop::Kind::Strip && drop.index == 2);
    CHECK(!M::layout_resolve_drop(600, 30, strips, panels, "n1").valid());  // dead band
    drop = M::layout_resolve_drop(430, 200, strips, {}, "n1");
    CHECK(!drop.valid());
    drop = M::layout_resolve_drop(760, 200, strips, panels, "n1");
    CHECK(drop.kind == M::LayoutDrop::Kind::Split && drop.direction == LayoutDirection::Right);
    CHECK(near(drop.preview.width, 200.0));
    drop = M::layout_resolve_drop(600, 380, strips, panels, "n1");
    CHECK(drop.kind == M::LayoutDrop::Kind::Split && drop.direction == LayoutDirection::Down);
    drop = M::layout_resolve_drop(650, 200, strips, panels, "n1");
    CHECK(drop.kind == M::LayoutDrop::Kind::Join);
    // The smallest panel under the pointer is the target, unless it is the
    // dragged tab's own.
    drop = M::layout_resolve_drop(500, 180, strips, panels, "n1");
    CHECK(drop.tabs == "tabs-3");
    drop = M::layout_resolve_drop(500, 180, strips, panels, "n1", {"tabs-3"});
    CHECK(drop.tabs == "tabs-2");
    // A frame on a display that is gone lands where it can be reached.
    const auto clamped = M::clamp_layout_frame({5000, 5000, 1100, 760}, {{0, 0, 1440, 900}});
    CHECK(clamped.x == 340.0 && clamped.y == 140.0);
}

static void test_split_sessions() {
    M::LayoutDocument doc = chats({"a", "b", "c"});
    CHECK(M::layout_split(doc, "b", LayoutDirection::Right));
    CHECK(M::layout_split_sessions(*doc.live_window()) == std::vector<std::string>({"a", "b"}));
    CHECK(M::layout_show_split_sessions(doc, {"c", "z"}));
    // Nothing else closed: the rest of the window stays in the first pane.
    CHECK_EQ(panes(doc), "a,b,c|z");
    CHECK_EQ(shown(doc), "c,z");
}


static void test_the_shell_frame_is_the_tree_in_points() {
    // A column in a row: exact 8pt gutters at both depths.
    M::LayoutDocument doc = chats({"a", "b", "c"});
    CHECK(M::layout_split(doc, "b", LayoutDirection::Right));
    const auto panes0 = M::layout_panes(*doc.live_window());
    CHECK(M::layout_split_beside(doc, "c", panes0[1].tabs, LayoutDirection::Down));
    const M::ShellFrame f = M::shell_frame(doc, *doc.live_window(),
                                           {296, 20, 796, 732}, 37);
    CHECK(f.leaves.size() == 3 && f.dividers.size() == 2);
    CHECK(f.leaves[0].rect.x == 296 && f.leaves[0].rect.y == 20);
    CHECK(f.dividers[0].gutter.width == 8 || f.dividers[1].gutter.width == 8);
    CHECK(f.dividers[0].gutter.height == 8 || f.dividers[1].gutter.height == 8);
    CHECK(f.leaves[1].rect.x == f.leaves[2].rect.x);
    CHECK(f.leaves[2].rect.y == f.leaves[1].rect.y + f.leaves[1].rect.height + 8);
    // A Multiplex: stage below the 37 strip, mini 4 in, cells after tops.
    M::LayoutDocument g = chats({"a", "b", "c"});
    std::string group;
    CHECK(M::layout_convert_to_group(g, "b", "Multiplex view", &group));
    CHECK(M::layout_select(g, group));
    CHECK(M::layout_set_grid(g, group, 2, 2));
    CHECK(M::layout_select(g, group));
    const M::ShellFrame m = M::shell_frame(g, *g.live_window(), {296, 20, 796, 732}, 37);
    CHECK(m.stages.size() == 1);
    CHECK(m.stages[0].stage.y == 57);
    CHECK(m.stages[0].mini.x == m.stages[0].stage.x + 4);
    CHECK(m.stages[0].mini.width == m.stages[0].stage.width - 8);
    CHECK(m.leaves.size() == 5);  // one top leaf, four cells
    CHECK(m.leaves[1].pane == 1 && m.leaves[1].mini);
    CHECK(m.leaves[2].rect.x == m.leaves[1].rect.x + m.leaves[1].rect.width + 8);
}

static void test_pruning_keeps_pages_and_the_tree_around_them() {
    // A backend switch: conversations go wherever they hid, and a page
    // beside one keeps its cell, its group and its split rather than coming
    // back in a flat row nobody arranged.
    const std::string web = M::surface_tab_id(M::Surface::Browser, "notes;l:home");
    const std::string closedWeb =
        M::surface_tab_id(M::Surface::Browser, "notes;l:spaces");
    const std::string settings = M::surface_tab_id(M::Surface::Settings);
    M::LayoutDocument doc = chats({"a", web, "b", settings});
    std::string group;
    CHECK(M::layout_convert_to_group(doc, web, "Morning", &group));
    CHECK(M::layout_move_to_tabs(
        doc, "b",
        M::layout_nodes_of(doc.live_window()->root, M::LayoutNode::Kind::Group)
            .front()->children.front().id));
    CHECK(M::layout_set_grid(doc, group, 2, 2));
    CHECK(M::layout_split(doc, settings, LayoutDirection::Right));
    for (const std::string& id : {closedWeb, std::string("c")}) {
        CHECK(M::layout_open(doc, id));
        CHECK(M::layout_close(doc, id));
    }
    CHECK(M::layout_prune_panels(doc, [](std::string_view item) {
        return M::surface_of(item) == M::Surface::Browser ||
               M::is_settings_tab(item) || M::is_empty_cell(item);
    }));
    CHECK_EQ(panes(doc), group + "|" + settings);
    CHECK(M::layout_place_of(doc, web).found);
    CHECK(!M::layout_place_of(doc, "a").found);
    CHECK(!M::layout_place_of(doc, "b").found);
    const auto groups =
        M::layout_nodes_of(doc.live_window()->root, M::LayoutNode::Kind::Group);
    CHECK(groups.size() == 1 && groups.front()->name == "Morning");
    int empties = 0;
    for (const M::LayoutNode* node :
         M::layout_nodes_of(doc.live_window()->root, M::LayoutNode::Kind::Panel))
        if (M::is_empty_cell(node->item)) ++empties;
    CHECK(empties > 0);
    // The closed stack gets the same treatment: the page can still be
    // reopened, and the old backend's thread isn't in it.
    CHECK(doc.closed.size() == 1);
    CHECK(doc.items.count(closedWeb) == 1 && doc.items.count("c") == 0);
    // Nothing to keep leaves an empty home, not a group of empty cells.
    M::LayoutDocument gone = chats({"a", "b"});
    std::string only;
    CHECK(M::layout_convert_to_group(gone, "b", "", &only));
    CHECK(M::layout_set_grid(gone, only, 2, 2));
    CHECK(M::layout_prune_panels(gone, [](std::string_view item) {
        return M::surface_of(item) == M::Surface::Browser || M::is_empty_cell(item);
    }));
    CHECK_EQ(panes(gone), "");
    CHECK(gone.items.empty());
}

static void test_splitting_a_panel_makes_a_multiplex() {
    // A lone panel splits at last, and the window doesn't move: the
    // root stays the strip it was, with a Multiplex standing where the
    // tab stood.
    for (const auto [direction, want] :
         {std::pair{LayoutDirection::Right,
                    "tabs(group(row(tabs(a),tabs(empty))))"},
          {LayoutDirection::Down,
           "tabs(group(column(tabs(a),tabs(empty))))"},
          {LayoutDirection::Left, "tabs(group(row(tabs(empty),tabs(a))))"},
          {LayoutDirection::Up, "tabs(group(column(tabs(empty),tabs(a))))"}}) {
        M::LayoutDocument doc = chats({"a"});
        std::string group;
        CHECK(M::layout_split_panel(doc, "a", direction, 0.5, &group));
        CHECK_EQ(shape(doc), want);
        CHECK(M::is_group_tab(group));
        CHECK_EQ(focused_tab(doc), "empty");
        // The shell keeps the one outer card, at the rect it had, and
        // the halves and their divider stand inside its mini window.
        const M::ShellFrame f = M::shell_frame(
            doc, *doc.live_window(), {296, 20, 796, 732}, 37);
        CHECK(f.top_count == 1 && f.stages.size() == 1 && f.dividers.size() == 1);
        CHECK(f.leaves.front().rect == M::LayoutRect({296, 20, 796, 732}));
        for (const M::ShellLeaf& leaf : f.leaves)
            if (leaf.mini) {
                CHECK(leaf.rect.x >= f.stages[0].mini.x);
                CHECK(leaf.rect.y >= f.stages[0].mini.y);
                CHECK(leaf.rect.x + leaf.rect.width <=
                      f.stages[0].mini.x + f.stages[0].mini.width + 1e-9);
                CHECK(leaf.rect.y + leaf.rect.height <=
                      f.stages[0].mini.y + f.stages[0].mini.height + 1e-9);
            }
    }

    // A strip with another panel in it keeps the old meaning -- the
    // target moves to the new half, the conversation that was showing
    // stays beside it -- and the tabs that weren't involved stay tabs.
    M::LayoutDocument doc = chats({"a", "b", "c"});
    CHECK(M::layout_split_panel(doc, "b", LayoutDirection::Right));
    CHECK_EQ(shape(doc), "tabs(group(row(tabs(a),tabs(b))),c)");
    CHECK_EQ(focused_tab(doc), "b");
    // Splitting the panel on show pairs it with the one the reader
    // came from, which chats() left as the last tab opened.
    M::LayoutDocument shown = chats({"a", "b", "c"});
    CHECK(M::layout_split_panel(shown, "a", LayoutDirection::Down));
    CHECK_EQ(shape(shown), "tabs(b,group(column(tabs(c),tabs(a))))");
    CHECK_EQ(focused_tab(shown), "a");

    // One pane of a window that is already split: that pane gets the
    // Multiplex, and the other pane's tabs, place and share are
    // exactly what they were.
    M::LayoutDocument outer = chats({"a", "b", "c", "d"});
    CHECK(M::layout_split(outer, "b", LayoutDirection::Right));
    const auto shares = M::layout_leaf_shares(outer.live_window()->root);
    CHECK(M::layout_split_panel(outer, "a", LayoutDirection::Right));
    CHECK_EQ(shape(outer), "row(tabs(c,group(row(tabs(d),tabs(a)))),tabs(b))");
    CHECK(M::layout_leaf_shares(outer.live_window()->root) == shares);
    CHECK_EQ(focused_tab(outer), "a");

    // A Multiplex in the strip is never pulled inside the new one.
    M::LayoutDocument beside = chats({"a", "b"});
    std::string group;
    CHECK(M::layout_convert_to_group(beside, "b", "", &group));
    CHECK(M::layout_select(beside, "a"));
    CHECK(M::layout_split_panel(beside, "a", LayoutDirection::Right));
    CHECK(M::layout_nodes_of(beside.live_window()->root,
                             M::LayoutNode::Kind::Group).size() == 2);
    CHECK(shape(beside).find("group(row(tabs(a),tabs(empty)))") !=
          std::string::npos);
}

static void test_splitting_inside_a_multiplex_stays_inside() {
    M::LayoutDocument doc = chats({"a", "b", "c", "d"});
    CHECK(M::layout_split_panel(doc, "b", LayoutDirection::Right));
    // A lone cell subdivides in the other axis, and nothing outside
    // the group knows it happened.
    CHECK(M::layout_split_panel(doc, "a", LayoutDirection::Down));
    CHECK_EQ(shape(doc),
             "tabs(group(row(column(tabs(a),tabs(empty)),tabs(b))),c,d)");
    CHECK_EQ(focused_tab(doc), "empty");
    // A cell with tabs in it moves the target to its new half.
    CHECK(M::layout_move_to_tabs(
        doc, "c",
        M::layout_leaves(M::layout_nodes_of(doc.live_window()->root,
                                            M::LayoutNode::Kind::Group)
                             .front()->children.front())
            .back()->id));
    CHECK(M::layout_split_panel(doc, "c", LayoutDirection::Down));
    CHECK(shape(doc).find("column(tabs(b),tabs(c))") != std::string::npos);
    CHECK_EQ(focused_tab(doc), "c");
    // The Multiplex itself grows a half inside its own stage, and an
    // empty cell has nothing to split.
    const std::string group = M::layout_group_of(doc, "a");
    CHECK(M::is_group_tab(group));
    CHECK(M::layout_split_panel(doc, group, LayoutDirection::Down));
    CHECK_EQ(focused_tab(doc), "empty");
    std::string empty;
    for (const M::LayoutNode* node :
         M::layout_nodes_of(doc.live_window()->root, M::LayoutNode::Kind::Panel))
        if (M::is_empty_cell(node->item)) empty = node->item;
    CHECK(!M::layout_split_panel(doc, empty, LayoutDirection::Right));
}

static void test_every_door_splits_the_panel() {
    // Open in Split, on a thread with no tab and on one that has.
    M::LayoutDocument doc = chats({"a", "b", "c"});
    CHECK(M::layout_open_in_split(doc, "z"));
    CHECK_EQ(shape(doc), "tabs(group(row(tabs(a),tabs(z))),b,c)");
    CHECK_EQ(focused_tab(doc), "z");
    // The focused cell is the panel the next one splits.
    const std::string cell = M::layout_place_of(doc, "z").parent;
    CHECK(M::layout_open_in_split(doc, "y", cell, LayoutDirection::Down));
    CHECK(shape(doc).find("column(tabs(z),tabs(y))") != std::string::npos);
    M::LayoutDocument open = chats({"a", "b", "c"});
    CHECK(M::layout_split_panel_with(open, "c", "a", LayoutDirection::Right));
    CHECK_EQ(shape(open), "tabs(group(row(tabs(a),tabs(c))),b)");
    // Asking a panel to split with itself is splitting it.
    CHECK(M::layout_split_panel_with(open, "b", "b", LayoutDirection::Right));
    CHECK(shape(open).find("group(row(tabs(b),tabs(empty)))") !=
          std::string::npos);

    // The drag onto a panel's side, through the drop the shell lands.
    M::LayoutDocument drag = chats({"a", "b", "c"});
    M::LayoutDrop drop;
    drop.kind = M::LayoutDrop::Kind::Split;
    drop.tabs = tabs_at(drag, 0);
    drop.direction = LayoutDirection::Down;
    CHECK(M::layout_apply_drop(drag, "b", drop));
    CHECK_EQ(shape(drag), "tabs(group(column(tabs(a),tabs(b))),c)");
    // The selected tab dragged to its own panel's side splits it too,
    // where the old drop refused it for being its own target.
    M::LayoutDocument own = chats({"a", "b"});
    drop.tabs = tabs_at(own, 0);
    drop.direction = LayoutDirection::Right;
    CHECK(M::layout_apply_drop(own, "a", drop));
    CHECK_EQ(shape(own), "tabs(group(row(tabs(b),tabs(a))))");
}

static void test_closing_a_multiplex_down_gives_the_tab_back() {
    // The empty half a lone split made, closed: one plain tab again,
    // with the keyboard on it.
    M::LayoutDocument lone = chats({"a", "b", "c"});
    CHECK(M::layout_split_panel(lone, "b", LayoutDirection::Right));
    CHECK(M::layout_split_panel(lone, "c", LayoutDirection::Right));
    std::string empty;
    for (const M::LayoutNode* node :
         M::layout_nodes_of(lone.live_window()->root, M::LayoutNode::Kind::Panel))
        if (M::is_empty_cell(node->item) &&
            M::layout_group_of(lone, node->item) == M::layout_group_of(lone, "c"))
            empty = node->item;
    CHECK(!empty.empty());
    CHECK(M::layout_close(lone, empty));
    CHECK_EQ(shape(lone), "tabs(group(row(tabs(a),tabs(b))),c)");
    CHECK(M::layout_group_of(lone, "c").empty());

    // A conversation closed out of a pair leaves the other one standing
    // as a tab in the place the Multiplex had, focused.
    M::LayoutDocument doc = chats({"a", "b", "c"});
    CHECK(M::layout_split_panel(doc, "b", LayoutDirection::Right));
    CHECK(M::layout_close(doc, "b"));
    CHECK_EQ(shape(doc), "tabs(a,c)");
    CHECK_EQ(focused_tab(doc), "a");
    // Reopening gives the conversation back rather than losing it to a
    // group that isn't there any more.
    CHECK(M::layout_reopen(doc));
    CHECK(M::layout_place_of(doc, "b").found);

    // Three cells down to two keeps the Multiplex, and the keyboard
    // lands on the cell that took the closed one's place.
    M::LayoutDocument three = chats({"a", "b", "c", "d"});
    CHECK(M::layout_split_panel(three, "b", LayoutDirection::Right));
    CHECK(M::layout_move_to_tabs(
        three, "c",
        M::layout_leaves(M::layout_nodes_of(three.live_window()->root,
                                            M::LayoutNode::Kind::Group)
                             .front()->children.front())
            .back()->id));
    CHECK(M::layout_split_panel(three, "c", LayoutDirection::Down));
    CHECK(M::layout_close(three, "c"));
    CHECK_EQ(shape(three), "tabs(group(row(tabs(a),tabs(b))),d)");
    CHECK_EQ(focused_tab(three), "b");

    // A deliberate one-cell Multiplex is not unwrapped by somebody
    // else's close.
    M::LayoutDocument kept = chats({"a", "b", "c"});
    std::string group;
    CHECK(M::layout_convert_to_group(kept, "b", "", &group));
    CHECK(M::layout_close(kept, "c"));
    CHECK(M::layout_place_of(kept, group).found);
}

static void test_a_split_panel_resizes_and_restores() {
    M::LayoutDocument doc = chats({"a"});
    CHECK(M::layout_split_panel(doc, "a", LayoutDirection::Right));
    const auto groups =
        M::layout_nodes_of(doc.live_window()->root, M::LayoutNode::Kind::Group);
    const std::string split = groups.front()->children.front().id;
    CHECK(M::layout_resize_split(doc, split, 0, 0.7));
    // The divider a reader drags inside the mini window moves the
    // halves and nothing about the window around them.
    const M::ShellFrame f =
        M::shell_frame(doc, *doc.live_window(), {296, 20, 796, 732}, 37);
    CHECK(f.leaves.front().rect == M::LayoutRect({296, 20, 796, 732}));
    CHECK(f.leaves[1].rect.width > f.leaves[2].rect.width);
    CHECK(near(f.dividers[0].gutter.x,
               f.leaves[1].rect.x + f.leaves[1].rect.width));
    // Past the floor the divider stops, so neither half can be dragged
    // out of existence.
    CHECK(M::layout_resize_split(doc, split, 0, 0.999));
    CHECK(M::layout_find(doc.live_window()->root, split)->sizes[1] >=
          doc.settings.minFraction - 1e-9);
    CHECK(M::layout_resize_split(doc, split, 0, 0.7));

    // Save and restore keep the Multiplex, its empty cell, its shares
    // and the keyboard exactly.
    const auto back = M::layout_document_from_json(
        M::layout_document_json(M::layout_document_for_save(doc)));
    CHECK(back.has_value());
    CHECK_EQ(shape(*back), shape(doc));
    CHECK_EQ(focused_tab(*back), "empty");
    CHECK(near(M::layout_find(back->live_window()->root, split)->sizes[0], 0.7));
    CHECK(M::layout_document_json(*back) ==
          M::layout_document_json(M::layout_document_for_save(doc)));
}


static void test_a_panel_copy_sits_beside_its_source_and_keeps_its_name() {
    const std::string search = M::surface_tab_id(M::Surface::Search, "ledger");
    const std::string copy = M::panel_copy_id(search, 2);
    M::LayoutDocument doc = chats({"a"});
    CHECK(M::layout_open(doc, search));
    CHECK(M::layout_open(doc, "b"));
    CHECK(M::layout_set_pinned(doc, search, true));
    // A conversation can't be copied, nor can a copy change kind or take an
    // id the document already holds.
    CHECK(!M::layout_duplicate_tab(doc, "a", "a2"));
    CHECK(!M::layout_duplicate_tab(doc, search,
                                   M::surface_tab_id(M::Surface::Spaces)));
    CHECK(!M::layout_duplicate_tab(doc, search, search));
    CHECK(M::layout_duplicate_tab(doc, search, copy, "Release notes (2)"));
    CHECK_EQ(panes(doc), search + "," + copy + ",a,b");
    CHECK_EQ(shown(doc), copy);
    // Keeping the original open wasn't a promise about the copy.
    CHECK(doc.item(search)->pinned);
    CHECK(!doc.item(copy)->pinned && !doc.item(copy)->preview);
    CHECK_EQ(M::layout_tab_name(doc, copy), "Release notes (2)");

    // The name is the document's, so it saves, restores, and comes back with
    // a reopened tab. Resetting clears it rather than storing empty words.
    CHECK(M::layout_rename_tab(doc, search, "Release notes"));
    const auto back = M::layout_document_from_json(
        M::layout_document_json(M::layout_document_for_save(doc)));
    CHECK(back.has_value());
    CHECK_EQ(M::layout_tab_name(*back, search), "Release notes");
    CHECK_EQ(M::layout_tab_name(*back, copy), "Release notes (2)");
    CHECK(M::layout_close(doc, copy));
    CHECK(!M::layout_duplicate_tab(doc, search, copy));
    CHECK(M::layout_reopen(doc));
    CHECK_EQ(M::layout_tab_name(doc, copy), "Release notes (2)");
    CHECK(M::layout_rename_tab(doc, copy, ""));
    CHECK(M::layout_tab_name(doc, copy).empty());
    CHECK(!M::layout_rename_tab(doc, "a", "Not a panel"));
    CHECK(!M::layout_rename_tab(doc, M::surface_tab_id(M::Surface::Settings),
                                "Prefs"));
}


int main() {
    test_one_preview_for_the_whole_document();
    test_a_provider_chat_always_gets_its_own_panel();
    test_splits_nest_in_either_axis();
    test_a_refused_operation_keeps_the_old_document();
    test_closing_returns_you_and_banks_the_node();
    test_reopen_rebuilds_a_pane_that_went_with_its_tab();
    test_reopen_uses_the_sibling_in_its_own_split();
    test_drag_operations();
    test_dividers_and_shares();
    test_groups_grids_and_empty_cells();
    test_windows_the_client_cannot_draw_yet();
    test_the_codec_keeps_what_it_does_not_know();
    test_a_rejected_file_keeps_its_backup();
    test_an_empty_document_never_takes_the_tabs_or_the_backup();
    test_migration_from_the_flat_model();
    test_geometry_and_drops();
    test_split_sessions();
    test_the_shell_frame_is_the_tree_in_points();
    test_pruning_keeps_pages_and_the_tree_around_them();
    test_splitting_a_panel_makes_a_multiplex();
    test_splitting_inside_a_multiplex_stays_inside();
    test_every_door_splits_the_panel();
    test_closing_a_multiplex_down_gives_the_tab_back();
    test_a_split_panel_resizes_and_restores();
    test_a_panel_copy_sits_beside_its_source_and_keeps_its_name();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("all passed\n");
    return 0;
}
