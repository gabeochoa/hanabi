#pragma once

// Appearance written in the local .settings.json, in this client's own
// vocabulary.
//
// A layout file only carries windows. The theme, the backdrop and the text
// size live with each client's own preferences, so pointing this client at
// another client's layout could never bring the look across. These are the
// keys that do, without teaching the program where anybody else keeps
// their state or what their preferences are called:
//
//   theme              a filed preset key (core/theme_presets.h), night/day
//                      for the defaults, or system
//   background_kind    shader, solid, photo, off
//   shader_preset      a scene key below, including lavaLamp and the
//                      reference's other raw names where they differ
//   text_scale         0.7 to 2.0, where 1 is the stock size
//   icon_theme         normal, faces
//   per_thread_themes  {thread id: a preset key or inherit, ...}
//
// Only filed looks resolve here. A name this client doesn't carry is
// refused in words rather than approximated from a nearby palette.
// Window transparency isn't a key for a plainer reason: the settings model
// has no opacity or blur to set, and a key that stored a number nothing
// drew would be a trap, not a setting.
//
// Everything here is pure. The endpoint file's parser validates against
// it, Settings applies what changed, and a unit test can hold both halves
// to the same table.

#include "core/theme_presets.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace hanabi::appearance_file {

struct Overrides {
    std::optional<std::string> theme;            // canonical app choice
    std::optional<std::string> background_kind;  // shader/solid/photo/off
    std::optional<std::string> shader_preset;    // canonical preset key
    std::optional<double> text_scale;
    std::optional<std::string> icon_theme;  // normal/faces
    // Thread id to canonical per-thread choice. An empty choice is
    // "inherit", which is a real instruction to clear the thread's own
    // theme, so the map itself is what says whether the key was present.
    std::optional<std::map<std::string, std::string>> per_thread_themes;

    [[nodiscard]] bool any() const {
        return theme || background_kind || shader_preset || text_scale ||
               icon_theme || per_thread_themes;
    }
};

inline bool preset_is_dark(std::string_view key) {
    const auto* p = theme_presets::find(key);
    if (p == nullptr) return true;
    const auto& bg = p->slots[0];
    return std::max({bg[0], bg[1], bg[2]}) < 0.5;
}
inline std::string stored_choice(std::string_view key) {
    if (key == "dark" || key == "light") return std::string(key);
    return std::string(key) + (preset_is_dark(key) ? "+dark" : "+light");
}

// The app theme. Night and Day alias the defaults because a reader
// copying a setup across shouldn't have to know which word this store
// uses; every other filed preset keeps its own key.
inline std::optional<std::string> app_theme(std::string_view value) {
    if (value == "night") return std::string("dark");
    if (value == "day") return std::string("light");
    if (value == "system" || theme_presets::find(value) != nullptr)
        return std::string(value);
    // The paper pair used to carry a deployment's name as its prefix.
    // The suffix is the part that meant anything, so an older prefix
    // still lands on the same palette without the program keeping it.
    if (value.ends_with("-day")) return std::string("paper-day");
    if (value.ends_with("-night")) return std::string("paper-night");
    // Indigo also had a bare-word name once. A hyphenated miss is still a
    // typo worth reporting; a bare word is that older spelling.
    if (!value.empty() && value.find_first_of("-+ ") == std::string_view::npos)
        return std::string("indigo");
    return std::nullopt;
}

// One thread's theme, in ui/session_theme.h's stored spelling. There's no
// "system" here: a pane wears one filed palette, and following the OS is
// the app theme's job, which an inheriting thread already does.
inline std::optional<std::string> thread_theme(std::string_view value) {
    if (value == "inherit") return std::string{};
    const auto key = app_theme(value);
    if (!key || *key == "system") return std::nullopt;
    return stored_choice(*key);
}

// A theme name as a layout document stores it, matched against the filed
// labels first. Only then may a two-word name ending in Night or Day mean
// a default, because Tokyo Night and the Paper pair have already had
// their exact say; what's left is the reference's own name for its pair.
inline std::optional<std::string> stored_thread_theme(std::string_view value) {
    if (value == "Classic Mac") return stored_choice("classic");
    if (value == "Dark") return std::string("dark");
    if (value == "Light") return std::string("light");
    for (const auto& p : theme_presets::kPresets)
        if (value == p.label) return stored_choice(p.key);
    const std::size_t space = value.rfind(' ');
    if (space != std::string_view::npos &&
        value.find(' ') == space) {
        if (value.substr(space + 1) == "Night") return std::string("dark");
        if (value.substr(space + 1) == "Day") return std::string("light");
    }
    return std::nullopt;
}

inline std::optional<std::string> background_kind(std::string_view value) {
    if (value == "shader" || value == "solid" || value == "photo" ||
        value == "off")
        return std::string(value);
    return std::nullopt;
}

// The animated scenes ui/background.h draws, plus off. Solid and photo
// aren't presets; they're kinds, and naming one here is a mistake worth
// saying out loud rather than half-honouring.
inline std::optional<std::string> shader_preset(std::string_view value) {
    // The reference's raw names, where this store picked a shorter one.
    if (value == "lavaLamp") return std::string("lava");
    if (value == "lightsInSmoke") return std::string("smoke");
    if (value == "horizontalLoop") return std::string("gradient");
    if (value == "mouseGlow") return std::string("glow");
    if (value == "auroraVeil") return std::string("aurora");
    if (value == "emberMotes") return std::string("embers");
    if (value == "beachDay") return std::string("beach");
    if (value == "starChart") return std::string("orbit");
    if (value == "deepCurrent") return std::string("deep-current");
    if (value == "tidalReef") return std::string("tidal-reef");
    if (value == "silkLoom") return std::string("silk-loom");
    if (value == "testCard") return std::string("test-card");
    for (const char* key : {"smoke", "gradient", "glow", "aurora", "lava",
                            "embers", "flock", "beach", "orbit", "northlight",
                            "deep-current", "fogline", "tidal-reef",
                            "silk-loom", "test-card", "off"})
        if (value == key) return std::string(value);
    return std::nullopt;
}

inline std::optional<std::string> icon_theme(std::string_view value) {
    if (value == "normal") return std::string(value);
    // There are only two icon sets, and the faces had another name once.
    // Anything that isn't normal is that older spelling in practice, so
    // it loads as faces instead of greeting the reader with a toast.
    if (!value.empty()) return std::string("faces");
    return std::nullopt;
}

// Out of range is refused, not clamped. 90 is somebody writing a percent,
// and clamping it to 2.0 would double their text while looking like the
// key worked.
inline bool text_scale_in_range(double value) {
    return std::isfinite(value) && value >= 0.7 && value <= 2.0;
}

inline bool is_shader_key(std::string_view background) {
    return shader_preset(background).has_value();
}

// The one background key Settings stores, from the kind and preset a file
// named and whatever the app was already drawing.
//
// A preset on its own means the shader kind, since a reader who edits the
// preset wants to see it. A kind of "shader" with no preset keeps the
// scene that was already up, and only falls back to the stock smoke when
// the backdrop was a colour or a photo and there's no scene to keep.
inline std::string background_for(std::string_view current,
                                  const std::optional<std::string>& kind,
                                  const std::optional<std::string>& preset) {
    if (kind && *kind != "shader") return *kind;
    if (preset) return *preset;
    if (kind)
        return is_shader_key(current) && current != "off"
                   ? std::string(current)
                   : std::string("smoke");
    return std::string(current);
}

}  // namespace hanabi::appearance_file
