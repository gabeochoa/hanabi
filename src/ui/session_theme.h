#pragma once

#include "../core/theme_presets.h"

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::session_theme {

struct Choice {
    std::string mode;    // "", "light", "dark"
    std::string accent;  // "", or an accent swatch key
    std::string palette; // "", or a filed preset key other than the two
                         // defaults, which the mode already names
    [[nodiscard]] bool inherits() const {
        return mode.empty() && accent.empty() && palette.empty();
    }
    bool operator==(const Choice&) const = default;
};

inline bool is_mode(std::string_view s) { return s == "light" || s == "dark"; }
inline bool is_palette(std::string_view s) {
    return s != "dark" && s != "light" && theme_presets::find(s) != nullptr;
}
inline bool palette_is_dark(std::string_view s) {
    const auto* p = theme_presets::find(s);
    if (p == nullptr) return true;
    const auto& bg = p->slots[0];
    return std::max({bg[0], bg[1], bg[2]}) < 0.5;
}

inline std::string serialize(const Choice& c) {
    if (c.inherits()) return "";
    std::string out;
    for (const std::string& part : {c.palette, c.mode, c.accent}) {
        if (part.empty()) continue;
        if (!out.empty()) out += "+";
        out += part;
    }
    return out;
}

inline Choice parse(std::string_view s) {
    Choice c;
    if (s.empty() || s == "inherit") return c;
    std::size_t at = 0;
    while (at <= s.size()) {
        const std::size_t plus = s.find('+', at);
        const std::string_view part =
            s.substr(at, plus == std::string_view::npos ? plus : plus - at);
        if (!part.empty()) {
            if (is_mode(part)) c.mode = std::string(part);
            else if (is_palette(part)) c.palette = std::string(part);
            else c.accent = std::string(part);
        }
        if (plus == std::string_view::npos) break;
        at = plus + 1;
    }
    return c;
}

inline Choice with_mode(Choice c, std::string_view mode) {
    c.mode = std::string(mode);
    c.palette.clear();
    return c;
}
inline Choice with_palette(Choice c, std::string_view palette) {
    c.palette = std::string(palette);
    c.mode = palette_is_dark(palette) ? "dark" : "light";
    return c;
}

inline Choice with_accent(Choice c, std::string_view accent) {
    c.accent = std::string(accent);
    return c;
}

struct Resolved {
    bool light = false;
    std::string accent;
    std::string palette;
    bool own = false;
};

inline Resolved resolve(const Choice& session, bool appLight, std::string_view appAccent) {
    Resolved r;
    r.light = session.mode.empty() ? appLight : session.mode == "light";
    r.accent = session.accent.empty() ? std::string(appAccent) : session.accent;
    r.palette = session.palette;
    if (!r.palette.empty()) r.light = !palette_is_dark(r.palette);
    // A bare mode names that side's default outright. Leaving the palette
    // empty would let a Day pane inherit whichever dark preset the app
    // happened to be wearing, once its scope asked for light.
    else if (!session.mode.empty()) r.palette = session.mode;
    r.own = !session.inherits();
    return r;
}

inline constexpr const char* kActionPrefix = "theme:";

inline std::string action_id(std::string_view key) { return std::string(kActionPrefix) + std::string(key); }

inline std::optional<std::string> picked_key(std::string_view action) {
    const std::string_view p = kActionPrefix;
    if (action.rfind(p, 0) != 0) return std::nullopt;
    return std::string(action.substr(p.size()));
}

inline Choice apply_pick(const Choice& current, std::string_view key) {
    if (key == "inherit") return Choice{};
    if (is_mode(key)) return with_mode(current, key);
    if (is_palette(key)) return with_palette(current, key);
    if (key == "accent-inherit") return with_accent(current, "");
    return with_accent(current, key);
}

inline std::string label(const Choice& c, std::string_view accentName) {
    if (c.inherits()) return "Theme: Default";
    std::string out = "Theme: ";
    if (!c.palette.empty()) {
        const auto* p = theme_presets::find(c.palette);
        out += p != nullptr ? p->label : c.palette;
    }
    else if (!c.mode.empty()) out += c.mode == "light" ? "Light" : "Dark";
    if (!c.accent.empty()) {
        if (!c.mode.empty() || !c.palette.empty()) out += " \xc2\xb7 ";
        out += accentName;
    }
    return out;
}

}
