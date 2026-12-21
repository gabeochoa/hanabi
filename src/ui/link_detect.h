#pragma once

// ---------------------------------------------------------------------------
// Work-tracker ids in message text, made clickable.
//
// "See D948120 for the diff" is a reference to something that lives elsewhere,
// and the transcript printed it as prose. This finds those ids, draws them as
// links, and opens the one that was clicked.
//
// WHERE A LINK IS ON SCREEN. The app does not lay the text out; afterhours
// does, inside draw_text_in_rect, and there is still no "where did byte N of
// this label land" query (afterhours_gaps.md #51). So the position of an id
// inside a wrapped line is re-derived the way find_highlight.h established and
// text_select.h extended: call afterhours' OWN wrapping primitive with the
// same inputs the renderer used, then apply the renderer's positioning
// arithmetic. This file does not repeat that arithmetic a third time — it
// calls text_select::detail::layout_of, so all three features move together
// when the renderer's constants change.
//
// WHAT AN ID LINKS TO. Nothing, unless this deployment has been told where its
// tracker lives (api::Config::tracker_base_url / HANABI_TRACKER_BASE_URL). No
// host is compiled in, and with no host configured an id stays PLAIN TEXT: it
// is not underlined, not coloured, and not clickable. A link that opens
// nothing is worse than the prose it replaced — it promises somewhere to go
// and then wastes the click.
// ---------------------------------------------------------------------------

#include <cctype>
#include <string>
#include <string_view>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
#include <afterhours/src/plugins/ui/entity_management.h>
#endif

#include "link_find.h"
#include "text_select.h"
#include "md_spans.h"
#include "theme.h"

