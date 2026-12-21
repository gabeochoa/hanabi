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

// The system designs a message side can wear besides the app families. The
// monospaced design is the code list's Mac monospace under one key, because
// it's one set of faces; only the label differs by where it's offered.
const std::array<Choice, 3> kDesignChoices{{
    {"serif", "Serif"},
    {"rounded", "Rounded"},
    {"mac_mono", "Monospaced"},
}};

// Code in the reference's order, Mac monospace last. Hanabi has no code
// viewer to match and doesn't bundle Source Code Pro, so neither appears by
// invention: a family lists only where this Mac has it, plus the bundled
// JetBrains Mono that makes the default honest.
const std::array<Choice, 6> kCodeChoices{{
    {"source_code_pro", "Source Code Pro"},
    {"fira_code", "Fira Code"},
    {"jetbrains_mono", "JetBrains Mono"},
    {"menlo", "Menlo"},
    {"monaco", "Monaco"},
    {"mac_mono", "Mac monospace"},
}};

const std::array<Choice, 4> kWeightChoices{{
    {"regular", "Regular"},
    {"medium", "Medium"},
    {"semibold", "Semibold"},
    {"bold", "Bold"},
}};

const std::array<Choice, 5> kSideWeightChoices{{
    {"light", "Light"},
    {"regular", "Regular"},
    {"medium", "Medium"},
    {"semibold", "Semibold"},
    {"bold", "Bold"},
}};

// Where one face comes from. A path names most faces, but two members of a
// collection share one and a system design may not have one at all, so a
// face built from native data keeps the catalog names that ask for it.
struct FaceSource {
    std::string path;
    std::string postscript;
    std::string native_family;
    std::string native_weight;
    bool from_data = false;
    std::string display() const { return path.empty() ? postscript : path; }
    std::string identity() const {
        return from_data ? "data:" + native_family + "/" + native_weight
                         : "file:" + path;
    }
};

struct Family {
    Choice choice;
    std::map<std::string, FaceSource, std::less<>> faces;
    float point_scale = 1.0f;
    // Proved by loading the regular face, not by finding a name. Heavier
    // weights and italics load when something asks for the family, because
    // building five rounded faces nobody picked is boot time spent on a
    // settings row.
    bool regular_loaded = false;
    bool base_registered = false;
};

