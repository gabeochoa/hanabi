#pragma once

// Reading a VS Code theme, and writing a Hanabi one.
//
// A VS Code theme is a few hundred editor colours and a list of token
// rules. Hanabi declares eleven colours and derives the rest, so importing
// one is a mapping with real losses, not a conversion. This file does the
// mapping and writes down what it cost: every slot names the key it came
// from or the fallback that filled it, and the colours that have no slot
// here are counted rather than silently forgotten. Settings shows that
// report beside the theme, which is the only honest way to offer this.
//
// The files in the wild are JSON with comments and trailing commas, they
// include each other, and half their colours carry an alpha byte -- a
// selection at 30%, a focus border that's transparent on purpose. All
// three are handled here, because a theme import that only reads tidy
// themes reads almost none of them. A translucent surface composites over
// the canvas it would have drawn on; a translucent ink keeps its hue,
// since compositing an accent toward the background is how an imported
// theme comes out washed. A fully transparent colour counts as absent,
// which matters more than it sounds: plenty of themes set focusBorder to
// #00000000 to turn the border off, and taking it literally would paint
// every button black.
//
// What this doesn't read is an extension archive or a public catalog. The
// reader brings a theme file; Hanabi doesn't go shopping for one.

#include "imported_themes.h"
#include "theme_presets.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"

