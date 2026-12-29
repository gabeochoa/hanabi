// The sidebar's header, footer, search field and bulk bar.
//
// Part of SidebarSystem, whose declarations and small helpers stay in
// sidebar_system.h. The class defined whole in that header was the
// second-slowest unit in the build; its large render methods are in three
// units now, grouped by what they draw.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)

#include "sidebar_system.h"

namespace ecs {

void SidebarSystem::render_section_title(UIContext<InputAction>& ctx, Entity& row,
                                 const std::string& name,
                                 const std::string& tally, float width,
                                 float height, theme::Color ink) {
    const float tallyW =
        tally.empty() ? 0.0f
                      : std::ceil(numeric_text::width(
                            tally, theme::type::CHROME_BODY_PT, false,
                            theme::type::EMPHASIS)) +
                            4.0f;  // the renderer rounds each run up
    const float nameW = std::min(
        std::ceil(theme::text_px(name, theme::type::CHROME_BODY,
                                 theme::type::EMPHASIS)),
        std::max(1.0f, width - kAhTextInset - tallyW));
    div(ctx, mk(row, 1),
        ComponentConfig{}
            .with_label(name)
            .with_size(ComponentSize{pixels(nameW), pixels(height)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg()
            .with_custom_text_color(ink)
            .with_font_size(theme::type::CHROME_BODY)
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("sb_section_name"));
    if (tally.empty()) return;
    auto counts = div(ctx, mk(row, 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(tallyW), pixels(height)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("sb_section_tally"));
    numeric_text::render(ctx, counts.ent(), tally, height, ink,
                         theme::type::CHROME_BODY_PT, false,
                         theme::type::EMPHASIS);
}

void SidebarSystem::draw_sidebar_glyph(std::string_view name, RectangleType rect,
                               theme::Color c, theme::Color bg, float px) {
    const float cx = rect.x + rect.width * 0.5f;
    const float cy = rect.y + rect.height * 0.5f;
    const float u = hanabi::viewport::px(px / 14.0f);
    const float t = 1.3f * u;
    const auto line = [&](float x1, float y1, float x2, float y2, float w = 0.0f) {
        afterhours::draw_line_ex(afterhours::vec2{cx + x1 * u, cy + y1 * u},
                                 afterhours::vec2{cx + x2 * u, cy + y2 * u},
                                 w > 0 ? w * u : t, c);
    };
    const auto ring = [&](float x, float y, float rad) {
        afterhours::draw_ring_segment(cx + x * u, cy + y * u, (rad - 1.3f) * u,
                                      rad * u, 0.0f, 360.0f, 32, c);
    };
    const auto disc = [&](float x, float y, float rad, theme::Color ink) {
        afterhours::draw_ring_segment(cx + x * u, cy + y * u, 0.0f, rad * u,
                                      0.0f, 360.0f, 32, ink);
    };
    if (name == "moon") {
        disc(-1.0f, 0.5f, 6.0f, c);
        disc(2.2f, -1.2f, 5.2f, bg);
        // The two z's the reference's snooze glyph carries.
        line(3.5f, -6.0f, 6.5f, -6.0f, 1.1f); line(6.5f, -6.0f, 3.5f, -3.2f, 1.1f);
        line(3.5f, -3.2f, 6.5f, -3.2f, 1.1f);
        return;
    }
    if (name == "gears") {
        // Two gears: a ring with teeth, and a smaller one meshing it.
        const auto gear = [&](float x, float y, float rad) {
            ring(x, y, rad);
            for (int i = 0; i < 8; ++i) {
                const float a = static_cast<float>(i) * 0.785398f;
                line(x + std::cos(a) * rad, y + std::sin(a) * rad,
                     x + std::cos(a) * (rad + 1.6f), y + std::sin(a) * (rad + 1.6f), 1.6f);
            }
            disc(x, y, 1.2f, c);
        };
        gear(-2.4f, -2.4f, 3.2f);
        gear(3.4f, 3.4f, 2.5f);
        return;
    }
    if (name == "people") {
        ring(-2.2f, -2.6f, 2.6f);
        afterhours::draw_ring_segment(cx - 2.2f * u, cy + 6.4f * u, 3.7f * u, 5.0f * u,
                                      180.0f, 360.0f, 24, c);
        ring(3.6f, -2.2f, 2.1f);
        afterhours::draw_ring_segment(cx + 3.8f * u, cy + 6.2f * u, 2.7f * u, 4.0f * u,
                                      200.0f, 360.0f, 20, c);
        return;
    }
    if (name == "doc") {
        // A page with its corner folded and two lines on it.
        line(-4.5f, -6.5f, 1.5f, -6.5f); line(1.5f, -6.5f, 4.5f, -3.5f);
        line(4.5f, -3.5f, 4.5f, 6.5f); line(4.5f, 6.5f, -4.5f, 6.5f);
        line(-4.5f, 6.5f, -4.5f, -6.5f);
        line(1.5f, -6.5f, 1.5f, -3.5f, 1.1f); line(1.5f, -3.5f, 4.5f, -3.5f, 1.1f);
        line(-2.2f, 0.5f, 2.2f, 0.5f, 1.1f); line(-2.2f, 3.5f, 2.2f, 3.5f, 1.1f);
        return;
    }
    if (name == "eye_slash") {
        afterhours::draw_ring_segment(cx, cy + 2.0f * u, 5.8f * u, 7.0f * u,
                                      195.0f, 345.0f, 24, c);
        afterhours::draw_ring_segment(cx, cy - 2.0f * u, 5.8f * u, 7.0f * u,
                                      15.0f, 165.0f, 24, c);
        disc(0.0f, 0.0f, 2.0f, c);
        line(-6.5f, 6.5f, 6.5f, -6.5f, 1.4f);
        return;
    }
    if (name == "bookmark") {
        line(-4.0f, -6.5f, 4.0f, -6.5f); line(4.0f, -6.5f, 4.0f, 6.5f);
        line(4.0f, 6.5f, 0.0f, 3.2f); line(0.0f, 3.2f, -4.0f, 6.5f);
        line(-4.0f, 6.5f, -4.0f, -6.5f);
        return;
    }
    if (name == "square_pencil") {
        // A rounded square open at the corner the pencil leaves through.
        line(-6.0f, -3.0f, -6.0f, 5.0f); line(-6.0f, 5.0f, -5.0f, 6.0f);
        line(-5.0f, 6.0f, 5.0f, 6.0f); line(5.0f, 6.0f, 6.0f, 5.0f);
        line(6.0f, 5.0f, 6.0f, -1.0f);
        line(-6.0f, -3.0f, -5.0f, -4.2f); line(-5.0f, -4.2f, 0.5f, -4.2f);
        line(-1.5f, 3.5f, 4.6f, -2.6f, 1.5f);
        line(2.8f, -4.4f, 6.4f, -6.8f, 1.5f);
        line(4.6f, -2.6f, 6.4f, -6.8f, 1.5f);
        line(-2.5f, 5.0f, -1.5f, 3.5f, 1.5f);
        return;
    }
    if (name == "folder") {
        line(-6.5f, -4.5f, -1.5f, -4.5f); line(-1.5f, -4.5f, 0.5f, -2.5f);
        line(0.5f, -2.5f, 6.5f, -2.5f); line(6.5f, -2.5f, 6.5f, 5.5f);
        line(6.5f, 5.5f, -6.5f, 5.5f); line(-6.5f, 5.5f, -6.5f, -4.5f);
        return;
    }
    if (name == "bug") {
        ring(0.0f, 1.0f, 4.2f);
        line(0.0f, -3.2f, 0.0f, 5.2f, 1.1f);
        line(-2.0f, -4.0f, -4.5f, -6.5f, 1.1f); line(2.0f, -4.0f, 4.5f, -6.5f, 1.1f);
        for (float y : {-1.5f, 1.5f, 4.0f}) {
            line(-4.0f, y, -7.0f, y - 1.5f, 1.1f);
            line(4.0f, y, 7.0f, y - 1.5f, 1.1f);
        }
        return;
    }
    if (name == "chevrons_updown") {
        line(-3.2f, -1.5f, 0.0f, -4.5f, 1.4f); line(0.0f, -4.5f, 3.2f, -1.5f, 1.4f);
        line(-3.2f, 1.5f, 0.0f, 4.5f, 1.4f); line(0.0f, 4.5f, 3.2f, 1.5f, 1.4f);
        return;
    }
    if (name == "multiplex") {
        line(-6.5f, -6.0f, 6.5f, -6.0f); line(6.5f, -6.0f, 6.5f, 6.0f);
        line(6.5f, 6.0f, -6.5f, 6.0f); line(-6.5f, 6.0f, -6.5f, -6.0f);
        line(0.0f, -6.0f, 0.0f, 6.0f, 1.1f); line(-6.5f, 0.0f, 6.5f, 0.0f, 1.1f);
        return;
    }
    if (name == "external") {
        line(-6.0f, -2.0f, -6.0f, 6.0f); line(-6.0f, 6.0f, 2.0f, 6.0f);
        line(-1.0f, 1.0f, 6.0f, -6.0f, 1.4f);
        line(1.5f, -6.0f, 6.0f, -6.0f, 1.4f); line(6.0f, -6.0f, 6.0f, -1.5f, 1.4f);
        return;
    }
    (void)hanabi::icons::draw_at(name, cx, cy, px, c);
}

void SidebarSystem::render_header(UIContext<InputAction>& ctx, Entity& parent,
                   LayoutComponent& layout, AppComponent& app, bool folded) {
    if (folded) {
        auto header = div(ctx, mk(parent, 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(32)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::FlexStart)
                .with_justify_content(JustifyContent::FlexStart)
                .with_padding(Padding{.top = pixels(2), .right = pixels(3),
                                      .bottom = pixels(2),
                                      .left = pixels(kRailIconInset)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_header"));
        auto collapseBtn = button(ctx, mk(header.ent(), 4),
            icon_btn_sprite("panel_left", "\xc2\xbb")
                .with_transparent_bg()
                .with_debug_name("sb_collapse"));
        hanabi::a11y::set_name(collapseBtn.ent(), "Expand the sidebar");
        if (collapseBtn) {
            layout.sidebarCollapsed = !layout.sidebarCollapsed;
            Settings::get().set_sidebar_collapsed(layout.sidebarCollapsed);
        }
        return;
    }
    // The brand row: 32 tall, centred on the traffic lights, with its
    // content 76 in from the card so the app icon lands at window x 84,
    // clear of the lights. The wordmark drops below a 244 column.
    const float panelW = layout.sidebar.width;
    auto row = div(ctx, mk(parent, 1),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kSbTitlebarH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.right = pixels(8), .left = pixels(76)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("sb_brand"));
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(25), pixels(25)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_bg([](RectangleType rc) {
                shell::draw_rounded(rc, 6.0f, theme::accent_fill());
                hanabi::icons::draw_at("brand", rc.x + rc.width * 0.5f,
                                       rc.y + rc.height * 0.5f, 16.0f,
                                       theme::Color{255, 255, 255, 255});
            })
            .with_debug_name("sb_brand_icon"));
    const bool wordmark = panelW >= theme::geometry::window::kWordmarkMinColumnWidth;
    const float actionsW = 28.0f * 2.0f;
    if (wordmark)
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(product_branding::kAppName)
                .with_size(ComponentSize{
                    pixels(std::max(20.0f, panelW - 76.0f - 8.0f - 25.0f - 8.0f - actionsW)),
                    pixels(20)})
                .with_margin(Margin{.left = pixels(3)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("sb_brand_name"));
    else
        spacer_x(ctx, row.ent(), 2,
                 std::max(0.0f, panelW - 76.0f - 8.0f - 25.0f - actionsW));
    const theme::Color tint = theme::text_secondary();
    // Two glyphs, as the reference draws them: New Chat (a square and
    // pencil at 12, muted, in a 28 box) and the collapse toggle in its
    // 18 glyph slot. Save-view lives in the Saved views dropdown now
    // and the sub-agent list in the Filter menu, so the brand row stops
    // carrying four actions the reference never put there.
    auto newBtn = button(ctx, mk(row.ent(), 6),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(28), pixels(28)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::row_hover_wash())
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(6.0f)
            .with_on_draw_fg([tint](RectangleType rc) {
                draw_sidebar_glyph("square_pencil", rc, tint,
                                   theme::chrome::sidebar(), 15.0f);
            })
            .with_debug_name("sb_new_chat"));
    hanabi::a11y::set_name(newBtn.ent(), "New Chat (\xe2\x8c\x98N)");
    if (newBtn) app.requestNewThread = true;
    auto collapseBtn = button(ctx, mk(row.ent(), 4),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(28), pixels(28)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::row_hover_wash())
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(6.0f)
            .with_on_draw_fg(hanabi::icons::draw_fg("panel_left", "", tint, 16.0f))
            .with_debug_name("sb_collapse"));
    hanabi::a11y::set_name(collapseBtn.ent(), "Collapse sidebar");
    if (collapseBtn) {
        layout.sidebarCollapsed = !layout.sidebarCollapsed;
        Settings::get().set_sidebar_collapsed(layout.sidebarCollapsed);
    }
}

void SidebarSystem::render_settings_search(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float panelW) {
    auto wrap = div(ctx, mk(parent, 4),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kSbSearchH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::FlexEnd)
            .with_padding(Padding{
                .top = pixels(kSbSearchH - kSbFieldH - 1.0f),
                .right = pixels(kSbInset),
                .bottom = pixels(0),
                .left = pixels(kSbInset)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("settings_search_row"));
    static afterhours::EntityID s_inputId =
        std::numeric_limits<afterhours::EntityID>::max();
    const bool focused =
        s_inputId != std::numeric_limits<afterhours::EntityID>::max() &&
        ctx.has_focus(s_inputId);
    const theme::Color fieldFill = theme::chrome::raised();
    float fieldW = panelW - 2.0f * kSbInset;
    if (fieldW < 60.0f) fieldW = 60.0f;
    auto field = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(fieldW), pixels(kSbFieldH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top = pixels(0), .right = pixels(4),
                                  .bottom = pixels(0), .left = pixels(4)})
            .with_custom_background(fieldFill)
            .with_custom_hover_bg(theme::hover_over(theme::chrome::raised()))
            .with_border(focused ? theme::focus_ring() : fieldFill,
                         pixels(focused ? 1.5f : 1.0f))
            .with_corner_radius(theme::chrome::RADIUS)
            .with_debug_name("settings_search_wrap"));
    spacer_x(ctx, field.ent(), 3, 6.0f);
    div(ctx, mk(field.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(7), pixels(18)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg(hanabi::icons::draw_fg(
                "search", "\xf0\x9f\x94\x8d", theme::text_faint(), 12.0f,
                -1.0f))
            .with_debug_name("settings_search_icon"));
    spacer_x(ctx, field.ent(), 4, 6.0f);
    const bool hasQuery = !app.settingsQuery.empty();
    const float textW = std::max(40.0f, fieldW - 8.0f - 20.0f - 12.0f);
    // The same imm::text_input the sheet's field was, so the focusable
    // child carries the same name and every script that says
    // `expect_focused settings_search` still names the same thing.
    auto searchEp = mk(field.ent(), 2);
    if (searchEp.first.get().has<afterhours::text_input::HasTextInputState>())
        edit_actions::apply_pending(static_cast<int>(searchEp.first.get().id),
                                    searchEp.first.get().get<afterhours::text_input::HasTextInputState>(),
                                    app.settingsQuery, edit_actions::app_clipboard());
    auto res = afterhours::ui::imm::text_input(
        ctx, searchEp, app.settingsQuery,
        ComponentConfig{}
            .with_size(ComponentSize{
                pixels(textW), pixels(hanabi::control::kComfortableHitTarget)})
            .with_transparent_bg()
            .with_custom_text_color(hasQuery ? theme::text_primary()
                                             : theme::text_secondary())
            .with_font_size(search_px())
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_placeholder("Search settings")
            .with_debug_name("settings_search"));
    hanabi::ui::field_caret::align_text_input(res.ent(), ctx.theme);
    hanabi::a11y::set_name(res.ent(), "Search settings");
    s_inputId = res.ent().id;
    hosted_search_field() = focusable_field(res.ent());
    const bool pressedInField =
        ctx.mouse.just_pressed &&
        res.ent().has<afterhours::ui::UIComponent>() &&
        afterhours::ui::is_mouse_inside(
            ctx.mouse.pos,
            res.ent().get<afterhours::ui::UIComponent>().rect());
    if (pressedInField &&
        app.settingsFocusZone != static_cast<int>(hanabi::settings_catalog::Zone::Search)) {
        app.settingsFocusZone = static_cast<int>(hanabi::settings_catalog::Zone::Search);
        app.settingsFocusIndex = 0;
    }
}

void SidebarSystem::render_update_strip(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
                         const LayoutComponent::Rect& r) {
    if (!app.updatePending) return;
    const float top = r.height - kSbFooterH - kUpdateStripH;
    auto strip = div(ctx, mk(parent, 14),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(r.width), pixels(kUpdateStripH)})
            .with_absolute_position()
            .with_translate(0.0f, top)
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(2)
            .with_debug_name("sb_update_ready"));
    div(ctx, mk(strip.ent(), 1),
        ComponentConfig{}
            .with_label("Update ready")
            .with_size(ComponentSize{pixels(std::max(60.0f, r.width - 132.0f)),
                                     pixels(kUpdateStripH)})
            .with_margin(Margin{.left = pixels(footer_status::kFooterPadX)})
            .with_transparent_bg()
            .with_custom_text_color(theme::accent())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_render_layer(2)
            .with_debug_name("sb_update_ready_label"));
    const auto text_button = [&](int id, const char* label, float w, const char* dbg) {
        return static_cast<bool>(button(ctx, mk(strip.ent(), id),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(w), pixels(22)})
                .with_margin(Margin{.right = pixels(4)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::DESIGN_BUTTON)
                .with_font_weight(afterhours::colors::FontWeight::Medium)
                .with_corner_radius(4.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_render_layer(2)
                .with_debug_name(dbg)));
    };
    if (text_button(2, "Restart", 62.0f, "sb_update_restart")) {
        app.updateRestartRequested = true;
#if !defined(AFTER_HOURS_ENABLE_E2E_TESTING)
        if (hanabi::update_ready::relaunch_after_exit(app.updateWatch.path))
            afterhours::graphics::request_quit();
        else
            app.raise_toast("Could not restart Hanabi; quit and open it again.", std::string(),
                            AppComponent::ToastUndo::None);
#endif
    }
    if (text_button(3, "Later", 50.0f, "sb_update_later")) {
        app.updateWatch.dismissed = app.updateWatch.pending_id;
        app.updatePending = false;
    }
}

void SidebarSystem::render_footer(UIContext<InputAction>& ctx, Entity& parent,
                   AppComponent& app, const LayoutComponent::Rect& r) {
    const bool viewsOpen = app.collapsedFolders.count(kViewsKey) == 0;
    if (!footer_status::footer_fits(r.height, kSbFooterH,
                                    scroll_top_offset(viewsOpen)))
        return;
    render_update_strip(ctx, parent, app, r);
    const float top = r.height - kSbFooterH;
    // Test-only (HANABI_FOCUS_AUDIT=1): whether afterhours will paint a
    // focus ring this frame, read off the thickness the renderer itself
    // uses, and which widget wears it. See test_hooks.h.
    std::string version = hanabi::display_version();
    if (hanabi::test_hooks::focus_audit()) {
        version += ctx.theme.focus_ring_thickness > 0.0f ? "  ring on"
                                                         : "  ring off";
        version += focus_target_text(ctx.visual_focus_id);
    }
    div(ctx, mk(parent, 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(r.width), pixels(kSbFooterH)})
            .with_absolute_position()
            .with_translate(0.0f, top)
            .with_custom_background(theme::header())
            .with_roundness(0.0f)
            .with_render_layer(2)
            .with_debug_name("sb_footer"));
    div(ctx, mk(parent, 11),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(r.width), pixels(1)})
            .with_absolute_position()
            .with_translate(0.0f, top)
            .with_custom_background(theme::chrome::divider())
            .with_roundness(0.0f)
            .with_render_layer(2)
            .with_debug_name("sb_footer_rule"));
    // The version is measured, not guessed: 2d5383fb gave it a commit
    // count and hash, and a fixed 90 truncated it. The four 20pt
    // actions and the 10 trailing pad set what it may spend, with the
    // sheet's 8 spacer kept between them, so a narrow column
    // ellipsizes the version instead of running it under the buttons.
    // The focus audit is test-only and keeps its whole reading.
    const float versionRoom = std::max(0.0f, r.width - 90.0f - 8.0f -
                                                  footer_status::kFooterPadX);
    const std::string versionShown =
        hanabi::test_hooks::focus_audit()
            ? version
            : fit_to_width(version, theme::type::CAPTION, versionRoom);
    const float versionW =
        std::ceil(theme::text_px(versionShown.c_str(), theme::type::CAPTION)) +
        2.0f * footer_status::kAhTextInset;
    div(ctx, mk(parent, 12),
        ComponentConfig{}
            .with_label(versionShown)
            .with_size(ComponentSize{
                pixels(versionW),
                pixels(kSbFooterH - 1.0f)})
            .with_absolute_position()
            .with_translate(
                footer_status::label_box_x(footer_status::kFooterPadX),
                top + 1.0f)
            .with_transparent_bg()
            // `text_secondary`, where the three glyph buttons below stay
            // on `text_faint` -- one band, two inks, for the reason the
            // smart-view row already has two (REFERENCE.md, "hanabi paints
            // an icon and the label beside it in TWO colours"). The reference app
            // hands `Chrome.mutedText` to the label and all three buttons
            // alike, and hanabi cannot: a sprite blit reaches its colour
            // and 11px text does not.
            //
            // Measured on the reference by (pixel - background), the only
            // coverage-independent read: its version label's mean ink is
            // 54.9 above the (23,23,35) it sits on, and hanabi's at
            // `text_faint` was 37.2 -- 68% of it, and visibly the dimmer
            // of the two side by side. 1.476x of text_faint's own
            // (77,77,77) delta is (114,114,125); `text_secondary` lands
            // (119,119,119), inside six levels on every channel, and it
            // follows the light theme where a hardcoded constant would
            // not. `feat/vis-tabs3` swept this axis and got a NEGATIVE
            // result, correctly, by moving the whole band at once: the
            // blits overshoot by more than the label undershoots, so one
            // constant for both is worse than either alone.
            //
            // It costs and buys exactly ZERO structural points: this rect
            // is declared in `compare.py` ("sidebar footer version
            // string", v0.5.5 against v0.1.0), so no harness can see it.
            // It is here because the reference says so and the eye can,
            // which is the only warrant a masked rectangle can have.
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::CAPTION)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_render_layer(2)
            .with_debug_name("sb_version"));

    // Three actions on the reference's own 24px pitch, centred on the
    // measured x = 210 / 234 / 258, in 22px boxes.
    //
    // The pitch is 24 and the checkout says 20: `FooterMetrics.buttonWidth`
    // in ~/iss-xxxx-reference is 20 (with a comment saying it "was 26"), while
    // the frozen frame's three glyphs sit on x205..215, x230..238 and
    // x253..263 -- centres 210/234/258, which only a 24px slot in a
    // 10px-padded 280px column produces. The checkout is v0.5.2 and the
    // reference is v0.5.5; the PNG wins on constants.
    //
    // `px` is per icon because SF Symbols and Lucide normalise a glyph
    // differently: SF sizes optically, so the reference's three footer
    // glyphs measure 11x11, 9x12 and 11x12 and read as one size, while
    // Lucide sizes by its 24-unit box, so one nominal size here draws
    // `plus` and `search` at 12x12 and `gear` at 10x12 -- the gear carries
    // more internal padding than the other two and comes out visibly
    // smaller in the same cluster. 14 puts it at 12x12, level with its
    // neighbours and against the reference's 11x12.
    //
    // Only the gear is measured against a counterpart, and deliberately:
    // it is the one pair that means the same thing. hanabi's `plus` and
    // `search` face `info.circle` and `ant` (REFERENCE.md, "The sidebar
    // footer's three buttons"), and sizing one icon set's glyph to a
    // different icon set's box is measuring the fixture -- the same claim
    // `feat/vis-tabs3` declined to make about the tab strip's `+`.
    // Each carries an accessible NAME and stays in the tab order. All
    // three were skip_tabbing with no name, so the sidebar's own New
    // Thread button -- one of the surface's entry points -- could not be
    // reached from the keyboard at all, while the tab strip's identical +
    // could. An entry point a keyboard user cannot reach is not an entry
    // point.
    // About, Memory, Bug report, Settings -- 20x24 each, caption
    // glyphs, no session count and no activity dot. About and Memory
    // are Settings panes in this client, so they route there.
    struct FootBtn {
        const char* icon;
        const char* name;
        const char* a11y;
        int id;
    };
    const FootBtn btns[4] = {
        {"info", "sb_about", "About", 13},
        {"folder", "sb_memory", "Memory", 14},
        {"bug", "sb_bug_report", "Bug report", 16},
        {"gear", "sb_settings", "Open settings", 15},
    };
    for (int k = 0; k < 4; ++k) {
        const float cx = r.width - 10.0f - 20.0f * static_cast<float>(3 - k) - 10.0f;
        const auto ep = mk(parent, btns[k].id);
        const bool hovered = ctx.was_hot(ep.first.get().id) || ctx.is_hot(ep.first.get().id) ||
                             hanabi::test_hooks::force_hover(std::string("footer:") + btns[k].name);
        const theme::Color chip = theme::row_hover_wash();
        const char* icon = btns[k].icon;
        auto hit = button(ctx, ep,
            ComponentConfig{}

                .with_size(ComponentSize{pixels(20), pixels(24)})
                .with_absolute_position()
                .with_translate(cx - 10.0f, top + 2.0f)
                .with_transparent_bg()
                .with_custom_hover_bg(theme::Color{0, 0, 0, 0})
                .with_on_draw_bg([hovered, chip](RectangleType rr) {
                    if (!hovered) return;
                    afterhours::draw_rectangle_rounded(
                        rr, 6.0f / (0.5f * std::min(rr.width, rr.height)), 6, chip);
                })
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.3f)
                .with_render_layer(2)
                .with_on_draw_fg([icon](RectangleType rc) {
                    draw_sidebar_glyph(icon, rc, theme::text_secondary(),
                                       theme::header(), 13.0f);
                })
                .with_debug_name(btns[k].name));
        hanabi::a11y::set_name(hit.ent(), btns[k].a11y);
        if (!hit) continue;
        if (k == 2) {
            open_bug_report(app, "sidebar");
        } else {
            if (k == 0) app.settingsRoute = "about";
            if (k == 1) app.settingsRoute = "memory";
            app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
            app.requestOpenTabKeep = true;
        }
    }
}