struct Runtime {
    bool ready = false;
    std::vector<Family> catalog;
    std::vector<Choice> visible_families;
    std::vector<Choice> visible_side_families;
    std::vector<Choice> visible_code_families;
    std::string applied_family;
    std::string applied_emphasis;
    std::string default_source;
    std::string applied_code_family;
    float mono_point_scale = kMonoPointScale;
    float code_resolved_points = theme::type_scale::kCodeReferenceSize;
    // What each side base currently holds, as "family|weight", so asking
    // every frame costs a string comparison.
    std::array<std::string, 2> side_applied;
    std::map<std::string, afterhours::Font> loaded_faces;
    std::vector<AliasReport> report;
    std::vector<AliasReport> code_report;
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

bool audit_enabled() {
    const char* audit = std::getenv("HANABI_FONT_AUDIT");
    return audit != nullptr && *audit != '\0' && std::strcmp(audit, "0") != 0;
}

std::string registered_name(std::string_view family, std::string_view weight) {
    return "hanabi." + std::string(family) + "." + std::string(weight);
}

// The glyphs behind a name moved, so every memo keyed by that name is wrong
// (util/text_epoch.h). The library's own cache has no counter to watch and
// gets cleared outright.
void invalidate_text() {
    hanabi::text::bump_font_epoch();
    if (auto* cache = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::ui::TextMeasureCache>())
        cache->clear();
}

afterhours::Font load_face(afterhours::ui::FontManager& manager, Family& family,
                           std::string_view weight) {
    const auto at = family.faces.find(weight);
    if (at == family.faces.end()) return afterhours::Font{};
    const FaceSource& source = at->second;
    const std::string key = registered_name(family.choice.key, weight);
    // Identity decides, not whatever the name held before. Preload used to
    // seed "hanabi.default.regular" with the bundled face, and a name check
    // here then handed that Roboto back as the reference family's regular
    // for the whole session -- regular chrome in one face, semibold in
    // another, with the report naming the file that never loaded.
    const std::string identity = source.identity();
    const auto cached = runtime().loaded_faces.find(identity);
    if (cached != runtime().loaded_faces.end()) {
        if (afterhours::is_font_loaded(cached->second))
            manager.load_font(key, cached->second);
        return cached->second;
    }
    afterhours::Font face{};
    std::optional<float> scale;
    if (source.from_data) {
        unsigned char* data = nullptr;
        int length = 0;
        if (native_font_data(source.native_family.c_str(),
                             source.native_weight.c_str(), &data, &length) != 0 &&
            data != nullptr && length > 0) {
            scale = afterhours::font_coverage::font_size_per_point(
                data, static_cast<std::size_t>(length));
            face = afterhours::load_font_from_memory(data, length, identity.c_str());
            native_font_data_free(data);
        }
    } else if (!source.path.empty()) {
        scale = afterhours::font_coverage::font_size_per_point(source.path.c_str());
        face = afterhours::load_font_from_file(source.path.c_str());
    }
    if (!afterhours::is_font_loaded(face)) face = afterhours::Font{};
    runtime().loaded_faces[identity] = face;
    if (afterhours::is_font_loaded(face)) {
        manager.load_font(key, face);
        // The face's own hhea metrics win over the catalog's number, because
        // they're what the rasteriser divides by. Monaco is the case that
        // matters: its leading belongs in a line height, not in a glyph size.
        if (weight == "regular" && scale && *scale > 0.0f) family.point_scale = *scale;
    }
    return face;
}

PlanFaces plan_faces(const Family& family) {
    PlanFaces out;
    for (const auto& [weight, source] : family.faces)
        out.emplace_back(weight, source.display());
    return out;
}

// Register a plan row for row. A face the loader couldn't open falls back to
// the family's regular and the report says so, rather than leaving the alias
// pointing at whatever it held before.
bool register_plan(afterhours::ui::FontManager& manager, Family& family,
                   const std::vector<AliasPlan>& plan,
                   std::vector<AliasReport>* report = nullptr) {
    const afterhours::Font regular = load_face(manager, family, "regular");
    if (!afterhours::is_font_loaded(regular)) return false;
    const std::string regular_display = family.faces.at("regular").display();
    for (const AliasPlan& row : plan) {
        afterhours::Font face = row.weight == "regular"
                                    ? regular
                                    : load_face(manager, family, row.weight);
        AliasPlan registered = row;
        if (!afterhours::is_font_loaded(face)) {
            face = regular;
            registered.weight = "regular";
            registered.path = regular_display;
            registered.fallback = row.wanted != "regular";
        }
        manager.load_font(row.alias, face);
        if (report != nullptr)
            report->push_back({registered, family.choice.key,
                               afterhours::is_font_loaded(face)});
    }
    return true;
}

// The italic face a weight leans on. A serif with one italic draws that one
// at every weight, which is honest; inventing a bold by shearing the
// upright wouldn't be a face at all.
std::vector<std::string> italic_ladder(std::string_view weight) {
    if (weight == "bold") return {"bold_italic", "semibold_italic", "italic"};
    if (weight == "semibold") return {"semibold_italic", "bold_italic", "italic"};
    if (weight == "medium") return {"medium_italic", "italic"};
    if (weight == "light") return {"light_italic", "italic"};
    return {"italic"};
}

void register_italic(afterhours::ui::FontManager& manager, Family& family,
                     const std::string& base, std::string_view body_weight) {
    const std::string slanted = base + ".italic";
    // A base that changed family must not keep the old family's italics: a
    // rounded side would quote in a serif and nothing would say why.
    manager.fonts.erase(slanted);
    for (const char* w : {"light", "regular", "medium", "semibold", "bold"})
        manager.fonts.erase(slanted + "@" + w);
    if (!family.faces.contains("italic")) return;
    const auto loaded = [&](std::string_view weight) {
        for (const std::string& step : italic_ladder(weight)) {
            if (!family.faces.contains(step)) continue;
            const afterhours::Font face = load_face(manager, family, step);
            if (afterhours::is_font_loaded(face)) return face;
        }
        return afterhours::Font{};
    };
    const afterhours::Font body = loaded(body_weight);
    if (!afterhours::is_font_loaded(body)) return;
    manager.load_font(slanted, body);
    for (const char* w : {"light", "regular", "medium", "semibold", "bold"}) {
        const afterhours::Font face = loaded(w);
        manager.load_font(slanted + "@" + w,
                          afterhours::is_font_loaded(face) ? face : body);
    }
}

bool register_base(afterhours::ui::FontManager& manager, Family& family,
                   const std::string& base, std::string_view body_weight) {
    if (!register_plan(manager, family,
                       plan_family_aliases(base, plan_faces(family), body_weight)))
        return false;
    register_italic(manager, family, base, body_weight);
    // "@regular" as a base in its own right, not just a face. A table body
    // that borrows it still has bold and italic runs inside it, and those
    // resolve against the name the label was given.
    const std::string regular_base = base + "@regular";
    register_plan(manager, family,
                  plan_family_aliases(regular_base, plan_faces(family), "regular"));
    register_italic(manager, family, regular_base, "regular");
    return true;
}

bool ensure_family_base(afterhours::ui::FontManager& manager, Family& family) {
    if (family.base_registered) return true;
    if (!family.regular_loaded) return false;
    family.base_registered =
        register_base(manager, family, "hanabi.family." + family.choice.key, "regular");
    return family.base_registered;
}

// Register the script faces (font_plan.h kScriptFallbacks) while the
// fallback lists still have room. A face only registers where the backend's
// own cmap parser can read it and it covers its probe: a face with no
// recorded coverage reports covering everything, which would stop
// drawable_text substituting replacement marks for anything at all, emoji
// included. The price of going early is five of fontstash's twenty fallback
// slots, and what falls off the end is catalog weights whose coverage their
// regular already carries.
void load_script_fallbacks(afterhours::ui::FontManager& manager) {
    for (const ScriptFallback& script : kScriptFallbacks) {
        unsigned char* data = nullptr;
        int length = 0;
        if (native_font_data(script.key, "regular", &data, &length) == 0 ||
            data == nullptr || length <= 0)
            continue;
        afterhours::font_coverage::Ranges ranges;
        const bool usable = afterhours::font_coverage::parse_cmap(
                                data, static_cast<std::size_t>(length), ranges) &&
                            afterhours::font_coverage::covers(ranges, script.probe);
        afterhours::Font face{};
        if (usable)
            face = afterhours::load_font_from_memory(data, length, script.name);
        native_font_data_free(data);
        if (!afterhours::is_font_loaded(face)) continue;
        manager.load_font(script.name, face);
        if (audit_enabled())
            std::fprintf(stderr, "[font] script %s id=%d ranges=%zu\n", script.key,
                         face.id, ranges.size());
    }
}

void add_native_catalog() {
    const int count = native_font_faces(nullptr, 0);
    if (count <= 0) return;
    std::vector<NativeFontFace> faces(static_cast<std::size_t>(count));
    native_font_faces(faces.data(), count);
    const auto known = [](std::string_view key) -> const Choice* {
        for (const Choice& choice : kFamilyChoices)
            if (choice.key == key) return &choice;
        for (const Choice& choice : kDesignChoices)
            if (choice.key == key && key != "mac_mono") return &choice;
        for (const Choice& choice : kCodeChoices)
            if (choice.key == key) return &choice;
        return nullptr;
    };
    for (const NativeFontFace& face : faces) {
        Family* family = find_family(face.family);
        if (family == nullptr) {
            const Choice* choice = known(face.family);
            if (choice == nullptr) continue;
            runtime().catalog.push_back(Family{*choice, {}, 1.0f, false, false});
            family = &runtime().catalog.back();
        }
        family->faces[face.weight] = FaceSource{face.path, face.postscript, face.family,
                                                face.weight, face.from_data != 0};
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
    const auto bundled = [](const std::string& path) {
        return FaceSource{path, "", "", "", false};
    };

    state.catalog.push_back(Family{kFamilyChoices[0],
                                   {{"regular", bundled(regular)}}, 1.17185f, false, false});
    state.catalog.push_back(Family{kFamilyChoices[1], {{"regular", bundled(hyper)}},
                                   1.24000f, false, false});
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
            def->faces = {{"regular", bundled(regular)}};
            def->point_scale = 1.17185f;
        }
        if (Family* hyp = find_family("hyperlegible"))
            hyp->faces = {{"regular", bundled(hyper)}};
    }
    // The bundled code face, where the machine hasn't got a copy of its own.
    // An installed JetBrains Mono wins because it carries the weights the
    // bundled regular can't.
    if (find_family("jetbrains_mono") == nullptr || pinBundled) {
        if (Family* jetbrains = find_family("jetbrains_mono")) {
            jetbrains->faces = {{"regular", bundled(mono)}};
            jetbrains->point_scale = kMonoPointScale;
        } else {
            state.catalog.push_back(Family{kCodeChoices[2],
                                           {{"regular", bundled(mono)}},
                                           kMonoPointScale, false, false});
        }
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
            reference != nullptr && reference->faces.contains("regular"),
            platform != nullptr && platform->faces.contains("regular"));
        Family* def = find_family("default");
        const Family* from = state.default_source == "optimistic" ? reference
                             : state.default_source == "system"  ? platform
                                                                  : nullptr;
        if (def != nullptr && from != nullptr) {
            def->faces = from->faces;
            def->point_scale = from->point_scale;
        }
    }

    manager.load_font(afterhours::ui::UIComponent::DEFAULT_FONT,
                      regular.c_str());
    manager.load_font("mono", mono.c_str());
    // The renderer's fallback mesh can only use faces somebody loaded, and
    // nobody loaded a symbols face: SYMBOL_FONT aliased the text face
    // itself, so \u2726 and friends became replacement marks. CJK, Hebrew
    // and Arabic were missing for a longer version of the same reason. This
    // comment used to write the system faces off as collections with CFF
    // outlines the rasteriser cannot draw, and only half of that was ever
    // true: stb_truetype reads CFF Type 2, CID-keyed or not, while a .ttc at
    // offset zero isn't a font and the coverage parser returns nothing for
    // one. The collection rebuild Menlo already needed answers both, so the
    // script faces load here too, from bytes, with real cmaps the loader
    // checks before registering anything. Colour emoji stays out, because
    // its pictures are sbix bitmaps and its outlines are empty.
    //
    // Symbols and scripts both load after mono, so glyphs that already
    // resolved keep the face they had, and before the catalog, so they take
    // fallback slots ahead of weights nobody has picked yet.
    if (allow_native()) {
        for (const auto& [name, path] :
             {std::pair{"hanabi.symbols", "/System/Library/Fonts/Apple Symbols.ttf"},
              std::pair{"hanabi.dingbats", "/System/Library/Fonts/ZapfDingbats.ttf"}}) {
            std::FILE* f = std::fopen(path, "rb");
            if (f == nullptr) continue;
            std::fclose(f);
            manager.load_font(name, path);
        }
        load_script_fallbacks(manager);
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
    // Nothing seeds a catalog name here. The bundled regular behind
    // DEFAULT_FONT is a stand-in until apply() runs, and giving it the
    // default family's own registered name as well is what let it answer
    // for the real face all session.
    //
    // Until apply() runs, every weight alias draws the bundled regular and the
    // report says so (fallback): a component asking for a weight before the
    // preference is applied gets text, not a missing-font warning. Code gets
    // the same treatment, because tool names already ask "mono" for a
    // semibold and shouldn't warn their way through boot.
    {
        const std::string base = afterhours::ui::UIComponent::DEFAULT_FONT;
        const afterhours::Font bundled_regular = manager.get_font(base);
        state.report.clear();
        for (const char* w : {"light", "medium", "semibold", "bold"}) {
            const std::string alias = base + "@" + w;
            manager.load_font(alias, bundled_regular);
            state.report.push_back(
                {AliasPlan{alias, w, "regular", regular, true}, "default",
                 afterhours::is_font_loaded(bundled_regular)});
        }
        const afterhours::Font bundled_mono = manager.get_font("mono");
        for (const char* w : {"light", "regular", "medium", "semibold", "bold"})
            manager.load_font(std::string("mono@") + w, bundled_mono);
    }

    // The default family's weighted base first, so chrome italics have
    // somewhere to resolve and its faces take their fallback slots ahead of
    // families nobody picked yet. Fontstash holds twenty fallbacks per
    // face, and a catalog this size can fill them.
    if (Family* family = find_family("default"); family != nullptr) {
        family->regular_loaded = family->faces.contains("regular") &&
                                 afterhours::is_font_loaded(
                                     load_face(manager, *family, "regular"));
        ensure_family_base(manager, *family);
    }
    // A family earns its place in a row by loading, not by being named, and
    // regular is where preload stops for the rest. Heavier weights and
    // italics register on demand -- through family_face, a side, the code
    // face or apply() -- because bold for a family nobody picked is boot
    // time spent on a settings row, and the designs made that cost visible.
    for (auto& family : state.catalog)
        if (!family.regular_loaded && family.faces.contains("regular"))
            family.regular_loaded =
                afterhours::is_font_loaded(load_face(manager, family, "regular"));

    const auto visible = [](std::string_view key) {
        const Family* family = find_family(key);
        return family != nullptr && family->regular_loaded;
    };
    for (const auto& choice : kFamilyChoices)
        if (visible(choice.key)) state.visible_families.push_back(choice);
    state.visible_side_families = state.visible_families;
    for (const auto& choice : kDesignChoices)
        if (visible(choice.key)) state.visible_side_families.push_back(choice);
    for (const auto& choice : kCodeChoices)
        if (visible(choice.key)) state.visible_code_families.push_back(choice);
    state.ready = true;
    if (audit_enabled()) {
        for (const Family& family : state.catalog) {
            std::string faces;
            for (const auto& [weight, source] : family.faces)
                faces += (faces.empty() ? "" : ",") + weight +
                         (source.from_data ? "(data)" : "");
            std::fprintf(stderr, "[font] catalog %s regular=%s scale=%.5f faces=%s\n",
                         family.choice.key.c_str(),
                         family.regular_loaded ? "loaded" : "MISSING",
                         family.point_scale, faces.c_str());
        }
    }
}

