#pragma once

// The Companion's chrome: whose it is, its tabs, its posture, and the
// roster that reaches what a conversation has produced.
//
// The measurements are the reference's -- a 30pt title bar, a 26pt tab strip
// drawn only at two tabs or more, chips at most 132 wide -- because this is
// the one part of the container a screenshot can actually check. The
// content below belongs to the entity and artifact systems; this file
// carves the rect they draw in and then gets out of the way.

#include <algorithm>
#include <string>
#include <vector>

#include "../ui/artifact_models.h"
#include "../native_menu.h"
#include "../ui/design_buttons.h"
#include "../ui/secondary_surface.h"
#include "companion_open.h"
#include "components.h"
#include "ui_imports.h"

namespace ecs {

struct CompanionContainerSystem : afterhours::System<UIContext<InputAction>> {
    static constexpr float kTitleH = 30.0f;
    static constexpr float kStripH = 26.0f;
    static constexpr int kLayer = 12;
    bool divider_dirty_ = false;

    static void close_and_restore(AppComponent& app, UIContext<InputAction>& ctx) {
        companion_open::close_panel(app);
        const long long before = app.viewerFocusBefore;
        const long long opener = app.viewerOpenerEntity;
        const long long backdrop = app.viewerBackdropEntity;
        app.viewerFocusBefore = -1;
        app.viewerOpenerEntity = -1;
        app.viewerBackdropEntity = -1;
        const bool exists =
            before >= 0 && afterhours::ui::UICollectionHolder::getEntityForID(
                               static_cast<afterhours::EntityID>(before))
                               .valid();
        const long long to = hanabi::native_menu::focus_to_restore(
            before, backdrop, static_cast<long long>(ctx.focus_id),
            static_cast<long long>(ctx.ROOT), exists, opener);
        if (to >= 0) ctx.set_focus(static_cast<afterhours::EntityID>(to));
    }

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr) return;
        Entity& uiRoot = ui_imm::getUIRootEntity();
        if (app->escape == EscapeIntent::CloseCompanion ||
            app->escape == EscapeIntent::CloseArtifactViewer) {
            app->escape = EscapeIntent::None;
            // Escape leaves Full Focus before it closes anything.
            if (auto* r = companion_open::record(*app, companion_open::focused_session(*app));
                r != nullptr && r->open && r->posture == companion_container::Posture::Focus) {
                r->leave_focus();
                companion_open::persist(*app);
            } else {
                close_and_restore(*app, ctx);
                return;
            }
        }
        if (app->paletteOpen || app->renameOpen || app->showShortcuts || app->showBugReport ||
            app->markupOpen || app->showAuth) {
            app->companionContent.valid = false;
            return;
        }
        companion_container::Record* record = companion_open::sync(*app);
        if (app->companionRosterOpen) render_roster(*app, ctx, uiRoot);
        if (record == nullptr) {
            app->companionContent.valid = false;
            return;
        }
        render(*app, ctx, uiRoot, *record);
    }

    static void label(UIContext<InputAction>& ctx, Entity& parent, int id,
                      const std::string& text, float w, float h, theme::Color ink, float size,
                      const std::string& dbg,
                      TextAlignment align = TextAlignment::Left, int layer = kLayer,
                      afterhours::colors::FontWeight weight =
                          afterhours::colors::FontWeight::Regular) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(text.empty() ? std::string(" ") : text)
                .with_size(ComponentSize{pixels(w), pixels(h)})
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(size)
                .with_font_weight(weight)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_alignment(align)
                .with_roundness(0.0f)
                .with_render_layer(layer)
                .with_debug_name(dbg));
    }

    static bool small_button(UIContext<InputAction>& ctx, Entity& parent, int id,
                             const std::string& text, bool on, const std::string& dbg) {
        // Measured in the weight the design action draws.
        const float w = theme::text_px(text, theme::type::DESIGN_BUTTON,
                                       afterhours::colors::FontWeight::Medium) +
                        18.0f;
        return button(ctx, mk(parent, id),
                      hanabi::design::action(
                          w, on ? hanabi::design::Tone::Primary
                                : hanabi::design::Tone::Secondary,
                          kLayer, {}, hanabi::design::Size::Small)
                          .with_label(text)
                          .with_margin(Margin{.right = pixels(4.0f)})
                          .with_cursor(afterhours::ui::CursorType::Pointer)
                          .with_debug_name(dbg));
    }

    void render(AppComponent& app, UIContext<InputAction>& ctx, Entity& uiRoot,
                companion_container::Record& record) {
        namespace cc = companion_container;
        const float sw = hanabi::viewport::width();
        const float sh = hanabi::viewport::height();
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
        const std::string host_session = companion_open::focused_session(app);
        // The shell decided this from the focused card and named the pane
        // and session it belongs to. A host for anyone else isn't a sheet
        // this record may borrow.
        const bool sheet = app.companionHost.valid && app.companionHost.sheet &&
                           app.companionHost.session == host_session;
        const bool overlay = !sheet &&
                             (record.posture == cc::Posture::Overlay ||
                              !app.companionHost.valid);
        if (overlay || sheet) {
            ComponentConfig scrim_cfg =
                hanabi::surface::scrim(sw, sh, 11)
                    .with_debug_name(sheet ? "companion_sheet_backdrop"
                                           : "artifact_viewer_backdrop");
            if (sheet) {
                // A sheet stands over a conversation the reader should
                // still recognise. The shared scrim pre-composites over
                // the window ground, which would paint that conversation
                // out entirely; keep the alpha instead, the way the
                // palette does.
                const theme::Color dim = theme::color::to_color(
                    theme::color::kBlack,
                    theme::is_dark() ? theme::opacity::kScrimDark
                                     : theme::opacity::kScrimLight);
                scrim_cfg.with_custom_background(dim).with_custom_hover_bg(dim);
            }
            auto backdrop = button(ctx, mk(uiRoot, 8300), scrim_cfg);
            app.viewerBackdropEntity = static_cast<long long>(backdrop.ent().id);
            if (backdrop) {
                close_and_restore(app, ctx);
                app.companionContent.valid = false;
                return;
            }
            if (sheet) {
                // Anchored to the window's right edge, not centred like a
                // pop-out and not squeezed into the card. The stored
                // posture hasn't changed, so widening the window docks
                // this same panel again.
                w = cc::sheet_width(sw, record.posture,
                                    companion_open::preferred_width(record));
                h = std::max(0.0f, sh - 2.0f * cc::kSheetInset);
                x = sw - cc::kSheetInset - w;
                y = cc::kSheetInset;
            } else {
                w = std::max(360.0f, sw - 96.0f);
                h = std::max(240.0f, sh - 96.0f);
                x = (sw - w) * 0.5f;
                y = (sh - h) * 0.5f;
            }
        } else {
            x = app.companionHost.x;
            y = app.companionHost.y;
            w = app.companionHost.w;
            h = app.companionHost.h;
        }
        ComponentConfig panel_cfg = hanabi::ui::built_config(ComponentConfig{}
                                        .with_size(ComponentSize{pixels(w), pixels(h)})
                                        .with_absolute_position()
                                        .with_translate(x, y)
                                        .with_flex_direction(FlexDirection::Column)
                                        .with_flex_wrap(FlexWrap::NoWrap)
                                        .with_custom_background(theme::panel_bg())
                                        .with_custom_hover_bg(theme::panel_bg())
                                        .with_border(theme::hairline_on(theme::panel_bg()),
                                                     pixels(1.0f))
                                        .with_corner_radius(overlay || sheet ? 13.0f : 0.0f)
                                        .with_render_layer(kLayer)
                                        .with_debug_name("companion_container"));
        if (sheet)
            panel_cfg.with_soft_shadow(
                0.0f, theme::shadow::kPopover.y, theme::shadow::kPopover.radius,
                theme::color::to_color(theme::color::kBlack,
                                       theme::shadow::kPopover.alpha));
        auto panel = div(ctx, mk(uiRoot, 8400), panel_cfg);
        // The panel takes its own presses. A plain div isn't a hot
        // element, so a click on empty sheet or overlay space fell
        // through to the scrim and closed the panel the reader was
        // clicking inside.
        if (overlay || sheet)
            panel.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});

        const std::string session = companion_open::focused_session(app);
        std::string title = "Companion";
        if (Pane& pane = app.panes[static_cast<std::size_t>(app.clamp_pane(app.focusedPane))];
            pane.openSession)
            title += " \xe2\x80\x94 " + pane.openSession->summary.title;
        auto bar = div(ctx, mk(panel.ent(), 1),
                       ComponentConfig{}
                           .with_size(ComponentSize{pixels(w), pixels(kTitleH)})
                           .with_flex_direction(FlexDirection::Row)
                           .with_flex_wrap(FlexWrap::NoWrap)
                           .with_align_items(AlignItems::Center)
                           .with_custom_background(theme::header())
                           .with_roundness(0.0f)
                           .with_render_layer(kLayer)
                           .with_debug_name("companion_title_bar"));
        const bool roomy = w >= 430.0f;
        const float controlsW = sheet && !roomy ? 185.0f : roomy ? 270.0f : 230.0f;
        // The reference's 12 semibold. A raw 12 drew it at 9.3pt.
        label(ctx, bar.ent(), 1, "  " + title, std::max(60.0f, w - controlsW), kTitleH,
              theme::text_primary(), theme::type::chrome_points(12.0f),
              "companion_container_title", TextAlignment::Left, kLayer,
              afterhours::colors::FontWeight::SemiBold);
        const auto posture = [&](int id, const char* text, cc::Posture wanted,
                                 const char* dbg) {
            if (small_button(ctx, bar.ent(), id, text, record.posture == wanted, dbg)) {
                record.move_to(wanted);
                companion_open::persist(app);
            }
        };
        // Every posture stays reachable at 340pt; the words get shorter,
        // the choices don't disappear.
        posture(2, sheet ? "Sheet" : roomy ? "Panel" : "Side", cc::Posture::Split,
                "companion_posture_split");
        posture(3, "Stage", cc::Posture::Stage, "companion_posture_stage");
        posture(4, "Focus", cc::Posture::Focus, "companion_posture_focus");
        // No pop-out beside a sheet: it's a second floating shape doing
        // the same job, and the room belongs to the thread's name. Dock
        // Companion still reaches the overlay from the menu or a chord.
        if (!overlay && !sheet)
            posture(5, roomy ? "Pop out" : "Pop", cc::Posture::Overlay,
                    "companion_posture_overlay");
        if (small_button(ctx, bar.ent(), 6, roomy ? "Close" : "\xc3\x97", false,
                         "companion_close")) {
            close_and_restore(app, ctx);
            app.companionContent.valid = false;
            return;
        }

        float chrome = kTitleH;
        if (record.posture == cc::Posture::Stage) {
            auto detents = div(ctx, mk(panel.ent(), 2),
                               ComponentConfig{}
                                   .with_size(ComponentSize{pixels(w), pixels(kStripH)})
                                   .with_flex_direction(FlexDirection::Row)
                                   .with_flex_wrap(FlexWrap::NoWrap)
                                   .with_align_items(AlignItems::Center)
                                   .with_custom_background(theme::header())
                                   .with_roundness(0.0f)
                                   .with_render_layer(kLayer)
                                   .with_debug_name("companion_stage_detents"));
            label(ctx, detents.ent(), 1, "  Stage", 70.0f, kStripH, theme::text_faint(),
                  theme::type::CAPTION, "companion_stage_label");
            const char* names[3] = {"Rail", "Half", "Tall"};
            for (int i = 0; i < 3; ++i)
                if (small_button(ctx, detents.ent(), 2 + i, names[i], record.stage_detent == i,
                                 "companion_stage_" + std::to_string(i))) {
                    record.stage_detent = i;
                    companion_open::persist(app);
                }
            chrome += kStripH;
        }
        if (record.tabs.size() >= 2) {
            render_tabs(app, ctx, panel.ent(), record, w);
            chrome += kStripH;
        }
        app.companionContent = {true, x, y + chrome, w, std::max(40.0f, h - chrome), session,
                                app.companionHost.pane, sheet};

        // A showing artifact whose bytes haven't landed. The container says
        // so, because the viewer has nothing to draw and a blank panel would
        // read as a broken one.
        const cc::Payload* showing = record.showing();
        if (showing != nullptr && showing->artifact && app.viewerImagePath.empty()) {
            const api::Message* row = companion_open::artifact_row(app, session, showing->ref);
            const std::string text =
                row != nullptr && row->artifact().fetch == api::ArtifactFetch::Unavailable
                    ? "This file couldn't be read: " + row->artifact().unavailable_reason
                : row == nullptr
                    ? "This artifact isn't in the loaded conversation any more."
                    : "Reading " + showing->label() + "\xe2\x80\xa6";
            label(ctx, panel.ent(), 9, "    " + text, w - 16.0f, 40.0f, theme::text_secondary(),
                  theme::type::SM, "companion_loading_artifact");
        }

        // The divider, on a side pane or its narrow sheet. Dragging it is
        // how a 340 inline pane becomes the 520 docked one. It writes the
        // conversation's own width, or the one shared width when the
        // reader asked threads to share it.
        if (!overlay && record.posture == cc::Posture::Split) {
            auto grip = divider(ctx, mk(uiRoot, 8450), Axis::X,
                                ComponentConfig{}
                                    .with_size(ComponentSize{pixels(8.0f), pixels(h)})
                                    .with_absolute_position()
                                    .with_translate(x - 4.0f, y)
                                    .with_transparent_bg()
                                    .with_roundness(0.0f)
                                    .with_render_layer(kLayer + 1)
                                    .with_debug_name("companion_divider"));
            if (grip) {
                companion_open::set_preferred_width(
                    record, companion_open::preferred_width(record) -
                                grip.template as<float>());
                divider_dirty_ = true;
            }
            const bool dragging = grip.ent().template has<afterhours::ui::HasDragListener>() &&
                                  grip.ent().template get<afterhours::ui::HasDragListener>().down;
            if (divider_dirty_ && !dragging) {
                divider_dirty_ = false;
                companion_open::persist(app);  // once, not per drag frame
            }
        }
    }

    void render_tabs(AppComponent& app, UIContext<InputAction>& ctx, Entity& panel,
                     companion_container::Record& record, float w) {
        auto strip = div(ctx, mk(panel, 3),
                         ComponentConfig{}
                             .with_size(ComponentSize{pixels(w), pixels(kStripH)})
                             .with_flex_direction(FlexDirection::Row)
                             .with_flex_wrap(FlexWrap::NoWrap)
                             .with_align_items(AlignItems::Center)
                             .with_custom_background(theme::header())
                             .with_roundness(0.0f)
                             .with_render_layer(kLayer)
                             .with_debug_name("companion_tab_strip"));
        int close_index = -1;
        for (int i = 0; i < static_cast<int>(record.tabs.size()); ++i) {
            const auto& tab = record.tabs[static_cast<std::size_t>(i)];
            const bool active = i == record.active;
            // Label 10, close 8, both chrome: the strip sits outside the
            // transcript column, so zoom doesn't reach it. Raw, the pair
            // were drawing 7.8pt apiece. The chip still caps at 132 and
            // the label ellipsizes inside it, which is the reference's own
            // answer to a long name.
            const float tab_px = theme::type::chrome_points(10.0f);
            const float chipW =
                std::clamp(theme::text_px(tab.label(), tab_px) + 34.0f, 54.0f, 132.0f);
            auto chip = div(ctx, mk(strip.ent(), 10 + i),
                            ComponentConfig{}
                                .with_size(ComponentSize{pixels(chipW), pixels(20.0f)})
                                .with_margin(Margin{.left = pixels(i == 0 ? 8.0f : 3.0f)})
                                .with_flex_direction(FlexDirection::Row)
                                .with_flex_wrap(FlexWrap::NoWrap)
                                .with_align_items(AlignItems::Center)
                                .with_custom_background(active ? theme::panel_bg()
                                                               : theme::header())
                                .with_custom_hover_bg(theme::hover_over(theme::header()))
                                .with_corner_radius(5.0f)
                                .with_cursor(afterhours::ui::CursorType::Pointer)
                                .with_render_layer(kLayer)
                                .with_debug_name("companion_tab_" + std::to_string(i)));
            label(ctx, chip.ent(), 1, " " + tab.label(), chipW - 20.0f, 20.0f,
                  active ? theme::text_primary() : theme::text_faint(), tab_px,
                  "companion_tab_label_" + std::to_string(i));
            auto x = button(ctx, mk(chip.ent(), 2),
                            ComponentConfig{}
                                .with_label("\xc3\x97")
                                .with_size(ComponentSize{pixels(18.0f), pixels(18.0f)})
                                .with_transparent_bg()
                                .with_custom_hover_bg(theme::hover_over(theme::header()))
                                .with_custom_text_color(theme::text_faint())
                                .with_font_size(theme::type::chrome_points(8.0f))
                                .with_alignment(TextAlignment::Center)
                                .with_corner_radius(4.0f)
                                .with_click_activation(ClickActivationMode::Press)
                                .with_cursor(afterhours::ui::CursorType::Pointer)
                                .with_render_layer(kLayer)
                                .with_debug_name("companion_tab_close_" + std::to_string(i)));
            if (x) close_index = i;
            chip.ent().addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
            if (chip.ent().get<afterhours::ui::HasClickListener>().down && close_index < 0) {
                record.active = i;
                app.companionLoadedKey.clear();
                companion_open::persist(app);
            }
        }
        if (close_index >= 0) {
            record.close_tab(close_index);
            app.companionLoadedKey.clear();
            companion_open::persist(app);
        }
    }

    // The roster: what's open here, what this conversation produced, and
    // which other threads have a Companion. An artifact was reachable only
    // from its transcript row before this, which meant finding a report
    // meant scrolling for it.
    void render_roster(AppComponent& app, UIContext<InputAction>& ctx, Entity& uiRoot) {
        namespace cc = companion_container;
        const float sw = hanabi::viewport::width();
        const float sh = hanabi::viewport::height();
        auto backdrop = button(ctx, mk(uiRoot, 8460),
                               hanabi::surface::scrim(sw, sh, 14)
                                   .with_debug_name("companion_roster_backdrop"));
        if (backdrop) {
            app.companionRosterOpen = false;
            return;
        }
        const float w = std::min(420.0f, sw - 64.0f);
        const float h = std::min(380.0f, sh - 64.0f);
        auto card = div(ctx, mk(uiRoot, 8470),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(w), pixels(h)})
                            .with_absolute_position()
                            .with_translate(sw - w - 16.0f, 64.0f)
                            .with_flex_direction(FlexDirection::Column)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_custom_background(theme::panel_bg())
                            .with_border(theme::hairline_on(theme::panel_bg()), pixels(1.0f))
                            .with_corner_radius(13.0f)
                            .with_render_layer(15)
                            .with_debug_name("companion_roster"));
        auto scroll = div(ctx, mk(card.ent(), 1),
                          preset::ScrollPanel()
                              .with_size(ComponentSize{pixels(w), pixels(h)})
                              .with_transparent_bg()
                              .with_roundness(0.0f)
                              .with_render_layer(15)
                              .with_debug_name("companion_roster_scroll"));
        hanabi::apply_scroll_prefs(scroll.ent());
        int id = 1;
        const auto heading = [&](const char* text) {
            label(ctx, scroll.ent(), id++, "    " + std::string(text), w - 16.0f, 30.0f,
                  theme::text_faint(), theme::type::CAPTION,
                  "companion_roster_heading", TextAlignment::Left, 15);
        };
        const auto row = [&](const std::string& text, const std::string& dbg) {
            return button(ctx, mk(scroll.ent(), id++),
                          ComponentConfig{}
                              .with_label("    " + text)
                              .with_size(ComponentSize{pixels(w - 16.0f), pixels(30.0f)})
                              .with_margin(Margin{.left = pixels(8.0f)})
                              .with_transparent_bg()
                              .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                              .with_custom_text_color(theme::text_primary())
                              .with_font_size(theme::type::SM)
                              .with_text_overflow(TextOverflow::Ellipsis)
                              .with_alignment(TextAlignment::Left)
                              .with_corner_radius(6.0f)
                              .with_click_activation(ClickActivationMode::Press)
                              .with_cursor(afterhours::ui::CursorType::Pointer)
                              .with_render_layer(15)
                              .with_debug_name(dbg));
        };
        label(ctx, scroll.ent(), id++, "    Companion", w - 16.0f, 40.0f, theme::text_primary(),
              theme::type::HEADING, "companion_roster_title", TextAlignment::Left, 15);
        const std::string session = companion_open::focused_session(app);
        Pane* pane = nullptr;
        for (Pane& candidate : app.panes)
            if (candidate.openSession && candidate.openSession->summary.id == session)
                pane = &candidate;
        if (cc::Record* record = companion_open::record(app, session);
            record != nullptr && !record->tabs.empty()) {
            heading("Open in this conversation");
            for (int i = 0; i < static_cast<int>(record->tabs.size()); ++i) {
                const auto& tab = record->tabs[static_cast<std::size_t>(i)];
                if (row(tab.label(), "companion_roster_tab_" + std::to_string(i))) {
                    record->active = i;
                    record->open = true;
                    app.companionLoadedKey.clear();
                    app.companionRosterOpen = false;
                    companion_open::persist(app);
                    return;
                }
            }
        }
        heading("Artifacts from this conversation");
        bool any = false;
        if (pane != nullptr) {
            std::set<std::string> seen;
            for (const api::Message& m : pane->openSession->messages) {
                if (m.kind != api::EventKind::Artifact || m.artifact().hidden ||
                    !seen.insert(m.artifact().id).second)
                    continue;
                any = true;
                const std::string name =
                    (m.subtitle == m.artifact().id && !m.artifact().file.empty())
                        ? m.artifact().file
                        : m.subtitle;
                std::string text = name;
                if (m.artifact().size_bytes > 0)
                    text += "   " + hanabi::artifact_models::byte_label(m.artifact().size_bytes);
                if (row(text, "companion_roster_artifact_" + m.artifact().id)) {
                    companion_open::open(app, session,
                                         cc::artifact_payload(m.artifact(), name),
                                         cc::Posture::Overlay, cc::kDockedWidth);
                    app.companionRosterOpen = false;
                    return;
                }
            }
        }
        if (!any)
            label(ctx, scroll.ent(), id++, "    Nothing yet.", w - 16.0f, 28.0f,
                  theme::text_faint(), theme::type::SM, "companion_roster_empty",
                  TextAlignment::Left, 15);
        bool others = false;
        for (auto& [other, record] : app.companions) {
            if (other == session || record.tabs.empty()) continue;
            if (!others) {
                heading("Companions in other threads");
                others = true;
            }
            const std::string where = app.find_summary(other) != nullptr
                                          ? app.find_summary(other)->title
                                          : other;
            if (row(record.tabs.front().label() + "   \xc2\xb7   " + where,
                    "companion_roster_other_" + other)) {
                record.open = true;
                app.companionLoadedKey.clear();
                companion_open::persist(app);
                app.requestOpenTab = other;
                app.companionRosterOpen = false;
                return;
            }
        }
    }
};

}  // namespace ecs
