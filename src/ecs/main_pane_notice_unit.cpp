// Notices, deliveries, element and artifact rows, thinking and spawns.
//
// Split out of main_pane_rows_unit.cpp for build speed: the methods here
// are unchanged, and a one-line edit now recompiles this unit rather
// than every method the class draws with. docs/perf/BUILD_SPEED.md has
// the measurements.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "main_pane_system.h"

namespace ecs {

void MainPaneSystem::render_notice_row(UIContext<InputAction>& ctx,Entity& parent,int index,const api::Message& m,float colW) {
    AppComponent* app=app_singleton(); const std::string key=notice_key(m,index);
    const bool open=app&&app->expandedNotices.count(key)!=0;
    const EventStyle st=event_style(m);
    // The notice is a band in its severity's tint, not a faint line
    // on the ground: 12% over the canvas, 8pt in from the sides, 5
    // above and below a 13pt line, with the chevron, the heading and
    // the sentence all in the severity ink. "Conversation lost" at
    // the weight of a timestamp is how the one warm object in the
    // transcript went missing.
    const theme::Color band =
        theme::over_opacity(st.tint, theme::canvas(), 0.12);
    const std::string heading =
        std::string(api::notice_kinds::title(
            api::notice_kinds::from_wire(m.subtitle))) + "   ";
    const std::string folded = api::notice_kinds::one_line(m.text);
    const float lineW =
        theme::text_px(heading, caption_px(), theme::type::EMPHASIS) +
        theme::text_px(folded, caption_px());
    // A chevron only where it leads somewhere. At a wide pane this
    // notice fits whole, and keeping the control pushed its words
    // 16pt right to offer the reader what they were already reading.
    // An open notice keeps it, so the way back doesn't vanish when a
    // resize makes the line fit.
    const bool chevron = open || api::notice_kinds::needs_disclosure(
                                     m.text, m.notice_info, lineW,
                                     colW - 16.0f);
    auto wrap=div(ctx,mk(parent,3600+index*10),ComponentConfig{}
        .with_size(ComponentSize{pixels(colW),children()})
        .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
        .with_margin(Margin{.bottom=pixels(6)})
        .with_custom_background(band).with_corner_radius(6.0f)
        .with_debug_name("notice_block"));
    auto head=div(ctx,mk(wrap.ent(),1),ComponentConfig{}
        .with_size(ComponentSize{pixels(colW),pixels(kNoticeH)})
        .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
        .with_align_items(AlignItems::Center)
        .with_padding(Padding{.top=pixels(5),.left=pixels(8),.right=pixels(8),.bottom=pixels(5)})
        .with_transparent_bg().with_custom_hover_bg(theme::hover_over(band))
        .with_corner_radius(6.0f)
        .with_cursor(chevron ? afterhours::ui::CursorType::Pointer
                             : afterhours::ui::CursorType::Default)
        .with_debug_name("event_row"));
    if (chevron) {
        head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&){});
        if(app&&head.ent().get<afterhours::ui::HasClickListener>().down){
            if(open)app->expandedNotices.erase(key);else app->expandedNotices.insert(key);
            invalidate_item_geometry(index);
        }
        div(ctx,mk(head.ent(),1),ComponentConfig{}
            .with_size(ComponentSize{pixels(10),pixels(13)}).with_margin(Margin{.right=pixels(6)})
            .with_transparent_bg()
            .with_on_draw_fg([open, ink = st.tint](RectangleType r){hanabi::glyph::chevron(r,!open,ink,3.0f);})
            .with_debug_name("notice_chev"));
    }
    div(ctx,mk(head.ent(),2),ComponentConfig{}
        .with_styled_label({{heading,st.tint,theme::type::EMPHASIS},
                            {folded,st.tint}})
        .with_size(ComponentSize{pixels(std::max(40.0f,colW-(chevron?32.0f:16.0f))),pixels(13)})
        .with_text_inset(0.0f,0.0f)
        .with_transparent_bg().with_font_size(caption_px()).with_alignment(TextAlignment::Left)
        .with_text_overflow(TextOverflow::Ellipsis).with_roundness(0.0f)
        .with_debug_name("notice_summary"));
    if(!open)return;
    auto body=div(ctx,mk(wrap.ent(),2),ComponentConfig{}
        .with_size(ComponentSize{pixels(colW-22.0f),children()})
        .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
        .with_margin(Margin{.left=pixels(22)}).with_transparent_bg().with_roundness(0.0f)
        .with_debug_name("notice_body"));
    render_rich_body(ctx,body.ent(),strip_inline_md(notice_full(m)),colW-22.0f);
    if(button(ctx,mk(body.ent(),9),ComponentConfig{}.with_label("Copy")
        .with_size(ComponentSize{pixels(52),pixels(22)}).with_custom_background(theme::row_card_fill())
        .with_corner_radius(6.0f).with_font_size(caption_px()).with_cursor(afterhours::ui::CursorType::Pointer)
        .with_debug_name("notice_copy"))){
        hanabi::clipboard::set_text(notice_full(m));
        hanabi::test_hooks::record_clipboard_text(notice_full(m));
    }
}

