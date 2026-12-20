#pragma once

// The choices the web app keeps on the account, and the merge that must not
// destroy them (parity ST-02 / WR-19).
//
//   GET /api/user/preferences -> { exists, preferences, synced }
//   PUT /api/user/preferences <- { <top-level key>: <whole value>, ... }
//
// Two facts shape everything here, and both have bitten the reference:
//
//  1. `synced` is the document to read. `preferences` is the same document
//     with defaults filled in, which collapses "never chose" into "chose the
//     default". A field absent from `synced` is a choice nobody made, and
//     materialising one from this Mac's default would record it anyway --
//     a fresh install could turn the web's finished-turn banner on.
//  2. A PUT shallow-merges at the top level only. Naming `notifications`
//     replaces that object whole, so a write that carries only the field it
//     moved silently clears every other field, including ones this build
//     has never heard of. The reference cleared five web choices that way,
//     twice, as the web added fields.
//
// So this file is a pure merge over the JSON as read: a body is built from
// the fresh document, the object being written rides whole, and only the
// fields a person actually moved on this Mac differ. Nothing here knows
// about Settings or the network; the driver (ecs/synced_preferences_driver.h)
// owns when to read and write, and it re-reads immediately before a write
// because the document it adopted at launch may be stale.
//
// Which keys Hanabi moves is deliberately the subset it has a surface for:
// the chime and the finished banner under `notifications`, and the sidebar
// sort order under `listView`, in the spellings the two clients share. The
// follow-up mode, Pins in their own section, the compaction boundary and
// the launch default parse here so their lanes land on a tested merge
// rather than a second one; no row claims them until a surface does.

#include <optional>
#include <string>
#include <string_view>

#include "../../vendor/nlohmann/json.hpp"

