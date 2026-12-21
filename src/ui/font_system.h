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
// The code face currently registered as "mono" and its own point scale.
// A reader's code-face choice re-aliases "mono" (and its weights), so a
// call site never has to know which file won; it does have to size through
// mono_point_scale(), because Menlo and JetBrains don't share metrics.
float mono_point_scale();
// The applied code size as a ratio's numerator: 10-20, and 13 when the
// reader hasn't chosen one. This is not a drawn size. A call site rounds
// its own request through theme::type_scale::code_size(requested,
// code_resolved_points()) and only then converts points to the code face's
// pixel height, so a 12pt block draws 12 by default and 15 when the reader
// picks 16. apply_code() sets it, at boot and at the top of the frame a
// Settings change lands on, so a reader of this never sees a size the
// registered face isn't wearing.
float code_resolved_points();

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
// The same, for "mono" and its weights. A semibold alias that landed on
// bold says so here, which is how a probe tells a real heavier face from
// the regular one under another name.
const std::vector<AliasReport>& code_report();
const std::string& default_source();

void preload(afterhours::ui::FontManager& manager);
void apply(afterhours::ui::FontManager& manager, std::string_view family,
           std::string_view emphasis);
// Register the chosen code family as "mono" with its weights beside it, and
// resolve its size. `family` is a code key or empty for no choice, and
// `explicit_points` is 0 for no choice; a family this Mac doesn't have
// falls back to the bundled one without rewriting the stored choice. The
// glyphs behind a name every code call site already uses are changing, so
// this moves mono_point_scale() to the new face's own metrics, bumps the
// font epoch and clears the measure cache, exactly as apply() does.
void apply_code(afterhours::ui::FontManager& manager, std::string_view family,
                int explicit_points);
const std::vector<Choice>& families();
// What a message side can wear: the app families, then the system designs
// this Mac really loaded (Serif, Rounded, Monospaced).
const std::vector<Choice>& side_families();
// Code in the reference's order, holding only families whose regular face
// loaded. A row built from this can't offer a face that draws nothing.
const std::vector<Choice>& code_families();
const std::vector<Choice>& weights();
// A side's body weights, light included.
const std::vector<Choice>& side_weights();
bool family_available(std::string_view key);
bool weight_available(std::string_view family, std::string_view weight);
std::string effective_family(std::string_view requested);
std::string effective_code_family(std::string_view requested);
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
// One message side's face, ready to wear: a weighted base whose bare name
// draws `weight`, whose named aliases stay true to their names, and whose
// point scale is the family's own. `family` is the side's stored key, and
// empty keeps the existing split -- the platform face where the app face
// was never chosen, the app family where it was. Empty name means there's
// no override to make, which is an explicitly chosen app face at regular,
// so the caller keeps the chrome base it already had.
//
// `<base>@regular` is a full regular base beside it, for roles the sheets
// state in regular whatever the body wears; bold and italic inside one
// still resolve, which a bare face wouldn't give them.
//
// Registration happens here and is cached per side, so the transcript can
// ask every frame; Settings and boot ask once at a frame edge, which is
// where a design's weights actually load. A change bumps the font epoch,
// because "hanabi.side.user" is a name whose glyphs just moved.
Face side_face(bool user, std::string_view family, std::string_view weight);
// The real italic beside a weighted base (`hanabi.family.system`), or the
// applied chrome family's italic for an empty base. A span can't carry a
// slant, but a whole line can wear this base and still resolve bold against
// the italic files beside it. Empty when the machine has no italic file:
// upright text is honest, a sheared glyph wouldn't be a face at all.
std::string italic_face(std::string_view base);
// Whether a family's weighted base really carries that weight: the family
// has a face for it, and the face registered beside the base isn't the
// regular one under another name. Two members of a collection share a
// path, so identity is the catalog face rather than the file. A headless
// run without the machine's faces answers no for every app weight, because
// the bundled faces are Regular only -- which is exactly how a comparison
// capture once lost bold and about seven percent of its body width without
// any code moving.
bool family_weight_is_real(std::string_view family, std::string_view weight);
std::string effective_weight(std::string_view family,
                             std::string_view requested);
float measure_advance(const char* text, float size,
                      afterhours::colors::FontWeight weight =
                          afterhours::colors::FontWeight::Regular);
// The same advance, in a NAMED registered face ("mono", ...) rather than the
// app face -- for a chip sized around glyphs it draws in that face. 0 when the
// face is not registered or not loaded.
float measure_advance_in(const char* font_name, const char* text, float size,
                         afterhours::colors::FontWeight weight =
                             afterhours::colors::FontWeight::Regular);
bool face_has_glyph(const char* font_name, std::uint32_t codepoint);
// Whether ANY loaded face can draw it -- the renderer's fallback question.
bool any_face_has_glyph(std::uint32_t codepoint);

}  // namespace hanabi::fonts
