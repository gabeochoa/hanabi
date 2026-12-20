// A layout from another client, translated: windows, nested splits and a
// Multiplex, tab order and selections, the sidebar, the kinds this build
// doesn't know, and the one rule everything else sits under -- the source
// file is never written.
//
// The big fixture keeps the geometry and counts measured from a real
// reference layout (a 1710x1074 window, a row split at 0.5614 whose left
// strip selects a Multiplex of 4+5 tabs, five tabs on the right, a collapsed
// 283pt sidebar) with invented ids throughout, because the shape is what has
// to survive and the reader's conversations aren't ours to commit.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../../src/ecs/layout_import.h"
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
namespace fs = std::filesystem;
using json = nlohmann::json;

static bool near(double a, double b) { return std::abs(a - b) < 1e-9; }

static json panel(const std::string& id, const std::string& item) {
    return {{"type", "panel"}, {"id", id}, {"item", item}};
}
static json strip(const std::string& id, std::vector<json> children, std::size_t selected) {
    json out{{"type", "tabs"}, {"id", id}, {"children", children}};
    if (selected < children.size()) out["selected"] = children[selected]["id"];
    return out;
}
static std::vector<json> panels(const std::string& prefix, int first, int count) {
    std::vector<json> out;
    for (int i = 0; i < count; ++i) {
        const int at = first + i;
        out.push_back(panel(prefix + std::to_string(at), "s" + std::to_string(at)));
    }
    return out;
}

// The measured shape: one window, a row split, a Multiplex selected in the
// left strip, focus on the right strip's second tab, fifty closed entries.
static json measured_document() {
    json items = json::object();
    for (int i = 1; i <= 40; ++i)
        items["s" + std::to_string(i)] = {{"kind", "session"},
                                          {"session", "s" + std::to_string(i)}};
    items["s1"]["title"] = "A stored title";
    items["s1"]["theme"] = "Dracula";

    json multiplex{{"type", "group"},
                   {"id", "g1"},
                   {"name", "Mock multiplex"},
                   {"lastFocus", "p10"},
                   {"child", {{"type", "split"},
                              {"id", "sp2"},
                              {"axis", "row"},
                              {"sizes", {0.4685661788513864, 0.5314338211486136}},
                              {"children", {strip("tb2", panels("p", 6, 4), 3),
                                            strip("tb3", panels("p", 10, 5), 0)}}}}};
    std::vector<json> left{multiplex};
    for (json& p : panels("p", 15, 6)) left.push_back(p);

    json closed = json::array();
    for (int i = 0; i < 50; ++i)
        closed.push_back(
            {{"id", "c" + std::to_string(i)},
             {"closedAt", "2026-12-09T21:50:53Z"},
             {"node", panel("cp" + std::to_string(i), "s" + std::to_string(21 + i % 20))},
             {"from", {{"window", "w1"},
                       {"parent", "tb4"},
                       {"index", i % 5},
                       {"ancestors", {"w1", "sp1", "tb4"}},
                       {"splitExtras", json::object()}}}});

    json window{{"type", "group"},
                {"id", "w1"},
                {"window", {{"focus", "p2"}, {"frame", {0, 0, 1710, 1074}}, {"sidebar", true}}},
                {"child", {{"type", "split"},
                           {"id", "sp1"},
                           {"axis", "row"},
                           {"sizes", {0.5614252531213936, 0.4385747468786064}},
                           {"children", {strip("tb1", left, 0),
                                         strip("tb4", panels("p", 1, 5), 1)}}}}};
    return {
        {"schema", "someone.layout"},
        {"version", 1},
        {"settings", {{"allowDuplicateItems", false},
                      {"closedCap", 50},
                      {"maxDepth", 36},
                      {"minFraction", 0.1}}},
        {"sidebar", {{"sections", {{{"id", "pinned"}, {"kind", "pinned"}},
                                   {{"id", "groups"}, {"kind", "groups"}},
                                   {{"id", "recents"}, {"kind", "recents"}}}}}},
        {"items", items},
        {"closed", closed},
        {"windows", {window}}};
}

