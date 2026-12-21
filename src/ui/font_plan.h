#pragma once
// The pure part of the font loader: which real face each weight alias draws,
// which installed family "default" means, how the code and per-side sizes
// resolve, and how a face CoreText can describe becomes the standalone sfnt
// the rasteriser can open. Header-only and free of the graphics backend so a
// unit test can drive exactly the rules the loader registers.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "design_tokens.h"

namespace hanabi::fonts {

// afterhours::ui::UIComponent::DEFAULT_FONT, spelled here so this header needs
// no UI include; font_system.cpp asserts the two agree.
inline constexpr const char* kDefaultFontName = "__default";

// -- The plan: which real face each weight alias draws -----------------------
// Afterhours resolves a component's weight by exact name: `__default@semibold`
// must be REGISTERED, or the text draws `__default` at its normal weight
// (FontManager::resolve_weighted). Nothing is synthesized, so every alias has
// to name a real face. `plan_aliases` decides which, from the faces a family
// actually has (weight -> source) and the reader's Emphasis preference:
//   * `__default` is always the family's regular face, and `@light` is a real
//     light face where the machine has one.
//   * "regular" as the Emphasis preference means NO emphasis: the heavier
//     aliases are the regular face, by choice (reported as the preference,
//     not a fallback). Light isn't emphasis, so it keeps its own face.
//   * otherwise `@semibold` -- the app's EMPHASIS token -- is the chosen
//     weight, and the other aliases take their own faces, each falling down
//     its ladder to the nearest REAL face the family has and saying so:
//     `fallback` is true whenever the alias did not get the weight it names.
// A source is a file path where a face has one, but two members of a
// collection share a path, so the loader takes the row's `weight` back to
// the catalog rather than trusting `path` to identify a face.
// Pure, so the rule is unit-tested against fake catalogs; registration uses
// exactly what these functions return.
struct AliasPlan {
    std::string alias;   // "__default", "__default@semibold", "mono@bold", ...
    std::string wanted;  // the weight the alias names
    std::string weight;  // the weight of the face it actually got
    std::string path;    // where that face came from, for the report
    bool fallback = false;
    bool operator==(const AliasPlan&) const = default;
};

using PlanFaces = std::vector<std::pair<std::string, std::string>>;

// The ladder a weight falls down: itself first, then toward regular. A
// heavier ask never gets lighter than regular, and light never wraps around
// to bold on a family that lacks it.
inline std::vector<std::string> weight_ladder(std::string_view wanted) {
    if (wanted == "bold") return {"bold", "semibold", "medium", "regular"};
    if (wanted == "semibold") return {"semibold", "medium", "regular"};
    if (wanted == "medium") return {"medium", "regular"};
    if (wanted == "light") return {"light", "regular"};
    return {"regular"};
}

// Code differs in one place, and it's the reference's rule: a semibold
// request resolves to bold before it gives up. Menlo and the reference's
// bundled code family carry regular and bold alone, so falling down instead
// would draw a tool name in regular beside a bold face sitting unused. A
// family with a real semibold still draws it.
inline std::vector<std::string> code_weight_ladder(std::string_view wanted) {
    if (wanted == "semibold") return {"semibold", "bold", "medium", "regular"};
    return weight_ladder(wanted);
}

namespace font_plan_detail {

inline AliasPlan resolve_alias(std::string_view base, std::string_view suffix,
                               std::string_view wanted,
                               const std::vector<std::string>& ladder,
                               const PlanFaces& faces) {
    const auto source_of = [&](std::string_view w) -> const std::string* {
        for (const auto& [weight, source] : faces)
            if (weight == w) return &source;
        return nullptr;
    };
    AliasPlan row;
    row.alias = std::string(base) + std::string(suffix);
    row.wanted = std::string(wanted);
    for (const std::string& step : ladder) {
        if (const std::string* source = source_of(step)) {
            row.weight = step;
            row.path = *source;
            row.fallback = step != wanted;
            return row;
        }
    }
    row.weight = "regular";
    if (const std::string* source = source_of("regular")) row.path = *source;
    row.fallback = wanted != "regular";
    return row;
}

}  // namespace font_plan_detail

inline std::vector<AliasPlan> plan_aliases(const PlanFaces& faces,
                                           std::string_view emphasis) {
    using font_plan_detail::resolve_alias;
    const std::string base = kDefaultFontName;
    std::vector<AliasPlan> out;
    out.push_back(resolve_alias(base, "", "regular", weight_ladder("regular"), faces));
    out.push_back(resolve_alias(base, "@light", "light", weight_ladder("light"), faces));
    if (emphasis == "regular") {
        // Emphasis off, by preference: every heavier alias is the regular
        // face, and that is the choice, not a fallback.
        for (const char* w : {"medium", "semibold", "bold"}) {
            AliasPlan row = resolve_alias(base, std::string("@") + w, w,
                                          weight_ladder("regular"), faces);
            row.fallback = false;
            out.push_back(row);
        }
        return out;
    }
    out.push_back(resolve_alias(base, "@medium", "medium", weight_ladder("medium"), faces));
    // The app's EMPHASIS token draws the CHOSEN weight -- what the Emphasis
    // setting means -- so its fallback flag is against that choice.
    {
        AliasPlan row = resolve_alias(base, "@semibold", emphasis,
                                      weight_ladder(emphasis), faces);
        row.wanted = "semibold";
        row.fallback = row.weight != emphasis;
        out.push_back(row);
    }
    out.push_back(resolve_alias(base, "@bold", "bold", weight_ladder("bold"), faces));
    return out;
}

// One family's weighted base, with `body_weight` under the bare name so a
// caller that asks for no weight draws that side's chosen weight. The named
// aliases stay true to their names -- a bold side's headings and bold runs
// still resolve against the real semibold and bold, rather than everything
// collapsing onto the body face. `@regular` exists for the few roles the
// sheets state in regular whatever the body wears (a table body); the
// library's Regular resolution returns the bare base and can't name it.
inline std::vector<AliasPlan> plan_family_aliases(std::string_view base,
                                                  const PlanFaces& faces,
                                                  std::string_view body_weight = "regular") {
    using font_plan_detail::resolve_alias;
    std::vector<AliasPlan> out;
    out.push_back(resolve_alias(base, "", body_weight, weight_ladder(body_weight), faces));
    for (const char* w : {"light", "regular", "medium", "semibold", "bold"})
        out.push_back(resolve_alias(base, std::string("@") + w, w, weight_ladder(w), faces));
    return out;
}

// The code face as every call site already asks for it: "mono" with its
// weights beside it. The Emphasis preference doesn't reach code -- a reader
// who turned chrome emphasis off didn't ask for regular tool names.
inline std::vector<AliasPlan> plan_code_aliases(const PlanFaces& faces) {
    using font_plan_detail::resolve_alias;
    std::vector<AliasPlan> out;
    out.push_back(resolve_alias("mono", "", "regular", code_weight_ladder("regular"), faces));
    for (const char* w : {"light", "regular", "medium", "semibold", "bold"})
        out.push_back(resolve_alias("mono", std::string("@") + w, w,
                                    code_weight_ladder(w), faces));
    return out;
}

// Which installed family the "default" (Standard) choice resolves to: the
// reference's own default face where it is installed, the platform UI face
// where only that is, the bundled face otherwise. Pure; `default_source()`
// reports the one preload picked.
inline std::string pick_default_source(bool has_reference_face, bool has_platform_face) {
    if (has_reference_face) return "optimistic";
    if (has_platform_face) return "system";
    return "bundled";
}

// -- Sizes the reader can name -----------------------------------------------
// Code's 13 is a ratio, not a drawn size (design_tokens.h §3.5): an explicit
// size in 10-20 wins, and unset stays unset in the settings file so nothing
// here pretends a code viewer was consulted. There is no code-viewer setting
// to read, so unset resolves straight to 13.
inline int resolve_code_points(int explicit_points) {
    if (explicit_points <= 0)
        return static_cast<int>(theme::type_scale::kCodeReferenceSize);
    return std::clamp(explicit_points,
                      static_cast<int>(theme::type_scale::kCodeExplicitMin),
                      static_cast<int>(theme::type_scale::kCodeExplicitMax));
}

// A side stores a scale, because that's what the transcript multiplies, but
// the reader picks points. Older installs carry 0.9 or 1.15 from the
// Smaller/Same/Larger row; the nearest point size is what the stepper shows,
// and their scale doesn't move until they actually step it.
inline int clamp_side_points(int points) {
    return std::clamp(points, static_cast<int>(theme::type_scale::kSideMinPoints),
                      static_cast<int>(theme::type_scale::kSideMaxPoints));
}
inline int side_points_from_scale(double scale) {
    if (!std::isfinite(scale) || scale <= 0.0)
        return static_cast<int>(theme::type_scale::kSideDefaultPoints);
    return clamp_side_points(static_cast<int>(
        std::lround(scale * static_cast<double>(theme::type_scale::kSideDefaultPoints))));
}
inline double side_scale_from_points(int points) {
    return static_cast<double>(clamp_side_points(points)) /
           static_cast<double>(theme::type_scale::kSideDefaultPoints);
}

// -- Script fallbacks --------------------------------------------------------
// The faces that exist only so the renderer's fallback mesh has somewhere to
// go. Nobody picks these in Settings and no call site names them; preload
// loads them early, in this order, because fontstash holds twenty fallbacks
// per face and a face loaded after the catalog's weights would not fit in
// every list. Order is also precedence for a codepoint several faces carry:
// the Chinese face goes first because it covers simplified and traditional
// han plus kana, the Japanese face catches what it lacks (halfwidth kana,
// Japanese-only kanji), and Hangul, Hebrew and Arabic barely overlap anyone.
//
// `probe` is a codepoint the face must cover before it registers. The
// coverage parser answering nothing reads as covering everything in the
// backend, which would disable replacement marks app-wide, so a face whose
// cmap can't be read -- or doesn't hold its own script -- doesn't load.
//
// Colour emoji is deliberately absent. Apple Color Emoji's outlines are
// empty (the pictures are sbix bitmaps), so loading it would turn a visible
// replacement mark into blank space; a tofu diamond is the honest answer
// until the renderer can draw colour glyphs.
struct ScriptFallback {
    const char* key;    // what native_font_data is asked for
    const char* name;   // the registered font name
    std::uint32_t probe;
};
inline constexpr ScriptFallback kScriptFallbacks[] = {
    {"script_zh", "hanabi.script.zh", 0x6C49},  // 汉 han
    {"script_ja", "hanabi.script.ja", 0x3042},  // あ hiragana
    {"script_ko", "hanabi.script.ko", 0xD55C},  // 한 hangul
    {"script_he", "hanabi.script.he", 0x05D0},  // א alef
    {"script_ar", "hanabi.script.ar", 0x0627},  // ا alef
};
// The pixel height every script face is normalised to, as (ascender -
// descender) / em. Fontstash sizes a fallback glyph by the fallback face's
// own hhea, while the size it is handed already carries the base face's
// point-to-pixel scale -- 1.29 for the reference chrome face, 1.19 for the
// platform face the transcript wears, 1.17 for the bundled one. Hiragino's
// hhea spans exactly one em, so left alone its glyphs would come out about a
// quarter larger than the Latin beside them. 1.20 sits between the bases a
// script glyph actually falls back from, which is as close as one number
// gets when the base isn't known at load.
inline constexpr float kScriptPixelHeight = 1.20f;

// -- A standalone face out of a collection or a variation --------------------
// The rasteriser initialises a font at offset zero and ignores variation
// tables entirely, which rules out two of the faces a Mac actually ships.
// Menlo is a .ttc, and offset zero of a collection isn't a font. The Mac
// monospace is variable with Light as its default instance, so loading the
// file as it stands draws light code and calls it regular; the serif's
// default sits at its largest optical size, which isn't the face a 13pt
// message wears either.
//
// CoreText knows both answers. Its table copy is member-specific, so a
// collection member reassembles exactly, and its glyph outlines and advances
// carry the variation and tracking it resolved. The collection and variation
// facts live in native_extras.mm; the bytes are built here, where a test can
// read them back.
namespace sfnt {

using Bytes = std::vector<std::uint8_t>;

struct Table {
    std::string tag;  // exactly four characters
    Bytes bytes;
};

// One glyph as CoreText outlined it, in font units. Contours carry on- and
// off-curve points in order; instantiate() drops the repeat a closed path
// leaves at the end.
struct Point {
    int x = 0;
    int y = 0;
    bool on_curve = true;
    bool operator==(const Point&) const = default;
};
using Contour = std::vector<Point>;
struct Glyph {
    std::vector<Contour> contours;
    int advance = 0;
};

namespace detail {

inline void put_u16(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}
inline void put_i16(Bytes& out, int value) {
    put_u16(out, static_cast<std::uint32_t>(static_cast<std::int16_t>(
                     std::clamp(value, -32768, 32767))));
}
inline void put_u32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}
inline void write_u16(Bytes& in, std::size_t at, std::uint32_t value) {
    if (at + 2 > in.size()) return;
    in[at] = static_cast<std::uint8_t>(value >> 8);
    in[at + 1] = static_cast<std::uint8_t>(value);
}
inline void write_i16(Bytes& in, std::size_t at, int value) {
    write_u16(in, at, static_cast<std::uint32_t>(static_cast<std::int16_t>(
                          std::clamp(value, -32768, 32767))));
}
inline void write_u32(Bytes& in, std::size_t at, std::uint32_t value) {
    if (at + 4 > in.size()) return;
    in[at] = static_cast<std::uint8_t>(value >> 24);
    in[at + 1] = static_cast<std::uint8_t>(value >> 16);
    in[at + 2] = static_cast<std::uint8_t>(value >> 8);
    in[at + 3] = static_cast<std::uint8_t>(value);
}
inline std::uint32_t checksum(const std::uint8_t* data, std::size_t size) {
    std::uint32_t sum = 0;
    for (std::size_t at = 0; at < size; at += 4) {
        std::uint32_t word = 0;
        for (std::size_t k = 0; k < 4; ++k)
            word = (word << 8) | (at + k < size ? data[at + k] : 0);
        sum += word;
    }
    return sum;
}
inline std::uint32_t read_u16(const Bytes& in, std::size_t at) {
    return at + 2 <= in.size()
               ? (static_cast<std::uint32_t>(in[at]) << 8) | in[at + 1]
               : 0;
}
inline int read_i16(const Bytes& in, std::size_t at) {
    return static_cast<std::int16_t>(read_u16(in, at));
}
inline Table* find_table(std::vector<Table>& tables, std::string_view tag) {
    for (Table& table : tables)
        if (table.tag == tag) return &table;
    return nullptr;
}
inline void set_table(std::vector<Table>& tables, std::string tag, Bytes bytes) {
    if (Table* table = find_table(tables, tag)) {
        table->bytes = std::move(bytes);
        return;
    }
    tables.push_back(Table{std::move(tag), std::move(bytes)});
}

}  // namespace detail

// Assemble tables into one sfnt. Empty when the set can't be a font the
// rasteriser will open, because a face that fails here shouldn't reach a
// settings row. `head`'s checksum adjustment is computed rather than
// copied: the copied value described a different file.
inline Bytes assemble(std::vector<Table> tables) {
    std::sort(tables.begin(), tables.end(),
              [](const Table& a, const Table& b) { return a.tag < b.tag; });
    tables.erase(std::unique(tables.begin(), tables.end(),
                             [](const Table& a, const Table& b) { return a.tag == b.tag; }),
                 tables.end());
    const auto have = [&](std::string_view tag) {
        return detail::find_table(tables, tag) != nullptr;
    };
    for (const Table& table : tables)
        if (table.tag.size() != 4) return {};
    const bool outlines = (have("glyf") && have("loca")) || have("CFF ");
    if (!have("cmap") || !have("head") || !have("hhea") || !have("hmtx") || !outlines)
        return {};
    if (Table* head = detail::find_table(tables, "head"))
        detail::write_u32(head->bytes, 8, 0);

    const std::size_t count = tables.size();
    std::size_t power = 1;
    std::size_t selector = 0;
    while (power * 2 <= count) {
        power *= 2;
        ++selector;
    }
    Bytes out;
    const bool cff = have("CFF ") && !have("glyf");
    detail::put_u32(out, cff ? 0x4F54544Fu : 0x00010000u);  // 'OTTO' or 1.0
    detail::put_u16(out, static_cast<std::uint32_t>(count));
    detail::put_u16(out, static_cast<std::uint32_t>(power * 16));
    detail::put_u16(out, static_cast<std::uint32_t>(selector));
    detail::put_u16(out, static_cast<std::uint32_t>(count * 16 - power * 16));

    std::size_t offset = 12 + count * 16;
    std::vector<std::size_t> offsets;
    for (const Table& table : tables) {
        offset = (offset + 3) & ~std::size_t{3};
        offsets.push_back(offset);
        offset += table.bytes.size();
    }
    std::size_t head_offset = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const Table& table = tables[i];
        for (char c : table.tag) out.push_back(static_cast<std::uint8_t>(c));
        detail::put_u32(out, detail::checksum(table.bytes.data(), table.bytes.size()));
        detail::put_u32(out, static_cast<std::uint32_t>(offsets[i]));
        detail::put_u32(out, static_cast<std::uint32_t>(table.bytes.size()));
        if (table.tag == "head") head_offset = offsets[i];
    }
    for (std::size_t i = 0; i < count; ++i) {
        out.resize(offsets[i], 0);
        out.insert(out.end(), tables[i].bytes.begin(), tables[i].bytes.end());
    }
    out.resize((out.size() + 3) & ~std::size_t{3}, 0);
    detail::write_u32(out, head_offset + 8,
                      0xB1B0AFBAu - detail::checksum(out.data(), out.size()));
    return out;
}

