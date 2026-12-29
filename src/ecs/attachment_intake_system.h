#pragma once

// ---------------------------------------------------------------------------
// Native intake: pasted images and dropped files become composer attachments.
//
// AppKit observes (an image on the pasteboard, a file let go of over the
// window) and this is the one place that turns those observations into app
// state — the same single-owner rule the hotkey and the deep-link follow, one
// level in: the native seam latches, the frame reads, the immediate-mode core
// owns what is true.
//
// It is a SYSTEM rather than a block in main.cpp's app_frame() because
// app_frame is the windowed host loop only. The scripted-UI harness runs its
// own headless loop over the same SystemManager, so anything living in
// app_frame is invisible to every .e2e script — and an intake path no test can
// reach is one that breaks quietly. Everything here runs in both loops.
//
// Registered before the UI systems: MainPaneSystem reserves the composer strip
// from the attachment list, so the list has to be settled before it looks.
// ---------------------------------------------------------------------------

#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "../api/attachments.h"
#include "../api/disk_cache.h"
#include "../keys.h"
#include "../settings.h"
#include "../core/surface_tabs.h"
#include "../native_extras.h"
#include "components.h"
#include "keyboard_focus.h"
#include "pane_state.h"
#include "shell_layout.h"
#include "tab_model.h"  // model::effective_pane_zoom, which this file calls
#include "ui_imports.h"

namespace ecs {

struct AttachmentIntakeSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>&, float) override {
        auto* app = find_singleton<AppComponent>();
        if (!app) return;

        // Diagnostic, fires once: HANABI_DROP_TEST=<path> stages a path the
        // way a drained drop does, so the composer half stays reachable from
        // a script that only needs files staged. Scripts about the drop
        // itself use drop_files_at, which carries a point; AppKit's delivery
        // is held by tests/unit/test_file_drop_bridge.mm.
        if (!dropTestFired_) {
            ++dropTestFrames_;
            if (dropTestFrames_ >= 6) {
                dropTestFired_ = true;
                if (const char* d = std::getenv("HANABI_DROP_TEST"); d && *d) {
                    const std::string paths(d);
                    std::size_t start = 0;
                    while (start <= paths.size()) {
                        const std::size_t end = paths.find(';', start);
                        const std::string path = paths.substr(
                            start, end == std::string::npos ? std::string::npos
                                                            : end - start);
                        if (!path.empty()) add(*app, path.c_str());
                        if (end == std::string::npos) break;
                        start = end + 1;
                    }
                }
            }
        }

        // The hover, resolved to a pane here rather than in the renderer:
        // this system already decides where a drop lands, and the highlight
        // has to promise exactly that pane.
        NativeDropHover hover;
        native_file_drop_hover(&hover);
        app->fileDropHoverRowId =
            hover.active ? row_at(*app, hover.x, hover.y) : std::string();
        app->fileDropHoverPane =
            hover.active ? pane_at(*app, hover.x, hover.y) : -1;
        app->fileDropHoverSupported = hover.supported;