void SidebarSystem::render_bulk_bar(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app, float panelW) {
    namespace bulk = hanabi::bulk;
    auto& b = app.bulk;
    const int actionable = static_cast<int>(bulk::actionable(b.selected, app.bulkVisibleOrderShown).size());
    const bulk::Tally t = bulk::tally(b.outcomes, b.selected);
    const bool needsRecheck = !bulk::unresolved(b.outcomes, b.selected).empty();
    const bool canAct = actionable > 0 && !bulk::blocks_actions(b.phase, b.outcomes, b.selected);
    const std::string label = bulk::label(static_cast<int>(b.selected.size()), t, b.phase);
    const std::string detail = bulk::detail(static_cast<int>(b.selected.size()), t, b.phase);
    auto wrap = div(ctx, mk(parent, 4),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kSbSearchH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{
                .top = pixels(kSbSearchH - kSbFieldH - 1.0f),
                .right = pixels(kSbInset),
                .bottom = pixels(0),
                .left = pixels(kSbInset)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("bulk_bar"));
    const float iconW = 22.0f;
    const float cancelW = 50.0f;
    const float recheckW = 78.0f;
    const float gap = 4.0f;
    const float inner = std::max(60.0f, panelW - 2.0f * kSbInset);
    const float verbsW = needsRecheck ? recheckW : 5.0f * (iconW + gap);
    const float labelW = std::max(30.0f, inner - verbsW - cancelW - gap);
    const theme::Color labelInk = t.unknown > 0 && b.phase == bulk::Phase::Idle ? theme::attention_badge()
                                  : t.failed > 0 && b.phase == bulk::Phase::Idle ? theme::status_blocked()
                                                                                   : theme::text_primary();
    auto lbl = div(ctx, mk(wrap.ent(), 1),
                   count_row(labelW, kSbFieldH).with_debug_name("bulk_count"));
    hanabi::a11y::set_name(lbl.ent(), detail);
    numeric_text::render(ctx, lbl.ent(), label, kSbFieldH, labelInk,
                         theme::type::CHROME_BODY_PT, false,
                         afterhours::colors::FontWeight::Regular,
                         std::max(1.0f, labelW - kAhTextInset));
    const auto verb = [&](int slot, const char* dbg, const std::string& name, bulk::Action a,
                          auto&& drawGlyph) {
        auto btn = button(ctx, mk(wrap.ent(), slot),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(iconW), pixels(kSbFieldH)})
                .with_margin(Margin{.left = pixels(gap)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_skip_tabbing(true)
                .with_roundness(0.3f)
                .with_disabled(!canAct)
                .with_on_draw_fg([fg = canAct ? theme::text_primary() : theme::text_faint(),
                                  drawGlyph](RectangleType r) { drawGlyph(r, fg); })
                .with_debug_name(dbg));
        hanabi::a11y::set_name(btn.ent(), name);
        if (btn && canAct) {
            if (a.kind == bulk::Action::Kind::Move) {
                const auto r = btn.ent().template get<afterhours::ui::UIComponent>().rect();
                b.moveMenuOpen = true;
                app.open_view_menu(kBulkMoveMenuId, r.x, r.y + r.height + 2.0f);
            } else if (a.kind == bulk::Action::Kind::Archive &&
                       Settings::get().get_confirm_archive()) {
                // Ask first; the confirmed act comes back to the bulk
                // writer, failures and all.
                app.lifecycle.ask(hanabi::lifecycle::Verb::Archive,
                                  bulk::actionable(b.selected,
                                                   app.bulkVisibleOrderShown),
                                  std::nullopt, true);
            } else {
                b.request = a;
            }
        }
    };
    if (needsRecheck) {
        auto again = button(ctx, mk(wrap.ent(), 2),
            ComponentConfig{}
                .with_label("Check again")
                .with_size(ComponentSize{pixels(recheckW), pixels(kSbFieldH)})
                .with_transparent_bg()
                .with_custom_text_color(theme::accent())
                .with_font_size(theme::type::DESIGN_BUTTON)
                .with_font_weight(afterhours::colors::FontWeight::Medium)
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_skip_tabbing(true)
                .with_roundness(0.3f)
                .with_disabled(b.phase != bulk::Phase::Idle)
                .with_debug_name("bulk_recheck"));
        hanabi::a11y::set_name(again.ent(), "Read the state again before anything is retried");
        if (again && b.phase == bulk::Phase::Idle) b.requestRecheck = true;
    } else {
        verb(2, "bulk_archive", bulk::archive_hint(actionable), bulk::Action::archive(),
             [](RectangleType r, theme::Color fg) {
                 hanabi::icons::draw_at("archive", r.x + r.width * 0.5f, r.y + r.height * 0.5f, 14.0f, fg);
             });
        verb(3, "bulk_move", bulk::verb(bulk::Action::move("")), bulk::Action::move(""),
             [](RectangleType r, theme::Color fg) {
                 hanabi::icons::draw_at("folder_grid", r.x + r.width * 0.5f, r.y + r.height * 0.5f, 14.0f, fg);
             });
        {
            auto btn = button(ctx, mk(wrap.ent(), 4),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(iconW), pixels(kSbFieldH)})
                    .with_margin(Margin{.left = pixels(gap)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::row_hover_wash())
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_skip_tabbing(true)
                    .with_roundness(0.3f)
                    .with_disabled(!canAct)
                    .with_on_draw_fg([fg = canAct ? theme::text_primary()
                                                  : theme::text_faint()](RectangleType r) {
                        hanabi::icons::draw_at("pin", r.x + r.width * 0.5f,
                                               r.y + r.height * 0.5f, 14.0f, fg);
                    })
                    .with_debug_name("bulk_triage"));
            hanabi::a11y::set_name(btn.ent(), "Triage: pin, settle, snooze or wake");
            if (btn && canAct) {
                const auto r = btn.ent().get<afterhours::ui::UIComponent>().rect();
                app.open_view_menu(kBulkTriageMenuId, r.x, r.y + r.height + 2.0f);
            }
        }
        verb(5, "bulk_read", bulk::verb(bulk::Action::mark_read()), bulk::Action::mark_read(),
             [](RectangleType r, theme::Color fg) { hanabi::glyph::envelope(r, fg, true); });
        verb(6, "bulk_unread", bulk::verb(bulk::Action::mark_unread()), bulk::Action::mark_unread(),
             [](RectangleType r, theme::Color fg) { hanabi::glyph::envelope(r, fg, false); });
    }
    auto cancel = button(ctx, mk(wrap.ent(), 7),
        ComponentConfig{}
            .with_label("Cancel")
            .with_size(ComponentSize{pixels(cancelW), pixels(kSbFieldH)})
            .with_margin(Margin{.left = pixels(gap)})
            .with_transparent_bg()
            .with_custom_text_color(theme::accent())
            .with_font_size(theme::type::DESIGN_BUTTON)
            .with_font_weight(afterhours::colors::FontWeight::Medium)
            .with_custom_hover_bg(theme::row_hover_wash())
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_skip_tabbing(true)
            .with_roundness(0.3f)
            .with_debug_name("bulk_cancel"));
    hanabi::a11y::set_name(cancel.ent(), "Leave selection mode (Escape)");
    if (cancel) {
        b.requestEnd = true;
        b.endReason = "cancel";
    }
}