// Replace a variable face's outlines and advances with the instance
// CoreText resolved, and drop the tables that described the variation.
// Hinting goes with them: the rasteriser never ran it, and the programs
// address points that no longer sit where they did. `weight_class` is the
// OS/2 weight of the instance (300-700), or zero to leave the copy alone.
// False when the tables aren't a glyf face this can instantiate.
inline bool instantiate(std::vector<Table>& tables,
                        const std::vector<Glyph>& glyphs, int weight_class) {
    if (glyphs.empty() || glyphs.size() > 0xFFFF) return false;
    Table* head = detail::find_table(tables, "head");
    Table* hhea = detail::find_table(tables, "hhea");
    Table* maxp = detail::find_table(tables, "maxp");
    if (head == nullptr || hhea == nullptr || maxp == nullptr ||
        detail::find_table(tables, "CFF ") != nullptr)
        return false;
    if (head->bytes.size() < 54 || hhea->bytes.size() < 36 || maxp->bytes.size() < 6)
        return false;

    Bytes glyf;
    Bytes loca;
    Bytes hmtx;
    int font_x_min = 0, font_y_min = 0, font_x_max = 0, font_y_max = 0;
    int advance_max = 0, min_lsb = 0, min_rsb = 0, x_max_extent = 0;
    std::size_t max_points = 0, max_contours = 0;
    bool first_ink = true;
    for (const Glyph& glyph : glyphs) {
        while (glyf.size() % 4 != 0) glyf.push_back(0);
        detail::put_u32(loca, static_cast<std::uint32_t>(glyf.size()));
        std::vector<Contour> contours;
        for (const Contour& raw : glyph.contours) {
            Contour contour;
            for (const Point& point : raw)
                if (contour.empty() || !(contour.back() == point)) contour.push_back(point);
            // A closed path may repeat its first point at the end. TrueType
            // contours close by wrapping, and the repeat would leave a
            // zero-length segment for the rasteriser to trip over.
            while (contour.size() > 1 && contour.back().on_curve &&
                   contour.front().on_curve && contour.back().x == contour.front().x &&
                   contour.back().y == contour.front().y)
                contour.pop_back();
            if (contour.size() >= 2) contours.push_back(std::move(contour));
        }
        int x_min = 0, y_min = 0, x_max = 0, y_max = 0;
        std::size_t points = 0;
        if (!contours.empty()) {
            bool first = true;
            for (const Contour& contour : contours) {
                points += contour.size();
                for (const Point& point : contour) {
                    if (first) {
                        x_min = x_max = point.x;
                        y_min = y_max = point.y;
                        first = false;
                    }
                    x_min = std::min(x_min, point.x);
                    y_min = std::min(y_min, point.y);
                    x_max = std::max(x_max, point.x);
                    y_max = std::max(y_max, point.y);
                }
            }
            if (contours.size() > 0x7FFF || points > 0xFFFF) return false;
            detail::put_i16(glyf, static_cast<int>(contours.size()));
            detail::put_i16(glyf, x_min);
            detail::put_i16(glyf, y_min);
            detail::put_i16(glyf, x_max);
            detail::put_i16(glyf, y_max);
            std::size_t end = 0;
            for (const Contour& contour : contours) {
                end += contour.size();
                detail::put_u16(glyf, static_cast<std::uint32_t>(end - 1));
            }
            detail::put_u16(glyf, 0);  // no instructions
            // Plain int16 deltas for every point. The short and repeat
            // encodings would shrink a face nobody stores, and each one is
            // another way to write a coordinate the rasteriser reads back
            // differently.
            for (const Contour& contour : contours)
                for (const Point& point : contour)
                    glyf.push_back(point.on_curve ? 1 : 0);
            int previous = 0;
            for (const Contour& contour : contours)
                for (const Point& point : contour) {
                    detail::put_i16(glyf, point.x - previous);
                    previous = point.x;
                }
            previous = 0;
            for (const Contour& contour : contours)
                for (const Point& point : contour) {
                    detail::put_i16(glyf, point.y - previous);
                    previous = point.y;
                }
            max_points = std::max(max_points, points);
            max_contours = std::max(max_contours, contours.size());
            if (first_ink) {
                font_x_min = x_min;
                font_y_min = y_min;
                font_x_max = x_max;
                font_y_max = y_max;
                first_ink = false;
            } else {
                font_x_min = std::min(font_x_min, x_min);
                font_y_min = std::min(font_y_min, y_min);
                font_x_max = std::max(font_x_max, x_max);
                font_y_max = std::max(font_y_max, y_max);
            }
        }
        const int advance = std::clamp(glyph.advance, 0, 0xFFFF);
        detail::put_u16(hmtx, static_cast<std::uint32_t>(advance));
        detail::put_i16(hmtx, contours.empty() ? 0 : x_min);
        advance_max = std::max(advance_max, advance);
        if (!contours.empty()) {
            min_lsb = std::min(min_lsb, x_min);
            min_rsb = std::min(min_rsb, advance - x_max);
            x_max_extent = std::max(x_max_extent, x_max);
        }
    }
    while (glyf.size() % 4 != 0) glyf.push_back(0);
    detail::put_u32(loca, static_cast<std::uint32_t>(glyf.size()));
    if (first_ink) return false;  // a face with no ink at all isn't a face

    detail::set_table(tables, "glyf", std::move(glyf));
    detail::set_table(tables, "loca", std::move(loca));
    detail::set_table(tables, "hmtx", std::move(hmtx));
    // The variation is resolved now, so the tables that described it would
    // only tell another reader to move points that already moved. Layout
    // tables address glyph ids, which didn't change, and stay.
    std::erase_if(tables, [](const Table& table) {
        static constexpr std::string_view kGone[] = {
            "avar", "fvar", "gvar", "HVAR", "MVAR", "STAT", "VVAR",
            "cvt ", "fpgm", "prep", "hdmx", "DSIG", "trak"};
        for (std::string_view tag : kGone)
            if (table.tag == tag) return true;
        return false;
    });

    head = detail::find_table(tables, "head");
    hhea = detail::find_table(tables, "hhea");
    maxp = detail::find_table(tables, "maxp");
    detail::write_i16(head->bytes, 36, font_x_min);
    detail::write_i16(head->bytes, 38, font_y_min);
    detail::write_i16(head->bytes, 40, font_x_max);
    detail::write_i16(head->bytes, 42, font_y_max);
    detail::write_i16(head->bytes, 50, 1);  // long loca
    detail::write_u16(hhea->bytes, 10, static_cast<std::uint32_t>(advance_max));
    detail::write_i16(hhea->bytes, 12, min_lsb);
    detail::write_i16(hhea->bytes, 14, min_rsb);
    detail::write_i16(hhea->bytes, 16, x_max_extent);
    detail::write_i16(hhea->bytes, 32, 0);  // metricDataFormat
    detail::write_u16(hhea->bytes, 34, static_cast<std::uint32_t>(glyphs.size()));
    detail::write_u16(maxp->bytes, 4, static_cast<std::uint32_t>(glyphs.size()));
    if (maxp->bytes.size() >= 32) {
        detail::write_u16(maxp->bytes, 6, static_cast<std::uint32_t>(max_points));
        detail::write_u16(maxp->bytes, 8, static_cast<std::uint32_t>(max_contours));
        detail::write_u16(maxp->bytes, 10, 0);  // composite points
        detail::write_u16(maxp->bytes, 12, 0);  // composite contours
        detail::write_u16(maxp->bytes, 14, 1);  // zones
        detail::write_u16(maxp->bytes, 16, 0);  // twilight points
        detail::write_u16(maxp->bytes, 18, 0);  // storage
        detail::write_u16(maxp->bytes, 20, 0);  // function defs
        detail::write_u16(maxp->bytes, 22, 0);  // instruction defs
        detail::write_u16(maxp->bytes, 24, 0);  // stack elements
        detail::write_u16(maxp->bytes, 26, 0);  // size of instructions
        detail::write_u16(maxp->bytes, 28, 0);  // component elements
        detail::write_u16(maxp->bytes, 30, 0);  // component depth
    }
    if (weight_class > 0) {
        if (Table* os2 = detail::find_table(tables, "OS/2"))
            detail::write_u16(os2->bytes, 4, static_cast<std::uint32_t>(weight_class));
    }
    return true;
}

