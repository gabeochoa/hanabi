#pragma once

// A theme the reader brought with them, kept as the eleven colours Hanabi
// declares rather than as the file it came from.
//
// The mapping rides along with the colours on purpose. An imported theme
// that quietly filled three slots from Hanabi's own defaults and dropped
// two hundred editor colours would look like the file, mostly, and nobody
// could tell which parts weren't theirs. So every slot says where it came
// from -- the key in their file, or the fallback Hanabi used -- and the
// theme keeps a short list of what the file carried that has no slot here.
// Settings shows both, after the import and after a relaunch, because the
// report is part of the theme and not part of the moment it arrived.
//
// This header is only the data. core/theme_file.h reads the files, and it
// names a JSON library the theme tokens shouldn't have to parse in every
// translation unit that draws a row.

#include <array>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::imported_themes {

inline constexpr std::size_t kSlotCount = 11;
// Enough to collect themes, few enough that a settings file stays a file
// a person can open. Importing past it says so instead of evicting one.
inline constexpr std::size_t kMaxThemes = 24;

// The slots in ThemeDefinition order (ui/theme.h), which is also the order
// theme_presets.h files them in. One table, so an export, the settings
// report and the parser can't disagree about which slot is which.
struct SlotName {
    const char* key;    // what a theme file and the settings store
    const char* label;  // what Settings shows
};
inline constexpr std::array<SlotName, kSlotCount> kSlots{{
    {"background", "Canvas"},
    {"surface", "Surface"},
    {"accent_surface", "Your bubble"},
    {"elevated", "Agent bubble"},
    {"accent", "Accent"},
    {"highlight", "Highlight"},
    {"success", "Success"},
    {"warning", "Warning"},
    {"danger", "Danger"},
    {"text_primary", "Text"},
    {"muted", "Muted"},
}};

struct Slot {
    std::array<double, 3> rgb{};
    // Where the colour came from, in words a reader can check against
    // their file: "editor.background", "the keyword token", or
    // "not in the file -- Night's danger".
    std::string from;
    bool from_file = false;
};

struct Theme {
    std::string id;      // stable and plain, what the choice names
    std::string name;    // what the file called itself
    std::string origin;  // "VS Code" or "Hanabi"
    std::array<Slot, kSlotCount> slots;
    std::vector<std::string> not_carried;

    [[nodiscard]] std::size_t mapped() const {
        std::size_t n = 0;
        for (const Slot& s : slots) n += s.from_file ? 1 : 0;
        return n;
    }
    [[nodiscard]] bool dark() const {
        const auto& bg = slots[0].rgb;
        return bg[0] < 0.5 && bg[1] < 0.5 && bg[2] < 0.5;
    }
};

// The stored theme choice for an imported theme. A prefix rather than a
// second setting: the choice already travels through the settings file,
// the rotation clock and the last-dark memory, and a theme that needed
// all three taught a second spelling would lose one of them.
inline constexpr std::string_view kChoicePrefix = "imported:";

inline std::string choice_for(std::string_view id) {
    return std::string(kChoicePrefix) + std::string(id);
}
inline std::string_view id_in_choice(std::string_view choice) {
    return choice.starts_with(kChoicePrefix)
               ? choice.substr(kChoicePrefix.size())
               : std::string_view();
}

inline const Theme* find(const std::vector<Theme>& themes, std::string_view id) {
    for (const Theme& t : themes)
        if (t.id == id) return &t;
    return nullptr;
}

inline std::string hex_of(const std::array<double, 3>& rgb) {
    char buf[8];
    const auto byte = [](double v) {
        const long n = static_cast<long>(v * 255.0 + (v >= 0 ? 0.5 : -0.5));
        return static_cast<int>(n < 0 ? 0 : n > 255 ? 255 : n);
    };
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", byte(rgb[0]),
                  byte(rgb[1]), byte(rgb[2]));
    return buf;
}

// "#17141F" back to fractions, for the settings store. The theme reader
// accepts the wider spellings a file may use; what's stored is always this.
inline std::optional<std::array<double, 3>> rgb_from_hex(std::string_view text) {
    if (text.size() != 7 || text.front() != '#') return std::nullopt;
    std::array<double, 3> out{};
    for (std::size_t i = 0; i < 3; ++i) {
        int value = 0;
        for (std::size_t j = 0; j < 2; ++j) {
            const char c = text[1 + i * 2 + j];
            const int d = c >= '0' && c <= '9'   ? c - '0'
                          : c >= 'a' && c <= 'f' ? c - 'a' + 10
                          : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                 : -1;
            if (d < 0) return std::nullopt;
            value = value * 16 + d;
        }
        out[i] = value / 255.0;
    }
    return out;
}

// A dropped file is a theme when its name says so. VS Code themes ship as
// *-color-theme.json and Hanabi exports as *.hanabi-theme.json; a plain
// .json is far more often something a reader wants an agent to read, so
// it only becomes a theme where they asked for one -- the Import button,
// or a drop while Settings is open.
inline bool theme_filename(std::string_view path) {
    const std::size_t slash = path.find_last_of('/');
    std::string name(slash == std::string_view::npos ? path
                                                      : path.substr(slash + 1));
    for (char& c : name)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return name.ends_with("-color-theme.json") ||
           name.ends_with(".hanabi-theme.json");
}
inline bool json_filename(std::string_view path) {
    const std::size_t slash = path.find_last_of('/');
    std::string name(slash == std::string_view::npos ? path
                                                      : path.substr(slash + 1));
    for (char& c : name)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return name.ends_with(".json");
}

}  // namespace hanabi::imported_themes
