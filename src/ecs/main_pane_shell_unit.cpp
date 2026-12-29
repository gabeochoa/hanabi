// Chat welcome, the multiplex shell and pane columns.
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

void MainPaneSystem::render_chat_welcome(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app, float paneW, float paneH,
                         int paneIndex) {
    const float composerH =
        paneIndex >= 0 && paneIndex < static_cast<int>(composerHeights_.size())
            ? composerHeights_[static_cast<std::size_t>(paneIndex)]
            : 144.0f;
    const NewChatForm form = new_chat_form(paneW, paneH, composerH);
    auto page = div(ctx, mk(parent, 90),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(paneH)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("chat_welcome"));
    const api::spaces::Space* chosen = nullptr;
    for (const auto& sp : app.spaces)
        if (sp.id == app.newThreadSpaceId) chosen = &sp;
    const std::string spaceName = chosen ? chosen->name : "Personal";
    const float nameW = std::min(
        form.w - 90.0f,
        theme::text_px(spaceName, theme::type::chrome_points(16.0f),
                       theme::type::EMPHASIS) + 24.0f);
    const float pillW = 14.0f + 22.0f + 8.0f + std::max(30.0f, nameW) +
                        6.0f + 10.0f + 12.0f;
    const float pillX = (paneW - pillW) * 0.5f;
    const theme::Color pillGround = theme::header();
    auto pill = button(ctx, mk(page.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(pillW), pixels(38)})
            .with_absolute_position()
            .with_translate(pillX, form.top)
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(14), .right = pixels(12)})
            .with_custom_background(pillGround)
            .with_custom_hover_bg(theme::hover_over(pillGround))
            .with_border(theme::over_opacity(theme::roles().tab_ink,
                                             pillGround, 0.12),
                         pixels(1.0f))
            .with_corner_radius(19.0f)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_debug_name("new_chat_space_pill"));
    hanabi::a11y::set_name(pill.ent(), "Space: " + spaceName);
    const std::string emblem =
        chosen && !chosen->emoji.empty()
            ? chosen->emoji
            : spaceName.substr(0, 1);
    div(ctx, mk(pill.ent(), 1),
        ComponentConfig{}
            .with_label(emblem)
            .with_size(ComponentSize{pixels(22), pixels(22)})
            .with_custom_background(
                chosen && chosen->emoji.empty() ? theme::accent()
                : chosen                        ? theme::Color{0, 0, 0, 0}
                                                : theme::text_secondary())
            .with_custom_text_color(theme::Color{255, 255, 255, 255})
            .with_font_size(theme::type::chrome_points(
                chosen && !chosen->emoji.empty() ? 15.0f : 12.0f))
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Center)
            .with_justify_content(JustifyContent::Center)
            .with_align_items(AlignItems::Center)
            .with_corner_radius(6.0f)
            .with_debug_name("new_chat_space_emblem"));
    div(ctx, mk(pill.ent(), 2),
        ComponentConfig{}
            .with_label(spaceName)
            .with_size(ComponentSize{pixels(std::max(30.0f, nameW)), pixels(22)})
            .with_margin(Margin{.left = pixels(8)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::chrome_points(16.0f))
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("new_chat_space_name"));
    const bool pickerOpen = app.newChatSpacePickerOpen &&
                            app.newChatSpacePickerPane == paneIndex;
    div(ctx, mk(pill.ent(), 3),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(16), pixels(22)})
            .with_margin(Margin{.left = pixels(6)})
            .with_transparent_bg().with_roundness(0.0f)
            .with_on_draw_fg([pickerOpen](RectangleType r) {
                const float cx = r.x + r.width * 0.5f;
                const float cy = r.y + r.height * 0.5f;
                const float d = pickerOpen ? -3.0f : 3.0f;
                afterhours::draw_line_ex({cx - 5.0f, cy - d}, {cx, cy + d},
                                         1.6f, theme::text_secondary());
                afterhours::draw_line_ex({cx, cy + d}, {cx + 5.0f, cy - d},
                                         1.6f, theme::text_secondary());
            })
            .with_debug_name("new_chat_space_chevron"));
    if (pill) {
        app.newChatSpacePickerOpen = !pickerOpen;
        app.newChatSpacePickerPane = paneIndex;
        if (app.newChatSpacePickerOpen) app.newChatSpaceQuery.clear();
    }
    if (form.sharing) {
        const std::string sharing =
            chosen ? "Shared with members" : "Only you";
        const float sharingW =
            theme::text_px(sharing, theme::type::chrome_points(12.0f),
                           theme::type::EMPHASIS) + 30.0f;
        auto line = div(ctx, mk(page.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(sharingW), pixels(16)})
                .with_absolute_position()
                .with_translate((paneW - sharingW) * 0.5f, form.top + 50.0f)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("new_chat_sharing"));
        div(ctx, mk(line.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(12), pixels(12)})
                .with_transparent_bg().with_roundness(0.0f)
                .with_on_draw_fg([chosen](RectangleType r) {
                    const theme::Color ink = theme::text_secondary();
                    if (chosen) {
                        afterhours::draw_circle_v({r.x + 4.0f, r.y + 4.0f}, 2.4f, ink);
                        afterhours::draw_circle_v({r.x + 9.0f, r.y + 4.0f}, 2.4f, ink);
                        afterhours::draw_rectangle({r.x + 1.0f, r.y + 8.0f, 11.0f, 3.0f}, ink);
                    } else {
                        afterhours::draw_rectangle_lines_ex(
                            {r.x + 3.0f, r.y + 1.0f, 6.0f, 6.0f}, 1.2f, ink);
                        afterhours::draw_rectangle({r.x + 2.0f, r.y + 6.0f, 8.0f, 6.0f}, ink);
                    }
                })
                .with_debug_name("new_chat_sharing_icon"));
        div(ctx, mk(line.ent(), 2),
            ComponentConfig{}
                .with_label(sharing)
                .with_size(ComponentSize{pixels(sharingW - 18.0f), pixels(16)})
                .with_margin(Margin{.left = pixels(6)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::chrome_points(12.0f))
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("new_chat_sharing_text"));
    }
    // The name card: a radius-10 header card holding the field well,
    // at exactly the column's width. Empty keeps automatic naming.
    auto nameCard = div(ctx, mk(page.ent(), 5),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(form.w), pixels(kNewChatNameH)})
            .with_absolute_position()
            .with_translate(form.x, form.name_y)
            .with_padding(Padding{.top = pixels(10), .right = pixels(12),
                                  .bottom = pixels(18), .left = pixels(12)})
            .with_custom_background(theme::header())
            .with_border(theme::over_opacity(theme::resolved().text_secondary,
                                             theme::header(), 0.25),
                         pixels(1.0f))
            .with_corner_radius(10.0f)
            .with_debug_name("new_chat_name_card"));
    hanabi::ui::edged_text_input(
        ctx, mk(nameCard.ent(), 1), app.newThreadName,
        ComponentConfig{}
            .with_size(ComponentSize{pixels(std::max(0.0f, form.w - 24.0f)),
                                     pixels(32)})
            .with_padding(Padding{.top = pixels(6), .right = pixels(8),
                                  .bottom = pixels(6), .left = pixels(8)})
            .with_custom_background(theme::canvas())
            .with_border(theme::over_opacity(theme::resolved().text_secondary,
                                             theme::canvas(), 0.25),
                         pixels(1.0f))
            .with_corner_radius(6.0f),
        "new_thread_name",
        theme::type::chrome_points(theme::type::HEADING_PT) *
            static_cast<float>(text_zoom()),
        "Thread name (optional)");
    if (form.hints) {
        const std::string sendCap =
            Settings::get().get_send_key() == hanabi::kSendKeyCmdReturn
                ? "\xe2\x8c\x98\xe2\x86\xa9"
                : "\xe2\x86\xa9";
        const std::vector<std::pair<std::string, std::string>> hints{
            {"/", "commands"}, {"@", "people and agents"}, {sendCap, "send"}};
        float hintsW = 0.0f;
        for (const auto& [cap, word] : hints)
            hintsW += std::max(22.0f, theme::text_px_mono(
                                          cap, theme::type::code_chrome_points(12.0f)) + 10.0f) +
                      5.0f + theme::text_px(word, theme::type::CHROME_BODY) + 22.0f;
        hintsW -= 14.0f;
        auto row = div(ctx, mk(page.ent(), 6),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(hintsW), pixels(20)})
                .with_absolute_position()
                .with_translate((paneW - hintsW) * 0.5f, form.hints_y)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("new_chat_hints"));
        int id = 1;
        for (const auto& [cap, word] : hints) {
            const float capW = std::max(
                22.0f, theme::text_px_mono(cap, theme::type::code_chrome_points(12.0f)) + 10.0f);
            div(ctx, mk(row.ent(), id),
                ComponentConfig{}
                    .with_label(cap)
                    .with_size(ComponentSize{pixels(capW), pixels(20)})
                    .with_margin(Margin{.left = pixels(id == 1 ? 0.0f : 14.0f)})
                    .with_custom_background(theme::keycap_fill_on(
                        theme::canvas(), theme::resolved().text_secondary))
                    .with_border(theme::keycap_border_on(
                                     theme::canvas(), theme::resolved().text_secondary),
                                 pixels(1.0f))
                    .with_custom_text_color(theme::text_secondary())
                    .with_font("mono", theme::type::code_chrome_points(12.0f))
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_corner_radius(4.0f)
                    .with_debug_name("new_chat_hint_cap"));
            div(ctx, mk(row.ent(), id + 10),
                ComponentConfig{}
                    .with_label(word)
                    .with_size(ComponentSize{
                        pixels(theme::text_px(word, theme::type::CHROME_BODY) + 8.0f),
                        pixels(20)})
                    .with_margin(Margin{.left = pixels(5)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("new_chat_hint"));
            ++id;
        }
    }
    if (!pickerOpen) return;
    // The searchable Space panel, over everything below the pill.
    std::string query = app.newChatSpaceQuery;
    std::transform(query.begin(), query.end(), query.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    std::vector<const api::spaces::Space*> shown;
    for (const auto& sp : app.spaces) {
        std::string name = sp.name;
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        if (query.empty() || name.find(query) != std::string::npos)
            shown.push_back(&sp);
        if (shown.size() >= 8) break;
    }
    const float panelW = std::min(form.w, 360.0f);
    const float panelH = 46.0f + 34.0f * (shown.size() + 1) + 8.0f;
    auto panel = div(ctx, mk(page.ent(), 20),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(panelW), pixels(panelH)})
            .with_absolute_position()
            .with_translate((paneW - panelW) * 0.5f, form.top + 44.0f)
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.top = pixels(6), .right = pixels(6),
                                  .bottom = pixels(6), .left = pixels(6)})
            .with_custom_background(theme::surface())
            .with_border(theme::hairline_on(theme::surface()), pixels(1.0f))
            .with_corner_radius(12.0f)
            .with_render_layer(12)
            .with_debug_name("new_chat_space_picker"));
    hanabi::ui::edged_text_input(
        ctx, mk(panel.ent(), 1), app.newChatSpaceQuery,
        ComponentConfig{}
            .with_size(ComponentSize{pixels(panelW - 12.0f), pixels(34)})
            .with_margin(Margin{.bottom = pixels(6)})
            .with_custom_background(theme::canvas())
            .with_border(theme::border(), pixels(1.0f))
            .with_corner_radius(8.0f)
            .with_render_layer(13),
        "new_chat_space_search", theme::type::CHROME_BODY, "Search Spaces");
    const auto pick = [&](int id, const std::string& label,
                          const std::string& spaceId, const std::string& dbg) {
        const bool selected = (spaceId.empty() && !chosen) ||
                              (chosen && chosen->id == spaceId);
        auto row = button(ctx, mk(panel.ent(), id),
            hanabi::surface::option_row(panelW - 12.0f, 34.0f, selected, 13,
                                        theme::surface())
                .with_label((selected ? "\xe2\x9c\x93  " : "    ") + label)
                .with_padding(Padding{.left = pixels(10), .right = pixels(10)})
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_debug_name(dbg));
        if (row) {
            app.newThreadSpaceId = spaceId;
            app.newChatSpacePickerOpen = false;
            app.refocusComposer = true;
        }
    };
    pick(2, "Personal", "", "new_chat_space_personal");
    int id = 3;
    for (const auto* sp : shown)
        pick(id++, sp->name, sp->id, "new_chat_space_" + sp->id);
}