// Restate a face's hhea so (ascender - descender) / em is `ratio`, keeping
// where the baseline sat between the two. The outlines don't move; what
// changes is the scale fontstash derives from a pixel height, which is the
// only size a fallback glyph is ever handed (kScriptPixelHeight). A face
// somebody chose never goes through this, because its own metrics are what
// its sizes mean. False when head/hhea can't be read.
inline bool normalize_pixel_height(std::vector<Table>& tables, double ratio) {
    const Table* head = detail::find_table(tables, "head");
    Table* hhea = detail::find_table(tables, "hhea");
    if (head == nullptr || hhea == nullptr || head->bytes.size() < 20 ||
        hhea->bytes.size() < 8 || ratio <= 0.0)
        return false;
    const double units = detail::read_u16(head->bytes, 18);
    const int ascender = detail::read_i16(hhea->bytes, 4);
    const int descender = detail::read_i16(hhea->bytes, 6);
    if (units <= 0.0 || ascender - descender <= 0) return false;
    const double target = ratio * units;
    const int scaled = static_cast<int>(
        std::lround(ascender * target / (ascender - descender)));
    detail::write_i16(hhea->bytes, 4, scaled);
    // The descender takes the rounding, so the span is the ratio asked for
    // rather than a unit either side of it.
    detail::write_i16(hhea->bytes, 6,
                      scaled - static_cast<int>(std::lround(target)));
    return true;
}

}  // namespace sfnt

}  // namespace hanabi::fonts