const std::vector<Choice>& families() { return runtime().visible_families; }
const std::vector<Choice>& side_families() {
    return runtime().visible_side_families;
}
const std::vector<Choice>& code_families() {
    return runtime().visible_code_families;
}

const std::vector<Choice>& weights() {
    static const std::vector<Choice> values(kWeightChoices.begin(),
                                            kWeightChoices.end());
    return values;
}

const std::vector<Choice>& side_weights() {
    static const std::vector<Choice> values(kSideWeightChoices.begin(),
                                            kSideWeightChoices.end());
    return values;
}

bool family_available(std::string_view key) {
    const Family* family = find_family(key);
    return family != nullptr && family->regular_loaded;
}

bool weight_available(std::string_view family, std::string_view weight) {
    const Family* found = find_family(family);
    return found != nullptr && found->regular_loaded && found->faces.contains(weight);
}

std::string face_name(std::string_view family, std::string_view weight) {
    auto* manager = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    Family* found = find_family(effective_family(family));
    if (manager == nullptr || found == nullptr) return {};
    const std::string w = effective_weight(found->choice.key, weight);
    if (!afterhours::is_font_loaded(load_face(*manager, *found, w))) return {};
    return registered_name(found->choice.key, w);
}

Face family_face(std::string_view family) {
    auto* manager = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    Family* found = find_family(family);
    if (manager == nullptr || found == nullptr || !found->regular_loaded) return {};
    if (!ensure_family_base(*manager, *found)) return {};
    return {"hanabi.family." + found->choice.key, found->point_scale};
}

