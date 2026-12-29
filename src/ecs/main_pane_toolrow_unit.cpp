// Tool rows, piles and run headers.
//
// Split out of main_pane_rows_unit.cpp for build speed: the methods here
// are unchanged, and a one-line edit now recompiles this unit rather
// than every method the class draws with. docs/perf/BUILD_SPEED.md has
// the measurements.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "main_pane_system.h"

namespace ecs {

void MainPaneSystem::tool_status_cluster(UIContext<InputAction>& ctx, Entity& parent,
                         const std::string& dur,
                         const std::string& status, float rowW,
                         bool openChip) {
    const float clusterW = tool_status_width(dur, status, openChip);
    if (clusterW <= 0.0f) return;
    // Absolute positions land inside the row's padding, so the row's
    // own 6 and 4 come off again here. Without that the metadata sat
    // flush with the row's right edge and the chip 4pt below centre,
    // in a real pane and in Multiplex alike, because both draw this
    // one cluster.
    auto cluster = div(ctx, mk(parent, 41),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(clusterW), pixels(kToolOpenChipH)})
            .with_absolute_position(rowW - 12.0f - clusterW,
                                    (kToolRowH - kToolOpenChipH) * 0.5f - 4.0f)
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::FlexEnd)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("tool_status_cluster"));
    if (!dur.empty())
        div(ctx, mk(cluster.ent(), 1),
            ComponentConfig{}
                .with_label(dur)
                .with_size(ComponentSize{pixels(std::min(240.0f, theme::text_px_mono(dur, theme::type::mono_points(10.0f)))), pixels(15)})
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font("mono", theme::type::mono_points(10.0f))
                .with_alignment(TextAlignment::Right)
                // The box is measured in this face, so this only
                // speaks past the 240pt cap: an ellipsis there,
                // rather than a word cut in half.
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("tool_dur"));
    if (!status.empty())
        div(ctx, mk(cluster.ent(), 2),
            ComponentConfig{}
                .with_label(status)
                .with_size(ComponentSize{pixels(theme::text_px_mono(status, theme::type::mono_points(10.0f))), pixels(15)})
                .with_margin(Margin{.left = pixels(dur.empty() ? 0.0f : 6.0f)})
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font("mono", theme::type::mono_points(10.0f))
                .with_alignment(TextAlignment::Right)
                .with_roundness(0.0f)
                .with_debug_name("tool_status"));
    if (!openChip) return;
    auto chip = div(ctx, mk(cluster.ent(), 3),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(kToolOpenChipW), pixels(kToolOpenChipH)})
            .with_margin(Margin{.left = pixels(dur.empty() && status.empty() ? 0.0f : 6.0f)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_custom_background(theme::over_opacity(theme::accent(), theme::canvas(), 0.22))
            .with_corner_radius(4.0f)
            .with_debug_name("tool_open_chip"));
    div(ctx, mk(chip.ent(), 1), ComponentConfig{}.with_label("Open")
        .with_size(ComponentSize{pixels(27), pixels(13)})
        .with_text_inset(0.0f, 0.0f).with_transparent_bg()
        .with_custom_text_color(theme::message_link())
        .with_font_size(caption_px()).with_font_weight(theme::type::EMPHASIS)
        .with_alignment(TextAlignment::Left).with_roundness(0.0f)
        .with_debug_name("tool_open_chip_label"));
    div(ctx, mk(chip.ent(), 2), ComponentConfig{}
        .with_size(ComponentSize{pixels(10), pixels(11)})
        .with_transparent_bg().with_roundness(0.0f)
        .with_on_draw_fg([](RectangleType r) {
            hanabi::attachment_chip::draw_icon(
                hanabi::attachment_chip::Kind::Text,
                r.x + r.width * 0.5f, r.y + r.height * 0.5f,
                theme::message_link());
        })
        .with_debug_name("tool_open_chip_icon"));
}