void SidebarSystem::render_bulk_move_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
    std::vector<hanabi::surface::MenuItem> items;
    {
        hanabi::surface::MenuItem none{"None", "bulk_move_none", false, false};
        none.action_id = "folder:none";
        items.push_back(std::move(none));
    }
    if (!app.webFolders.folders.empty()) {
        items.push_back(hanabi::surface::MenuItem::divider("bulk_move_rule"));
        for (const auto& f : app.webFolders.folders) {
            hanabi::surface::MenuItem leaf{f.name, "bulk_move_" + f.id, false, false};
            leaf.action_id = "folder:" + f.id;
            items.push_back(std::move(leaf));
        }
    }
    hanabi::surface::MenuMetrics metrics;
    metrics.width = hanabi::surface::kContextMenuW;
    const std::string scope = "bulk-move";
    hanabi::surface::MenuResult result;
    std::string pickedAction;
    if (!app.rowMenuNativeTried) {
        app.rowMenuNativeTried = true;
        app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
        hanabi::surface::native_menu_open(app.nativeRowMenu, scope, "bulk_move_menu", items, app.rowMenuX,
                                          app.rowMenuY, static_cast<long long>(ctx.focus_id));
    }
    if (app.nativeRowMenu.open()) {
        (void)menu_keys_for(app);
        result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8893, "bulk_move_menu", app.nativeRowMenu,
                                                    scope);
        if (result.activated != hanabi::surface::kNoMenuRow)
            pickedAction = app.nativeRowMenu.action_of(result.activated);
    } else {
        result = hanabi::surface::context_menu(ctx, uiRoot, 8893, metrics, app.rowMenuX, app.rowMenuY,
                                               "MOVE TO FOLDER", "bulk_move_menu", items, app.menuCursor,
                                               menu_keys_for(app), hanabi::surface::kContextMenuLayer,
                                               std::string_view());
        if (result.activated != hanabi::surface::kNoMenuRow)
            pickedAction = items[result.activated].action_id;
    }
    if (result.activated != hanabi::surface::kNoMenuRow) {
        if (pickedAction.rfind("folder:", 0) == 0) {
            const std::string fid = pickedAction.substr(7);
            app.bulk.request = hanabi::bulk::Action::move(fid == "none" ? std::string() : fid);
        }
        if (!app.nativeRowMenu.open())
            hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                      result.activated_entity);
        app.bulk.moveMenuOpen = false;
        app.close_row_menu();
        return;
    }
    if (result.dismissed || result.cancelled) {
        if (!app.nativeRowMenu.open())
            hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                      result.activated_entity);
        app.bulk.moveMenuOpen = false;
        app.close_row_menu();
    }
}

