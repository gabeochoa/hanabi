#pragma once

#include <algorithm>
#include <cmath>

#include "ui_imports.h"
#include "../ui/background.h"
#include "composer_capsule.h"
#include "../settings.h"
#include "../plugins/plugin_host.h"

namespace ecs {

// Recomputes panel rectangles from the current window size each frame, and
// drives the sidebar collapse animation (width tweened with a smoothstep ease,
// mirroring a sibling app's approach — a CSS-transition feel in app code).
struct LayoutSystem : afterhours::System<LayoutComponent> {
    // The reference's width: 280 standard, 200 minimum, 560 maximum, then
    // clamped again so each pane group keeps a 480 floor plus dividers and
    // the card inset. It's the reader's width within those bounds, not a
    // fraction of the window.
    static constexpr float kMinimumExpandedSidebarWidth = 200.0f;
    static constexpr float kMaximumExpandedSidebarWidth = 560.0f;
    static constexpr float kStandardSidebarWidth = 280.0f;

    static float expanded_sidebar_width(float windowWidth,
                                        float preferredWidth,
                                        int paneGroups = 1) {
        const float wanted = std::clamp(preferredWidth,
                                        kMinimumExpandedSidebarWidth,
                                        kMaximumExpandedSidebarWidth);
        const float groups = static_cast<float>(std::max(1, paneGroups));
        const float room = windowWidth - groups * 480.0f -
                           (groups - 1.0f) * 8.0f - 24.0f;
        return std::clamp(std::min(wanted, room),
                          kMinimumExpandedSidebarWidth, wanted);
    }

    // Which sidebar a width can hold. The fold state flips the moment the
    // reader presses, but the full column is built for 200 and up: brand
    // row, search, shelf and list all price children that don't fit under
    // it, so laying them out through the tween gave a warning per child
    // per fold and a column of clipped rows besides. Under the minimum the
    // rail draws, whichever way the animation is travelling, and the card
    // moves below the lights on the same frame the content changes.
    static bool sidebar_shows_rail(float width) {
        return width < kMinimumExpandedSidebarWidth;
    }

    // smoothstep(0..1): ease-in-out, matches the mock's `.18s ease` feel.
    static float smoothstep(float x) {
        x = std::clamp(x, 0.0f, 1.0f);
        return x * x * (3.0f - 2.0f * x);
    }

