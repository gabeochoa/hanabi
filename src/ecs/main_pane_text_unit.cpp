// Measuring and drawing message text: markdown, tables, charts,
// code blocks and the heights that have to mirror them exactly.

// Part of MainPaneSystem, whose declarations and small helpers stay in
// main_pane_system.h. That header was 23,600 lines with every method defined
// inside the class, so the whole main pane was one translation unit: the
// clean build's critical path, and the price of touching anything in it.
// The large render methods live in a handful of units now, grouped by what
// they draw. Small helpers deliberately didn't move, because they're called
// per line and per row and the optimizer should still see through them.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)

#include "main_pane_system.h"

namespace ecs {

int MainPaneSystem::count_lines(std::string_view text, float widthPx,
                       float fontPx) {
    // wrap_text honours hard newlines itself, so a blank line still counts
    // as a line the way the old hand-rolled split did.
    //
    // This used to be `wrapped_lines(...).size()` -- build every line as a
    // std::string, put them in a vector, take the size, drop the lot. The
    // counter in src/util/wrap_count.h answers the same question over byte
    // offsets, through the SAME measure function afterhours' wrapper uses,
    // so the two cannot disagree about where a line breaks (and
    // tests/unit/test_wrap_count.cpp checks that differentially against
    // the vendored wrapper itself). afterhours_gaps.md #135.
    //
    // In front of it, a memo -- because the transcript's RENDER pass asks
    // this question about every visible paragraph on every frame, and the
    // answer cannot change unless the text or the width does. The measure
    // pass has had a memo since the transcript work; the render pass never
    // did, and it is where 61.7 of the 61.8 wraps per idle frame came
    // from. Keyed on the whole argument tuple of a pure function, so it
    // cannot go stale: a changed body is a different key, not an invalid
    // entry, and there is nothing to invalidate on a resize or a theme
    // change.
    //
    // kLineCountEntries is the bound, and it is an LRU eviction rather
    // than a clear (see src/util/text_cache.h). Entries are hard lines
    // now rather than whole bodies, so the cap holds a few long
    // replies' worth of them; what a thread past it pays is one
    // recompute per evicted line rather than a cold screen.
    //
    // Each entry also keeps the WRAP WIDTHS its count holds at
    // (FitInterval, src/util/wrap_count.h), recorded off the probes that
    // produced it. measured() collects those over every count it asks
    // for while building one message, so a memo hit here still tells it
    // where the answer stops being good -- a hit that said only "N" would
    // leave that collector blind and the message unable to travel.
    struct LineCount {
        int lines = 1;
        hanabi::text::FitInterval holds;
    };
    constexpr std::size_t kLineCountEntries = 2048;
    static hanabi::text::TextKeyCache<LineCount> memo(kLineCountEntries);
    // A body's count is its hard lines' counts -- the wrapper splits
    // on the newline before it does anything else -- and the lines are
    // what a streaming token leaves alone. Counted whole, a long live
    // reply was a fresh key and a full re-wrap for every token, and
    // the memo held a museum of its prefixes. Per line, a token
    // re-wraps the one line it landed in. The intervals merge the way
    // a whole call's probes would have, because each line reports the
    // widths its own answer holds at.
    if (text.find('\n') != std::string_view::npos) {
        int total = 0;
        std::size_t at = 0;
        while (true) {
            const std::size_t nl = text.find('\n', at);
            const std::size_t end =
                nl == std::string_view::npos ? text.size() : nl;
            total += count_lines(text.substr(at, end - at), widthPx, fontPx);
            if (nl == std::string_view::npos) break;
            at = nl + 1;
        }
        return total < 1 ? 1 : total;
    }
    const float faceKey = fontPx + 1000.0f * static_cast<float>(
        std::hash<std::string>{}(measure_face()) % 97);
    if (const LineCount* hit = memo.find(text, widthPx, faceKey)) {
        hanabi::prof::tick("cache.lines_hit");
        if (hanabi::text::FitInterval* sink = fit_interval_sink())
            sink->merge(hit->holds);
        return hit->lines;
    }
    hanabi::prof::tick("cache.lines_miss");
    hanabi::prof::Scope _p("text.count_lines");
    hanabi::prof::tick("text.count_bytes", text.size());
    LineCount out;
    const int lines = hanabi::text::wrapped_line_count(
        std::string(text), text_wrap_width(widthPx),
        [fontPx, face = measure_face()](const std::string& s) {
            return hanabi::md::advance_with_globes(
                s, fontPx, [&](std::string_view v) {
                    return afterhours::ui::measure_text_line(
                               std::string(v), face, fontPx)
                        .x;
                });
        },
        &out.holds);
    out.lines = lines < 1 ? 1 : lines;
    if (hanabi::text::FitInterval* sink = fit_interval_sink())
        sink->merge(out.holds);
    memo.put(text, widthPx, faceKey, out);
    hanabi::prof::gauge("cache.lines_entries", memo.size());
    return out.lines;
}

void MainPaneSystem::render_spaced_lines(
    UIContext<InputAction>& ctx, Entity& host, const std::string& text,
    const InlineParse* parse, float textW, theme::Color ink,
    const std::string& face, float top,
    std::span<const hanabi::run_text::Run> runs) {
    const float gap = line_gap();
    const bool haveRuns =
        parse != nullptr && !runs.empty() &&
        hanabi::run_text::total_bytes(runs) == text.size();
    std::vector<hanabi::run_text::Line> plainLines;
    if (!haveRuns) {
        std::size_t from = 0;
        for (const std::string& ln : wrapped_lines(text, textW)) {
            std::size_t at = ln.empty() ? from : text.find(ln, from);
            if (at == std::string::npos) at = from;
            plainLines.push_back({at, at + ln.size()});
            from = at + ln.size();
        }
    }
    const std::vector<hanabi::run_text::Line>& lines =
        haveRuns ? styled_lines(*parse, runs, textW) : plainLines;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto line = lines[i];
        const std::string ln =
            text.substr(line.begin, line.end - line.begin);
        const hanabi::run_text::Runs pieces =
            haveRuns ? hanabi::run_text::slice(runs, line)
                     : hanabi::run_text::Runs{};
        const bool mixed = std::any_of(
            pieces.begin(), pieces.end(), [](const auto& r) {
                return !r.object &&
                       (r.face == hanabi::run_text::kCodeFace ||
                        r.face.find(".italic") != std::string::npos);
            });
        const float above = i == 0 ? top : gap;
        if (!mixed) {
            auto cfg = hanabi::ui::built_config(ComponentConfig{}
                .with_label(ln.empty() ? std::string(" ") : ln)
                .with_size(ComponentSize{percent(1.0f), pixels(line_pitch())})
                .with_line_height(pixels(line_pitch()))
                .with_text_inset(prose_inset_x(), 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(theme::type::BODY)
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("spaced_line"));
            if (above > 0.0f) cfg.with_margin(Margin{.top = pixels(above)});
            if (!face.empty()) cfg.with_font(face, theme::type::BODY);
            if (!pieces.empty()) {
                std::vector<afterhours::ui::TextSpan> part;
                for (const auto& r : pieces) {
                    afterhours::ui::TextSpan sp{.text = r.text, .color = r.color};
                    sp.weight = r.weight;
                    sp.object = r.object;
                    part.push_back(std::move(sp));
                }
                cfg.with_styled_label(std::move(part));
            }
            div(ctx, mk(host, static_cast<afterhours::EntityID>(i)), cfg);
            continue;
        }
        auto rowCfg = hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(line_pitch())})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.left = pixels(prose_inset_x())})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("spaced_line"));
        if (above > 0.0f) rowCfg.with_margin(Margin{.top = pixels(above)});
        auto row = div(ctx, mk(host, static_cast<afterhours::EntityID>(i)), rowCfg);
        // The line's own words, for anything reading the tree rather
        // than the pixels: three labels are one sentence.
        hanabi::a11y::set_name(row.ent(), ln, hanabi::a11y::Role::Row);
        for (std::size_t k = 0; k < pieces.size(); ++k) {
            const auto& r = pieces[k];
            if (r.text.empty()) continue;
            const float w = hanabi::run_text::advance_of(
                r, 0, r.text.size(), theme::type::BODY);
            auto cfg = hanabi::ui::built_config(ComponentConfig{}
                .with_label(r.text)
                .with_size(ComponentSize{pixels(std::max(0.0f, w)),
                                         pixels(line_pitch())})
                .with_line_height(pixels(line_pitch()))
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(r.color)
                .with_font(r.face, r.px)
                .with_font_weight(r.weight)
                .with_text_overflow(TextOverflow::Clip)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name(r.face == hanabi::run_text::kCodeFace
                                     ? "inline_code"
                                     : "spaced_run"));
            if (r.object) {
                afterhours::ui::TextSpan sp{.text = r.text, .color = r.color};
                sp.weight = r.weight;
                sp.object = r.object;
                cfg.with_styled_label({sp});
            }
            div(ctx, mk(row.ent(), static_cast<afterhours::EntityID>(k)), cfg);
        }
    }
}

void MainPaneSystem::render_attachment_chips(UIContext<InputAction>& ctx, Entity& parent,
                             const std::vector<api::Attachment>& all,
                             float available, bool user) {
    namespace chip = hanabi::attachment_chip;
    const theme::Color ground = theme::over_opacity(
        theme::roles().canvas,
        user ? theme::roles().user : theme::roles().bot, 0.40);
    const theme::Color ink = theme::color::to_color(theme::roles().stamp);
    const float room = attachment_room(available);
    for (std::size_t i = 0; i < all.size(); ++i) {
        const api::Attachment& a = all[i];
        const std::string picture = attachment_picture(a);
        const chip::Kind kind = chip::kind_of(a.name, a.media_type);
        const std::string route = chip::view_path(a.file_id);
        std::error_code fileEc;
        const bool local = !a.path.empty() &&
                           std::filesystem::is_regular_file(a.path, fileEc);
        const std::string web = !route.empty() && !md_web_base().empty()
                                    ? md_web_base() + route
                                    : std::string{};
        const bool opens = local || !web.empty();
        // What this attachment can hand over. A fetched picture's bytes
        // are a cache entry, so Copy and the drag work while Reveal
        // doesn't pretend the cache is the reader's filing; the PDF beside
        // it has no bytes here at all, and its download goes back through
        // the checked attachment route.
        hanabi::media_exit::Target media;
        media.image = kind == chip::Kind::Image;
        media.name = a.name;
        media.media_type = a.media_type;
        media.bytes_path = !picture.empty() ? picture : (local ? a.path : "");
        media.reveal_path = local ? a.path : "";
        media.url = web;
        media.web_path = route;
        media.open = local ? hanabi::media_exit::Open::Path
                     : !web.empty() ? hanabi::media_exit::Open::Url
                                    : hanabi::media_exit::Open::None;
        const auto open_it = [&] {
            if (local) (void)hand_media_path(a.path, false);
            else if (!web.empty()) hanabi::links::open(web);
        };
        if (!picture.empty()) {
            const auto size = attachment_picture_size(picture, available);
            auto cfg = hanabi::ui::built_config(ComponentConfig{}

                .with_size(ComponentSize{pixels(size.w), pixels(size.h)})
                .with_margin(Margin{.top = pixels(chip::kStackGap),
                                    .left = pixels(kLabelInsetX)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([picture](RectangleType r) {
                    hanabi::inline_image::draw_rounded(
                        picture, r.x, r.y, r.width, r.height,
                        chip::kPictureRadius);
                })
                .with_debug_name("message_attachment_picture_" +
                                 std::to_string(i)));
            cfg.with_click_activation(ClickActivationMode::Release);
            if (opens) cfg.with_cursor(afterhours::ui::CursorType::Pointer);
            auto row = div(ctx, mk(parent, 40 + static_cast<int>(i)), cfg);
            row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            offer_media_exits(ctx, row.ent(), media);
            if (opens && row.ent().get<afterhours::ui::HasClickListener>().down)
                open_it();
            hanabi::a11y::set_name(row.ent(), a.name);
            continue;
        }
        const float w = chip::chip_w(
            theme::text_px(a.name, caption_px(10.0f)), room, false);
        const float h = chip::kChipH;
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{pixels(w), pixels(h)})
            .with_margin(Margin{.top = pixels(chip::kStackGap),
                                .left = pixels(kLabelInsetX)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.right = pixels(chip::kPadR),
                                  .left = pixels(chip::kPadL)})
            .with_custom_background(ground)
            .with_corner_radius(h * 0.5f)
            .with_debug_name("message_attachment_chip_" + std::to_string(i)));
        cfg.with_click_activation(ClickActivationMode::Release);
        if (opens) {
            cfg.with_cursor(afterhours::ui::CursorType::Pointer)
                      .with_custom_hover_bg(theme::hover_over(ground));
        }
        auto row = div(ctx, mk(parent, 40 + static_cast<int>(i)), cfg);
        row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        offer_media_exits(ctx, row.ent(), media);
        if (opens && row.ent().get<afterhours::ui::HasClickListener>().down)
            open_it();
        hanabi::a11y::set_name(row.ent(), a.name);
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(chip::kIconW),
                                         pixels(chip::kIconW)})
                .with_margin(Margin{.right = pixels(chip::kGap)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([kind, ink](RectangleType r) {
                    hanabi::attachment_chip::draw_icon(
                        kind, r.x + r.width * 0.5f,
                        r.y + r.height * 0.5f, ink);
                })
                .with_debug_name(std::string("message_attachment_icon_") +
                                 chip::name_of(kind)));
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(a.name)
                .with_size(ComponentSize{pixels(chip::label_w(w, false)),
                                         pixels(15)})
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(caption_px(10.0f))
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("message_attachment_" + std::to_string(i)));
    }
}

void MainPaneSystem::render_display_math(UIContext<InputAction>& ctx, Entity& parent, int seg,
                         const std::vector<std::string>& lines, bool typeset,
                         const std::string& findQuery, int messageIndex,
                         std::size_t findLine) {
    div(ctx, mk(parent, 51000 + seg),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kMathPadTop)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("display_math_pad"));
    int li = 0;
    for (const std::string& raw : lines) {
        const std::string shown = raw.empty() ? " " : raw;
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                       .with_label(shown)
                       .with_size(ComponentSize{percent(1.0f), pixels(line_pitch())})
                       .with_transparent_bg()
                       .with_custom_text_color(theme::text_primary())
                       .with_font_size(typeset ? theme::type::BODY : code_font_px())
                       .with_text_overflow(TextOverflow::Wrap)
                       .with_alignment(TextAlignment::Center)
                       .with_roundness(0.0f)
                       .with_debug_name("display_math"));
        if (!typeset) cfg.with_font("mono", code_font_px());
        const auto ep = mk(parent, 50000 + seg * 64 + li);
        Entity& ent = ep.first.get();
        hanabi::control::mark_text_surface(ent);
        auto& ld = ent.addComponentIfMissing<ecs::LineDrawState>();
        ld.text = raw;
        ld.query = findQuery;
        ld.findCached = messageIndex >= 0;
        if (const auto* hits = paint_offsets_for(messageIndex, findLine + static_cast<std::size_t>(li)))
            ld.findOffsets = *hits;
        else
            ld.findOffsets.clear();
        ld.id = ent.id;
        ecs::LineDrawState* ldp = &ld;
        const float fontPx = typeset ? theme::type::BODY : code_font_px();
        cfg.with_on_draw_bg([ldp, fontPx](RectangleType r) {
            hanabi::text_select::draw(ldp->id, r, ldp->text, fontPx);
            if (!ldp->query.empty())
                hanabi::find_highlight::draw(r, ldp->text, ldp->query, fontPx,
                                             ldp->findCached ? &ldp->findOffsets : nullptr);
        });
        auto el = div(ctx, ep, cfg);
        selectable_text(ctx, el.ent(), raw, fontPx);
        ++li;
    }
    div(ctx, mk(parent, 51001 + seg),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kMathPadBot)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("display_math_pad"));
}

MainPaneSystem::TableLayout MainPaneSystem::table_layout(
    const std::vector<std::vector<std::string>>& rows, float textW,
    bool expanded, const std::vector<std::size_t>& order) {
    TableLayout out;
    if (rows.empty()) return out;
    std::size_t nCols = 0;
    for (const auto& r : rows) nCols = std::max(nCols, r.size());
    if (nCols == 0) nCols = 1;
    const float naturalW =
        hanabi::md_table_ops::natural_width(rows, 6.1f, 16.0f);
    out.avail_w = std::max(40.0f, textW - 10.0f);
    out.wide = naturalW > out.avail_w + 0.5f;
    out.grid_w = out.wide ? naturalW : out.avail_w;
    out.col_w = out.grid_w / static_cast<float>(nCols);
    out.row_h.assign(rows.size(), table_row_h(false));
    for (std::size_t ri = 0; ri < rows.size(); ++ri) {
        const bool header = ri == 0;
        RegularMessageFace regular(!header);
        int lines = 1;
        if (!out.wide) {
            for (const std::string& cell : rows[ri]) {
                const InlineParse ip = md_to_spans(cell);
                if (ip.visible.empty()) continue;
                // The counter takes two 5pt insets off what it's given;
                // a cell pads 8 either side, so it gets the column less
                // the 6 that leaves.
                lines = std::max(lines, count_styled_lines(
                    ip, out.col_w - 6.0f,
                    header ? theme::type::TABLE_HEADER
                           : theme::type::TABLE_BODY,
                    header ? theme::type::TABLE_HEADER_PT
                           : theme::type::TABLE_BODY_PT));
            }
        }
        out.row_h[ri] = hanabi::md_table_ops::row_height(lines, header, table_line_h(header));
    }
    const auto cap = hanabi::md_table_ops::cap_rows(
        static_cast<int>(rows.size()), expanded);
    out.total = out.row_h[0];
    for (int slot = 1; slot < cap.shown; ++slot) {
        const std::size_t ri =
            order[static_cast<std::size_t>(slot - 1)];
        out.total += out.row_h[ri];
    }
    if (cap.hidden > 0) out.total += table_row_h(false);
    return out;
}

