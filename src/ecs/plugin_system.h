#pragma once

// Mounted plugins, in the room the layout carved for them.
//
// The app draws each placement's chrome and a placeholder body; the native
// host puts the real web view over that body in a windowed run. Drawing the
// placeholder anyway is what keeps a headless capture honest about the room
// a plugin holds, and what a reader sees for the moment a page is loading.
//
// This system also owns the two directions of the bridge that belong to the
// core: it hands the native host the current thread and theme, and it drains
// what plugins asked the app to do -- a toast, text for the composer, the
// clipboard, a link. Nothing a plugin asks for ever sends a message.

#include <cstdio>
#include <string>
#include <vector>

#include "../plugins/native_plugins.h"
#include "../plugins/plugin_host.h"
#include "../resize_drive.h"
#include "../settings.h"
#include "../ui/accessibility.h"
#include "../ui/link_detect.h"
#include "../util/clipboard.h"
#include "ui_imports.h"

namespace ecs {

struct PluginSystem : afterhours::System<UIContext<InputAction>> {
    static constexpr float kHeaderH = 30.0f;
    static constexpr int kLayer = 3;

    // Opening and closing, in one place, because the command, the header's
    // close button and the launch environment all mean the same thing by it.
    // Only the id persists. The address belongs to the local file, and a
    // settings export shouldn't carry somebody's links around.
    static void set_web_panel(AppComponent& app, const std::string& id) {
        app.webPanelOpen = app.backendSettings.web_panel(id) != nullptr ? id : "";
        Settings::get().set_web_panel(app.webPanelOpen);
    }
    static std::string web_key(const api::WebPanel& page) {
        return "web:" + page.id;
    }

    static std::string hex(theme::Color c) {
        char out[8];
        std::snprintf(out, sizeof out, "#%02x%02x%02x", c.r, c.g, c.b);
        return out;
    }

    static hanabi::plugins::native::Context context_of(AppComponent& app) {
        hanabi::plugins::native::Context out;
        if (Pane& pane = app.panes[static_cast<std::size_t>(app.clamp_pane(app.focusedPane))];
            pane.openSession) {
            out.thread_id = pane.openSession->summary.id;
            out.thread_title = pane.openSession->summary.title;
        }
        out.dark = theme::is_dark();
        out.colors = {{"bg", hex(theme::panel_bg())},
                      {"panel", hex(theme::panel_bg_2())},
                      {"ink", hex(theme::text_primary())},
                      {"muted", hex(theme::text_secondary())},
                      {"accent", hex(theme::accent())},
                      {"line", hex(theme::border())}};
        return out;
    }

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        auto* layout = find_singleton<LayoutComponent>();
        if (app == nullptr || layout == nullptr) return;
        namespace plugins = hanabi::plugins;
        namespace st = api::store;
        plugins::ensure_loaded(app->backendSettings.stores);
        // A windowed run syncs installs at launch; a headless one only goes
        // to the network when a script opens the Store pane.
        plugins::drive(hanabi_native_has_window() != 0);
        // The ordinary launch has no store, no install and no panel. Don't
        // search AppKit's windows or build a context every frame to learn
        // that again. A panel on its own is a whole settings file, though,
        // and a view that's still standing needs one more sync to retire it
        // after its panel closes or its last install goes away.
        if (plugins::state().installs.empty() && app->webPanelOpen.empty() &&
            plugins::native::mounted().empty())
            return;

        for (const plugins::native::Action& action : plugins::native::take_actions()) {
            if (action.kind == "toast")
                app->raise_toast(action.text, "", AppComponent::ToastUndo::None);
            else if (action.kind == "composer_insert")
                app->typedSeed += action.text;
            else if (action.kind == "clipboard_write")
                hanabi::clipboard::set_text(action.text);
            else if (action.kind == "open_external")
                hanabi::links::open(action.text);
            else if (action.kind == "hide_pip")
                plugins::set_placement(action.key, st::Placement::PictureInPicture, false);
        }

