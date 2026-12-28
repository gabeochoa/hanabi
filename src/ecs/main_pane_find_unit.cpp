// Link hotspots, selectable text, the find bar and pane header.
//
// Split out of main_pane_unit.cpp for build speed: the methods here
// are unchanged, and a one-line edit now recompiles this unit rather
// than every method the class draws with. docs/perf/BUILD_SPEED.md has
// the measurements.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "system_units.h"
#include "bidi_preview.h"
#include "main_pane_system.h"
#include "../plugins/native_plugins.h"
#include "../ui/title_emoji.h"

namespace ecs {

void MainPaneSystem::link_hotspot(UIContext<InputAction>& ctx, Entity& el,
                         const std::string& text,
                         const std::vector<hanabi::links::Link>& links,
                         float fontPx,
                         const hanabi::find_highlight::Leading& lead,
                         const ecs::LineDrawState* drawn) {
    if (links.empty() || !el.has<afterhours::ui::UIComponent>()) return;
    const RectangleType r = painted_rect(el);
    static const std::vector<afterhours::ui::TextSpan> kNoSpans;
    const std::string id = hanabi::links::hit(
        r, text, links, fontPx, ctx.mouse.pos.x, ctx.mouse.pos.y, lead,
        drawn ? drawn->spans : kNoSpans, drawn ? drawn->face : "",
        drawn ? drawn->line_h : 0.0f,
        drawn ? std::span<const hanabi::run_text::Run>(drawn->runs)
              : std::span<const hanabi::run_text::Run>{});
    if (id.empty()) return;
    if (AppComponent* app = app_singleton();
        app != nullptr && app->messageMenuOpen && !app->messageMenuNativeTried &&
        ctx.mouse.right_just_released && ctx.mouse_was_in_subtree(el.id)) {
        app->messageMenuLinkId = id;
        app->messageMenuLinkUrl = link_url(*app, id);
    }
    if (el.has<afterhours::ui::HasCursor>())
        el.get<afterhours::ui::HasCursor>().cursor =
            afterhours::ui::CursorType::Pointer;
    if (!ctx.mouse.just_pressed) return;
    AppComponent* app = app_singleton();
    if (app == nullptr) return;
    const std::string_view tp = hanabi::links::kThreadPrefix;
    // An item opens beside its conversation, in a tab of that
    // conversation's Companion. "Open items in" governs the destination,
    // a stored "Open diffs in Hanabi" off and tasks-out-of-the-Companion
    // still win for their own kind, and Cmd-click (Ctrl in scripts) always
    // means the browser. A browser answer falls through to the tracker
    // url below, which is the fallback a diff has always taken.
    const char entityKind =
        id.rfind(hanabi::links::kProjectPrefix, 0) == 0 ? 'P' : id[0];
    if ((entityKind == 'T' || entityKind == 'D' || entityKind == 'P') && app->client &&
        app->client->supports_graphql()) {
        const auto where = companion_container::route(
            entityKind, Settings::get().get_open_items_in(),
            Settings::get().get_native_diffs_choice(),
            Settings::get().get_tasks_in_companion(), hanabi::keys::cmd_or_ctrl_down());
        Pane* owner = painting_pane();
        if (where != companion_container::Destination::Browser && owner != nullptr &&
            owner->openSession) {
            companion_open::open(
                *app, owner->openSession->summary.id,
                companion_container::entity_payload(
                    entityKind, entityKind == 'P'
                                    ? id.substr(hanabi::links::kProjectPrefix.size())
                                    : id.substr(1)),
                where == companion_container::Destination::Overlay
                    ? companion_container::Posture::Overlay
                    : companion_container::Posture::Split,
                companion_container::kSplitWidth);
            return;
        }
        if (where != companion_container::Destination::Browser) return;
    }
    if (id.rfind(tp, 0) == 0) {
        // A thread this client holds opens in a tab, as a sidebar click
        // would; one it does not hold goes to the web app's page.
        const std::string sid = id.substr(tp.size());
        if (app->find_summary(sid) != nullptr) {
            app->requestOpenTab = sid;
            return;
        }
        // A SHORTCODE (`<web app>/HNB1042`) is not an id: ask the intern
        // graph which thread it names, as the web app's ShortcodeRedirect
        // does, then open that thread here if this Mac holds it -- else
        // the web page, which resolves the same code and says why.
        if (const auto code = api::shortcode::normalized(sid)) {
            const auto known = app->shortcodeResolved.find(*code);
            if (known != app->shortcodeResolved.end() &&
                app->find_summary(known->second) != nullptr) {
                app->requestOpenTab = known->second;
                return;
            }
            if (app->client && app->client->supports_graphql() &&
                !app->shortcodeFuture.valid()) {
                app->shortcodeCode = *code;
                app->shortcodeUrl = link_url(*app, id);
                auto c = app->client;
                const std::string body = api::shortcode::body(*code);
                app->shortcodeFuture = std::async(std::launch::async, [c, body] {
                    const auto r = c->graphql(body);
                    return r.ok ? api::shortcode::session_id(r.value) : std::string();
                });
                app->raise_toast("Finding that conversation\xe2\x80\xa6", "",
                                 AppComponent::ToastUndo::None);
                return;
            }
        }
    }
    hanabi::links::open(link_url(*app, id));
    // The browser is another app, and on a headless render there is no
    // browser at all — either way the transcript says what it just did.
    app->raise_toast("Opened " + (id.rfind(tp, 0) == 0 ? std::string("the thread") : id),
                     "", AppComponent::ToastUndo::None);
}

void MainPaneSystem::selectable_text(
    UIContext<InputAction>& ctx, Entity& el, std::string_view text,
    float fontPx, const hanabi::find_highlight::Leading& lead,
    std::span<const hanabi::run_text::Run> runs,
    float lineH, const std::string& face) {
    el.addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    // The listener above is empty: it exists so the element gets hover and
    // press plumbing for the drag-select, not because a paragraph is a
    // thing you can activate. afterhours reads "has a click listener" as
    // "is a keyboard tab stop", so without this every line of every
    // rendered turn joined the tab order -- and, since the focusable set
    // is a std::set rebuilt from scratch each frame, cost a red-black-tree
    // node malloc per line per frame (afterhours_gaps.md #183). Tabbing
    // through forty paragraphs to reach the composer was not a feature.
    el.addComponentIfMissing<afterhours::ui::SkipWhenTabbing>();
    if (el.has<afterhours::HasColor>())
        el.get<afterhours::HasColor>().skip_hover_override = true;
    el.addComponentIfMissing<afterhours::ui::HasCursor>(
        afterhours::ui::CursorType::Text);
    if (!el.has<afterhours::ui::UIComponent>()) return;
    const RectangleType r = painted_rect(el);
    // The selection update reads text on a press or its own drag, and
    // otherwise only checks the pointer against this rect. Don't copy
    // every visible line on frames where neither can happen.
    auto& selection = hanabi::text_select::state();
    if (ctx.mouse.just_pressed ||
        (selection.owner == el.id && selection.dragging)) {
        const std::string owned(text);
        hanabi::text_select::update(el.id, r, owned, fontPx, ctx.mouse.pos.x,
                                    ctx.mouse.pos.y, ctx.mouse.left_down,
                                    ctx.mouse.just_pressed, lead, runs, lineH,
                                    face);
    }
    // Test/screenshot only: adopt a pre-selected run the first time the
    // element that contains it renders. No-op unless HANABI_SELECT_DEMO is
    // set (see apply_test_knobs).
    AppComponent* sapp = app_singleton();
    if (sapp && !sapp->selectDemo.empty()) {
        const size_t at = text.find(sapp->selectDemo);
        if (at != std::string::npos) {
            auto& st = hanabi::text_select::state();
            st.owner = el.id;
            st.text = std::string(text);
            st.fontPx = fontPx;
            st.anchor = at;
            st.cursor = at + sapp->selectDemo.size();
            st.dragging = false;
            sapp->selectDemo.clear();
        }
    }
}

std::vector<std::string> MainPaneSystem::paintable_lines(const api::Message& m,
                                                bool rich) {
    std::vector<std::string> out;
    const std::string body = strip_inline_md(display_source(m));
    if (!rich) {
        // The user path renders one plain label, markers stripped.
        out.push_back(strip_inline_markers(body));
        return out;
    }
    // The assistant path mirrors render_rich_body's walk exactly: skip the
    // atomic blocks it hands to other renderers, and emit the visible text
    // of every ordinary line.
    size_t start = 0;
    while (start <= body.size()) {
        const size_t nl = body.find('\n', start);
        const size_t end = (nl == std::string::npos) ? body.size() : nl;
        const std::string line = body.substr(start, end - start);

        if (is_table_start(body, start)) {
            std::vector<std::vector<std::string>> rows;
            start = scan_table(body, start, &rows);
            continue;
        }
        if (is_code_fence(line)) {
            size_t p = (nl == std::string::npos) ? body.size() : nl + 1;
            while (p <= body.size()) {
                const size_t n2 = body.find('\n', p);
                const size_t e2 = (n2 == std::string::npos) ? body.size()
                                                            : n2;
                if (is_code_fence(body.substr(p, e2 - p))) {
                    p = (n2 == std::string::npos) ? body.size() : n2 + 1;
                    break;
                }
                if (n2 == std::string::npos) { p = body.size() + 1; break; }
                p = n2 + 1;
            }
            start = p;
            continue;
        }
        // Display math is painted as its typeset (or preserved) lines.
        if (const auto math = display_math_at(body, start)) {
            for (const std::string& drawn : display_math_drawn(math->source))
                out.push_back(drawn);
            start = math->after;
            continue;
        }
        // A markdown image line is drawn as a picture or a chip, never
        // as text (render_md_image), so its alt and address are not
        // matches, and the walk skips it as the draw does.
        if (hanabi::md_image::parse_line(line)) {
            if (nl == std::string::npos) break;
            start = nl + 1;
            continue;
        }
        // A heading is painted — with its own find band — so what it
        // paints, the text without the hashes, is what may be counted.
        if (md_heading_level(line) > 0) {
            out.push_back(md_heading_text(line));
            if (nl == std::string::npos) break;
            start = nl + 1;
            continue;
        }
        if (!line.empty()) out.push_back(md_to_spans(line).visible);
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return out;
}

float MainPaneSystem::sticky_prompt_strip(UIContext<InputAction>& ctx,
                                          Entity& parent, AppComponent& app,
                                          Pane& pane,
                                          const model::TranscriptLedger& led,
                                          float ledgerOriginY, float scrollY,
                                          float listTop, float gutter,
                                          float colW) {
    if (!Settings::get().get_pin_prompt_at_top() || led.rows() == 0 ||
        colW < 80.0f)
        return 0.0f;
    const float top = scrollY - ledgerOriginY;
    const model::StickyPrompt* prompt =
        pane.stickyPromptMemo.governing(led.visible_row_at(top));
    if (prompt == nullptr || prompt->row >= led.rows()) return 0.0f;
    // The prompt itself is still on screen, at least in part. A strip
    // repeating it would be a second header for a thing the reader can
    // already see, so the strip only exists in the gap it fills.
    if (led.geom(prompt->row).hidden ||
        led.top_of(prompt->row) + led.geom(prompt->row).total() > top + 0.5f)
        return 0.0f;

    constexpr float kStripH = 32.0f;
    const int paneIndex = pane_index(app, pane);
    const std::string suffix =
        paneIndex == 0 ? "" : "_" + std::to_string(paneIndex + 1);
    const std::string label = "Prompt  \xc2\xb7  " + prompt->label;
    auto strip = button(ctx, mk(parent, 7490),
        ComponentConfig{}.with_label(label)
            .with_size(ComponentSize{pixels(colW), pixels(kStripH)})
            .with_absolute_position()
            .with_translate(gutter, listTop + 6.0f)
            .with_text_inset(10.0f, 0.0f)
            .with_custom_background(theme::header())
            .with_custom_hover_bg(theme::hover_over(theme::header()))
            .with_border(theme::border(), pixels(1.0f))
            .with_corner_radius(hanabi::surface::kMenuCorner)
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_render_layer(8)
            .with_debug_name("sticky_prompt" + suffix));
    hanabi::a11y::set_name(strip.ent(),
                           "Go to this turn's prompt: " + prompt->label);
    if (strip) pane.stickyScrollPending = *prompt;
    return kStripH + 6.0f;
}

void MainPaneSystem::find_bar(UIContext<InputAction>& ctx, Entity& parent,
              AppComponent& app, Pane& pane, float paneW, int matchCount,
              const find_ops::Query& q, float topOffset) {
    constexpr float kInputW = 176.0f;
    constexpr float kTallyW = 76.0f;
    constexpr float kButtonW = 26.0f;
    constexpr float kBarW = 8.0f + kInputW + 6.0f + kTallyW +
                            kButtonW * 2.0f + 4.0f + kButtonW + 6.0f;
    constexpr float kBarH = 38.0f;
    const float bx = std::max(12.0f, paneW - kBarW - 18.0f);
    auto bar = div(ctx, mk(parent, 7500),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(kBarW), pixels(kBarH)})
            .with_absolute_position()
            .with_translate(bx, 52.0f + topOffset)
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.right = pixels(6), .left = pixels(8)})
            .with_custom_background(theme::panel_bg())
            .with_border(theme::border(), pixels(1.0f))
            .with_corner_radius(hanabi::surface::kMenuCorner)
            .with_render_layer(9)
            .with_debug_name("find_bar"));

    ctx.theme.secondary = theme::over(theme::panel_bg_2(),
                                      theme::panel_bg());
    ctx.theme.surface = ctx.theme.secondary;
    ctx.theme.font = theme::text_primary();
    // Re-asserted, not inherited: ctx.theme is one global struct read at
    // render time, so whatever the sidebar left in font_muted is what this
    // pane's muted text gets (gap #90).
    ctx.theme.font_muted = theme::text_faint();
    // No padding on the field: text_input's own inner element is sized to
    // the element's OUTER width, so any padding here makes the child wider
    // than the content box it sits in and afterhours warns every frame
    // (and warns is the good case — it also re-solves the layout). The
    // inset comes from the bar's padding instead.
    auto findField = hanabi::ui::edged_text_input(
        ctx, mk(bar.ent(), 1), pane.findQuery,
        hanabi::surface::field(kInputW, 9, 28.0f)
            .with_font_size(theme::type::chrome_points(theme::type::INPUT_PT)), "find_input",
        // The input face at 12. Half the field's height was raw 14,
        // which drew 10.9pt and never moved with anything.
        theme::type::chrome_points(theme::type::INPUT_PT));
    if (pane.findFocusPending) {
        pane.findFocusPending = false;
        ctx.set_focus(focusable_field(findField.ent()), afterhours::ui::FocusSource::Grab);
    }
    // Enter steps to the next match, Shift+Enter to the previous one,
    // through the same step Cmd+G and the chevrons use. The activation
    // router gives find's Enter to nobody, so the bar reads it itself
    // while its own field holds the caret.
    if (findField.ent().has<afterhours::text_input::HasTextInputState>() &&
        findField.ent().get<afterhours::text_input::HasTextInputState>().is_focused &&
        hanabi::keys::pressed(hanabi::keys::kEnter))
        apply_find_step(pane, hanabi::keys::shift_down()
                                  ? hanabi::find_nav::Step::Prev
                                  : hanabi::find_nav::Step::Next);

    // "3 of 12" over the rows this pane holds. A zero says "none loaded"
    // while older history is still behind them and "no matches" only once
    // the thread is whole (find_operators.h).
    const std::string tally = find_ops::tally_label(
        q, !pane.findQuery.empty(), pane.findIndex, matchCount,
        pane.hasMoreOlder);
    auto tallyRow = div(
        ctx, mk(bar.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(kTallyW), pixels(16)})
            .with_margin(Margin{.left = pixels(6)})
            .with_padding(Padding{.left = pixels(afterhours::ui::kTextInset)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_render_layer(9)
            .with_roundness(0.0f)
            .with_debug_name("find_tally"));
    hanabi::a11y::set_name(tallyRow.ent(), tally);
    numeric_text::render(ctx, tallyRow.ent(), tally, 16.0f,
                         theme::text_faint(), theme::type::CHROME_BODY_PT,
                         false, afterhours::colors::FontWeight::Regular,
                         kTallyW - afterhours::ui::kTextInset, false, 9);

    const bool navigable = matchCount > 0;
    auto step = [&](int id, bool up) {
        auto b = button(ctx, mk(bar.ent(), id),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(kButtonW), pixels(kButtonW)})
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_render_layer(9)
                .with_on_draw_fg([up, navigable](RectangleType r) {
                    // A chevron, drawn rather than typed: the font has no
                    // triangles (gap #48). Up = previous match.
                    const theme::Color c = navigable
                                               ? theme::text_secondary()
                                               : theme::text_faint();
                    const float cx = r.x + r.width * 0.5f;
                    const float cy = r.y + r.height * 0.5f;
                    const float h = 3.2f;
                    if (up)
                        afterhours::draw_triangle(
                            afterhours::vec2{cx, cy - h},
                            afterhours::vec2{cx + h, cy + h},
                            afterhours::vec2{cx - h, cy + h}, c);
                    else
                        afterhours::draw_triangle(
                            afterhours::vec2{cx - h, cy - h},
                            afterhours::vec2{cx + h, cy - h},
                            afterhours::vec2{cx, cy + h}, c);
                })
                .with_debug_name(up ? "find_prev" : "find_next"));
        hanabi::a11y::set_name(b.ent(), up ? "Previous match"
                                           : "Next match");
        if (b && navigable) {
            apply_find_step(pane, up ? hanabi::find_nav::Step::Prev
                                     : hanabi::find_nav::Step::Next);
        }
    };
    step(3, true);
    step(4, false);

    auto close = button(ctx, mk(bar.ent(), 5),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(kButtonW), pixels(kButtonW)})
            .with_margin(Margin{.left = pixels(4)})
            .with_custom_background(theme::panel_bg_2())
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(hanabi::surface::kControlCorner)
            .with_render_layer(9)
            .with_on_draw_fg(hanabi::icons::draw_fg(
                "close", "\xc3\x97", theme::text_secondary(), 12.0f))
            .with_debug_name("find_close"));
    if (close) {
        pane.findOpen = false;
        pane.findIndex = 0;
        pane.findCurrent = {};
        app.refocusComposer = true;
    }

    // An operator we do not have would otherwise vanish into the plain
    // text and quietly widen the search — the query would say one thing
    // and the tally another. Say so instead, under the bar so the row's
    // fixed width is untouched.
    //
    // The same slot carries what the tally can't: the history behind the
    // loaded rows wasn't searched, whether the count above found some of
    // the query or none of it (docs/SEARCH.md S9). That caveat used to be
    // a faint line the reader could do nothing with from here -- the
    // control that settles it sits at the top of the transcript, which is
    // exactly where somebody mid-search isn't. The panel borrows that
    // control's own request instead of growing a second paging path, so
    // the anchor, the failure banner and the one-fetch-at-a-time rule are
    // the transcript's, unchanged. While the page is in flight the panel
    // says so and offers nothing to press twice.
    float underBarH = 0.0f;
    const float underBarY = 52.0f + topOffset + kBarH + 4.0f;
    if (q.invalid) {
        underBarH = 16.0f;
        div(ctx, mk(parent, 7501),
            ComponentConfig(find_ops::kHint)
                .with_size(ComponentSize{pixels(kBarW), pixels(16)})
                .with_absolute_position()
                .with_translate(bx, underBarY)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
                .with_alignment(TextAlignment::Left)
                .with_render_layer(9)
                .with_debug_name("find_hint"));
    } else if (const auto history = find_ops::history_note(
                   q, pane.hasMoreOlder,
                   pane.loadingOlder || pane.requestLoadOlder);
               history != find_ops::History::None) {
        constexpr float kPanelH = 32.0f;
        constexpr float kLoadW = 92.0f;
        underBarH = kPanelH;
        auto panel = div(ctx, mk(parent, 7501),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kBarW), pixels(kPanelH)})
                .with_absolute_position()
                .with_translate(bx, underBarY)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(6),
                                      .left = pixels(10)})
                .with_custom_background(theme::panel_bg())
                .with_border(theme::border(), pixels(1.0f))
                .with_corner_radius(hanabi::surface::kMenuCorner)
                .with_render_layer(9)
                .with_debug_name("find_elsewhere"));
        const bool paging = history == find_ops::History::Loading;
        const char* note = paging ? find_ops::kLoadingHistoryNote
                                  : find_ops::kElsewhereNote;
        auto text = div(ctx, mk(panel.ent(), 1),
            ComponentConfig{}
                .with_label(note)
                .with_size(ComponentSize{
                    pixels(kBarW - 16.0f - (paging ? 0.0f : kLoadW + 6.0f)),
                    pixels(16)})
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
                .with_alignment(TextAlignment::Left)
                .with_render_layer(9)
                .with_roundness(0.0f)
                .with_debug_name("find_elsewhere_text"));
        hanabi::a11y::set_name(text.ent(), note, hanabi::a11y::Role::None);
        if (!paging) {
            auto load = button(ctx, mk(panel.ent(), 2),
                ComponentConfig{}.with_label("Load earlier")
                    .with_size(ComponentSize{pixels(kLoadW), pixels(24)})
                    .with_margin(Margin{.left = pixels(6)})
                    .with_text_inset(0.0f, 0.0f)
                    .with_custom_background(theme::panel_bg_2())
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(theme::message_link())
                    .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
                    .with_alignment(TextAlignment::Center)
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_render_layer(9)
                    .with_debug_name("find_load_earlier"));
            hanabi::a11y::set_name(load.ent(), "Load earlier messages");
            if (load) pane.requestLoadOlder = true;
        }
    }

    // Test-only (HANABI_FIND_AUDIT=1): the previous frame's painted bands,
    // so a script can assert the tally against the highlighting instead of
    // against a second reading of the same counting code.
    const int bands = hanabi::find_highlight::take_band_count();
    if (hanabi::test_hooks::find_audit())
        div(ctx, mk(parent, 7502),
            ComponentConfig{}
                .with_label("bands " + std::to_string(bands))
                .with_size(ComponentSize{pixels(kBarW), pixels(16)})
                .with_absolute_position()
                .with_translate(bx, underBarY + underBarH + 2.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
                .with_alignment(TextAlignment::Left)
                .with_render_layer(9)
                .with_debug_name("find_audit"));
}

