#include "font_system.h"
#include "font_plan.h"

#include <afterhours/src/font_coverage.h>
#include <afterhours/src/plugins/files.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../native_extras.h"
#include "../rl.h"
#include "../util/atlas_guard.h"
#include "../util/text_epoch.h"
#include "theme.h"
#include "theme_config.h"

namespace hanabi::fonts {
namespace {

// No slot budget to assert any more: the sokol backend tracks loaded faces
// in a vector (the 16-font cap and MAX_FONTS are gone at cc889090), so
// switching families repeatedly cannot run out of font slots.
static_assert(std::string_view(kDefaultFontName) ==
              std::string_view(afterhours::ui::UIComponent::DEFAULT_FONT));

const std::array<Choice, 4> kFamilyChoices{{
    {"default", "Standard"},
    {"hyperlegible", "Hyperlegible"},
    {"system", "System"},
    {"optimistic", "Optimistic"},
}};

const std::array<Choice, 4> kWeightChoices{{
    {"regular", "Regular"},
    {"medium", "Medium"},
    {"semibold", "Semibold"},
    {"bold", "Bold"},
}};

struct Family {
    Choice choice;
    std::map<std::string, std::string, std::less<>> paths;
    float point_scale = 1.0f;
};

struct Runtime {
    bool ready = false;
    std::vector<Family> catalog;
    std::vector<Choice> visible_families;
    std::string applied_family;
    std::string applied_emphasis;
    std::string default_source;
    std::vector<AliasReport> report;
};

Runtime& runtime() {
    static Runtime value;
    return value;
}

Family* find_family(std::string_view key) {
    for (auto& family : runtime().catalog)
        if (family.choice.key == key) return &family;
    return nullptr;
}

bool allow_native() {
    if (!afterhours::graphics::is_headless()) return true;
    const char* value = std::getenv("HANABI_ALLOW_SYSTEM_FONTS_HEADLESS");
    return value != nullptr && *value != '\0' && std::strcmp(value, "0") != 0;
}

std::string registered_name(std::string_view family, std::string_view weight) {
    return "hanabi." + std::string(family) + "." + std::string(weight);
}

afterhours::Font load_face(afterhours::ui::FontManager& manager,
                           std::string_view family, std::string_view weight,
                           const std::string& path) {
    const std::string key = registered_name(family, weight);
    if (!manager.fonts.contains(key)) manager.load_font(key, path.c_str());
    const auto it = manager.fonts.find(key);
    if (it == manager.fonts.end() || !afterhours::is_font_loaded(it->second))
        return afterhours::Font{};
    return it->second;
}

void add_native_catalog() {
    std::array<NativeFontFace, 32> faces{};
    const int count =
        native_font_faces(faces.data(), static_cast<int>(faces.size()));
    for (int i = 0; i < count && i < static_cast<int>(faces.size()); ++i) {
        const NativeFontFace& face = faces[static_cast<std::size_t>(i)];
        Family* family = find_family(face.family);
        if (family == nullptr) {
            const auto choice = std::find_if(
                kFamilyChoices.begin(), kFamilyChoices.end(),
                [&](const Choice& c) { return c.key == face.family; });
            if (choice == kFamilyChoices.end()) continue;
            runtime().catalog.push_back(Family{*choice, {}, 1.0f});
            family = &runtime().catalog.back();
        }
        family->paths[face.weight] = face.path;
        if (std::strcmp(face.weight, "regular") == 0)
            family->point_scale = face.point_scale;
    }
}

}  // namespace

void preload(afterhours::ui::FontManager& manager) {
    Runtime& state = runtime();
    state = Runtime{};

    const std::string regular =
        afterhours::files::get_resource_path("fonts", "Roboto-Regular.ttf")
            .string();
    const std::string hyper = afterhours::files::get_resource_path(
                                  "fonts", "AtkinsonHyperlegible-Regular.ttf")
                                  .string();
    const std::string mono = afterhours::files::get_resource_path(
                                 "fonts", "JetBrainsMono-Regular.ttf")
                                 .string();

    state.catalog.push_back(
        Family{kFamilyChoices[0], {{"regular", regular}}, 1.17185f});
    state.catalog.push_back(
        Family{kFamilyChoices[1], {{"regular", hyper}}, 1.24000f});
    // HANABI_FONT_DEFAULT=bundled: the "default" family is the bundled files
    // and NOTHING the machine has -- the machine's faces (the reference's, the
    // platform's, and any installed heavier weights of the bundled family) are
    // kept out of it, whatever the headless allow flag says, so a test can
    // stand on a machine with no installed faces. Explicit families (system,
    // optimistic) still resolve from the catalog as usual.
    const char* pin = std::getenv("HANABI_FONT_DEFAULT");
    const bool pinBundled = pin != nullptr && std::strcmp(pin, "bundled") == 0;
    if (allow_native()) add_native_catalog();
    if (pinBundled) {
        if (Family* def = find_family("default")) {
            def->paths = {{"regular", regular}};
            def->point_scale = 1.17185f;
        }
        if (Family* hyp = find_family("hyperlegible")) hyp->paths = {{"regular", hyper}};
    }

    // "default" (Standard) is the reference's default face where the machine
    // has it -- the reference names its faces by family and falls back to the
    // platform UI face where that family is not installed -- and the bundled
    // face only where neither is. An explicit family choice (system,
    // optimistic, hyperlegible) is never touched by this.
    {
        const Family* reference = pinBundled ? nullptr : find_family("optimistic");
        const Family* platform = pinBundled ? nullptr : find_family("system");
        state.default_source = pick_default_source(
            reference != nullptr && reference->paths.contains("regular"),
            platform != nullptr && platform->paths.contains("regular"));
        Family* def = find_family("default");
        const Family* from = state.default_source == "optimistic" ? reference
                             : state.default_source == "system"  ? platform
                                                                  : nullptr;
        if (def != nullptr && from != nullptr) {
            def->paths = from->paths;
            def->point_scale = from->point_scale;
        }
    }

    manager.load_font(afterhours::ui::UIComponent::DEFAULT_FONT,
                      regular.c_str());
    manager.load_font("mono", mono.c_str());
    // The renderer's fallback mesh can only use faces somebody loaded, and
    // nobody loaded a symbols face: SYMBOL_FONT aliased the text face
    // itself, so \u2726 and friends became replacement marks. These two
    // are single glyf faces with real cmaps, unlike the CJK collections
    // (CFF outlines the rasteriser cannot draw, and a coverage parser that
    // returns nothing for a .ttc -- an unknown face reports covering
    // everything, which would disable substitution app-wide) and the
    // colour emoji face (sbix bitmaps). They load after mono, so glyphs
    // that already resolved keep the face they had.
    if (allow_native()) {
        for (const auto& [name, path] :
             {std::pair{"hanabi.symbols", "/System/Library/Fonts/Apple Symbols.ttf"},
              std::pair{"hanabi.dingbats", "/System/Library/Fonts/ZapfDingbats.ttf"}}) {
            std::FILE* f = std::fopen(path, "rb");
            if (f == nullptr) continue;
            std::fclose(f);
            manager.load_font(name, path);
        }
    }
    {
        const auto symbols = manager.fonts.find("hanabi.symbols");
        manager.load_font(
            afterhours::ui::UIComponent::SYMBOL_FONT,
            symbols != manager.fonts.end() &&
                    afterhours::is_font_loaded(symbols->second)
                ? symbols->second
                : manager.get_font(afterhours::ui::UIComponent::DEFAULT_FONT));
    }
    manager.load_font(
        registered_name("default", "regular"),
        manager.get_font(afterhours::ui::UIComponent::DEFAULT_FONT));
    manager.load_font(registered_name("hyperlegible", "regular"),
                      hyper.c_str());
    // Until apply() runs, every weight alias draws the bundled regular and the
    // report says so (fallback): a component asking for a weight before the
    // preference is applied gets text, not a missing-font warning.
    {
        const std::string base = afterhours::ui::UIComponent::DEFAULT_FONT;
        const afterhours::Font bundled = manager.get_font(base);
        state.report.clear();
        for (const char* w : {"light", "medium", "semibold", "bold"}) {
            const std::string alias = base + "@" + w;
            manager.load_font(alias, bundled);
            state.report.push_back(
                {AliasPlan{alias, w, "regular", regular, true}, "default",
                 afterhours::is_font_loaded(bundled)});
        }
    }

    // Every catalog family as a weighted base, so a message body can wear
    // the platform face while the chrome keeps its own and bold still
    // resolves to a real face. A weight the family lacks falls down to
    // its regular, the same ladder apply() uses for the app face.
    for (auto& family : state.catalog) {
        if (!family.paths.contains("regular")) continue;
        const std::string base = "hanabi.family." + family.choice.key;
        afterhours::Font regular =
            load_face(manager, family.choice.key, "regular",
                      family.paths.at("regular"));
        if (!afterhours::is_font_loaded(regular)) continue;
        manager.load_font(base, regular);
        const auto ladder = [&](std::string_view wanted) {
            const char* steps[] = {"bold", "semibold", "medium", "regular"};
            bool reached = false;
            for (const char* step : steps) {
                if (step == wanted) reached = true;
                if (!reached || !family.paths.contains(step)) continue;
                afterhours::Font face = load_face(
                    manager, family.choice.key, step, family.paths.at(step));
                if (afterhours::is_font_loaded(face)) return face;
            }
            return regular;
        };
        manager.load_font(base + "@light", regular);
        for (const char* w : {"medium", "semibold", "bold"})
            manager.load_font(base + "@" + w, ladder(w));
        // The italic files as a base of their own, where this machine has
        // them. Bold inside an italic line resolves against the semibold or
        // bold italic rather than falling back upright mid-sentence; a
        // family without italics registers nothing, which is how the caller
        // knows to keep the upright face.
        if (family.paths.contains("italic")) {
            afterhours::Font italic = load_face(manager, family.choice.key,
                                                "italic",
                                                family.paths.at("italic"));
            if (afterhours::is_font_loaded(italic)) {
                const std::string slanted = base + ".italic";
                manager.load_font(slanted, italic);
                manager.load_font(slanted + "@light", italic);
                manager.load_font(slanted + "@medium", italic);
                for (const auto& [alias, wanted] :
                     {std::pair{"semibold", "semibold_italic"},
                      std::pair{"bold", "bold_italic"}}) {
                    afterhours::Font face = italic;
                    if (family.paths.contains(wanted)) {
                        afterhours::Font real = load_face(
                            manager, family.choice.key, wanted,
                            family.paths.at(wanted));
                        if (afterhours::is_font_loaded(real)) face = real;
                    } else if (family.paths.contains("semibold_italic")) {
                        afterhours::Font real = load_face(
                            manager, family.choice.key, "semibold_italic",
                            family.paths.at("semibold_italic"));
                        if (afterhours::is_font_loaded(real)) face = real;
                    }
                    manager.load_font(slanted + "@" + alias, face);
                }
            }
        }
    }

    for (const auto& choice : kFamilyChoices)
        if (const Family* family = find_family(choice.key);
            family != nullptr && family->paths.contains("regular"))
            state.visible_families.push_back(choice);
    state.ready = true;
}

const std::vector<Choice>& families() { return runtime().visible_families; }

const std::vector<Choice>& weights() {
    static const std::vector<Choice> values(kWeightChoices.begin(),
                                            kWeightChoices.end());
    return values;
}

bool family_available(std::string_view key) {
    const Family* family = find_family(key);
    return family != nullptr && family->paths.contains("regular");
}

bool weight_available(std::string_view family, std::string_view weight) {
    const Family* found = find_family(family);
    return found != nullptr && found->paths.contains(weight);
}

std::string face_name(std::string_view family, std::string_view weight) {
    const std::string resolved = effective_family(family);
    const std::string w = effective_weight(resolved, weight);
    const Family* found = find_family(resolved);
    if (found == nullptr || !found->paths.contains(w)) return {};
    return registered_name(resolved, w);
}

Face family_face(std::string_view family) {
    const Family* found = find_family(family);
    if (found == nullptr || !found->paths.contains("regular")) return {};
    return {"hanabi.family." + found->choice.key, found->point_scale};
}

std::string italic_face(std::string_view base) {
    std::string upright(base);
    if (upright.empty()) {
        const std::string& applied = runtime().applied_family;
        upright = "hanabi.family." +
                  (applied.empty() ? std::string("default") : applied);
    }
    auto* manager = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    if (manager == nullptr) return {};
    const std::string slanted = upright + ".italic";
    const auto it = manager->fonts.find(slanted);
    return it != manager->fonts.end() && afterhours::is_font_loaded(it->second)
               ? slanted
               : std::string();
}

bool family_weight_is_real(std::string_view family, std::string_view weight) {
    const Family* found = find_family(family);
    if (found == nullptr || !found->paths.contains(weight) ||
        !found->paths.contains("regular") ||
        found->paths.at(std::string(weight)) == found->paths.at("regular"))
        return false;
    auto* manager = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    if (manager == nullptr) return false;
    const std::string base = "hanabi.family." + found->choice.key;
    const auto regular = manager->fonts.find(base);
    const auto weighted = manager->fonts.find(
        weight == "regular" ? base : base + "@" + std::string(weight));
    return regular != manager->fonts.end() &&
           weighted != manager->fonts.end() &&
           afterhours::is_font_loaded(regular->second) &&
           afterhours::is_font_loaded(weighted->second) &&
           (weight == "regular" || weighted->second.id != regular->second.id);
}

std::string effective_family(std::string_view requested) {
    return family_available(requested) ? std::string(requested) : "default";
}

std::string effective_weight(std::string_view family,
                             std::string_view requested) {
    const std::string resolved_family = effective_family(family);
    return weight_available(resolved_family, requested) ? std::string(requested)
                                                        : "regular";
}

void apply(afterhours::ui::FontManager& manager, std::string_view family,
           std::string_view emphasis) {
    Runtime& state = runtime();
    if (!state.ready) preload(manager);

    const std::string selected_family = effective_family(family);
    const std::string selected_emphasis =
        effective_weight(selected_family, emphasis);
    if (state.applied_family == selected_family &&
        state.applied_emphasis == selected_emphasis)
        return;

    Family* selected = find_family(selected_family);
    Family* fallback = find_family("default");
    if (selected == nullptr || fallback == nullptr) return;

    afterhours::Font regular = load_face(manager, selected_family, "regular",
                                         selected->paths.at("regular"));
    std::string regular_family = selected_family;
    if (!afterhours::is_font_loaded(regular)) {
        regular = load_face(manager, "default", "regular",
                            fallback->paths.at("regular"));
        regular_family = "default";
    }
    const Family* faces_of = find_family(regular_family);

    // One real face per alias, from the family's own files; a weight the
    // family lacks falls down its ladder and the report says so. The
    // registration IS the plan: nothing is registered that the report does
    // not list, and nothing listed that was not registered.
    std::vector<std::pair<std::string, std::string>> have;
    for (const auto& [w, path] : faces_of->paths) have.emplace_back(w, path);
    // The REQUESTED emphasis goes to the plan, not the availability-clamped
    // one: a chosen Semibold on a family with no such face is a fallback the
    // report must call a fallback, not "emphasis off by choice".
    const std::vector<AliasPlan> plan = plan_aliases(have, emphasis);
    state.report.clear();
    afterhours::Font emphasized = regular;
    for (const AliasPlan& row : plan) {
        afterhours::Font face =
            row.weight == "regular"
                ? regular
                : load_face(manager, regular_family, row.weight, row.path);
        bool loaded = afterhours::is_font_loaded(face);
        AliasPlan registered = row;
        if (!loaded) {
            // The file named a face the loader could not open: honest
            // fallback to the regular face, recorded as such.
            face = regular;
            registered.weight = "regular";
            registered.path = faces_of->paths.at("regular");
            registered.fallback = true;
            loaded = afterhours::is_font_loaded(face);
        }
        manager.load_font(row.alias, face);
        if (row.alias == afterhours::ui::UIComponent::DEFAULT_FONT + std::string("@semibold"))
            emphasized = face;
        state.report.push_back({registered, regular_family, loaded});
    }
    const std::string base = afterhours::ui::UIComponent::DEFAULT_FONT;
    manager.set_active(base);

    theme::type::set_point_scale(selected->point_scale);
    auto& sizing = afterhours::ui::imm::ThemeDefaults::get().theme.font_sizing;
    sizing.small = theme::type::CAPTION;
    sizing.medium = theme::type::CHROME_BODY;
    sizing.large = theme::type::HEADING;
    sizing.xl = theme::type::LARGE_TITLE;
    // A font swap is app configuration, not a one-frame override, so it has to
    // reach the slot begin_frame restores from (ui/theme_config.h).
    hanabi::ui::publish_app_theme();

    state.applied_family = selected_family;
    state.applied_emphasis = selected_emphasis;
    hanabi::text::bump_font_epoch();
    if (const char* audit = std::getenv("HANABI_FONT_AUDIT");
        audit != nullptr && *audit != '\0' && std::strcmp(audit, "0") != 0) {
        const char* sample = "Agentcloud Wg 0123456789";
        const float sampleSize = 13.0f * selected->point_scale;
        const auto regularBox =
            afterhours::measure_text(regular, sample, sampleSize, 1.0f);
        const auto emphasisBox =
            afterhours::measure_text(emphasized, sample, sampleSize, 1.0f);
        const float regularAdvance = measure_advance(
            sample, sampleSize, afterhours::colors::FontWeight::Regular);
        const float emphasisAdvance = measure_advance(
            sample, sampleSize, afterhours::colors::FontWeight::SemiBold);
        for (const AliasReport& r : state.report)
            std::fprintf(stderr, "[font] alias=%s wanted=%s got=%s%s family=%s file=%s%s\n",
                         r.plan.alias.c_str(), r.plan.wanted.c_str(),
                         r.plan.weight.c_str(), r.plan.fallback ? " (fallback)" : "",
                         r.family.c_str(), r.plan.path.c_str(),
                         r.loaded ? "" : " NOT LOADED");
        std::fprintf(stderr, "[font] default_source=%s\n", state.default_source.c_str());
        std::fprintf(stderr,
                     "[font] requested=%.*s/%.*s effective=%s/%s "
                     "regular_id=%d emphasis_id=%d epoch=%u scale=%.5f dpi=%.2f "
                     "regular_advance=%.3f regular_ink=%.3f line=%.3f "
                     "emphasis_advance=%.3f emphasis_ink=%.3f line=%.3f\n",
                     static_cast<int>(family.size()), family.data(),
                     static_cast<int>(emphasis.size()), emphasis.data(),
                     selected_family.c_str(), selected_emphasis.c_str(),
                     regular.id, emphasized.id, hanabi::text::font_epoch(),
                     selected->point_scale,
                     afterhours::graphics::metal_detail::dpi_scale(), regularAdvance,
                     regularBox.x, regularBox.y, emphasisAdvance, emphasisBox.x,
                     emphasisBox.y);
    }
    if (auto* cache = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::ui::TextMeasureCache>())
        cache->clear();
}

const std::vector<AliasReport>& report() { return runtime().report; }
const std::string& default_source() { return runtime().default_source; }

namespace {
float advance_in_registered(const std::string& name, const char* text, float size) {
    if (text == nullptr || *text == '\0') return 0.0f;
    auto* manager = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    auto* ctx = afterhours::graphics::metal_detail::g_fons_ctx;
    if (manager == nullptr || ctx == nullptr) return 0.0f;
    const auto it = manager->fonts.find(name);
    if (it == manager->fonts.end() || !afterhours::is_font_loaded(it->second))
        return 0.0f;
    fonsSetFont(ctx, it->second.id);
    const float dpi = afterhours::graphics::metal_detail::dpi_scale();
    fonsSetSize(ctx, size * dpi);
    fonsSetAlign(ctx, FONS_ALIGN_LEFT | FONS_ALIGN_TOP);
    // Price what draws. The renderer substitutes a replacement mark for a
    // codepoint no loaded face has; measuring the raw bytes priced the
    // missing glyph instead, so hugs and chips reserved a different width
    // from the one they painted.
    std::string shown;
    return fonsTextBounds(ctx, 0.0f, 0.0f,
                          afterhours::drawable_text(it->second.id, text, shown),
                          nullptr, nullptr) /
           dpi;
}
}  // namespace

float measure_advance(const char* text, float size,
                      afterhours::colors::FontWeight weight) {
    auto* manager = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    if (manager == nullptr) return 0.0f;
    return advance_in_registered(
        manager->resolve_weighted(afterhours::ui::UIComponent::DEFAULT_FONT, weight), text,
        size);
}

float measure_advance_in(const char* font_name, const char* text, float size) {
    if (font_name == nullptr || *font_name == '\0') return 0.0f;
    return advance_in_registered(font_name, text, size);
}

bool face_has_glyph(const char* font_name, std::uint32_t codepoint) {
    std::string family = "default";
    std::string weight = "regular";
    const std::string name = font_name == nullptr ? std::string() : std::string(font_name);
    if (!name.empty()) {
        constexpr std::string_view kPrefix = "hanabi.";
        const std::size_t dot = name.rfind('.');
        if (name.compare(0, kPrefix.size(), kPrefix) != 0 || dot == std::string::npos ||
            dot < kPrefix.size())
            return false;
        family = name.substr(kPrefix.size(), dot - kPrefix.size());
        weight = name.substr(dot + 1);
    }
    const Family* found = find_family(family);
    if (found == nullptr) return false;
    auto path = found->paths.find(weight);
    if (path == found->paths.end()) path = found->paths.find("regular");
    if (path == found->paths.end()) return false;
    static std::map<std::string, std::optional<afterhours::font_coverage::Ranges>> coverage;
    auto cached = coverage.find(path->second);
    if (cached == coverage.end()) {
        afterhours::font_coverage::Ranges ranges;
        const bool parsed = afterhours::font_coverage::parse_file(path->second.c_str(), ranges);
        cached = coverage
                     .emplace(path->second, parsed ? std::optional(std::move(ranges)) : std::nullopt)
                     .first;
    }
    return cached->second && afterhours::font_coverage::covers(*cached->second, codepoint);
}

bool any_face_has_glyph(std::uint32_t codepoint) {
    auto* manager = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    if (manager == nullptr) return false;
    for (const auto& [name, face] : manager->fonts) {
        (void)name;
        if (afterhours::is_font_loaded(face) &&
            afterhours::font_has_glyph(face, static_cast<int>(codepoint)))
            return true;
    }
    return false;
}

}  // namespace hanabi::fonts

