// The code face and the sizes around it, at the level a unit test can reach.
//
// Three rules carry this. Code's semibold goes UP to bold before it gives up,
// because Menlo and the reference's bundled family have regular and bold
// alone and a tool name in regular beside an unused bold face is the bug the
// audit found. Thirteen is a ratio, so an explicit size scales every code
// request rather than being one, and a side's stored scale has to read back
// as the point size a reader picks without moving prose they already set.
// The third is the bytes: a collection member and a variable instance both
// arrive as tables, and what leaves here has to be one sfnt the rasteriser
// opens at offset zero, with the outlines and advances CoreText resolved.
//
// Which families a machine has, and whether fontstash loaded them, is the
// app's question (HANABI_FONT_AUDIT and the catalog report). Nothing here
// copies a font.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../src/ui/font_plan.h"

static int failures = 0;
#define CHECK(x)                                                        \
    do {                                                                \
        if (!(x)) {                                                     \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x);    \
            ++failures;                                                 \
        }                                                               \
    } while (0)

using hanabi::fonts::AliasPlan;
using hanabi::fonts::PlanFaces;
namespace sfnt = hanabi::fonts::sfnt;

static const AliasPlan* row(const std::vector<AliasPlan>& plan, const char* alias) {
    for (const auto& r : plan)
        if (r.alias == alias) return &r;
    return nullptr;
}

static void test_code_semibold_takes_bold_before_it_gives_up() {
    std::printf("test_code_semibold_takes_bold_before_it_gives_up\n");
    // Menlo's shape: regular and bold, in one collection, so both rows name
    // the same path. Identity is the weight, never the file.
    const PlanFaces menlo = {{"regular", "/System/Library/Fonts/Menlo.ttc"},
                             {"bold", "/System/Library/Fonts/Menlo.ttc"},
                             {"italic", "/System/Library/Fonts/Menlo.ttc"}};
    const auto plan = hanabi::fonts::plan_code_aliases(menlo);
    CHECK(plan.size() == 6);
    CHECK(row(plan, "mono") && row(plan, "mono")->weight == "regular" &&
          !row(plan, "mono")->fallback);
    CHECK(row(plan, "mono@semibold") && row(plan, "mono@semibold")->weight == "bold" &&
          row(plan, "mono@semibold")->fallback);
    CHECK(row(plan, "mono@bold") && row(plan, "mono@bold")->weight == "bold" &&
          !row(plan, "mono@bold")->fallback);
    CHECK(row(plan, "mono@medium")->weight == "regular");
    CHECK(row(plan, "mono@light")->weight == "regular");
    CHECK(row(plan, "mono@regular")->weight == "regular");

    // A family with a real semibold keeps it, and the chrome ladder still
    // falls down: only code has the reference's rule.
    const PlanFaces full = {{"light", "L"}, {"regular", "R"}, {"medium", "M"},
                            {"semibold", "S"}, {"bold", "B"}};
    const auto mac = hanabi::fonts::plan_code_aliases(full);
    for (const char* w : {"light", "regular", "medium", "semibold", "bold"}) {
        const AliasPlan* r = row(mac, (std::string("mono@") + w).c_str());
        CHECK(r && r->weight == w && !r->fallback);
    }
    const auto chrome = hanabi::fonts::plan_aliases(
        {{"regular", "R"}, {"bold", "B"}}, "semibold");
    CHECK(row(chrome, "__default@semibold")->weight == "regular");
    CHECK(row(chrome, "__default@bold")->weight == "bold");

    // The bundled face alone: every alias is regular and says so, which is
    // what keeps a semibold ask from warning its way through boot.
    const auto bundled = hanabi::fonts::plan_code_aliases({{"regular", "JB.ttf"}});
    for (const AliasPlan& r : bundled) {
        CHECK(r.weight == "regular");
        CHECK(r.fallback == (r.wanted != "regular"));
    }
}