void MainPaneSystem::shell_card(UIContext<InputAction>& ctx, Entity& uiRoot, int id,
                RectangleType card, float stripH, bool mini,
                bool settings, const std::string& selected) {
    // A pane draws the field in its own palette. The geometry and
    // the clock stay the window's, so a light conversation in a dark
    // window shows the same lamp in light colours rather than the
    // dark lamp under an 88% canvas wash -- that wash was the grey,
    // nearly flat body the owner was looking at. Settings is chrome
    // furniture and takes the chrome palette, whatever thread its
    // pane came from. An empty mini cell draws no field at all: the
    // stage stands behind its card.
    shell::FieldPalette palette = shell::chrome_palette();
    if (!settings && !selected.empty()) {
        const theme::PaneScope scope = pane_theme_scope(selected);
        palette = shell::active_palette();
    }
    theme::Color settingsGround = theme::color::to_color(
        theme::chrome_tokens().resolved.roles.canvas);
    settingsGround.a = static_cast<unsigned char>(std::lround(
        theme::chrome_tokens().resolved.grounds.settings * 255.0));
    const bool field = !(mini && model::is_empty_cell(selected));
    div(ctx, mk(uiRoot, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(card.width), pixels(card.height)})
            .with_absolute_position()
            .with_translate(card.x, card.y)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(0)
            .with_on_draw_bg([card, stripH, mini, settings, palette,
                              settingsGround, field](RectangleType) {
                if (!mini)
                    shell::draw_shadow(card, theme::radius::kWindowFrame,
                                       theme::shadow::kWindowCard);
                const RectangleType body{card.x, card.y + stripH, card.width,
                                         std::max(0.0f, card.height - stripH)};
                if (field) shell::draw_field(body, palette);
                if (settings && shell::backdrop_on())
                    afterhours::draw_rectangle(body, settingsGround);
            })
            .with_debug_name("shell_card_" + std::to_string(id)));
}