Face side_face(bool user, std::string_view family, std::string_view weight) {
    Runtime& state = runtime();
    auto* manager = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    if (manager == nullptr || !state.ready) return {};
    const std::string wanted_weight =
        weight == "light" || weight == "medium" || weight == "semibold" ||
                weight == "bold"
            ? std::string(weight)
            : "regular";
    // An unknown or unloaded key is no choice, which is what a face carried
    // from another Mac should mean here.
    std::string key = family_available(family) ? std::string(family) : std::string();
    if (key.empty()) {
        if (state.applied_family.empty() || state.applied_family == "default")
            key = family_available("system") ? "system" : "default";
        else if (wanted_weight == "regular")
            return {};  // the chosen app face already is this side's face
        else
            key = state.applied_family;
    }
    Family* found = find_family(key);
    if (found == nullptr || !found->regular_loaded) return {};
    const std::string base = user ? "hanabi.side.user" : "hanabi.side.assistant";
    const std::string applied = key + "|" + wanted_weight;
    std::string& held = state.side_applied[user ? 0 : 1];
    if (held != applied) {
        if (!register_base(*manager, *found, base, wanted_weight)) return {};
        held = applied;
        invalidate_text();
        if (audit_enabled())
            std::fprintf(stderr, "[font] side=%s family=%s weight=%s scale=%.5f\n",
                         user ? "user" : "assistant", key.c_str(),
                         wanted_weight.c_str(), found->point_scale);
    }
    return {base, found->point_scale};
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
    // A family base may not have registered its italics yet, because the
    // designs load on demand.
    constexpr std::string_view kPrefix = "hanabi.family.";
    if (upright.compare(0, kPrefix.size(), kPrefix) == 0)
        if (Family* family = find_family(std::string_view(upright).substr(kPrefix.size())))
            ensure_family_base(*manager, *family);
    const std::string slanted = upright + ".italic";
    const auto it = manager->fonts.find(slanted);
    return it != manager->fonts.end() && afterhours::is_font_loaded(it->second)
               ? slanted
               : std::string();
}