static void test_light_is_a_real_face_where_the_machine_has_one() {
    std::printf("test_light_is_a_real_face_where_the_machine_has_one\n");
    const PlanFaces full = {{"light", "L.otf"}, {"regular", "R.otf"},
                            {"medium", "M.otf"}, {"semibold", "S.otf"},
                            {"bold", "B.otf"}};
    const auto plan = hanabi::fonts::plan_aliases(full, "semibold");
    CHECK(row(plan, "__default@light")->weight == "light");
    CHECK(row(plan, "__default@light")->path == "L.otf");
    CHECK(!row(plan, "__default@light")->fallback);
    // Emphasis off flattens the heavier weights by choice. Light isn't
    // emphasis, so it keeps its own face.
    const auto off = hanabi::fonts::plan_aliases(full, "regular");
    CHECK(row(off, "__default@light")->weight == "light");
    CHECK(row(off, "__default@bold")->weight == "regular");
    CHECK(!row(off, "__default@bold")->fallback);
    // No light on the machine, as with the serif: regular, and a fallback,
    // never a wrap around to bold.
    const auto serif = hanabi::fonts::plan_family_aliases(
        "hanabi.side.assistant",
        {{"regular", "R"}, {"medium", "M"}, {"semibold", "S"}, {"bold", "B"}}, "light");
    CHECK(row(serif, "hanabi.side.assistant")->weight == "regular");
    CHECK(row(serif, "hanabi.side.assistant")->fallback);
}

static void test_a_side_base_wears_its_weight_and_keeps_the_others() {
    std::printf("test_a_side_base_wears_its_weight_and_keeps_the_others\n");
    const PlanFaces full = {{"light", "L"}, {"regular", "R"}, {"medium", "M"},
                            {"semibold", "S"}, {"bold", "B"}};
    const auto bold = hanabi::fonts::plan_family_aliases("hanabi.side.user", full, "bold");
    // Prose asks for no weight and gets the reader's. A table body can still
    // ask for regular by name, and headings keep theirs.
    CHECK(row(bold, "hanabi.side.user")->weight == "bold");
    CHECK(row(bold, "hanabi.side.user@regular")->weight == "regular");
    CHECK(row(bold, "hanabi.side.user@light")->weight == "light");
    CHECK(row(bold, "hanabi.side.user@semibold")->weight == "semibold");
    const auto light =
        hanabi::fonts::plan_family_aliases("hanabi.side.user", full, "light");
    CHECK(row(light, "hanabi.side.user")->weight == "light");
    CHECK(row(light, "hanabi.side.user@bold")->weight == "bold");
    // A weight nobody named isn't a face.
    const auto odd = hanabi::fonts::plan_family_aliases("b", full, "black");
    CHECK(row(odd, "b")->weight == "regular");
}

static void test_thirteen_is_a_ratio() {
    std::printf("test_thirteen_is_a_ratio\n");
    using hanabi::fonts::resolve_code_points;
    CHECK(resolve_code_points(0) == 13);
    CHECK(resolve_code_points(-4) == 13);
    CHECK(resolve_code_points(10) == 10);
    CHECK(resolve_code_points(20) == 20);
    CHECK(resolve_code_points(4) == 10);
    CHECK(resolve_code_points(48) == 20);
    // The audit's own examples, through the helper the main pane calls.
    CHECK(theme::type_scale::code_size(12, resolve_code_points(0)) == 12);
    CHECK(theme::type_scale::code_size(12, resolve_code_points(16)) == 15);
    CHECK(theme::type_scale::code_size(13, resolve_code_points(16)) == 16);
    CHECK(theme::type_scale::code_size(12 * 0.9f, resolve_code_points(0)) == 11);
    CHECK(theme::type_scale::code_size(13 * 0.9f, resolve_code_points(0)) == 12);
}

static void test_side_points_round_trip_and_old_choices_stay_put() {
    std::printf("test_side_points_round_trip_and_old_choices_stay_put\n");
    using hanabi::fonts::side_points_from_scale;
    using hanabi::fonts::side_scale_from_points;
    for (int points = 10; points <= 24; ++points)
        CHECK(side_points_from_scale(side_scale_from_points(points)) == points);
    CHECK(side_scale_from_points(13) == 1.0);
    CHECK(side_points_from_scale(1.0) == 13);
    // Smaller and Larger, as an older install stored them.
    CHECK(side_points_from_scale(0.9) == 12);
    CHECK(side_points_from_scale(1.15) == 15);
    // Hand-edited and broken values stay inside the range a reader can pick.
    CHECK(side_points_from_scale(0.7) == 10);
    CHECK(side_points_from_scale(2.0) == 24);
    CHECK(side_points_from_scale(0.0) == 13);
    CHECK(side_points_from_scale(std::nan("")) == 13);
    CHECK(side_scale_from_points(4) == side_scale_from_points(10));
    CHECK(side_scale_from_points(60) == side_scale_from_points(24));
}