void MainPaneSystem::render_shell(UIContext<InputAction>& ctx, Entity& uiRoot,
                  AppComponent& app, int settingsPane) {
    const auto* layout = find_singleton<LayoutComponent>();
    if (layout == nullptr) return;
    app.companionHost = {};
    // The strip builds after this system and notes where each selected
    // tab joins its pane (shell_chrome.h); last frame's joins go now.
    shell::clear_tab_joins();
    const float outerStrip = layout->tabStripHeight;
    const float miniStrip = shell::strip_height(true);
    // Stages first, so a mini window's shadow lands on its stage and
    // not under the card beside it.
    for (const model::ShellStage& st : shellFrame_.stages) {
        const RectangleType leaf{static_cast<float>(st.leaf.x), static_cast<float>(st.leaf.y),
                                 static_cast<float>(st.leaf.width), static_cast<float>(st.leaf.height)};
        const RectangleType stage{static_cast<float>(st.stage.x), static_cast<float>(st.stage.y),
                                  static_cast<float>(st.stage.width), static_cast<float>(st.stage.height)};
        const RectangleType mini{static_cast<float>(st.mini.x), static_cast<float>(st.mini.y),
                                 static_cast<float>(st.mini.width), static_cast<float>(st.mini.height)};
        div(ctx, mk(uiRoot, 2200 + st.pane),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(leaf.width), pixels(leaf.height)})
                .with_absolute_position()
                .with_translate(leaf.x, leaf.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(0)
                .with_on_draw_bg([leaf, stage, mini](RectangleType) {
                    shell::draw_shadow(leaf, theme::radius::kWindowFrame,
                                       theme::shadow::kWindowCard);
                    afterhours::draw_rectangle(stage, theme::chrome::stage());
                    shell::draw_shadow(mini, theme::radius::kMini,
                                       theme::shadow::kMiniWindow);
                    // No bed inside the mini window. Its cells draw
                    // their own fields and everything between them --
                    // gutters, seams, the frame -- is the solid stage.
                    afterhours::draw_rectangle(mini, theme::chrome::stage());
                })
                .with_debug_name("multiplex_stage_" + std::to_string(st.pane)));
    }
    for (const model::ShellLeaf& leaf : shellFrame_.leaves) {
        const RectangleType card{static_cast<float>(leaf.rect.x), static_cast<float>(leaf.rect.y),
                                 static_cast<float>(leaf.rect.width), static_cast<float>(leaf.rect.height)};
        const float stripH = leaf.mini ? miniStrip : outerStrip;
        // The pane's own selection, which is what its transcript and
        // composer resolve from. The leaf's copy should agree, and a
        // card that disagrees paints one thread's field under
        // another thread's words.
        const std::string& shown =
            leaf.pane >= 0 && leaf.pane < static_cast<int>(app.panes.size())
                ? app.panes[static_cast<std::size_t>(leaf.pane)].selectedId
                : leaf.selected;
        if (!leaf.group_selected)
            shell_card(ctx, uiRoot, 2100 + leaf.pane, card, stripH, leaf.mini,
                       leaf.pane == settingsPane, shown);
    }
    for (const model::ShellLeaf& leaf : shellFrame_.leaves) {
        if (leaf.group_selected) continue;
        const int i = leaf.pane;
        if (i < 0 || i >= static_cast<int>(app.panes.size())) continue;
        Pane& pane = app.panes[static_cast<std::size_t>(i)];
        const RectangleType card{static_cast<float>(leaf.rect.x), static_cast<float>(leaf.rect.y),
                                 static_cast<float>(leaf.rect.width), static_cast<float>(leaf.rect.height)};
        const float stripH = leaf.mini ? miniStrip : outerStrip;
        const float ownH = i < static_cast<int>(composerHeights_.size())
                               ? composerHeights_[static_cast<std::size_t>(i)]
                               : 0.0f;
        const bool newChat = ownH > 0.0f &&
                             app.composer_target_for(i).session_id.empty();
        const float bodyH = std::max(
            0.0f, card.height - stripH - (newChat ? 0.0f : ownH));
        // The focused conversation's Companion carves its own card: a
        // side pane takes width, the stage takes height above the
        // composer, and Full Focus leaves the conversation its 380.
        // Only the focused pane carves, because only one Companion is
        // drawn -- the others are records until their thread is. A card
        // that can't hold both width floors carves nothing at all: the
        // panel presents as a sheet, and the transcript and composer
        // keep the card's full geometry behind it, still naming this
        // pane and this thread.
        float transcriptW = card.width;
        float transcriptH = bodyH;
        if (i == app.clamp_pane(app.focusedPane) && pane.openSession &&
            i != settingsPane) {
            namespace cc = companion_container;
            if (cc::Record* r = companion_open::record(app, pane.openSession->summary.id);
                r != nullptr && r->open && r->showing() != nullptr &&
                r->posture != cc::Posture::Overlay) {
                const float top = card.y + stripH;
                if (r->posture == cc::Posture::Stage) {
                    const float stageH = std::clamp(
                        cc::stage_height(r->stage_detent, bodyH, 56.0f), 56.0f,
                        std::max(56.0f, bodyH - 120.0f));
                    transcriptH = bodyH - stageH;
                    // Under the composer, which the composer loop lifts
                    // onto the stage's top edge.
                    app.companionHost = {true, card.x, top + transcriptH + ownH, card.width,
                                         stageH, pane.openSession->summary.id, i};
                } else if (cc::presents_as_sheet(r->posture, card.width)) {
                    app.companionHost = {true, 0.0f, 0.0f, 0.0f, 0.0f,
                                         pane.openSession->summary.id, i, true};
                    // The composer below is built later in this same
                    // system, so the sheet claims the keyboard now rather
                    // than a frame after it appears.
                    app.companionCovers = true;
                } else {
                    const float panelW = cc::side_width(
                        card.width, r->posture, companion_open::preferred_width(*r));
                    transcriptW = card.width - panelW;
                    app.companionHost = {true, card.x + transcriptW, top, panelW,
                                         card.height - stripH,
                                         pane.openSession->summary.id, i};
                }
            }
        }
        // Clicking anywhere in a pane focuses it, cells included.
        const auto* strip = find_singleton<TabStripComponent>();
        const bool menuOwnsPress = app.menuOpenAtFrameStart || app.rowMenuOpen ||
                                   (strip != nullptr && strip->menuOpen);
        if (ctx.mouse.just_pressed && app.focusedPane != i && !menuOwnsPress &&
            !overlay_up(app) &&
            afterhours::ui::is_mouse_inside(ctx.mouse.pos, card)) {
            app.focusedPane = i;
            app.paneFocusPending = i;
        }
        auto col = div(ctx, mk(uiRoot, 2300 + i),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(transcriptW), pixels(transcriptH)})
                .with_absolute_position()
                .with_translate(card.x, card.y + stripH)
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_overflow(Overflow::Hidden)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(1)
                .with_debug_name(i == 0 && !leaf.mini ? std::string("main_content")
                                 : leaf.mini ? "mini_pane_" + std::to_string(i)
                                 : i == 1 ? std::string("split_right")
                                          : "split_pane_" + std::to_string(i)));
        if (model::is_empty_cell(pane.selectedId)) {
            render_empty_cell(ctx, col.ent(), app, i, card.width, bodyH);
        } else if (i == settingsPane) {
            app.settingsHostX = card.x;
            app.settingsHostY = card.y + stripH;
            app.settingsHostW = card.width;
            app.settingsHostH = bodyH;
        } else {
            // A page gets the body under its navigation row, inside the
            // card, so the divider gutters beside it stay grabbable and
            // the strip keeps its title and its close button.
            if (model::is_web_panel_tab(pane.selectedId) &&
                model::resolve_web_panel_tab(app.backendSettings, pane.selectedId)
                    .ready() &&
                transcriptW > 0.0f && transcriptH > model::kWebPanelNavH)
                app.webHosts.push_back({pane.selectedId, i, card.x,
                                        card.y + stripH + model::kWebPanelNavH,
                                        transcriptW,
                                        transcriptH - model::kWebPanelNavH});
            const PaneTextScope paneText(pane_factor(leaf.mini));
            render_transcript(ctx, col.ent(), app, pane, transcriptW, transcriptH);
        }
    }
    apply_pane_nudge(app);
    // Gutters, with their grab bars. One divider at every depth.
    for (std::size_t d = 0; d < shellFrame_.dividers.size(); ++d)
        shell_divider(ctx, uiRoot, app, shellFrame_.dividers[d], static_cast<int>(d));
    // Corners, then the focus ring over the cut.
    for (const model::ShellLeaf& leaf : shellFrame_.leaves) {
        if (leaf.mini) continue;
        const RectangleType card{static_cast<float>(leaf.rect.x), static_cast<float>(leaf.rect.y),
                                 static_cast<float>(leaf.rect.width), static_cast<float>(leaf.rect.height)};
        div(ctx, mk(uiRoot, 2700 + leaf.pane),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(card.width), pixels(card.height)})
                .with_absolute_position()
                .with_translate(card.x, card.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(7)
                .with_on_draw_fg([card](RectangleType) {
                    shell::cut_corners(card, theme::radius::kWindowFrame);
                })
                .with_debug_name("shell_corners_" + std::to_string(leaf.pane)));
    }
    for (const model::ShellStage& st : shellFrame_.stages) {
        const RectangleType mini{static_cast<float>(st.mini.x), static_cast<float>(st.mini.y),
                                 static_cast<float>(st.mini.width), static_cast<float>(st.mini.height)};
        const theme::Color stage = theme::chrome::stage();
        div(ctx, mk(uiRoot, 2750 + st.pane),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(mini.width), pixels(mini.height)})
                .with_absolute_position()
                .with_translate(mini.x, mini.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(7)
                .with_on_draw_fg([mini, stage](RectangleType) {
                    shell::cut_corners(mini, theme::radius::kMini, 0xf, &stage);
                })
                .with_debug_name("mini_corners_" + std::to_string(st.pane)));
    }
    if (const model::ShellLeaf* leaf = shellFrame_.leaf_for_pane(app.focusedPane);
        leaf != nullptr && !leaf->group_selected && Settings::get().get_pane_focus_ring()) {
        const RectangleType card{static_cast<float>(leaf->rect.x), static_cast<float>(leaf->rect.y),
                                 static_cast<float>(leaf->rect.width), static_cast<float>(leaf->rect.height)};
        const float radius = leaf->mini ? theme::radius::kTile : theme::radius::kWindowFrame;
        // This pane's own stripe, resolved while its scope is up. The
        // closure below runs after every scope ended, so reading the
        // theme there gave every pane the chrome palette's blue.
        const theme::Color ringInk = [&] {
            const theme::PaneScope own = pane_theme_scope(
                leaf->pane >= 0 &&
                        leaf->pane < static_cast<int>(app.panes.size())
                    ? app.panes[static_cast<std::size_t>(leaf->pane)]
                          .selectedId
                    : leaf->selected);
            return theme::color::to_color(theme::roles().stripe);
        }();
        div(ctx, mk(uiRoot, 2790),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(card.width), pixels(card.height)})
                .with_absolute_position()
                .with_translate(card.x, card.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_on_draw_fg([card, radius, outerStrip, miniStrip,
                                  ringInk, pane = leaf->pane,
                                  mini = leaf->mini,
                                  strength = hanabi::pane_ring_strength_ratio(
                                      Settings::get().get_pane_ring_strength())](
                                     RectangleType) {
                    // The ring frames the pane BODY, below the tab
                    // strip, and it draws for a single pane too: the
                    // reference always shows where the keyboard is.
                    // Its top edge leaves the selected tab's join out
                    // (shell_chrome.h), so the tab merges into the
                    // pane instead of being cut off from it by the
                    // very line that's supposed to show focus. The
                    // strip noted that join while building this
                    // frame, after this closure was queued and
                    // before it ran.
                    const float strip = mini ? miniStrip : outerStrip;
                    shell::draw_focus_ring(
                        RectangleType{card.x, card.y + strip, card.width,
                                      std::max(0.0f, card.height - strip)},
                        radius, strength,
                        shell::tab_join_for(pane, card.y + strip), ringInk);
                })
                .with_debug_name("pane_focus_ring"));
        // Which pane the ring is on, as a name a script can wait for.
        // The ring itself keeps one name wherever it stands, so a
        // latency arm couldn't tell a pane click's paint from the
        // frame before it and named the caret instead.
        div(ctx, mk(uiRoot, 2791),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(2), pixels(2)})
                .with_absolute_position()
                .with_translate(card.x, card.y)
                .with_ignore_pointer_events()
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("pane_focused_" +
                                 std::to_string(leaf->pane)));
    }
}

