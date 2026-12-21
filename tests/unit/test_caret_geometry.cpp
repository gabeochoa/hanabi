#include <cmath>
#include <cstdio>

#include "../../src/ui/caret_geometry.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)
#define NEAR(a, b) (std::fabs((a) - (b)) < 1e-4f)

namespace g = hanabi::ui::caret_geometry;

int main() {
    // A multiline field's caret doesn't know the field's padding. The line
    // divs already sit at the content origin, so the only thing between
    // that origin and the glyphs is the renderer's inset -- the widget
    // added the padding instead, which is why its error grew with the
    // window (afterhours_gaps.md #644).
    {
        const auto caret = g::area_caret(5.0f, 103.0f, 0, 21.0f, 0.0f, 1.0f);
        CHECK(NEAR(caret.x, 108.0f));
        CHECK(NEAR(caret.h, 16.8f));
        CHECK(NEAR(caret.y + caret.h * 0.5f, 10.5f));  // centred in its line
        CHECK(NEAR(caret.w, 2.0f));
    }
    // Rows and scroll move it a line at a time, and a selection band covers
    // the whole line it highlights.
    {
        const auto caret = g::area_caret(5.0f, 40.0f, 5, 21.0f, 18.0f, 1.0f);
        CHECK(NEAR(caret.y + caret.h * 0.5f, 5.5f * 21.0f - 18.0f));
        const auto band =
            g::area_band(5.0f, 10.0f, 70.0f, 5, 21.0f, 18.0f, 1.0f);
        CHECK(NEAR(band.x, 15.0f) && NEAR(band.w, 60.0f));
        CHECK(NEAR(band.y, 5.0f * 21.0f - 18.0f) && NEAR(band.h, 21.0f));
    }
    // At a ui scale of 2 every number here is already resolved, so the
    // scale reaches the caret's own size and nothing else. Handing these
    // to pixels() is what drew the caret 176px from its text.
    {
        const auto caret = g::area_caret(10.0f, 166.0f, 0, 42.0f, 0.0f, 2.0f);
        CHECK(NEAR(caret.x, 176.0f));
        CHECK(NEAR(caret.h, 33.6f) && NEAR(caret.w, 4.0f));
        CHECK(NEAR(caret.y + caret.h * 0.5f, 21.0f));
    }
    // Paint over the field starts from the field's rect, so the top
    // padding is back in the answer and the face's line centres in the
    // line div. A taller face than the row starts above the padding
    // rather than clamping to it, because that's where the renderer
    // puts the typed glyphs the hint is standing in for.
    CHECK(NEAR(g::area_glyphs_y(4.22f, 15.0f, 14.0f), 4.72f));
    CHECK(NEAR(g::area_glyphs_y(6.21f, 15.0f, 15.4f), 6.01f));
    CHECK(NEAR(g::area_glyphs_y(0.0f, 21.0f, 21.0f), 0.0f));

    // A short line keeps a caret a person can see.
    CHECK(NEAR(g::area_caret(5.0f, 0.0f, 0, 10.0f, 0.0f, 1.0f).h, 12.0f));

    // A single-line field reads the offset the widget wrote for its label,
    // so the text stays exactly where it was drawn and the caret comes to
    // it. At a scale of 1 the offset and the padding agree; at 2 the
    // layout's padding is twice the widget's, and rebuilding the offset
    // from the padding would move the query instead of the caret.
    CHECK(NEAR(g::input_glyphs_x(4.8f, 5.0f, 9.8f, 76.0f), 76.0f));
    CHECK(NEAR(g::input_glyphs_x(4.6f, 10.0f, 19.6f, 111.0f), 106.0f));

    // The caret starts where the glyphs start, at the font's own size.
    {
        const auto caret =
            g::input_caret(76.0f, 28.0f, 14.0f, 3.5f, 14.06f, 1.0f);
        CHECK(NEAR(caret.x, 76.0f) && NEAR(caret.y, 3.5f));
        CHECK(NEAR(caret.h, 14.06f) && NEAR(caret.w, 2.0f));
        const auto band =
            g::input_band(0.0f, 10.0f, 70.0f, 28.0f, 14.0f, 3.5f, 14.06f, 1.0f);
        CHECK(NEAR(band.x, 10.0f) && NEAR(band.w, 60.0f) && NEAR(band.y, 3.5f));
    }

    // Scrolling. A caret inside the field doesn't move anything, one past
    // either margin moves the text by exactly the overshoot, and text that
    // no longer fills the field comes back to the start rather than
    // staying shifted left where a long query left it.
    CHECK(NEAR(g::input_scroll_delta(80.0f, 80.0f, 100.0f, 0.0f), 0.0f));
    CHECK(NEAR(g::input_scroll_delta(140.0f, 140.0f, 100.0f, 0.0f), 44.0f));
    CHECK(NEAR(g::input_scroll_delta(-20.0f, 300.0f, 100.0f, 200.0f), -24.0f));
    CHECK(NEAR(g::input_scroll_delta(9.0f, 9.0f, 180.0f, 27.0f), -27.0f));
    // A caret at the end of a long query rests on the margin, not past it,
    // and asking again doesn't walk it anywhere.
    {
        const float delta = g::input_scroll_delta(877.0f, 877.0f, 180.0f, 0.0f);
        CHECK(NEAR(877.0f - delta, 176.0f));
        CHECK(NEAR(g::input_scroll_delta(176.0f, 176.0f, 180.0f, delta), 0.0f));
    }
    // A field that hasn't been laid out yet doesn't scroll, and no answer
    // here scrolls a field backwards past its start.
    CHECK(NEAR(g::input_scroll_delta(500.0f, 500.0f, 0.0f, 0.0f), 0.0f));
    CHECK(NEAR(g::input_scroll_delta(0.0f, 0.0f, 100.0f, 0.0f), 0.0f));

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    return 1;
}