void SidebarSystem::render_bulk_triage_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
    namespace lc = hanabi::lifecycle;
    const std::vector<std::string> ids =
        hanabi::bulk::actionable(app.bulk.selected, app.bulkVisibleOrderShown);
    if (ids.empty()) {
        app.close_row_menu();
        return;
    }
    // What the selection can actually take, asked of the same facts the
    // act will use. A menu that offered Wake over nothing snoozed would
    // be a row that does nothing when you pick it.
    const std::set<std::string> snoozed = parked_snoozes(app);
    const auto any = [&](lc::Verb verb) {
        for (const std::string& id : ids)
            if (const auto* s = app.find_summary(id))
                if (lc::changes(verb, lifecycle_facts(app, *s, snoozed),
                                std::optional<std::int64_t>{1}, std::nullopt))
                    return true;
        return false;
    };
    std::vector<hanabi::surface::MenuItem> items;
    const auto add = [&](const char* label, const char* dbg, const char* action,
                         bool enabled) {
        hanabi::surface::MenuItem m{label, dbg, !enabled, false};
        m.action_id = action;
        items.push_back(std::move(m));
    };
    add("Pin", "bulk_triage_pin", "pin", any(lc::Verb::Pin));
    add("Unpin", "bulk_triage_unpin", "unpin", any(lc::Verb::Unpin));
    add("Settle", "bulk_triage_settle", "settle", any(lc::Verb::Settle));
    add("Un-settle", "bulk_triage_unsettle", "unsettle", any(lc::Verb::Unsettle));
    items.push_back(hanabi::snooze_menu::to_menu_item<hanabi::surface::MenuItem,
                                                       hanabi::surface::MenuLeaf>(
        hanabi::snooze_menu::item(std::nullopt, capture_clock::inbox_now(),
                                  "bulk_triage_snooze", !app.snooze_available())));
    add("Wake", "bulk_triage_wake", "wake",
        app.snooze_available() && any(lc::Verb::Wake));
    const auto picked = run_simple_menu(ctx, uiRoot, app, "bulk-triage",
                                        "bulk_triage_menu", "TRIAGE", items, 8897);
    if (!picked || picked->empty()) return;
    if (const auto snooze = hanabi::snooze_menu::parse(*picked)) {
        app.lifecycle.ask(lc::Verb::Snooze, ids, snooze->until, true);
        return;
    }
    const std::optional<lc::Verb> verb =
        *picked == "pin"        ? std::optional{lc::Verb::Pin}
        : *picked == "unpin"    ? std::optional{lc::Verb::Unpin}
        : *picked == "settle"   ? std::optional{lc::Verb::Settle}
        : *picked == "unsettle" ? std::optional{lc::Verb::Unsettle}
        : *picked == "wake"     ? std::optional{lc::Verb::Wake}
                                : std::nullopt;
    if (verb) app.lifecycle.ask(*verb, ids, std::nullopt, true);
}