// -- Reading the bytes back ---------------------------------------------------
static std::uint16_t u16(const sfnt::Bytes& b, std::size_t at) {
    return static_cast<std::uint16_t>((b[at] << 8) | b[at + 1]);
}
static std::int16_t i16(const sfnt::Bytes& b, std::size_t at) {
    return static_cast<std::int16_t>(u16(b, at));
}
static std::uint32_t u32(const sfnt::Bytes& b, std::size_t at) {
    return (static_cast<std::uint32_t>(u16(b, at)) << 16) | u16(b, at + 2);
}
static std::size_t table_at(const sfnt::Bytes& b, const char* tag) {
    for (std::size_t i = 0; i < u16(b, 4); ++i) {
        const std::size_t rec = 12 + i * 16;
        if (std::memcmp(b.data() + rec, tag, 4) == 0) return u32(b, rec + 8);
    }
    return 0;
}
static std::size_t table_len(const sfnt::Bytes& b, const char* tag) {
    for (std::size_t i = 0; i < u16(b, 4); ++i) {
        const std::size_t rec = 12 + i * 16;
        if (std::memcmp(b.data() + rec, tag, 4) == 0) return u32(b, rec + 12);
    }
    return 0;
}

static std::vector<sfnt::Table> variable_tables() {
    sfnt::Bytes head(54, 0), hhea(36, 0), maxp(32, 0), os2(96, 0);
    head[18] = 8;  // 2048 units per em
    hhea[4] = 7;
    hhea[5] = 188;  // ascender 1980
    hhea[6] = 254;
    hhea[7] = 80;  // descender -432
    maxp[4] = 0;
    maxp[5] = 3;
    os2[5] = 39;  // weight class 295: the Mac monospace's light default
    os2[4] = 1;
    return {{"head", head}, {"hhea", hhea}, {"maxp", maxp}, {"OS/2", os2},
            {"cmap", sfnt::Bytes(16, 0)}, {"name", sfnt::Bytes(8, 0)},
            {"post", sfnt::Bytes(32, 0)}, {"fvar", sfnt::Bytes(140, 0)},
            {"gvar", sfnt::Bytes(64, 0)}, {"HVAR", sfnt::Bytes(16, 0)},
            {"trak", sfnt::Bytes(16, 0)}, {"GSUB", sfnt::Bytes(16, 0)},
            {"glyf", sfnt::Bytes(4, 0)}, {"loca", sfnt::Bytes(4, 0)},
            {"hmtx", sfnt::Bytes(4, 0)}};
}

static std::vector<sfnt::Glyph> three_glyphs() {
    sfnt::Glyph empty;
    empty.advance = 1266;
    sfnt::Glyph a;
    a.advance = 1266;
    // A quad, a line, and the repeat of the first point a closed path
    // carries. TrueType contours close by wrapping.
    a.contours = {{{100, 0, true}, {600, 1400, false}, {1100, 0, true},
                   {100, 0, true}},
                  {{400, 300, true}, {800, 300, true}, {600, 700, true}}};
    sfnt::Glyph space;
    space.advance = 1266;
    return {empty, a, space};
}