void MainPaneSystem::render_pane_header(UIContext<InputAction>& ctx, Entity& parent,
                        AppComponent& app, Pane& pane, float paneW) {
    const auto& sum = pane.openSession->summary;
    const bool running = sum.state == api::ThreadState::Running;
    auto band = div(ctx, mk(parent, 40),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(40)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top = pixels(8), .right = pixels(16),
                                  .bottom = pixels(8), .left = pixels(16)})
            .with_custom_background(theme::header())
            .with_roundness(0.0f)
            .with_render_layer(2)
            .with_debug_name("pane_header_" + std::to_string(pane_index(app, pane))));
    // The mark beside the title, only where there's something to
    // report. An idle thread used to wear a grey square in a 16pt
    // slot that pushed every title 27pt right of the band's edge,
    // and a working one wore a blue arc spinner -- or, under Faces, a
    // face the reference never puts here. The catalog row speaks
    // where there is one, since it's the copy the list polls keep
    // current.
    const api::SessionSummary* catalog = app.find_summary(sum.id);
    const api::SessionSummary& status_of = catalog != nullptr ? *catalog : sum;
    const auto glyph = ecs::model::status_glyph(status_of);
    const auto mark = hanabi::transcript_chrome::header_mark(glyph);
    using Mark = hanabi::transcript_chrome::HeaderMark;
    const float markW = mark == Mark::None ? 0.0f
                        : mark == Mark::WorkingDot ? 7.0f
                                                   : 12.0f;
    const float markGap = mark == Mark::None ? 0.0f
                          : mark == Mark::WorkingDot ? 8.0f
                                                     : 6.0f;
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
    if (mark == Mark::Status && hanabi::status_mark::faces_on())
        if (const auto mk3 = hanabi::faces::mark_for(
                glyph, status_of.tag == api::ThreadTag::Failed)) {
            const auto& motion = hanabi::status_mark::faces_motion();
            hanabi::status_mark::header_marks_seen()[sum.id] = {
                *mk3, hanabi::faces::plays(*mk3, motion.reduceMotion,
                                         motion.appActive,
                                         motion.windowVisible)};
        }