namespace hanabi::theme_file {

using imported_themes::Slot;
using imported_themes::Theme;

inline constexpr std::size_t kMaxBytes = 2 * 1024 * 1024;
inline constexpr int kMaxIncludes = 4;

struct Read {
    std::optional<Theme> theme;
    std::string error;
};

// A name as a settings key: lower-case, plain, and never empty.
inline std::string slug(std::string_view name) {
    std::string out;
    for (const unsigned char c : name) {
        if (std::isalnum(c))
            out.push_back(static_cast<char>(std::tolower(c)));
        else if (!out.empty() && out.back() != '-')
            out.push_back('-');
        if (out.size() >= 48) break;
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? std::string("imported-theme") : out;
}

namespace detail {

using json = nlohmann::json;
using Rgb = std::array<double, 3>;

inline std::string clean_name(std::string name) {
    std::string out;
    for (const unsigned char c : name)
        if (c >= 0x20 && c != 0x7f) out.push_back(static_cast<char>(c));
    const std::size_t first = out.find_first_not_of(' ');
    if (first == std::string::npos) return "";
    out = out.substr(first, out.find_last_not_of(' ') - first + 1);
    if (out.size() > 72) {
        out.resize(72);
        while (!out.empty() &&
               (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80)
            out.pop_back();
        if (!out.empty() &&
            (static_cast<unsigned char>(out.back()) & 0xC0) == 0xC0)
            out.pop_back();
    }
    return out;
}

// "#17141F", "#17141FCC", "#ABC", "#ABCC". Anything else isn't a colour
// this reads, and the caller counts it.
inline std::optional<std::pair<Rgb, double>> colour(std::string_view text) {
    if (text.empty() || text.front() != '#') return std::nullopt;
    text.remove_prefix(1);
    const auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::vector<int> parts;
    if (text.size() == 3 || text.size() == 4) {
        for (const char c : text) {
            const int d = digit(c);
            if (d < 0) return std::nullopt;
            parts.push_back(d * 17);
        }
    } else if (text.size() == 6 || text.size() == 8) {
        for (std::size_t i = 0; i < text.size(); i += 2) {
            const int hi = digit(text[i]), lo = digit(text[i + 1]);
            if (hi < 0 || lo < 0) return std::nullopt;
            parts.push_back(hi * 16 + lo);
        }
    } else {
        return std::nullopt;
    }
    return std::pair<Rgb, double>{
        Rgb{parts[0] / 255.0, parts[1] / 255.0, parts[2] / 255.0},
        parts.size() == 4 ? parts[3] / 255.0 : 1.0};
}

inline Rgb over(Rgb c, Rgb ground, double a) {
    return {ground[0] + (c[0] - ground[0]) * a,
            ground[1] + (c[1] - ground[1]) * a,
            ground[2] + (c[2] - ground[2]) * a};
}
inline Rgb toward(Rgb c, Rgb other, double a) { return over(other, c, a); }

// Comments and trailing commas, removed outside strings. The JSON
// library forgives comments on its own, but a comma before a closing
// brace is the other thing half the themes in the wild carry, and finding
// those means knowing where the strings are -- which a quotation mark
// inside a comment would otherwise get wrong. So both go in one pass that
// knows all three.
inline std::string tidy_jsonc(std::string_view text) {
    std::string bare;
    bare.reserve(text.size());
    bool in_string = false, escaped = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (in_string) {
            bare.push_back(c);
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') { in_string = true; bare.push_back(c); continue; }
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            while (i < text.size() && text[i] != '\n') ++i;
            if (i < text.size()) bare.push_back('\n');
            continue;
        }
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            i += 2;
            while (i + 1 < text.size() && !(text[i] == '*' && text[i + 1] == '/')) ++i;
            ++i;
            bare.push_back(' ');
            continue;
        }
        bare.push_back(c);
    }
    std::string out;
    out.reserve(bare.size());
    in_string = false; escaped = false;
    for (std::size_t i = 0; i < bare.size(); ++i) {
        const char c = bare[i];
        if (in_string) {
            out.push_back(c);
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') in_string = true;
        if (c == ',') {
            std::size_t j = i + 1;
            while (j < bare.size() &&
                   (bare[j] == ' ' || bare[j] == '\t' || bare[j] == '\n' ||
                    bare[j] == '\r'))
                ++j;
            if (j < bare.size() && (bare[j] == '}' || bare[j] == ']'))
                continue;
        }
        out.push_back(c);
    }
    return out;
}

inline std::optional<json> parse(std::string_view text) {
    json out = json::parse(tidy_jsonc(text), nullptr,
                           /*allow_exceptions=*/false,
                           /*ignore_comments=*/true);
    if (out.is_discarded() || !out.is_object()) return std::nullopt;
    return out;
}

inline std::string text_of(const json& in, const char* key) {
    const auto it = in.find(key);
    return it != in.end() && it->is_string() ? it->get<std::string>()
                                             : std::string();
}

// One token rule's foreground, for the scope asked for. Exact scopes beat
// dotted ones and the last match wins, which is close enough to how the
// editor layers them for the two scopes Hanabi consults.
inline std::optional<std::pair<Rgb, double>> token_colour(const json& rules,
                                                           std::string_view want) {
    std::optional<std::pair<Rgb, double>> exact, dotted;
    if (!rules.is_array()) return std::nullopt;
    for (const json& rule : rules) {
        if (!rule.is_object()) continue;
        const auto settings = rule.find("settings");
        if (settings == rule.end() || !settings->is_object()) continue;
        const auto found = colour(text_of(*settings, "foreground"));
        if (!found || found->second <= 0.02) continue;
        std::vector<std::string> scopes;
        const auto scope = rule.find("scope");
        if (scope != rule.end() && scope->is_string())
            scopes.push_back(scope->get<std::string>());
        else if (scope != rule.end() && scope->is_array())
            for (const json& s : *scope)
                if (s.is_string()) scopes.push_back(s.get<std::string>());
        for (const std::string& list : scopes) {
            std::size_t at = 0;
            while (at < list.size()) {
                const std::size_t cut = list.find_first_of(", ", at);
                const std::string_view one = std::string_view(list).substr(
                    at, cut == std::string::npos ? cut : cut - at);
                if (one == want) exact = found;
                else if (one.starts_with(want) && one.size() > want.size() &&
                         one[want.size()] == '.')
                    dotted = found;
                if (cut == std::string::npos) break;
                at = cut + 1;
            }
        }
    }
    return exact ? exact : dotted;
}

inline const theme_presets::Preset& fallback_preset(bool dark) {
    return *theme_presets::find(dark ? "dark" : "light");
}
inline Rgb preset_slot(bool dark, std::size_t i) {
    const auto& s = fallback_preset(dark).slots[i];
    return {s[0], s[1], s[2]};
}
inline std::string fallback_name(bool dark) {
    return dark ? "Night" : "Day";
}

inline Slot missing(Rgb rgb, bool dark, std::string_view what) {
    return {rgb,
            "not in the file \xe2\x80\x94 " + fallback_name(dark) + "'s " +
                std::string(what),
            false};
}

inline std::string count_words(std::size_t n, std::string_view one,
                               std::string_view many) {
    return std::to_string(n) + " " + std::string(n == 1 ? one : many);
}

inline Read from_vscode(const json& root, std::string fallbackName,
                        const std::string& included) {
    const json colors = root.contains("colors") && root["colors"].is_object()
                            ? root["colors"]
                            : json::object();
    const json tokens = root.contains("tokenColors") ? root["tokenColors"]
                                                      : json::array();
    if (colors.empty() && (!tokens.is_array() || tokens.empty()))
        return {std::nullopt,
                "it has no theme colours in it (no \"colors\" and no "
                "\"tokenColors\")"};

    Theme out;
    out.origin = "VS Code";
    out.name = clean_name(text_of(root, "name"));
    if (out.name.empty()) out.name = clean_name(std::move(fallbackName));
    if (out.name.empty()) out.name = "Imported theme";

    std::set<std::string> used;
    std::size_t unreadable = 0;
    for (const auto& [key, value] : colors.items())
        if (!value.is_string() || !colour(value.get<std::string>()))
            ++unreadable;

    // The type decides the fallbacks when the canvas itself is missing;
    // a canvas that is present decides for itself, whatever the type said.
    const std::string type = text_of(root, "type");
    bool dark = type != "light" && type != "hcLight";

    const auto pick = [&](std::initializer_list<const char*> keys,
                          bool surface, const Rgb& ground)
        -> std::optional<Slot> {
        for (const char* key : keys) {
            const auto it = colors.find(key);
            if (it == colors.end() || !it->is_string()) continue;
            const auto found = colour(it->get<std::string>());
            if (!found || found->second <= 0.02) continue;
            used.insert(key);
            return Slot{surface ? over(found->first, ground, found->second)
                                : found->first,
                        key, true};
        }
        return std::nullopt;
    };

    const Rgb black{0, 0, 0}, white{1, 1, 1};
    auto& s = out.slots;
    if (const auto bg = pick({"editor.background"}, true, dark ? black : white))
        s[0] = *bg;
    else
        s[0] = missing(preset_slot(dark, 0), dark, "canvas");
    dark = out.dark();
    const Rgb canvas = s[0].rgb;

    s[9] = pick({"editor.foreground", "foreground"}, false, canvas)
               .value_or(missing(preset_slot(dark, 9), dark, "text"));
    s[1] = pick({"sideBar.background", "activityBar.background",
                 "editorGroupHeader.tabsBackground", "panel.background",
                 "tab.inactiveBackground"},
                true, canvas)
               .value_or(Slot{toward(canvas, s[9].rgb, 0.06),
                              "not in the file \xe2\x80\x94 the canvas, "
                              "lifted toward the text",
                              false});
    s[2] = pick({"editor.selectionBackground",
                 "list.activeSelectionBackground",
                 "list.inactiveSelectionBackground",
                 "editor.wordHighlightStrongBackground"},
                true, canvas)
               .value_or(Slot{toward(canvas, preset_slot(dark, 4), 0.22),
                              "not in the file \xe2\x80\x94 the canvas "
                              "toward the accent",
                              false});
    s[3] = pick({"editorWidget.background", "editorHoverWidget.background",
                 "dropdown.background", "input.background",
                 "editor.lineHighlightBackground"},
                true, canvas)
               .value_or(Slot{toward(canvas, s[9].rgb, 0.10),
                              "not in the file \xe2\x80\x94 the canvas, "
                              "lifted toward the text",
                              false});
    s[4] = pick({"focusBorder", "button.background", "textLink.foreground",
                 "activityBarBadge.background", "progressBar.background",
                 "badge.background", "editorCursor.foreground"},
                false, canvas)
               .value_or(missing(preset_slot(dark, 4), dark, "accent"));

    const auto keyword = token_colour(tokens, "keyword");
    const auto comment = token_colour(tokens, "comment");
    if (keyword)
        s[5] = {keyword->first, "the keyword token", true};
    else
        s[5] = pick({"editorCursor.foreground", "badge.background"}, false, canvas)
                   .value_or(missing(preset_slot(dark, 5), dark, "highlight"));
    s[6] = pick({"gitDecoration.addedResourceForeground", "testing.iconPassed",
                 "editorGutter.addedBackground", "terminal.ansiGreen",
                 "charts.green"},
                false, canvas)
               .value_or(missing(preset_slot(dark, 6), dark, "success"));
    s[7] = pick({"editorWarning.foreground", "list.warningForeground",
                 "gitDecoration.modifiedResourceForeground",
                 "terminal.ansiYellow", "charts.yellow"},
                false, canvas)
               .value_or(missing(preset_slot(dark, 7), dark, "warning"));
    s[8] = pick({"editorError.foreground", "errorForeground",
                 "list.errorForeground",
                 "gitDecoration.deletedResourceForeground",
                 "terminal.ansiRed", "charts.red"},
                false, canvas)
               .value_or(missing(preset_slot(dark, 8), dark, "danger"));
    if (const auto muted = pick({"descriptionForeground",
                                 "editorLineNumber.foreground",
                                 "disabledForeground"},
                                false, canvas))
        s[10] = *muted;
    else if (comment)
        s[10] = {comment->first, "the comment token", true};
    else
        s[10] = Slot{toward(s[9].rgb, canvas, 0.38),
                     "not in the file \xe2\x80\x94 the text toward the canvas",
                     false};

    // What didn't come across, counted from this file rather than recited
    // from a list of things themes usually carry.
    if (!included.empty())
        out.not_carried.push_back("Read with the theme it includes, " +
                                  included + ".");
    if (colors.size() > used.size())
        out.not_carried.push_back(
            count_words(colors.size() - used.size(), "editor colour",
                        "editor colours") +
            " of " + std::to_string(colors.size()) +
            " have no slot here \xe2\x80\x94 Hanabi declares eleven and "
            "derives the rest.");
    const std::size_t rules = tokens.is_array() ? tokens.size() : 0;
    if (rules > 0)
        out.not_carried.push_back(
            count_words(rules, "token rule", "token rules") +
            " beyond keyword and comment. Code colours derive from the "
            "accent, so syntax won't match the editor exactly.");
    if (root.contains("semanticTokenColors"))
        out.not_carried.push_back("Semantic token colours.");
    bool styles = false;
    if (tokens.is_array())
        for (const json& rule : tokens)
            if (rule.is_object() && rule.contains("settings") &&
                rule["settings"].is_object() &&
                rule["settings"].contains("fontStyle"))
                styles = true;
    if (styles)
        out.not_carried.push_back("Italic and bold token styles.");
    if (unreadable > 0)
        out.not_carried.push_back(
            count_words(unreadable, "colour value wasn't",
                        "colour values weren't") +
            " hex and got skipped.");
    return {std::move(out), ""};
}

inline Read from_hanabi(const json& root, std::string fallbackName) {
    const json& slots = root["slots"];
    Theme out;
    out.origin = "Hanabi";
    out.name = clean_name(text_of(root, "name"));
    if (out.name.empty()) out.name = clean_name(std::move(fallbackName));
    if (out.name.empty()) out.name = "Imported theme";
    const json sources = root.contains("sources") && root["sources"].is_object()
                             ? root["sources"]
                             : json::object();
    bool dark = true;
    if (const auto bg = colour(text_of(slots, "background")))
        dark = bg->first[0] < 0.5 && bg->first[1] < 0.5 && bg->first[2] < 0.5;
    std::size_t found = 0;
    for (std::size_t i = 0; i < out.slots.size(); ++i) {
        const char* key = imported_themes::kSlots[i].key;
        if (const auto c = colour(text_of(slots, key))) {
            ++found;
            std::string from = clean_name(text_of(sources, key));
            // An export keeps the original report, gaps included: a slot
            // Hanabi filled still says the first file didn't carry it.
            const bool gap = from.starts_with("not in the file");
            out.slots[i] = {c->first, from.empty() ? key : from, !gap};
        } else {
            out.slots[i] = missing(preset_slot(dark, i), dark,
                                   imported_themes::kSlots[i].label);
        }
    }
    if (found == 0)
        return {std::nullopt, "its \"slots\" hold no colours Hanabi reads"};
    if (root.contains("not_carried") && root["not_carried"].is_array())
        for (const json& line : root["not_carried"])
            if (line.is_string() && out.not_carried.size() < 8)
                if (std::string clean = clean_name(line.get<std::string>());
                    !clean.empty())
                    out.not_carried.push_back(std::move(clean));
    return {std::move(out), ""};
}

inline std::string name_from_path(const std::filesystem::path& path) {
    std::string name = path.filename().string();
    for (const char* suffix :
         {"-color-theme.json", ".hanabi-theme.json", ".json"})
        if (name.ends_with(suffix)) {
            name.resize(name.size() - std::string_view(suffix).size());
            break;
        }
    for (char& c : name)
        if (c == '-' || c == '_') c = ' ';
    return name;
}

inline std::optional<std::string> read_bytes(const std::filesystem::path& path,
                                             std::string& error) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        error = "there's no file there";
        return std::nullopt;
    }
    if (std::filesystem::file_size(path, ec) > kMaxBytes) {
        error = "it's larger than a theme file has any reason to be";
        return std::nullopt;
    }
    std::ifstream in(path, std::ios::binary);
    std::ostringstream bytes;
    bytes << in.rdbuf();
    if (bytes.str().empty()) {
        error = "the file is empty";
        return std::nullopt;
    }
    return bytes.str();
}

// `child` laid over `base`: colours key by key, token rules appended so a
// restated rule is the last match, and the child's own name and type.
inline json merged_over(json base, const json& child) {
    if (child.contains("colors") && child["colors"].is_object()) {
        if (!base.contains("colors") || !base["colors"].is_object())
            base["colors"] = json::object();
        for (const auto& [k, v] : child["colors"].items()) base["colors"][k] = v;
    }
    if (child.contains("tokenColors") && child["tokenColors"].is_array()) {
        if (!base.contains("tokenColors") || !base["tokenColors"].is_array())
            base["tokenColors"] = json::array();
        for (const json& rule : child["tokenColors"])
            base["tokenColors"].push_back(rule);
    }
    for (const char* key : {"name", "type", "semanticTokenColors"})
        if (child.contains(key)) base[key] = child[key];
    return base;
}

// The theme a file describes, with the ones it includes underneath it.
inline Read read_path(const std::filesystem::path& path, int depth,
                      std::set<std::string>& seen) {
    std::string error;
    const auto bytes = read_bytes(path, error);
    if (!bytes) return {std::nullopt, error};
    auto root = parse(*bytes);
    if (!root) return {std::nullopt, "it isn't JSON Hanabi can read"};
    if (root->contains("slots") && (*root)["slots"].is_object())
        return from_hanabi(*root, name_from_path(path));

    std::string included;
    if (const std::string include = text_of(*root, "include");
        !include.empty()) {
        if (depth >= kMaxIncludes)
            return {std::nullopt,
                    "its includes nest deeper than Hanabi follows"};
        const std::filesystem::path next =
            std::filesystem::weakly_canonical(path.parent_path() / include);
        if (!seen.insert(next.string()).second)
            return {std::nullopt, "its includes go in a circle"};
        std::string why;
        const auto under_bytes = read_bytes(next, why);
        if (!under_bytes)
            return {std::nullopt,
                    "it includes " + next.filename().string() + ", and " +
                        why};
        auto under = parse(*under_bytes);
        if (!under)
            return {std::nullopt, next.filename().string() +
                                      " isn't JSON Hanabi can read"};
        // Recurse through a merged pair at a time: the included file may
        // include another, and read_path would map it to slots too early.
        // So the merge happens here and the walk stays on raw JSON.
        json merged = *under;
        std::filesystem::path at = next;
        std::string chain = next.filename().string();
        int level = depth + 1;
        for (std::string more = text_of(merged, "include"); !more.empty();
             more = text_of(merged, "include")) {
            if (level >= kMaxIncludes)
                return {std::nullopt,
                        "its includes nest deeper than Hanabi follows"};
            ++level;
            const std::filesystem::path deeper =
                std::filesystem::weakly_canonical(at.parent_path() / more);
            if (!seen.insert(deeper.string()).second)
                return {std::nullopt, "its includes go in a circle"};
            const auto deep_bytes = read_bytes(deeper, why);
            if (!deep_bytes)
                return {std::nullopt,
                        "it includes " + deeper.filename().string() +
                            ", and " + why};
            auto deep = parse(*deep_bytes);
            if (!deep)
                return {std::nullopt, deeper.filename().string() +
                                          " isn't JSON Hanabi can read"};
            chain += ", " + deeper.filename().string();
            merged = merged_over(*deep, merged);
            at = deeper;
        }
        included = chain;
        *root = merged_over(merged, *root);
    }
    return from_vscode(*root, name_from_path(path), included);
}

}  // namespace detail