Entity& MainPaneSystem::tool_row(UIContext<InputAction>& ctx, Entity& parent, int idbase,
                 float rowW, bool expandable, bool open,
                 const std::string& command, int count,
                 const std::string& dur, const std::string& status,
                 bool showCount,
                 api::tool_kinds::Kind kind,
                 const api::Message* msg) {
    const bool narration = msg != nullptr && !narration_text(*msg).empty();
    const auto outcome = msg != nullptr
                             ? tool_outcome_of(*msg)
                             : hanabi::status_glyph::Outcome::Unknown;
    const bool live = outcome == hanabi::status_glyph::Outcome::Running;
    // A finished read can be opened; a failed edit has nothing to
    // open, and a command's output is already behind its chevron.
    const bool openChip = msg != nullptr && !narration &&
                          kind == api::tool_kinds::Kind::Read &&
                          outcome == hanabi::status_glyph::Outcome::Completed &&
                          !tool_command(*msg).empty();
    auto head = div(ctx, mk(parent, idbase),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(rowW), pixels(kToolRowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top = pixels(4), .right = pixels(6),
                                  .bottom = pixels(4), .left = pixels(6)})
            .with_custom_background(theme::row_card_fill())
            .with_custom_hover_bg(theme::hover_over(theme::transcript_row_card_on(theme::canvas())))
            .with_cursor(expandable ? afterhours::ui::CursorType::Pointer
                                    : afterhours::ui::CursorType::Default)
            .with_corner_radius(6.0f)
            .with_debug_name("tool_head"));
    div(ctx, mk(head.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(10), pixels(15)})
            .with_margin(Margin{.right=pixels(6)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg([expandable, open](RectangleType r) {
                if (expandable)
                    hanabi::glyph::chevron(r, !open, theme::text_faint(),
                                           3.2f);
            })
            .with_debug_name("tool_chev"));
    // The outcome, in the 11pt slot the reference reserves for it.
    // A running call hasn't got one yet, so the dot grid stands
    // there and the chevron stays where it was: the row still opens,
    // and hiding the one affordance that says so was the old shape's
    // real cost. Under Faces only success changes, to the small smile.
    div(ctx, mk(head.ent(), 6),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(11), pixels(15)})
            .with_transparent_bg()
            .with_margin(Margin{.right = pixels(6)})
            .with_on_draw_fg([outcome, narration, live](RectangleType r) {
                if (narration) return;
                if (live) { draw_streaming_dot(r); return; }
                using O = hanabi::status_glyph::Outcome;
                const theme::Color ink =
                    outcome == O::Failed ? theme::danger()
                    : outcome == O::Completed ? theme::status_review()
                                              : theme::text_faint();
                if (hanabi::status_mark::faces_on() &&
                    hanabi::status_glyph::faces_outcome(outcome)) {
                    hanabi::status_mark::draw_face(
                        hanabi::faces::Face::Smile,
                        r.x + r.width * 0.5f, r.y + r.height * 0.5f,
                        hanabi::status_mark::kFaceH, ink);
                    return;
                }
                hanabi::status_glyph::draw(
                    hanabi::status_glyph::for_outcome(outcome),
                    r.x + r.width * 0.5f, r.y + r.height * 0.5f, 10.0f,
                    ink, theme::transcript_row_card_on(theme::canvas()));
            })
            .with_debug_name(std::string("tool_outcome_") +
                             hanabi::status_glyph::name_of(outcome)));
    // No per-tool type icon. The name already says what the call was,
    // at full ink, and a list or pencil glyph between
    // the outcome and that name only shuffled every subject right.
    // A narration step keeps its mark, because its sentence has no
    // name in front of it to anchor it.
    if (narration)
        div(ctx, mk(head.ent(), 2),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(11), pixels(15)})
                .with_transparent_bg()
                .with_margin(Margin{.right = pixels(6)})
                .with_on_draw_fg([kind](RectangleType rr) {
                    draw_tool_kind(kind, rr, theme::text_faint());
                })
                .with_debug_name("tool_icon" +
                                 api::tool_kinds::debug_suffix(kind)));
    const float leadW = narration ? 50.0f : 33.0f;  // slots and gaps
    // Metadata sheds before the call's name does. The old 44pt floor
    // on the command simply ran the row past a narrow pane, with the
    // absolute cluster painting over whatever survived.
    std::string shownDur = dur, shownStatus = status;
    bool shownChip = openChip;
    const auto fits = [&] {
        return rowW - 12.0f - leadW -
                   tool_status_width(shownDur, shownStatus, shownChip) -
                   8.0f >=
               44.0f;
    };
    if (!fits()) shownChip = false;
    if (!fits()) shownStatus.clear();
    if (!fits()) shownDur.clear();
    const float rightW = tool_status_width(shownDur, shownStatus, shownChip);
    float commandW = std::max(12.0f, rowW - 12.0f - leadW - rightW - 8.0f);
    if (msg != nullptr && narration_text(*msg).empty()) {
        // The reference's header: the tool's name in the code face at
        // 12 semibold, its subject muted at 12 after a dot, 6 between
        // the pieces, then the node as a capsule with 5 either side.
        // The loader registers the chosen code family's weights now,
        // so emphasis doesn't cost the name its face. The subject is a summary, not the copy
        // source -- the expanded call still shows the command in mono
        // -- and setting the summary in mono stretched every space in
        // a shell command until the capsule sat 87pt from where the
        // reference puts it.
        const std::string name = api::tool_kinds::display_name(msg->subtitle);
        const std::string shownName = name.empty() ? std::string("tool") : name;
        // The name is capped to the row and the chip and subject take
        // only what it left. Uncapped, a long tool name beside a node
        // capsule ran the subject's 24pt floor past the status cluster
        // and the pane edge clipped the line mid-word. The measures
        // stay the ones the boxes draw in, so a row with room keeps
        // its exact spacing; the floor belongs to what the subject
        // wants, not to what a narrow row must give it.
        const float nameW = std::min(commandW, std::ceil(theme::text_px_mono(
            shownName, theme::type::code_points(12.0f), theme::type::EMPHASIS)));
        const std::string node = tool_node(*msg);
        const float chipWanted = node.empty() ? 0.0f : std::ceil(theme::text_px_mono(node, theme::type::code_points(10.0f))) + 10.0f;
        const float chipW = chipWanted <= commandW - nameW - 6.0f ? chipWanted : 0.0f;
        std::string subject = tool_command(*msg);
        if (subject == shownName) subject.clear();
        const float subjectW = std::max(0.0f, std::min(commandW - nameW - 6.0f - chipW - (chipW > 0.0f ? 6.0f : 0.0f),
            subject.empty() ? 0.0f
                            : std::max(24.0f, std::ceil(theme::text_px("\xc2\xb7 " + subject, caption_px(12.0f))))));
        div(ctx, mk(head.ent(), 3), ComponentConfig{}.with_label(shownName)
            .with_size(ComponentSize{pixels(nameW), pixels(15)})
            .with_text_inset(0.0f,0.0f).with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_margin(Margin{.right=pixels(subject.empty() ? 0.0f : 6.0f)})
            .with_font("mono", theme::type::code_points(12.0f)).with_font_weight(theme::type::EMPHASIS)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_alignment(TextAlignment::Left).with_roundness(0.0f)
            .with_debug_name("tool_name"));
        if (!subject.empty() && subjectW >= 24.0f) {
            auto subjectCfg = hanabi::ui::built_config(ComponentConfig{}.with_label("\xc2\xb7 " + subject)
                .with_size(ComponentSize{pixels(subjectW), pixels(15)})
                .with_margin(Margin{.right=pixels(6)})
                .with_text_inset(0.0f,0.0f).with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_alignment(TextAlignment::Left).with_roundness(0.0f)
                .with_debug_name("tool_cmd"));
            subjectCfg.with_font_size(caption_px(12.0f));
            div(ctx, mk(head.ent(), 4), subjectCfg);
        }
        if (!node.empty() && chipW > 0.0f)
            div(ctx, mk(head.ent(), 5), ComponentConfig{}.with_label(node)
                .with_size(ComponentSize{pixels(chipW), pixels(15)})
                .with_text_inset(0.0f,0.0f)
                .with_custom_background(theme::over_opacity(theme::accent(), theme::canvas(), 0.22))
                .with_custom_text_color(theme::message_link())
                .with_font("mono", theme::type::code_points(10.0f))
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(7.5f).with_debug_name("tool_node_chip"));
    } else {
    div(ctx, mk(head.ent(), 3),
        ComponentConfig{}
            .with_label(fmtutil::ellipsize(command, 120))
            .with_size(ComponentSize{pixels(commandW), pixels(15)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(caption_px(12.0f))
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("tool_cmd"));
    }
    (void)count; (void)showCount;
    tool_status_cluster(ctx, head.ent(), shownDur, shownStatus, rowW, shownChip);
    return head.ent();
}

Entity& MainPaneSystem::run_header_row(UIContext<InputAction>& ctx, Entity& parent, int idbase,
                       float rowW, bool open, const std::string& text,
                       int64_t at, bool live) {
    (void)live;  // the chevron stays; see below
    auto head = div(ctx, mk(parent, idbase), ComponentConfig{}
        .with_size(ComponentSize{pixels(rowW), pixels(hanabi::transcript::kRunHeaderH)})
        .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
        .with_align_items(AlignItems::Center)
        .with_padding(Padding{.left=pixels(6),.right=pixels(6)})
        .with_transparent_bg()
        .with_custom_hover_bg(theme::over_opacity(theme::roles().tab_ink, theme::canvas(), 0.09))
        .with_corner_radius(6.0f)
        .with_cursor(afterhours::ui::CursorType::Pointer)
        .with_debug_name("run_head"));
    div(ctx, mk(head.ent(),1), ComponentConfig{}
        .with_size(ComponentSize{pixels(10),pixels(13)})
        .with_margin(Margin{.right=pixels(6)}).with_transparent_bg()
        // Always the chevron, live or not. A run that can fold has to
        // say so, and the rows inside it already carry the dot grids
        // that say it's still going.
        .with_on_draw_fg([open](RectangleType r){
            hanabi::glyph::chevron(r,!open,stamp_ink(true),3.0f);
        }).with_debug_name("run_chev"));
    std::string line = text;
    if (at > 0 && show_times()) {
        const std::string c = fmtutil::clock_time_12(at);
        if (!c.empty()) line += " \xe2\x80\x94 " + c;
    }
    // Full stamp, held over a backdrop. The reference keeps a work
    // sentence at 40% on the flat canvas, and that composite sits near
    // 2.5:1 -- well under the bar its own secondary ink is held to, and
    // in the comparison the header describing the most active thing in
    // the thread was the faintest thing on screen, with the chevron
    // beside it brighter than the words. This is one place not to match
    // a film pixel: the stamp is already the quiet ink, and dimming it
    // again only spends legibility.
    const theme::Color ink = stamp_ink();
    const float summaryW = std::max(12.0f, rowW - 28.0f);
    auto summary = div(
        ctx, mk(head.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(summaryW), pixels(13)})
            .with_padding(Padding{.left = pixels(afterhours::ui::kTextInset)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("run_summary"));
    numeric_row(ctx, summary.ent(), line, 13.0f, ink,
                theme::type::CAPTION_PT, true,
                summaryW - afterhours::ui::kTextInset);
    return head.ent();
}

void MainPaneSystem::tool_pile(UIContext<InputAction>& ctx, Entity& parent, int keyIndex,
               const std::vector<api::Message>& msgs, int lo, int hi,
               float paneWidth) {
    const int count = hi - lo - narration_rows(msgs, lo, hi);
    const std::string key = msgs[lo].id.empty()
                                ? ("pile" + std::to_string(keyIndex))
                                : msgs[lo].id;
    AppComponent* app = app_singleton();
    const bool inRun = app && in_open_run(*app, msgs, lo);
    const bool open =
        inRun || (app && tool_is_open(*app, key, pile_result_row(msgs, lo, hi)));

    float rowW = paneWidth;
    auto wrap = div(ctx, mk(parent, 260 + keyIndex * 10),
        ComponentConfig{}.with_size(ComponentSize{pixels(rowW), children()})
            .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.bottom=pixels(kToolRowGap)})
            .with_transparent_bg().with_roundness(0.0f).with_debug_name("tool_pile"));
    hanabi::stretch::Facts f;
    f.runs=1; f.steps=count;
    for(int k=lo;k<hi;++k){
        const auto& m=msgs[k];
        if(tool_failed(m)) ++f.errors;
        if(m.tool_status=="cancelled"||m.tool_status=="canceled") ++f.cancelled;
        if(m.tool_duration_ms>0) f.active_ms+=m.tool_duration_ms;
        else if(tool_live(m)&&m.tool_intent_ms>0) f.active_ms+=std::max<std::int64_t>(0,capture_clock::now()*1000-m.tool_intent_ms);
        if(tool_live(m)){f.streaming=true;f.has_running=true;}
        {const std::int64_t started=m.tool_intent_ms>0?m.tool_intent_ms:m.created_at*1000;
         if(started>0){if(!f.first_ms||started<f.first_ms)f.first_ms=started;
                        if(started>f.last_start_ms)f.last_start_ms=started;}}
        if(m.subtitle=="wait"&&tool_live(m)){auto from=m.tool_intent_ms?m.tool_intent_ms:m.created_at*1000; if(from) f.waiting_ms=capture_clock::now()*1000-from;}
        if(m.created_at>0){ if(!f.span_ms) f.span_ms=m.created_at; }
    }
    if(hi>lo && msgs[hi-1].created_at>msgs[lo].created_at) f.span_ms=(msgs[hi-1].created_at-msgs[lo].created_at)*1000; else f.span_ms=0;
    f.now_ms=capture_clock::now()*1000;
    f.closed=hi<static_cast<int>(msgs.size());
    if (!inRun) {
        Entity& head = run_header_row(ctx, wrap.ent(), 1, rowW, open,
                                      hanabi::stretch::run_line(f), msgs[lo].created_at, f.streaming);
        head.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
        if (app && head.get<afterhours::ui::HasClickListener>().down) tool_toggle(*app, key, open, keyIndex);
    }
    if (open) {
        auto nest = div(ctx, mk(wrap.ent(), 2),
            ComponentConfig{}.with_size(ComponentSize{pixels(rowW), children()})
                .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.top=pixels(inRun ? 0.0f : 2.0f)})
                .with_transparent_bg().with_roundness(0.0f).with_debug_name("tool_nest"));
        const float indent = 20.0f;
        const float cardW = rowW - indent;
        for (int k=lo;k<hi;++k) {
            const std::string rkey = tool_row_key(msgs[k], k);
            const bool rowOpen = app && tool_block_expandable(msgs[k]) &&
                                 tool_is_open(*app, rkey, msgs[k]);
            auto card = div(ctx, mk(nest.ent(), 50+k*4), ComponentConfig{}
                .with_size(ComponentSize{pixels(cardW),children()})
                .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.left=pixels(indent),.bottom=pixels(k+1<hi?2.0f:0.0f)})
                .with_transparent_bg().with_roundness(0.0f)
                .with_on_draw_bg([](RectangleType r){
                    afterhours::draw_rectangle({r.x-10.0f,r.y,2.0f,r.height+2.0f},
                        theme::wash(theme::roles().stamp, hanabi::transcript::kFoldRailOpacity));
                }).with_debug_name("tool_card"));
            Entity& rhead = tool_row(ctx, card.ent(), 1, cardW, tool_block_expandable(msgs[k]), rowOpen,
                     tool_label(msgs[k]), 1, tool_caption(msgs[k]),
                     tool_outcome_of(msgs[k]) == hanabi::status_glyph::Outcome::Cancelled ? "cancelled" : "", false,
                     api::tool_kinds::classify(msgs[k].subtitle), &msgs[k]);
            rhead.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
            if (app && tool_block_expandable(msgs[k]) &&
                rhead.get<afterhours::ui::HasClickListener>().down)
                tool_toggle(*app, rkey, rowOpen, keyIndex);
            if (rowOpen)
                tool_sub_output(ctx, card.ent(), 2, msgs[k], cardW);
        }
    }
}

