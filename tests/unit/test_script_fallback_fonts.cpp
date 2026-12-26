// CJK, Hebrew and Arabic draw, rather than becoming replacement marks.
//
// Nothing a reader can pick covers those scripts: the bundled faces and every
// catalog family are Latin, so the fallback mesh had nowhere to go and
// drawable_text substituted U+FFFD for each codepoint. The system faces that
// do cover them were written off as collections with CFF outlines, but the
// rasteriser reads CFF Type 2 happily -- the collection container was the
// only real obstacle, and native_extras already reassembles a collection
// member into a standalone sfnt for Menlo.
//
// This test drives the bytes preload registers, through the same two readers
// the app uses: the backend's cmap coverage parser (what decides tofu) and
// stb_truetype itself (what paints ink). Coverage alone wouldn't prove
// anything, because Apple Color Emoji's cmap covers emoji whose outlines are
// empty; each sample here has to rasterise to actual ink at a sane advance.
// The registration itself -- that preload really loads these into the mesh --
// is the e2e probe's question (expect_drawable_glyph).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include <afterhours/src/font_coverage.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include <fontstash/stb_truetype.h>

#include "../../src/native_extras.h"
#include "../../src/ui/font_plan.h"

static int failures = 0;
#define CHECK(x)                                                        \
    do {                                                                \
        if (!(x)) {                                                     \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x);    \
            ++failures;                                                 \
        }                                                               \
    } while (0)

namespace {

// What each script has to draw. The Chinese row carries simplified,
// traditional and kana, because it sits first in the mesh and answers for
// all three; the Arabic row carries presentation forms as well as base
// letters, because the library's shaping hands the renderer FE80-FEFF, not
// the logical text.
struct Samples {
    const char* key;
    std::vector<std::uint32_t> codepoints;
};
const std::vector<Samples> kSamples = {
    {"script_zh", {0x6C49, 0x6F22, 0x4E2D, 0x3042, 0x30A2, 0x3002}},
    {"script_ja", {0x3042, 0x30A2, 0x65E5, 0xFF71}},
    {"script_ko", {0xD55C, 0xAD6D, 0xC5B4}},
    {"script_he", {0x05D0, 0x05E9, 0x05DD, 0x05EA}},
    {"script_ar", {0x0627, 0x0644, 0xFE8D, 0xFE91, 0xFEDF, 0xFEE4, 0xFEFB}},
};

// Ink a glyph really paints at the pixel height 13pt of chrome asks for,
// plus its advance there. Zero ink is the emoji trap: a cmap entry with no
// outline behind it.
struct Painted {
    long ink = 0;
    float advance = 0.0f;
    int width = 0;
    int height = 0;
};
Painted paint(stbtt_fontinfo& font, int glyph) {
    const float scale = stbtt_ScaleForPixelHeight(&font, 16.0f);
    int advance_units = 0, bearing = 0;
    stbtt_GetGlyphHMetrics(&font, glyph, &advance_units, &bearing);
    Painted out;
    out.advance = static_cast<float>(advance_units) * scale;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetGlyphBitmapBox(&font, glyph, scale, scale, &x0, &y0, &x1, &y1);
    out.width = x1 - x0;
    out.height = y1 - y0;
    if (out.width <= 0 || out.height <= 0) return out;
    std::vector<unsigned char> pixels(
        static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height), 0);
    stbtt_MakeGlyphBitmap(&font, pixels.data(), out.width, out.height, out.width,
                          scale, scale, glyph);
    for (unsigned char pixel : pixels) out.ink += pixel;
    out.ink /= 255;  // fully-dark pixel equivalents
    return out;
}

}  // namespace