void MainPaneSystem::render_delivery_row(UIContext<InputAction>& ctx, Entity& parent,
                         int index, const api::Message& m,
                         AppComponent& app, float colW) {
    const std::string key = delivery_key(m, index);
    const bool open = delivery_is_open(app, key);
    const EventStyle st = event_style(m);

    auto wrap = div(ctx, mk(parent, 3700 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW - kEventInset), children()})
            .with_margin(Margin{.left = pixels(kEventInset)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("delivery_block"));

    auto head = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW - kEventInset),
                                     pixels(event_row_height())})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_roundness(0.3f)
            .with_debug_name("delivery_head"));
    head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (head.ent().get<afterhours::ui::HasClickListener>().down) {
        app.deliveryRows.record(key, !open);
        invalidate_item_geometry(index);
    }

    div(ctx, mk(head.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(14), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([open](RectangleType r) {
                hanabi::glyph::chevron(r, !open, theme::text_faint(), 3.2f);
            })
            .with_debug_name("delivery_chev"));

    (void)st;
    if (!m.wake_detail.empty()) hanabi::a11y::set_name(head.ent(), m.wake_detail);
    div(ctx, mk(head.ent(), 2),
        haloed(ComponentConfig{}
            .with_styled_label(
                {{fmtutil::ellipsize(delivery_head(m), 140), stamp_ink()}})
            .with_size(ComponentSize{pixels(colW - kEventInset - 14.0f),
                                     pixels(18)})
            .with_transparent_bg()
            .with_font_size(caption_px())
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("delivery_summary")));

    if (!open) return;

    auto body = div(ctx, mk(wrap.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{
                pixels(colW - kEventInset - kThinkingInset), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.left = pixels(kThinkingInset),
                                .bottom = pixels(kThinkingPadBot)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("delivery_body"));
    render_rich_body(ctx, body.ent(), strip_inline_md(m.text),
                     colW - kEventInset - kThinkingInset);
}

void MainPaneSystem::render_element_row(UIContext<InputAction>& ctx, Entity& parent,
                        int index, const api::Message& m, float colW) {
    // A card without a tree still reads as a card: its title, then
    // its words. The registry key, placement and revision are wire
    // facts for export, not something to print at the reader.
    std::string head_text = m.element().title;
    if (head_text.empty()) {
        head_text = m.element().element;
        if (const auto slash = head_text.rfind('/'); slash != std::string::npos)
            head_text = head_text.substr(slash + 1);
    }
    const std::string body_text = element_body(m);
    const float textW = element_text_w(colW);
    {
        element_ui::Host h = element_host(index);
        if (const auto plan = element_plan(m, h)) {
            static std::set<std::string> logged;
            const std::string line = api::elements::rung_log(*plan);
            if (logged.insert(h.session_id + m.element().instance +
                              std::to_string(m.element().revision)).second)
                std::fprintf(stderr, "%s\n", line.c_str());
            auto body = div(ctx, mk(parent, 3700 + index * 10),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(colW), children()})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_margin(Margin{.bottom = pixels(kThinkingPadBot)})
                    .with_transparent_bg().with_roundness(0.0f)
                    .with_debug_name("element_block"));
            body.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            body.ent().addComponentIfMissing<afterhours::ui::SkipWhenTabbing>();
            if (body.ent().has<afterhours::HasColor>())
                body.ent().get<afterhours::HasColor>().skip_hover_override = true;
            offer_message_menu(ctx, body.ent(), m);
            element_ui::card(h, m.element(), &ctx, *plan, colW,
                             &body.ent(), theme::panel_bg());
            return;
        }
    }

    auto wrap = div(ctx, mk(parent, 3700 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW - kEventInset), children()})
            .with_margin(Margin{.left = pixels(kEventInset)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("element_block"));
    wrap.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    wrap.ent().addComponentIfMissing<afterhours::ui::SkipWhenTabbing>();
    if (wrap.ent().has<afterhours::HasColor>())
        wrap.ent().get<afterhours::HasColor>().skip_hover_override = true;
    offer_message_menu(ctx, wrap.ent(), m);

    div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_label(fmtutil::ellipsize(head_text, 90))
            .with_custom_text_color(theme::text_secondary())
            .with_font_weight(theme::type::EMPHASIS)
            .with_size(ComponentSize{pixels(colW - kEventInset),
                                     pixels(event_row_height())})
            .with_transparent_bg()
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("element_head"));


    auto body = div(ctx, mk(wrap.ent(), 3),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(textW), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top = pixels(kElementBodyGap),
                                .bottom = pixels(kThinkingPadBot),
                                .left = pixels(kThinkingInset)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("element_body"));
    // std/Chart with drawable data: the fence chart plotter draws it
    // (same marks, legend and a11y summary as a ```chart fence); the
    // text lines stay what search/copy/export read via the row text.
    if (const auto ce = element_chart_entry(m)) {
        render_chart_block(ctx, body.ent(), 5, ce, "chart", m.element().chart_source, textW);
        return;
    }
    // std/StatusDot (the reference): a drawn coloured dot beside its
    // label, not the word for the tone. Other native kinds draw their
    // parsed lines (element_kinds.h) as the body below.
    if (m.element().element == "std/StatusDot" && !m.element().native_tone.empty()) {
        const std::string tone = m.element().native_tone;
        const theme::Color dot = tone == "success" ? theme::status_review()
            : tone == "danger" ? theme::destructive()
            : tone == "warning" ? theme::status_idle()
            : tone == "info" ? theme::dot() : theme::text_faint();
        auto row = div(ctx, mk(body.ent(), 9),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(textW), pixels(line_pitch())})
                .with_flex_direction(FlexDirection::Row)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("element_statusdot"));
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(14), pixels(line_pitch())})
                .with_transparent_bg().with_roundness(0.0f)
                .with_on_draw_fg([dot](RectangleType r) {
                    afterhours::draw_circle_v(afterhours::vec2{r.x + 5.0f, r.y + r.height * 0.5f}, 5.0f, dot);
                })
                .with_debug_name("element_statusdot_dot"));
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(body_text)
                .with_size(ComponentSize{pixels(textW - 14.0f), pixels(line_pitch())})
                .with_transparent_bg().with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left).with_roundness(0.0f)
                .with_debug_name("element_statusdot_label"));
        return;
    }
    if (const std::string table = element_table_markdown(m); !table.empty()) {
        render_rich_body(ctx, body.ent(), table, textW);
        return;
    }
    render_ask_wrapped(ctx, body.ent(), 1, body_text,
                       ask_wrap_lines(body_text, textW), textW, line_pitch(),
                       theme::text_primary(), "element_line",
                       true, line_gap());
}

