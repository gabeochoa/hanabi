#pragma once

// What's new, for the update on disk or for every published version.
//
// The pill in the sidebar opens the first kind. Somebody restarting from
// two versions back shouldn't have to go looking for the middle one, so
// the sheet lists the offered version and every published version skipped
// on the way to it, newest first, with Labs work marked beta and a link to
// the full change list. About opens the second kind, which is the same
// notes without the restart attached. There's no standalone changelog page
// to keep in step: one manifest, one sheet.
//
// When the build on disk has no published notes past the running one, the
// sheet says so. That happens for a rebuild of the same version, and for a
// release whose draft nobody has reviewed yet, which is exactly when
// invented notes would do damage.

#include <algorithm>
#include <string>
#include <vector>

#include "../ui/link_detect.h"
#include "../ui/overlay_lifecycle.h"
#include "../ui/secondary_surface.h"
#include "../version.h"
#include "components.h"
#include "ui_imports.h"

namespace ecs {

struct ReleaseNotesSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        namespace rn = hanabi::release_notes;
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr || !app->releaseNotesOpen) return;
        if (app->escape == EscapeIntent::CloseReleaseNotes) {
            app->releaseNotesOpen = false;
            return;
        }

        const std::vector<const rn::Release*> owed =
            rn::owed(app->releaseNotes, hanabi::kVersion);
        std::vector<const rn::Release*> shown;
        if (app->releaseNotesUpdateOnly) {
            shown = owed;
        } else {
            for (const rn::Release& r : app->releaseNotes.releases)
                shown.push_back(&r);
        }

        Entity& uiRoot = ui_imm::getUIRootEntity();
        const auto rect = hanabi::surface::centered(
            hanabi::viewport::width(), hanabi::viewport::height(), 600.0f, 560.0f);
        const float w = rect.width - hanabi::surface::kSheetPadH * 2.0f;
        auto backdrop = button(
            ctx, mk(uiRoot, 8620),
            hanabi::surface::scrim(hanabi::viewport::width(),
                                   hanabi::viewport::height(), 12)
                .with_debug_name("release_notes_backdrop"));
        if (hanabi::overlay::dismisses(static_cast<bool>(backdrop), ctx.mouse.pos.x,
                                       ctx.mouse.pos.y, rect)) {
            app->releaseNotesOpen = false;
            return;
        }
        auto panel = div(ctx, mk(uiRoot, 8630),
                         hanabi::surface::sheet(rect, 13)
                             .with_debug_name("release_notes_panel"));

        const std::string title =
            app->releaseNotesUpdateOnly && !owed.empty()
                ? "What's new in " + owed.front()->version
                : app->releaseNotesUpdateOnly ? "Update ready" : "Release notes";
        std::string subtitle;
        if (app->releaseNotesUpdateOnly && owed.size() > 1)
            subtitle = "You're on " + std::string(hanabi::kVersion) +
                       ", so this restart brings " +
                       std::to_string(owed.size()) + " versions.";
        else if (app->releaseNotesUpdateOnly && owed.size() == 1)
            subtitle = "You're on " + std::string(hanabi::kVersion) + ".";
        else if (app->releaseNotesUpdateOnly)
            subtitle = "A newer build is on disk, and no published notes cover it yet.";
        else
            subtitle = "You're running " + std::string(hanabi::kVersion) + ".";

        text(ctx, panel.ent(), 1, title, w, 30.0f, theme::text_primary(),
             theme::type::H1, "release_notes_title");
        text(ctx, panel.ent(), 2, subtitle, w, 22.0f, theme::text_secondary(),
             theme::type::SM, "release_notes_subtitle");

        const float actionsH = 48.0f;
        auto scroll = div(
            ctx, mk(panel.ent(), 3),
            ComponentConfig{}
                .with_size(ComponentSize{
                    pixels(w),
                    pixels(std::max(60.0f, rect.height -
                                               hanabi::surface::kSheetPadV * 2.0f -
                                               52.0f - actionsH))})
                .with_margin(Margin{.top = pixels(8)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_overflow(Overflow::Scroll, Axis::Y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(13)
                .with_debug_name("release_notes_scroll"));
        hanabi::surface::edge_fades(ctx, panel.ent(), 4, scroll.ent(),
                                    theme::panel_bg(), 14, "release_notes_fades");

        int id = 1;
        if (shown.empty()) {
            const std::string why =
                !app->releaseNotes.error.empty()
                    ? app->releaseNotes.error
                    : app->releaseNotesUpdateOnly
                          ? "The notes may still be an unreviewed draft. Hanabi "
                            "won't guess at them; the restart is still yours to take."
                          : "No release notes have been published yet.";
            wrapped(ctx, scroll.ent(), id++, why, w - 8.0f,
                    theme::text_secondary(), "release_notes_empty");
        }
        bool first = true;
        for (const rn::Release* r : shown) {
            render_release(ctx, scroll.ent(), id, *r, w - 8.0f, first,
                           app->releaseNotesUpdateOnly);
            first = false;
        }

        auto actions = div(
            ctx, mk(panel.ent(), 5),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(actionsH)})
                .with_padding(Padding{.top = pixels(12)})
                .with_flex_direction(FlexDirection::Row)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(13)
                .with_debug_name("release_notes_actions"));
        if (action(ctx, actions.ent(), 1,
                   app->releaseNotesUpdateOnly ? "Later" : "Close", 86.0f,
                   false, "release_notes_later")) {
            if (app->releaseNotesUpdateOnly && app->updatePending) {
                app->updateWatch.dismissed = app->updateWatch.pending_id;
                app->updatePending = false;
            }
            app->releaseNotesOpen = false;
            return;
        }
        if (app->releaseNotesUpdateOnly && app->updatePending &&
            action(ctx, actions.ent(), 2, "Restart to update", 150.0f, true,
                   "release_notes_restart")) {
            app->updateRestartRequested = true;
            app->releaseNotesOpen = false;
#if !defined(AFTER_HOURS_ENABLE_E2E_TESTING)
            if (hanabi::update_ready::relaunch_after_exit(app->updateWatch.path))
                afterhours::graphics::request_quit();
            else
                app->raise_toast("Could not restart Hanabi; quit and open it again.",
                                 std::string(), AppComponent::ToastUndo::None);
#endif
        }
    }

  private:
    static void text(UIContext<InputAction>& ctx, Entity& parent, int id,
                     const std::string& label, float w, float h,
                     theme::Color ink, float size, const std::string& dbg) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(w), pixels(h)})
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(size)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_render_layer(13)
                .with_debug_name(dbg));
    }

    static void wrapped(UIContext<InputAction>& ctx, Entity& parent, int id,
                        const std::string& label, float w, theme::Color ink,
                        const std::string& dbg) {
        const float h =
            afterhours::ui::measure_text_wrapped(
                label, std::max(24.0f, w - 10.0f),
                afterhours::ui::UIComponent::DEFAULT_FONT, theme::type::SM)
                .height +
            6.0f;
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(w), pixels(h)})
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Wrap)
                .with_roundness(0.0f)
                .with_render_layer(13)
                .with_debug_name(dbg));
    }

    static bool action(UIContext<InputAction>& ctx, Entity& parent, int id,
                       const std::string& label, float w, bool primary,
                       const std::string& dbg) {
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                       .with_label(label)
                       .with_size(ComponentSize{pixels(w), pixels(30)})
                       .with_margin(Margin{.left = pixels(8)})
                       .with_font_size(theme::type::SM)
                       .with_alignment(TextAlignment::Center)
                       .with_corner_radius(6.0f)
                       .with_cursor(afterhours::ui::CursorType::Pointer)
                       .with_render_layer(13)
                       .with_debug_name(dbg));
        if (primary)
            cfg.with_custom_background(theme::accent())
                .with_custom_text_color(theme::on_accent());
        else
            cfg.with_transparent_bg()
                .with_border(theme::border_raised(), pixels(1.0f))
                .with_custom_text_color(theme::text_primary());
        return static_cast<bool>(
            button(ctx, mk(parent, id), std::move(cfg)));
    }

    void render_release(UIContext<InputAction>& ctx, Entity& parent, int& id,
                        const hanabi::release_notes::Release& r, float w,
                        bool first, bool updateOnly) {
        namespace rn = hanabi::release_notes;
        auto head = div(
            ctx, mk(parent, id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(26)})
                .with_margin(Margin{.top = pixels(first ? 2.0f : 20.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(13)
                .with_debug_name("release_notes_head_" + r.version));
        // The offered version reads as the headline; a skipped one says
        // what it is, so nobody wonders why it's here.
        std::string name = r.version;
        if (updateOnly && !first) name += "  \xc2\xb7  you skipped this one";
        else if (!updateOnly && r.version == hanabi::kVersion)
            name += "  \xc2\xb7  you're on this one";
        text(ctx, head.ent(), 1, name, w - 110.0f, 26.0f,
             theme::text_primary(), theme::type::BODY,
             "release_notes_version_" + r.version);
        div(ctx, mk(head.ent(), 2),
            ComponentConfig{}
                .with_label(r.date)
                .with_size(ComponentSize{pixels(110), pixels(26)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Right)
                .with_roundness(0.0f)
                .with_render_layer(13)
                .with_debug_name("release_notes_date_" + r.version));

        int line = 0;
        for (const rn::Highlight& h : r.highlights) {
            std::string bullet = "\xe2\x80\xa2  " + rn::highlight_text(h);
            if (h.pull_request > 0)
                bullet += "  #" + std::to_string(h.pull_request);
            wrapped(ctx, parent, id++, bullet, w - 12.0f,
                    theme::text_primary(),
                    "release_notes_highlight_" + r.version + "_" +
                        std::to_string(line++));
        }
        const std::string credit = rn::credit_line(r);
        if (!credit.empty())
            wrapped(ctx, parent, id++, credit, w - 12.0f,
                    theme::text_secondary(),
                    "release_notes_credit_" + r.version);
        if (!r.compare_url.empty()) {
            auto row = div(
                ctx, mk(parent, id++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(w), pixels(26)})
                    .with_margin(Margin{.top = pixels(2)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(13)
                    .with_debug_name("release_notes_link_row_" + r.version));
            if (button(ctx, mk(row.ent(), 1),
                       ComponentConfig{}
                           .with_label("All changes in " + r.version)
                           .with_size(ComponentSize{pixels(190), pixels(24)})
                           .with_transparent_bg()
                           .with_custom_hover_bg(theme::row_hover_wash())
                           .with_custom_text_color(theme::accent())
                           .with_font_size(theme::type::SM)
                           .with_alignment(TextAlignment::Left)
                           .with_corner_radius(4.0f)
                           .with_cursor(afterhours::ui::CursorType::Pointer)
                           .with_render_layer(13)
                           .with_debug_name("release_notes_link_" + r.version)))
                hanabi::links::open(r.compare_url);
        }
    }
};

}  // namespace ecs
