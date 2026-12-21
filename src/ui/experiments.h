#pragma once

// The experiment registry (parity ST-03).
//
// The reference has 85 switches and most of them gate element-card looks
// Hanabi does not draw. Copying the list would ship a Labs pane full of
// switches that move nothing, so this registry starts with what is true:
// the experiments Hanabi actually has, the rest of the reference's
// defaults-on cases registered as not built, and the two switches the web
// owns. A lane that lands something risky adds its case here in the same commit as the
// call site, and scripts/check_experiments.py refuses a live case whose
// call site it cannot find -- which is worth more than any single switch.
//
// Availability, grouping and the stored key are separate claims. The key
// comes from the case rather than the pane, so re-filing a switch from
// Labs to Debug cannot reset a reader. A not-built case is hidden rather
// than greyed, because a greyed row promises a choice nobody has; Debug's
// diagnostics still list it, kept gates included.

#include <array>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::experiments {

enum class Availability { Live, NotBuilt, Unavailable };
enum class Place { Labs, Debug, Web };

struct Case {
    const char* key;      // the stored key, stable across panes and labels
    const char* title;
    const char* detail;
    bool defaultOn = false;
    Availability availability = Availability::Live;
    Place place = Place::Labs;
    // The web's Settings > Experiments slug, when the web owns the switch.
    // A followed case draws no toggle here: turning it on is the web's job,
    // and the web also runs the row's setup.
    const char* webSlug = "";
    // What a live case's call site looks like in source, for the gate that
    // keeps a dead switch from shipping. Empty for a case with no feature.
    const char* callSite = "";
};

inline constexpr std::array<Case, 10> kCases{{
    {"sendChords", "Send chords",
     "Modifier chords that queue or send a message now while a turn runs.",
     false, Availability::Live, Place::Labs, "", "get_send_chords()"},
    {"nodePickerKinds", "Node picker kinds", "Kinds in the node picker.",
     true, Availability::Live, Place::Labs, "", "get_node_picker_kinds()"},
    {"elementTableTools", "Element table tools",
     "Sort, filter and copy on every element table, whatever the card asked for.",
     false, Availability::Live, Place::Labs, "", "get_element_table_tools()"},
    // On until a reader says otherwise, which is a deliberate step away
    // from the reference: its gate also switches small panes to cards, so
    // a fresh install there has something to opt into, while here the gate
    // only arms a gesture and draws nothing until that gesture zooms. A
    // pinch somebody just makes has to work without a trip to Labs first.
    // Only an absent choice moves, so a stored off still wins.
    {"pinchPaneZoom", "Pinch to zoom into panes",
     "Pinch out on a pane to zoom one level down the layout, pinch in to step out, Escape to step out too.",
     true, Availability::Live, Place::Labs, "", "pane_zoom_enabled()"},
    // The rest of the reference's defaults-on four. None of these features
    // exists here, so none of them draws a switch; the cases are registered
    // so the lane that builds one inherits its key and its default instead
    // of inventing both. Restart to Update belongs to a distribution Hanabi
    // does not have, and a local terminal is a decision before it is a
    // switch.
    {"threadShaders", "Thread shaders", "A shader behind each thread.",
     true, Availability::NotBuilt, Place::Labs},
    {"managedUpdateRestart", "Restart to Update",
     "Managed updates, which are not how Hanabi ships.",
     true, Availability::Unavailable, Place::Labs},
    {"localTerminal", "Local terminal", "A terminal on this Mac.",
     true, Availability::NotBuilt, Place::Labs},
    {"hitTargetOverlay", "Hit-target overlay",
     "Every hit target, drawn over the window.",
     false, Availability::NotBuilt, Place::Debug},
    {"chiefOfStaff", "Chief of Staff",
     "The web's Chief of Staff. Hanabi has no Chief of Staff surface yet.",
     false, Availability::NotBuilt, Place::Web, "chief-of-staff"},
    {"showQrCode", "Show QR code",
     "A QR code beside a copied session link. Hanabi does not draw one yet.",
     false, Availability::NotBuilt, Place::Web, "show-qr-code"},
}};

inline const Case* find(std::string_view key) {
    for (const Case& c : kCases)
        if (key == c.key) return &c;
    return nullptr;
}

// A case a pane draws a toggle for: live, and this Mac's to move.
inline bool drawn_as_switch(const Case& c, Place place) {
    return c.availability == Availability::Live && c.place == place &&
           std::string_view(c.webSlug).empty();
}

inline std::vector<const Case*> switches_in(Place place) {
    std::vector<const Case*> out;
    for (const Case& c : kCases)
        if (drawn_as_switch(c, place)) out.push_back(&c);
    return out;
}

inline std::vector<const Case*> web_cases() {
    std::vector<const Case*> out;
    for (const Case& c : kCases)
        if (!std::string_view(c.webSlug).empty()) out.push_back(&c);
    return out;
}

// What the app obeys. A case with no feature is off whatever is stored, so
// a stored true left by a future build cannot turn on a missing surface.
inline bool effective(const Case& c, std::optional<bool> stored) {
    if (c.availability != Availability::Live) return false;
    return stored.value_or(c.defaultOn);
}

inline constexpr const char* availability_label(Availability a) {
    switch (a) {
        case Availability::Live: return "live";
        case Availability::NotBuilt: return "not built";
        case Availability::Unavailable: return "unavailable";
    }
    return "not built";
}

// ── What the web last said ───────────────────────────────────────────────
//
// Three states, because launch before any read must say unknown rather
// than unsupported, and a failed read must change nothing: a network blip
// is not a reason to switch a feature off, or on.
enum class Reading { NotYet, Read, Failed };

struct WebState {
    Reading reading = Reading::NotYet;
    std::set<std::string> offered;                 // slugs the catalog offers this account
    std::map<std::string, bool> stored;            // gateOverrides, booleans only
    std::map<std::string, std::string> cardPaths;  // slug -> path in the web's Settings

    // Offered to this account, and switched on. A row the catalog leaves
    // out is off whatever the person stored, because the catalog is where
    // the Gatekeeper and the kill switch were already applied.
    bool is_on(std::string_view slug) const {
        if (offered.count(std::string(slug)) == 0) return false;
        const auto at = stored.find(std::string(slug));
        return at != stored.end() && at->second;
    }
    std::optional<bool> supported(std::string_view slug) const {
        if (reading != Reading::Read) return std::nullopt;
        return offered.count(std::string(slug)) != 0;
    }
};

// The one copy: the driver writes it, Settings reads it.
inline WebState& web_state() {
    static WebState state;
    return state;
}

}  // namespace hanabi::experiments
