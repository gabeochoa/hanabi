#pragma once

#include <chrono>
#include <cmath>
#include <future>

#include "api/chat_widgets.h"
#include "api/disk_cache.h"
#include "ui/element_clock.h"
#include "ui/status_mark.h"
#include "ecs/components.h"
#include "ecs/keyboard_focus.h"
#include "ecs/pointer_state.h"
#include "ecs/tooltip_state.h"
#include "ecs/ui_clock.h"
#include "settings.h"
#include "backdrop_activity.h"
#include "plugins/plugin_host.h"
#include "frame_activity.h"

namespace hanabi {

template <class T>
bool frame_future_ready(std::future<T>& future) {
    return future.valid() &&
           future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

template <class T>
bool any_frame_future_ready(std::vector<std::future<T>>& futures) {
    for (auto& future : futures)
        if (frame_future_ready(future)) return true;
    return false;
}

// A pending open-at-bottom only wants a frame while the thread it names is
// the one on this pane: it is consumed by the pane's own draw, so a pending
// for a tab behind another (the restore sets it on the last tab opened), for
// a surface tab (Settings has no transcript to pin), or for a thread not yet
// loaded is kept for when it comes on screen -- and does not hold the frame
// loop awake meanwhile. It did: five restored tabs, or Settings, or a split,
// redrew at the display rate forever (cpu_audit: 1,200 full frames in 10 s).
inline bool scroll_bottom_due(const ecs::Pane& pane) {
    return !pane.scrollBottomPending.empty() && pane.openSession &&
           pane.openSession->summary.id == pane.scrollBottomPending;
}

inline bool pane_has_request(const ecs::Pane& pane) {
    return !pane.requestOpenId.empty() || pane.requestLoadOlder ||
           pane.findScrollPending || scroll_bottom_due(pane);
}

inline bool pane_has_pending_future(ecs::Pane& pane) {
    return pane.transcriptPending || pane.diskReadPending || pane.loadingOlder ||
           !pane.supersededTranscriptFutures.empty() ||
           !pane.supersededDiskReadFutures.empty() ||
           !pane.supersededLoadOlderFutures.empty();
}

inline bool pane_has_ready_future(ecs::Pane& pane) {
    return frame_future_ready(pane.transcriptFuture) ||
           frame_future_ready(pane.diskReadFuture) ||
           frame_future_ready(pane.loadOlderFuture) ||
           any_frame_future_ready(pane.supersededTranscriptFutures) ||
           any_frame_future_ready(pane.supersededDiskReadFutures) ||
           any_frame_future_ready(pane.supersededLoadOlderFutures);
}

inline FrameSignals collect_app_frame_signals(ecs::AppComponent& app) {
    static FrameActivityTransitions transitions;
    FrameSignals s = transitions.observe(
        false, api::disk_cache::epoch(),
        Settings::get().shortcut_revision(), Settings::get().font_revision());
    for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
        auto& pane = app.panes[i];
        s.state_request = s.state_request || pane_has_request(pane);
        s.pending_future = s.pending_future || pane_has_pending_future(pane);
        s.async_ready = s.async_ready || pane_has_ready_future(pane);
    }

    s.pending_future = s.pending_future || app.captureFuture.valid();
    s.async_ready = s.async_ready || frame_future_ready(app.captureFuture);
    s.state_request =
        s.state_request || app.requestCapture.has_value() || app.requestListRefresh ||
        !app.requestOpenTab.empty() || !app.requestSplitOpen.empty() ||
        app.requestSplitClose || app.requestSplitToggle ||
        !app.requestToggleStar.empty() || !app.requestToggleArchive.empty() ||
        !app.requestResetRowOrder.empty() || app.requestNewTask ||
        app.requestKickoff.has_value() || app.requestSend.has_value() ||
        app.requestRetryMessage.has_value() || app.composerSubmit.has_value() ||
        app.requestStream.has_value() || app.requestAuthCancel ||
        !app.requestRenameId.empty() || app.renameSubmit ||
        app.requestSettings || app.butterflyReloadRequested ||
        !app.pendingSendQueue.empty() ||
        app.refocusComposer;
    s.split_change = app.splitDragging || app.requestSplitClose ||
                     app.requestSplitToggle || !app.requestSplitOpen.empty() ||
                     app.requestTile != ecs::model::TileRequest::None;
    s.dragging = s.dragging || app.splitDragging || app.rowDrag.live;
    // Deltas waiting in the queue are the wake, not the turn itself. The
    // live bubble now exists for the whole turn, so keying this off
    // streamActive would put a minutes-long thinking state back at the
    // display rate (iss-xxxx); a delta arriving still wakes a frame at once.
    // A bubble with text in it also asks for the caret cadence, because its
    // caret blinks on the wall clock between deltas.
    s.streaming = app.streamQueue && app.streamQueue->pending() > 0;
    s.caret = s.caret || (app.streamActive && app.streamHasText);
    s.pending_future = s.pending_future || app.artifactFetchPending;
    // A store fetch in flight earns the periodic cadence, and its answer
    // wakes a frame at once. With no store configured neither is ever true.
    s.pending_future = s.pending_future || plugins::pending();
    s.async_ready = s.async_ready || plugins::ready() ||
                    hanabi::chat_widgets::heights_dirty().load();
    // THINKING (iss-xxxx) never wakes a frame: the thinking indicator is a
    // wall-clock dot + elapsed timer, so it renders correctly on frames
    // drawn for another reason (input, streaming, the 2 fps idle pulse),
    // the way Faces faces do (iss-xxxx). Before, a thinking turn pulsed at
    // 30 fps (294 frames / 10 s, ~19k allocs/s) for a dot breathing on a
    // 1.4 s period and a seconds counter. The worker finishing still wakes
    // a frame at once, through async_ready's ready-edge on
    // streamCollectFuture below; text arriving is `streaming`, at the
    // display rate.

    // A stream worker IN FLIGHT is not a per-frame wake (iss-xxxx): it lasts
    // the whole thinking state, and OR-ing the `streamCollecting` bool put a
    // pending_future entry on every thinking frame (292/292). The worker
    // finishing wakes a frame at once through async_ready's ready-edge on
    // streamCollectFuture below.
    s.pending_future =
        s.pending_future || app.listPending || app.kickoffPending ||
        app.steerPending || app.sendPending ||
        app.authBeginPending || app.renamePending || app.settingsPending ||
        app.createdAtPending || app.connectService.work != 0;
    s.async_ready = s.async_ready || frame_future_ready(app.listFuture) ||
                    frame_future_ready(app.createdAtFuture) ||
                    frame_future_ready(app.kickoffFuture) ||
                    frame_future_ready(app.steerFuture) ||
                    frame_future_ready(app.sendFuture) ||
                    frame_future_ready(app.streamCollectFuture) ||
                    frame_future_ready(app.authBeginFuture) ||
                    frame_future_ready(app.renameFuture) ||
                    frame_future_ready(app.settingsFuture) ||
                    frame_future_ready(app.connectService.pending);

    const FrameSignals lifecycle = lifecycle_frame_signals({
        .fork_request = !app.requestForkSourceId.empty(),
        .fork_pending = app.forkPending,
        .fork_ready = frame_future_ready(app.forkFuture),
        .subagent_request = app.requestSubagentRefresh,
        .subagent_pending = app.subagentListPending,
        .subagent_ready = frame_future_ready(app.subagentListFuture),
        .mute_toggle = !app.requestToggleMute.empty(),
        .toast_active = !app.toastMessage.empty() || !app.eventToasts.empty() ||
                        !app.toastOpenQueue.empty(),
    });
    s.state_request = s.state_request || lifecycle.state_request;
    s.pending_future = s.pending_future || lifecycle.pending_future;
    s.async_ready = s.async_ready || lifecycle.async_ready;
    s.timer = s.timer || lifecycle.timer;

    // A live thread wakes a frame when its refetch is DUE (ecs LiveSub), not
    // for as long as it is dirty: a dirty flag waiting out a debounce used to
    // be an immediate wake on every display callback.
    s.sse_event = s.sse_event || app.catalogFeed->has_pending.load();
    if (!app.liveSubs.empty()) {
        const auto now = std::chrono::steady_clock::now();
        for (auto& [id, live] : app.liveSubs) {
            (void)id;
            s.sse_event = s.sse_event || live.refetch_due(now);
            s.pending_future = s.pending_future || live.pending;
            s.async_ready = s.async_ready || frame_future_ready(live.future);
        }
    }

    // A pending settings save asks for no cadence of its own. The idle
    // pulse already draws twice a second, so the coalesced write lands
    // within half a second of its deadline; raising the whole window to
    // the periodic cadence for a file write held idle at 93 frames in
    // the gate's ten seconds.
    s.timer = s.timer || app.showAuth || !app.outboxRetry.empty() ||
              Settings::get().is_settings_dirty() ||
              Settings::get().get_theme_rotate_secs() > 0;
    // A focused field wants a frame when its caret toggles (ui/caret_clock.h),
    // not ten times a second; until a frame has placed it, at once.
    if (ecs::any_text_field_focused()) {
        const double next = hanabi::caret::next_toggle_at();
        s.caret = s.caret || next == 0.0 || hanabi::caret::due(hanabi::caret::wall_seconds());
    }
    // Faces faces never wake the frame loop (iss-xxxx): a face changing is a
    // few rectangles in a 10pt slot, and waking a full immediate-mode
    // rebuild for it held idle at ~25 fps (276 frames / 10 s, ~18 ms/s
    // CPU on the shared Mac, ~17k allocs/s) for a change nobody asked for. The
    // faces still animate on frames drawn for another reason -- input,
    // streaming, the 2 fps idle pulse -- with the clock jumping the gap,
    // the way the reference's CoreAnimation keyframes cost no app redraw
    // at all. Only a moving face that actually drew counts for nothing
    // here: a row scrolled away, a still face, or a paused one costs no
    // frames, and neither does a visible one.
    // An element spinner or timer that drew last frame earns the periodic
    // cadence, the same one a pending future gets. A piece scrolled away
    // stops registering, so it stops asking within a frame.
    s.timer = s.timer ||
              hanabi::element_clock::fast_due(ecs::pointer_state().frame);
    s.tooltip_dwell = ecs::pending_reveal();
    // The portal is 240ms of motion nothing else pays for, and a step
    // waiting on its snapshot needs the frame that applies it. The minimap
    // only needs a periodic frame to notice its moment is over.
    {
        const double now = ui_clock::now_seconds();
        s.animation = s.animation || app.paneZoom.pending.live ||
                      app.paneZoom.transition.running(now);
        s.timer = s.timer ||
                  (!app.paneZoom.path.nodes.empty() &&
                   now - app.paneZoom.changedAt <
                       theme::motion::kPaneZoomMinimapShowSeconds + 0.5);
    }
    s.backdrop = backdrop_moving();
    return s;
}

inline void collect_ui_frame_signals(FrameSignals& s) {
    for (auto& entity : afterhours::EntityHelper::get_entities_for_mod()) {
        if (!entity) continue;
        if (entity->has<afterhours::ui::HasScrollView>()) {
            const auto& scroll = entity->get<afterhours::ui::HasScrollView>();
            s.scrolling = s.scrolling ||
                          std::fabs(scroll.scroll_target.x -
                                    scroll.scroll_offset.x) > 0.5f ||
                          std::fabs(scroll.scroll_target.y -
                                    scroll.scroll_offset.y) > 0.5f;
            s.dragging = s.dragging || scroll.dragging_scrollbar;
        }
        if (entity->has<ecs::LayoutComponent>()) {
            const auto& layout = entity->get<ecs::LayoutComponent>();
            s.animation = s.animation ||
                          sidebar_fold_due(layout.sidebarCollapsed,
                                           layout.sidebarAnimCollapsed,
                                           layout.sidebarAnimT);
        }
        // A click nobody has read yet. HandleClicks runs after layout,
        // at the end of the frame the tap landed in, and sets
        // HasClickListener.down; the systems that build rows, cards,
        // settings nav and the plus only read that flag while building
        // the NEXT rendered frame. Nothing here said so, so with the
        // backdrop still -- off, occluded, reduced motion, or now
        // reader-idle -- that frame waited out the 500 ms idle pulse
        // and the control looked dead. It's an edge, not a level:
        // HandleClicks clears down on every entity it visits before
        // setting it for a fresh press, release or WidgetPress, so
        // this buys exactly the one frame that consumes it. The
        // UIComponent and cleanup guards are what make that promise
        // hold -- they're the entities HandleClicks actually visits,
        // and a retired one holding a stale down would otherwise wake
        // the loop forever.
        //
        // A drag listener is the same shape with different semantics.
        // HandleDrags sets down for as long as the entity is active,
        // which is as long as the button is held, so an immediate wake
        // would redraw on every display callback for a hand that's
        // holding still. It goes in `dragging` instead, which is what
        // it is: the Active cadence, the same frames a scrollbar or a
        // tab drag already gets, and pointer movement itself still
        // wakes at once.
        if (!entity->cleanup && entity->has<afterhours::ui::UIComponent>()) {
            s.pending_click =
                s.pending_click ||
                (entity->has<afterhours::ui::HasClickListener>() &&
                 entity->get<afterhours::ui::HasClickListener>().down);
            s.dragging =
                s.dragging ||
                (entity->has<afterhours::ui::HasDragListener>() &&
                 entity->get<afterhours::ui::HasDragListener>().down);
        }
        if (entity->has<ecs::TabStripComponent>()) {
            const auto& tabs = entity->get<ecs::TabStripComponent>();
            // A candidate counts too: the press frame sits at the press
            // point, so nothing has crossed the threshold yet, and without
            // frames the live pointer that would cross it waits out the
            // idle pulse.
            s.dragging = s.dragging || tabs.dragging || tabs.has_drag_candidate();
        }
    }
}

}