bool family_weight_is_real(std::string_view family, std::string_view weight) {
    Family* found = find_family(family);
    if (found == nullptr || !found->regular_loaded || !found->faces.contains(weight) ||
        !found->faces.contains("regular") ||
        found->faces.at(std::string(weight)).identity() ==
            found->faces.at("regular").identity())
        return false;
    auto* manager = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    if (manager == nullptr || !ensure_family_base(*manager, *found)) return false;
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

std::string effective_code_family(std::string_view requested) {
    for (const Choice& choice : runtime().visible_code_families)
        if (choice.key == requested) return choice.key;
    return family_available("jetbrains_mono") ? "jetbrains_mono" : std::string();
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
    Family* faces_of = selected->regular_loaded ? selected : fallback;
    const afterhours::Font regular = load_face(manager, *faces_of, "regular");

    // One real face per alias, from the family's own faces; a weight the
    // family lacks falls down its ladder and the report says so. The
    // registration IS the plan: nothing is registered that the report does
    // not list, and nothing listed that was not registered.
    // The REQUESTED emphasis goes to the plan, not the availability-clamped
    // one: a chosen Semibold on a family with no such face is a fallback the
    // report must call a fallback, not "emphasis off by choice".
    state.report.clear();
    if (!register_plan(manager, *faces_of,
                       plan_aliases(plan_faces(*faces_of), emphasis), &state.report))
        return;
    const afterhours::Font emphasized = manager.get_font(
        afterhours::ui::UIComponent::DEFAULT_FONT + std::string("@semibold"));
    const std::string base = afterhours::ui::UIComponent::DEFAULT_FONT;
    manager.set_active(base);

    theme::type::set_chrome_point_scale(faces_of->point_scale);
    theme::type::set_point_scale(faces_of->point_scale);
    auto& sizing = afterhours::ui::imm::ThemeDefaults::get().theme.font_sizing;
    sizing.small = theme::type::CAPTION;
    sizing.medium = theme::type::CHROME_BODY;
    sizing.large = theme::type::HEADING;
    sizing.xl = theme::type::LARGE_TITLE;
    // A label that forgets its size lands on the ramp's body step, and it
    // follows the face: the default is a pixel height, so a number written
    // once at boot would mean a different point size after every swap.
    afterhours::ui::imm::UIStylingDefaults::get().set_default_font(
        afterhours::ui::UIComponent::DEFAULT_FONT,
        afterhours::ui::pixels(theme::type::CHROME_BODY));
    // A font swap is app configuration, not a one-frame override, so it has to
    // reach the slot begin_frame restores from (ui/theme_config.h).
    hanabi::ui::publish_app_theme();

    state.applied_family = selected_family;
    state.applied_emphasis = selected_emphasis;
    invalidate_text();
    if (audit_enabled()) {
        const char* sample = "Agentcloud Wg 0123456789";
        const float sampleSize = 13.0f * faces_of->point_scale;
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
                     faces_of->point_scale,
                     afterhours::graphics::metal_detail::dpi_scale(), regularAdvance,
                     regularBox.x, regularBox.y, emphasisAdvance, emphasisBox.x,
                     emphasisBox.y);
    }
}