static void test_a_variable_face_becomes_one_instance() {
    std::printf("test_a_variable_face_becomes_one_instance\n");
    auto tables = variable_tables();
    CHECK(sfnt::instantiate(tables, three_glyphs(), 700));
    const sfnt::Bytes font = sfnt::assemble(tables);
    CHECK(!font.empty());
    CHECK(u32(font, 0) == 0x00010000u);
    // The variation is resolved, so the tables that described it are gone;
    // layout addresses glyph ids, which didn't move, and stays.
    for (const char* tag : {"fvar", "gvar", "HVAR", "trak"})
        CHECK(table_at(font, tag) == 0);
    CHECK(table_at(font, "GSUB") != 0);
    CHECK(table_at(font, "cmap") != 0);

    const std::size_t head = table_at(font, "head");
    const std::size_t hhea = table_at(font, "hhea");
    const std::size_t maxp = table_at(font, "maxp");
    const std::size_t loca = table_at(font, "loca");
    const std::size_t glyf = table_at(font, "glyf");
    const std::size_t hmtx = table_at(font, "hmtx");
    CHECK(i16(font, head + 50) == 1);          // long loca
    CHECK(i16(font, head + 36) == 100);        // font bounds from the outlines
    CHECK(i16(font, head + 42) == 1400);
    CHECK(u16(font, hhea + 34) == 3);          // every glyph has a metric
    CHECK(u16(font, hhea + 10) == 1266);
    CHECK(u16(font, maxp + 4) == 3);
    CHECK(u16(font, maxp + 6) == 6);           // the closing repeat is gone
    CHECK(u16(font, maxp + 8) == 2);
    CHECK(u16(font, table_at(font, "OS/2") + 4) == 700);
    CHECK(table_len(font, "loca") == 16);
    CHECK(table_len(font, "hmtx") == 12);
    CHECK(u32(font, loca) == 0);
    CHECK(u32(font, loca + 4) == 0);           // .notdef has no ink here
    CHECK(u32(font, loca + 12) == table_len(font, "glyf"));
    // The glyph itself: two contours, its bounds, and the off-curve point
    // still off the curve.
    const std::size_t g = glyf + u32(font, loca + 4);
    CHECK(i16(font, g) == 2);
    CHECK(i16(font, g + 2) == 100);
    CHECK(i16(font, g + 6) == 1100);
    CHECK(u16(font, g + 10) == 2);
    CHECK(u16(font, g + 12) == 5);
    CHECK(u16(font, g + 14) == 0);             // no instructions
    CHECK(font[g + 16] == 1 && font[g + 17] == 0 && font[g + 18] == 1);
    CHECK(i16(font, g + 22) == 100);           // first x delta
    CHECK(i16(font, g + 24) == 500);
    CHECK(i16(font, g + 26) == 500);
    CHECK(u16(font, hmtx + 4) == 1266);
    CHECK(i16(font, hmtx + 6) == 100);         // left side bearing

    // The whole file checksums the way the format says it should.
    std::uint32_t sum = 0;
    for (std::size_t at = 0; at + 4 <= font.size(); at += 4) sum += u32(font, at);
    CHECK(sum == 0xB1B0AFBAu);
}

static void test_what_cannot_be_a_face_is_refused() {
    std::printf("test_what_cannot_be_a_face_is_refused\n");
    // No cmap, no outlines, or no ink at all: a settings row must never be
    // offered a face that draws nothing.
    CHECK(sfnt::assemble({{"head", sfnt::Bytes(54, 0)}}).empty());
    auto tables = variable_tables();
    CHECK(!sfnt::instantiate(tables, {}, 400));
    CHECK(!sfnt::instantiate(tables, {sfnt::Glyph{}, sfnt::Glyph{}}, 400));
    auto cff = variable_tables();
    cff.push_back({"CFF ", sfnt::Bytes(16, 0)});
    CHECK(!sfnt::instantiate(cff, three_glyphs(), 400));
    // A collection member needs no instantiation: its tables assemble as
    // CoreText handed them over.
    const sfnt::Bytes member = sfnt::assemble(variable_tables());
    CHECK(!member.empty());
    CHECK(table_at(member, "glyf") != 0);
}

int main() {
    test_code_semibold_takes_bold_before_it_gives_up();
    test_light_is_a_real_face_where_the_machine_has_one();
    test_a_side_base_wears_its_weight_and_keeps_the_others();
    test_thirteen_is_a_ratio();
    test_side_points_round_trip_and_old_choices_stay_put();
    test_a_variable_face_becomes_one_instance();
    test_what_cannot_be_a_face_is_refused();
    if (failures == 0) {
        std::puts("code font: PASS");
        return 0;
    }
    std::printf("code font: %d failure(s)\n", failures);
    return 1;
}