void MainPaneSystem::render_empty_cell(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app, int paneIndex, float w, float h) {
    auto card = div(ctx, mk(parent, 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(std::max(0.0f, w - 20.0f)),
                                     pixels(std::max(0.0f, h - 20.0f))})
            .with_absolute_position()
            .with_translate(10.0f, 10.0f)
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_bg([](RectangleType r) {
                theme::Color fill = theme::surface();
                fill.a = static_cast<unsigned char>(std::lround(0.45 * 255.0));
                shell::draw_rounded(r, 10.0f, fill);
                theme::Color ink = theme::text_secondary();
                ink.a = static_cast<unsigned char>(std::lround(0.35 * 255.0));
                // A [5,4] dash around the card.
                for (float x = r.x + 10.0f; x < r.x + r.width - 10.0f; x += 9.0f) {
                    afterhours::draw_rectangle(RectangleType{x, r.y, 5.0f, 1.0f}, ink);
                    afterhours::draw_rectangle(RectangleType{x, r.y + r.height - 1.0f, 5.0f, 1.0f}, ink);
                }
                for (float y = r.y + 10.0f; y < r.y + r.height - 10.0f; y += 9.0f) {
                    afterhours::draw_rectangle(RectangleType{r.x, y, 1.0f, 5.0f}, ink);
                    afterhours::draw_rectangle(RectangleType{r.x + r.width - 1.0f, y, 1.0f, 5.0f}, ink);
                }
            })
            .with_debug_name("empty_cell_" + std::to_string(paneIndex)));
    div(ctx, mk(card.ent(), 1),
        ComponentConfig{}
            .with_label("Nothing here yet")
            .with_size(ComponentSize{pixels(160), pixels(20)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_alignment(TextAlignment::Center)
            .with_roundness(0.0f)
            .with_debug_name("empty_cell_label"));
    auto create = button(ctx, mk(card.ent(), 2),
        ComponentConfig{}
            .with_label("Create new chat")
            .with_size(ComponentSize{pixels(128), pixels(24)})
            .with_margin(Margin{.top = pixels(10)})
            .with_custom_background(theme::surface())
            .with_border(theme::hairline_on(theme::surface()), pixels(1.0f))
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_alignment(TextAlignment::Center)
            .with_justify_content(JustifyContent::Center)
            .with_align_items(AlignItems::Center)
            .with_corner_radius(6.0f)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_debug_name("empty_cell_create"));
    if (create) {
        app.focusedPane = paneIndex;
        app.requestNewThread = true;
    }
}

void MainPaneSystem::apply_pane_nudge(AppComponent& app) {
    if (!app.requestPaneNudge) return;
    const auto nudge = *app.requestPaneNudge;
    app.requestPaneNudge.reset();
    const model::ShellLeaf* leaf = shellFrame_.leaf_for_pane(app.focusedPane);
    if (leaf == nullptr) return;
    const model::ShellDivider* chosen = nullptr;
    const model::ShellDivider* fallback = nullptr;
    for (const auto& d : shellFrame_.dividers) {
        if (d.row != nudge.row) continue;
        const double leafLo = d.row ? leaf->rect.x : leaf->rect.y;
        const double leafHi = leafLo + (d.row ? leaf->rect.width : leaf->rect.height);
        const double gutter = d.row ? d.gutter.x : d.gutter.y;
        const double otherLo = d.row ? leaf->rect.y : leaf->rect.x;
        const double otherHi = otherLo + (d.row ? leaf->rect.height : leaf->rect.width);
        const double gLo = d.row ? d.gutter.y : d.gutter.x;
        const double gHi = gLo + (d.row ? d.gutter.height : d.gutter.width);
        if (otherHi <= gLo + 1.0 || otherLo >= gHi - 1.0) continue;
        const bool after = std::abs(gutter - leafHi) < 9.0;
        const bool before = std::abs(gutter + model::kLayoutGutter - leafLo) < 9.0;
        if (!after && !before) continue;
        if ((nudge.points > 0) == after) chosen = &d;
        else fallback = &d;
    }
    const model::ShellDivider* d = chosen != nullptr ? chosen : fallback;
    if (d == nullptr || d->pair_extent <= 1.0 || d->pair_fraction <= 0.0) return;
    const double usable = (d->row ? d->split_rect.width : d->split_rect.height) -
                          model::kLayoutGutter;
    const double floor = std::min(std::max(0.1 * usable, model::kLayoutMinPane),
                                  d->pair_extent / 2.0);
    const double first = std::clamp(d->first_extent + nudge.points, floor,
                                    d->pair_extent - floor);
    if (model::layout_resize_split(app.layoutDocument, d->split, d->index,
                                   d->pair_fraction * first / d->pair_extent)) {
        if (const auto* window = app.layoutDocument.live_window()) {
            const auto panes = model::layout_panes(*window);
            app.paneShares.clear();
            for (const auto& pane : panes)
                app.paneShares.push_back(static_cast<float>(pane.share));
            if (panes.size() == 2)
                app.splitRatio = static_cast<float>(panes.front().share);
        }
    }
}

void MainPaneSystem::shell_divider(UIContext<InputAction>& ctx, Entity& uiRoot,
                   AppComponent& app, const model::ShellDivider& d, int which) {
    const RectangleType gutter{static_cast<float>(d.gutter.x), static_cast<float>(d.gutter.y),
                               static_cast<float>(d.gutter.width), static_cast<float>(d.gutter.height)};
    const bool dragging = app.splitDragging;
    auto widget = divider(ctx, mk(uiRoot, 2600 + which), d.row ? Axis::X : Axis::Y,
        ComponentConfig{}
            .with_size(ComponentSize{pixels(gutter.width), pixels(gutter.height)})
            .with_absolute_position()
            .with_translate(gutter.x, gutter.y)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(6)
            .with_on_draw_fg([gutter, d, dragging](RectangleType) {
                shell::draw_grab(gutter, d.row, dragging);
            })
            .with_debug_name(which == 0 ? std::string("split_divider")
                                        : "split_divider_" + std::to_string(which + 1)));
    const bool down = widget.ent().template has<afterhours::ui::HasDragListener>() &&
                      widget.ent().template get<afterhours::ui::HasDragListener>().down;
    app.splitDragging = (which == 0 ? false : app.splitDragging) || down;
    if (!widget || d.pair_extent <= 1.0 || d.pair_fraction <= 0.0) return;
    // Neighbours only, floored at the larger of a tenth and 140 where
    // that fits. The document takes the fraction; the flat shares are
    // read back from it so nothing later adopts a stale row.
    const double usable = (d.row ? d.split_rect.width : d.split_rect.height) -
                          model::kLayoutGutter;
    const double floor = std::min(std::max(0.1 * usable, model::kLayoutMinPane),
                                  d.pair_extent / 2.0);
    const double first = std::clamp(d.first_extent + widget.template as<float>(),
                                    floor, d.pair_extent - floor);
    if (model::layout_resize_split(app.layoutDocument, d.split, d.index,
                                   d.pair_fraction * first / d.pair_extent)) {
        if (const auto* window = app.layoutDocument.live_window()) {
            const auto panes = model::layout_panes(*window);
            app.paneShares.clear();
            for (const auto& pane : panes)
                app.paneShares.push_back(static_cast<float>(pane.share));
            if (panes.size() == 2)
                app.splitRatio = static_cast<float>(panes.front().share);
        }
    }
}

void MainPaneSystem::pane_column(UIContext<InputAction>& ctx, Entity& parent,
                 AppComponent& app, int index, float w, float h) {
    Pane& pane = app.panes[static_cast<size_t>(index)];
    const bool focused = app.focusedPane == index;
    auto col = div(ctx, mk(parent, 10 + index),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(w), pixels(h)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(index == 0   ? std::string("split_left")
                             : index == 1 ? std::string("split_right")
                                          : "split_pane_" + std::to_string(index)));

    // Clicking anywhere in a pane focuses it. A press rather than a
    // release, and read BEFORE the pane builds, so the click that focuses
    // a pane also lands on whatever it was aimed at inside it.
    const auto* strip = find_singleton<TabStripComponent>();
    const bool menuOwnsPress = app.menuOpenAtFrameStart || app.rowMenuOpen ||
                               (strip != nullptr && strip->menuOpen);
    if (ctx.mouse.just_pressed && !focused && !menuOwnsPress &&
        !overlay_up(app) &&
        afterhours::ui::is_mouse_inside(
            ctx.mouse.pos, pane_screen_rect(app, index))) {
        app.focusedPane = index;
        app.paneFocusPending = index;
    }

    if (model::is_settings_tab(pane.selectedId)) {
        // The surface fills this pane, exactly as it fills the window
        // when there is only one: settings_system.h reads the rect.
        const RectangleType pr = pane_screen_rect(app, pane_index(app, pane));
        app.settingsHostX = pr.x;
        app.settingsHostY = pr.y;
        app.settingsHostW = w;
        app.settingsHostH = h;
    } else {
        render_transcript(ctx, col.ent(), app, pane, w, h);
    }

    // Which pane the keyboard is in. A hairline down the pane's inside
    // edge rather than a full border: two boxed panes read as two windows,
    // and the reference has no boxes anywhere in the main pane.
    if (focused) focus_edge(ctx, col.ent(), h);
}

void MainPaneSystem::new_divider(UIContext<InputAction>& ctx, Entity& parent,
                        int id, int count, float rowW) {
    const std::string label =
        std::to_string(count) +
        (count == 1 ? " new message" : " new messages");
    // The label is a real text element, not something painted in
    // on_draw_fg: drawn text never reaches the visible-text registry, so a
    // divider drawn wholesale would be invisible to every assertion about
    // it. The rule is drawn, the words are a widget.
    constexpr float kGap = 10.0f;
    const float lw = std::min(
        std::max(12.0f, rowW - 2.0f),
        numeric_text::width(label, theme::type::CHROME_BODY_PT, true));

    auto row = div(ctx, mk(parent, 8600 + id),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kNewDividerH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::FlexEnd)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("new_divider"));
    // The rule fills what the label leaves. afterhours has no flex-grow
    // (gap #18), so its width is computed rather than grown — and it is
    // sized off the COLUMN width the caller laid out, since percent() here
    // would resolve against the row and overflow it (gap #53).
    // Explicit width, NOT percent(1.0): a percent child in a NoWrap row
    // resolves against the whole row, so it would take all of it, push the
    // label out, and get silently shrunk to fit — the exact trap in gap
    // #53, which cost an hour here before the label reappeared.
    float ruleW = std::max(0.0f, rowW - lw - kGap - 2.0f);
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(ruleW), pixels(kNewDividerH)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg([](RectangleType r) {
                const float cy = r.y + r.height * 0.5f;
                afterhours::draw_line_ex(
                    afterhours::vec2{r.x, cy},
                    afterhours::vec2{r.x + r.width, cy}, 1.0f,
                    theme::highlight());
            })
            .with_debug_name("new_divider_rule"));
    auto labelRow = div(
        ctx, mk(row.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(lw + 2.0f), pixels(kNewDividerH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::FlexEnd)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("new_divider_label"));
    numeric_row(ctx, labelRow.ent(), label, kNewDividerH,
                theme::highlight(), theme::type::CHROME_BODY_PT, true, lw);
}