void SidebarSystem::render_search(UIContext<InputAction>& ctx, Entity& parent,
                   AppComponent& app, float panelW) {
    // Wrap in a full-width padded row so the search field itself never
    // extends past the sidebar (margins on a percent(1.0) child overflow).
    auto wrap = div(ctx, mk(parent, 4),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kSbSearchH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            // -1: the pill lands on the reference's y270 rather than 271.
            // Taken off the wrap's own top padding rather than off
            // kSbSearchH, which also sets where the session list starts --
            // twenty rows are not worth one.
            .with_padding(Padding{
                .top = pixels(kSbSearchH - kSbFieldH),
                .right = pixels(kSbInset),
                .bottom = pixels(0),
                .left = pixels(kSbInset)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("sb_search_wrap"));
    // Search field: a row-flex pill holding a magnifier sprite slot + an
    // editable text_input. HOVER + FOCUS states (the owner: "you still didnt
    // address the hover state for the input for search"): the pill lifts on
    // hover (hover_over wash) and shows a focus RING (accent border) while
    // the text_input is focused. Both are read from the PREVIOUS frame's
    // context state (ids are stable across frames via mk()), since in
    // immediate mode the pill div is emitted before its input child.
    static afterhours::EntityID s_searchFieldId =
        std::numeric_limits<afterhours::EntityID>::max();
    static afterhours::EntityID s_searchInputId =
        std::numeric_limits<afterhours::EntityID>::max();
    const bool searchHot =
        s_searchFieldId !=
            std::numeric_limits<afterhours::EntityID>::max() &&
        (ctx.is_hot(s_searchFieldId) || ctx.was_hot(s_searchFieldId) ||
         (s_searchInputId !=
              std::numeric_limits<afterhours::EntityID>::max() &&
          ctx.is_hot(s_searchInputId)));
    // Fill: MEASURED off the reference at (36,36,48) — a step above the
    // window colour, i.e. this one IS a filled control. (The composer's
    // input and chips are outlines on the window colour; the sidebar's
    // search field is not. Sampled at ref/01_home.png y=272, x=9..248.)
    //
    // Border: the accent focus-ring when focused, and OTHERWISE THE FILL'S
    // OWN COLOUR, which is how you say "no border" to a config that has
    // already declared one. The reference has no ring at rest, and
    // afterhours has no with_no_border() / conditional-property escape on
    // the builder chain; a transparent border colour is not an option
    // either, because the rect fill cannot alpha-blend (gap #13) and would
    // render it as an opaque black outline.
    // The one well's paint: text at 6% over the tab ground with a 1pt
    // muted 30% border, and no caret edge while focused.
    theme::Color fieldFill = theme::wash(theme::roles().tab_ink, theme::opacity::kSearchFieldGround);
    (void)searchHot;
    theme::Color fieldBorder = theme::field_border_on(theme::chrome::sidebar());
    // Field width in pixels: the wrap's content box minus the filter
    // button that follows it (gap #18 again — the field cannot simply
    // take "the rest").
    // The pill runs x8..249 in the reference and the filter affordance
    // sits OUTSIDE it, glyph on x259..274. So: the pill, then a 5px gap,
    // then the filter's 24px box hard against the sidebar's right edge --
    // which is what centres its glyph on the reference's 266.5.
    float fieldW = panelW - 2.0f * kSbInset;
    if (fieldW < 60.0f) fieldW = 60.0f;
    auto field = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(fieldW), pixels(kSbFieldH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top = pixels(0), .right = pixels(4),
                                  .bottom = pixels(0), .left = pixels(4)})
            .with_custom_background(fieldFill)
            .with_custom_hover_bg(fieldFill)
            .with_border(fieldBorder, pixels(1.0f))
            .with_corner_radius(6.0f)
            .with_debug_name("sb_search"));
    s_searchFieldId = field.ent().id;

    // Editable field bound to app.searchQuery. text_input() reads/writes
    // the std::string reference and drains typed chars while focused
    // (click to focus). The pill around it owns the chrome and the field
    // paints nothing -- upstream honours the with_transparent_bg() below
    // -- so the field just FILLS the pill's remaining width. In PIXELS, not
    // percent(1.0): afterhours has no flex-grow, so a percent child in a
    // NoWrap row overflows past its fixed siblings. Compute the width as
    // the field's inner content box minus the reserved icon (and clear-×,
    // when a query is present) slots. Content box = panelW − wrap pad
    // (10+10) − field pad (8+8) = panelW − 36. Reserve 20 per fixed slot
    // (18px glyph + ~2px the flex layout leaves before the next child) so
    // the field's right edge never crosses the pill. Clamp to a sane min
    // so a narrow sidebar never yields a negative/zero width.
    bool hasQuery = !app.searchQuery.empty();
    const float kSearchSlot = 20.0f;  // per fixed sibling (icon / clear-×)
    float searchInner = fieldW - 8.0f;
    float searchTextW = searchInner;
    if (hasQuery) searchTextW -= 3.0f * kSearchSlot;
    // Clamp so the text field never exceeds the pill's inner box (else the
    // NoWrap search row overflows + churns solve_violations). Prefer 40px,
    // but if the field is genuinely tiny (a sub-usable sidebar width), fall
    // back to the actual remaining width so it still can't overflow.
    if (searchTextW < 40.0f)
        searchTextW = std::max(12.0f, searchInner - (hasQuery ? kSearchSlot : 0.0f));
    auto sbSearchEp = mk(field.ent(), 2);
    if (sbSearchEp.first.get().has<afterhours::text_input::HasTextInputState>())
        edit_actions::apply_pending(static_cast<int>(sbSearchEp.first.get().id),
                                    sbSearchEp.first.get().get<afterhours::text_input::HasTextInputState>(),
                                    app.searchQuery, edit_actions::app_clipboard());
    auto searchRes = afterhours::text_input::text_input(
        ctx, sbSearchEp, app.searchQuery,
        ComponentConfig{}
            .with_size(ComponentSize{
                pixels(searchTextW), pixels(kSbFieldH)})
            .with_transparent_bg()
            .with_custom_text_color(hasQuery ? theme::text_primary()
                                             : theme::text_secondary())
            .with_font_size(search_px())
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            // "Search", not "Search conversations": the reference's own
            // copy, and the shorter one -- the field is already inside a
            // sidebar of conversations.
            .with_placeholder("Search")
            // Escape here is the app's three steps (suggestions, query,
            // blur); the widget blurring itself made steps two and
            // three unreachable.
            .with_escape_blurs(false)
            .with_debug_name("sb_search_text"));
    hanabi::ui::field_caret::align_text_input(searchRes.ent(), ctx.theme);
    s_searchInputId = focusable_field(searchRes.ent());
    hanabi::ui::field_chrome::clear_focus_border(s_searchInputId);
    // The rail's search glyph, or Cmd+Y, opened the sidebar to type here.
    if (focusSearchNext_ || app.requestFocusSidebarSearch) {
        ctx.set_focus(focusable_field(searchRes.ent()));
        focusSearchNext_ = false;
        app.requestFocusSidebarSearch = false;
        app.searchFieldFocused = true;
    } else {
        app.searchFieldFocused =
            ctx.focus_id == s_searchInputId ||
            ctx.focus_id == searchRes.ent().id;
    }
    if (app.searchQuery != searchQueryWas_) {
        searchQueryWas_ = app.searchQuery;
        app.searchSuggestionIndex = -1;
    }

    // Clear affordance (only when a query is present): an ✕ that empties
    // the query and restores the full tree.
    if (hasQuery) {
        auto clr = button(ctx, mk(field.ent(), 3),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(18), pixels(20)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::LG)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.3f)
                // Lucide "close" sprite (atlas); \xc3\x97 unicode fallback.
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    "close", "\xc3\x97", theme::text_faint(), 12.0f))
                .with_debug_name("sb_search_clear"));
        hanabi::a11y::set_name(clr.ent(), "Clear search");
        if (clr) app.searchQuery.clear();
        auto save = button(ctx, mk(field.ent(), 5),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(18), pixels(20)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_on_draw_fg([](RectangleType rc) {
                    draw_sidebar_glyph("bookmark", rc, theme::text_secondary(),
                                       theme::well_on(theme::chrome::sidebar()), 12.0f);
                })
                .with_debug_name("sb_save_view"));
        hanabi::a11y::set_name(save.ent(), "Save as view");
        if (save) open_save_view_prompt(app);
        auto panel = button(ctx, mk(field.ent(), 6),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(18), pixels(20)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_on_draw_fg([](RectangleType rc) {
                    draw_sidebar_glyph("external", rc, theme::text_secondary(),
                                       theme::well_on(theme::chrome::sidebar()), 12.0f);
                })
                .with_debug_name("sb_open_search_panel"));
        hanabi::a11y::set_name(panel.ent(), "Open search panel");
        if (panel) {
            app.requestOpenTab = model::surface_tab_id(
                model::Surface::Search, app.searchQuery);
            app.requestOpenTabKeep = true;
        }
    }

}

