#include <cstdio>
#include <string>

#include "../../src/ui/session_theme.h"
#include "../../src/ui/machine_theme.h"

namespace st = hanabi::session_theme;
namespace mt = hanabi::machine_theme;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

int main() {
    std::printf("=== test_session_theme ===\n");
    CHECK(st::parse("").inherits() && st::parse("inherit").inherits());
    CHECK(st::parse("dark").mode == "dark" && st::parse("dark").accent.empty());
    CHECK(st::parse("amber").accent == "amber" && st::parse("amber").mode.empty());
    CHECK(st::parse("light+green").mode == "light" && st::parse("light+green").accent == "green");
    CHECK(st::parse("green+light").mode == "light" && st::parse("green+light").accent == "green");
    for (const char* s : {"", "dark", "amber", "light+green"}) CHECK(st::serialize(st::parse(s)) == s);
    CHECK(st::serialize(st::parse("green+light")) == "light+green");

    const st::Choice none;
    CHECK(st::apply_pick(none, "dark") == st::parse("dark"));
    CHECK(st::apply_pick(st::parse("dark"), "amber") == st::parse("dark+amber"));
    CHECK(st::apply_pick(st::parse("dark+amber"), "light") == st::parse("light+amber"));
    CHECK(st::apply_pick(st::parse("dark+amber"), "accent-inherit") == st::parse("dark"));
    CHECK(st::apply_pick(st::parse("dark+amber"), "inherit").inherits());

    CHECK(st::action_id("dark") == "theme:dark");
    CHECK(st::picked_key("theme:amber") == std::string("amber"));
    CHECK(!st::picked_key("sound:off"));

    auto r = st::resolve(none, true, "violet");
    CHECK(r.light && r.accent == "violet" && !r.own);
    r = st::resolve(st::parse("dark"), true, "violet");
    CHECK(!r.light && r.accent == "violet" && r.own);
    r = st::resolve(st::parse("amber"), false, "violet");
    CHECK(!r.light && r.accent == "amber" && r.own);
    r = st::resolve(st::parse("light+green"), false, "violet");
    CHECK(r.light && r.accent == "green");

    CHECK(st::parse("win95").palette == "win95");
    CHECK(st::serialize(st::apply_pick(none, "win95")) == "win95+light");
    CHECK(st::resolve(st::parse("win95"), false, "violet").light);
    CHECK(st::apply_pick(st::parse("win95+light"), "dark") == st::parse("dark"));
    CHECK(st::label(st::parse("win95"), "") == "Theme: Windows 95");
    for (const auto& p : hanabi::theme_presets::kPresets) {
        const auto c = st::apply_pick(none, p.key);
        CHECK(st::parse(st::serialize(c)) == c);
        CHECK(st::resolve(c, true, "").palette ==
              (std::string(p.key) == "dark" || std::string(p.key) == "light"
                   ? std::string(p.key) : std::string(p.key)));
    }
    CHECK(st::serialize(st::apply_pick(none, "dracula")) == "dracula+dark");
    CHECK(!st::resolve(st::parse("dracula+dark"), true, "").light);
    CHECK(st::label(st::parse("tokyo-night+dark"), "") == "Theme: Tokyo Night");
    CHECK(st::label(none, "") == "Theme: Default");
    CHECK(st::label(st::parse("dark"), "") == "Theme: Dark");
    CHECK(st::label(st::parse("amber"), "Amber") == "Theme: Amber");
    CHECK(st::label(st::parse("light+amber"), "Amber") == "Theme: Light \xc2\xb7 Amber");
    // A machine's theme layers under a thread's own and over the app's.
    const std::map<std::string, std::string> assigned{
        {"linux-box", "dracula+dark"},
        {"shared-mac.local", "solarized-light+light"}};
    auto machine = mt::assignment_for({"linux-box"}, assigned);
    CHECK(machine && machine->machine == "linux-box");
    CHECK(mt::effective(none, machine) == st::parse("dracula+dark"));
    // A thread dressed by hand keeps its palette outright.
    CHECK(mt::effective(st::parse("win95+light"), machine) ==
          st::parse("win95+light"));
    CHECK(mt::effective(st::parse("light"), machine) == st::parse("light"));
    // An accent on its own rides over the machine's palette.
    CHECK(mt::effective(st::parse("amber"), machine) ==
          st::parse("dracula+dark+amber"));
    CHECK(mt::effective(none, std::nullopt).inherits());
    // The first attached machine with an assignment supplies the look,
    // so an unthemed helper joining first can't blank it.
    machine = mt::assignment_for({"box-7f3a", "shared-mac.local", "linux-box"},
                                 assigned);
    CHECK(machine && machine->machine == "shared-mac.local");
    CHECK(!mt::assignment_for({"box-7f3a"}, assigned));
    CHECK(!mt::assignment_for({}, assigned));
    // The marker names the themed box where there is one, and still
    // names a box where there isn't.
    CHECK(mt::marked_machine({"box-7f3a", "linux-box"}, assigned) == "linux-box");
    CHECK(mt::marked_machine({"box-7f3a"}, assigned) == "box-7f3a");
    CHECK(mt::marked_machine({}, assigned).empty());
    // Settings can outlive a preset, and a hand-edited file can name
    // anything at all.
    CHECK(mt::sanitized("dracula") == "dracula+dark");
    CHECK(mt::sanitized("solarized-light+dark") == "solarized-light+light");
    CHECK(mt::sanitized("no-such-theme").empty());
    CHECK(mt::sanitized("dracula+dark+chartreuse").empty());
    CHECK(mt::sanitized("gone-forever+dark").empty());
    CHECK(mt::sanitized("amber").empty());
    CHECK(mt::sanitized("") == "" && mt::sanitized("inherit").empty());
    CHECK(mt::sanitized("dark") == "dark" && mt::sanitized("light") == "light");
    CHECK(mt::label_for("") == "App theme");
    CHECK(mt::label_for("dracula+dark") == "Dracula");
    CHECK(mt::label_for("dark") == "Night");
    CHECK(mt::mark_from_key("swatch") == mt::Mark::Swatch);
    CHECK(mt::mark_from_key("off") == mt::Mark::Off);
    CHECK(mt::mark_from_key("artwork") == mt::Mark::Pill);
    // A sleeping themed box keeps its settings row.
    const auto known = mt::known({"linux-box", "box-7f3a", "linux-box", ""},
                                 assigned);
    CHECK(known.size() == 3 && known[0] == "box-7f3a" &&
          known[2] == "shared-mac.local");

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
