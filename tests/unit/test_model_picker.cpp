// The reader's curation of somebody else's model menu (ui/model_picker.h):
// search across providers, favourites and hidden models kept per provider,
// and the chords that walk what is drawn.

#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ui/model_picker.h"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

using namespace hanabi::model_picker;

static std::vector<Candidate> menu() {
    return {
        {"harness:journal", "journal", "bramble-fast", "Bramble Fast", true},
        {"harness:journal", "journal", "bramble-deep", "Bramble Deep", false},
        {"harness:journal", "journal", "shared-1", "Shared One", false},
        {"harness:pi", "Pi", "cinder-quick", "Cinder Quick", true},
        {"harness:pi", "Pi", "shared-1", "Shared One", false},
        {"provider:desk", "Desk", "bramble-local", "Bramble Local", false},
    };
}

static std::vector<std::string> drawn(const Results& r) {
    std::vector<std::string> out;
    for (const auto& s : r.sections)
        for (const auto& row : s.rows)
            out.push_back(s.title + "/" + row.model.id + "/" +
                          std::to_string(row.jump));
    return out;
}

int main() {
    Preferences prefs;
    toggle_favourite(prefs, "harness:journal", "bramble-deep");
    toggle_favourite(prefs, "harness:journal", "shared-1");
    toggle_favourite(prefs, "provider:desk", "bramble-local");
    toggle_hidden(prefs, "harness:pi", "cinder-quick");

    // The same key under two providers is two choices: starring journal's
    // Shared One leaves Pi's alone.
    CHECK(is_favourite(prefs, "harness:journal", "shared-1"));
    CHECK(!is_favourite(prefs, "harness:pi", "shared-1"));

    // Favourites keep starred order within a provider, not menu order.
    const auto pinned = favourites(menu(), prefs);
    CHECK(pinned.size() == 3);
    CHECK(pinned[0].model.id == "bramble-deep");
    CHECK(pinned[1].model.id == "shared-1");
    CHECK(pinned[2].model.provider == "provider:desk");

    // A query crosses providers and says whose each row is; favourites lead
    // their section and digit hints follow the drawn order.
    const auto bramble = search(menu(), prefs, "bramble", "", 12);
    CHECK((drawn(bramble) == std::vector<std::string>{
                                 "journal/bramble-deep/1",
                                 "journal/bramble-fast/2",
                                 "Desk/bramble-local/3"}));
    CHECK(bramble.left_out == 0);

    // Every word has to land somewhere, and the provider is searchable.
    CHECK(search(menu(), prefs, "pi shared", "", 12).sections.size() == 1);
    CHECK(search(menu(), prefs, "bramble nowhere", "", 12).sections.empty());
    CHECK(search(menu(), prefs, "  BRAMBLE  ", "", 12).sections.size() == 2);

    // Search finds a hidden model in its own section, with no digit hint,
    // because a chord must never pick something the reader put away.
    const auto cinder = search(menu(), prefs, "cinder", "", 12);
    CHECK((drawn(cinder) ==
           std::vector<std::string>{"Hidden/cinder-quick/0"}));
    CHECK(cinder.sections[0].rows[0].hidden);

    // A provider filter with no query is that provider's list.
    CHECK((drawn(search(menu(), prefs, "", "harness:pi", 12)) ==
           std::vector<std::string>{"Pi/shared-1/1", "Hidden/cinder-quick/0"}));

    // The cap drops rows and counts them instead of pretending the menu
    // ended there.
    const auto capped = search(menu(), prefs, "", "", 2);
    CHECK(drawn(capped).size() == 2);
    CHECK(capped.left_out == 4);

    // Hiding a favourite suppresses it without forgetting the star.
    toggle_hidden(prefs, "harness:journal", "bramble-deep");
    CHECK(favourites(menu(), prefs).size() == 2);
    toggle_hidden(prefs, "harness:journal", "bramble-deep");
    CHECK(favourites(menu(), prefs).size() == 3);

    // A model the menu dropped keeps its preference but earns no row.
    toggle_favourite(prefs, "harness:journal", "retired-1");
    CHECK(favourites(menu(), prefs).size() == 3);
    CHECK(is_favourite(prefs, "harness:journal", "retired-1"));

    // Unstarring the last thing a provider held leaves no empty entry.
    toggle_favourite(prefs, "provider:desk", "bramble-local");
    CHECK(prefs.count("provider:desk") == 0);

    // Provider chords cycle through every provider and back to all of them,
    // both ways, and a filter the menu no longer has starts from all.
    const std::vector<std::string> providers{"a", "b"};
    CHECK(step_provider(providers, "", 1) == "a");
    CHECK(step_provider(providers, "a", 1) == "b");
    CHECK(step_provider(providers, "b", 1) == "");
    CHECK(step_provider(providers, "", -1) == "b");
    CHECK(step_provider(providers, "gone", 1) == "a");
    CHECK(step_provider({}, "", 1) == "");

    // Digit hints stop at nine however long the list is.
    std::vector<Candidate> many;
    for (int i = 0; i < 12; ++i)
        many.push_back({"p", "P", "m" + std::to_string(i),
                        "Model " + std::to_string(i), false});
    const auto all = search(many, Preferences{}, "", "", 20);
    CHECK(all.sections[0].rows[8].jump == 9);
    CHECK(all.sections[0].rows[9].jump == 0);

    std::printf(g_failures == 0 ? "model_picker: all checks passed\n"
                                : "model_picker: %d failures\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
