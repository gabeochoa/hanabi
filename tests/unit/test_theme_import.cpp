// A VS Code theme mapped onto eleven slots, with the losses named.
//
// The fixture is sparse the way real themes are: comments, a trailing
// comma, a transparent focus border, a translucent selection, and no
// warning or danger anywhere. These checks hold the mapping to the keys
// it claims, the report to the gaps it should own, and the resolved
// palette to readable inks even when the file's own text isn't.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "../../src/core/theme_file.h"
#include "../../src/ui/theme.h"

namespace tf = hanabi::theme_file;
namespace it = hanabi::imported_themes;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

static bool holds(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}
static bool any_holds(const std::vector<std::string>& lines,
                      const std::string& part) {
    for (const std::string& line : lines)
        if (holds(line, part)) return true;
    return false;
}

int main() {
    std::printf("=== test_theme_import ===\n");
    const auto read = tf::read_theme_file(
        "tests/fixtures/themes/orchard-dusk-color-theme.json");
    CHECK(read.theme.has_value());
    if (!read.theme) return 1;
    const it::Theme& t = *read.theme;
    CHECK(t.name == "Orchard Dusk" && t.origin == "VS Code");
    CHECK(it::hex_of(t.slots[0].rgb) == "#17141F");
    CHECK(t.slots[0].from == "editor.background");
    CHECK(t.slots[1].from == "sideBar.background");
    // The selection was 40% violet, so the bubble is that violet over the
    // canvas rather than the saturated colour on its own.
    CHECK(t.slots[2].from == "editor.selectionBackground");
    CHECK(it::hex_of(t.slots[2].rgb) != "#6D4AC8");
    CHECK(t.slots[2].rgb[0] > t.slots[0].rgb[0]);
    // A transparent focus border is absent, not black.
    CHECK(t.slots[4].from == "button.background");
    CHECK(it::hex_of(t.slots[4].rgb) == "#8B6FE8");
    // The exact keyword scope beats keyword.control, whatever the order.
    CHECK(t.slots[5].from == "the keyword token");
    CHECK(it::hex_of(t.slots[5].rgb) == "#FF9E64");
    CHECK(t.slots[6].from == "terminal.ansiGreen");
    // The gaps say what filled them.
    CHECK(!t.slots[7].from_file && holds(t.slots[7].from, "Night's warning"));
    CHECK(!t.slots[8].from_file && holds(t.slots[8].from, "Night's danger"));
    CHECK(t.mapped() == 9);
    CHECK(any_holds(t.not_carried, "editor colours of 20"));
    CHECK(any_holds(t.not_carried, "6 token rules"));
    CHECK(any_holds(t.not_carried, "Semantic token colours"));
    CHECK(any_holds(t.not_carried, "Italic and bold"));

    // Export and back: the slots travel exactly and a filled-in danger
    // doesn't get laundered into something the first file said.
    const std::string exported = tf::export_text(t);
    const auto again = tf::read_theme_text(exported, "elsewhere");
    CHECK(again.theme.has_value());
    if (again.theme) {
        CHECK(again.theme->name == "Orchard Dusk");
        CHECK(again.theme->origin == "Hanabi");
        for (std::size_t i = 0; i < t.slots.size(); ++i)
            CHECK(it::hex_of(again.theme->slots[i].rgb) ==
                  it::hex_of(t.slots[i].rgb));
        CHECK(again.theme->mapped() == 9);
        CHECK(holds(again.theme->slots[8].from, "not in the file"));
        CHECK(again.theme->not_carried.size() == t.not_carried.size());
    }
    CHECK(tf::export_filename(t) == "orchard-dusk.hanabi-theme.json");

    // Includes: the child wins key by key, and the report names the file
    // it stood on. A circle and a missing include refuse in words.
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "hanabi-theme-import-test";
    std::filesystem::create_directories(dir);
    {
        std::ofstream(dir / "base.json")
            << R"({"name":"Base","type":"dark","colors":{)"
            << R"("editor.background":"#101010","editor.foreground":"#EEEEEE",)"
            << R"("sideBar.background":"#181818"}})";
        std::ofstream(dir / "child-color-theme.json")
            << R"({"name":"Child","include":"base.json","colors":{)"
            << R"("editor.background":"#202030"}})";
        std::ofstream(dir / "loop.json")
            << R"({"include":"loop.json","colors":{"editor.background":"#000000"}})";
        std::ofstream(dir / "gone.json")
            << R"({"include":"nowhere.json","colors":{"editor.background":"#000000"}})";
    }
    const auto child = tf::read_theme_file((dir / "child-color-theme.json").string());
    CHECK(child.theme.has_value());
    if (child.theme) {
        CHECK(child.theme->name == "Child");
        CHECK(it::hex_of(child.theme->slots[0].rgb) == "#202030");
        CHECK(it::hex_of(child.theme->slots[1].rgb) == "#181818");
        CHECK(any_holds(child.theme->not_carried, "base.json"));
    }
    CHECK(holds(tf::read_theme_file((dir / "loop.json").string()).error,
                "circle"));
    CHECK(holds(tf::read_theme_file((dir / "gone.json").string()).error,
                "nowhere.json"));

    // Refusals name the problem, and a settings file isn't a theme.
    CHECK(!tf::read_theme_text("not json", "x").theme);
    CHECK(!tf::read_theme_text(R"({"theme":"dark"})", "x").theme);
    CHECK(!tf::read_theme_text(R"({"colors":{}})", "x").theme);
    // Short hex, an unreadable value counted, and a light fallback.
    const auto sparse = tf::read_theme_text(
        R"({"type":"light","colors":{"editor.background":"#FFF","editor.foreground":"red"}})",
        "Sparse");
    CHECK(sparse.theme.has_value());
    if (sparse.theme) {
        CHECK(!sparse.theme->dark());
        CHECK(holds(sparse.theme->slots[9].from, "Day's text"));
        CHECK(any_holds(sparse.theme->not_carried, "wasn't hex"));
    }

    // Filename routing: a theme by name anywhere, plain JSON only where
    // the reader asked for one.
    CHECK(it::theme_filename("/tmp/x-color-theme.json"));
    CHECK(it::theme_filename("/tmp/x.hanabi-theme.json"));
    CHECK(!it::theme_filename("/tmp/notes.json"));
    CHECK(it::json_filename("/tmp/notes.JSON"));
    CHECK(tf::slug("Orchard Dusk!") == "orchard-dusk");
    CHECK(tf::slug("") == "imported-theme");

    // Through the tokens: an imported theme whose text can't be read on
    // its canvas still draws readable inks, because every role corrects
    // for the ground under it. And a reimport under the same name reaches
    // the cache.
    it::Theme murky = t;
    murky.id = "orchard-dusk";
    murky.slots[9].rgb = murky.slots[0].rgb;
    theme::set_imported_themes({murky});
    CHECK(theme::knows_theme("imported:orchard-dusk"));
    const theme::Tokens& tokens = theme::tokens_for("imported:orchard-dusk");
    CHECK(theme::color::contrast(tokens.resolved.roles.tab_ink,
                                  tokens.resolved.roles.tab) >= 4.5);
    CHECK(theme::color::contrast(tokens.resolved.roles.bot_ink,
                                  tokens.resolved.roles.bot) >= 4.5);
    CHECK(theme::look_for_choice("imported:orchard-dusk", false).preset ==
          "imported:orchard-dusk");
    it::Theme edited = murky;
    edited.slots[0].rgb = {0.1, 0.2, 0.3};
    theme::set_imported_themes({edited});
    CHECK(theme::tokens_for("imported:orchard-dusk").window_bg.b == 77);
    theme::set_imported_themes({});
    CHECK(!theme::knows_theme("imported:orchard-dusk"));

    if (failures == 0) std::printf("OK test_theme_import\n");
    return failures == 0 ? 0 : 1;
}
