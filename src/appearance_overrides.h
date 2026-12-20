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
//   theme              night/dark, day/light, system, classic, win95
//   background_kind    shader, solid, photo, off
//   shader_preset      smoke, gradient, glow, aurora, lava (or lavaLamp),
//                      embers, off
//   text_scale         0.7 to 2.0, where 1 is the stock size
//   icon_theme         normal, mm3
//   per_thread_themes  {thread id: night/day/classic/win95/inherit, ...}
//
// Only looks this client actually files resolve here. A name it doesn't
// carry is refused in words rather than approximated, because a palette
// invented from the rows that do exist would be a theme nobody filed.
// Window transparency isn't a key for a plainer reason: the settings model
// has no opacity or blur to set, and a key that stored a number nothing
// drew would be a trap, not a setting.
//
// Everything here is pure. The endpoint file's parser validates against
// it, Settings applies what changed, and a unit test can hold both halves
// to the same table.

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
    std::optional<std::string> icon_theme;  // normal/mm3
    // Thread id to canonical per-thread choice. An empty choice is
    // "inherit", which is a real instruction to clear the thread's own
    // theme, so the map itself is what says whether the key was present.
    std::optional<std::map<std::string, std::string>> per_thread_themes;

    [[nodiscard]] bool any() const {
        return theme || background_kind || shader_preset || text_scale ||
               icon_theme || per_thread_themes;
    }
};

// The app theme. Night and Day are the filed dark and light rows this
// client already draws; the aliases exist because a reader copying a
// setup across shouldn't have to know which word this store uses.
inline std::optional<std::string> app_theme(std::string_view value) {
    if (value == "night" || value == "dark") return std::string("dark");
    if (value == "day" || value == "light") return std::string("light");
    if (value == "system" || value == "classic" || value == "win95")
        return std::string(value);
    return std::nullopt;
}

// One thread's theme, in ui/session_theme.h's stored spelling. There's no
// "system" here: a pane is light or dark, and following the OS is the app
// theme's job, which an inheriting thread already does.
inline std::optional<std::string> thread_theme(std::string_view value) {
    if (value == "inherit") return std::string{};
    if (value == "night" || value == "dark") return std::string("dark");
    if (value == "day" || value == "light") return std::string("light");
    if (value == "classic") return std::string("classic+light");
    if (value == "win95") return std::string("win95+light");
    return std::nullopt;
}

// A theme name as a layout document stores it. The importer keeps the
// stored name on the item either way; this only says whether this client
// can draw it. Exact names only, because working a name out from a suffix
// would turn one filed theme into a different one with a similar name.
inline std::optional<std::string> stored_thread_theme(std::string_view value) {
    if (value == "Windows 95") return std::string("win95+light");
    if (value == "Classic Mac" || value == "Classic")
        return std::string("classic+light");
    if (value == "Night" || value == "Dark") return std::string("dark");
    if (value == "Day" || value == "Light") return std::string("light");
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
    if (value == "lavaLamp") return std::string("lava");
    if (value == "smoke" || value == "gradient" || value == "glow" ||
        value == "aurora" || value == "lava" || value == "embers" ||
        value == "off")
        return std::string(value);
    return std::nullopt;
}

inline std::optional<std::string> icon_theme(std::string_view value) {
    if (value == "normal" || value == "mm3") return std::string(value);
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