namespace api::synced {

using json = nlohmann::json;

inline constexpr const char* kNotificationsKey = "notifications";
inline constexpr const char* kListViewKey = "listView";
inline constexpr const char* kFollowUpKey = "busyFollowups";
inline constexpr const char* kFollowUpChosenKey = "busyFollowupsChosen";
inline constexpr const char* kAutocompactKey = "autocompactPct";
inline constexpr const char* kGateOverridesKey = "gateOverrides";

// The tone named when the chime has to go on and the account never carried
// one: the server's own fallback id, so a Mac switch and a web switch land
// on the same sound.
inline constexpr const char* kDefaultSoundId = "two-tone";
// The quieter of the two "notify" levels. Turning a switch on here must not
// make the web louder than the person asked for.
inline constexpr const char* kDefaultTurnComplete = "background";

// One answer from the route. `doc` is `synced` exactly as held -- sparse,
// unknown fields included -- and empty when the person has no row.
struct Read {
    bool exists = false;
    json doc = json::object();
};

// Null when the body is not the route's shape: a login page or a proxy error
// must not read as "this person chose nothing", because that reading is what
// licenses a write.
inline std::optional<Read> parse_read(const std::string& body) {
    const json root = json::parse(body, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) return std::nullopt;
    Read out;
    if (root.contains("synced") && root["synced"].is_object()) {
        out.exists = true;
        out.doc = root["synced"];
        return out;
    }
    if (root.contains("exists") && root["exists"].is_boolean()) {
        out.exists = root["exists"].get<bool>();
        return out;
    }
    return std::nullopt;
}

// A top-level object as held, or null when it is present in a shape this
// build does not know. Absent is an empty object -- nothing was chosen --
// while a string or a list where an object belongs is a document a write
// must not replace with its own guess.
inline std::optional<json> held_object(const json& doc, const char* key) {
    if (!doc.is_object() || !doc.contains(key)) return json::object();
    if (!doc[key].is_object()) return std::nullopt;
    return doc[key];
}

inline std::optional<std::string> held_string(const json& object, const char* key) {
    if (!object.is_object() || !object.contains(key) || !object[key].is_string())
        return std::nullopt;
    return object[key].get<std::string>();
}

inline std::optional<bool> held_bool(const json& object, const char* key) {
    if (!object.is_object() || !object.contains(key) || !object[key].is_boolean())
        return std::nullopt;
    return object[key].get<bool>();
}

// ── Notifications ────────────────────────────────────────────────────────
//
// `sound` is "off" or a completion-sound catalog id, and it maps to the
// chime rather than to Play a sound: the account's tone is the sound a
// finished run makes, while whether a banner itself carries one is this
// Mac's business. `turnComplete` is "off" / "background" / "open" -- two
// ways of saying notify, and a write never flattens the distinction.

struct NotificationChoices {
    std::optional<bool> chime;     // null: never chose
    std::optional<bool> finished;  // null: never chose
};

inline NotificationChoices notification_choices(const json& doc) {
    NotificationChoices out;
    const auto held = held_object(doc, kNotificationsKey);
    if (!held) return out;
    if (const auto sound = held_string(*held, "sound")) out.chime = *sound != "off";
    if (const auto level = held_string(*held, "turnComplete"))
        out.finished = *level != "off";
    return out;
}

// Turning the chime on restores the tone the account already carried, so a
// Mac switch cannot replace a tone picked on the web with a fallback.
inline std::string sound_value(bool on, const std::optional<std::string>& held) {
    if (!on) return "off";
    if (held && *held != "off" && !held->empty()) return *held;
    return kDefaultSoundId;
}

// The same rule for the level: on restores "background" or "open", whichever
// the account held, rather than choosing between them here.
inline std::string turn_complete_value(bool on,
                                       const std::optional<std::string>& held) {
    if (!on) return "off";
    if (held && (*held == "background" || *held == "open")) return *held;
    return kDefaultTurnComplete;
}

// The PUT body for the switches a person moved here, or null when there is
// nothing to say. A null argument is a switch nobody moved, and it says
// nothing even when this Mac's value differs: that difference is a default,
// not a choice. The whole held object rides the body, so every field this
// build does not model -- the web's in-app cards, its question banners,
// whatever it adds next -- survives the write as it was read.
inline std::optional<json> notifications_body(const json& doc,
                                              std::optional<bool> chime,
                                              std::optional<bool> finished) {
    const auto held = held_object(doc, kNotificationsKey);
    if (!held) return std::nullopt;
    json next = *held;
    bool changed = false;
    if (chime) {
        const std::string value = sound_value(*chime, held_string(*held, "sound"));
        if (held_string(*held, "sound") != std::optional<std::string>(value)) {
            next["sound"] = value;
            changed = true;
        }
    }
    if (finished) {
        const std::string value =
            turn_complete_value(*finished, held_string(*held, "turnComplete"));
        if (held_string(*held, "turnComplete") != std::optional<std::string>(value)) {
            next["turnComplete"] = value;
            changed = true;
        }
    }
    if (!changed) return std::nullopt;
    return json{{kNotificationsKey, next}};
}

// ── The sidebar sort order ───────────────────────────────────────────────
//
// The web spells five orders and Hanabi three. `activity` and `oldest` are
// spelled alike; the web's `manual`, `unanswered` and `alphabetical` have no
// order here, and Hanabi's `newest` has no web spelling. Each side keeps
// what the other cannot say instead of overwriting it with a default.

inline std::optional<std::string> sort_order_for_web(const std::optional<std::string>& web) {
    if (web && (*web == "activity" || *web == "oldest")) return web;
    return std::nullopt;
}

inline std::optional<std::string> web_sort_order(std::string_view local) {
    if (local == "activity" || local == "oldest") return std::string(local);
    return std::nullopt;
}

inline std::optional<std::string> account_sort_order(const json& doc) {
    const auto held = held_object(doc, kListViewKey);
    if (!held) return std::nullopt;
    return held_string(*held, "sortOrder");
}

// What this Mac's order should become, or null to leave it: the account has
// no order Hanabi spells, this Mac already agrees, or this Mac is on Newest,
// which the web cannot say and so is kept whatever the account holds.
inline std::optional<std::string> adopted_sort_order(const json& doc,
                                                     std::string_view local) {
    const auto adopted = sort_order_for_web(account_sort_order(doc));
    if (!adopted || local == "newest" || local == *adopted) return std::nullopt;
    return adopted;
}

// The body that records a pick, or null when there is nothing to say:
// Newest has no web spelling, the account already holds the order, or the
// pick is the default and the account never chose one. `listView` carries
// some forty web fields, so the whole object rides the write.
inline std::optional<json> sort_order_body(const json& doc, std::string_view local) {
    const auto value = web_sort_order(local);
    if (!value) return std::nullopt;
    const auto held = held_object(doc, kListViewKey);
    if (!held) return std::nullopt;
    const auto current = held_string(*held, "sortOrder");
    if (current == value) return std::nullopt;
    if (!current && local == "activity") return std::nullopt;
    json next = *held;
    next["sortOrder"] = *value;
    return json{{kListViewKey, next}};
}

// Pins in their own section, for the sidebar lane. A stored field wins; a
// retired experiment opt-in carries as on, because its off was the default.
inline std::optional<bool> pinned_section(const json& doc) {
    const auto held = held_object(doc, kListViewKey);
    if (!held) return std::nullopt;
    if (const auto stored = held_bool(*held, "pinnedSection")) return stored;
    const auto overrides = held_object(doc, kGateOverridesKey);
    if (overrides && held_bool(*overrides, "sidebar-pinned-groups") == std::optional<bool>(true))
        return true;
    return std::nullopt;
}

inline std::optional<json> pinned_section_body(const json& doc, bool local) {
    if (pinned_section(doc) == std::optional<bool>(local)) return std::nullopt;
    const auto held = held_object(doc, kListViewKey);
    if (!held) return std::nullopt;
    json next = *held;
    next["pinnedSection"] = local;
    return json{{kListViewKey, next}};
}

// ── The follow-up mode ───────────────────────────────────────────────────
//
// `steer` applies after the tool round and `queue` at the end of the turn.
// `chosen` separates a mode a person picked from the default of the day the
// web wrote for them; only a chosen mode is one this Mac should adopt.

struct FollowUp {
    std::optional<std::string> mode;  // "steer" / "queue"
    bool chosen = false;
    friend bool operator==(const FollowUp&, const FollowUp&) = default;
};

inline FollowUp follow_up(const json& doc) {
    FollowUp out;
    const auto mode = held_string(doc, kFollowUpKey);
    if (mode && (*mode == "steer" || *mode == "queue")) out.mode = mode;
    out.chosen = held_bool(doc, kFollowUpChosenKey).value_or(false);
    return out;
}

// Both keys are top-level, and a PUT replaces only the keys it names, so
// this body needs no carried object.
inline std::optional<json> follow_up_body(const json& doc, std::string_view mode) {
    if (mode != "steer" && mode != "queue") return std::nullopt;
    const FollowUp next{std::string(mode), true};
    if (next == follow_up(doc)) return std::nullopt;
    return json{{kFollowUpKey, std::string(mode)}, {kFollowUpChosenKey, true}};
}

// ── Read-only account facts ──────────────────────────────────────────────

// The compaction boundary set in agentcloud: a value the wire admits, else
// null. Auto (0) and absent both read as "never set", which sends nothing.
inline std::optional<int> autocompact_pct(const json& doc) {
    if (!doc.is_object() || !doc.contains(kAutocompactKey) ||
        !doc[kAutocompactKey].is_number_integer())
        return std::nullopt;
    const int value = doc[kAutocompactKey].get<int>();
    return value >= 25 && value <= 90 ? std::optional<int>(value) : std::nullopt;
}

// What the person pinned for new conversations in agentcloud. Read-only
// here: a pick made on this Mac is a different choice, and copying the
// account's into it would make the two indistinguishable.
struct LaunchDefault {
    std::optional<std::string> harness;
    std::optional<std::string> model;
    std::optional<std::string> effort;
    bool empty() const { return !model && !effort; }
};

inline LaunchDefault launch_default(const json& doc) {
    const auto text = [&doc](const char* key) -> std::optional<std::string> {
        auto value = held_string(doc, key);
        if (!value) return std::nullopt;
        const auto first = value->find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return std::nullopt;
        const auto last = value->find_last_not_of(" \t\r\n");
        return value->substr(first, last - first + 1);
    };
    return {text("defaultHarness"), text("defaultModel"), text("defaultEffort")};
}

// The reading speed a spoken reply uses, in the web's spelling. No speech
// surface reads it yet; the key is named here so that lane does not have to
// rediscover where it lives.
inline std::optional<std::string> read_aloud_speed(const json& doc) {
    return held_string(doc, "readAloudSpeed");
}

// Fold several top-level bodies into one PUT. Later bodies win a key, which
// is why a driver builds at most one body per top-level key from one fresh
// read: two `listView` bodies built from the same document would each carry
// the other's field as it was read, and the later would undo the earlier.
inline std::optional<json> combine(const std::optional<json>& a,
                                   const std::optional<json>& b) {
    if (!a) return b;
    if (!b) return a;
    json out = *a;
    for (const auto& [key, value] : b->items()) out[key] = value;
    return out;
}

}  // namespace api::synced
