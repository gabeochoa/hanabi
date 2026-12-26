#pragma once

// Mounted plugins and the reader's pages, in the room each one was given.
//
// The app draws each placement's chrome and a placeholder body; the native
// host puts the real web view over that body in a windowed run. Drawing the
// placeholder anyway is what keeps a headless capture honest about the room
// a plugin holds, and what a reader sees for the moment a page is loading.
// A configured page gets the same treatment from the shell, which recorded
// the host rect of every Browser pane it drew this frame; this system runs
// after the shell and the tab bar, so those rects are settled, and it's the
// last word before the overlays the visibility flag has to account for.
//
// This system also owns the two directions of the bridge that belong to the
// core: it hands the native host the current thread and theme, and it drains
// what plugins asked the app to do -- a toast, text for the composer, the
// clipboard, a link. Nothing a plugin asks for ever sends a message, and a
// page has no bridge to ask through at all.

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "../plugins/native_plugins.h"
#include "../plugins/plugin_host.h"
#include "../resize_drive.h"
#include "../ui/accessibility.h"
#include "../ui/link_detect.h"
#include "../util/clipboard.h"
#include "ui_imports.h"
#include "toast_geometry.h"
#include "web_panel_tabs.h"

namespace ecs {

struct PluginSystem : afterhours::System<UIContext<InputAction>> {
    static constexpr float kHeaderH = 30.0f;
    static constexpr int kLayer = 3;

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
        app->webMountsRequested = -1;
        app->webMountsHosted = 0;
        app->nativeViewRects.clear();
        app->toastHiddenNativeViews = 0;
        // Transcript widgets first, and unconditionally: the ordinary
        // launch shortcut below is about stores and pages, and a chat with
        // a card in it has neither. They hide under exactly the surfaces a
        // page hides under, for exactly the same reason.
        plugins::native::sync_widgets(
            hanabi::chat_widgets::frame_mounts(), hanabi::viewport::width(),
            hanabi::viewport::height(),
            !web_views_hidden(*app, find_singleton<TabStripComponent>()));
        for (const auto& mount : hanabi::chat_widgets::frame_mounts())
            app->nativeViewRects.push_back({mount.x, mount.y, mount.w, mount.h});
        // Every Browser tab the document holds that the local file can
        // still resolve, drawn or not.
        std::vector<std::pair<std::string, model::WebPanelTab>> pages;
        if (!app->backendSettings.web_panels.empty())
            for (const std::string& tabId : model::browser_tab_ids(app->layoutDocument))
                if (model::WebPanelTab tab =
                        model::resolve_web_panel_tab(app->backendSettings, tabId);
                    tab.ready())
                    pages.emplace_back(tabId, std::move(tab));
        // The ordinary launch has no store, no install and no page in its
        // layout. Don't search AppKit's windows or build a context every
        // frame to learn that again. The condition reads the document
        // rather than a remembered panel, because a restored web tab in a
        // store-less install is exactly the launch that has to mount, and a
        // view that's still standing needs one more sync to retire it after
        // its tab closes or its last install goes away.
        if (plugins::state().installs.empty() && pages.empty() &&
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
            else if (action.kind == "web_panel_press") {
                // Pane focus follows a click in a page, on the same terms as
                // a click anywhere else in a pane. The key is all the host
                // sent; this frame's hosts say which pane stands there now,
                // so a tab that moved since the press takes focus where it
                // lives and one that closed takes nothing. Nothing here
                // touches first responder. WebKit has the keyboard, and
                // Hanabi only learns which pane it's in, which is what the
                // ring and Cmd+W need.
                const auto* strip = find_singleton<TabStripComponent>();
                const bool menuOwnsPress = app->menuOpenAtFrameStart ||
                                           app->rowMenuOpen ||
                                           (strip != nullptr && strip->menuOpen);
                if (!menuOwnsPress)
                    for (const AppComponent::WebHost& host : app->webHosts)
                        if (model::web_mount_key(host.tabId) == action.key &&
                            host.pane >= 0 &&
                            host.pane < static_cast<int>(app->active_pane_count())) {
                            app->focusedPane = host.pane;
                            app->paneFocusPending = host.pane;
                            break;
                        }
            }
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
        // The reader's pages, after the placements, so their views are the
        // last subviews the window gains and a plugin card can't stand over
        // one. A drawn pane gets the host rect the shell recorded for it.
        // Every other open page -- a background tab, a cell of an
        // unselected Multiplex, another window, the whole layout while a
        // digest is up -- mounts at zero size, which the host hides and
        // keeps loaded. That's the whole budget: one view per open Browser
        // tab, no hidden cap that silently reloads tabs past it, and
        // closing a tab is what gives a page's processes back.
        for (const auto& [tabId, tab] : pages) {
            plugins::native::Mount mount;
            mount.key = model::web_mount_key(tabId);
            // The panel, not the tab: the host derives the website data
            // store from this, so every tab of a service shares one login.
            mount.plugin_id = tab.panel->id;
            mount.name = tab.title;
            mount.entry_url = tab.entryUrl;
            mount.placement = st::Placement::Panel;
            for (const AppComponent::WebHost& host : app->webHosts)
                if (host.tabId == tabId) {
                    mount.x = host.x;
                    mount.y = host.y;
                    mount.w = host.w;
                    mount.h = host.h;
                    break;
                }
            mount.web_panel = true;
            mounts.push_back(std::move(mount));
        }
        app->webMountsRequested = static_cast<int>(pages.size());
        for (const auto& mount : mounts)
            if (mount.web_panel && mount.w > 0.0f && mount.h > 0.0f)
                ++app->webMountsHosted;
        const bool visible =
            !web_views_hidden(*app, find_singleton<TabStripComponent>());
        if (visible) {
            // The toast stands where no view does, so the ordinary case
            // costs a page nothing. Only a bar that fits nowhere clear --
            // a held notice wrapping taller than the strip band, in a
            // window whose sidebar is folded and whose panes are all pages
            // -- keeps its ordinary place, and then the views under it
            // alone go to zero size until the reader deals with it. That's
            // honest rather than tidy. The notice exists because words
            // couldn't be sent, and a page that comes back loaded beats a
            // notice nobody could read or dismiss.
            if (!app->toastMessage.empty() &&
                (app->toastHolds || app->toastSecondsLeft > 0.0f)) {
                std::vector<hanabi::surface::Rect> native;
                for (const auto& mount : mounts)
                    if (mount.placement != st::Placement::PictureInPicture)
                        native.push_back({mount.x, mount.y, mount.w, mount.h});
                const ToastGeometry toast = toast_geometry(*app, layout, native);
                if (!toast.placement.clear)
                    for (auto& mount : mounts)
                        if (mount.placement != st::Placement::PictureInPicture &&
                            hanabi::surface::rects_overlap(
                                toast.placement.rect,
                                {mount.x, mount.y, mount.w, mount.h})) {
                            mount.w = 0.0f;
                            mount.h = 0.0f;
                            ++app->toastHiddenNativeViews;
                        }
            }
            for (const auto& mount : mounts)
                if (mount.placement != st::Placement::PictureInPicture &&
                    mount.w > 0.0f && mount.h > 0.0f)
                    app->nativeViewRects.push_back({mount.x, mount.y, mount.w, mount.h});
        }
        plugins::native::sync(mounts, hanabi::viewport::width(), hanabi::viewport::height(),
                              context_of(*app), visible);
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
};

}  // namespace ecs
