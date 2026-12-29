#include <cstdio>
#include <ctime>
#include <string>

#include "../../src/ui/snooze_menu.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace sm = hanabi::snooze_menu;
namespace sp = hanabi::snooze_presets;
namespace sc = hanabi::snooze_choices;

static std::tm utc_local(std::int64_t at) {
    std::tm out{};
    const std::time_t t = static_cast<std::time_t>(at);
    gmtime_r(&t, &out);
    return out;
}
static std::int64_t utc_from_local(std::tm local) { return static_cast<std::int64_t>(timegm(&local)); }

int main() {
    std::printf("=== test_snooze_menu ===\n");
    const sp::LocalCalendar utc{utc_local, utc_from_local};
    const std::int64_t now = 1789700000;

    CHECK(sm::parse("unsnooze") && !sm::parse("unsnooze")->until);
    CHECK(sm::parse("snooze:1789703600") && *sm::parse("snooze:1789703600")->until == 1789703600);
    CHECK(!sm::parse("snooze:"));
    CHECK(!sm::parse("snooze:12a"));
    CHECK(!sm::parse("snooze"));
    CHECK(!sm::parse("mute"));
    CHECK(!sm::parse(""));
    CHECK(sm::leaf_id(42) == "snooze:42");

    const auto presets = sc::defaults();
    {
        // The defaults in the reader's grammar offer exactly what the
        // fixed presets offered, then this Mac's own snooze.
        const auto m = sm::item({}, presets, now, "row_menu_snooze", false,
                                false, false, utc);
        CHECK(m.label == "Snooze" && m.action_id == "snooze" && !m.disabled);
        const auto opts = sp::options(now, utc);
        CHECK(m.children.size() == opts.size() + 2);
        for (std::size_t i = 0; i < opts.size(); ++i) {
            CHECK(m.children[i].action_id == sm::leaf_id(opts[i].until));
            CHECK(m.children[i].label == sp::option_text(opts[i], now, utc));
            CHECK(!m.children[i].disabled);
            const auto pick = sm::parse(m.children[i].action_id);
            CHECK(pick && pick->kind == sm::Pick::Kind::Timed &&
                  pick->until && *pick->until == opts[i].until);
        }
        CHECK(m.children[opts.size()].separator);
        const auto& local = m.children.back();
        CHECK(local.label == "Indefinitely \xe2\x80\x94 this Mac only");
        CHECK(local.debug_name == "row_menu_snooze_indefinite");
        const auto pick = sm::parse(local.action_id);
        CHECK(pick && pick->kind == sm::Pick::Kind::Indefinite && !pick->until);
        const auto later = sm::item({}, presets, now + 3600, "row_menu_snooze",
                                    false, false, false, utc);
        CHECK(later.children.front().action_id != m.children.front().action_id);
    }
    {
        // A server this client cannot reach stills the timed rows only.
        const auto m = sm::item({}, presets, now, "tab_menu_snooze", true,
                                false, true, utc);
        CHECK(!m.disabled);
        for (const auto& leaf : m.children)
            CHECK(leaf.disabled ==
                  (leaf.action_id != sm::kIndefiniteId));
        // A write in flight stills everything.
        const auto busy = sm::item({}, presets, now, "tab_menu_snooze", false,
                                   true, true, utc);
        CHECK(busy.disabled);
        for (const auto& leaf : busy.children) CHECK(leaf.disabled);
    }
    {
        // The reader's own list, including no list at all.
        const std::vector<sc::Preset> mine{{"Standup", "monday 9am"}};
        const auto m = sm::item({}, mine, now, "row_menu_snooze", false,
                                false, false, utc);
        CHECK(m.children.size() == 3);
        CHECK(m.children[0].label.rfind("Standup \xe2\x80\x94 ", 0) == 0);
        CHECK(m.children[0].debug_name == "row_menu_snooze_standup");
        const auto none = sm::item({}, {}, now, "row_menu_snooze", false,
                                   false, false, utc);
        CHECK(none.children.size() == 1 &&
              none.children[0].action_id == sm::kIndefiniteId);
    }
    {
        const auto m = sm::item({true, now + 7200}, presets, now,
                                "row_menu_snooze", false, false, false, utc);
        CHECK(m.children.empty() && m.action_id == "unsnooze" && !m.disabled);
        CHECK(m.label == sp::snoozed_until_text(now + 7200, now, utc));
        // Clearing a timed snooze is a server write, so it waits.
        CHECK(sm::item({true, now + 7200}, presets, now, "row_menu_snooze",
                       true, false, false, utc).disabled);
        const auto local = sm::item({true, std::nullopt}, presets, now,
                                    "row_menu_snooze", true, false, false, utc);
        CHECK(local.label == "Snoozed indefinitely on this Mac");
        CHECK(local.children.empty() && local.action_id == "unsnooze");
        CHECK(!local.disabled);
    }
    {
        CHECK(!sm::active_until(std::nullopt, now));
        CHECK(!sm::active_until(std::optional<std::int64_t>(now), now));
        CHECK(sm::active_until(std::optional<std::int64_t>(now + 1), now) &&
              *sm::active_until(std::optional<std::int64_t>(now + 1), now) == now + 1);
        // Not parked, whatever woke it, offers the snooze again.
        const auto woke = sm::item({false, now - 60}, presets, now,
                                   "row_menu_snooze", false, false, false, utc);
        CHECK(woke.label == "Snooze" && !woke.children.empty());
    }

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
