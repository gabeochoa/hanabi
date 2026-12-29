// A tab that is not a conversation: the id round trip, and the promise that
// no ordinary session id can be mistaken for one.
//
// The whole point of the reserved id is that the tab strip needs no new
// vocabulary -- a surface is a tab whose "session" is a scheme -- so the one
// thing that must hold is that the two id spaces never overlap.

#include <cstdio>
#include <string>

#include "../../src/core/surface_tabs.h"
#include "../../src/ecs/thread_model.h"
#include "../../src/ui/saved_views_codec.h"

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);       \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

int main() {
    namespace S = ecs::model;

    const std::string id = S::surface_tab_id(S::Surface::Settings);
    CHECK(id == "hanabi:surface/settings");
    CHECK(S::is_surface_tab(id));
    CHECK(S::is_settings_tab(id));
    CHECK(S::surface_of(id) == S::Surface::Settings);
    CHECK(std::string(S::surface_title(S::Surface::Settings)) == "Settings");
    CHECK(std::string(S::surface_name(S::Surface::Settings)) == "settings");

    // An ordinary session id, however it is spelled, is a conversation.
    for (const char* other : {"t2", "r8", "new1", "settings",
                              "surface/settings", "hanabi:surface",
                              "hanabi:surface/", ""}) {
        CHECK(!S::is_surface_tab(other));
        CHECK(!S::is_settings_tab(other));
    }

    // The whole vocabulary round trips, and the spellings a stored layout
    // may carry for a surface that already has a name read as that surface.
    for (const S::SurfaceDef& def : S::kSurfaceDefs) {
        CHECK(S::surface_of(S::surface_tab_id(def.surface)) == def.surface);
        CHECK(!S::surface_title(def.surface).empty());
    }
    CHECK(S::surface_of("hanabi:surface/briefing") == S::Surface::Briefing);
    CHECK(S::surface_of("hanabi:surface/agenttree") == S::Surface::AgentTree);

    // A payload makes two Spaces two tabs, and it survives the characters
    // that would end the value.
    const std::string space = S::surface_tab_id(S::Surface::Space, "a&b=c+d?e#f g%h");
    CHECK(space.find('&') == std::string::npos);
    CHECK(S::surface_ref_of(space)->payload == "a&b=c+d?e#f g%h");
    CHECK(S::surface_tab_id(S::Surface::Space, "") == "hanabi:surface/space");
    CHECK(S::surface_tab_id(S::Surface::Space, "one") !=
          S::surface_tab_id(S::Surface::Space, "two"));
    CHECK(S::decode_surface_payload(std::string(900, 'x')).size() == S::kMaxSurfacePayload);
    // The cap counts characters and stops on a boundary.
    std::string wide;
    for (int i = 0; i < 600; ++i) wide += "\xc3\xa9";
    CHECK(S::decode_surface_payload(S::encode_surface_payload(wide)).size() ==
          S::kMaxSurfacePayload * 2);

    // A kind this build does not know is still reserved: the loader must never
    // dial it as though it named a thread, and the pane says why it is blank.
    CHECK(S::is_surface_tab("hanabi:surface/hologram"));
    CHECK(!S::surface_of("hanabi:surface/hologram").has_value());
    CHECK(S::is_unknown_tab("hanabi:surface/hologram"));
    CHECK(S::panel_placeholder("hanabi:surface/hologram", true)->body ==
          "This part of your layout uses a newer format.");
    for (const char* reserved : {"new:3", "hanabi:group/group-1", "hanabi:empty/cell-1",
                                 "hanabi:unknown/node-1"})
        CHECK(S::is_reserved_tab(reserved));
    CHECK(S::reserved_tab_title("new:3") == "New Conversation");
    CHECK(S::panel_placeholder(S::surface_tab_id(S::Surface::Spaces), false)->title ==
          "Catalog unavailable");
    CHECK(!S::panel_placeholder(S::surface_tab_id(S::Surface::Spaces), true).has_value());

    // Presentation, tear-off and the shelf divider live on the surface, so no
    // entrance can forget them.
    CHECK(S::surface_presentation(S::Surface::Companion) == S::Presentation::OwnWindow);
    CHECK(!S::can_tear_off(S::surface_tab_id(S::Surface::Companion)));
    CHECK(S::can_tear_off(S::surface_tab_id(S::Surface::Calendar)));
    CHECK(S::can_tear_off("t2"));
    CHECK(!S::can_tear_off("hanabi:empty/cell-1"));
    CHECK(S::shelf_activation("taskBoard") == S::ShelfActivation::OpenPane);
    CHECK(S::shelf_activation("spaces") == S::ShelfActivation::OpenPane);
    CHECK(S::shelf_activation("calendar") == S::ShelfActivation::SelectAndSwapList);
    CHECK(S::shelf_activation("home") == S::ShelfActivation::CarveList);

    // A pane shelf names the reserved id it opens, and it round trips.
    hanabi::views::SavedView board;
    board.id = "automations";
    board.name = "Automations";
    board.scope = hanabi::views::Scope::Pane;
    board.surface = S::surface_tab_id(S::Surface::Automations);
    const auto read = hanabi::views::view_from_json(hanabi::views::to_json(board));
    CHECK(read && read->scope == hanabi::views::Scope::Pane && read->surface == board.surface);
    CHECK(!board.shows_threads());

    // The sidebar's age column, in the reference's ladder: now / Nm / Nh /
    // Nd, and days never roll over into weeks, months or a date.
    CHECK(S::sidebar_age(1000, 1000) == "now");
    CHECK(S::sidebar_age(1000, 1059) == "now");
    CHECK(S::sidebar_age(1000, 1060) == "1m");
    CHECK(S::sidebar_age(1000, 1000 + 59 * 60) == "59m");
    CHECK(S::sidebar_age(1000, 1000 + 3600) == "1h");
    CHECK(S::sidebar_age(1000, 1000 + 23 * 3600) == "23h");
    CHECK(S::sidebar_age(1000, 1000 + 86400) == "1d");
    CHECK(S::sidebar_age(1000, 1000 + 9 * 86400) == "9d");
    CHECK(S::sidebar_age(1000, 1000 + 412 * 86400) == "412d");
    // A clock ahead of this machine's is "now", never a dash or a negative.
    CHECK(S::sidebar_age(2000, 1000) == "now");
    CHECK(S::sidebar_age(0, 1000).empty());

    // A copy exists only where its state is a tab's own. Search and a web
    // page qualify; a conversation and a singleton board don't, however the
    // verb is reached.
    const std::string search = S::surface_tab_id(S::Surface::Search, "a&b");
    CHECK(S::can_duplicate_panel_tab(search));
    CHECK(S::can_duplicate_panel_tab(S::surface_tab_id(S::Surface::Browser, "notes")));
    CHECK(!S::can_duplicate_panel_tab("t2"));
    CHECK(!S::can_duplicate_panel_tab(S::surface_tab_id(S::Surface::Artifacts)));
    CHECK(!S::can_duplicate_panel_tab(S::surface_tab_id(S::Surface::Settings)));
    // Naming goes further, terminal kinds included, and stops at the tabs
    // that are the app's own places.
    CHECK(S::can_rename_panel_tab(S::surface_tab_id(S::Surface::Terminal)));
    CHECK(S::can_rename_panel_tab(S::surface_tab_id(S::Surface::Space, "one")));
    CHECK(S::can_rename_panel_tab("hanabi:group/group-1"));
    CHECK(!S::can_rename_panel_tab(S::surface_tab_id(S::Surface::Settings)));
    CHECK(!S::can_rename_panel_tab("t2"));
    CHECK(!S::can_rename_panel_tab("hanabi:empty/cell-1"));

    // The copy number rides after the payload, so the query an older build
    // reads is still the query, ampersand and all.
    const std::string copy = S::panel_copy_id(search, 2);
    CHECK(S::surface_ref_of(copy)->payload == "a&b");
    CHECK(S::panel_copy_number(copy) == 2);
    CHECK(S::panel_tab_without_copy(copy) == search);
    CHECK(S::panel_copy_id(copy, 3) == S::panel_copy_id(search, 3));
    CHECK(S::panel_copy_number(S::surface_tab_id(S::Surface::Search)) == 1);
    CHECK(S::panel_copy_number(search + "&copy=0") == 1);
    CHECK(S::panel_copy_number(search + "&copy=x") == 1);
    CHECK(S::panel_copy_number(search + "&copy=12345") == 1);
    // Closed tabs count as taken when the caller passes them, which is how a
    // reopen never meets a live copy holding its id.
    CHECK(S::fresh_panel_copy_id(search, {search, copy}) == S::panel_copy_id(search, 3));
    CHECK(S::surface_ref_of(S::panel_copy_id(S::surface_tab_id(S::Surface::Search), 2))
              ->payload.empty());

    // A typed name is trimmed and bounded by characters; controls and an
    // empty field aren't names.
    CHECK(S::clean_tab_name("  Release notes\t") == std::optional<std::string>("Release notes"));
    CHECK(!S::clean_tab_name("   "));
    CHECK(!S::clean_tab_name("a\nb"));
    CHECK(!S::clean_tab_name(std::string(61, 'x')));
    std::string accented;
    for (int i = 0; i < 60; ++i) accented += "\xc3\xa9";
    CHECK(S::clean_tab_name(accented).has_value());

    if (failures == 0) std::printf("OK\n");
    return failures == 0 ? 0 : 1;
}