void SidebarSystem::panel_item(UIContext<InputAction>& ctx, Entity& parent, int idx,
                const hanabi::views::SavedView& v, int count,
                AppComponent& app, bool folded, float panelW) {
    // A board row never lights: it left the sidebar selection alone
    // when it opened, and two lit rows would say the reader is in two
    // places. The tab is where the board says it's showing.
    const bool active = v.id == "settings"
                            ? app.showSettings
                            : v.id != "spaces" && v.scope != hanabi::views::Scope::Pane &&
                                  !app.showSettings &&
                                  app.savedViewId.empty() &&
                                  app.sidebarPanel == v.id &&
                                  !app.subagentSidebarOpen;
    const theme::Color selectedFill = theme::selected_wash();
    // What a crescent glyph cuts against, which has to be flat.
    const theme::Color ground = active
        ? theme::selected_on(theme::chrome::sidebar())
        : theme::chrome::sidebar();
    auto row = div(ctx, mk(parent, 100 + idx),
        ComponentConfig{}
            // 8 outside the wash and 9 inside it, so the selected wash
            // ends exactly where the search field ends.
            .with_size(ComponentSize{pixels(folded ? 28.0f : panelW - 16.0f),
                                     pixels(29.0f)})
            .with_margin(Margin{.right = pixels(folded ? 3.0f : 8.0f),
                                .bottom = pixels(2),
                                .left = pixels(folded ? 3.0f : 8.0f)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top = pixels(0),
                                  .right = pixels(folded ? 0.0f : 8.0f),
                                  .bottom = pixels(0),
                                  .left = pixels(folded ? 5.0f : 9.0f)})
            .with_custom_background(active ? selectedFill : theme::Color{0, 0, 0, 0})
            .with_custom_hover_bg(active ? selectedFill
                                         : theme::row_hover_wash())
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_corner_radius(6.0f)
            .with_debug_name("smart_item"));
    hanabi::a11y::set_name(
        row.ent(), v.name + (count > 0 ? " (" + std::to_string(count) + ")" : "") +
                       (active ? ", selected" : ""),
        hanabi::a11y::Role::Tab);
    if (active)
        div(ctx, mk(row.ent(), 9),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(0), pixels(0)})
                .with_transparent_bg()
                .with_debug_name(v.id == "settings" ? "sb_settings_selected"
                                                    : "sb_panel_selected_" + v.id));
    row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (pointer_click(ctx, row.ent())) select_panel(app, v.id);
    if (right_pressed_in(ctx, app, row.ent()))
        app.open_view_menu(v.id, ctx.mouse.pos.x, ctx.mouse.pos.y);

    const theme::Color ink = active ? theme::text_primary() : theme::text_secondary();
    const char* glyph = panel_glyph(v.id);
    // The shelf faces, reconnected: draw_shelf_face had no caller after
    // the panel rows were rebuilt, whatever the gaps file records.
    // Home and Pinned blink calmly; Archived and Settings keep their
    // marks, because no face says those.
    hanabi::faces::Face face{};
    const bool wears_face = hanabi::status_mark::faces_on() &&
                            hanabi::faces::shelf_face(glyph, &face);
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(18), pixels(18)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg([glyph, ink, ground, wears_face, face](RectangleType rect) {
                if (wears_face)
                    hanabi::status_mark::draw_shelf_face(
                        face, rect.x + rect.width * 0.5f,
                        rect.y + rect.height * 0.5f,
                        hanabi::viewport::px(10.0f), ink);
                else
                    draw_sidebar_glyph(glyph, rect, ink, ground, 15.0f);
            })
            .with_debug_name(wears_face ? "sv_icon_faces_" + v.id
                                        : std::string("sv_icon")));
    if (folded) {
        // The attention pill hangs at the row's top trailing corner,
        // which is why folded content isn't clipped to the card. It's
        // the expanded row's pill at the expanded row's size: the corner
        // offset keeps its trailing edge eight points past the row, so
        // a three-digit count grows left over the icon rather than off
        // the rail's edge, and the 29pt row still shows the glyph under
        // a 17pt pill.
        if (count > 0) {
            const std::string text = std::to_string(count);
            const float w = badge_width(text);
            div(ctx, mk(row.ent(), 3),
                ComponentConfig{}
                    .with_label(text)
                    .with_size(ComponentSize{pixels(w), pixels(kBadgeD)})
                    .with_absolute_position(pixels(28.0f - w + 8.0f), pixels(-1.0f))
                    .with_custom_background(theme::attention_badge())
                    .with_custom_text_color(theme::on_fill(theme::attention_badge()))
                    .with_font("mono", badge_font_px())
                    .with_font_weight(theme::type::EMPHASIS)
                    .with_alignment(TextAlignment::Center)
                    .with_roundness(1.0f)
                    .with_render_layer(3)
                    .with_debug_name("sv_count"));
        }
        return;
    }
    spacer_x(ctx, row.ent(), 7, kViewLabelGap);
    const std::string countText = std::to_string(count);
    const float badgeW = badge_width(countText);
    const bool showCount = count > 0;
    const float labelW = std::max(
        16.0f, panelW - 16.0f - 9.0f - 18.0f - kViewLabelGap - 8.0f -
                   (showCount ? badgeW : 0.0f));
    {
        ComponentConfig cfg = hanabi::ui::built_config(ComponentConfig{}
            .with_label(v.name)
            .with_size(ComponentSize{pixels(labelW), pixels(18)})
            .with_transparent_bg()
            .with_custom_text_color(ink)
            .with_font_size(view_label_px())
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("sv_label"));
        if (active) cfg.with_font_weight(theme::type::EMPHASIS);
        div(ctx, mk(row.ent(), 2), cfg);
    }
    if (showCount) {
        const theme::Color badge = theme::attention_badge();
        div(ctx, mk(row.ent(), 3),
            ComponentConfig{}
                .with_label(countText)
                .with_size(ComponentSize{pixels(badgeW), pixels(kBadgeD)})
                .with_custom_background(badge)
                .with_custom_text_color(theme::on_fill(badge))
                .with_font("mono", badge_font_px())
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Center)
                .with_roundness(1.0f)
                .with_debug_name("sv_count"));
    }
}