static void test_every_script_face_covers_and_paints_its_script() {
    std::printf("test_every_script_face_covers_and_paints_its_script\n");
    for (const auto& fallback : hanabi::fonts::kScriptFallbacks) {
        const Samples* samples = nullptr;
        for (const Samples& row : kSamples)
            if (std::strcmp(row.key, fallback.key) == 0) samples = &row;
        CHECK(samples != nullptr);
        if (samples == nullptr) continue;

        unsigned char* data = nullptr;
        int length = 0;
        const auto started = std::chrono::steady_clock::now();
        const int built = native_font_data(fallback.key, "regular", &data, &length);
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - started)
                                 .count();
        CHECK(built != 0 && data != nullptr && length > 0);
        if (built == 0 || data == nullptr) {
            std::printf("  %s: no face built\n", fallback.key);
            continue;
        }

        afterhours::font_coverage::Ranges ranges;
        const bool parsed = afterhours::font_coverage::parse_cmap(
            data, static_cast<std::size_t>(length), ranges);
        CHECK(parsed);
        CHECK(afterhours::font_coverage::covers(ranges, fallback.probe));
        // No script face may claim colour emoji. A face that covers U+1F600
        // without an outline for it turns a visible replacement mark into
        // blank space, which is worse than tofu.
        CHECK(!afterhours::font_coverage::covers(ranges, 0x1F600));

        // Offset zero, exactly as fontstash initialises it.
        stbtt_fontinfo font{};
        const int initialised = stbtt_InitFont(&font, data, 0);
        CHECK(initialised != 0);
        if (initialised == 0) {
            native_font_data_free(data);
            continue;
        }

        // Fontstash sizes a fallback glyph by that face's own pixel height,
        // and the size it is handed already carries the base face's
        // point-to-pixel scale. Hiragino's hhea spans exactly one em where
        // the chrome faces span 1.17-1.29, so an unnormalised Chinese face
        // would draw about a quarter larger than the Latin beside it.
        const auto ratio = afterhours::font_coverage::font_size_per_point(
            data, static_cast<std::size_t>(length));
        CHECK(ratio && std::fabs(*ratio - hanabi::fonts::kScriptPixelHeight) < 0.01f);

        long least_ink = -1;
        for (std::uint32_t cp : samples->codepoints) {
            CHECK(afterhours::font_coverage::covers(ranges, cp));
            const int glyph = stbtt_FindGlyphIndex(&font, static_cast<int>(cp));
            if (glyph == 0) {
                std::printf("  %s U+%04X: no glyph\n", fallback.key, cp);
                CHECK(glyph != 0);
                continue;
            }
            const Painted painted = paint(font, glyph);
            if (painted.ink < 4 || painted.advance <= 2.0f || painted.advance > 24.0f)
                std::printf("  %s U+%04X: ink=%ld advance=%.2f box=%dx%d\n",
                            fallback.key, cp, painted.ink,
                            static_cast<double>(painted.advance), painted.width,
                            painted.height);
            CHECK(painted.ink >= 4);
            CHECK(painted.advance > 2.0f && painted.advance <= 24.0f);
            if (least_ink < 0 || painted.ink < least_ink) least_ink = painted.ink;
        }
        std::printf("  %s: %.1f MiB built in %lld ms, %zu ranges, least ink %ld\n",
                    fallback.key, length / 1048576.0,
                    static_cast<long long>(elapsed), ranges.size(), least_ink);
        native_font_data_free(data);
    }
}

static void test_title_emoji_come_back_as_colour_pictures() {
    std::printf("test_title_emoji_come_back_as_colour_pictures\n");
    // The colour face still never joins the text mesh, for the reason
    // above. A chrome title asks CoreText to shape one cluster into
    // pixels instead, so this holds the seam to actual colour: ink
    // alone would pass for LastResort's box or a black text fallback.
    for (const char* cluster : {"🤖", "👨‍👩‍👧‍👦", "🇨🇦", "❤️", "1️⃣"}) {
        std::vector<unsigned char> pixels(64u * 64u * 4u, 0);
        CHECK(native_emoji_rgba(cluster, 64, pixels.data()) != 0);
        long ink = 0, colour = 0;
        for (std::size_t at = 0; at < pixels.size(); at += 4) {
            if (pixels[at + 3] == 0) continue;
            ++ink;
            const int high = std::max({pixels[at], pixels[at + 1],
                                       pixels[at + 2]});
            const int low = std::min({pixels[at], pixels[at + 1],
                                      pixels[at + 2]});
            if (high - low > 24) ++colour;
        }
        std::printf("  %s: %ld ink pixels, %ld of them colour\n", cluster,
                    ink, colour);
        CHECK(ink > 200);
        CHECK(colour > 100);
    }
    // An unassigned pictograph and ordinary letters aren't pictures.
    // Returning nothing is what lets the title keep its text rather
    // than trading a replacement mark for blank space.
    std::vector<unsigned char> pixels(64u * 64u * 4u, 0);
    CHECK(native_emoji_rgba("🗀", 64, pixels.data()) == 0);
    CHECK(native_emoji_rgba("a", 64, pixels.data()) == 0);
    CHECK(native_emoji_rgba("", 64, pixels.data()) == 0);
}

int main() {
    test_every_script_face_covers_and_paints_its_script();
    test_title_emoji_come_back_as_colour_pictures();
    if (failures == 0) {
        std::puts("script fallback fonts: PASS");
        return 0;
    }
    std::printf("script fallback fonts: %d failure(s)\n", failures);
    return 1;
}