static void test_the_measured_layout_opens_as_it_was() {
    const json envelope{{"layout_document", measured_document()},
                        {"settings", {{"sidebarCollapsed", true}, {"sidebarWidth", 283.0}}}};
    const M::LayoutImport imported = M::layout_import_from_json(envelope);
    CHECK(imported.error.empty());
    CHECK(imported.document.has_value());
    if (!imported.document) return;
    const M::LayoutDocument& doc = *imported.document;

    CHECK(doc.windows.size() == 1);
    CHECK_EQ(doc.activeWindow, "w1");
    const M::LayoutWindow& window = doc.windows.front();
    CHECK(window.info.frame && near(window.info.frame->width, 1710.0) &&
          near(window.info.frame->height, 1074.0) && near(window.info.frame->x, 0.0));
    CHECK(window.info.showsSidebar);
    CHECK_EQ(window.info.focused, "p2");
    CHECK(M::layout_window_size(doc, 1100, 760) == std::pair(1710, 1074));
    CHECK(imported.sidebarCollapsedStated && imported.sidebarWidthStated);
    CHECK(doc.sidebar.collapsed && near(doc.sidebar.width, 283.0));
    CHECK(doc.sidebar.extra.contains("sections") && doc.sidebar.extra["sections"].size() == 3);
    CHECK(doc.settings.maxDepth == 36 && !doc.settings.duplicates);
    CHECK(doc.settings.extra.value("closedCap", 0) == 50);
    CHECK(doc.closed.size() == 50);

    // The root split keeps its axis and its fractions to the digit.
    CHECK(window.root.kind == M::LayoutNode::Kind::Split);
    CHECK(window.root.axis == M::LayoutAxis::Row);
    CHECK(window.root.sizes.size() == 2 && near(window.root.sizes[0], 0.5614252531213936) &&
          near(window.root.sizes[1], 0.4385747468786064));

    // Two panes on screen. The left selects the Multiplex out of seven tabs,
    // the right its second of five, and the keyboard is on the right.
    const auto panes = M::layout_panes(window);
    CHECK(panes.size() == 2);
    if (panes.size() != 2) return;
    CHECK(panes[0].tabIds.size() == 7);
    CHECK_EQ(panes[0].tabIds[0], "hanabi:group/g1");
    CHECK_EQ(panes[0].tabIds[6], "s20");
    CHECK_EQ(panes[0].selected, "hanabi:group/g1");
    CHECK(panes[1].tabIds == std::vector<std::string>({"s1", "s2", "s3", "s4", "s5"}));
    CHECK_EQ(panes[1].selected, "s2");
    CHECK(M::layout_focused_pane(window) == 1);

    // Inside the Multiplex: its own row split, four tabs selecting the last
    // and five selecting the first.
    const M::LayoutNode* group = M::layout_find(window.root, "g1");
    CHECK(group != nullptr && group->kind == M::LayoutNode::Kind::Group);
    if (group == nullptr || group->children.empty()) return;
    CHECK_EQ(group->name, "Mock multiplex");
    CHECK(group->extra.value("lastFocus", "") == "p10");
    const M::LayoutNode& inner = group->children.front();
    CHECK(inner.kind == M::LayoutNode::Kind::Split && near(inner.sizes[0], 0.4685661788513864));
    CHECK(M::layout_nodes_of(window.root, M::LayoutNode::Kind::Panel).size() == 20);
    const auto cells = M::shell_cell_leaves(window.root);
    CHECK(cells.size() == 2);
    if (cells.size() == 2) {
        CHECK(cells[0]->children.size() == 4);
        CHECK_EQ(M::layout_selected_child(*cells[0])->item, "s9");
        CHECK(cells[1]->children.size() == 5);
        CHECK_EQ(M::layout_selected_child(*cells[1])->item, "s10");
    }
    // A stored title and theme come along, so the tab is readable before the
    // catalog answers, and after it refuses.
    CHECK(doc.item("s1") != nullptr && doc.item("s1")->extra.value("title", "") == "A stored title");
    CHECK(doc.item("s1") != nullptr && doc.item("s1")->extra.value("theme", "") == "Dracula");

    // And it survives this client's own store: save, load, same layout.
    const auto back = M::layout_document_from_json(M::layout_document_json(doc));
    CHECK(back.has_value());
    if (back) {
        const auto again = M::layout_panes(back->windows.front());
        CHECK(again.size() == 2 && again[0].tabIds == panes[0].tabIds &&
              again[1].selected == "s2");
        CHECK(back->closed.size() == 50 && back->sidebar.collapsed);
        CHECK(back->windows.front().info.frame &&
              near(back->windows.front().info.frame->width, 1710.0));
    }
}

static void test_a_bare_document_does_not_invent_a_sidebar() {
    const M::LayoutImport imported = M::layout_import_from_json(measured_document());
    CHECK(imported.document.has_value());
    // The window says it has a sidebar; nothing says how wide, or folded.
    CHECK(!imported.sidebarCollapsedStated && !imported.sidebarWidthStated);
    if (imported.document) CHECK(imported.document->windows.front().info.showsSidebar);
}

