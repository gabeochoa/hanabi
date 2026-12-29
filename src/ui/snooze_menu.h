#pragma once

#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

#include <vector>

#include "../ecs/snooze_wake.h"
#include "snooze_choices.h"
#include "snooze_presets.h"

namespace hanabi::snooze_menu {

struct Leaf {
    std::string label;
    std::string debug_name;
    bool disabled = false;
    std::string action_id;
    bool separator = false;
};

struct Row {
    std::string label;
    std::string debug_name;
    bool disabled = false;
    std::string action_id;
    std::vector<Leaf> children;
};

inline constexpr const char* kSetPrefix = "snooze:";
inline constexpr const char* kClearId = "unsnooze";
inline constexpr const char* kParentId = "snooze";
inline constexpr const char* kCustomId = "snooze_custom";
inline constexpr const char* kIndefiniteId = "snooze_indefinite";

struct Pick {
    enum class Kind { Clear, Timed, Indefinite };
    Kind kind = Kind::Clear;
    std::optional<std::int64_t> until;
};

// How a snooze holds a thread right now. Parked with no wake time is the
// snooze this Mac keeps by itself.
struct Held {
    bool parked = false;
    std::optional<std::int64_t> until;
};

inline std::string leaf_id(std::int64_t until) { return std::string(kSetPrefix) + std::to_string(until); }

inline std::optional<Pick> parse(std::string_view action_id) {
    if (action_id == kClearId) return Pick{};
    if (action_id == kIndefiniteId)
        return Pick{Pick::Kind::Indefinite, std::nullopt};
    const std::string_view prefix = kSetPrefix;
    if (action_id.size() <= prefix.size() || action_id.substr(0, prefix.size()) != prefix) return std::nullopt;
    const std::string digits(action_id.substr(prefix.size()));
    if (digits.empty()) return std::nullopt;
    for (char c : digits)
        if (c < '0' || c > '9') return std::nullopt;
    return Pick{Pick::Kind::Timed,
                static_cast<std::int64_t>(std::strtoll(digits.c_str(), nullptr, 10))};
}

inline std::optional<std::int64_t> active_until(std::optional<std::int64_t> snoozed_until, std::int64_t now) {
    if (!snoozed_until || *snoozed_until <= now) return std::nullopt;
    return snoozed_until;
}

struct RowClocks {
    std::optional<std::int64_t> event_ms;
    std::optional<std::int64_t> run_complete_ms;
};

inline std::optional<std::int64_t> due_at(std::optional<std::int64_t> snoozed_until,
                                          std::optional<std::int64_t> snoozed_at, std::int64_t now,
                                          const RowClocks& clocks) {
    if (!snoozed_until) return std::nullopt;
    return snooze_wake::due_at(*snoozed_until, snoozed_at, now, clocks.run_complete_ms, clocks.event_ms);
}

// `timed_disabled` is the server row's answer -- unsynced, or no web
// companion at all -- and it only stills the timed rows. The snooze with
// no wake time never leaves this Mac, so a server this client cannot
// reach has no say in it. A write already in flight stills everything,
// because what it lands could park the thread again behind the reader.
inline Row item(Held held, const std::vector<snooze_choices::Preset>& presets,
                std::int64_t now, const char* debug_name, bool timed_disabled,
                bool busy = false, bool custom_available = false,
                const snooze_presets::LocalCalendar& cal = {}) {
    Row m;
    m.debug_name = debug_name;
    m.disabled = busy;
    m.action_id = kParentId;
    if (held.parked) {
        m.label = held.until
                      ? snooze_presets::snoozed_until_text(*held.until, now, cal)
                      : std::string("Snoozed indefinitely on this Mac");
        // Clearing a timed snooze is a server write; clearing this Mac's
        // own is not, so only the first waits for the server.
        m.disabled = busy || (held.until.has_value() && timed_disabled);
        m.action_id = kClearId;
        return m;
    }
    m.label = "Snooze";
    for (const snooze_choices::Offer& o : snooze_choices::offers(presets, now, cal)) {
        Leaf leaf;
        leaf.label = snooze_choices::offer_text(o, now, cal);
        leaf.debug_name =
            std::string(debug_name) + "_" + snooze_choices::slug(o.preset.name);
        leaf.disabled = busy || timed_disabled;
        leaf.action_id = leaf_id(o.until);
        m.children.push_back(std::move(leaf));
    }
    if (!m.children.empty()) {
        Leaf sep;
        sep.debug_name = std::string(debug_name) + "_divider";
        sep.disabled = true;
        sep.separator = true;
        m.children.push_back(std::move(sep));
    }
    {
        Leaf leaf;
        leaf.label = "Indefinitely \xe2\x80\x94 this Mac only";
        leaf.debug_name = std::string(debug_name) + "_indefinite";
        leaf.disabled = busy;
        leaf.action_id = kIndefiniteId;
        m.children.push_back(std::move(leaf));
    }
    if (custom_available) {
        Leaf custom;
        custom.label = "Custom\xe2\x80\xa6";
        custom.debug_name = std::string(debug_name) + "_custom";
        custom.disabled = busy || timed_disabled;
        custom.action_id = kCustomId;
        m.children.push_back(std::move(custom));
    }
    return m;
}

template <class MenuItemT, class MenuLeafT>
MenuItemT to_menu_item(const Row& row) {
    MenuItemT m;
    m.label = row.label;
    m.debug_name = row.debug_name;
    m.disabled = row.disabled;
    m.action_id = row.action_id;
    for (const Leaf& l : row.children) {
        MenuLeafT leaf;
        leaf.label = l.label;
        leaf.debug_name = l.debug_name;
        leaf.disabled = l.disabled;
        leaf.action_id = l.action_id;
        leaf.separator = l.separator;
        m.children.push_back(std::move(leaf));
    }
    return m;
}

}