namespace hanabi::links {

// One id found in a piece of text: where it starts, how long it is, and the
// id itself.
inline constexpr std::string_view kThreadPrefix = "thread:";

// The URL an id opens. Empty base -> empty URL -> no link at all; every caller
// treats an empty URL as "this is prose".
inline std::string url_for(const std::string& base, const std::string& id) {
    if (base.empty() || id.empty()) return "";
    if (base.back() == '/') return base + id;
    return base + "/" + id;
}

// The on-screen rectangles a byte range occupies inside `rect`, one per
// wrapped line it crosses. Empty when the font manager is not up yet or the
// text does not lay out.
inline std::vector<RectangleType> rects_for(RectangleType rect,
                                            const std::string& text,
                                            size_t off, size_t len,
                                            float fontPx,
                                            const find_highlight::Leading& lead = {}) {
    std::vector<RectangleType> out;
    const auto lay = hanabi::text_select::detail::layout_of(rect, text, fontPx, lead);
    if (!lay.ok) return out;
    auto* fm = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    if (fm == nullptr) return out;
    const afterhours::Font font = fm->get_active_font();
    const auto measure = [&](const std::string& s) {
        return hanabi::md::advance_with_globes(s, fontPx, [&](std::string_view v) { return hanabi::atlas::check(std::string(v), fontPx, afterhours::measure_text(font, std::string(v).c_str(), fontPx, 1.0f).x); });
    };
    const size_t from = off;
    const size_t to = off + len;
    size_t pos = 0;
    for (size_t i = 0; i < lay.lines.size(); ++i) {
        const std::string& ln = lay.lines[i];
        const size_t at = text.find(ln, pos);
        if (at == std::string::npos) break;
        const size_t lineBegin = at;
        const size_t lineEnd = at + ln.size();
        pos = lineEnd;
        if (to <= lineBegin || from >= lineEnd) continue;
        const size_t a = from > lineBegin ? from - lineBegin : 0;
        const size_t b = to < lineEnd ? to - lineBegin : ln.size();
        if (b <= a) continue;
        const float xa = lay.x0 + measure(ln.substr(0, a));
        const float xb = lay.x0 + measure(ln.substr(0, b));
        out.push_back(RectangleType{
            xa, lay.line_y(i), xb - xa,
            lay.lineH});
    }
    return out;
}

// WHERE A LINK ACTUALLY LANDED, for the scripted-UI harness only.
//
// A .e2e script cannot ask for a byte range's position (gap #51), so
// tests/ui/tracker_links.e2e pinned the pixel it had measured — and a pinned
// pixel is a coordinate that rots. It rotted twice: once by 321px when the
// pane lost its title header, once by 26px when six feature branches moved
// every transcript body line down, and each time the test read as "the link
// feature is broken". draw_underlines already derives the rect for every link
// it paints, so the e2e build keeps the last one per id and the `click_link`
// command aims at its centre. Nothing outside the e2e binary compiles this,
// and a script that names an id that is not on screen fails saying which ids
// were.
//
// Each rect carries the build frame that painted it, and a read drops
// anything older than the last one. Without that the map kept the last
// rect per id forever: a link clipped at the transcript foot stopped
// painting, and click_link went on aiming at where it had been before
// the reply below it arrived, which reads as a broken link rather than
// a stale registry. Painting runs after the post-layout pass advances
// ui_build_frame, so a live rect is stamped with the current frame or
// the one before it, depending on when the handler asks -- the same
// floor built_last_frame uses.
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
inline std::map<std::string, RectangleType>& painted_rect_store() {
    static std::map<std::string, RectangleType> m;
    return m;
}
inline std::map<std::string, std::size_t>& painted_frame_store() {
    static std::map<std::string, std::size_t> m;
    return m;
}

inline const std::map<std::string, RectangleType>& painted_rects() {
    const std::size_t frame = afterhours::ui::imm::ui_build_frame;
    const std::size_t floor = frame == 0 ? 0 : frame - 1;
    auto& rects = painted_rect_store();
    auto& stamps = painted_frame_store();
    for (auto it = rects.begin(); it != rects.end();) {
        const auto stamp = stamps.find(it->first);
        if (stamp != stamps.end() && stamp->second >= floor) {
            ++it;
            continue;
        }
        stamps.erase(it->first);
        it = rects.erase(it);
    }
    return rects;
}

inline void record_painted(const std::string& id, const RectangleType& r) {
    painted_rect_store()[id] = r;
    painted_frame_store()[id] = afterhours::ui::imm::ui_build_frame;
}
#endif

// The same rectangles, derived from the styled runs the label actually
// drew. Plain text can't answer this any more: bold is wider than the
// regular face the old path measured in, a message body isn't the chrome
// face, and a link's globe is a box rather than a glyph, so an underline
// re-derived from plain text drifted a word away from its link.
inline std::vector<RectangleType> rects_for_spans(
    RectangleType rect, const std::string& text,
    const std::vector<afterhours::ui::TextSpan>& spans, size_t off,
    size_t len, float fontPx, const std::string& face, float lineH,
    const find_highlight::Leading& lead = {}) {
    std::vector<RectangleType> out;
    auto* fm = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    if (fm == nullptr || spans.empty() || rect.width <= 0.0f) return out;
    const std::string base =
        face.empty() ? std::string(afterhours::ui::UIComponent::DEFAULT_FONT)
                     : face;
    const auto measure = [&](const std::string& t,
                             afterhours::colors::FontWeight w) {
        return afterhours::ui::measure_text_line(
                   t, fm->resolve_weighted(base, w), fontPx)
            .x;
    };
    const float maxW = rect.width - find_highlight::kWrapInset;
    if (maxW <= 0.0f) return out;
    const auto lines = afterhours::ui::detail::wrap_runs_to_width(
        spans, maxW, measure, fontPx);
    if (lineH <= 0.0f)
        lineH = afterhours::measure_text(fm->get_font(base), "Ag", fontPx,
                                         1.0f)
                    .y;
    size_t pos = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string joined;
        for (const auto& sp : lines[i]) joined += sp.text;
        if (joined.empty()) continue;
        const size_t at = text.find(joined, pos);
        if (at == std::string::npos) break;
        pos = at + joined.size();
        const size_t from = off, to = off + len;
        if (to <= at || from >= pos) continue;
        const size_t a = from > at ? from - at : 0;
        const size_t b = std::min(to - at, joined.size());
        if (b <= a) continue;
        float lineW = 0.0f;
        const std::vector<float> offsets =
            afterhours::ui::detail::text_run_offsets(lines[i], measure,
                                                     lineW, fontPx);
        const auto x_at = [&](size_t byte) {
            size_t runAt = 0;
            for (size_t k = 0; k < lines[i].size(); ++k) {
                const auto& sp = lines[i][k];
                if (byte < runAt + sp.text.size() ||
                    (byte == runAt + sp.text.size() &&
                     k + 1 == lines[i].size())) {
                    if (sp.object)
                        return offsets[k] +
                               (byte > runAt ? sp.object->width_em * fontPx
                                             : 0.0f);
                    return offsets[k] +
                           measure(sp.text.substr(0, byte - runAt),
                                   sp.weight);
                }
                runAt += sp.text.size();
            }
            return lineW;
        };
        out.push_back(RectangleType{
            rect.x + find_highlight::kTextMarginX + x_at(a),
            find_highlight::line_y(rect, lineH, lines.size(), i, lead),
            x_at(b) - x_at(a), lineH});
    }
    return out;
}