static json vocabulary_document() {
    json items{
        {"s1", {{"kind", "session"}, {"session", "s1"}, {"pinned", true}}},
        {"other:settings", {{"kind", "settings"}, {"title", "Settings"}}},
        {"other:metachat?q=room-1", {{"kind", "metachat"}, {"room", "room-1"}}},
        {"other:metachatview?q=home", {{"kind", "metachatView"}, {"view", "home"}}},
        {"other:calendar", {{"kind", "calendar"}}},
        {"other:welcome", {{"kind", "welcome"}}},
        {"other:agenttree", {{"kind", "unknown"}, {"key", "other:agenttree"}}},
        {"other:new", {{"kind", "unknown"}, {"key", "other:new"}}},
        {"new:abc", {{"kind", "new"}, {"uuid", "abc"}}},
        {"other:emptycell?q=cell-1", {{"kind", "emptyCell"}, {"uuid", "cell-1"}}},
        {"other:hologram?q=stage", {{"kind", "hologram"}, {"q", "stage"}}},
    };
    std::vector<json> children;
    int at = 1;
    for (const auto& [key, value] : items.items()) {
        (void)value;
        children.push_back(panel("p" + std::to_string(at++), key));
    }
    children.push_back(panel("p-missing", "s-not-in-items"));
    children.push_back(
        {{"type", "hologram"}, {"id", "mystery"}, {"stage", "main"}, {"children", json::array()}});
    children.push_back({{"type", "panel"}, {"id", "no-item"}});
    json window{{"type", "group"},
                {"id", "w1"},
                {"window", {{"frame", {10, 20, 900, 700}}, {"sidebar", true}}},
                {"child", {{"type", "split"},
                           {"id", "sp1"},
                           {"axis", "column"},
                           {"sizes", {0.25, 0.75}},
                           {"children", {strip("tb1", children, 0),
                                         strip("tb2", {panel("p-again", "s1")}, 0)}}}}};
    return {{"items", items},
            {"windows", {window}},
            {"settings", {{"allowDuplicateItems", true}}}};
}

static void test_every_kind_keeps_its_place() {
    const M::LayoutImport imported = M::layout_import_from_json(vocabulary_document());
    CHECK(imported.error.empty());
    CHECK(imported.document.has_value());
    if (!imported.document) return;
    const M::LayoutDocument& doc = *imported.document;
    const M::LayoutWindow& window = doc.windows.front();
    CHECK(window.root.axis == M::LayoutAxis::Column);  // a column stays a column
    const auto panes = M::layout_panes(window);
    CHECK(panes.size() == 2);
    if (panes.empty()) return;
    const std::vector<std::string>& tabs = panes[0].tabIds;
    const auto has = [&](const std::string& id) {
        return std::find(tabs.begin(), tabs.end(), id) != tabs.end();
    };
    CHECK(has("s1"));
    CHECK(has(M::surface_tab_id(M::Surface::Settings)));
    CHECK(has(M::surface_tab_id(M::Surface::Chat, "room-1")));
    CHECK(has(M::surface_tab_id(M::Surface::ChatView, "home")));
    CHECK(has(M::surface_tab_id(M::Surface::Calendar)));
    CHECK(has(M::surface_tab_id(M::Surface::Welcome)));
    // An `unknown` record whose key this build does know is that surface, and
    // a new-conversation tab with no id still opens a composer.
    CHECK(has(M::surface_tab_id(M::Surface::AgentTree)));
    CHECK(has("new:imported"));
    CHECK(has("new:abc"));
    CHECK(has("hanabi:empty/cell-1"));
    // A kind nobody here has heard of, a node of an unknown type, a panel
    // with no item, and a session missing from the item table all stay put.
    CHECK(has("hanabi:surface/hologram?q=stage"));
    CHECK(M::is_unknown_tab("hanabi:surface/hologram?q=stage"));
    CHECK(has("hanabi:unknown/mystery"));
    CHECK(has("hanabi:unknown/no-item"));
    CHECK(has("s-not-in-items"));
    CHECK(doc.item("s1") != nullptr && doc.item("s1")->pinned);
    CHECK(doc.settings.duplicates);

    // The unknowns survive this client's own store too. An imported unknown
    // node saved without its kind would make the whole store refuse to load,
    // which is the failure this round trip exists to catch.
    const auto back = M::layout_document_from_json(M::layout_document_json(doc));
    CHECK(back.has_value());
    if (back) {
        const auto again = M::layout_panes(back->windows.front());
        CHECK(!again.empty() && again[0].tabIds == tabs);
        const M::LayoutNode* mystery = M::layout_find(back->windows.front().root, "mystery");
        CHECK(mystery != nullptr && mystery->kind == M::LayoutNode::Kind::Unknown);
        if (mystery) CHECK(mystery->raw.value("stage", "") == "main");
    }
}