void MainPaneSystem::render_artifact_row(UIContext<InputAction>& ctx, Entity& parent,
                         int index, const api::Message& m,
                         AppComponent& app, float colW) {
    auto wrap = div(ctx, mk(parent, 3900 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW - kEventInset), children()})
            .with_margin(Margin{.left = pixels(kEventInset)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("artifact_block"));
    wrap.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    wrap.ent().addComponentIfMissing<afterhours::ui::SkipWhenTabbing>();
    if (wrap.ent().has<afterhours::HasColor>())
        wrap.ent().get<afterhours::HasColor>().skip_hover_override = true;
    offer_message_menu(ctx, wrap.ent(), m);

    std::string detail = m.text;
    if (detail.empty() && !m.artifact().media_type.empty()) detail = m.artifact().media_type;
    const std::string& name = (m.subtitle == m.artifact().id && !m.artifact().file.empty())
                                  ? m.artifact().file
                                  : m.subtitle;
    const auto append = [&](const std::string& part) {
        if (part.empty()) return;
        if (!detail.empty()) detail += "  \xc2\xb7  ";
        detail += part;
    };
    if (m.artifact().file_count > 1)
        append(std::to_string(m.artifact().file_count) + " files, first shown");
    if (m.artifact().hidden) append("hidden");
    else switch (m.artifact().fetch) {
        case api::ArtifactFetch::Idle: break;  // a name to click, not a wait
        case api::ArtifactFetch::Pending: append("fetching\xe2\x80\xa6"); break;
        case api::ArtifactFetch::Unavailable:
            append("unavailable: " + m.artifact().unavailable_reason);
            break;
        case api::ArtifactFetch::Ready:
            if (m.artifact().is_image() && !m.image_path.empty() &&
                !hanabi::inline_image::available(m.image_path))
                append("unavailable: the image could not be decoded");
            break;
    }
    // The artifact as something the reader can keep. Bytes are only
    // claimed when a complete read is here: a truncated preview can be
    // downloaded whole from the backend, but it can't be copied or
    // dragged as though it were the file.
    hanabi::media_exit::Target media;
    if (!m.artifact().hidden) {
        Pane* owner = painting_pane();
        media.image = m.artifact().is_image();
        media.name = m.artifact().file.empty() ? name : m.artifact().file;
        media.media_type = m.artifact().media_type;
        std::error_code mediaEc;
        const std::string held =
            !m.image_path.empty() ? m.image_path : m.artifact().local_path;
        if (!m.artifact().truncated && !held.empty() &&
            std::filesystem::is_regular_file(held, mediaEc))
            media.bytes_path = held;
        media.session =
            owner != nullptr && owner->openSession ? owner->openSession->summary.id : "";
        media.artifact = m.artifact();
        media.url = model::artifact_web_url_for(app.webBaseUrl, media.session,
                                                m.artifact().id, m.artifact().version);
        media.open = hanabi::media_exit::Open::Artifact;
    }
    auto head = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_styled_label(
                {{std::string("artifact   "), theme::link()},
                 {fmtutil::ellipsize(name, 60), theme::text_primary()},
                 {detail.empty() ? std::string() : "   " + detail,
                  theme::text_faint()}})
            .with_size(ComponentSize{pixels(colW - kEventInset),
                                     pixels(kEventRowH)})
            .with_margin(Margin{.top = pixels(kEventRowGap),
                                .bottom = pixels(kEventRowGap)})
            .with_transparent_bg()
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("artifact_head"));
    // A plain click opens the artifact here, whatever it turns out to
    // be: a report to read, a notebook, a PDF with its exits. The bytes
    // aren't fetched until now (artifact_policy.h), so a first click
    // usually marks the row wanted and the preview opens when the read
    // lands, a frame or a network later. Cmd+click still opens the web
    // app's own page at this row's version (the reference's 0.8.9).
    if (Pane* owner = painting_pane(); owner != nullptr && owner->openSession &&
                                       !m.artifact().hidden) {
        const std::string sessionId = owner->openSession->summary.id;
        const std::string webUrl = model::artifact_web_url_for(
            app.webBaseUrl, sessionId, m.artifact().id, m.artifact().version);
        const std::string key = hanabi::artifact_policy::key_of(m.artifact());
        Entity& headEnt = head.ent();
        const auto open_now = [&]() {
            if (app.viewerImagePath.empty() && !app.companion.open) {
                app.viewerFocusBefore = hanabi::native_menu::viewer_focus_before(
                    static_cast<long long>(ctx.focus_id), static_cast<long long>(headEnt.id),
                    app.focusBeforeLastPress);
                app.viewerOpenerEntity = static_cast<long long>(headEnt.id);
            }
            app.artifactWanted.insert(key);
            // A report opens over the conversation and docks on request.
            // Docking it unasked would take 520pt from a window that may
            // only have 800 to give, and the reader asked to read it,
            // not to rearrange the room.
            static const std::string kDemoPosture = [] {
                const char* v = std::getenv("HANABI_COMPANION_POSTURE");
                return v != nullptr ? std::string(v) : std::string();
            }();
            companion_open::open(
                app, sessionId, companion_container::artifact_payload(m.artifact(), name),
                kDemoPosture.empty() ? companion_container::Posture::Overlay
                                     : companion_container::posture_of(kDemoPosture),
                companion_container::kDockedWidth);
        };
        headEnt.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
        offer_media_exits(ctx, headEnt, media, false);
        if (headEnt.has<afterhours::ui::HasCursor>())
            headEnt.get<afterhours::ui::HasCursor>().cursor =
                afterhours::ui::CursorType::Pointer;
        // HANABI_ARTIFACT_OPEN=<file>: the screenshot scenes open one
        // artifact without a hand. It goes through the click's own path,
        // fetch included, so a capture can't show a state a reader
        // couldn't reach.
        static const std::string kDemoOpen = [] {
            const char* v = std::getenv("HANABI_ARTIFACT_OPEN");
            return v != nullptr ? std::string(v) : std::string();
        }();
        static bool demoOpenSeeded = false;
        const bool demo = !demoOpenSeeded && !kDemoOpen.empty() &&
                          (kDemoOpen == m.artifact().file || kDemoOpen == name);
        if (demo) demoOpenSeeded = true;
        const bool pressed = headEnt.get<afterhours::ui::HasClickListener>().down || demo;
        if (pressed && hanabi::keys::cmd_or_ctrl_down() && !webUrl.empty() && !demo) {
            hanabi::links::open(webUrl);
        } else if (pressed) {
            open_now();
        }
    }

    if (m.artifact().hidden) return;
    // An audio clip plays from its row (iss-xxxx): Play / Pause, a bar
    // that fills as it plays, and the time. One clip at a time.
    if (artifact_playable(m)) {
        const std::string clip = m.artifact().local_path;
        const hanabi::audio::State st = hanabi::audio::state();
        const bool mine = st.path == clip;
        const bool playing = mine && st.playing;
        const double duration = mine && st.duration > 0 ? st.duration : 0.0;
        const double position = mine ? st.position : 0.0;
        auto row = div(ctx, mk(wrap.ent(), 3),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(artifact_image_width(colW)),
                                         pixels(kArtifactAudioH)})
                .with_margin(Margin{.bottom = pixels(kArtifactImageGapBot),
                                    .left = pixels(kThinkingInset)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("artifact_audio"));
        if (button(ctx, mk(row.ent(), 1),
                   ComponentConfig{}
                       .with_label(playing ? "Pause" : "Play")
                       .with_size(ComponentSize{pixels(64), pixels(26)})
                       .with_custom_background(theme::panel_bg_2())
                       .with_border(theme::border_raised(), pixels(1.0f))
                       .with_corner_radius(6.0f)
                       .with_font_size(theme::type::SM)
                       .with_cursor(afterhours::ui::CursorType::Pointer)
                       .with_debug_name("artifact_audio_play"))) {
            if (playing) {
                hanabi::audio::pause();
            } else if (!hanabi::audio::play(clip)) {
                app.raise_toast("This clip could not be played.", std::string(),
                                AppComponent::ToastUndo::None);
            }
        }
        const float barW = std::max(40.0f, artifact_image_width(colW) - 64.0f - 120.0f);
        const float frac = duration > 0 ? static_cast<float>(std::min(1.0, position / duration))
                                        : 0.0f;
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(barW), pixels(kArtifactAudioH)})
                .with_margin(Margin{.left = pixels(10)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_bg([frac](RectangleType r) {
                    const float y = r.y + r.height * 0.5f - 2.0f;
                    afterhours::draw_rectangle(RectangleType{r.x, y, r.width, 4.0f},
                                               theme::border());
                    if (frac > 0.0f)
                        afterhours::draw_rectangle(
                            RectangleType{r.x, y, r.width * frac, 4.0f}, theme::accent());
                })
                .with_debug_name("artifact_audio_bar"));
        const double shownDuration =
            duration > 0 ? duration : hanabi::audio::known_duration(clip);
        div(ctx, mk(row.ent(), 3),
            ComponentConfig{}
                .with_label(hanabi::audio::clock(position) + " / " +
                            (shownDuration > 0 ? hanabi::audio::clock(shownDuration)
                                               : std::string("--:--")))
                .with_size(ComponentSize{pixels(100), pixels(kArtifactAudioH)})
                .with_margin(Margin{.left = pixels(10)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font("mono", theme::type::mono_points(12.0f))
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("artifact_audio_time"));
        return;
    }
    if (m.artifact().is_image() && !m.image_path.empty() &&
        hanabi::inline_image::available(m.image_path)) {
        const std::string ip = m.image_path;
        const float imgW = artifact_image_width(colW);
        const float imgH = hanabi::inline_image::fitted_height(
            ip, imgW, kArtifactImageMaxH);
        auto img = div(ctx, mk(wrap.ent(), 2),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(imgW), pixels(imgH)})
                .with_margin(Margin{.top = pixels(kArtifactImageGapTop),
                                    .bottom = pixels(kArtifactImageGapBot),
                                    .left = pixels(kThinkingInset)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Release)
                .with_on_draw_fg([ip, imgW, imgH](RectangleType r) {
                    hanabi::inline_image::draw(ip, r.x, r.y, imgW, imgH);
                })
                .with_debug_name("artifact_image"));
        img.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        offer_media_exits(ctx, img.ent(), media);
        static const bool kOpenDemo = [] {
            const char* v = std::getenv("HANABI_ARTIFACT_DEMO");
            return v != nullptr && std::string_view(v) == "open";
        }();
        static bool openDemoSeeded = false;
        const bool openNow = kOpenDemo && !openDemoSeeded;
        if (openNow) openDemoSeeded = true;
        if (img.ent().get<afterhours::ui::HasClickListener>().down || openNow) {
            if (app.viewerImagePath.empty()) {
                app.viewerFocusBefore = hanabi::native_menu::viewer_focus_before(
                    static_cast<long long>(ctx.focus_id), static_cast<long long>(img.ent().id),
                    app.focusBeforeLastPress);
                app.viewerOpenerEntity = static_cast<long long>(img.ent().id);
            }
            if (Pane* owner = painting_pane(); owner != nullptr && owner->openSession)
                companion_open::open(
                    app, owner->openSession->summary.id,
                    companion_container::artifact_payload(m.artifact(), name),
                    companion_container::Posture::Overlay,
                    companion_container::kDockedWidth);
        }
        return;
    }
}

