#pragma once

// Whether one of the web's experiments is on for this account, as the web
// decides it (parity ST-03).
//
// Two answers decide it and both are needed. The catalog lists the rows
// the web offers this person, with its Gatekeeper and kill switch already
// applied server-side, so a row it leaves out is off whatever was stored.
// The preferences document carries what the person switched, where turning
// an opt-in row off deletes its key rather than storing false -- an absent
// key is the row's default, which for an opt-in row is off.
//
// Hanabi never writes these. Turning a row on is the web's job, and the web
// also runs the row's setup.

#include <map>
#include <optional>
#include <set>
#include <string>

#include "synced_preferences.h"

namespace api::web_experiments {

inline constexpr const char* kCatalogPath = "/api/experiments/catalog";
inline constexpr const char* kExperimentsSettingsPath = "/?settings=experiments";

struct Catalog {
    std::set<std::string> offered;
    std::map<std::string, std::string> cardPaths;
};

// Null for a body that is not the route's answer. A row without a string
// slug is skipped alone rather than failing the whole catalog.
inline std::optional<Catalog> parse_catalog(const std::string& body) {
    const auto root = synced::json::parse(body, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object() || !root.contains("experiments") ||
        !root["experiments"].is_array())
        return std::nullopt;
    Catalog out;
    for (const auto& row : root["experiments"]) {
        if (!row.is_object() || !row.contains("slug") || !row["slug"].is_string())
            continue;
        const std::string slug = row["slug"].get<std::string>();
        if (slug.empty()) continue;
        out.offered.insert(slug);
        if (row.contains("href") && row["href"].is_string()) {
            const std::string href = row["href"].get<std::string>();
            // A path on the web app, never another origin wearing one.
            if (href.starts_with("/") && !href.starts_with("//"))
                out.cardPaths[slug] = href;
        }
    }
    return out;
}

// The person's stored switches out of a synced document. Booleans only: a
// 1 or a "true" is not a switch the web wrote.
inline std::map<std::string, bool> stored_switches(const synced::json& doc) {
    std::map<std::string, bool> out;
    const auto held = synced::held_object(doc, synced::kGateOverridesKey);
    if (!held) return out;
    for (const auto& [slug, value] : held->items())
        if (value.is_boolean()) out[slug] = value.get<bool>();
    return out;
}

inline std::string settings_path_for(const std::string& slug) {
    return std::string(kExperimentsSettingsPath) + "&experiment=" + slug;
}

}  // namespace api::web_experiments