float MainPaneSystem::natural_advance_rich(const std::string& body) {
    hanabi::prof::Scope _p("text.natural_advance");
    float widest = 0.0f;
    std::size_t start = 0;
    while (start <= body.size()) {
        const std::size_t nl = body.find('\n', start);
        const std::size_t end = (nl == std::string::npos) ? body.size() : nl;
        const std::string_view line = std::string_view(body).substr(start, end - start);
        if (is_table_start(body, start)) {
            std::vector<std::vector<std::string>> rows;
            start = scan_table(body, start, &rows);
            // A table wraps its cells now, so it has a width below
            // which it grows. Without this the cache would serve a
            // narrow height at every wider width.
            widest = std::max(widest, table_natural_advance(rows));
            continue;
        }
        if (!is_code_fence(line)) {
            if (const auto math = display_math_at(body, start)) {
                for (const std::string& drawn : display_math_drawn(math->source))
                    widest = std::max(widest, line_advance(drawn, theme::type::BODY));
                start = math->after;
                continue;
            }
        }
        if (is_code_fence(line)) {
            std::size_t p = (nl == std::string::npos) ? body.size() : nl + 1;
            while (p <= body.size()) {
                const std::size_t n2 = body.find('\n', p);
                const std::size_t e2 = (n2 == std::string::npos) ? body.size() : n2;
                std::string cl = body.substr(p, e2 - p);
                if (is_code_fence(cl)) {
                    p = (n2 == std::string::npos) ? body.size() : n2 + 1;
                    break;
                }
                // A fence wraps now (code_wrap.h): its widest line is
                // what it needs to stay unwrapped at a wider width.
                for (size_t t = cl.find('\t'); t != std::string::npos; t = cl.find('\t', t))
                    cl.replace(t, 1, "  ");
                const std::size_t n = code_points(cl);
                if (n > kMinCodeCols)
                    widest = std::max(widest, code_cols_need(n) - 2.0f * afterhours::ui::kTextInset);
                if (n2 == std::string::npos) { p = body.size() + 1; break; }
                p = n2 + 1;
            }
            start = p;
            continue;
        }
        if (const auto im = hanabi::md_image::parse_line(line)) {
            const auto t = md_image_target(*im);
            if (t.kind == hanabi::md_image::Kind::Local && hanabi::inline_image::available(t.where))
                widest = std::max(widest, md_image_settles_at(t.where) -
                                              2.0f * afterhours::ui::kTextInset);
            if (nl == std::string::npos) break;
            start = nl + 1;
            continue;
        }
        if (const int level = md_heading_level(line); level > 0) {
            const InlineParse ip = md_heading_parse(line);
            widest = std::max(widest, hanabi::run_text::advance(
                resolved_runs(ip, heading_font(level), heading_points(level)),
                heading_font(level)));
        } else {
            // In the faces the line draws in: plain prose under-measures
            // an identifier, and the cache would then call a wrapping
            // paragraph unwrapped and serve its height at wider widths.
            const auto block = hanabi::md::classify_block(line);
            const InlineParse ip = md_to_spans(block.text);
            if (!ip.visible.empty()) {
                ItalicLine slanted(block.kind == hanabi::md::BlockKind::Quote);
                widest = std::max(
                    widest, hanabi::md::block_indent(block) +
                                hanabi::run_text::advance(resolved_runs(ip),
                                                          theme::type::BODY));
            }
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return widest;
}

float MainPaneSystem::rich_body_h(const std::string& bodyIn, float textW,
                         bool live) {
    hanabi::prof::Scope _p("text.rich_body_h");
    // A paragraph under a list gets a paragraph's gap (ui/md_list_gap.h);
    // render_rich_body applies the same rule, so measure and draw agree.
    std::string gapped;
    const std::string& body = hanabi::md::list_gapped(bodyIn, gapped);
    float h = 0.0f;
    size_t start = 0;
    bool prevProse = false;
    Seg prevSeg = Seg::None;
    int tableSeg = 0;
    while (start <= body.size()) {
        size_t nl = body.find('\n', start);
        size_t end = (nl == std::string::npos) ? body.size() : nl;
        const std::string_view line = std::string_view(body).substr(start, end - start);
        // Line spacing's room between two lines of one paragraph
        // (prose_gap_before); every block but a prose line resets it.
        const bool afterProse = prevProse;
        prevProse = false;
        // ---- Markdown table: ONE atomic segment (mirror render) --------
        if (is_table_start(body, start)) {
            std::vector<std::vector<std::string>> rows;
            size_t p = scan_table(body, start, &rows);
            const std::string tkey = table_key(rows, tableSeg);
            const bool expanded = app_singleton() != nullptr &&
                                  app_singleton()->expandedTables.count(tkey) != 0;
            h += table_h(rows, textW, expanded, tkey, live);
            // A table's height moves with the width now, and the
            // cells counted at their columns can't say where the
            // body's own answer stops holding. Hold this width
            // exactly, the way a styled line does.
            if (hanabi::text::FitInterval* sink = fit_interval_sink()) {
                const float w = text_wrap_width(textW);
                sink->merge(hanabi::text::FitInterval{
                    w, std::nextafter(w, std::numeric_limits<float>::infinity())});
            }
            prevSeg = Seg::Table;
            ++tableSeg;
            start = p;
            continue;
        }
        // ---- Display math: ONE atomic segment (mirror render) ---------
        if (!is_code_fence(line)) {
            if (const auto math = display_math_at(body, start)) {
                h += display_math_h(static_cast<int>(display_math_drawn(math->source).size()));
                prevSeg = Seg::Other;
                start = math->after;
                continue;
            }
        }
        if (is_code_fence(line)) {
            // A closed ```chart fence that parses is a chart; one that
            // does not keeps its source under a line saying why. Mirrors
            // render_rich_body.
            float chartReasonH = 0.0f;
            if (hanabi::chart::is_chart_lang(fence_lang(line))) {
                std::string src;
                std::size_t after = 0;
                const std::size_t from = (nl == std::string::npos) ? body.size() : nl + 1;
                if (chart_fence_body(body, from, src, after)) {
                    const auto ce = chart_entry(src);
                    if (ce->parse.ok()) {
                        h += chart_block_h(*ce->parse.spec);
                        prevSeg = Seg::Code;
                        start = after;
                        continue;
                    }
                    chartReasonH = chart_reason_h(ce->parse.failure, textW);
                }
            }
            h += chartReasonH;
            // A diff card's rows come from the one helper the draw uses:
            // pairing, hidden whitespace and both sides' wrapping move
            // the height together, so counting source lines here would
            // price a different card than the one on screen. Its height
            // holds at this width exactly, the way a table's does.
            {
                std::size_t after = 0;
                if (const auto card = diff_card_draw(
                        fence_lang(line), body,
                        (nl == std::string::npos) ? body.size() : nl + 1, textW,
                        &after)) {
                    if (hanabi::text::FitInterval* sink = fit_interval_sink()) {
                        const float w = text_wrap_width(textW);
                        sink->merge(hanabi::text::FitInterval{
                            w, std::nextafter(w, std::numeric_limits<float>::infinity())});
                    }
                    h += code_block_h(static_cast<int>(card->rows.size()), true);
                    prevSeg = Seg::Code;
                    start = after;
                    continue;
                }
            }
            // A fenced block is ONE atomic segment: scan to its closing
            // fence, count inner lines, add the whole block's height. Both
            // render + measure do this identical scan so heights agree.
            int codeLines = 0;
            std::size_t codeLongest = 0;
            size_t p = (nl == std::string::npos) ? body.size() : nl + 1;
            while (p <= body.size()) {
                size_t n2 = body.find('\n', p);
                size_t e2 = (n2 == std::string::npos) ? body.size() : n2;
                std::string cl = body.substr(p, e2 - p);
                if (is_code_fence(cl)) {  // closing fence
                    p = (n2 == std::string::npos) ? body.size() : n2 + 1;
                    break;
                }
                // A long line wraps between tokens -- as many rows as
                // the draw makes (tabs are two columns there too).
                for (size_t t = cl.find('\t'); t != std::string::npos; t = cl.find('\t', t))
                    cl.replace(t, 1, "  ");
                codeLines += (app_singleton() && !app_singleton()->wrapCodeLines)
                                 ? 1
                                 : static_cast<int>(hanabi::code_wrap::count(
                                       cl, code_cols(textW, shell_lang(fence_lang(line)))));
                codeLongest = std::max(codeLongest, code_points(cl));
                if (n2 == std::string::npos) { p = body.size() + 1; break; }
                p = n2 + 1;
            }
            if (hanabi::text::FitInterval* sink = fit_interval_sink())
                sink->merge(code_fit(codeLongest, textW));
            h += code_block_h(codeLines, !fence_lang(line).empty());
            prevSeg = Seg::Code;
            start = p;
            continue;
        }
        // ---- Markdown image: one segment (the picture or its chip) ------
        if (const auto im = hanabi::md_image::parse_line(line)) {
            h += md_image_h(*im, textW);
            prevSeg = Seg::Other;
            if (hanabi::text::FitInterval* sink = fit_interval_sink())
                sink->merge(md_image_fit(*im, textW));
            if (nl == std::string::npos) break;
            start = nl + 1;
            continue;
        }
        // ---- Heading: one segment, taller than a body line -------------
        if (md_heading_level(line) > 0) {
            h += heading_seg_h_for(line, textW);
            prevSeg = Seg::Heading;
            if (nl == std::string::npos) break;
            start = nl + 1;
            continue;
        }
        // VISIBLE length (markers removed) so inline **bold**/`code`/_em_
        // don't inflate the wrapped line count — must match render, which
        // wraps the same visible text (md_to_spans).
        if (line.empty()) {
            h += block_gap(prevSeg, next_seg(body, nl == std::string::npos ? body.size() : nl + 1));
        } else {
            const hanabi::md::Block block = hanabi::md::classify_block(line);
            if (block.kind == hanabi::md::BlockKind::Rule) {
                h += 1.0f;
                prevSeg = Seg::Rule;
            } else {
                const InlineParse ip = md_to_spans(block.text);
                ItalicLine slanted(block.kind ==
                                   hanabi::md::BlockKind::Quote);
                const Seg mine = seg_of(body, start, line);
                // Bullets breathe 2pt apart; numbered items and quote
                // lines don't.
                if (mine == Seg::Bullet && prevSeg == Seg::Bullet) h += 2.0f;
                h += prose_gap_before(afterProse && mine == Seg::Prose, line) +
                     prose_h(count_styled_lines(ip, block_text_w(block, textW)));
                prevProse = mine == Seg::Prose;
                prevSeg = mine;
            }
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return h;
}

const ecs::model::MsgRender& MainPaneSystem::measured(const api::Message& m, float textW,
                                      bool isLive, int index,
                                      AppComponent::StreamPhase phase,
                                      bool rich) {
    hanabi::prof::Scope _measured(isLive ? "transcript.live_measure"
                                         : "transcript.measured");
    // A message's thread references are drawn by title, so a rename
    // changes what is measured: the drawn names ride in the key.
    const hanabi::mention::Titled refs = titled_refs_of(m);
    const auto drawn_source = [&]() {
        return refs.labels.empty() && refs.text.empty() ? display_source(m) : refs.text;
    };
    const bool raw = !isLive && raw_message(m, index);
    // What a live reply may show: the device's streaming mode first, then
    // the live markdown rules over whatever it let through. One function,
    // because the audit below re-measures the same body the cache holds.
    const auto live_shown = [](const std::string& body) {
        return hanabi::md_live::live_body(hanabi::transcript_display::streamed(
            body, hanabi::transcript_display::streaming_from(
                      Settings::get().get_response_streaming())));
    };
    if (raw) rich = false;
    // The live row caches like any other, under its own key. It used to
    // bypass the cache on the theory that its body changes every frame;
    // it doesn't. Tokens arrive a few times a second and the display
    // draws sixty, and measured() runs three times a frame for the one
    // row -- twice to size it, once to draw it -- so a long reply was
    // stripped, live-shaped and re-measured whole three times a frame
    // whether or not a word had landed. The cache already hashes the
    // source, so a token is one miss and the frames between tokens are
    // hits. The key says live, because the live body holds back
    // half-written tables and fences and the settled row must never be
    // served that answer, and it says whether a tool row stands under
    // the words, because that row is in the height.
    std::string key =
        (m.id.empty() ? ("i" + std::to_string(index)) : m.id) +
        (raw ? "|raw" : rich ? "|r" : "|f") +
        (isLive ? (live_activity(m).empty() ? "|live" : "|live+tool") +
                      Settings::get().get_response_streaming()
                : "") +
        zoom_key() +
        (refs.signature.empty() ? std::string() : "|t" + refs.signature);
    // A masked body measures differently from the same body in the
    // clear, so the two can't share a cache entry.
    if (hanabi::redact::broadcast_mode()) key += "|bc";
    const std::size_t staleWas =
        hanabi::prof::enabled() ? render_cache().stale() : 0;
    {
        const std::size_t naturalWas = render_cache().natural();
        if (const auto* hit = render_cache().get(key, textW,
                                                 text_wrap_width(textW),
                                                 m.text)) {
            hanabi::prof::tick("cache.msgrender_hit");
            // HANABI_NATURAL_AUDIT=1: every hit the natural-width rule
            // served is re-measured the long way and compared. The rule
            // is exact by the wrapper's own logic; this is the check that
            // says so on the real fixtures, and scripts/resize_drive_gate.sh
            // runs with it on.
            static const bool audit = [] {
                const char* v = std::getenv("HANABI_NATURAL_AUDIT");
                return v && *v && std::string_view(v) != "0";
            }();
            if (render_cache().natural() != naturalWas) {
                // Served at a width the pair does not hold: by the
                // natural rule when nothing wrapped, by the interval
                // when something did. The second is the new count and
                // the one the big scene's gate should see rise above 0.
                hanabi::prof::tick(std::isfinite(hit->fit_hi)
                                       ? "cache.interval_hit"
                                       : "cache.natural_hit");
            }
            if (audit && render_cache().natural() != naturalWas) {
                std::string body = strip_inline_md(drawn_source());
                const std::string source = body;
                if (!rich && !raw) body = strip_inline_markers(body);
                if (isLive && rich) body = live_shown(body);
                int lines = count_lines(body, textW);
                float h =
                    rich ? rich_body_h(body, textW, isLive)
                    : raw ? flat_body_h(body, textW)
                          : prose_h(count_styled_lines(parse_flat_body(source),
                                                       textW)) +
                                2.0f * kBodyPad;
                if (isLive && body.empty()) {
                    lines = 1;
                    h = body_text_h(1);
                } else if (isLive && !live_activity(m).empty()) {
                    h += kStreamActivityGap + body_text_h(1);
                }
                hanabi::prof::tick("cache.natural_audited");
                if (lines != hit->line_count || h != hit->height) {
                    hanabi::prof::tick("cache.natural_mismatch");
                    std::fprintf(stderr,
                                 "[natural-audit] MISMATCH %s w=%.2f "
                                 "cached lines=%d h=%.2f direct lines=%d "
                                 "h=%.2f natural=%.2f\n",
                                 key.c_str(), textW, hit->line_count,
                                 hit->height, lines, h,
                                 hit->natural_advance);
                }
            }
            return *hit;
        }
        hanabi::prof::tick("cache.msgrender_miss");
        hanabi::prof::tick(render_cache().stale() > staleWas
                               ? "cache.miss_widthstale"
                               : "cache.miss_absent");
    }
    ecs::model::MsgRender r;
    // Rich (assistant) path KEEPS inline markers so render_rich_body can
    // color them as spans (gap upstream a1b9a4b); the flat (user) path strips them since
    // it renders one plain label. Both go through normalize_md_lines
    // (bullets / rules) via strip_inline_md.
    r.body = raw ? redact_secrets(m.text) : strip_inline_md(drawn_source());
    const std::string flatSource = r.body;
    if (!rich && !raw) r.body = strip_inline_markers(r.body);
    // Nothing is written into a live body to say it is live. The old
    // placeholder word sized the bubble the thinking row then overflowed,
    // and the old " |" caret was source text: it landed inside code
    // lines and table rows, and the code block's Copy carried it to the
    // clipboard. The row and the caret are drawn as shapes instead.
    (void)phase;
    if (isLive && rich) r.body = live_shown(r.body);
    // Every width-dependent term of the count and the height below goes
    // through count_lines (tables, code blocks and blank lines are flat
    // in the width; see rich_body_h), so the widths this entry holds at
    // are the intersection of what every count it asked for holds at --
    // collected here off the counter's own probes. That is what lets a
    // message that WRAPS be served at the next width of a resize drag
    // without re-measuring, exactly, for as long as none of its line
    // breaks would move; MsgRender::fit_lo/fit_hi.
    hanabi::text::FitInterval holds = hanabi::text::FitInterval::everywhere();
    {
        ScopedFitSink sink(&holds);
        r.line_count = count_lines(r.body, textW);  // logical lines (for fold)
        r.wrap_w = textW;
        r.height = rich ? rich_body_h(r.body, textW, isLive)
                    : raw ? flat_body_h(r.body, textW)
                          : prose_h(count_styled_lines(
                                        parse_flat_body(flatSource), textW)) +
                                2.0f * kBodyPad;
    }
    if (isLive && r.body.empty()) {
        // The thinking row stands in for one line of prose.
        r.line_count = 1;
        r.height = body_text_h(1);
    } else if (isLive && !live_activity(m).empty()) {
        // A tool running after some words draws its row under them.
        r.height += kStreamActivityGap + body_text_h(1);
    }
    r.fit_lo = holds.lo;
    r.fit_hi = holds.hi;
    // Whether this entry is good at every wider width too; see MsgRender.
    // Not for the live row, whose body changes every frame anyway.
    if (!isLive) {
        const float known = render_cache().known_natural_advance(key, m.text);
        r.natural_advance =
            known >= 0.0f ? known
            : rich ? std::max(natural_advance_rich(r.body),
                              natural_advance_flat(r.body))
                   : raw ? natural_advance_flat(r.body)
                         : std::max(natural_advance_flat(r.body),
                                    flat_runs_advance(parse_flat_body(flatSource)));
        r.unwrapped = text_wrap_width(textW) >= r.natural_advance;
    }
    const ecs::model::MsgRender& out = render_cache().put(key, m.text, std::move(r));
    hanabi::prof::gauge("cache.msgrender_entries",
                        render_cache().total_size());
    hanabi::prof::gauge("cache.msgrender_threads", render_cache().threads());
    return out;
}

float MainPaneSystem::bubble_height(const api::Message& m, float paneWidth, bool isLive,
                    int index, bool showAuthor) {
    hanabi::prof::Scope _p("measure.bubble_h");
    if (m.role == api::Role::System) return 22.0f + 16.0f;
    if (!isLive && draws_no_bubble(m)) return 0.0f;
    const bool isUser = (m.role == api::Role::User);
    if (isUser) {
        const UserBox box = user_box(m, paneWidth, isLive, index,
                                     AppComponent::StreamPhase::Idle);
        const auto& mr = measured(m, box.textW, isLive, index,
                                  AppComponent::StreamPhase::Idle,
                                  /*rich=*/false);
        // +12px for the sync-glyph child under the body when sync!=None
        // (a real ✓/✓✓ corner mark, gap #28 now fixed); server-loaded
        // messages (sync==None) add nothing. Mirrors render_bubble.
        const float authorH = (!m.author_name.empty() || !m.author_id.empty())
                                  ? kAuthorH + kAuthorGap : 0.0f;
        // Link-preview cards under the reader's own message too (iss-xxxx):
        // the strip is a child of the bubble, so its height is inside the
        // bubble's own pads. Mirrors render_bubble's user path.
        AppComponent* app = app_singleton();
        const std::string mkey =
            m.id.empty() ? ("msg" + std::to_string(index)) : m.id;
        const float stripH =
            (!isLive && app) ? link_strip_h(*app, m, mkey, box.bubbleW) : 0.0f;
        // kBubblePadTop/Bot are the bubble's OWN padding, the same two
        // numbers render_bubble hands to with_padding. The old code used a
        // single kUserPadV=14 here while the draw padded more, so every
        // user message measured shorter than it drew.
        // The flat label box carries 2pt either side of its line, so
        // the bubble's configured pad is 7 and the ink still sits 9
        // from the edge. Footer and link cards stack below it.
        return kTurnGapTop + authorH + (kBubblePadTop - kBodyPad) +
               mr.height + attachment_stack_h(m.attachments, box.textW) +
               (kBubblePadBot - kBodyPad) + footer_h(isLive) + stripH +
               kTurnGapBot;
    }
    float textW = asst_text_w(paneWidth);
    const auto& mr = measured(m, textW, isLive, index,
                              AppComponent::StreamPhase::Idle,
                              /*rich=*/true);
    bool folded = is_folded(m, index, mr.line_count, isLive);
    float bodyH = folded
                      ? rich_body_h(first_n_lines(mr.body, textW, kFoldLines),
                                    textW)
                      : mr.height;
    // + the assistant bubble's own vertical padding, which the draw
    // applies as with_padding on the bubble the body now lives in.
    const bool raw = !isLive && raw_message(m, index);
    if (raw) bodyH = mr.height;
    float h = kTurnGapTop +
              (has_author_row(m, isLive, showAuthor)
                   ? (kAuthorH + kAuthorGap) : 0.0f) +
              (bare_replies() ? 0.0f : kBubblePadTop + kBubblePadBot) +
              bodyH + footer_h(isLive) + kTurnGapBot;
    AppComponent* app = app_singleton();
    const std::string mkey =
        m.id.empty() ? ("msg" + std::to_string(index)) : m.id;
    bool expanded = app && app->expandedMsgs.count(mkey) != 0;
    if (!isLive && !raw && (folded || (expanded && mr.line_count > kFoldLines)))
        h += kFoldBtnH;
    // Inline image term (mirrors render_bubble's asst_image element:
    // margin.top 8 + fitted image height + margin.bottom 4).
    if (!m.image_path.empty() &&
        hanabi::inline_image::available(m.image_path))
        h += 4.0f + hanabi::inline_image::fitted_height(m.image_path, textW);
    if (!m.attachments.empty())
        h += attachment_stack_h(m.attachments, textW);
    if (!isLive && app) h += link_strip_h(*app, m, mkey, asst_bubble_w(paneWidth));
    if (!isLive && !m.widgets_json.empty())
        h += hanabi::chat_widgets::stack_height(renderSessionId_, m.widgets_json,
                                                asst_bubble_w(paneWidth));
    return h;
}

void MainPaneSystem::render_link_strip(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
                       const api::Message& m, const std::string& mkey, float textW) {
    namespace lp = api::link_preview;
    if (!lp::shows_cards(m.role)) return;
    const auto cards = app.link_cards(m.text);
    if (cards.empty()) return;
    const bool run = cards.size() > kStripCollapsed;
    const bool all = !run || app.linkPreviews.expanded.count(mkey) != 0;
    const std::size_t shown = all ? cards.size() : kStripCollapsed;
    const float cardW = std::min(kCardMaxW, textW);
    auto strip = div(ctx, mk(parent, 8),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(textW), children()})
            .with_margin(Margin{.top = pixels(kStripTop)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("link_strip"));
    if (run)
        div(ctx, mk(strip.ent(), 1),
            ComponentConfig{}
                .with_label(lp::count_label(cards))
                .with_size(ComponentSize{pixels(cardW), pixels(kStripCountH)})
                .with_margin(Margin{.bottom = pixels(kCardGap)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(caption_px(10.0f))
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("link_strip_count"));
    const auto cardBg = theme::over(theme::panel_bg_2(), theme::panel_bg());
    const auto now = capture_clock::display_now();
    for (std::size_t i = 0; i < shown; ++i) {
        const lp::Card& c = cards[i];
        const std::string footer = lp::footer(c, now);
        const float h = link_card_h(c, textW);
        // button(), not a held-press listener: a press that expanded the
        // strip must not land on the card that appears under it.
        auto card = button(ctx, mk(strip.ent(), 10 + static_cast<int>(i)),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(cardW), pixels(h)})
                .with_margin(Margin{.bottom = pixels(kCardGap)})
                .with_padding(Padding{.top = pixels(kCardPadV), .right = pixels(12),
                                      .bottom = pixels(kCardPadV), .left = pixels(12)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(cardBg)
                .with_custom_hover_bg(theme::hover_over(cardBg))
                .with_border(theme::border(), pixels(1.0f))
                .with_corner_radius(8.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_debug_name("link_card_" + c.id));
        if (card) hanabi::links::open(c.url);
        auto idRow = div(ctx, mk(card.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kCardIdRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("link_card_idrow"));
        div(ctx, mk(idRow.ent(), 4),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(10), pixels(10)})
                .with_margin(Margin{.right = pixels(4)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([kind = c.kind](RectangleType r) {
                    draw_link_kind(kind, r, theme::text_secondary());
                })
                .with_debug_name(std::string("link_card_glyph_") +
                                 lp::kind_name(c.kind)));
        div(ctx, mk(idRow.ent(), 1),
            ComponentConfig{}
                .with_label(c.id)
                .with_size(ComponentSize{children(), pixels(kCardIdRowH)})
                .with_margin(Margin{.right = pixels(4)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font("mono", theme::type::mono_points(12.0f))
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("link_card_id"));
        const auto badge = [&](int id, const std::string& label, lp::Tone tone, const char* dbg) {
            if (label.empty()) return;
            const theme::Color fg = tone_color(tone);
            const theme::Color fill =
                theme::over(theme::Color{fg.r, fg.g, fg.b, 38}, cardBg);
            const char* tone_name = tone == lp::Tone::Settled ? "settled"
                                    : tone == lp::Tone::Active ? "active"
                                    : tone == lp::Tone::Wrong  ? "wrong"
                                                               : "quiet";
            const auto shape = hanabi::status_glyph::for_badge(label, tone_name);
            const float text_w = std::ceil(theme::text_px(
                label, caption_px(10.0f), afterhours::colors::FontWeight::SemiBold));
            // 8 glyph, 2 gap, 5 either side, tone at 15%: status reads
            // by shape as well as colour.
            auto pill = div(ctx, mk(idRow.ent(), id),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(5.0f + 8.0f + 2.0f + text_w + 5.0f),
                                             pixels(14)})
                    .with_margin(Margin{.right = pixels(4)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{.right = pixels(5), .left = pixels(5)})
                    .with_custom_background(fill)
                    .with_roundness(1.0f)
                    .with_debug_name(std::string(dbg) + "_pill"));
            div(ctx, mk(pill.ent(), 1),
                ComponentConfig{}

                    .with_size(ComponentSize{pixels(8), pixels(8)})
                    .with_margin(Margin{.right = pixels(2)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_fg([shape, fg, fill](RectangleType r) {
                        hanabi::status_glyph::draw(
                            shape, r.x + r.width * 0.5f,
                            r.y + r.height * 0.5f, 8.0f, fg, fill);
                    })
                    .with_debug_name(std::string(dbg) + "_glyph_" +
                                     hanabi::status_glyph::name_of(shape)));
            div(ctx, mk(pill.ent(), 2),
                ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{pixels(text_w), pixels(14)})
                    .with_text_inset(0.0f, 0.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(fg)
                    .with_font_size(caption_px(10.0f))
                    .with_font_weight(theme::type::EMPHASIS)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name(dbg));
        };
        badge(2, lp::priority_label(c), lp::priority_tone(c), "link_card_priority");
        badge(3, lp::status_label(c), lp::status_tone(c), "link_card_status");
        div(ctx, mk(card.ent(), 2),
            ComponentConfig{}
                .with_label(c.title)
                .with_size(ComponentSize{percent(1.0f), pixels(link_title_h(c, textW))})
                .with_margin(Margin{.top = pixels(kCardGap)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(caption_px(12.0f))
                .with_font_weight(theme::type::EMPHASIS)
                .with_line_height(pixels(std::round(
                    15.0f * static_cast<float>(text_zoom()))))
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Wrap)
                .with_roundness(0.0f)
                .with_debug_name("link_card_title"));
        if (!footer.empty())
            div(ctx, mk(card.ent(), 3),
                ComponentConfig{}
                    .with_label(footer)
                    .with_size(ComponentSize{percent(1.0f), pixels(kCardFooterH)})
                    .with_margin(Margin{.top = pixels(3)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(caption_px(10.0f))
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("link_card_footer"));
    }
    if (run) {
        const std::string label = all ? "Show fewer"
                                      : "Show all " + std::to_string(cards.size());
        if (button(ctx, mk(strip.ent(), 2),
                   ComponentConfig{}
                       .with_label(label)
                       .with_size(ComponentSize{children(), pixels(kStripMoreH)})
                       .with_padding(Padding{.right = pixels(11), .left = pixels(11)})
                       .with_custom_background(theme::panel_bg_2())
                       .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                       .with_custom_text_color(theme::text_secondary())
                       .with_font_size(caption_px(12.0f))
                       .with_alignment(TextAlignment::Center)
                       .with_cursor(afterhours::ui::CursorType::Pointer)
                       .with_roundness(0.35f)
                       .with_debug_name("link_strip_more"))) {
            if (all) app.linkPreviews.expanded.erase(mkey);
            else app.linkPreviews.expanded.insert(mkey);
            invalidate_item_geometry(-1);
        }
    }
}

// ---- Cards a message carried (api/chat_widgets.h) --------------------------
//
// Drawn under the reply, in the transcript, at heights bubble_height already
// promised the virtualizer. Native cards are ordinary divs, so they scroll,
// clip and theme like everything else here. The one exception is a custom
// HTML widget: this pass leaves it a card with a title and an empty body of
// exactly the height the widget measured itself at, and records where that
// body stands so the native host can put a sandboxed web view in it after
// the frame settles. The rect comes from last frame's layout, which is how
// every popover anchor in this file already works; a scroll therefore moves
// the web view one frame behind the words, and the idle pulse settles it.

void MainPaneSystem::render_chat_widgets(UIContext<InputAction>& ctx, Entity& parent,
                                         AppComponent& app, const api::Message& m,
                                         float available) {
    namespace cw = hanabi::chat_widgets;
    const auto& widgets = cw::cached(m.widgets_json);
    if (widgets.empty()) return;
    const std::string session = renderSessionId_;
    const float cardW = cw::card_width(available);
    const float inner = cardW - 2.0f * cw::kPad;
    const auto cardBg = theme::over(theme::panel_bg_2(), theme::panel_bg());
    const auto label = [&](Entity& host, int id, const std::string& words, float w, float h,
                           theme::Color ink, float px, bool strong = false,
                           bool wrap = false, const char* dbg = "chat_widget_label") {
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
            .with_label(words)
            .with_size(ComponentSize{pixels(w), pixels(h)})
            .with_transparent_bg()
            .with_custom_text_color(ink)
            .with_font_size(caption_px(px))
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(wrap ? TextOverflow::Wrap : TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name(dbg));
        if (strong) cfg.with_font_weight(theme::type::EMPHASIS);
        if (wrap) cfg.with_line_height(pixels(16.0f));
        div(ctx, mk(host, id), cfg);
    };
    // A tap that answers sends real words through the same path Return uses,
    // aimed at the chat the card is standing in rather than whichever pane
    // happens to hold focus.
    const auto answer = [&](const std::string& words) {
        if (words.empty() || session.empty()) return;
        Pane* pane = painting_pane();
        const int at = pane != nullptr ? pane_index(app, *pane) : app.focusedPane;
        api::OutgoingMessage message;
        message.text = words;
        message.target = {at, session, session};
        message.local_id = api::attachments::make_local_id();
        dispatch_message(app, std::move(message));
    };
    const auto glyph = [&](Entity& host, int id, const std::string& kind, theme::Color ink) {
        div(ctx, mk(host, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(18), pixels(18)})
                .with_margin(Margin{.right = pixels(9), .top = pixels(2)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([kind, ink](RectangleType r) {
                    const float cx = r.x + r.width * 0.5f, cy = r.y + r.height * 0.5f;
                    const auto line = [&](float x1, float y1, float x2, float y2) {
                        afterhours::draw_line_ex({cx + x1, cy + y1}, {cx + x2, cy + y2},
                                                 1.3f, ink);
                    };
                    const auto box = [&](float w, float h) {
                        afterhours::draw_rectangle_lines_ex(
                            RectangleType{cx - w / 2, cy - h / 2, w, h}, 1.3f, ink);
                    };
                    if (kind == "calendar") {
                        box(13, 12); line(-6.5f, -2.5f, 6.5f, -2.5f);
                        line(-3.5f, -8, -3.5f, -4); line(3.5f, -8, 3.5f, -4);
                    } else if (kind == "mail") {
                        box(14, 10); line(-7, -5, 0, 1.5f); line(7, -5, 0, 1.5f);
                    } else if (kind == "link") {
                        line(-2, 6, 6, -2); line(1, -6.5f, 6.5f, -6.5f);
                        line(6.5f, -6.5f, 6.5f, -1);
                        afterhours::draw_rectangle_lines_ex(
                            RectangleType{cx - 7, cy - 1, 8, 8}, 1.3f, ink);
                    } else if (kind == "reply") {
                        line(-6, 0, 5, 0); line(1, -4.5f, 5.5f, 0); line(1, 4.5f, 5.5f, 0);
                    } else if (kind == "place") {
                        afterhours::draw_ring_segment(cx, cy - 1.5f, 4.2f, 5.6f, 0, 360, 20, ink);
                        line(-3.4f, 2.5f, 0, 8); line(3.4f, 2.5f, 0, 8);
                    } else if (kind == "travel") {
                        line(-7, 3, 7, -3); line(-1, -1, -3, -7); line(2, 1, 0, 7);
                    } else {
                        afterhours::draw_circle_v({cx, cy}, 2.2f, ink);
                    }
                })
                .with_debug_name("chat_widget_glyph_" + kind));
    };
    const auto row_view = [&](Entity& host, int id, const cw::Row& row) {
        const bool acts = !row.url.empty() || !row.reply.empty();
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{pixels(inner), pixels(cw::kRowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::FlexStart)
            .with_padding(Padding{.top = pixels(5), .bottom = pixels(5)})
            .with_roundness(0.0f)
            .with_debug_name("chat_widget_row"));
        if (acts) {
            cfg.with_custom_background(cardBg)
                .with_custom_hover_bg(theme::hover_over(cardBg))
                .with_cursor(afterhours::ui::CursorType::Pointer);
        } else {
            cfg.with_transparent_bg();
        }
        Entity* ent = nullptr;
        if (acts) {
            auto held = button(ctx, mk(host, id), cfg);
            if (held) {
                if (!row.reply.empty() && row.glyph == "reply") answer(row.reply);
                else if (!row.url.empty()) hanabi::links::open(row.url);
                else answer(row.reply);
            }
            ent = &held.ent();
        } else {
            ent = &div(ctx, mk(host, id), cfg).ent();
        }
        glyph(*ent, 1, row.glyph,
              row.warning ? theme::status_blocked() : theme::text_secondary());
        auto words = div(ctx, mk(*ent, 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(inner - 27.0f), pixels(cw::kRowH - 10.0f)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("chat_widget_row_words"));
        label(words.ent(), 1, row.title, inner - 27.0f, 17.0f,
              row.warning ? theme::status_blocked() : theme::text_primary(), 12.5f, true,
              false, "chat_widget_row_title");
        const std::string under = row.detail.empty() ? row.subtitle
                                  : row.subtitle.empty() ? row.detail
                                                         : row.subtitle;
        if (!under.empty() || !row.detail.empty())
            label(words.ent(), 2,
                  row.detail.empty() || row.subtitle.empty()
                      ? under
                      : row.subtitle + "  \xc2\xb7  " + row.detail,
                  inner - 27.0f, 16.0f, theme::text_secondary(), 11.0f, false, false,
                  "chat_widget_row_sub");
    };
    const auto action_button = [&](Entity& host, int id, const std::string& words,
                                   const char* dbg) {
        return static_cast<bool>(button(ctx, mk(host, id),
            ComponentConfig{}
                .with_label(words)
                .with_size(ComponentSize{children(), pixels(cw::kActionH - 6.0f)})
                .with_margin(Margin{.top = pixels(8)})
                .with_padding(Padding{.right = pixels(16), .left = pixels(16)})
                .with_custom_background(theme::accent())
                .with_custom_hover_bg(theme::hover_over(theme::accent()))
                .with_custom_text_color(theme::Color{255, 255, 255, 255})
                .with_font_size(caption_px(12.5f))
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_corner_radius(8.0f)
                .with_debug_name(dbg)));
    };

    auto stack = div(ctx, mk(parent, 40),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(cardW), children()})
            .with_margin(Margin{.top = pixels(cw::kCardTop)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg().with_roundness(0.0f)
            .with_debug_name("chat_widgets"));
    for (std::size_t wi = 0; wi < widgets.size(); ++wi) {
        const cw::Widget& w = widgets[wi];
        const std::string key = cw::state_key(session, w.id);
        const float reported = cw::reported_height(key);
        const float h = cw::height(w, available, reported);
        auto card = div(ctx, mk(stack.ent(), 10 + static_cast<int>(wi)),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(cardW), pixels(h)})
                .with_margin(Margin{.bottom = pixels(wi + 1 < widgets.size() ? cw::kCardGap : 0.0f)})
                .with_padding(Padding{.top = pixels(cw::kPad), .right = pixels(cw::kPad),
                                      .bottom = pixels(cw::kPad), .left = pixels(cw::kPad)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(cardBg)
                .with_border(theme::border(), pixels(1.0f))
                .with_corner_radius(12.0f)
                .with_debug_name("chat_widget_" + w.id));
        if (w.kind == cw::Kind::Html) {
            auto head = div(ctx, mk(card.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(inner), pixels(cw::kTitleH)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_transparent_bg().with_roundness(0.0f)
                    .with_debug_name("chat_widget_head"));
            label(head.ent(), 1, w.title, inner - 110.0f, cw::kTitleH,
                  theme::text_primary(), 13.0f, true, false, "chat_widget_title");
            label(head.ent(), 2, "state persists", 104.0f, cw::kTitleH,
                  theme::text_faint(), 10.5f, false, false, "chat_widget_note");
            if (w.html_too_big) {
                label(card.ent(), 2,
                      "This widget is larger than 1 MB, so Hanabi didn't run it.",
                      inner, cw::kSubH, theme::text_secondary(), 12.0f, false, true,
                      "chat_widget_too_big");
                continue;
            }
            const float bodyH = h - cw::kPad - cw::kTitleH - 4.0f - cw::kPad;
            auto body = div(ctx, mk(card.ent(), 2),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(inner), pixels(bodyH)})
                    .with_margin(Margin{.top = pixels(4)})
                    .with_transparent_bg().with_roundness(0.0f)
                    .with_debug_name("chat_widget_html_" + w.id));
            if (body.ent().has<afterhours::ui::UIComponent>()) {
                const RectangleType r =
                    body.ent().get<afterhours::ui::UIComponent>().rect();
                // Only rows the virtualizer built get here, and only ones a
                // layout has placed. A zero rect is a first frame, not a
                // widget at the corner of the window.
                if (r.width > 0.0f && r.height > 0.0f)
                    cw::frame_mounts().push_back(
                        {key, w.id, w.title, w.html,
                         cw::load_state(key, w.state_json), w.base, w.version,
                         r.x, r.y, r.width, bodyH, widgetViewport_.x, widgetViewport_.y,
                         widgetViewport_.width, widgetViewport_.height});
            }
            continue;
        }
        if (w.kind == cw::Kind::Choices) {
            int at = 1;
            if (!w.title.empty())
                label(card.ent(), at++, w.title, inner, cw::kTitleH + 4.0f,
                      theme::text_primary(), 13.0f, true, false, "chat_widget_title");
            const std::string chosen = [&] {
                const auto held = cw::json::parse(cw::load_state(key, w.state_json),
                                                  nullptr, false);
                const std::string local = cw::text_of(held, {"selectedText", "selected"});
                return local.empty() ? w.selected : local;
            }();
            for (const auto& chips : cw::chip_rows(w, inner)) {
                auto row = div(ctx, mk(card.ent(), at++),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(inner), pixels(cw::kChipH + 8.0f)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_transparent_bg().with_roundness(0.0f)
                        .with_debug_name("chat_widget_chips"));
                for (const std::size_t i : chips) {
                    const std::string& option = w.options[i];
                    const bool picked = option == chosen;
                    auto cfg = hanabi::ui::built_config(ComponentConfig{}
                        .with_label(option)
                        .with_size(ComponentSize{pixels(cw::chip_width(option, inner)),
                                                 pixels(cw::kChipH)})
                        .with_margin(Margin{.right = pixels(8)})
                        .with_border(picked ? theme::accent() : theme::border(), pixels(1.0f))
                        .with_custom_text_color(picked ? theme::Color{255, 255, 255, 255}
                                                       : theme::text_primary())
                        .with_font_size(caption_px(12.5f))
                        .with_alignment(TextAlignment::Center)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_corner_radius(16.0f)
                        .with_debug_name("chat_widget_chip_" + std::to_string(i)));
                    if (picked) cfg.with_custom_background(theme::accent());
                    else cfg.with_custom_background(theme::panel_bg())
                             .with_custom_hover_bg(theme::hover_over(theme::panel_bg()));
                    if (button(ctx, mk(row.ent(), 10 + static_cast<int>(i)), cfg) &&
                        chosen.empty()) {
                        // Remember the pick before sending it, so a second
                        // tap can't answer the same question twice.
                        cw::save_state(key, w.id,
                                       cw::json{{"selectedText", option}}.dump(),
                                       w.version);
                        answer(option);
                    }
                }
            }
            for (std::size_t i = 0; i < w.rows.size(); ++i)
                row_view(card.ent(), 60 + static_cast<int>(i), w.rows[i]);
            if (!w.selected.empty())
                label(card.ent(), 90, "Answered: " + w.selected, inner, 22.0f,
                      theme::text_faint(), 11.0f, false, false, "chat_widget_answered");
            continue;
        }
        label(card.ent(), 1, w.title, inner, cw::kTitleH, theme::text_primary(),
              13.5f, true, false, "chat_widget_title");
        if (!w.subtitle.empty())
            label(card.ent(), 2, w.subtitle, inner, 2.0f + cw::kSubH,
                  theme::text_secondary(), 12.0f, false, true, "chat_widget_sub");
        if (w.kind == cw::Kind::Pictures) {
            const auto held = cw::json::parse(cw::load_state(key, w.state_json),
                                              nullptr, false);
            std::vector<std::string> picks;
            if (cw::member(held, "picks").is_array())
                for (const auto& p : cw::member(held, "picks"))
                    if (p.is_string()) picks.push_back(p.get<std::string>());
            auto tiles = div(ctx, mk(card.ent(), 3),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(inner), pixels(cw::kPictureH)})
                    .with_margin(Margin{.top = pixels(8)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_transparent_bg().with_roundness(0.0f)
                    .with_debug_name("chat_widget_pictures"));
            const float tileW = (inner - 8.0f * static_cast<float>(w.pictures.size() - 1)) /
                                static_cast<float>(std::max<std::size_t>(1, w.pictures.size()));
            for (std::size_t i = 0; i < w.pictures.size(); ++i) {
                const cw::Picture& p = w.pictures[i];
                const bool picked =
                    std::find(picks.begin(), picks.end(), p.label) != picks.end();
                const bool local = !p.path.empty() && hanabi::inline_image::available(p.path);
                auto cfg = hanabi::ui::built_config(ComponentConfig{}
                    .with_size(ComponentSize{pixels(tileW), pixels(cw::kPictureH)})
                    .with_margin(Margin{.right = pixels(8)})
                    .with_padding(Padding{.top = pixels(4), .right = pixels(4),
                                          .bottom = pixels(4), .left = pixels(4)})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_custom_background(theme::panel_bg())
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_border(picked ? theme::accent() : theme::border(),
                                 pixels(picked ? 2.0f : 1.0f))
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_corner_radius(8.0f)
                    .with_debug_name("chat_widget_picture_" + std::to_string(i)));
                auto tile = button(ctx, mk(tiles.ent(), 10 + static_cast<int>(i)), cfg);
                if (tile) {
                    if (picked)
                        picks.erase(std::remove(picks.begin(), picks.end(), p.label),
                                    picks.end());
                    else if (w.multi) picks.push_back(p.label);
                    else picks = {p.label};
                    cw::save_state(key, w.id, cw::json{{"picks", picks}}.dump(), w.version);
                }
                if (local) {
                    const std::string path = p.path;
                    div(ctx, mk(tile.ent(), 1),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(tileW - 8.0f), pixels(60)})
                            .with_transparent_bg().with_roundness(0.0f)
                            .with_on_draw_fg([path, tileW](RectangleType r) {
                                hanabi::inline_image::draw(path, r.x, r.y, tileW - 8.0f, 60.0f);
                            })
                            .with_debug_name("chat_widget_picture_image"));
                } else {
                    // No local copy, and a card doesn't get to fetch one.
                    glyph(tile.ent(), 1, "place", theme::text_faint());
                    div(ctx, mk(tile.ent(), 3),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(tileW - 8.0f), pixels(40)})
                            .with_transparent_bg().with_roundness(0.0f)
                            .with_debug_name("chat_widget_picture_room"));
                }
                label(tile.ent(), 2, (picked ? "\xe2\x9c\x93 " : "") + p.label,
                      tileW - 8.0f, 20.0f,
                      picked ? theme::accent() : theme::text_secondary(), 11.0f,
                      picked, false, "chat_widget_picture_label");
            }
            if (action_button(card.ent(), 4, picks.empty() ? "Pick one first" : "Send pick",
                              "chat_widget_send_pick") && !picks.empty()) {
                std::string words = "I pick ";
                for (std::size_t i = 0; i < picks.size(); ++i)
                    words += (i ? ", " : "") + picks[i];
                answer(words);
            }
            continue;
        }
        int at = 3;
        if (!w.rows.empty()) {
            div(ctx, mk(card.ent(), at++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(inner), pixels(6)})
                    .with_transparent_bg().with_roundness(0.0f)
                    .with_debug_name("chat_widget_rows_room"));
            for (std::size_t i = 0; i < w.rows.size(); ++i)
                row_view(card.ent(), 10 + static_cast<int>(i), w.rows[i]);
        }
        if (!w.fields.empty()) {
            div(ctx, mk(card.ent(), at++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(inner), pixels(6)})
                    .with_transparent_bg().with_roundness(0.0f)
                    .with_debug_name("chat_widget_fields_room"));
            for (std::size_t i = 0; i < w.fields.size(); ++i) {
                auto line = div(ctx, mk(card.ent(), 40 + static_cast<int>(i)),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(inner), pixels(cw::kFieldH)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_transparent_bg().with_roundness(0.0f)
                        .with_debug_name("chat_widget_field"));
                label(line.ent(), 1, w.fields[i].first, 150.0f, cw::kFieldH,
                      theme::text_faint(), 11.5f, false, false, "chat_widget_field_key");
                label(line.ent(), 2, w.fields[i].second, inner - 150.0f, cw::kFieldH,
                      theme::text_primary(), 12.0f, false, false, "chat_widget_field_value");
            }
        }
        if (w.rows.empty() && w.fields.empty() && !w.fallback.empty())
            label(card.ent(), at++, w.fallback, inner, 6.0f + cw::kSubH,
                  theme::text_secondary(), 12.0f, false, true, "chat_widget_fallback");
        if (!w.action_label.empty() &&
            action_button(card.ent(), 80, w.action_label, "chat_widget_action")) {
            if (w.kind == cw::Kind::Control) {
                // Mapped controls move this app; an unmapped one says what
                // it wanted rather than pretending it did something.
                const std::string target = cw::lowered(w.action_target + " " + w.action_label);
                if (cw::holds(target, "setting"))
                    app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
                else if (cw::holds(target, "space"))
                    app.requestOpenTab = model::surface_tab_id(model::Surface::Spaces);
                else if (cw::holds(target, "search"))
                    app.requestOpenTab = model::surface_tab_id(model::Surface::Search);
                else if (cw::holds(target, "dark") || cw::holds(target, "light") ||
                         cw::holds(target, "theme")) {
                    const std::string value = cw::holds(target, "light") ? "light" : "dark";
                    app.themeChoice = value;
                    Settings::get().set_theme(value);
                    theme::set_look(theme::look_for_choice(value, hanabi::os_is_dark_mode()));
                } else if (!w.action_url.empty()) {
                    hanabi::links::open(w.action_url);
                } else {
                    app.raise_toast("Hanabi doesn't have a control for \xe2\x80\x9c" +
                                        w.action_label + "\xe2\x80\x9d yet.",
                                    "", AppComponent::ToastUndo::None);
                }
            } else if (!w.action_url.empty()) {
                hanabi::links::open(w.action_url);
            } else {
                answer(w.action_text);
            }
        }
    }
}

MainPaneSystem::UserBox MainPaneSystem::user_box(const api::Message& m, float paneWidth, bool isLive,
                 int index, AppComponent::StreamPhase phase) {
    // The reader's lane holds the avatar and the bubble.
    float maxW = message_lane(paneWidth) - avatar_d() - avatar_gap();
    if (maxW < 80.0f) maxW = 80.0f;
    const float maxTextW = maxW - 2.0f * kBubbleCfgPadX;
    // The hug is a pure function of (body, maxTextW), and the body is a
    // pure function of the message — so on a thread that is not streaming
    // it is the same answer every frame, for every message, on-screen or
    // not. Computing it cost a wrap of the whole body plus a text measure
    // per resulting line, and pass 1 asks for EVERY user message in the
    // thread. Live messages skip the memo: their text changes per frame,
    // which is the one case where recomputing is the correct answer.
    const std::string hugKey =
        (m.id.empty() ? ("i" + std::to_string(index)) : m.id) + "|hug" +
        (hanabi::redact::broadcast_mode() ? "|bc" : "") + zoom_key();
    if (!isLive) {
        if (const auto w = render_cache().hug(hugKey, maxTextW,
                                              text_wrap_width(maxTextW),
                                              m.text)) {
            hanabi::prof::tick("cache.hug_hit");
            return box_from_text_w(m.attachments.empty()
                                       ? w->text_w
                                       : std::max(w->text_w, attachment_floor(m, maxTextW)));
        }
        hanabi::prof::tick("cache.hug_miss");
    }
    const auto& mr = measured(m, maxTextW, isLive, index, phase,
                              /*rich=*/false);
    // Widest wrapped line, measured with the font that will draw it. The
    // +kLabelInsetX*2 puts back what the label takes off its own rect, so
    // the text cannot re-wrap inside the narrowed box.
    //
    // The lines are taken as BYTE RANGES rather than as strings
    // (src/util/wrap_count.h): this used to be
    // `for (const auto& ln : wrapped_lines(mr.body, maxTextW))`, which
    // built and destroyed one std::string per wrapped line, plus the
    // vector, to produce one float. The ranges are checked line for line
    // against the vendored wrapper in tests/unit/test_wrap_count.cpp, so
    // the widths measured here are the widths of the lines that will be
    // drawn -- including the trailing whitespace on the last line of a
    // paragraph, which has width and which a naive span would drop.
    const hanabi::mention::Titled refs = titled_refs_of(m);
    InlineParse ip = parse_flat_body(strip_inline_md(
        refs.labels.empty() && refs.text.empty() ? display_source(m)
                                                 : refs.text));
    if (ip.visible != mr.body) {
        ip = InlineParse{};
        ip.visible = mr.body;
        ip.spans.push_back({mr.body, theme::text_primary()});
        ip.styles.push_back({});
    }
    const auto runs = resolved_runs(ip);
    float widest = 0.0f;
    for (const auto line : styled_lines(ip, runs, maxTextW))
        widest = std::max(widest, hanabi::run_text::measure_range(
                                      runs, line.begin, line.end,
                                      theme::type::BODY));
    const float textW = std::min(maxTextW, widest + 2.0f * kLabelInsetX);
    if (!isLive) {
        // With nothing soft-wrapped, `widest` is the widest hard line and
        // the hug at any wider max width is the same number, capped.
        // Stored without the attachment floor, which the hit re-applies.
        const bool unwrapped = mr.unwrapped;
        render_cache().put_hug(hugKey, m.text, maxTextW, textW, unwrapped,
                               mr.natural_advance,
                               widest + 2.0f * kLabelInsetX);
    }
    return box_from_text_w(m.attachments.empty() ? textW
                                                 : std::max(textW, attachment_floor(m, maxTextW)));
}

void MainPaneSystem::render_table(UIContext<InputAction>& ctx, Entity& parent, int id,
                  const std::vector<std::vector<std::string>>& rows,
                  float textW, const std::vector<hanabi::md_table::Align>& aligns,
                  const std::string& tableKey, bool expanded,
                  bool streamCaret) {
    if (rows.empty()) return;
    // Column count = the widest row (ragged rows are padded with blanks).
    size_t nCols = 0;
    for (const auto& r : rows) nCols = std::max(nCols, r.size());
    if (nCols == 0) nCols = 1;
    const auto cap = hanabi::md_table_ops::cap_rows(static_cast<int>(rows.size()), expanded);
    const int nRows = cap.shown;
    // Sorting: ascending, descending, then the agent's order again. A
    // table still arriving keeps the agent's order and offers no sort,
    // the way the reference limits it to settled rows: rows landing
    // under a sort jump to their sorted places, and the reader loses
    // the row they were watching arrive.
    AppComponent* sortApp = liveBody_ ? nullptr : app_singleton();
    std::pair<int,int> sort{-1,0};
    const std::vector<std::size_t> order =
        table_order(rows, tableKey, liveBody_, &sort);
    const TableLayout layout = table_layout(rows, textW, expanded, order);
    const float availW = layout.avail_w;
    const bool wide = layout.wide;
    const float gridW = layout.grid_w;
    const float colW = layout.col_w;

    auto frame = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(availW),
                                     pixels(layout.total -
                                            2.0f * kTableVMargin)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_overflow(wide ? Overflow::Scroll : Overflow::Visible, Axis::X)
            .with_margin(Margin{.top = pixels(kTableVMargin), .left = pixels(5),
                                .bottom = pixels(kTableVMargin)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(wide ? "md_table_scroll" : "md_table_frame"));
    auto grid = div(ctx, mk(frame.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(gridW),
                                     pixels(layout.total -
                                            2.0f * kTableVMargin)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_custom_background(theme::over_opacity(theme::color::kBlack, theme::roles().bot, 0.15))
            .with_overflow(Overflow::Hidden)
            .with_corner_radius(8.0f)
            .with_debug_name("md_table"));
    grid.ent().addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
    grid.ent().get<afterhours::HasColor>().skip_hover_override = true;
    if (AppComponent* app = app_singleton();
        app != nullptr && ctx.is_right_click(grid.ent().id))
        app->menuTableRows = rows;
    const auto more_rows_row = [&]() {
        if (cap.hidden <= 0) return;
        auto more = button(ctx, mk(grid.ent(), 1 + nRows * 2 + 1),
            ComponentConfig{}
                .with_label(hanabi::md_table_ops::more_rows_label(cap.hidden))
                .with_size(ComponentSize{percent(1.0f), pixels(table_row_h(false))})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                .with_custom_text_color(theme::accent())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_border_top(theme::row_separator(), pixels(1.0f))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_roundness(0.0f)
                .with_debug_name("md_table_more_rows"));
        if (AppComponent* app = app_singleton(); more && app != nullptr && !tableKey.empty()) {
            app->expandedTables.insert(tableKey);
            invalidate_body_geometry();
        }
    };

    for (int slot = 0; slot < nRows; ++slot) {
        const int ri = slot == 0 ? 0 : static_cast<int>(order[static_cast<std::size_t>(slot-1)]);
        const bool header = (slot == 0);
        RegularMessageFace regular(!header);
        const float rowH = layout.row_h[static_cast<std::size_t>(ri)];
        // The grid's own corners don't clip its children, so the outer
        // rows carry them. Without this the header fill started at
        // full width and the table's top was dead square while its
        // bottom rounded. The row box also takes the row's real
        // height: it used to take a body row's whatever it held, and
        // the header's extra points landed as padding under the last
        // row instead.
        const bool last = slot == nRows - 1 && cap.hidden <= 0;
        auto rowCfg = hanabi::ui::built_config(ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(rowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                // Measured off the reference's film: black at 40% over
                // the bubble for the header, 15% for the body, with a
                // 3% white zebra on alternate rows. No rules between.
                .with_custom_background(header
                    ? theme::over_opacity(theme::color::kBlack, theme::roles().bot, 0.40)
                    : (slot % 2 == 0
                        ? theme::over_opacity(theme::color::kWhite,
                              theme::over_opacity(theme::color::kBlack, theme::roles().bot, 0.15), 0.03)
                        : theme::over_opacity(theme::color::kBlack, theme::roles().bot, 0.15)))
                .with_corner_radius(header || last ? 8.0f : 0.0f)
                .with_rounded_corners(std::bitset<4>(
                    (header ? 0b1100 : 0) | (last ? 0b0011 : 0)))
                .with_debug_name("md_table_row"));
        auto rowDiv = div(ctx, mk(grid.ent(), 1 + slot * 2), rowCfg);
        for (size_t ci = 0; ci < nCols; ++ci) {
            std::string cell =
                ci < rows[ri].size() ? rows[ri][ci] : std::string();
            // Ellipsize to the column width (~6px/char at ROW size).
            size_t budget = static_cast<size_t>((colW - 16.0f) / 6.1f);
            if (budget < 3) budget = 3;
            const InlineParse cip = md_to_spans(cell);
            std::string label = cip.visible;
            if (header && sort.first == static_cast<int>(ci) && sort.second != 0)
                label += sort.second > 0 ? " \xe2\x86\x91" : " \xe2\x86\x93";
            const std::string drawn =
                wide ? fmtutil::ellipsize(label, budget + 2) : label;
            auto cellCfg = hanabi::ui::built_config(ComponentConfig{}
                    .with_label(drawn)
                    .with_size(ComponentSize{pixels(colW), pixels(rowH)})
                    .with_line_height(pixels(table_line_h(header)))
                    .with_text_overflow(wide ? TextOverflow::Ellipsis
                                             : TextOverflow::Wrap)
                    .with_text_inset(8.0f, 0.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(header ? theme::highlight()
                                                   : theme::text_primary())
                    .with_font_weight(header ? theme::type::EMPHASIS
                                             : theme::type::REGULAR)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("md_table_cell"));
            in_message_face(cellCfg, header ? theme::type::TABLE_HEADER
                                                      : theme::type::TABLE_BODY);
            const float cellPx = header ? theme::type::TABLE_HEADER
                                        : theme::type::TABLE_BODY;
            const bool cellHost = cip.needs_line_host() && drawn == cip.visible;
            if (cellHost) {
                cellCfg.with_label("")
                              .with_flex_direction(FlexDirection::Column)
                              .with_flex_wrap(FlexWrap::NoWrap)
                              .with_justify_content(JustifyContent::Center);
            } else if (!header && drawn == label) {
                cellCfg.with_styled_label(cip.styled());
            }
            Entity* cellEnt = nullptr;
            if (header && rows.size() > 2 && !tableKey.empty() && sortApp) {
                cellCfg.with_cursor(afterhours::ui::CursorType::Pointer)
                                 .with_click_activation(ClickActivationMode::Press);
                auto cellButton = button(ctx, mk(rowDiv.ent(), 1 + static_cast<int>(ci)), cellCfg);
                cellEnt = &cellButton.ent();
                if (cellButton && sortApp) {
                    if (sort.first != static_cast<int>(ci)) sortApp->tableSorts[tableKey] = {static_cast<int>(ci), 1};
                    else if (sort.second > 0) sortApp->tableSorts[tableKey] = {static_cast<int>(ci), -1};
                    else sortApp->tableSorts.erase(tableKey);
                    invalidate_body_geometry();
                }
            } else {
                cellEnt = &div(ctx, mk(rowDiv.ent(), 1 + static_cast<int>(ci)), cellCfg).ent();
            }
            if (cellHost && cellEnt != nullptr) {
                auto runs = resolved_runs(
                    cip, cellPx,
                    header ? theme::type::TABLE_HEADER_PT
                           : theme::type::TABLE_BODY_PT);
                if (header)
                    for (auto& r : runs) {
                        r.color = theme::highlight();
                        if (r.weight == theme::type::REGULAR)
                            r.weight = theme::type::EMPHASIS;
                    }
                const auto& cellLines =
                    styled_lines(cip, runs, colW - 6.0f, cellPx);
                for (std::size_t li = 0; li < cellLines.size(); ++li) {
                    auto lineRow = div(
                        ctx, mk(*cellEnt, static_cast<afterhours::EntityID>(li)),
                        ComponentConfig{}
                            .with_size(ComponentSize{
                                pixels(colW), pixels(table_line_h(header))})
                            .with_flex_direction(FlexDirection::Row)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_padding(Padding{.left = pixels(8)})
                            .with_transparent_bg()
                            .with_roundness(0.0f)
                            .with_debug_name("md_table_cell_line"));
                    const auto pieces =
                        hanabi::run_text::slice(runs, cellLines[li]);
                    for (std::size_t k = 0; k < pieces.size(); ++k) {
                        const auto& r = pieces[k];
                        if (r.text.empty()) continue;
                        div(ctx, mk(lineRow.ent(),
                                    static_cast<afterhours::EntityID>(k)),
                            ComponentConfig{}
                                .with_label(r.text)
                                .with_size(ComponentSize{
                                    pixels(std::max(
                                        0.0f, hanabi::run_text::advance_of(
                                                  r, 0, r.text.size(), cellPx))),
                                    pixels(table_line_h(header))})
                                .with_line_height(pixels(table_line_h(header)))
                                .with_text_inset(0.0f, 0.0f)
                                .with_transparent_bg()
                                .with_custom_text_color(r.color)
                                .with_font(r.face, r.px)
                                .with_font_weight(r.weight)
                                .with_text_overflow(TextOverflow::Clip)
                                .with_alignment(TextAlignment::Left)
                                .with_roundness(0.0f)
                                .with_debug_name(
                                    r.face == hanabi::run_text::kCodeFace
                                        ? "inline_code"
                                        : "md_table_cell_run"));
                    }
                }
            }
            // The caret sits after the last words that arrived, which in
            // a table is the last cell with anything in it.
            if (streamCaret && cellEnt != nullptr && slot == nRows - 1) {
                std::size_t lastCol = 0;
                for (std::size_t c = 0; c < nCols; ++c)
                    if (c < rows[ri].size() && !rows[ri][c].empty())
                        lastCol = c;
                if (ci == lastCol) {
                    const std::string drawn =
                        fmtutil::ellipsize(label, budget + 2);
                    const float advance = theme::text_px(
                        drawn, header ? theme::type::TABLE_HEADER
                                      : theme::type::TABLE_BODY);
                    render_stream_caret(
                        ctx, *cellEnt,
                        std::min(colW - 3.0f, 8.0f + advance + 2.0f),
                        (rowH - 14.0f) * 0.5f, 14.0f);
                }
            }
            (void)aligns;
        }
    }
    more_rows_row();
}

void MainPaneSystem::draw_chart_plot(const ChartEntry& e, RectangleType rc, float scale,
                            float tickPx) {
    if (!e.parse.ok() || !e.layout) return;
    const hanabi::chart::Spec& spec = *e.parse.spec;
    const hanabi::chart::Layout& lay = *e.layout;
    const float left = 52.0f * scale;
    const float top = 16.0f * scale;
    const float width = std::max(1.0f, rc.width - left - 8.0f * scale);
    const float height = std::max(1.0f, rc.height - top - 22.0f * scale);
    const theme::Color muted = theme::text_secondary();
    const theme::Color grid = theme::over(theme::Color{muted.r, muted.g, muted.b, 64}, theme::code_bg());
    const auto X = [&](const std::string& label) {
        return rc.x + left + static_cast<float>(lay.x_fraction(label, spec.mark)) * width;
    };
    const auto Y = [&](double v) {
        return rc.y + top + (1.0f - static_cast<float>(lay.y_fraction(v))) * height;
    };
    for (int tick = 0; tick <= 4; ++tick) {
        const double f = static_cast<double>(tick) / 4.0;
        const float yy = rc.y + top + (1.0f - static_cast<float>(f)) * height;
        afterhours::draw_line_ex(afterhours::vec2{rc.x + left, yy},
                                 afterhours::vec2{rc.x + left + width, yy}, 1.0f, grid);
        const std::string v = hanabi::chart::tick_label(lay.tick_value(f));
        const float w = theme::text_px(v, tickPx);
        afterhours::draw_text(v.c_str(), rc.x + left - 4.0f - w, yy - tickPx * 0.5f, tickPx, muted);
    }
    // Measured, so a long first or last label stays inside the plot and a
    // narrow pane drops labels rather than overlapping them.
    std::vector<hanabi::chart::AxisCandidate> cands;
    std::vector<std::string> texts(lay.labels.size());
    for (const std::size_t i : lay.axis_label_indices()) {
        texts[i] = hanabi::chart::display_label(lay.labels[i], 12);
        cands.push_back({i, X(lay.labels[i]), theme::text_px(texts[i], tickPx)});
    }
    for (const auto& spot : hanabi::chart::place_axis_labels(cands, rc.x, rc.x + rc.width, 4.0 * scale)) {
        const float w = theme::text_px(texts[spot.index], tickPx);
        afterhours::draw_text(texts[spot.index].c_str(), static_cast<float>(spot.x) - w * 0.5f,
                              rc.y + top + height + 4.0f * scale, tickPx, muted);
    }
    const float band = width / static_cast<float>(std::max<std::size_t>(1, lay.labels.size()));
    const float barW = band * 0.8f / static_cast<float>(std::max<std::size_t>(1, spec.series.size()));
    for (std::size_t si = 0; si < spec.series.size(); ++si) {
        const hanabi::chart::Series& s = spec.series[si];
        const theme::Color ink = chart_ink(si);
        if (spec.mark == hanabi::chart::Mark::Bar) {
            const std::string num = std::to_string(si + 1);
            const float numW = theme::text_px(num, tickPx);
            for (const auto& p : s.points) {
                const float base = Y(0.0), pos = Y(p.value);
                const float x0 = X(p.label) - band * 0.4f + static_cast<float>(si) * barW;
                afterhours::draw_rectangle(
                    RectangleType{x0, std::min(base, pos), barW, std::fabs(base - pos)}, ink);
                if (barW >= 8.0f * scale)
                    afterhours::draw_text(num.c_str(), x0 + barW * 0.5f - numW * 0.5f,
                                          p.value >= 0.0 ? pos - 2.0f - tickPx : pos + 2.0f, tickPx,
                                          muted);
            }
        } else {
            std::vector<afterhours::vec2> pts;
            pts.reserve(s.points.size());
            for (const auto& p : s.points) pts.push_back(afterhours::vec2{X(p.label), Y(p.value)});
            if (si == 0) {
                for (std::size_t k = 1; k < pts.size(); ++k)
                    afterhours::draw_line_ex(pts[k - 1], pts[k], 2.0f, ink);
            } else {
                draw_dashed(pts, static_cast<float>(si + 2) * 2.0f, 3.0f, 2.0f, ink);
            }
            const float r = 2.5f * scale;
            for (const auto& pt : pts) {
                if (si % 2 == 0)
                    afterhours::draw_circle_v(pt, r, ink);
                else
                    afterhours::draw_rectangle(RectangleType{pt.x - r, pt.y - r, 2.0f * r, 2.0f * r}, ink);
            }
        }
    }
}

void MainPaneSystem::render_chart_block(UIContext<InputAction>& ctx, Entity& parent, int id,
                        const std::shared_ptr<const ChartEntry>& entry,
                        const std::string& lang, const std::string& source,
                        float textW) {
    const hanabi::chart::Spec& spec = *entry->parse.spec;
    const float innerW = std::max(40.0f, textW - 2.0f * kChartPadX);
    const float blockH = chart_block_h(spec);
    auto block = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(blockH - kCodeVMarginTop - kCodeVMarginBot)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top = pixels(kCodeVMarginTop), .bottom = pixels(kCodeVMarginBot)})
            .with_custom_background(theme::code_bg())
            .with_corner_radius(8.0f)
            .with_debug_name("chart_block"));
    // The fence's own header: its language, and Copy for the JSON.
    auto bar = div(ctx, mk(block.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kCodeBarH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.right = pixels(10), .left = pixels(12)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("chart_block_bar"));
    const float copyW = 54.0f;
    div(ctx, mk(bar.ent(), 1),
        ComponentConfig{}
            .with_label(lang)
            .with_size(ComponentSize{pixels(std::max(0.0f, textW - 22.0f - copyW)), pixels(14)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_faint())
            .with_font_size(caption_px(10.0f))
            .with_letter_spacing(0.8f)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("chart_block_lang"));
    const std::string ckey = "chart:" + std::to_string(id);
    const bool copied = recently_copied(ckey);
    auto copy = button(ctx, mk(bar.ent(), 2),
        ComponentConfig{}
            .with_label(copied ? "Copied" : "Copy")
            .with_size(ComponentSize{pixels(copyW), pixels(20)})
            .with_custom_background(theme::panel_bg_2())
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
            .with_custom_text_color(copied ? theme::status_active() : theme::text_secondary())
            .with_font_size(caption_px(10.0f))
            .with_alignment(TextAlignment::Center)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_roundness(0.35f)
            .with_debug_name("chart_block_copy"));
    hanabi::a11y::set_name(copy.ent(), "Copy the chart's JSON");
    if (copy) {
        hanabi::clipboard::set_text(source);
        hanabi::test_hooks::record_clipboard_text(source);
        record_copied(ckey);
    }
    auto body = div(ctx, mk(block.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.top = pixels(kChartPadTop), .right = pixels(kChartPadX),
                                  .bottom = pixels(kChartPadBot), .left = pixels(kChartPadX)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("chart_block_body"));
    int key = 1;
    if (spec.title)
        div(ctx, mk(body.ent(), key++),
            ComponentConfig{}
                .with_label(hanabi::chart::display_label(*spec.title))
                .with_size(ComponentSize{pixels(innerW), pixels(chart_title_h())})
                .with_margin(Margin{.bottom = pixels(kChartGap)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(caption_px(12.0f))
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("chart_title"));
    const float scale = chart_scale();
    // Nominal 9 as points, captured before this bubble's scope closes.
    const float tickPx = caption_px(9.0f);
    std::shared_ptr<const ChartEntry> held = entry;
    auto plot = div(ctx, mk(body.ent(), key++),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(innerW), pixels(chart_plot_h())})
            .with_margin(Margin{.bottom = pixels(kChartGap)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg([held, scale, tickPx](RectangleType rc) { draw_chart_plot(*held, rc, scale, tickPx); })
            .with_debug_name("chart_plot"));
    hanabi::a11y::set_name(plot.ent(), entry->summary);
    if (spec.xLabel || spec.yLabel) {
        auto axis = div(ctx, mk(body.ent(), key++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(innerW), pixels(chart_text_h())})
                .with_margin(Margin{.bottom = pixels(kChartGap)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("chart_axes"));
        const float half = std::floor(innerW * 0.5f);
        div(ctx, mk(axis.ent(), 1),
            ComponentConfig{}
                .with_label(spec.yLabel ? hanabi::chart::display_label(*spec.yLabel) : " ")
                .with_size(ComponentSize{pixels(half), pixels(chart_text_h())})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(caption_px(10.0f))
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("chart_y_label"));
        div(ctx, mk(axis.ent(), 2),
            ComponentConfig{}
                .with_label(spec.xLabel ? hanabi::chart::display_label(*spec.xLabel) : " ")
                .with_size(ComponentSize{pixels(innerW - half), pixels(chart_text_h())})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(caption_px(10.0f))
                .with_alignment(TextAlignment::Right)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("chart_x_label"));
    }
    const auto items = chart_legend(spec, innerW);
    auto row = div(ctx, mk(body.ent(), 100),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(innerW), pixels(chart_text_h())})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("chart_legend"));
    int k = 1;
    for (std::size_t ii = 0; ii < items.size(); ++ii) {
        const LegendItem& it = items[ii];
        div(ctx, mk(row.ent(), k++),
            ComponentConfig{}
                .with_label(it.num)
                .with_size(ComponentSize{pixels(it.numW), pixels(chart_text_h())})
                .with_margin(Margin{.left = pixels(ii == 0 ? 0.0f : kChartLegendGap),
                                    .right = pixels(kChartLegendNumGap)})
                .with_transparent_bg()
                .with_custom_text_color(chart_ink(it.series))
                .with_font_size(caption_px(10.0f))
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("chart_legend_num"));
        div(ctx, mk(row.ent(), k++),
            ComponentConfig{}
                .with_label(it.name)
                .with_size(ComponentSize{pixels(it.nameW), pixels(chart_text_h())})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(caption_px(10.0f))
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("chart_legend_name"));
    }
}

void MainPaneSystem::render_diff_rows(UIContext<InputAction>& ctx, Entity& body,
                                      const DiffDraw& diff, float innerW,
                                      bool streamCaret) {
    using Kind = hanabi::unified_diff::Kind;
    const bool blueOrange = diff_blue_orange();
    const auto ink = [&](Kind kind) {
        return kind == Kind::Added    ? theme::diff_added(blueOrange)
               : kind == Kind::Removed ? theme::diff_removed(blueOrange)
               : kind == Kind::Hunk    ? theme::accent()
               : kind == Kind::Context ? theme::text_primary()
                                       : theme::text_secondary();
    };
    // The band behind a changed cell, pre-composited over the code ground
    // the way a tool row's diff already does it. Ink alone made a wall of
    // reformatting and three real changes look like the same thing.
    const auto band = [&](const hanabi::diff_view::Cell& cell) {
        if (!cell.present)
            return theme::over_opacity(theme::text_secondary(), theme::code_bg(), 0.05);
        if (cell.kind == Kind::Added || cell.kind == Kind::Removed) {
            const theme::Color c = ink(cell.kind);
            return theme::over(theme::Color{c.r, c.g, c.b, 34}, theme::code_bg());
        }
        if (cell.kind == Kind::Hunk)
            return theme::over_opacity(theme::accent(), theme::code_bg(), 0.08);
        return theme::code_bg();
    };
    const auto cell_div = [&](Entity& parent, int id,
                              const hanabi::diff_view::Cell& cell, float w,
                              float gutter, const std::string& dbg) {
        auto box = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(code_line_pitch())})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(band(cell))
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_cell"));
        if (!cell.present) return &box.ent();
        int k = 1;
        if (gutter > 0.0f)
            div(ctx, mk(box.ent(), k++),
                ComponentConfig{}
                    .with_label(cell.number ? std::to_string(cell.number) : " ")
                    .with_size(ComponentSize{pixels(gutter - 10.0f),
                                             pixels(code_line_pitch())})
                    .with_margin(Margin{.right = pixels(10.0f)})
                    .with_line_height(pixels(code_line_pitch()))
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_text_inset(0.0f, 0.0f)
                    .with_font("mono", code_font_px())
                    .with_alignment(TextAlignment::Right)
                    .with_roundness(0.0f)
                    .with_debug_name(dbg + "_number"));
        const std::string shown = cell.text.empty() ? " " : cell.text;
        const auto ep = mk(box.ent(), k);
        Entity& lineEnt = ep.first.get();
        auto& ld = lineEnt.addComponentIfMissing<ecs::LineDrawState>();
        ld.text = shown;
        ld.query.clear();
        ld.findOffsets.clear();
        ld.links.clear();
        ld.id = lineEnt.id;
        ecs::LineDrawState* ldp = &ld;
        auto lineEl = div(ctx, ep,
            ComponentConfig{}
                .with_label(shown)
                .with_size(ComponentSize{pixels(std::max(1.0f, w - gutter)),
                                         pixels(code_line_pitch())})
                .with_line_height(pixels(code_line_pitch()))
                .with_transparent_bg()
                .with_custom_text_color(ink(cell.kind))
                .with_text_inset(0.0f, 0.0f)
                .with_font("mono", code_font_px())
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_on_draw_bg([ldp](RectangleType r) {
                    hanabi::text_select::draw(ldp->id, r, ldp->text, code_font_px(),
                                              {}, {}, code_line_pitch(), "mono");
                })
                .with_debug_name(dbg));
        selectable_text(ctx, lineEl.ent(), shown, code_font_px(), {}, {},
                        code_line_pitch(), "mono");
        return &box.ent();
    };
    // A reply that ends on this card keeps its streaming caret, at the end
    // of the last cell that has code in it.
    const auto caret = [&](Entity* box, const hanabi::diff_view::Cell& cell,
                           float gutter) {
        if (streamCaret && box)
            render_stream_caret(ctx, *box,
                                gutter + theme::text_px_mono(cell.text, code_font_px()) + 2.0f,
                                1.0f, std::max(10.0f, code_line_pitch() - 2.0f));
    };
    const float sideW = std::floor((innerW - 1.0f) / 2.0f);
    for (std::size_t i = 0; i < diff.rows.size(); ++i) {
        const auto& row = diff.rows[i];
        const std::string n = std::to_string(i);
        if (row.full) {
            const char* dbg = !diff.split && row.left.kind == Kind::Added    ? "diff_line_added"
                              : !diff.split && row.left.kind == Kind::Removed ? "diff_line_removed"
                              : row.left.kind == Kind::Hunk ? "diff_line_hunk"
                                                            : "diff_line";
            Entity* box = cell_div(body, 1 + static_cast<int>(i), row.left, innerW, 0.0f,
                                   diff.split ? "diff_split_full_" + n : dbg);
            if (i + 1 == diff.rows.size()) caret(box, row.left, 0.0f);
            continue;
        }
        auto line = div(ctx, mk(body, 1 + static_cast<int>(i)),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(innerW), pixels(code_line_pitch())})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("diff_split_row_" + n));
        cell_div(line.ent(), 1, row.left, sideW, diff.gutter_w, "diff_split_left_" + n);
        div(ctx, mk(line.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(1.0f), pixels(code_line_pitch())})
                .with_custom_background(theme::border())
                .with_roundness(0.0f)
                .with_debug_name("diff_split_divider"));
        Entity* box = cell_div(line.ent(), 3, row.right, innerW - sideW - 1.0f,
                               diff.gutter_w, "diff_split_right_" + n);
        if (i + 1 == diff.rows.size() && row.right.present)
            caret(box, row.right, diff.gutter_w);
    }
}

void MainPaneSystem::render_code_block(UIContext<InputAction>& ctx, Entity& parent, int id,
                       const std::string& lang,
                       const std::vector<std::string>& lines,
                       float blockW,
                       const std::vector<unsigned char>* starts,
                       const DiffDraw* diff,
                       bool streamCaret) {
    const int n = diff ? std::max(1, static_cast<int>(diff->rows.size()))
                       : lines.empty() ? 1 : static_cast<int>(lines.size());
    const bool diffCard = diff != nullptr;
    auto block = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{
                pixels(std::max(40.0f, (blockW > 0.0f ? blockW : 698.0f) - 10.0f)),
                pixels(code_block_h(n, !lang.empty()) - kCodeVMarginTop -
                       kCodeVMarginBot)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top = pixels(kCodeVMarginTop), .left = pixels(5),
                                .bottom = pixels(kCodeVMarginBot)})
            // One rounded surface at radius 8, no border. An older
            // capture showed a chip per line and this drew that for a
            // long time; the reference's own film of the message
            // fixture is a single full-width block, header inside it.
            .with_custom_background(theme::code_bg())
            .with_corner_radius(8.0f)
            .with_debug_name(diffCard ? "diff_card" : "code_block"));
    // Every block gets this bar, labelled or not. A bare fence isn't
    // captioned "CODE" -- the reader can see it's code -- but its copy
    // and wrap controls still need somewhere to stand, and Copy is
    // visible at rest rather than waiting for a hover the reader may
    // never try.
    Entity* barEnt = nullptr;
    {
        const float barContentW =
            (blockW > 0.0f ? blockW : 698.0f) - 10.0f - 20.0f;
        const float copyW = 54.0f;
        const float wrapW = (!diffCard && barContentW >= 300.0f) ? 92.0f : 0.0f;
        const float auditW =
            hanabi::test_hooks::syntax_audit() ? 160.0f : 0.0f;
        const float langW = std::clamp(
            barContentW - wrapW - (wrapW > 0.0f ? 4.0f : 0.0f) - copyW - auditW,
            0.0f, diffCard ? 460.0f : 120.0f);
    auto bar = div(ctx, mk(block.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kCodeBarH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top = pixels(6), .right = pixels(10),
                                  .bottom = pixels(2), .left = pixels(10)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("code_block_bar"));
    barEnt = &bar.ent();
    div(ctx, mk(bar.ent(), 1),
        ComponentConfig{}
            .with_label(lang.empty() ? " " : diffCard ? lang : fmtutil::to_lower(lang))
            .with_size(ComponentSize{pixels(langW), pixels(14)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(caption_px())
            .with_font_weight(theme::type::EMPHASIS)
            .with_text_inset(0.0f, 0.0f)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name(diffCard ? "diff_card_title" : "code_block_lang"));
    // Copy button (right of the lang label): copies the whole block to the
    // clipboard (mock's `.copy`). A spacer pushes it flush-right (no
    // flex-grow — gap #18 — so size the lang label fixed + a flexer).
    {
        // Compute the spacer width EXPLICITLY (afterhours has no flex-grow —
        // gap #18 — so a percent(1.0) spacer in a NoWrap row resolves to the
        // FULL parent width and overflows, flooding the log). Bar content
        // box = blockW - (left 12 + right 10) pad; minus the 120px lang
        // label and the copyW button = the spacer that pins Copy flush-right.
        float spacerW = barContentW - langW - wrapW -
                        (wrapW > 0.0f ? 4.0f : 0.0f) - copyW - auditW;
        if (spacerW < 0.0f) spacerW = 0.0f;
        div(ctx, mk(bar.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(spacerW), pixels(14)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("code_bar_spacer"));
        // Same in-place confirmation as a message's Copy: a press that
        // changes nothing on screen reads as a press that did nothing.
        //
        if (wrapW > 0.0f) {
            AppComponent* wapp = app_singleton();
            const bool wraps = !wapp || wapp->wrapCodeLines;
            auto toggle = button(ctx, mk(bar.ent(), 5),
                ComponentConfig{}
                    .with_label(wraps ? "Don't wrap lines" : "Wrap lines")
                    .with_size(ComponentSize{pixels(wrapW), pixels(28)})
                    .with_margin(Margin{.right = pixels(4)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::code_bg()))
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(caption_px())
                    .with_font_weight(theme::type::EMPHASIS)
                    .with_text_inset(0.0f, 0.0f)
                    .with_alignment(TextAlignment::Right)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_debug_name("code_block_wrap"));
            if (toggle && wapp) {
                wapp->wrapCodeLines = !wapp->wrapCodeLines;
                invalidate_body_geometry();
            }
        }
        const std::string ckey = "code:" + std::to_string(id);
        const bool ccopied = recently_copied(ckey);
        auto copy = button(ctx, mk(bar.ent(), 3),
            ComponentConfig{}
                .with_label(ccopied ? "Copied" : "Copy")
                .with_size(ComponentSize{pixels(copyW), pixels(24)})
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::code_bg()))
                .with_custom_text_color(ccopied ? theme::status_active()
                                                : theme::text_secondary())
                .with_font_size(caption_px())
                .with_alignment(TextAlignment::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.35f)
                .with_debug_name("code_block_copy"));
        hanabi::a11y::set_name(copy.ent(), "Copy this code block");
        if (copy) {
            std::string joined;
            // Wrapped rows rejoin without a newline: what is copied is
            // the code as written, not as wrapped.
            for (size_t k = 0; k < lines.size(); ++k) {
                joined += lines[k];
                const bool nextStarts =
                    starts == nullptr || k + 1 >= starts->size() || (*starts)[k + 1] != 0;
                if (k + 1 < lines.size() && nextStarts) joined += "\n";
            }
            hanabi::clipboard::set_text(joined);
            hanabi::test_hooks::record_clipboard_text(joined);
            record_copied(ckey);
        }
    }
    }  // the whole bar
    // Code body: mono rows, no wrap (pre-formatted).
    //
    // The right padding is kLabelInsetX, not a design number: the block's
    // own box overhangs the bubble's visual inner edge by exactly that,
    // because kBubbleCfgPadX gives back the inset afterhours takes off a
    // label's rect. Spending it here puts a full-width chip's right edge
    // on x1018, which is where the reference's is.
    auto body = div(ctx, mk(block.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.top = pixels(lang.empty() ? 8.0f : kCodePadVTop),
                                  .right = pixels(10),
                                  .bottom = pixels(kCodePadVBot),
                                  .left = pixels(shell_lang(lang) && !diffCard ? 25.0f : 10.0f)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("code_block_body"));
    int li = 0;
    // Colouring runs down the block, not per line: a block comment and a
    // Python docstring both carry across lines, so the scanner's state is
    // threaded through the loop and reset here, at the opening fence.
    const hanabi::syntax::Lang slang = hanabi::syntax::lang_from_tag(lang);
    hanabi::syntax::State sstate;
    SyntaxAudit audit;
    if (diff)
        render_diff_rows(ctx, body.ent(), *diff,
                         std::max(40.0f, (blockW > 0.0f ? blockW : 698.0f) - kCodeChrome),
                         streamCaret);
    else for (const auto& cl : lines) {
        const std::string shown = cl.empty() ? " " : cl;
        // 12px mono in the plain text colour, both the reference app's:
        // `SyntaxHighlighter.highlight` sets `monospacedSystemFont(ofSize:
        // (12.0 * scale))` and paints unmatched code in `palette.plain`,
        // which is #E6EDF3 on the dark theme — hanabi's text_primary is
        // (224,224,230), the same near-white. This used to be 11px in
        // text_secondary (142,142,154), a grey meant for captions: beside
        // the reference the block read as a footnote rather than as the
        // evidence the answer is quoting.
        //
        // Only the COLOUR of that pair is visible: 11 and 12 render
        // identically here, and so do 13 and 14 — the requested size
        // lands in buckets somewhere below this call, measured on this
        // very line and written up in docs/visual-parity/FRICTION_LOG.md
        // (Transcript fixture). The 12 is kept because it is the reference app's
        // number and the next person to widen this type needs to know
        // that 1px is not a step.
        // The chip's WIDTH is not "hug the words" -- that is only true of
        // the LAST line. In the reference the two lines of one fence carry
        // chips of x384..1018 and x374..435: the first runs to the
        // bubble's own inner edge and the second stops after "65". The
        // rule behind it is TextKit's, and it is visible in the fixture:
        // the fence's text is "error: ...\nexit 65", so line one is
        // terminated by a newline and line two is not, and a background
        // attribute drawn over a line fragment is stretched to the
        // container's trailing edge by that newline glyph. Every line but
        // the last is therefore full width.
        //
        // hanabi has no line fragments, so it states the rule directly.
        // This is worth 12,053 diff pixels on `main` -- a third of the
        // whole region -- because a chip that hugs a 53-character mono
        // line is 276px against the reference's 635 and gets the
        // difference wrong twenty-one rows deep.
        const bool lastLine = (li + 1 == static_cast<int>(lines.size()));
        (void)lastLine;
        const theme::Color lineInk = theme::text_primary();
        auto cfg =
            hanabi::ui::built_config(ComponentConfig{}
                .with_label(shown)
                .with_size(ComponentSize{
                    percent(1.0f),
                    pixels(code_line_pitch())})
                // The mono face's pixel height is taller than the
                // pitch, and a label drops a line that doesn't fit
                // its box rather than clipping it. Naming the line
                // height is what keeps the code on screen.
                .with_line_height(pixels(code_line_pitch()))
                .with_transparent_bg()
                .with_custom_text_color(lineInk)
                .with_text_inset(0.0f, 0.0f)
                .with_font("mono", code_font_px())
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("code_block_line"));
        // The spans re-say the whole line, plain parts included: the
        // renderer draws the runs INSTEAD of the label, so a gap between
        // two coloured runs would be a hole in the code.
        const std::vector<hanabi::syntax::Run> runs =
            (cl.empty() || liveBody_) ? std::vector<hanabi::syntax::Run>{}
                                                  : hanabi::syntax::scan(slang, cl, sstate);
        if (!runs.empty())
            cfg.with_styled_label(code_spans(shown, runs, &audit));
        // A code line is selectable like a prose line (iss-xxxx: the
        // reference quotes code into chat, and Hanabi's existing chip
        // can too once the line itself is selectable). The
        // drag-select machinery (text_select) keys off the element, and
        // the composer chip then quotes the run as a fenced block
        // (selection_quote). One rendered line only -- a wrapped row
        // selects its own fragment, the same single-element scope
        // text_select documents for prose.
        //
        // The band normally paints in on_draw_bg, behind the glyphs --
        // but this element's own fill is the opaque code chip, drawn
        // after on_draw_bg, and it would cover the band whole. So on
        // the line that owns the selection the chip is painted by the
        // bg callback itself (chip first, band over it, glyphs last)
        // and the element fill goes transparent for that frame.
        const auto ep = mk(body.ent(), 1 + li);
        Entity& lineEnt = ep.first.get();
        auto& ld = lineEnt.addComponentIfMissing<ecs::LineDrawState>();
        ld.text = shown;
        ld.query.clear();
        ld.findOffsets.clear();
        ld.links.clear();
        ld.id = lineEnt.id;
        ecs::LineDrawState* ldp = &ld;
        const bool ownsSelection =
            hanabi::text_select::state().owner == lineEnt.id &&
            hanabi::text_select::state().has_range();
        if (ownsSelection) cfg.with_transparent_bg();
        const bool prompt = shell_lang(lang) &&
            (starts == nullptr || li >= static_cast<int>(starts->size()) || (*starts)[li] != 0) &&
            !cl.empty() && cl.find_first_not_of(" ") != std::string::npos &&
            cl[cl.find_first_not_of(" ")] != '#';
        cfg.with_on_draw_bg([ldp, ownsSelection, prompt](RectangleType r) {
            if (prompt) {
                const theme::Color ink = theme::syntax_plain();
                const float cy = r.y + r.height * 0.5f;
                afterhours::draw_line_ex({r.x - 13.0f, cy - 3.0f}, {r.x - 9.0f, cy}, 1.2f, ink);
                afterhours::draw_line_ex({r.x - 9.0f, cy}, {r.x - 13.0f, cy + 3.0f}, 1.2f, ink);
            }
            if (ownsSelection)
                afterhours::draw_rectangle_rounded(r, 0.0f, 6,
                                                   theme::code_bg());
            hanabi::text_select::draw(ldp->id, r, ldp->text,
                                      code_font_px(), {}, {}, code_line_pitch(), "mono");
        });
        auto lineEl = div(ctx, ep, cfg);
        selectable_text(ctx, lineEl.ent(), shown, code_font_px(), {}, {}, code_line_pitch(), "mono");
        if (streamCaret && lastLine)
            render_stream_caret(
                ctx, lineEl.ent(),
                std::min(std::max(0.0f, blockW - 33.0f),
                         theme::text_px_mono(cl, code_font_px()) + 2.0f),
                1.0f,
                std::max(10.0f, code_line_pitch() - 2.0f));
        ++li;
    }
    // Test-only (HANABI_SYNTAX_AUDIT=1): what was actually coloured, in the
    // lang bar, because a script can read a label and never a colour. An
    // unlabelled fence has no bar to put it in and no test asks for one.
    if (barEnt != nullptr && hanabi::test_hooks::syntax_audit())
        div(ctx, mk(*barEnt, 4),
            ComponentConfig{}
                .with_label(audit.summary())
                .with_size(ComponentSize{children(), pixels(14)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(caption_px())
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("code_block_audit_" +
                                 (lang.empty() ? "CODE" : lang)));
}

void MainPaneSystem::render_thinking_indicator(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent* app,
                               const std::string& activity,
                               float topGap) {
    const ThinkingParts parts = thinking_parts(app, activity);
    auto row = div(ctx, mk(parent, 2),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f),
                                     pixels(body_text_h(1))})
            .with_margin(Margin{.top = pixels(topGap)})
            .with_padding(Padding{.left = pixels(kLabelInsetX)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("thinking_row"));

    // The dot grid, in a slot that's exactly its ink: 2pt dots on a
    // 4pt pitch stand 10pt across, so the grid's left edge is the
    // row's content origin and the label after it starts where prose
    // would. This was a breathing accent disc with a halo, which
    // said "live" in a vocabulary nothing else in the transcript
    // still speaks.
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(kDotInk), pixels(kDotInk)})
            .with_transparent_bg()
            .with_margin(Margin{
                .right = pixels(kDotLabelGap - kLabelInsetX)})
            .with_on_draw_fg([](RectangleType r) { draw_streaming_dot(r); })
            .with_debug_name("thinking_dot"));

    // Label — muted, reads as "working". (Kept as one label; afterhours has
    // no italic variant here — the muted color + the pulsing dot carry the
    // "in progress" feel.)
    div(ctx, mk(row.ent(), 2),
        ComponentConfig{}
            .with_label(parts.label)
            // kLinePitch, so the placeholder's text box is the box the
            // line it stands in for will have. The width is the one the
            // hug measured (thinking_parts), not a second answer.
            .with_size(ComponentSize{pixels(parts.labelW), pixels(line_pitch())})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::BODY)
            .with_alignment(TextAlignment::Left)
            .with_margin(Margin{.right = pixels(kThinkingTimerGap)})
            .with_roundness(0.0f)
            .with_debug_name("thinking_label"));

    // Elapsed timer — fainter, trailing.
    div(ctx, mk(row.ent(), 3),
        ComponentConfig{}
            .with_label(parts.timer)
            .with_size(ComponentSize{pixels(parts.timerW), pixels(line_pitch())})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_faint())
            .with_font("mono", theme::type::mono_points(12.0f))
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("thinking_timer"));
}

void MainPaneSystem::render_heading(UIContext<InputAction>& ctx, Entity& parent, int seg,
                    int level, std::string_view source, float blockH,
                    const std::string& findQuery, int messageIndex,
                    std::size_t findLine, float textW,
                    bool streamCaret) {
    div(ctx, mk(parent, 20000 + seg),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f),
                                     pixels(heading_gap_top(level))})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("md_heading_gap"));
    const InlineParse ip = md_heading_parse(source);
    const std::string& text = ip.visible;
    const float fontPx = heading_font(level);
    const float rowH = blockH - heading_gap_top(level);
    auto runs = resolved_runs(ip, fontPx, heading_points(level));
    for (auto& r : runs)
        if (r.weight == theme::type::REGULAR)
            r.weight = level <= 2 ? afterhours::colors::FontWeight::Bold
                                  : theme::type::EMPHASIS;
    const auto heading_cfg = [&](const std::string& words, float h) {
        return hanabi::ui::built_config(in_message_face(
            ComponentConfig{}
                .with_label(words)
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(fontPx)
                .with_font_weight(level <= 2
                                      ? afterhours::colors::FontWeight::Bold
                                      : theme::type::EMPHASIS)
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("md_h" + std::to_string(level)),
            fontPx));
    };
    const auto& styledHeadingLines =
        textW > 0.0f ? styled_lines(ip, runs, textW, fontPx)
                     : styled_lines(ip, runs, 100000.0f, fontPx);
    std::vector<std::string> headingLines;
    for (const auto l : styledHeadingLines)
        headingLines.push_back(text.substr(l.begin, l.end - l.begin));
    const bool tallHeading =
        line_host_block(headingLines.size()) || ip.needs_line_host();
    auto cfg = tallHeading
                   ? spaced_host_cfg(rowH, "md_heading_host")
                   : heading_cfg(text, rowH);
    const auto ep = mk(parent, 100 + seg);
    Entity& headingEnt = ep.first.get();
    auto& ld = headingEnt.addComponentIfMissing<ecs::LineDrawState>();
    ld.text = text;
    ld.query = findQuery;
        ld.findCached = messageIndex >= 0;
    if (const auto* hits = paint_offsets_for(messageIndex, findLine))
        ld.findOffsets = *hits;
    else
        ld.findOffsets.clear();
    ld.id = headingEnt.id;
    ld.runs.assign(runs.begin(), runs.end());
    ld.line_h = heading_line_h(level);
    ld.font_px = fontPx;
    ld.lead = tallHeading
                  ? hanabi::find_highlight::Leading{heading_line_h(level), 0.0f, 0.0f}
                  : hanabi::find_highlight::Leading{};
    ecs::LineDrawState* ldp = &ld;
    cfg.with_on_draw_bg([ldp](RectangleType r) {
        hanabi::text_select::draw(ldp->id, r, ldp->text, ldp->font_px,
                                  ldp->lead, ldp->runs, ldp->line_h);
        if (!ldp->query.empty())
            hanabi::find_highlight::draw(
                r, ldp->text, ldp->query, ldp->font_px,
                ldp->findCached ? &ldp->findOffsets : nullptr, ldp->lead,
                ldp->runs, ldp->line_h);
    });
    auto el = div(ctx, ep, cfg);
    if (tallHeading && ip.needs_line_host()) {
        for (std::size_t li = 0; li < styledHeadingLines.size(); ++li) {
            auto lineRow = div(
                ctx, mk(el.ent(), static_cast<afterhours::EntityID>(li)),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(heading_line_h(level))})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_padding(Padding{.left = pixels(prose_inset_x())})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("md_h" + std::to_string(level)));
            const auto pieces =
                hanabi::run_text::slice(runs, styledHeadingLines[li]);
            for (std::size_t k = 0; k < pieces.size(); ++k) {
                const auto& r = pieces[k];
                if (r.text.empty()) continue;
                div(ctx, mk(lineRow.ent(), static_cast<afterhours::EntityID>(k)),
                    ComponentConfig{}
                        .with_label(r.text)
                        .with_size(ComponentSize{
                            pixels(std::max(0.0f, hanabi::run_text::advance_of(
                                                      r, 0, r.text.size(), fontPx))),
                            pixels(heading_line_h(level))})
                        .with_line_height(pixels(heading_line_h(level)))
                        .with_text_inset(0.0f, 0.0f)
                        .with_transparent_bg()
                        .with_custom_text_color(r.color)
                        .with_font(r.face, r.px)
                        .with_font_weight(r.weight)
                        .with_text_overflow(TextOverflow::Clip)
                        .with_alignment(TextAlignment::Left)
                        .with_roundness(0.0f)
                        .with_debug_name(r.face == hanabi::run_text::kCodeFace
                                             ? "inline_code"
                                             : "md_heading_run"));
            }
        }
    } else if (tallHeading) {
        render_plain_lines(ctx, el.ent(), headingLines,
                           [&](const std::string& ln) {
                               return heading_cfg(ln, heading_line_h(level));
                           });
    }
    selectable_text(ctx, el.ent(), text, fontPx, ld.lead, runs,
                    heading_line_h(level));
    if (streamCaret && textW > 0.0f) {
        const auto lines = wrapped_lines(text, textW, fontPx);
        const float lineH = heading_line_h(level);
        const float advance =
            lines.empty() ? 0.0f : line_advance(lines.back(), fontPx);
        render_stream_caret(
            ctx, el.ent(),
            std::min(textW - 3.0f,
                     hanabi::find_highlight::kTextMarginX + advance + 2.0f),
            static_cast<float>(lines.empty() ? 0 : lines.size() - 1) * lineH +
                2.0f,
            std::max(12.0f, lineH - 4.0f));
    }
}

void MainPaneSystem::render_md_image(UIContext<InputAction>& ctx, Entity& parent, int id,
                     const hanabi::md_image::Image& im, float textW, float blockH) {
    const auto t = md_image_target(im);
    if (t.kind == hanabi::md_image::Kind::Local && hanabi::inline_image::available(t.where)) {
        const std::string path = t.where;
        const float imgH = blockH - 12.0f;
        auto img = div(ctx, mk(parent, id),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(textW), pixels(imgH)})
                .with_margin(Margin{.top = pixels(6), .bottom = pixels(6)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Release)
                .with_on_draw_fg([path, textW, imgH](RectangleType r) {
                    hanabi::inline_image::draw(path, r.x, r.y, textW, imgH);
                })
                .with_debug_name("md_image"));
        // A click opens the picture in the app's own viewer, full size,
        // not the browser (the reference's D123456789, iss-xxxx) -- the
        // same viewer an artifact picture opens in.
        img.ent().addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
        {
            // A picture fetched into the cache keeps the name the message
            // gave it; one already on this Mac keeps its own, and Finder
            // can reveal it because it really lives there.
            const bool fetched = im.source.rfind("/api/", 0) == 0 ||
                                 im.source.rfind("http", 0) == 0;
            hanabi::media_exit::Target media;
            media.image = true;
            media.name = fetched ? hanabi::md_image::name(im)
                                 : std::filesystem::path(path).filename().string();
            media.media_type = api::attachments::media_type_for_path(path);
            media.bytes_path = path;
            media.reveal_path = fetched ? "" : path;
            if (im.source.rfind("/api/", 0) == 0) media.web_path = im.source;
            media.open = hanabi::media_exit::Open::Viewer;
            offer_media_exits(ctx, img.ent(), media);
        }
        if (img.ent().get<afterhours::ui::HasClickListener>().down) {
            if (AppComponent* app = app_singleton()) {
                if (app->viewerImagePath.empty()) {
                    app->viewerFocusBefore = hanabi::native_menu::viewer_focus_before(
                        static_cast<long long>(ctx.focus_id), static_cast<long long>(img.ent().id),
                        app->focusBeforeLastPress);
                    app->viewerOpenerEntity = static_cast<long long>(img.ent().id);
                }
                app->viewerImagePath = path;
                app->viewerImageName = hanabi::md_image::name(im);
                app->viewerPreviewKind = "document";
                app->viewerPreviewBytes = 0;
                app->viewerArtifact = api::ArtifactRef{};
                app->viewerSessionId.clear();
                app->viewerWebUrl.clear();
                app->viewerTruncated = false;
                app->viewerFindOpen = false;
            }
        }
        return;
    }
    const std::string label = hanabi::md_image::chip_label(im, t.kind, t.where, md_web_base());
    const float chipW = std::min(textW, theme::text_px(label, caption_px(12.0f)) + 28.0f);
    // A fresh config per call: div MOVES the one it is handed.
    const auto chip = [&]() {
        return hanabi::ui::built_config(ComponentConfig{}
            .with_label(label)
            .with_size(ComponentSize{pixels(chipW), pixels(kMdImageChipH)})
            .with_margin(Margin{.top = pixels(4), .bottom = pixels(4)})
            .with_custom_background(theme::panel_bg_2())
            .with_border(theme::border(), pixels(1.0f))
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.25f)
            .with_debug_name("md_image_chip"));
    };
    if (t.kind == hanabi::md_image::Kind::None) {
        div(ctx, mk(parent, id), chip());
        return;
    }
    auto chipRow = button(ctx, mk(parent, id),
                          chip().with_cursor(afterhours::ui::CursorType::Pointer)
                              .with_click_activation(ClickActivationMode::Press));
    {
        // A picture Hanabi won't fetch just because markdown named it can
        // still be downloaded when the reader asks by name. A code
        // browser's address names a page about the file, so that chip
        // offers the page and its address, not a download of the page.
        hanabi::media_exit::Target media;
        media.image = true;
        const std::string named = hanabi::media_exit::url_file_name(t.where);
        media.name = named.find('.') != std::string::npos
                         ? named
                         : hanabi::md_image::name(im);
        media.media_type = api::attachments::media_type_for_path(named);
        media.url = t.where;
        if (im.source.rfind("/api/", 0) == 0) media.web_path = im.source;
        media.open = hanabi::media_exit::Open::Url;
        media.can_download = t.kind != hanabi::md_image::Kind::Repo;
        offer_media_exits(ctx, chipRow.ent(), media);
    }
    if (chipRow) {
        hanabi::links::open(t.where);
        if (AppComponent* app = app_singleton())
            app->raise_toast("Opened " + hanabi::md_image::name(im), "", AppComponent::ToastUndo::None);
    }
}