void apply_code(afterhours::ui::FontManager& manager, std::string_view family,
                int explicit_points) {
    Runtime& state = runtime();
    if (!state.ready) preload(manager);
    const std::string key = effective_code_family(family);
    const float resolved =
        static_cast<float>(resolve_code_points(explicit_points));
    if (state.applied_code_family == key &&
        state.code_resolved_points == resolved && !key.empty())
        return;
    Family* selected = key.empty() ? nullptr : find_family(key);
    if (selected == nullptr || !selected->regular_loaded) {
        // Nothing loaded, bundled face included. The stand-in behind "mono"
        // from preload stays, and the size still resolves so call sites
        // round against the reader's choice rather than a stale number.
        state.code_resolved_points = resolved;
        state.applied_code_family.clear();
        state.code_report.clear();
        invalidate_text();
        return;
    }
    state.code_report.clear();
    if (!register_plan(manager, *selected, plan_code_aliases(plan_faces(*selected)),
                       &state.code_report))
        return;
    register_italic(manager, *selected, "mono", "regular");
    state.applied_code_family = key;
    state.mono_point_scale = selected->point_scale;
    state.code_resolved_points = resolved;
    invalidate_text();
    if (audit_enabled()) {
        for (const AliasReport& r : state.code_report)
            std::fprintf(stderr, "[font] alias=%s wanted=%s got=%s%s family=%s file=%s%s\n",
                         r.plan.alias.c_str(), r.plan.wanted.c_str(),
                         r.plan.weight.c_str(), r.plan.fallback ? " (fallback)" : "",
                         r.family.c_str(), r.plan.path.c_str(),
                         r.loaded ? "" : " NOT LOADED");
        std::fprintf(stderr,
                     "[font] code requested=%.*s/%d effective=%s resolved=%.0f "
                     "scale=%.5f epoch=%u\n",
                     static_cast<int>(family.size()), family.data(), explicit_points,
                     key.c_str(), resolved, state.mono_point_scale,
                     hanabi::text::font_epoch());
    }
}