        std::vector<plugins::native::Mount> mounts;
        Entity& root = ui_imm::getUIRootEntity();
        int at = 0;
        for (st::Placement placement : st::kPlacements) {
            ++at;
            const st::Install* held = plugins::active(placement);
            if (held == nullptr) continue;
            const LayoutComponent::Rect rect =
                placement == st::Placement::Sidebar ? layout->pluginSidebar
                : placement == st::Placement::Panel ? layout->pluginPanel
                                                     : LayoutComponent::Rect{};
            // A placement the window is too small for simply isn't mounted.
            if (placement != st::Placement::PictureInPicture &&
                (rect.width <= 0.0f || rect.height <= kHeaderH))
                continue;
            if (placement != st::Placement::PictureInPicture)
                draw(ctx, root, 8600 + at * 10, *held, placement, rect);
            mounts.push_back({held->key(),
                              held->manifest.id,
                              held->manifest.name,
                              held->manifest.version,
                              held->manifest.entry_url,
                              placement,
                              held->consented_permissions,
                              rect.x,
                              rect.y + kHeaderH,
                              rect.width,
                              std::max(0.0f, rect.height - kHeaderH)});
        }
        // The reader's page, after the placements, so its view is the last
        // subview the window gains and a plugin card can't stand over it.
        if (const api::WebPanel* page =
                app->backendSettings.web_panel(app->webPanelOpen);
            page != nullptr && layout->webPanel.width > 0.0f &&
            layout->webPanel.height > kHeaderH) {
            draw_web(ctx, root, *app, *page, layout->webPanel);
            plugins::native::Mount mount;
            mount.key = web_key(*page);
            mount.plugin_id = page->id;
            mount.name = page->name;
            mount.entry_url = page->url;
            mount.placement = st::Placement::Panel;
            mount.x = layout->webPanel.x;
            mount.y = layout->webPanel.y + kHeaderH;
            mount.w = layout->webPanel.width;
            mount.h = std::max(0.0f, layout->webPanel.height - kHeaderH);
            mount.web_panel = true;
            mounts.push_back(std::move(mount));
        }
        plugins::native::sync(mounts, hanabi::viewport::width(), hanabi::viewport::height(),
                              context_of(*app), !overlay_up(*app));
    }