void MainPaneSystem::date_divider(UIContext<InputAction>& ctx, Entity& parent,
                         int id, int64_t at, float rowW) {
    const std::string label = fmtutil::day_label(at);
    if (label.empty()) {
        // Unnameable day (a stamp the C library cannot convert). The row
        // still takes its measured height — the item list already counted
        // it, and a row that silently occupies nothing shifts every spacer
        // below it.
        div(ctx, mk(parent, 8700 + id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(kDateDividerH)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("date_divider"));
        return;
    }
    constexpr float kGap = 12.0f;
    const float lw = std::min(
        std::max(12.0f, rowW - 2.0f * kGap),
        numeric_text::width(label, theme::type::CAPTION_PT, true));

    auto row = div(ctx, mk(parent, 8700 + id),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kDateDividerH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("date_divider"));
    // Explicit widths, never percent(1.0): a percent child in a NoWrap row
    // resolves against the whole row and shoves its siblings out (gap #53).
    // The label is centred, and each rule is capped so date metadata does
    // not visually divide the conversation as strongly as a run outcome.
    float ruleW = std::max(0.0f, std::min(72.0f,
                           (rowW - lw - 2.0f * kGap) * 0.5f));
    const auto rule = [&](int childId) {
        div(ctx, mk(row.ent(), childId),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(ruleW),
                                         pixels(kDateDividerH)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([](RectangleType r) {
                    const float cy = r.y + r.height * 0.5f;
                    afterhours::draw_line_ex(
                        afterhours::vec2{r.x, cy},
                        afterhours::vec2{r.x + r.width, cy}, 1.0f,
                        transcript_rule());
                })
                .with_debug_name("date_divider_rule"));
    };
    rule(1);
    auto labelRow = div(
        ctx, mk(row.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(lw + 2.0f * kGap),
                                     pixels(kDateDividerH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("date_divider_label"));
    numeric_row(ctx, labelRow.ent(), label, kDateDividerH, stamp_ink(),
                theme::type::CAPTION_PT, true, lw);
    rule(3);
}

void MainPaneSystem::run_outcome_divider(UIContext<InputAction>& ctx, Entity& parent,
                                int id, const api::Message& m, float rowW) {
    const std::string outcome = outcome_label(m);
    const theme::Color ink = outcome_is_failure(m.run_outcome)
                                 ? theme::status_blocked()
                                 : stamp_ink();
    float lw = 30.0f;
    if (auto* fm = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::ui::FontManager>())
        lw = afterhours::measure_text(fm->get_active_font(),
                                      outcome.c_str(), caption_px(12.0f),
                                      1.0f)
                 .x;
    constexpr float kGap = 8.0f;  // the reference app's HStack(spacing: 8)

    auto row = div(ctx, mk(parent, 8800 + id),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kRunOutcomeH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_margin(Margin{.top = pixels(kRunOutcomeGapTop), .bottom = pixels(kRunOutcomeGapBot)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("run_outcome_divider"));
    // Explicit widths, never percent(1.0): a percent child in a NoWrap row
    // resolves against the whole ROW and shoves its siblings out (gap #53).
    // The word is centred, so each rule takes half of what it leaves.
    lw = std::min(lw, std::max(12.0f, rowW - 2.0f * kGap));
    float ruleW = std::max(0.0f, (rowW - lw - 2.0f * kGap) * 0.5f);
    const auto rule = [&](int childId) {
        div(ctx, mk(row.ent(), childId),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(ruleW),
                                         pixels(kRunOutcomeH)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([](RectangleType r) {
                    const float cy = r.y + r.height * 0.5f;
                    afterhours::draw_line_ex(
                        afterhours::vec2{r.x, cy},
                        afterhours::vec2{r.x + r.width, cy}, 1.0f,
                        transcript_rule());
                })
                .with_debug_name("run_outcome_rule"));
    };
    rule(1);
    div(ctx, mk(row.ent(), 2),
        haloed(ComponentConfig{}
            .with_label(outcome)
            .with_size(ComponentSize{pixels(lw + 2.0f * kGap),
                                     pixels(kRunOutcomeH)})
            .with_transparent_bg()
            .with_custom_text_color(ink)
            // Chrome body, not a caption. The reference's word measures
            // 63x12 for "interrupted"; at the 10pt caption step
            // Hanabi drew it 54x10, easy to miss between two rules
            // that do run the full column. Its ink stays the stamp:
            // the near-white the film shows is the backdrop treatment,
            // and metadata_ink already moves this ink there whenever
            // a backdrop is actually drawing.
            .with_font_size(caption_px(12.0f))
            .with_text_inset(0.0f, 0.0f)
            .with_alignment(TextAlignment::Center)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("run_outcome_label")));
    rule(3);
}

void MainPaneSystem::colour_links(InlineParse& ip,
                         const std::vector<hanabi::links::Link>& links) {
    if (links.empty() || ip.spans.empty()) return;
    hanabi::SmallVector<afterhours::ui::TextSpan, 8> out;
    hanabi::SmallVector<hanabi::md::RunStyle, 8> styles;
    size_t at = 0;  // byte offset of this span's start within ip.visible
    for (std::size_t i = 0; i < ip.spans.size(); ++i) {
        const auto& sp = ip.spans[i];
        const hanabi::md::RunStyle style =
            i < ip.styles.size() ? ip.styles[i] : hanabi::md::RunStyle{};
        if (sp.object) {
            out.push_back(sp);
            styles.push_back(style);
            at += sp.text.size();
            continue;
        }
        size_t cut = 0;  // how much of this span is already emitted
        for (const auto& l : links) {
            if (l.off + l.len <= at + cut || l.off >= at + sp.text.size())
                continue;
            const size_t b = l.off > at + cut ? l.off - at : cut;
            const size_t e = std::min(l.off + l.len - at, sp.text.size());
            if (b > cut) {
                out.push_back(afterhours::ui::TextSpan{
                    sp.text.substr(cut, b - cut), sp.color, sp.weight});
                styles.push_back(style);
            }
            const bool web = l.id.starts_with("http://") ||
                             l.id.starts_with("https://");
            out.push_back(afterhours::ui::TextSpan{
                sp.text.substr(b, e - b),
                web ? theme::message_link() : theme::link(), sp.weight});
            styles.push_back(style);
            cut = e;
        }
        if (cut < sp.text.size()) {
            out.push_back(afterhours::ui::TextSpan{sp.text.substr(cut),
                                                   sp.color, sp.weight});
            styles.push_back(style);
        }
        at += sp.text.size();
    }
    ip.spans = std::move(out);
    ip.styles = std::move(styles);
}


}  // namespace ecs