static void test_the_main_window_opens_and_the_rest_stay() {
    json source = measured_document();
    // A torn-off tab listed first, with no sidebar, ahead of the main window.
    json tearoff{{"type", "group"},
                 {"id", "w2"},
                 {"window", {{"focus", "tp1"}, {"frame", {200, 100, 800, 600}}, {"sidebar", false}}},
                 {"child", strip("tt1", {panel("tp1", "s30"), panel("tp2", "s31")}, 1)}};
    source["windows"] = json::array({tearoff, source["windows"][0]});
    const M::LayoutImport imported = M::layout_import_from_json(source);
    CHECK(imported.document.has_value());
    if (!imported.document) return;
    M::LayoutDocument doc = *imported.document;
    CHECK(doc.windows.size() == 2);
    CHECK_EQ(doc.activeWindow, "w1");  // the one with a sidebar opens
    CHECK_EQ(doc.windows[0].id, "w2");  // order is the file's, not ours
    CHECK(!doc.windows[0].info.showsSidebar);
    CHECK(doc.windows[0].info.frame && near(doc.windows[0].info.frame->x, 200.0));
    CHECK_EQ(M::layout_panes(doc.windows[0])[0].selected, "s31");

    // Drawing one window must not cost the other one its tabs, its frame or
    // its selection when this client's own store writes the document back.
    const auto back = M::layout_document_from_json(M::layout_document_json(doc));
    CHECK(back.has_value() && back->windows.size() == 2);
    if (back && back->windows.size() == 2) {
        CHECK_EQ(back->activeWindow, "w1");
        CHECK(back->windows[0].root.children.size() == 2);
        CHECK_EQ(M::layout_panes(back->windows[0])[0].selected, "s31");
    }
    // A file that names its active window is taken at its word.
    source["activeWindow"] = "w2";
    const M::LayoutImport named = M::layout_import_from_json(source);
    CHECK(named.document && named.document->activeWindow == "w2");
}

static void test_this_clients_own_spelling_imports_too() {
    M::LayoutDocument doc = M::empty_layout_document();
    M::layout_open(doc, "a");
    M::layout_open(doc, "b");
    doc.sidebar.collapsed = true;
    doc.sidebar.width = 320.0;
    const M::LayoutImport imported = M::layout_import_from_json(M::layout_document_json(doc));
    CHECK(imported.document.has_value());
    CHECK(imported.sidebarCollapsedStated && imported.sidebarWidthStated);
    if (imported.document)
        CHECK(M::layout_panes(*imported.document->live_window())[0].tabIds.size() == 2);
}

static void test_what_is_not_a_layout_says_so() {
    CHECK(M::layout_import_from_json(json::object()).error.find("not a layout") !=
          std::string::npos);
    CHECK(!M::layout_import_from_json(json{{"windows", json::array()}}).error.empty());
    CHECK(!M::layout_import_from_json(json{{"windows", "soon"}}).error.empty());
    const fs::path root = fs::temp_directory_path() / "hanabi-layout-import-test";
    fs::remove_all(root);
    fs::create_directories(root);
    CHECK(M::load_layout_import(root / "missing.json").error.find("does not exist") !=
          std::string::npos);
    { std::ofstream(root / "broken.json") << "{ not json"; }
    CHECK(M::load_layout_import(root / "broken.json").error.find("not valid JSON") !=
          std::string::npos);
    CHECK(!M::load_layout_import(root).error.empty());  // a directory isn't a file
    fs::remove_all(root);
}

static void test_the_source_file_is_never_written() {
    const fs::path root = fs::temp_directory_path() / "hanabi-layout-import-readonly";
    fs::remove_all(root);
    fs::create_directories(root / "theirs");
    fs::create_directories(root / "ours");
    const fs::path source = root / "theirs" / "layout.json";
    const std::string bytes = measured_document().dump(2) + "\n";
    { std::ofstream(source, std::ios::binary) << bytes; }
    // An old, exact modification time, so a rewrite can't hide inside the
    // clock's resolution.
    const auto then = fs::file_time_type::clock::now() - std::chrono::hours(49);
    fs::last_write_time(source, then);
    const auto stamped = fs::last_write_time(source);

    const M::LayoutImport imported = M::load_layout_import(source);
    CHECK(imported.document.has_value());
    if (!imported.document) return;
    // Everything this client does with an import afterwards: change it, save
    // it to its own store, save it again so the backup path runs too.
    M::LayoutDocument doc = *imported.document;
    M::layout_close(doc, "s2", "tab", true);
    M::layout_open(doc, "s99");
    doc.sidebar.width = 400.0;
    const fs::path own = root / "ours" / "layout-document.json";
    CHECK(M::save_layout_document(own, doc));
    CHECK(M::save_layout_document(own, doc));
    CHECK(M::load_layout_document(own).document.has_value());

    std::ifstream back(source, std::ios::binary);
    const std::string after((std::istreambuf_iterator<char>(back)),
                            std::istreambuf_iterator<char>());
    CHECK_EQ(after, bytes);
    CHECK(fs::last_write_time(source) == stamped);
    CHECK(!fs::exists(source.string() + ".bak"));
    CHECK(!fs::exists(source.string() + ".tmp"));
    fs::remove_all(root);
}