#endif
    if (mark != Mark::None)
        div(ctx, mk(band.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(markW), pixels(24)})
                .with_margin(Margin{.right = pixels(markGap)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([mark, glyph,
                                  failed = status_of.tag == api::ThreadTag::Failed](RectangleType rc) {
                    if (mark == Mark::WorkingDot) {
                        afterhours::draw_circle_v(
                            {rc.x + rc.width * 0.5f, rc.y + rc.height * 0.5f},
                            3.5f, theme::warning());
                        return;
                    }
                    hanabi::status_mark::draw(rc, glyph, theme::header(), failed);
                })
                .with_debug_name(mark == Mark::WorkingDot
                                     ? "pane_header_working_dot"
                                     : "pane_header_mark"));
    const float workingW = running
        ? theme::text_px("Working", theme::type::CHROME_BODY) + 16.0f
        : 0.0f;
    const float actionsW =
        24.0f * 4.0f + 8.0f * 3.0f + (running ? workingW + 8.0f : 0.0f);
    const std::string headerTitle = fmtutil::display_title(sum.title);
    ComponentConfig titleCfg = hanabi::ui::built_config(ComponentConfig{}
            .with_label(headerTitle)
            .with_size(ComponentSize{
                pixels(std::max(0.0f, paneW - 32.0f - markW - markGap - actionsW)), pixels(24)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg()
            .with_custom_text_color(theme::color::to_color(theme::roles().header_ink))
            .with_font_size(theme::type::CHROME_BODY)
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("pane_header_title"));
    // The same picture the row and tab drew, so opening a chat
    // doesn't turn its name back into a diamond. The renderer's own
    // ellipsis prices inline boxes, so a narrow pane still cuts the
    // title in the right place.
    hanabi::title_emoji::apply(
        titleCfg, headerTitle,
        theme::color::to_color(theme::roles().header_ink),
        theme::type::EMPHASIS);
    div(ctx, mk(band.ent(), 2), titleCfg);
    if (running)
        div(ctx, mk(band.ent(), 3),
            ComponentConfig{}
                .with_label("Working")
                .with_size(ComponentSize{pixels(workingW), pixels(19)})
                .with_margin(Margin{.right = pixels(8)})
                .with_text_inset(0.0f, 0.0f)
                .with_custom_background(theme::over_opacity(
                    theme::roles().canvas, theme::header(), 0.40))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_corner_radius(9.5f)
                .with_debug_name("pane_header_working"));
    const auto action = [&](int id, const char* icon, const char* dbg,
                            const char* name) {
        auto btn = button(ctx, mk(band.ent(), id),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(24), pixels(24)})
                .with_margin(Margin{.left = pixels(id == 4 ? 0.0f : 8.0f)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::header()))
                .with_corner_radius(6.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_on_draw_fg([id, icon](RectangleType r) {
                    const theme::Color ink =
                        theme::color::to_color(theme::roles().header_icon);
                    const float cx = r.x + r.width * 0.5f;
                    const float cy = r.y + r.height * 0.5f;
                    if (id == 5) {
                        // A chain link: two capsule outlines on the
                        // diagonal, overlapping where they meet. Two
                        // plain rings read as a nodes glyph, which is
                        // a different promise from copying a link.
                        const float d = 0.7071f;
                        const auto capsule = [&](float mx, float my) {
                            const float r = 2.7f, half = 2.4f, t = 1.5f;
                            const float ax = mx - d * half, ay = my + d * half;
                            const float bx = mx + d * half, by = my - d * half;
                            afterhours::draw_line_ex({ax + d * r, ay + d * r},
                                                     {bx + d * r, by + d * r}, t, ink);
                            afterhours::draw_line_ex({ax - d * r, ay - d * r},
                                                     {bx - d * r, by - d * r}, t, ink);
                            afterhours::draw_ring_segment(ax, ay, r - t, r, 45.0f, 225.0f, 16, ink);
                            afterhours::draw_ring_segment(bx, by, r - t, r, 225.0f, 405.0f, 16, ink);
                        };
                        capsule(cx - 2.6f, cy + 2.6f);
                        capsule(cx + 2.6f, cy - 2.6f);
                    } else if (id == 6) {
                        for (float dx : {-5.0f, 0.0f, 5.0f})
                            afterhours::draw_circle_v({cx + dx, cy}, 1.3f, ink);
                    } else if (id == 7) {  // to the start
                        afterhours::draw_line_ex({cx - 6.0f, cy - 6.0f},
                                                 {cx + 6.0f, cy - 6.0f}, 1.1f, ink);
                        afterhours::draw_line_ex({cx, cy + 6.5f}, {cx, cy - 3.0f}, 1.1f, ink);
                        afterhours::draw_line_ex({cx - 3.5f, cy + 0.5f}, {cx, cy - 3.0f}, 1.1f, ink);
                        afterhours::draw_line_ex({cx + 3.5f, cy + 0.5f}, {cx, cy - 3.0f}, 1.1f, ink);
                    } else {
                        hanabi::icons::draw_at(icon, cx, cy, 14.0f, ink);
                    }
                })
                .with_debug_name(dbg));
        hanabi::a11y::set_name(btn.ent(), name);
        return btn;
    };
    if (action(4, "search", "pane_header_search", "Search in thread"))
        pane.findOpen = true;
    // Four actions, the reference's four. The Companion keeps its
    // command, its menu row and its composer chip; a fifth layers
    // glyph here crowded the icon row 31pt early at every width.
    if (action(5, "network", "pane_header_link", "Copy link"))
        hanabi::clipboard::set_text(link_url(app, sum.id));
    if (action(6, "sliders", "pane_header_menu", "Thread menu")) {
        app.rowMenuOpen = true;
        app.rowMenuSessionId = sum.id;
        app.rowMenuX = ctx.mouse.pos.x;
        app.rowMenuY = ctx.mouse.pos.y;
    }
    if (action(7, "", "pane_header_jump", "Jump to start")) {
        pane.scrollTopPending = true;
        seeded_latch(model::pane_states().touch(
            view_key(app, pane, sum.id))).follow = false;
    }
}



float MainPaneSystem::side_chat_bar(UIContext<InputAction>& ctx, Entity& parent,
                                    AppComponent& app, Pane& pane, float paneW) {
    const std::string id = pane.openSession->summary.id;
    const int paneIndex = pane_index(app, pane);
    const auto visible_pane = [&](const std::string& want) {
        for (std::size_t i = 0; i < app.active_pane_count(); ++i)
            if (app.panes[i].selectedId == want) return static_cast<int>(i);
        return -1;
    };
    const auto band = [&](float height, const char* name, int entity = 7510) {
        auto bar = div(ctx, mk(parent, entity),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(paneW), pixels(height)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(4), .right = pixels(16),
                                      .bottom = pixels(4), .left = pixels(16)})
                .with_custom_background(theme::header())
                .with_roundness(0.0f)
                .with_render_layer(2)
                .with_on_draw_fg([](RectangleType r) {
                    afterhours::draw_rectangle(
                        {r.x, r.y + r.height - 1.0f, r.width, 1.0f},
                        theme::hairline_on(theme::header()));
                })
                .with_debug_name(name));
        return bar;
    };

    float total = 0.0f;
    if (const api::side_chats::Record* held = app.side_chat(id);
        held != nullptr) {
        const std::string parentId = held->parent;
        const auto exchange =
            api::side_chats::latest_exchange(pane.openSession->messages);
        const api::SessionSummary* row = app.find_summary(id);
        const bool running =
            app.sending_for(id) ||
            (row != nullptr ? row->state == api::ThreadState::Running
                            : pane.openSession->summary.state ==
                                  api::ThreadState::Running);
        // Not while it's still answering. The transcript can hold a
        // partial reply beside a live run, and quoting half an answer
        // as the result is worse than making the reader wait a moment.
        const bool ready = exchange.has_value() && !running;
        constexpr float kBarH = 40.0f;
        constexpr float kAddW = 108.0f;
        constexpr float kKeepW = 122.0f;
        auto bar = band(kBarH, "side_chat_bar");
        auto line = div(ctx, mk(bar.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(paneW - 32.0f), pixels(32)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("side_chat_line"));
        const std::string said =
            ready ? "Side chat \xc2\xb7 hidden"
            : running ? "Side chat \xc2\xb7 answering\xe2\x80\xa6"
                      : "Side chat \xc2\xb7 no answer yet";
        div(ctx, mk(line.ent(), 1),
            ComponentConfig{}
                .with_label(said)
                .with_size(ComponentSize{pixels(std::max(
                    40.0f, paneW - 32.0f - kAddW - kKeepW - 16.0f)), pixels(20)})
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("side_chat_label"));
        hanabi::control::State keepState;
        auto keepCfg = hanabi::surface::action_button(kKeepW, false, 2, keepState);
        keepCfg.with_size(ComponentSize{pixels(kKeepW), pixels(28)});
        const bool keep = button(ctx, mk(line.ent(), 2),
            keepCfg.with_label("Keep as thread")
                .with_margin(Margin{.left = pixels(8)})
                .with_font_size(theme::type::SM)
                .with_justify_content(JustifyContent::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_debug_name("side_chat_keep"));
        hanabi::control::State addState;
        addState.disabled = !ready;
        auto addCfg = hanabi::surface::action_button(kAddW, true, 2, addState);
        addCfg.with_size(ComponentSize{pixels(kAddW), pixels(28)});
        const bool add = button(ctx, mk(line.ent(), 3),
            addCfg.with_label("Add to chat")
                .with_margin(Margin{.left = pixels(8)})
                .with_font_size(theme::type::SM)
                .with_justify_content(JustifyContent::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_debug_name("side_chat_add"));
        if (keep) {
            app.keep_side_chat(id);
            api::disk_cache::save_side_chats(app.sideChats);
            app.requestListRefresh = true;
            app.raise_toast("Kept as a thread", "",
                            AppComponent::ToastUndo::None);
        }
        if (add && ready) {
            // Into the parent's draft and nowhere else. Nothing is
            // sent: the quote lands after whatever was already typed,
            // and a draft this launch hasn't read yet is read first so
            // the answer can't replace words saved from the last one.
            auto& state =
                model::pane_states().touch(model::pane_key(0, parentId));
            const std::string persisted =
                model::persisted_reply_key(0, parentId);
            if (!state.replyDraftLoaded) {
                const api::disk_cache::Draft saved =
                    api::disk_cache::load_draft_state(persisted);
                if (state.replyDraft.empty()) state.replyDraft = saved.text;
                if (state.attachments.empty())
                    state.attachments = saved.attachments;
                state.replyDraftLoaded = true;
            }
            state.replyDraft =
                api::side_chats::appended(state.replyDraft, *exchange);
            state.persistedReplyDraft = state.replyDraft;
            state.persistedAttachments = state.attachments;
            api::disk_cache::save_draft_state_async(
                persisted,
                api::disk_cache::Draft{state.replyDraft, state.attachments});
            if (const int at = visible_pane(parentId); at >= 0) {
                app.focusedPane = at;
            } else {
                app.focusedPane = paneIndex;
                app.requestSplitOpen = parentId;
                app.requestSplitOpenKeepsFocus = false;
            }
            app.view = SmartView::Chat;
            app.request_composer_focus();
        }
        total += kBarH;
    }

    const std::vector<api::side_chats::Record> children =
        api::side_chats::for_parent(app.sideChats, id);
    if (children.empty()) return total;
    // The parent is where a hidden child stays reachable, and a side
    // chat can be a parent itself, so this runs under its own bar
    // rather than instead of it. Chips wrap
    // onto as many lines as they need rather than dropping the oldest,
    // because a side chat no surface names is a fork the reader lost.
    constexpr float kLabelW = 86.0f;
    constexpr float kChipW = 196.0f;
    const float room = std::max(kChipW, paneW - 32.0f - kLabelW);
    const std::size_t perRow =
        std::max<std::size_t>(1, static_cast<std::size_t>(room / (kChipW + 8.0f)));
    const std::size_t rows = (children.size() + perRow - 1) / perRow;
    const std::size_t widest = std::min(children.size(), perRow);
    const float chipW = std::min(
        360.0f, std::max(kChipW, (room - 8.0f * static_cast<float>(widest - 1)) /
                                      static_cast<float>(widest)));
    const float barH = static_cast<float>(rows) * 32.0f + 8.0f;
    auto bar = band(barH, "side_chats_bar", 7511);
    for (std::size_t r = 0; r < rows; ++r) {
        auto line = div(ctx, mk(bar.ent(), static_cast<int>(r) + 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(paneW - 32.0f), pixels(32)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("side_chats_line"));
        div(ctx, mk(line.ent(), 1),
            ComponentConfig{}
                .with_label(r == 0 ? "Side chats" : "")
                .with_size(ComponentSize{pixels(kLabelW), pixels(20)})
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("side_chats_label"));
        for (std::size_t c = 0; c < perRow; ++c) {
            const std::size_t at = r * perRow + c;
            if (at >= children.size()) break;
            const std::string child = children[at].child;
            const api::SessionSummary* row = app.find_summary(child);
            std::string title = row != nullptr && !row->title.empty()
                                    ? fmtutil::display_title(row->title)
                                    : "Side chat";
            for (const Pane& open : app.panes)
                if (open.openSession &&
                    open.openSession->summary.id == child &&
                    !open.openSession->summary.title.empty())
                    title = fmtutil::display_title(
                        open.openSession->summary.title);
            // What it needs, on the chip itself. A hidden thread asking
            // a question shouldn't have to be opened to say so.
            if (row != nullptr && (row->asking ||
                                   row->tag == api::ThreadTag::Blocked ||
                                   row->tag == api::ThreadTag::Waiting))
                title += " \xc2\xb7 needs you";
            else if (app.sending_for(child) ||
                     (row != nullptr &&
                      row->state == api::ThreadState::Running))
                title += " \xc2\xb7 working";
            hanabi::control::State state;
            state.selected = visible_pane(child) >= 0;
            auto cfg = hanabi::surface::action_button(chipW, false, 2, state);
            cfg.with_size(ComponentSize{pixels(chipW), pixels(28)});
            const bool open = button(ctx, mk(line.ent(), static_cast<int>(c) + 2),
                cfg.with_label(title)
                    .with_margin(Margin{.left = pixels(c == 0 ? 0.0f : 8.0f)})
                    .with_font_size(theme::type::SM)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_alignment(TextAlignment::Left)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_debug_name("side_chat_open_" + child));
            if (open) {
                if (const int shown = visible_pane(child); shown >= 0) {
                    app.focusedPane = shown;
                } else {
                    app.focusedPane = paneIndex;
                    app.requestSplitOpen = child;
                    app.requestSplitOpenKeepsFocus = false;
                }
                app.view = SmartView::Chat;
            }
        }
    }
    return total + barH;
}

}  // namespace ecs
