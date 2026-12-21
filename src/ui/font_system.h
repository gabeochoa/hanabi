#pragma once

#include <afterhours/src/plugins/color.h>
#include "font_plan.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace afterhours::ui {
struct FontManager;
}

namespace hanabi::fonts {

// The bundled mono face's own point-to-pixel scale (its hhea ascender less
// descender, over the em). Code used to borrow the chrome face's scale,
// which made a 12pt block's size depend on which face the sidebar wore.
inline constexpr float kMonoPointScale = 1.32f;

struct Choice {
    std::string key;
    std::string label;
};

// What preload/apply actually registered: one row per alias, in plan order,
// with whether the face file loaded. For HANABI_FONT_AUDIT and the e2e probe.
struct AliasReport {
    AliasPlan plan;
    std::string family;
    bool loaded = false;
};
const std::vector<AliasReport>& report();
const std::string& default_source();

void preload(afterhours::ui::FontManager& manager);
void apply(afterhours::ui::FontManager& manager, std::string_view family,
           std::string_view emphasis);
const std::vector<Choice>& families();
const std::vector<Choice>& weights();
bool family_available(std::string_view key);
bool weight_available(std::string_view family, std::string_view weight);
std::string effective_family(std::string_view requested);
// The registered font name for a family+weight, which is what a widget's
// with_font() takes. Empty when the pair was never loaded, so a caller can
// fall back to the app default rather than asking for a face that is not
// there.
std::string face_name(std::string_view family, std::string_view weight);

// A family as a base a widget can ask weights of: the registered name,
// with "@medium"/"@semibold"/"@bold" beside it, and the family's own
// point-to-pixel scale. Empty name when the family isn't installed.
// Message bodies need this rather than one face, because bold in a
// sentence resolves against the base the label was given.
struct Face {
    std::string name;
    float point_scale = 1.0f;
};
Face family_face(std::string_view family);
// The real italic beside a weighted base (`hanabi.family.system`), or the
// applied chrome family's italic for an empty base. A span can't carry a
// slant, but a whole line can wear this base and still resolve bold against
// the italic files beside it. Empty when the machine has no italic file:
// upright text is honest, a sheared glyph wouldn't be a face at all.
std::string italic_face(std::string_view base);
// Whether a family's weighted base really carries that weight: the family
// has a file for it, and the face registered beside the base isn't the
// regular one under another name. A headless run without the machine's
// faces answers no for every weight, because the bundled faces are
// Regular only -- which is exactly how a comparison capture once lost
// bold and about seven percent of its body width without any code moving.
bool family_weight_is_real(std::string_view family, std::string_view weight);
std::string effective_weight(std::string_view family,
                             std::string_view requested);
float measure_advance(const char* text, float size,
                      afterhours::colors::FontWeight weight =
                          afterhours::colors::FontWeight::Regular);
// The same advance, in a NAMED registered face ("mono", ...) rather than the
// app face -- for a chip sized around glyphs it draws in that face. 0 when the
// face is not registered or not loaded.
float measure_advance_in(const char* font_name, const char* text, float size);
bool face_has_glyph(const char* font_name, std::uint32_t codepoint);
// Whether ANY loaded face can draw it -- the renderer's fallback question.
bool any_face_has_glyph(std::uint32_t codepoint);

}  // namespace hanabi::fonts