float mono_point_scale() { return runtime().mono_point_scale; }
float code_resolved_points() { return runtime().code_resolved_points; }
const std::vector<AliasReport>& report() { return runtime().report; }
const std::vector<AliasReport>& code_report() { return runtime().code_report; }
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

float measure_advance_in(const char* font_name, const char* text, float size,
                         afterhours::colors::FontWeight weight) {
    if (font_name == nullptr || *font_name == '\0') return 0.0f;
    std::string face = font_name;
    if (auto* manager = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::ui::FontManager>())
        face = manager->resolve_weighted(face, weight);
    return advance_in_registered(face, text, size);
}

bool face_has_glyph(const char* font_name, std::uint32_t codepoint) {
    auto* manager = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    if (manager == nullptr) return false;
    const std::string name =
        font_name == nullptr || *font_name == '\0'
            ? std::string(afterhours::ui::UIComponent::DEFAULT_FONT)
            : std::string(font_name);
    // The cmap the loader recorded for the face behind this name. Parsing a
    // family and weight back out of the name couldn't read a weighted base
    // at all -- "hanabi.family.system" named a family called "family" -- and
    // it can't read a collection member or a design either, because neither
    // has a file that stands for it alone.
    const auto it = manager->fonts.find(name);
    if (it == manager->fonts.end() || !afterhours::is_font_loaded(it->second))
        return false;
    return afterhours::font_has_glyph(it->second, static_cast<int>(codepoint));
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