    static void draw(UIContext<InputAction>& ctx, Entity& root, int id,
                     const api::store::Install& held, api::store::Placement placement,
                     const LayoutComponent::Rect& rect) {
        const std::string place = api::store::placement_id(placement);
        auto card = div(ctx, mk(root, id),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(rect.width), pixels(rect.height)})
                            .with_absolute_position()
                            .with_translate(rect.x, rect.y)
                            .with_flex_direction(FlexDirection::Column)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_custom_background(theme::panel_bg())
                            .with_border(theme::hairline_on(theme::panel_bg()), pixels(1.0f))
                            .with_corner_radius(10.0f)
                            .with_render_layer(kLayer)
                            .with_debug_name("plugin_" + place));
        auto bar = div(ctx, mk(card.ent(), 1),
                       ComponentConfig{}
                           .with_size(ComponentSize{pixels(rect.width), pixels(kHeaderH)})
                           .with_flex_direction(FlexDirection::Row)
                           .with_flex_wrap(FlexWrap::NoWrap)
                           .with_align_items(AlignItems::Center)
                           .with_padding(Padding{.left = pixels(12), .right = pixels(8)})
                           .with_custom_background(theme::header())
                           .with_roundness(0.0f)
                           .with_render_layer(kLayer)
                           .with_debug_name("plugin_" + place + "_header"));
        div(ctx, mk(bar.ent(), 1),
            ComponentConfig{}
                .with_label(held.manifest.name)
                .with_size(ComponentSize{pixels(std::max(40.0f, rect.width - 62.0f)),
                                         pixels(kHeaderH)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::chrome_points(12.0f))
                .with_font_weight(afterhours::colors::FontWeight::SemiBold)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_render_layer(kLayer)
                .with_debug_name("plugin_" + place + "_title"));
        auto hide = button(ctx, mk(bar.ent(), 2),
                           ComponentConfig{}
                               .with_label("\xc3\x97")
                               .with_size(ComponentSize{pixels(34), pixels(24)})
                               .with_transparent_bg()
                               .with_custom_hover_bg(theme::hover_over(theme::header()))
                               .with_custom_text_color(theme::text_secondary())
                               .with_font_size(theme::type::SM)
                               .with_alignment(TextAlignment::Center)
                               .with_justify_content(JustifyContent::Center)
                               .with_align_items(AlignItems::Center)
                               .with_cursor(afterhours::ui::CursorType::Pointer)
                               .with_click_activation(ClickActivationMode::Press)
                               .with_corner_radius(6.0f)
                               .with_render_layer(kLayer)
                               .with_debug_name("plugin_" + place + "_hide"));
        hanabi::a11y::set_name(hide.ent(), "Hide " + held.manifest.name);
        // The body the web view covers. It names what's loading rather than
        // spinning, because a store that's down leaves this on screen.
        const std::string error = [&] {
            for (const auto& m : hanabi::plugins::native::mounted())
                if (!m.web_panel && m.placement == place) return m.error;
            return std::string();
        }();
        div(ctx, mk(card.ent(), 2),
            ComponentConfig{}
                .with_label(error.empty() ? "Loading " + held.manifest.name + "\xe2\x80\xa6"
                                          : held.manifest.name + " couldn't load: " + error)
                .with_size(ComponentSize{pixels(rect.width - 24.0f),
                                         pixels(std::max(20.0f, rect.height - kHeaderH))})
                .with_margin(Margin{.left = pixels(12)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_render_layer(kLayer)
                .with_debug_name("plugin_" + place + "_body"));
        if (hide) hanabi::plugins::set_placement(held.key(), placement, false);
    }
    // A web panel's chrome. It carries the navigation a browser window
    // carries, because a sign-in can strand somebody several redirects from
    // where they started and the alternative is editing a file. There's no
    // address bar on purpose: the address is in the local file, and a field
    // showing it would put a sign-in callback's code on screen.
    static void draw_web(UIContext<InputAction>& ctx, Entity& root,
                         AppComponent& app, const api::WebPanel& page,
                         const LayoutComponent::Rect& rect) {
        const std::string key = web_key(page);
        hanabi::plugins::native::Mounted state;
        for (const auto& m : hanabi::plugins::native::mounted())
            if (m.key == key) state = m;
        auto card = div(ctx, mk(root, 8650),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(rect.width), pixels(rect.height)})
                            .with_absolute_position()
                            .with_translate(rect.x, rect.y)
                            .with_flex_direction(FlexDirection::Column)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_custom_background(theme::panel_bg())
                            .with_border(theme::hairline_on(theme::panel_bg()), pixels(1.0f))
                            .with_corner_radius(10.0f)
                            .with_render_layer(kLayer)
                            .with_debug_name("web_panel"));
        auto bar = div(ctx, mk(card.ent(), 1),
                       ComponentConfig{}
                           .with_size(ComponentSize{pixels(rect.width), pixels(kHeaderH)})
                           .with_flex_direction(FlexDirection::Row)
                           .with_flex_wrap(FlexWrap::NoWrap)
                           .with_align_items(AlignItems::Center)
                           .with_padding(Padding{.left = pixels(6), .right = pixels(8)})
                           .with_custom_background(theme::header())
                           .with_roundness(0.0f)
                           .with_render_layer(kLayer)
                           .with_debug_name("web_panel_header"));
        const auto nav = [&](int id, const std::string& label, float width,
                             bool live, const std::string& name,
                             const std::string& spoken) {
            auto held = button(ctx, mk(bar.ent(), id),
                               ComponentConfig{}
                                   .with_label(label)
                                   .with_size(ComponentSize{pixels(width), pixels(24)})
                                   .with_transparent_bg()
                                   .with_custom_hover_bg(theme::hover_over(theme::header()))
                                   .with_custom_text_color(
                                       live ? theme::text_secondary()
                                            : theme::text_tertiary())
                                   .with_font_size(theme::type::SM)
                                   .with_alignment(TextAlignment::Center)
                                   .with_justify_content(JustifyContent::Center)
                                   .with_align_items(AlignItems::Center)
                                   .with_cursor(live ? afterhours::ui::CursorType::Pointer
                                                     : afterhours::ui::CursorType::Default)
                                   .with_click_activation(ClickActivationMode::Press)
                                   .with_corner_radius(6.0f)
                                   .with_render_layer(kLayer)
                                   .with_debug_name(name));
            hanabi::a11y::set_name(held.ent(), spoken);
            return live && held;
        };
        div(ctx, mk(bar.ent(), 1),
            ComponentConfig{}
                .with_label(page.name)
                .with_size(ComponentSize{pixels(std::max(40.0f, rect.width - 232.0f)),
                                         pixels(kHeaderH)})
                .with_align_items(AlignItems::Center)
                .with_margin(Margin{.left = pixels(6)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::chrome_points(12.0f))
                .with_font_weight(afterhours::colors::FontWeight::SemiBold)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_render_layer(kLayer)
                .with_debug_name("web_panel_title"));
        if (nav(2, "\xe2\x80\xb9", 30, state.can_back, "web_panel_back", "Back"))
            hanabi::plugins::native::command(key, "back");
        if (nav(3, "\xe2\x80\xba", 30, state.can_forward, "web_panel_forward", "Forward"))
            hanabi::plugins::native::command(key, "forward");
        if (nav(4, "\xe2\x86\xbb", 30, true, "web_panel_reload", "Reload"))
            hanabi::plugins::native::command(key, "reload");
        if (nav(5, "Home", 54, true, "web_panel_home",
                "Back to the address in the local file"))
            hanabi::plugins::native::command(key, "home");
        const bool close = nav(6, "\xc3\x97", 34, true, "web_panel_close",
                               "Close " + page.name);
        div(ctx, mk(card.ent(), 2),
            ComponentConfig{}
                .with_label(state.error.empty()
                                ? "Loading " + page.name + "\xe2\x80\xa6"
                                : page.name + " couldn't load: " + state.error)
                .with_size(ComponentSize{pixels(rect.width - 24.0f),
                                         pixels(std::max(20.0f, rect.height - kHeaderH))})
                .with_margin(Margin{.left = pixels(12)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_render_layer(kLayer)
                .with_debug_name("web_panel_body"));
        if (close) set_web_panel(app, "");
    }

};

}  // namespace ecs