static void test_paths_read_the_way_a_reader_wrote_them() {
    CHECK_EQ(M::layout_file_selection("cli", "env", "settings").value, "cli");
    CHECK_EQ(M::layout_file_selection("", "env", "settings").value, "env");
    const auto fromFile = M::layout_file_selection("", "", "settings");
    CHECK_EQ(fromFile.value, "settings");
    CHECK(fromFile.fromSettings);
    CHECK(M::layout_file_selection("", "", "").value.empty());

    CHECK(M::layout_file_path("~/layouts/main.json", "/reader", "/elsewhere") ==
          fs::path("/reader/layouts/main.json"));
    CHECK(M::layout_file_path("~", "/reader", "/elsewhere") == fs::path("/reader"));
    // Another account's home isn't guessed at.
    CHECK(M::layout_file_path("~other/main.json", "/reader", "/base") ==
          fs::path("/base/~other/main.json"));
    CHECK(M::layout_file_path("main.json", "/reader", "/base") ==
          fs::path("/base/main.json"));
    CHECK(M::layout_file_path("/absolute/main.json", "/reader", "/base") ==
          fs::path("/absolute/main.json"));

    // One file under two spellings is one file, which is what keeps an import
    // from being this client's own store by way of a symlink.
    const fs::path root = fs::temp_directory_path() / "hanabi-layout-import-paths";
    fs::remove_all(root);
    fs::create_directories(root);
    { std::ofstream(root / "store.json") << "{}"; }
    std::error_code ec;
    fs::create_symlink(root / "store.json", root / "link.json", ec);
    if (!ec) CHECK(M::layout_same_file(root / "link.json", root / "store.json"));
    CHECK(M::layout_same_file(root / "store.json", root / "." / "store.json"));
    CHECK(!M::layout_same_file(root / "store.json", root / "other.json"));
    CHECK(M::layout_same_file(root / "gone.json", root / "gone.json"));
    fs::remove_all(root);
}

static void test_stored_themes_draw_their_filed_preset() {
    json doc = measured_document();
    doc["items"]["s2"]["theme"] = "Windows 95";
    doc["items"]["s3"]["theme"] = "Day";
    // A similar name is a different theme, not a spelling of this one.
    doc["items"]["s4"]["theme"] = "Tokyo Night";
    doc["items"]["other:settings"] = {{"kind", "settings"}, {"theme", "Day"}};
    const M::LayoutImport imported = M::layout_import_from_json(doc);
    CHECK(imported.document.has_value());
    if (!imported.document) return;
    const auto themes = M::imported_thread_themes(*imported.document);
    CHECK(themes.size() == 4);
    CHECK(themes.count("s2") && themes.at("s2") == "win95+light");
    CHECK(themes.count("s3") && themes.at("s3") == "light");
    CHECK(themes.at("s1") == "dracula+dark");
    CHECK(themes.at("s4") == "tokyo-night+dark");
    // Stored names stay on their items too.
    CHECK(imported.document->item("s1")->extra.value("theme", "") == "Dracula");
    CHECK(imported.document->item("s4")->extra.value("theme", "") == "Tokyo Night");
}

int main() {
    test_the_measured_layout_opens_as_it_was();
    test_a_bare_document_does_not_invent_a_sidebar();
    test_every_kind_keeps_its_place();
    test_the_main_window_opens_and_the_rest_stay();
    test_this_clients_own_spelling_imports_too();
    test_what_is_not_a_layout_says_so();
    test_the_source_file_is_never_written();
    test_paths_read_the_way_a_reader_wrote_them();
    test_stored_themes_draw_their_filed_preset();
    std::printf("%s\n", failures == 0 ? "OK" : "FAILED");
    return failures == 0 ? 0 : 1;
}