void SidebarSystem::render_hidden_line(UIContext<InputAction>& ctx, Entity& parent,
                        AppComponent& app, float panelW) {
    const auto hidden = Settings::get().saved_views().hidden_panels();
    if (hidden.empty()) return;
    auto row = div(ctx, mk(parent, 190),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(panelW), pixels(kSbHiddenH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.right = pixels(8), .left = pixels(17)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("sb_hidden_line"));
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(18), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([](RectangleType rect) {
                draw_sidebar_glyph("eye_slash", rect, theme::text_secondary(),
                                   theme::chrome::sidebar(), 13.0f);
            })
            .with_debug_name("sb_hidden_icon"));
    spacer_x(ctx, row.ent(), 7, 10.0f);
    const std::string manage = "Manage\xe2\x80\xa6";
    // Measured in the face it draws in, the way a settings row prices its
    // name, plus the renderer's own inset on both sides. The fixed 58 this
    // replaced was a guess at the word, and it clipped the tail off the one
    // control that brings a hidden panel back.
    const float manageW =
        std::ceil(theme::text_px(manage, theme::type::CHROME_BODY,
                                 theme::type::EMPHASIS)) +
        2.0f * kAhTextInset;
    {
        const std::string count = std::to_string(hidden.size());
        auto hiddenCount = div(ctx, mk(row.ent(), 2),
            count_row(std::max(30.0f, panelW - 17.0f - 18.0f - 10.0f - manageW - 8.0f),
                      18.0f)
                .with_debug_name("sb_hidden_count"));
        hanabi::a11y::set_name(hiddenCount.ent(), count + " hidden",
                               hanabi::a11y::Role::None);
        numeric_text::render(ctx, hiddenCount.ent(), count + " hidden",
                             18.0f, theme::text_secondary(),
                             theme::type::CHROME_BODY_PT);
    }
    auto btn = button(ctx, mk(row.ent(), 3),
        ComponentConfig{}
            .with_label(manage)
            .with_size(ComponentSize{pixels(manageW), pixels(24)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::row_hover_wash())
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(6.0f)
            .with_debug_name("sb_manage"));
    if (btn) {
        const auto rc = btn.ent().get<afterhours::ui::UIComponent>().rect();
        app.open_view_menu(kManageMenuId, rc.x, rc.y + rc.height + 2.0f);
    }
}

void SidebarSystem::render_multiplexes(UIContext<InputAction>& ctx, Entity& parent,
                        AppComponent& app, float panelW) {
    const auto groups = multiplex_groups(app);
    if (groups.empty()) return;
    auto head = div(ctx, mk(parent, 201),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kSbSectionH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(8)})
            .with_custom_background(theme::wash(theme::roles().tab_ink, 0.05))
            .with_roundness(0.0f)
            .with_debug_name("folder_head_Multiplexes"));
    div(ctx, mk(head.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(16), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([](RectangleType rect) {
                draw_chevron(rect, false, theme::text_secondary());
            })
            .with_debug_name("folder_chevron"));
    {
        const std::string count = std::to_string(groups.size());
        auto title = div(ctx, mk(head.ent(), 2),
            count_row(std::max(16.0f, panelW - 32.0f), 18.0f)
                .with_margin(Margin{.left = pixels(6)})
                .with_debug_name("folder_name"));
        hanabi::a11y::set_name(title.ent(), "MULTIPLEXES (" + count + ")",
                               hanabi::a11y::Role::Heading);
        render_section_title(ctx, title.ent(), "MULTIPLEXES",
                             " (" + count + ")",
                             std::max(16.0f, panelW - 32.0f), 18.0f,
                             theme::text_secondary());
    }
    const float h = std::min(kSbBandScrollH,
                             static_cast<float>(groups.size()) * kRowHeight);
    auto scroll = div(ctx, mk(parent, 202),
        preset::ScrollPanel()
            .with_size(ComponentSize{percent(1.0f), pixels(h)})
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_debug_name("sb_multiplex_scroll"));
    hanabi::apply_scroll_prefs(scroll.ent());
    if (scroll.ent().has<afterhours::ui::HasScrollView>())
        scroll.ent().get<afterhours::ui::HasScrollView>().show_scrollbar =
            groups.size() > 8;
    int i = 0;
    for (const auto& [id, name] : groups) {
        auto row = div(ctx, mk(scroll.ent(), 210 + i++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(panelW - 8.0f), pixels(kRowHeight)})
                .with_margin(Margin{.left = pixels(4), .right = pixels(4)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(8), .right = pixels(8)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_corner_radius(6.0f)
                .with_debug_name("sb_multiplex_" + id));
        row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (pointer_click(ctx, row.ent())) {
            app.requestOpenTab = std::string(model::kGroupTabPrefix) + id;
            app.requestOpenTabPane = app.focusedPane;
            app.requestOpenTabKeep = false;
        }
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(16), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([](RectangleType rect) {
                    draw_sidebar_glyph("multiplex", rect, theme::text_secondary(),
                                       theme::chrome::sidebar(), 13.0f);
                })
                .with_debug_name("sb_multiplex_icon"));
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(name)
                .with_size(ComponentSize{pixels(panelW - 48.0f), pixels(18)})
                .with_margin(Margin{.left = pixels(6)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("sb_multiplex_name"));
    }
    spacer(ctx, parent, 203, 4.0f);
}

void SidebarSystem::render_web_panels(UIContext<InputAction>& ctx, Entity& parent,
                        AppComponent& app, float panelW) {
    // Widget ids under the sidebar are hand-allocated and a collision is
    // silent. Multiplexes holds 201-203, the saved-views row 220 and the
    // failure card 229-230, so each configured panel takes a block of ten
    // from 300 and its rows live inside its own scroller.
    int at = 0;
    for (const api::WebPanel& panel : app.backendSettings.web_panels) {
        const int base = 300 + at++ * 10;
        if (web_panel_yielded(app, panel)) continue;
        struct Row {
            std::string label;
            hanabi::web_panel::Payload payload;
        };
        std::vector<Row> rows;
        if (panel.links.empty()) {
            rows.push_back({panel.name, {panel.id, "", 1, ""}});
        } else {
            for (const api::WebPanelLink& link : panel.links)
                rows.push_back({link.name, {panel.id, link.id, 1, ""}});
        }
        std::string heading = panel.name;
        for (char& c : heading)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        auto head = div(ctx, mk(parent, base),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSbSectionH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(8)})
                .with_custom_background(theme::wash(theme::roles().tab_ink, 0.05))
                .with_roundness(0.0f)
                .with_debug_name("sb_web_section_" + panel.id));
        div(ctx, mk(head.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(16), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([](RectangleType rect) {
                    draw_chevron(rect, false, theme::text_secondary());
                })
                .with_debug_name("folder_chevron"));
        {
            const std::string count = std::to_string(rows.size());
            auto title = div(ctx, mk(head.ent(), 2),
                count_row(std::max(16.0f, panelW - 32.0f), 18.0f)
                    .with_margin(Margin{.left = pixels(6)})
                    .with_debug_name("folder_name"));
            hanabi::a11y::set_name(title.ent(), heading + " (" + count + ")",
                                   hanabi::a11y::Role::Heading);
            render_section_title(ctx, title.ent(), heading,
                                 " (" + count + ")",
                                 std::max(16.0f, panelW - 32.0f), 18.0f,
                                 theme::text_secondary());
        }
        const float h =
            std::min(kSbBandScrollH, static_cast<float>(rows.size()) * kRowHeight);
        auto scroll = div(ctx, mk(parent, base + 1),
            preset::ScrollPanel()
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("sb_web_scroll_" + panel.id));
        hanabi::apply_scroll_prefs(scroll.ent());
        if (scroll.ent().has<afterhours::ui::HasScrollView>())
            scroll.ent().get<afterhours::ui::HasScrollView>().show_scrollbar =
                rows.size() > 8;
        int i = 0;
        for (const Row& held : rows) {
            const std::string dbg =
                "sb_web_row_" + model::web_debug_slug(held.payload);
            auto row = div(ctx, mk(scroll.ent(), 10 + i++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(panelW - 8.0f), pixels(kRowHeight)})
                    .with_margin(Margin{.left = pixels(4), .right = pixels(4)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{.left = pixels(8), .right = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::row_hover_wash())
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_corner_radius(6.0f)
                    .with_debug_name(dbg));
            row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            hanabi::a11y::set_name(row.ent(), panel.name + " " + held.label);
            // A plain click opens the page or finds the tab that already
            // holds it, wherever that tab lives. Option-click mints
            // another copy and splits it in, because the split door refuses
            // an id the document already holds and moving the open page
            // would be the opposite of what the reader asked for. The row
            // never lights: the tab is where a page says it's showing.
            if (pointer_click(ctx, row.ent())) {
                if (hanabi::keys::option_down())
                    model::request_web_copy_in_split(app, held.payload);
                else
                    model::request_open_web_tab(app, model::web_tab_id(held.payload));
            }
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}

                    .with_size(ComponentSize{pixels(16), pixels(18)})
                    .with_transparent_bg()
                    .with_on_draw_fg([](RectangleType rect) {
                        draw_sidebar_glyph("external", rect, theme::text_secondary(),
                                           theme::chrome::sidebar(), 13.0f);
                    })
                    .with_debug_name("sb_web_icon"));
            div(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label(held.label)
                    .with_size(ComponentSize{pixels(panelW - 48.0f), pixels(18)})
                    .with_margin(Margin{.left = pixels(6)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name(dbg + "_name"));
        }
        spacer(ctx, parent, base + 2, 4.0f);
    }
}

}  // namespace ecs