        // A drop is a push: whatever AppKit queued drains in one pass, so a
        // multi-file drop arrives as one drop. Refusals are collected rather
        // than written as they happen, because a good file after a refused
        // one used to clear the notice and the refused file simply wasn't
        // there, with nothing anywhere saying so.
        char path[1024];
        std::map<std::string, std::pair<api::OutgoingTarget, std::string>> refusals;
        NativeDropPoint where;
        while (native_take_dropped_file(path, sizeof(path), &where)) {
            // A sidebar row outranks the pane under it: letting go on
            // a thread's name means that thread, even though the
            // column stands over the focused pane's ground. The
            // thread opens first either way, so a refusal is said in
            // the composer the person was aiming at, not filed in a
            // thread they never see.
            const std::string row =
                where.has_location ? row_at(*app, where.x, where.y) : std::string();
            api::OutgoingTarget target;
            if (!row.empty()) {
                target.pane_index = app->clamp_pane(app->focusedPane);
                target.session_id = row;
                target.draft_key = row;
                app->bulk.lastOpened = row;
                app->requestOpenTab = row;
                app->requestOpenTabPane = target.pane_index;
                app->requestOpenTabKeep = false;
                app->requestOpenTabPin = false;
            } else {
                const int pane = where.has_location
                                     ? pane_at(*app, where.x, where.y)
                                     : app->clamp_pane(app->focusedPane);
                if (where.has_location && pane != app->clamp_pane(app->focusedPane)) {
                    // Letting go over a pane is choosing it, the way
                    // clicking it is; otherwise the chips land in a
                    // composer that isn't the one with the caret.
                    app->focusedPane = pane;
                    app->paneFocusPending = pane;
                }
                target = app->composer_target_for(pane);
            }
            if (const std::string why = add_to_target(*app, target, path);
                !why.empty())
                refusals.emplace(target.draft_key, std::pair{target, why});
        }
        for (const auto& [key, held] : refusals) {
            (void)key;
            model::pane_states()
                .touch(model::pane_key(held.first.pane_index, held.first.draft_key))
                .attachmentNotice = held.second;
        }
    }

    // The sidebar thread row under a content point, or "". The
    // rects are last frame's (components.h says why), and the point
    // also has to stand inside the sidebar card itself: a row the
    // scroll window didn't draw records no rect at all, and a drop
    // outside the card can't claim one that merely ends near it.
    static std::string row_at(const AppComponent& app, float x, float y) {
        x /= hanabi::viewport::scale();
        y /= hanabi::viewport::scale();
        if (const auto* layout = find_singleton<LayoutComponent>()) {
            const auto& bar = layout->sidebar;
            if (!layout->sidebarShown || x < bar.x || x >= bar.x + bar.width ||
                y < bar.y || y >= bar.y + bar.height)
                return std::string();
        }
        // Last drawn wins, the way the smallest pane leaf does: a
        // child row drawn over its parent's ground is the one seen.
        std::string found;
        for (const auto& row : app.rowDropTargets)
            if (x >= row.x && x < row.x + row.width && y >= row.y &&
                y < row.y + row.height)
                found = row.id;
        return found;
    }

    // The pane under a content point, or the focused pane when the point
    // isn't over a composer-bearing pane at all (the sidebar, a gutter, Home).
    // The shell frame is rebuilt from the same inputs the main pane uses, so
    // routing and drawing can't disagree; the smallest leaf wins, which is
    // what makes a Multiplex cell reachable inside the pane holding it.
    static int pane_at(const AppComponent& app, float x, float y) {
        const int focused = app.clamp_pane(app.focusedPane);
        // Native points are the view's; layout is in logical pixels.
        x /= hanabi::viewport::scale();
        y /= hanabi::viewport::scale();
        auto* layout = find_singleton<LayoutComponent>();
        const auto* window = app.layoutDocument.live_window();
        if (app.view != SmartView::Chat || layout == nullptr || window == nullptr)
            return focused;
        const auto& ws = layout->workspace;
        const model::ShellFrame frame = model::shell_frame(
            app.layoutDocument, *window,
            model::LayoutRect{ws.x, ws.y, ws.width, ws.height},
            layout->tabStripHeight, 36.0, model::effective_pane_zoom(app));
        const model::ShellLeaf* best = nullptr;
        for (const model::ShellLeaf& leaf : frame.leaves) {
            if (leaf.group_selected || !leaf.rect.contains(x, y)) continue;
            if (best == nullptr || leaf.rect.area() < best->rect.area()) best = &leaf;
        }
        if (best == nullptr) return focused;
        const int pane = app.clamp_pane(best->pane);
        // A surface has no composer to stage into. Prefer the focused pane,
        // then any pane that has one, over filing the drop where no chip can
        // ever be seen.
        const auto is_surface = [&app](int i) {
            const std::string& id = app.panes[static_cast<std::size_t>(i)].selectedId;
            return model::is_surface_tab(id) && !model::is_new_panel(id);
        };
        if (!is_surface(pane)) return pane;
        if (!is_surface(focused)) return focused;
        for (int i = 0; i < static_cast<int>(app.active_pane_count()); ++i)
            if (!is_surface(i)) return i;
        return focused;
    }

    static void refuse(AppComponent& app, const char* why) {
        const api::OutgoingTarget target = app.current_composer_target();
        auto& state = model::pane_states().touch(
            model::pane_key(target.pane_index, target.draft_key));
        state.attachmentNotice = why;
    }

    static void add(AppComponent& app, const char* path) {
        (void)add_to(app, app.clamp_pane(app.focusedPane), path);
    }

    // A capture's app-text file: an ordinary text attachment in every way
    // that sends, plus its contents for the composer card.
    static void add_capture_text(AppComponent& app, const char* path,
                                 const std::string& text) {
        (void)add_to(app, app.clamp_pane(app.focusedPane), path, text);
    }

    // The attached node that proves a target can reach this disk,
    // or "". A new thread answers from the nodes it will be born
    // with; an existing one from its catalog row and any pane that
    // has it open, because either may know nodes the other hasn't
    // been told yet. `known` says whether any node was named at
    // all, so the refusal can tell "runs elsewhere" from "has no
    // machine here".
    static std::string this_mac_node_for(const AppComponent& app,
                                         const api::OutgoingTarget& target,
                                         bool& known) {
        std::vector<std::string> nodes;
        if (target.session_id.empty()) {
            nodes = app.pendingNodeIds;
            if (nodes.empty() && !app.pendingNodeId.empty())
                nodes.push_back(app.pendingNodeId);
        } else {
            if (const auto* row = app.find_summary(target.session_id))
                for (const std::string& n : row->attached_nodes) nodes.push_back(n);
            for (const auto& pane : app.panes)
                if (pane.openSession &&
                    pane.openSession->summary.id == target.session_id)
                    for (const std::string& n : pane.openSession->attached_nodes)
                        nodes.push_back(n);
        }
        known = !nodes.empty();
        for (const std::string& n : nodes)
            if (native_node_is_this_mac(n.c_str())) return n;
        return std::string();
    }

    static std::string add_to(AppComponent& app, int pane, const char* path,
                              const std::string& captureText = {}) {
        return add_to_target(app, app.composer_target_for(pane), path, captureText);
    }

    // Stage one drop into one composer's draft, whether or not that
    // thread is open yet. Answers the refusal sentence when it
    // couldn't, having also written it where the composer reads it,
    // so a batch can put the first refusal back after later successes.
    static std::string add_to_target(AppComponent& app,
                                     const api::OutgoingTarget& target,
                                     const char* path,
                                     const std::string& captureText = {}) {
        auto& state = model::pane_states().touch(
            model::pane_key(target.pane_index, target.draft_key));
        const std::string persistedKey = model::persisted_reply_key(
            target.pane_index, target.draft_key);
        if (!state.replyDraftLoaded) {
            const api::disk_cache::Draft saved =
                api::disk_cache::load_draft_state(persistedKey);
            state.replyDraft = saved.text;
            state.attachments = saved.attachments;
            state.persistedReplyDraft = saved.text;
            state.persistedAttachments = saved.attachments;
            state.replyDraftLoaded = true;
        }
        // ONE home for a complaint. Each of these used to set the note AND
        // raise a toast, so a refused file said the same sentence twice in two
        // places and neither could be dismissed. The note feeds the composer's
        // single notice channel (ecs/composer_notice.h), which has a dismiss.
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec) && !ec) {
            // A folder is its path, and a path is only true on the
            // machine it's on. A thread that runs elsewhere refuses
            // it here, out loud: uploading the folder instead, or
            // sending a path that points at nothing there, are both
            // answers nobody asked for.
            bool known = false;
            const std::string node = this_mac_node_for(app, target, known);
            if (node.empty()) {
                state.attachmentNotice =
                    target.session_id.empty() && !known
                        ? "Pick this Mac as the new thread's node first, and a "
                          "folder can go in as its path."
                        : known
                              ? "That folder is on this Mac, and this thread "
                                "doesn't run here. Nothing was uploaded."
                              : "This thread doesn't have this Mac attached, so "
                                "a folder path here wouldn't reach it. "
                                "Nothing was uploaded.";
                return state.attachmentNotice;
            }
            std::size_t folders = 0;
            for (const auto& a : state.attachments)
                if (a.folder_path) ++folders;
            if (folders >= api::attachments::kMaxCount) {
                state.attachmentNotice =
                    "A message can carry at most five folder paths.";
                return state.attachmentNotice;
            }
            auto staged = api::attachments::stage_folder(path, node);
            if (!staged.ok) {
                state.attachmentNotice = staged.error;
                return state.attachmentNotice;
            }
            for (const auto& a : state.attachments)
                if (a.folder_path && a.path == staged.value.path) {
                    state.attachmentNotice =
                        "That folder is already in the message.";
                    return state.attachmentNotice;
                }
            state.attachments.push_back(std::move(staged.value));
            state.attachmentNotice.clear();
            api::disk_cache::save_draft_state_async(
                persistedKey,
                api::disk_cache::Draft{state.replyDraft, state.attachments});
            state.persistedAttachments = state.attachments;
            return std::string();
        }
        const api::Client* owner = target.session_id.empty()
                                       ? app.client.get()
                                       : app.client_for(target.session_id);
        if (owner && !owner->supports_attachments() && !target.session_id.empty()) {
            state.attachmentNotice = "Attachments don't work in this chat yet.";
            return state.attachmentNotice;
        }
        if (api::attachments::file_count(state.attachments) >=
            api::attachments::kMaxCount) {
            state.attachmentNotice = "A message can carry at most five files.";
            return state.attachmentNotice;
        }
        // The resize setting works here, at staging, rather than at
        // the send: the chip then shows the copy that will actually
        // go, the draft keeps it across a restart, and a picture
        // over the send cap stages instead of earning a refusal
        // the setting exists to prevent.
        std::string resized;
        if (Settings::get().get_resize_image_attachments()) {
            const std::string ext = api::attachments::lower_extension(path);
            const std::uint64_t bytes = std::filesystem::file_size(path, ec);
            if (!ec && (ext == ".png" || ext == ".jpg" || ext == ".jpeg") &&
                bytes <= api::attachments::kMaxResizeSourceBytes) {
                const std::filesystem::path temp =
                    std::filesystem::temp_directory_path(ec) /
                    (api::attachments::make_local_id() + ext);
                if (!ec && native_downscale_image(
                               path, api::attachments::kResizeLongestEdge,
                               temp.string().c_str()))
                    resized = temp.string();
            }
            ec.clear();
        }
        auto staged = api::attachments::stage(resized.empty() ? path : resized);
        if (!staged.ok) {
            if (!resized.empty()) std::filesystem::remove(resized, ec);
            state.attachmentNotice = staged.error;
            return state.attachmentNotice;
        }
        if (!resized.empty())
            staged.value.name = std::filesystem::path(path).filename().string();
        auto retained = api::disk_cache::retain_attachment(staged.value);
        if (!resized.empty()) std::filesystem::remove(resized, ec);
        if (!retained.ok) {
            state.attachmentNotice = retained.error;
            return state.attachmentNotice;
        }
        retained.value.capture_text = captureText;
        state.attachments.push_back(std::move(retained.value));
        state.attachmentNotice.clear();
        api::disk_cache::save_draft_state_async(
            persistedKey,
            api::disk_cache::Draft{state.replyDraft, state.attachments});
        state.persistedAttachments = state.attachments;
        return std::string();
    }

  private:
    bool dropTestFired_ = false;
    int dropTestFrames_ = 0;
};

}  // namespace ecs