void MainPaneSystem::tool_sub_output(UIContext<InputAction>& ctx, Entity& parent, int id,
                     const api::Message& m, float rowW) {
    const std::vector<std::string> lines = tool_out_lines(m, kSubOutLines);
    auto panel = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(rowW),
                                     pixels(sub_out_box_h(m))})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_custom_background(backdrop_drawing()
                                        ? theme::wash(theme::code_bg(), theme::tool_code_share())
                                        : theme::code_bg())
            .with_border(theme::border_soft(), pixels(1.0f))
            .with_padding(Padding{.top = pixels(4), .right = pixels(8),
                                  .bottom = pixels(4), .left = pixels(10)})
            .with_margin(Margin{.top=pixels(5)})
            .with_corner_radius(4.0f)
            .with_debug_name("sub_out"));
    // The rows are the vector sub_out_lines() counted, so the panel is
    // exactly as tall as what goes in it. A patch is coloured here too:
    // the edit tool usually arrives in a PILE with the calls around it,
    // which makes this — not the single-tool panel — the place its diff is
    // actually read.
    if (lines.empty()) {
        div(ctx, mk(panel.ent(), 1), ComponentConfig{}
            .with_label(tool_empty_note(m))
            .with_size(ComponentSize{percent(1.0f), pixels(code_line_pitch())})
            .with_transparent_bg().with_custom_text_color(theme::text_faint())
            .with_font_size(caption_px()).with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_text_overflow(TextOverflow::Ellipsis).with_roundness(0.0f).with_debug_name("sub_out_empty"));
        return;
    }
    const bool isDiff = hanabi::diff::looks_like_diff(m.tool_result);
    for (size_t li = 0; li < lines.size(); ++li) {
        const std::string& line = lines[li];
        const hanabi::diff::LineKind kind =
            isDiff ? hanabi::diff::classify(line)
                   : hanabi::diff::LineKind::Context;
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                .with_label(line.empty() ? " "
                                         : fmtutil::ellipsize(line, 90))
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(code_line_pitch())})
                .with_custom_text_color(
                    isDiff ? diff_line_fg(kind) : theme::text_faint())
                .with_font("mono", code_font_px())
                .with_line_height(pixels(code_line_pitch()))
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(diff_line_name(kind, li, "sub_out")));
        const std::optional<theme::Color> band = diff_line_bg(kind);
        if (band.has_value()) cfg.with_custom_background(*band);
        else cfg.with_transparent_bg();
        auto row = div(ctx, mk(panel.ent(), 1 + static_cast<int>(li)), cfg);
        describe_tool_line(row.ent(), isDiff, kind, line);
    }
}


}  // namespace ecs