inline Read read_theme_file(const std::string& path) {
    std::set<std::string> seen{
        std::filesystem::weakly_canonical(std::filesystem::path(path)).string()};
    return detail::read_path(path, 0, seen);
}

// Theme text on its own, for tests and for a caller that already holds
// the bytes. Includes need a folder, so this spelling doesn't follow them.
inline Read read_theme_text(std::string_view text, std::string fallbackName) {
    auto root = detail::parse(text);
    if (!root) return {std::nullopt, "it isn't JSON Hanabi can read"};
    if (root->contains("slots") && (*root)["slots"].is_object())
        return detail::from_hanabi(*root, std::move(fallbackName));
    if (!detail::text_of(*root, "include").empty())
        return {std::nullopt, "it includes another theme file"};
    return detail::from_vscode(*root, std::move(fallbackName), "");
}

// A theme as a file somebody else can import. The eleven slots travel
// exactly, and the report travels with them -- an export that laundered a
// filled-in danger colour into "the file said so" would undo the point.
inline std::string export_text(const Theme& theme) {
    nlohmann::json slots = nlohmann::json::object();
    nlohmann::json sources = nlohmann::json::object();
    for (std::size_t i = 0; i < theme.slots.size(); ++i) {
        slots[imported_themes::kSlots[i].key] =
            imported_themes::hex_of(theme.slots[i].rgb);
        sources[imported_themes::kSlots[i].key] = theme.slots[i].from;
    }
    const nlohmann::json out{{"format", 1},
                             {"app", "hanabi"},
                             {"kind", "theme"},
                             {"name", theme.name},
                             {"slots", std::move(slots)},
                             {"sources", std::move(sources)},
                             {"not_carried", theme.not_carried}};
    return out.dump(2) + "\n";
}

inline std::string export_filename(const Theme& theme) {
    return slug(theme.name) + ".hanabi-theme.json";
}

}  // namespace hanabi::theme_file