// Underline every link in `text` as it is laid out inside `rect`. Called from
// on_draw_fg so the rule sits over the element's own fill, under nothing.
inline std::vector<RectangleType> rects_for_runs(
    RectangleType rect, const std::string& text,
    const std::vector<run_text::Run>& runs, size_t off, size_t len,
    float fontPx, float lineH, const find_highlight::Leading& lead = {}) {
    std::vector<RectangleType> out;
    const auto lay = hanabi::text_select::detail::layout_of(
        rect, text, fontPx, lead, runs, lineH);
    if (!lay.ok) return out;
    for (size_t i = 0; i < lay.lines.size(); ++i) {
        const size_t lo = lay.begins[i];
        const size_t hi = lo + lay.lines[i].size();
        if (off + len <= lo || off >= hi) continue;
        const size_t a = off > lo ? off : lo;
        const size_t b = std::min(off + len, hi);
        if (b <= a) continue;
        const float xa = lay.x0 + run_text::measure_range(runs, lo, a, fontPx);
        out.push_back(RectangleType{
            xa, lay.line_y(i), run_text::measure_range(runs, a, b, fontPx),
            lay.lineH});
    }
    return out;
}

inline void draw_underlines(
    RectangleType rect, const std::string& text,
    const std::vector<Link>& links, float fontPx,
    const find_highlight::Leading& lead = {},
    const std::vector<afterhours::ui::TextSpan>& spans = {},
    const std::string& face = {}, float lineH = 0.0f,
    const std::vector<run_text::Run>& runs = {}) {
    if (links.empty()) return;
    for (const Link& l : links) {
        const theme::Color c = l.id.rfind("http", 0) == 0
                                   ? theme::message_link()
                                   : theme::link();
        for (const RectangleType& r :
             !runs.empty()
                 ? rects_for_runs(rect, text, runs, l.off, l.len, fontPx, lineH, lead)
                 : spans.empty()
                       ? rects_for(rect, text, l.off, l.len, fontPx, lead)
                       : rects_for_spans(rect, text, spans, l.off, l.len, fontPx,
                                         face, lineH, lead)) {
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
            record_painted(l.id, r);
#endif
            const float y = r.y + r.height - 2.0f;
            if (!find_highlight::on_window(y, 1.0f)) continue;
            afterhours::draw_line_ex(afterhours::vec2{r.x, y},
                                     afterhours::vec2{r.x + r.width, y}, 1.0f,
                                     c);
        }
    }
}

// Every rect a click was tested against, printed when HANABI_LINK_AUDIT is
// set. There is no way to ask where a byte range landed (afterhours_gaps.md
// #51), so three tests in tests/ui reach into the transcript by raw
// coordinate and a miss reads as "the feature is broken" rather than as "the
// layout moved". This is the reading that tells them apart, and it is what a
// re-measure should be done against rather than against a screenshot ruler.
inline void audit(const char* what, const std::string& id, float px, float py,
                  const RectangleType& r) {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_LINK_AUDIT");
        return v != nullptr && *v != '\0' && std::string(v) != "0";
    }();
    if (!on) return;
    std::printf("[link] %-4s id=%-12s point=(%.1f,%.1f)  rect=(%.1f,%.1f "
                "%.1fx%.1f)\n",
                what, id.c_str(), px, py, r.x, r.y, r.width, r.height);
    std::fflush(stdout);
}

// Which link, if any, is under (px, py). Empty id when the point is on prose.
inline std::string hit(
    RectangleType rect, const std::string& text,
    const std::vector<Link>& links, float fontPx, float px, float py,
    const find_highlight::Leading& lead = {},
    const std::vector<afterhours::ui::TextSpan>& spans = {},
    const std::string& face = {}, float lineH = 0.0f,
    const std::vector<run_text::Run>& runs = {}) {
    for (const Link& l : links)
        for (const RectangleType& r :
             !runs.empty()
                 ? rects_for_runs(rect, text, runs, l.off, l.len, fontPx, lineH, lead)
                 : spans.empty()
                       ? rects_for(rect, text, l.off, l.len, fontPx, lead)
                       : rects_for_spans(rect, text, spans, l.off, l.len, fontPx,
                                         face, lineH, lead)) {
            const bool in = px >= r.x && px <= r.x + r.width && py >= r.y &&
                            py <= r.y + r.height;
            audit(in ? "HIT" : "miss", l.id, px, py, r);
            if (in) return l.id;
        }
    return "";
}

// Opening a URL is a native call, and the two paths that render without a user
// in front of them (the screenshot capture and the scripted-UI harness) must
// not hand a browser to nobody. They set headless(), which makes open() record
// the URL and stop; the app still says what it did, so a test can assert on
// the behaviour without launching anything.
inline bool& headless() {
    static bool v = false;
    return v;
}
inline std::string& last_opened() {
    static std::string s;
    return s;
}

// Declared here rather than by including native_extras.h so this header stays
// linkable from a test TU that has no AppKit in it; the definition lives in
// native_extras.mm, which both real binaries compile.
extern "C" void native_open_url(const char* url);

// Open what an id points at. Records it either way, so what the app decided
// is inspectable whether or not a browser was there to take it.
inline void open(const std::string& url) {
    if (url.empty()) return;
    last_opened() = url;
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
    return;
#else
    if (headless()) return;
#if defined(__APPLE__)
    native_open_url(url.c_str());
#endif
#endif
}

}  // namespace hanabi::links