    void for_each_with(Entity&, LayoutComponent& layout, float dt) override {
        float w = hanabi::viewport::width();
        float h = hanabi::viewport::height();

        // --- Sidebar width animation ---
        const AppComponent* appForWidth = find_singleton<AppComponent>();
        const int groups =
            appForWidth != nullptr ? std::max(1, appForWidth->groupCount) : 1;
        const float expanded =
            expanded_sidebar_width(w, layout.sidebarWidth, groups);
        // A window too narrow for the column plus the layout's own 140pt
        // pane floor per group gets the rail, whatever the fold preference
        // says. The column's 200 floor used to win that argument outright:
        // at 340 wide it left an 84pt pane, and the ask card's buttons ran
        // off the edge. Above that floor the reference keeps the column and
        // squeezes the cells, so this doesn't touch a 700pt split. The
        // preference isn't touched either, so widening brings it back.
        const float panesNeed = 140.0f * static_cast<float>(groups) +
                                8.0f * static_cast<float>(groups - 1);
        const bool tooNarrow = w - expanded - 24.0f < panesNeed;
        float target = layout.sidebarCollapsed || tooNarrow
            ? layout.sidebarRailWidth
            : expanded;
        // Only the fold animates. A window drag that moves the clamp used
        // to restart this tween every step, so the sidebar trailed its
        // target by tens of points and settled after the pointer stopped
        // -- one more way the panels didn't follow the window. A clamp
        // change now snaps, and one that lands mid-fold just retargets
        // the tween already running.
        if (layout.sidebarCollapsed != layout.sidebarAnimCollapsed) {
            layout.sidebarAnimCollapsed = layout.sidebarCollapsed;
            layout.sidebarAnimFrom = layout.sidebarAnimWidth;
            layout.sidebarAnimTarget = target;
            layout.sidebarAnimT = 0.0f;
        } else if (layout.sidebarAnimT >= 1.0f) {
            layout.sidebarAnimWidth = layout.sidebarAnimFrom =
                layout.sidebarAnimTarget = target;
        } else {
            layout.sidebarAnimTarget = target;
        }
        if (layout.sidebarAnimT < 1.0f) {
            // ~0.18s transition.
            layout.sidebarAnimT =
                std::min(1.0f, layout.sidebarAnimT + dt / 0.18f);
            float e = smoothstep(layout.sidebarAnimT);
            layout.sidebarAnimWidth =
                layout.sidebarAnimFrom +
                (layout.sidebarAnimTarget - layout.sidebarAnimFrom) * e;
        } else {
            layout.sidebarAnimWidth = layout.sidebarAnimTarget;
        }

        float sidebarW = layout.sidebarAnimWidth;

        // The document can say this window has no sidebar at all. Then the
        // first strip pays the traffic lights' leading room itself.
        const AppComponent* app = find_singleton<AppComponent>();
        const auto* window =
            app != nullptr ? app->layoutDocument.live_window() : nullptr;
        layout.sidebarShown = window == nullptr || window->info.showsSidebar;
        if (!layout.sidebarShown) sidebarW = 0.0f;

        // The shell: one bed, full-height cards standing on it. The sidebar
        // card takes 8 on three sides; the workspace pays its 8 inset plus
        // 12 of top padding, so the strip tops sit 20 from the window edge
        // under one drag band. No titlebar band exists anywhere in this.
        constexpr float kInset = 8.0f;
        layout.stationLayout = Settings::get().get_station_layout();
        const bool backdrop =
            hanabi::background::preset_from_key(Settings::get().get_background()) !=
            hanabi::background::Preset::Off;
        const float stripH = (backdrop ? 37.0f : 41.0f) +
                             (layout.stationLayout
                                  ? LayoutComponent::kStationExtraH
                                  : 0.0f);
        layout.tabStripHeight = stripH;
        layout.dragBandH = 20.0f;

        const bool folded = layout.sidebarShown && sidebar_shows_rail(sidebarW);
        // The collapsed rail stands below the lights: its card starts at 40
        // (the inset plus the 32 brand row), so its controls keep the
        // absolute y they had while no card runs behind the lights.
        const float sidebarY = folded ? 40.0f : kInset;
        layout.sidebar = {kInset, sidebarY, sidebarW,
                          std::max(0.0f, h - sidebarY - kInset)};
        if (!layout.sidebarShown) layout.sidebar = {0, 0, 0, 0};

        // Plugins take room, they don't borrow it. The sidebar placement
        // stands under the thread list and the panel beside the workspace,
        // and each gives the room back when the window is too small to hold
        // both it and a readable conversation -- the placement stays
        // switched on, so widening the window brings it back.
        layout.pluginSidebar = {};
        layout.pluginPanel = {};
        layout.webPanel = {};
        layout.webPanelCovers = false;
        if (app != nullptr) {
            hanabi::plugins::ensure_loaded(app->backendSettings.stores);
            namespace st = api::store;
            if (hanabi::plugins::active(st::Placement::Sidebar) != nullptr &&
                layout.sidebarShown && !folded && h >= 520.0f) {
                const float pluginH = std::clamp(h * 0.30f, 180.0f, 264.0f);
                layout.sidebar.height -= pluginH + kInset;
                layout.pluginSidebar = {layout.sidebar.x,
                                        layout.sidebar.y + layout.sidebar.height + kInset,
                                        sidebarW, pluginH};
            }
        }

        const float mainX = layout.sidebarShown ? kInset + sidebarW + kInset
                                                : kInset;
        float mainW = std::max(0.0f, w - mainX - kInset);
        const api::WebPanel* page =
            app != nullptr ? app->backendSettings.web_panel(app->webPanelOpen)
                           : nullptr;
        if (page != nullptr && mainW > 0.0f) {
            // The reader's panel takes the slot while it's open, and the
            // plugin panel stands down rather than squeezing in beside it.
            // A plugin gives its room back when the window is too small; a
            // page somebody opened on purpose doesn't vanish for being
            // opened in a small window, so it covers the workspace there
            // and stands beside it when there's room for both.
            constexpr float kReadable = 440.0f;
            const float want = std::min(static_cast<float>(page->width), mainW);
            const float panelH = std::max(0.0f, h - layout.dragBandH - kInset);
            if (mainW - want - kInset >= kReadable) {
                mainW -= want + kInset;
                layout.webPanel = {mainX + mainW + kInset, layout.dragBandH,
                                   want, panelH};
            } else {
                // Under the tab strip, not behind it. The strip keeps the
                // whole workspace width here, and a panel whose close
                // button sits under a tab is a panel nobody can close.
                layout.webPanel = {mainX, layout.dragBandH + stripH, mainW,
                                   std::max(0.0f, panelH - stripH)};
                layout.webPanelCovers = true;
            }
        } else if (app != nullptr &&
                   hanabi::plugins::active(api::store::Placement::Panel) != nullptr &&
                   mainW - 328.0f >= 520.0f) {
            mainW -= 328.0f;
            layout.pluginPanel = {mainX + mainW + kInset, layout.dragBandH, 320.0f,
                                  std::max(0.0f, h - layout.dragBandH - kInset)};
        }
        layout.workspace = {mainX, layout.dragBandH, mainW,
                            std::max(0.0f, h - layout.dragBandH - kInset)};
        layout.tabStrip = {mainX, layout.dragBandH, mainW, stripH};

        // The single-pane projection the older surfaces read: content below
        // the first strip, with the composer carved out of its floor. The
        // tree renderer works from the workspace and its own leaf rects.
        float compH = layout.composerHeight;
        const float compRoom = layout.workspace.height - stripH;
        if (compH > compRoom) compH = compRoom < 0.0f ? 0.0f : compRoom;
        const float mainH = std::max(0.0f, compRoom - compH);
        layout.main = {mainX, layout.dragBandH + stripH, mainW, mainH};
        layout.composer = {mainX, layout.main.y + mainH, mainW, compH};
        const auto cap = model::capsule_rect(layout.composer.x, layout.composer.y,
                                             mainW, compH);
        layout.composerCapsule = {cap.x, cap.y, cap.w, cap.h};
    }
};

}  // namespace ecs