void MainPaneSystem::render_compaction_divider(UIContext<InputAction>& ctx, Entity& parent,
                               int index, const api::Message& m,
                               AppComponent& app, float colW) {
    const std::string key = compaction_key(m, index);
    const bool hasSummary = !m.text.empty();
    // Screenshot affordance: HANABI_COMPACT_DEMO=open photographs the
    // fixture's marker with its summary shown, which a headless capture
    // has no click to reach. Once, for the first marker drawn; a real
    // run never sets it.
    static const bool kOpenDemo = [] {
        const char* v = std::getenv("HANABI_COMPACT_DEMO");
        return v != nullptr && std::string_view(v) == "open";
    }();
    static bool openDemoSeeded = false;
    if (kOpenDemo && hasSummary && !openDemoSeeded) {
        openDemoSeeded = true;
        app.expandedCompaction.insert(key);
        invalidate_item_geometry(index);
    }
    const bool open = hasSummary && app.expandedCompaction.count(key) != 0;

    auto wrap = div(ctx, mk(parent, 3700 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("compaction_block"));

    auto group = compaction_divider_row(
        ctx, wrap.ent(), 1, api::compaction::kCompleteLabel,
        theme::text_faint(), colW, hasSummary,
        [open](RectangleType r) {
            hanabi::glyph::chevron(r, !open, theme::text_faint(), 3.2f);
        },
        "compaction_divider");
    if (hasSummary) {
        group.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        group.ent().addComponentIfMissing<afterhours::ui::HasCursor>(
            afterhours::ui::CursorType::Pointer);
        if (group.ent().get<afterhours::ui::HasClickListener>().down) {
            if (open) app.expandedCompaction.erase(key);
            else app.expandedCompaction.insert(key);
            invalidate_item_geometry(index);
            // The click has already moved the keyboard onto these words:
            // every HasClickListener takes focus on a mouse press
            // (afterhours_gaps.md #592). A disclosure is not a place to
            // type, so the caret goes back to the composer, the way the
            // find bar's close does.
            app.refocusComposer = true;
        }
    }
    if (!open) return;

    const float bodyW = compaction_summary_width(colW);
    const float bodyH = compaction_summary_height(m.text, colW) -
                        kCompactionSummaryPadBot;
    const auto lines = afterhours::ui::wrap_text(
        m.text, text_wrap_width(bodyW),
        afterhours::ui::UIComponent::DEFAULT_FONT, theme::type::XS);
    const auto summary_cfg = [&](const std::string& words, float h) {
        return hanabi::ui::built_config(ComponentConfig{}
            .with_label(words)
            .with_size(ComponentSize{pixels(bodyW), pixels(h)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_faint())
            .with_font_size(theme::type::XS)
            .with_text_overflow(TextOverflow::Wrap)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("compaction_summary"));
    };
    if (!line_host_block(lines.size())) {
        div(ctx, mk(wrap.ent(), 2),
            summary_cfg(m.text, bodyH)
                .with_margin(Margin{.left = pixels(kCompactionSummaryInset),
                                    .bottom = pixels(kCompactionSummaryPadBot)}));
        return;
    }
    auto host = div(ctx, mk(wrap.ent(), 20),
                    spaced_host_cfg(bodyH, "compaction_summary")
                        .with_size(ComponentSize{pixels(bodyW), pixels(bodyH)})
                        .with_margin(Margin{.left = pixels(kCompactionSummaryInset),
                                            .bottom = pixels(kCompactionSummaryPadBot)}));
    const float pitch = lines.empty() ? bodyH
                                      : bodyH / static_cast<float>(lines.size());
    render_plain_lines(ctx, host.ent(), lines, [&](const std::string& ln) {
        return summary_cfg(ln, pitch);
    });
}

void MainPaneSystem::render_thinking_block(UIContext<InputAction>& ctx, Entity& parent,
                           int index, const api::Message& m,
                           AppComponent& app, float columnW) {
    // Thinking keeps to the work lane, as thinking_height measures it.
    const bool inRun = renderMessages_ && in_open_run(app, *renderMessages_, index);
    const float indent = inRun ? 20.0f : 0.0f;
    const float colW = work_lane(columnW) - indent;
    const std::string key = thinking_key(m, index);
    const bool open = thinking_is_open(app, key);
    const bool live = thinking_live(index);

    auto wrap = div(ctx, mk(parent, 3400 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW), children()})
            .with_margin(Margin{.left=pixels(indent),.bottom=pixels(inRun?2.0f:kThinkingPadBot)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_bg([inRun](RectangleType r){
                if (inRun) afterhours::draw_rectangle({r.x-10.0f,r.y,2.0f,r.height+2.0f},
                    theme::wash(theme::roles().stamp, hanabi::transcript::kFoldRailOpacity));
            })
            .with_debug_name("thinking_block"));

    auto head = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW), pixels(kThinkingRowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top=pixels(4),.right=pixels(6),.bottom=pixels(4),.left=pixels(6)})
            .with_custom_background(theme::thinking_fill())
            .with_custom_hover_bg(theme::hover_over(theme::over_opacity(theme::roles().tab, theme::canvas(), 0.50)))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_corner_radius(6.0f)
            .with_debug_name("thinking_head"));
    head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (head.ent().get<afterhours::ui::HasClickListener>().down) {
        app.thinkingRows.record(key, !open);
        invalidate_item_geometry(index);
    }

    div(ctx, mk(head.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(10), pixels(13)})
            .with_margin(Margin{.right=pixels(6)})
            .with_transparent_bg()
            .with_on_draw_fg([open, live](RectangleType r) {
                if (live) draw_streaming_dot(r);
                else hanabi::glyph::chevron(r, !open, stamp_ink(true), 3.0f);
            })
            .with_debug_name(live ? "thinking_streaming_dot" : "thinking_chev"));

    const float thinkingW =
        std::ceil(theme::text_px("Thinking", caption_px()));
    div(ctx, mk(head.ent(), 2), ComponentConfig{}
            .with_label("Thinking")
            .with_size(ComponentSize{pixels(thinkingW), pixels(13)})
            .with_margin(Margin{.right=pixels(6)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg().with_custom_text_color(stamp_ink())
            .with_font_size(caption_px()).with_alignment(TextAlignment::Left)
            .with_roundness(0.0f).with_debug_name("thinking_summary"));
    // Elapsed, trailing, only while it streams. A settled row doesn't
    // price the reasoning in seconds.
    std::string elapsed;
    if (live && m.created_at > 0) {
        const std::int64_t ms = std::max<std::int64_t>(
            0, (capture_clock::now() - m.created_at) * 1000);
        elapsed = hanabi::thinking_elapsed::format(ms);
        if (elapsed.empty()) elapsed = "0s";
    }
    const float timerW = elapsed.empty()
                             ? 0.0f
                             : theme::text_px_mono(elapsed, theme::type::mono_points(10.0f)) + 6.0f;
    if (!open) {
        // The thought's tail: its last line, markers stripped, and
        // head-truncated to the room the row actually has. It used to
        // keep raw ** markers, cut by bytes -- straight through a
        // multi-byte character, sometimes -- and then ellipsize at the
        // end, which lost the newest words in exactly the narrow panes
        // where a tail matters.
        std::string text = m.text;
        while (!text.empty() &&
               (text.back() == '\n' || text.back() == ' ' || text.back() == '\t'))
            text.pop_back();
        const std::size_t nl = text.rfind('\n');
        if (nl != std::string::npos) text = text.substr(nl + 1);
        text = strip_inline_markers(strip_inline_md(text));
        // Exactly what the row lays out: 6 of padding either side, the
        // 10pt slot and its 6, the label as measured, and the 6 after
        // it. The old sum invented another 16, so the tail gave up
        // words the row had room for.
        const float used = 6.0f + 16.0f + thinkingW + 6.0f + 6.0f;
        const float budget = std::max(30.0f, colW - used - timerW);
        const std::string italic = hanabi::fonts::italic_face({});
        const std::string tail = hanabi::text::fit_tail_to_width(
            text, budget, [&italic](const char* t) {
                const float w = italic.empty()
                                    ? 0.0f
                                    : hanabi::fonts::measure_advance_in(
                                          italic.c_str(), t, caption_px());
                return w > 0.0f ? w : theme::text_px(t, caption_px());
            });
        auto tailCfg = hanabi::ui::built_config(ComponentConfig{}.with_label(tail)
            .with_size(ComponentSize{pixels(budget),pixels(13)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg().with_custom_text_color(stamp_ink())
            .with_font_size(caption_px()).with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Clip).with_roundness(0.0f)
            .with_debug_name("thinking_tail"));
        if (!italic.empty()) tailCfg.with_font(italic, caption_px());
        div(ctx, mk(head.ent(), 3), tailCfg);
    }
    if (!elapsed.empty() && open)
        div(ctx, mk(head.ent(), 3), ComponentConfig{}
            .with_size(ComponentSize{pixels(std::max(0.0f, colW - timerW - 110.0f)), pixels(13)})
            .with_transparent_bg().with_debug_name("thinking_timer_spacer"));
    if (!elapsed.empty())
        div(ctx, mk(head.ent(), 4), ComponentConfig{}.with_label(elapsed)
            .with_size(ComponentSize{pixels(timerW), pixels(13)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg().with_custom_text_color(stamp_ink())
            .with_font("mono", theme::type::mono_points(10.0f)).with_alignment(TextAlignment::Right)
            .with_roundness(0.0f).with_debug_name("thinking_elapsed"));

    if (!open) return;

    auto body = div(ctx, mk(wrap.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{
                pixels(colW - 12.0f), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top=pixels(4), .left = pixels(6)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("thinking_body"));
    const float bodyH = thinking_body_h(m.text, colW - 12.0f);
    const std::string italic = hanabi::fonts::italic_face({});
    const auto make = [&](const std::string& words, float h) {
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                       .with_label(words)
                       .with_size(ComponentSize{percent(1.0f), pixels(h)})
                       .with_line_height(pixels(thinking_line_h()))
                       .with_text_inset(0.0f, 0.0f)
                       .with_transparent_bg()
                       .with_custom_text_color(theme::text_secondary())
                       .with_font_size(thinking_body_px())
                       .with_text_overflow(TextOverflow::Wrap)
                       .with_alignment(TextAlignment::Left)
                       .with_roundness(0.0f)
                       .with_debug_name("thinking_text"));
        if (!italic.empty()) cfg.with_font(italic, thinking_body_px());
        return cfg;
    };
    const auto lines = thinking_lines(m.text, colW - 12.0f);
    if (lines.size() <= 32) {
        div(ctx, mk(body.ent(), 1), make(m.text, bodyH));
    } else {
        auto host = div(ctx, mk(body.ent(), 1),
                        spaced_host_cfg(bodyH, "thinking_text"));
        render_plain_lines(ctx, host.ent(), lines, [&](const std::string& ln) {
            return make(ln, thinking_line_h());
        });
    }
}

void MainPaneSystem::render_spawn_card(UIContext<InputAction>& ctx, Entity& parent,
                       int index, const api::Message& m, float paneWidth) {
    float rowW = paneWidth;
    // A fold-recognized spawn (EventKind::SubAgent) knows the child's
    // TITLE — the name it was actually given, and the only thing that
    // tells one of six concurrent children from another. The prompt is
    // the fallback for a spawn recognized only by its tool name, which
    // has no title to show.
    const std::string task = (m.kind == api::EventKind::SubAgent &&
                              !m.subtitle.empty())
                                 ? m.subtitle
                                 : tool_command(m);
    const bool failed = tool_failed(m);

    auto card = div(ctx, mk(parent, 240 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(rowW), pixels(kSpawnCardH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_margin(Margin{.bottom = pixels(kToolRowGap)})
            .with_padding(Padding{.top = pixels(0), .right = pixels(12),
                                  .bottom = pixels(0), .left = pixels(12)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("spawn_card"));

    // Sparkle icon (sub-agent). Uses the same sprite as the brand mark.
    div(ctx, mk(card.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(18), pixels(18)})
            .with_transparent_bg()
            .with_margin(Margin{.right = pixels(10)})
            .with_on_draw_fg([](RectangleType r) {
                if (!hanabi::icons::draw_at("brand", r.x + r.width * 0.5f,
                                            r.y + r.height * 0.5f, 14.0f,
                                            theme::accent())) {
                    // Drawn, not typed: the sparkle codepoint is in
                    // no loaded face and painted a replacement mark.
                    draw_asterisk(r, theme::accent());
                }
            })
            .with_debug_name("spawn_icon"));

    // Two-line-ish text column: label + task (stacked).
    auto textCol = div(ctx, mk(card.ent(), 2),
        ComponentConfig{}
            // Fill the remainder: content box = rowW - 24 (L/R pad); minus
            // icon(18) + icon margin(10) + status dot slot(16) = rowW - 68.
            // (Was rowW-180 for a 140px status slot that overflowed the card
            // by 12px every frame — the spawn_status NoWrap overflow spam.)
            .with_size(ComponentSize{pixels(rowW - 68.0f),
                                     pixels(kSpawnCardH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("spawn_textcol"));
    div(ctx, mk(textCol.ent(), 1),
        ComponentConfig{}
            .with_label("Spawned agent")
            .with_size(ComponentSize{percent(1.0f), pixels(16)})
            .with_transparent_bg()
            .with_custom_text_color(theme::accent())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("spawn_label"));
    div(ctx, mk(textCol.ent(), 2),
        ComponentConfig{}
            .with_label(fmtutil::ellipsize(task, 64))
            .with_size(ComponentSize{percent(1.0f), pixels(16)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("spawn_task"));

    // The outcome shape, not a coloured dot: a stopped child and a
    // finished one used to differ only in ink.
    const auto outcome = tool_outcome_of(m);
    (void)failed;
    div(ctx, mk(card.ent(), 3),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(16), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([outcome](RectangleType rr) {
                using O = hanabi::status_glyph::Outcome;
                if (outcome == O::Running) { draw_streaming_dot(rr); return; }
                hanabi::status_glyph::draw(
                    hanabi::status_glyph::for_outcome(outcome),
                    rr.x + rr.width - 6.0f, rr.y + rr.height * 0.5f, 10.0f,
                    outcome == O::Failed ? theme::danger()
                    : outcome == O::Completed ? theme::status_review()
                                               : theme::text_faint(),
                    theme::canvas());
            })
            .with_debug_name(std::string("spawn_status_") + hanabi::status_glyph::name_of(outcome)));
}

void MainPaneSystem::render_tool_block(UIContext<InputAction>& ctx, Entity& parent,
                       int index, const api::Message& m, float paneWidth) {
    float rowW = paneWidth;
    AppComponent* app = app_singleton();
    const std::string key = m.id.empty() ? "" : m.id;
    const bool expandable = tool_block_expandable(m);
    const bool open = expandable && app && tool_is_open(*app, key, m);
    // A single tool call is now clickable to reveal its captured output
    // (tool_result), exactly like a pile expands to its sub-rows. The
    // chevron shows only when there's something to expand.
    // Single tool row: prefix the node ("[cli:laptop] cmd") when known, same
    // as the pile header (the owner: "[cli:laptop] cd …"). Empty for local/unknown.
    const std::string oneCmd = tool_label(m);
    const bool narration = is_narration(m);
    Entity& head = tool_row(ctx, parent, 200 + index * 10, rowW,
                            /*expandable=*/expandable, open,
                            oneCmd, 1, narration ? std::string() : tool_caption(m),
                            tool_outcome_of(m) == hanabi::status_glyph::Outcome::Cancelled ? "cancelled" : "",
                            /*showCount=*/false,
                            api::tool_kinds::classify(m.subtitle), &m);
    head.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
    offer_message_menu(ctx, head, m);
    if (expandable && app && !key.empty()) {
        if (head.get<afterhours::ui::HasClickListener>().down) {
            tool_toggle(*app, key, open, index);
        }
    }
    if (!open) div(ctx, mk(parent, 200+index*10+6), ComponentConfig{}
        .with_size(ComponentSize{pixels(rowW),pixels(kToolRowGap)}).with_transparent_bg()
        .with_debug_name("tool_item_gap"));
    if (open) {
        // Expanded output: a sunken monospace panel showing the first
        // kToolOutLines of the tool's captured result (a peek, not the full
        // log). The rows are tool_out_lines(m) — the same vector
        // tool_out_height() measured, so the panel cannot be the wrong
        // size for what goes in it.
        const std::vector<std::string> outLines =
            tool_out_lines(m, kToolOutLines);
        // An edit tool reports what it changed as a patch, and a patch
        // read in one flat grey is just text with punctuation. When the
        // output announces itself as a diff (a hunk header, or the
        // ---/+++ pair — never a leading "-" alone, which is also every
        // bullet list a tool ever printed), each row is coloured by what
        // it IS. See src/util/diff.h.
        const bool isDiff = hanabi::diff::looks_like_diff(m.tool_result);
        auto panel = div(ctx, mk(parent, 200 + index * 10 + 5),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rowW),
                                         pixels(tool_out_box_h(*app, m))})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(theme::window_bg())
                .with_border(theme::border(), pixels(1.0f))
                .with_padding(Padding{.top = pixels(6), .right = pixels(10),
                                      .bottom = pixels(6),
                                      .left = pixels(12)})
                .with_margin(Margin{.top=pixels(5),.bottom = pixels(kToolRowGap)})
                .with_corner_radius(6.0f)
                .with_debug_name("tool_out"));
        // Render each line as its OWN fixed-pitch mono row — afterhours'
        // wrap treats '\n' as a word char (gap upstream a1b9a4b), so a single label
        // would run the whole log onto one wrapped blob. Per-line rows honor
        // the hard breaks and exactly match tool_out_height (lines*pitch).
        auto outCol = div(ctx, mk(panel.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("tool_out_col"));
        if (outLines.empty())
            div(ctx, mk(outCol.ent(), 1), ComponentConfig{}
                .with_label(tool_empty_note(m))
                .with_size(ComponentSize{percent(1.0f), pixels(code_line_pitch())})
                .with_transparent_bg().with_custom_text_color(theme::text_faint())
                .with_font_size(caption_px()).with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis).with_roundness(0.0f).with_debug_name("tool_out_empty"));
        for (size_t li = 0; li < outLines.size(); ++li) {
            const std::string& ln = outLines[li];
            const hanabi::diff::LineKind kind =
                isDiff ? hanabi::diff::classify(ln)
                       : hanabi::diff::LineKind::Context;
            auto cfg = hanabi::ui::built_config(ComponentConfig{}
                    .with_label(ln.empty() ? " " : ln)
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(code_line_pitch())})
                    .with_custom_text_color(diff_line_fg(kind))
                    .with_font("mono", code_font_px())
                    .with_line_height(pixels(code_line_pitch()))
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    // Named by what the line IS, so a scripted test can
                    // address "the second added line" — the classification
                    // is not otherwise observable from outside (the
                    // harness can assert geometry and text, never colour).
                    .with_debug_name(diff_line_name(kind, li)));
            // A wash behind the whole row, not just the glyphs: a changed
            // line should be findable by scanning the block, which is what
            // a coloured band does and a coloured word does not.
            const std::optional<theme::Color> band = diff_line_bg(kind);
            if (band.has_value()) cfg.with_custom_background(*band);
            else cfg.with_transparent_bg();
            div(ctx, mk(outCol.ent(), 1 + static_cast<int>(li)), cfg);
        }
    }
}


}  // namespace ecs