void MainPaneSystem::render_rich_body(UIContext<InputAction>& ctx, Entity& parent,
                      const std::string& shownIn, float textW,
                      float winTop, float winBot,
                      float bodyStartY,
                      const std::string& findQuery,
                      int messageIndex) {
    std::string gapped;
    const std::string& shown = hanabi::md::list_gapped(shownIn, gapped);
    // The find text arrives from the caller, which is the only level that
    // knows WHICH message this body belongs to — and therefore whether an
    // operator has excluded it from the search.
    const bool cull = winBot > winTop;
    size_t start = 0;
    int seg = 0;
    std::size_t findLine = 0;
    float y = bodyStartY;         // running content-y of this segment's top
    float pending = 0.0f;         // accumulated off-window height to flush
    auto flush = [&](int tag) {
        if (pending <= 0.0f) return;
        div(ctx, mk(parent, 100 + tag),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(pending)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("asst_body_spacer"));
        pending = 0.0f;
    };
    const float probeStartY = bodyStartY;
    // Whether a segment ends the reply: the caret belongs to that one,
    // laid out, rather than to the source text.
    const auto ends_reply = [&](std::size_t from) {
        return liveBody_ && (from >= shown.size() ||
                             shown.find_first_not_of(" \t\n", from) ==
                                 std::string::npos);
    };
    bool prevProse = false;
    Seg prevSeg = Seg::None;
    int tableSeg = 0;
    while (start <= shown.size()) {
        size_t nl = shown.find('\n', start);
        size_t end = (nl == std::string::npos) ? shown.size() : nl;
        const std::string_view line = std::string_view(shown).substr(start, end - start);
        // Mirrors rich_body_h: the room between two lines of a paragraph.
        const bool afterProse = prevProse;
        prevProse = false;

        // ---- Markdown table: ONE atomic segment (grid render) ----------
        if (is_table_start(shown, start)) {
            std::vector<std::vector<std::string>> rows;
            std::vector<hanabi::md_table::Align> aligns;
            size_t p = scan_table(shown, start, &rows, &aligns);
            const std::string tkey = table_key(rows, tableSeg++);
            const bool expanded = app_singleton() != nullptr &&
                                  app_singleton()->expandedTables.count(tkey) != 0;
            const float blockH = table_h(rows, textW, expanded, tkey, liveBody_);
            const float segTop = y;
            const float segBot = y + blockH;
            y = segBot;
            const bool visible =
                !cull || (segBot >= winTop && segTop <= winBot);
            if (!visible) {
                pending += blockH;
            } else {
                flush(9000 + seg);
                {
                    const hanabi::prof::Scope _t("render.block.table");
                    render_table(ctx, parent, 100 + seg, rows, textW, aligns, tkey, expanded, ends_reply(p));
                }
            }
            prevSeg = Seg::Table;
            ++seg;
            start = p;
            continue;
        }

        // ---- Display math: ONE atomic segment (centred block) ---------
        if (!is_code_fence(line)) {
            if (const auto math = display_math_at(shown, start)) {
                bool typeset = false;
                const std::vector<std::string> drawn = display_math_drawn(math->source, &typeset);
                const float blockH = display_math_h(static_cast<int>(drawn.size()));
                const float segTop = y;
                const float segBot = y + blockH;
                y = segBot;
                const bool visible = !cull || (segBot >= winTop && segTop <= winBot);
                if (!visible) {
                    pending += blockH;
                } else {
                    flush(9000 + seg);
                    render_display_math(ctx, parent, seg, drawn, typeset, findQuery,
                                        messageIndex, findLine);
                }
                findLine += drawn.size();
                prevSeg = Seg::Other;
                ++seg;
                start = math->after;
                continue;
            }
        }

        // ---- Fenced code block: ONE atomic segment (container) ----------
        if (is_code_fence(line)) {
            const std::string lang = fence_lang(line);
            // ```chart: drawn as a chart when it is closed and parses
            // (iss-xxxx); otherwise its source, under the reason.
            std::string chartReason;
            if (hanabi::chart::is_chart_lang(lang)) {
                std::string src;
                std::size_t after = 0;
                const std::size_t from = (nl == std::string::npos) ? shown.size() : nl + 1;
                if (chart_fence_body(shown, from, src, after)) {
                    const auto ce = chart_entry(src);
                    if (ce->parse.ok()) {
                        const float blockH = chart_block_h(*ce->parse.spec);
                        const float segTop = y;
                        const float segBot = y + blockH;
                        y = segBot;
                        const bool visible = !cull || (segBot >= winTop && segTop <= winBot);
                        if (!visible) {
                            pending += blockH;
                        } else {
                            flush(9000 + seg);
                            render_chart_block(ctx, parent, 100 + seg, ce, lang, src, textW);
                        }
                        prevSeg = Seg::Code;
                        ++seg;
                        start = after;
                        continue;
                    }
                    chartReason = ce->parse.failure;
                }
            }
            std::vector<std::string> codeLines;
            std::vector<unsigned char> codeStarts;  // 1 = a source line starts here
            size_t p = (nl == std::string::npos) ? shown.size() : nl + 1;
            // The same card the measure priced. Copy keeps the patch as
            // written, whatever the layout hid or paired.
            std::size_t cardAfter = 0;
            const auto card = diff_card_draw(lang, shown, p, textW, &cardAfter);
            if (card) {
                p = cardAfter;
            } else {
                while (p <= shown.size()) {
                    size_t n2 = shown.find('\n', p);
                    size_t e2 = (n2 == std::string::npos) ? shown.size() : n2;
                    std::string cl = shown.substr(p, e2 - p);
                    if (is_code_fence(cl)) {  // closing fence
                        p = (n2 == std::string::npos) ? shown.size() : n2 + 1;
                        break;
                    }
                    // Tabs -> 2 spaces for stable columns (pre-formatted).
                    for (size_t t = cl.find('\t'); t != std::string::npos;
                         t = cl.find('\t', t))
                        cl.replace(t, 1, "  ");
                    // A long line wraps between tokens (code_wrap.h); the
                    // copy button still copies the source lines.
                    const auto pieces = (app_singleton() && !app_singleton()->wrapCodeLines)
                                            ? std::vector<std::string>{cl}
                                            : hanabi::code_wrap::wrap(cl, code_cols(textW, shell_lang(lang)));
                    for (std::size_t k = 0; k < pieces.size(); ++k) {
                        codeLines.push_back(pieces[k]);
                        codeStarts.push_back(k == 0 ? 1 : 0);
                    }
                    if (n2 == std::string::npos) { p = shown.size() + 1; break; }
                    p = n2 + 1;
                }
            }
            const float reasonH =
                chartReason.empty() ? 0.0f : chart_reason_h(chartReason, textW);
            const float blockH = reasonH + code_block_h(
                static_cast<int>(card ? card->rows.size() : codeLines.size()),
                card != nullptr || !lang.empty());
            const float segTop = y;
            const float segBot = y + blockH;
            y = segBot;
            const bool visible =
                !cull || (segBot >= winTop && segTop <= winBot);
            if (!visible) {
                pending += blockH;
            } else {
                flush(9000 + seg);
                if (!chartReason.empty())
                    render_chart_reason(ctx, parent, 30000 + seg, chartReason, textW);
                if (card)
                    render_code_block(ctx, parent, 100 + seg, card->title, card->source,
                                      textW, nullptr, card.get(), ends_reply(p));
                else
                    render_code_block(ctx, parent, 100 + seg, lang, codeLines,
                                      textW, &codeStarts, nullptr,
                                      ends_reply(p));
            }
            prevSeg = Seg::Code;
            ++seg;
            start = p;
            continue;
        }

        // ---- Markdown image: ONE atomic segment --------------------------
        if (const auto im = hanabi::md_image::parse_line(line)) {
            const float blockH = md_image_h(*im, textW);
            const float segTop = y;
            const float segBot = y + blockH;
            y = segBot;
            const bool visible = !cull || (segBot >= winTop && segTop <= winBot);
            if (!visible) {
                pending += blockH;
            } else {
                flush(9000 + seg);
                render_md_image(ctx, parent, 100 + seg, *im, textW, blockH);
            }
            prevSeg = Seg::Other;
            ++seg;
            if (nl == std::string::npos) break;
            start = nl + 1;
            continue;
        }
        // ---- Heading: ONE atomic segment (leading gap + text row) ------
        if (const int level = md_heading_level(line); level > 0) {
            const float blockH = heading_seg_h_for(line, textW);
            const float segTop = y;
            const float segBot = y + blockH;
            y = segBot;
            const bool visible =
                !cull || (segBot >= winTop && segTop <= winBot);
            if (!visible) {
                pending += blockH;
            } else {
                flush(9000 + seg);
                render_heading(ctx, parent, seg, level,
                               line, blockH, findQuery,
                               messageIndex, findLine, textW,
                               ends_reply(nl == std::string::npos
                                              ? shown.size()
                                              : nl + 1));
            }
            prevSeg = Seg::Heading;
            ++seg;
            ++findLine;
            if (nl == std::string::npos) break;
            start = nl + 1;
            continue;
        }

        float segH;
        bool blank = line.empty();
        int segLines = 1;
        // Parse inline markdown -> colored spans once; the VISIBLE text
        // drives wrap/height (identical to the measure path), the spans
        // drive the styled draw below.
        const hanabi::md::Block block = hanabi::md::classify_block(line);
        const bool rule = !blank && block.kind == hanabi::md::BlockKind::Rule;
        // A quote leans as a whole line, measured and drawn in the
        // same italic face for the rest of this segment.
        ItalicLine slanted(!blank &&
                           block.kind == hanabi::md::BlockKind::Quote);
        // A quote is muted behind its rule, not primary ink that
        // happens to lean.
        InlineParse ip = md_to_spans(
            block.text, block.kind == hanabi::md::BlockKind::Quote
                            ? theme::text_secondary()
                            : theme::text_primary());
        const std::size_t thisFindLine = findLine;
        if (!line.empty() && !rule) ++findLine;
        if (blank) {
            segH = block_gap(prevSeg, next_seg(shown, nl == std::string::npos ? shown.size() : nl + 1));
        } else if (rule) {
            segH = 1.0f;
            prevSeg = Seg::Rule;
        } else {
            segLines = count_styled_lines(ip, block_text_w(block, textW));
            segH = prose_h(segLines);
            const Seg mine = seg_of(shown, start, line);
            float above = prose_gap_before(afterProse && mine == Seg::Prose, line);
            if (mine == Seg::Bullet && prevSeg == Seg::Bullet) above += 2.0f;
            y += above;
            pending += above;
            prevProse = mine == Seg::Prose;
            prevSeg = mine;
        }
        const float segTop = y;
        const float segBot = y + segH;
        y = segBot;
        const bool visible =
            !cull || (segBot >= winTop && segTop <= winBot);
        if (!visible) {
            pending += segH;      // collapse off-window segment into spacer
        } else if (rule) {
            flush(9000 + seg);
            div(ctx, mk(parent, 100 + seg),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(std::max(0.0f, textW - 10.0f)), pixels(1)})
                    .with_margin(Margin{.left = pixels(5)})
                    .with_custom_background(theme::over_opacity(
                        theme::roles().stamp, theme::roles().bot, 0.30))
                    .with_roundness(0.0f)
                    .with_debug_name("md_rule"));
        } else if (blank) {
            flush(9000 + seg);
            div(ctx, mk(parent, 100 + seg),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(segH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("asst_gap"));
        } else {
            flush(9000 + seg);
            // Work-tracker ids in this line, coloured before the spans are
            // handed over. Detection reads the VISIBLE text, the same
            // string the measure pass wrapped, so a link can never change
            // where a line breaks.
            std::vector<hanabi::links::Link> lnks = links_in(ip.visible);
            // A thread reference drawn by its title (titled_refs) is a
            // link wherever its name sits in this line.
            for (const auto& [label, id] : richTitleLabels_)
                for (std::size_t at = ip.visible.find(label); at != std::string::npos;
                     at = ip.visible.find(label, at + label.size()))
                    lnks.push_back(hanabi::links::Link{
                        at, label.size(), std::string(hanabi::links::kThreadPrefix) + id});
            if (!richTitleLabels_.empty())
                std::sort(lnks.begin(), lnks.end(),
                          [](const auto& a, const auto& b) { return a.off < b.off; });
            add_inline_links(ip, lnks);
            colour_links(ip, lnks);
            // Line spacing over 100% on a paragraph that wraps: the
            // extra room goes BETWEEN its lines, which a label cannot
            // say (afterhours_gaps.md #606), so the paragraph becomes a
            // host -- selection, find, links -- over one label per line.
            // Code or emphasis takes the host too, however short the
            // paragraph: a label names one face, so the line host is
            // the only place an identifier can be mono.
            const bool spacedSeg =
                line_host_block(segLines) || ip.needs_line_host();
            const std::string face = side_face(false);
            const auto runs = resolved_runs(ip);
            auto cfg = spacedSeg
                    ? spaced_host_cfg(segH, "asst_line")
                    : hanabi::ui::built_config(ComponentConfig{}
                    .with_styled_label(ip.styled())
                    .with_size(ComponentSize{pixels(block_text_w(block, textW)), pixels(segH)})
                    .with_line_height(pixels(line_pitch()))
                .with_text_inset(prose_inset_x(), 0.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::BODY)
                    .with_text_overflow(TextOverflow::Wrap)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("asst_line"));
            if (spacedSeg)
                cfg.with_size(ComponentSize{pixels(block_text_w(block, textW)), pixels(segH)});
            if (!spacedSeg && !face.empty())
                cfg.with_font(face, theme::type::BODY);
            // Both bands go BEHIND the glyphs: on_draw_bg runs before the
            // widget's own fill, and this element's fill is transparent.
            // The element's id is not known until it exists, so the draw
            // captures it by reference through a small holder.
            // mk() hands back the entity BEFORE the widget is built, and
            // that entity is the same one every frame, so the draw state
            // lives on it and the callbacks capture one pointer to it
            // (ecs::LineDrawState). They used to capture the text, the
            // query and a shared_ptr for the id -- three heap objects,
            // cloned again by each of afterhours' three ComponentConfig
            // copies. Assigning into the component's existing strings
            // reuses their capacity, so a steady frame allocates none.
            // A list item or quote is a row: marker or rule first, then
            // the text in the width it was measured at, so wrapped lines
            // hang under the text and never under the marker.
            Entity* lineParent = &parent;
            const float indent = hanabi::md::block_indent(block);
            if (indent > 0.0f) {
                auto row = div(ctx, mk(parent, 60000 + seg),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(textW), pixels(segH)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_transparent_bg().with_roundness(0.0f)
                        .with_debug_name(block.kind == hanabi::md::BlockKind::Quote
                                             ? "md_quote" : "md_list_item"));
                lineParent = &row.ent();
                const auto kind = block.kind;
                const int level = block.level;
                auto mark = hanabi::ui::built_config(ComponentConfig{}
                    .with_size(ComponentSize{pixels(indent), pixels(segH)})
                    .with_transparent_bg().with_roundness(0.0f)
                    .with_debug_name("md_marker"));
                if (kind == hanabi::md::BlockKind::Ordered) {
                    in_message_face(mark.with_label(block.marker), theme::type::BODY)
                        .with_text_inset(prose_inset_x() + 14.0f * static_cast<float>(level), 0.0f)
                        .with_line_height(pixels(line_pitch()))
                        .with_custom_text_color(theme::text_primary())
                        .with_alignment(TextAlignment::Left);
                } else {
                    mark.with_on_draw_fg([kind, level](RectangleType r) {
                        if (kind == hanabi::md::BlockKind::Quote) {
                            afterhours::draw_rectangle(
                                {r.x + 5.0f, r.y, 2.0f, r.height},
                                theme::over_opacity(theme::roles().stamp,
                                                    theme::roles().bot, 0.55));
                        } else {
                            (void)level;
                            // Six points right of where it was, and a
                            // little larger: at two points across with
                            // no antialiasing a disc reads as a square,
                            // and it sat far enough from its words to
                            // look detached from them.
                            afterhours::draw_circle_v(
                                {r.x + r.width - 5.5f, r.y + line_pitch() * 0.5f + 1.0f},
                                2.0f, theme::text_secondary());
                        }
                    });
                }
                div(ctx, mk(row.ent(), 1), mark);
            }
            const auto ep = mk(*lineParent, (spacedSeg ? 40000 : 100) + seg);
            Entity& lineEnt = ep.first.get();
            hanabi::control::mark_text_surface(lineEnt);
            auto& ld = lineEnt.addComponentIfMissing<ecs::LineDrawState>();
            ld.text = ip.visible;
            ld.query = findQuery;
        ld.findCached = messageIndex >= 0;
            if (const auto* hits =
                    paint_offsets_for(messageIndex, thisFindLine))
                ld.findOffsets = *hits;
            else
                ld.findOffsets.clear();
            ld.links = lnks;
            ld.spans.assign(ip.spans.begin(), ip.spans.end());
            ld.runs.assign(runs.begin(), runs.end());
            ld.face = face;
            ld.line_h = line_pitch();
            ld.font_px = theme::type::BODY;
            ld.id = lineEnt.id;
            ld.lead = spacedSeg ? spaced_leading(0.0f)
                                : hanabi::find_highlight::Leading{};
            ecs::LineDrawState* ldp = &ld;
            cfg.with_on_draw_bg([ldp](RectangleType r) {
                hanabi::text_select::draw(ldp->id, r, ldp->text,
                                          ldp->font_px, ldp->lead,
                                          ldp->runs, ldp->line_h);
                if (!ldp->query.empty())
                    hanabi::find_highlight::draw(
                        r, ldp->text, ldp->query, ldp->font_px,
                        ldp->findCached ? &ldp->findOffsets : nullptr,
                        ldp->lead, ldp->runs, ldp->line_h);
            });
            // The underline goes OVER the glyphs' own row, so it is drawn
            // in the foreground pass; the colour alone would leave an id
            // looking like emphasis rather than a link.
            if (!lnks.empty())
                cfg.with_on_draw_fg([ldp](RectangleType r) {
                    hanabi::links::draw_underlines(
                        r, ldp->text, ldp->links, ldp->font_px,
                        ldp->lead, ldp->spans, ldp->face, ldp->line_h,
                        ldp->runs);
                });
            auto lineEl = div(ctx, ep, cfg);
            if (spacedSeg)
                render_spaced_lines(ctx, lineEl.ent(), ip.visible, &ip,
                                    block_text_w(block, textW),
                                    theme::text_primary(), face, 0.0f, runs);
            selectable_text(ctx, lineEl.ent(), ip.visible,
                            theme::type::BODY, ld.lead, runs, line_pitch());
            link_hotspot(ctx, lineEl.ent(), ip.visible, lnks,
                         theme::type::BODY, ld.lead, &ld);
            if (ends_reply(nl == std::string::npos ? shown.size()
                                                   : nl + 1)) {
                const float width = block_text_w(block, textW);
                const auto [lines, advance] =
                    styled_last_line(ip, width);
                const float pitch = line_pitch();
                // One label centres its packed lines in the box; a spaced
                // block starts at the top and keeps its gaps between them.
                const float top =
                    spacedSeg
                        ? static_cast<float>(lines - 1) *
                              (pitch + line_gap())
                        : std::max(0.0f,
                                   (segH - pitch * static_cast<float>(lines)) *
                                       0.5f) +
                              static_cast<float>(lines - 1) * pitch;
                render_stream_caret(
                    ctx, lineEl.ent(),
                    std::min(width - 3.0f,
                             hanabi::find_highlight::kTextMarginX +
                                 advance + 2.0f),
                    top + 1.0f, std::max(11.0f, pitch - 2.0f));
            }
        }
        ++seg;
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    flush(8888);
    // Guarded, because the ARGUMENTS are what cost: rich_body_h(shown,
    // textW) is a full second measure pass over the whole body -- an
    // md_to_spans and a wrap per line -- and C++ evaluates it whether or
    // not the probe is on. `compare` returning early was doing nothing
    // for the price of the work it was handed.
    if (hanabi::mprobe::on())
        hanabi::mprobe::compare("richbody", rich_body_h(shown, textW, liveBody_),
                                y - probeStartY);
}

}  // namespace ecs
