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
#include <map>
#include <string>
#include <vector>

#include "../api/attachments.h"
#include "../api/disk_cache.h"
#include "../keys.h"
#include "../core/surface_tabs.h"
#include "../native_extras.h"
#include "components.h"
#include "keyboard_focus.h"
#include "large_paste.h"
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
        app->fileDropHoverPane =
            hover.active ? pane_at(*app, hover.x, hover.y) : -1;
        app->fileDropHoverSupported = hover.supported;

        // A drop is a push: whatever AppKit queued drains in one pass, so a
        // multi-file drop arrives as one drop. Refusals are collected rather
        // than written as they happen, because a good file after a refused
        // one used to clear the notice and the refused file simply wasn't
        // there, with nothing anywhere saying so.
        char path[1024];
        std::map<int, std::string> refusals;
        NativeDropPoint where;
        while (native_take_dropped_file(path, sizeof(path), &where)) {
            const int pane = where.has_location
                                 ? pane_at(*app, where.x, where.y)
                                 : app->clamp_pane(app->focusedPane);
            if (where.has_location && pane != app->clamp_pane(app->focusedPane)) {
                // Letting go over a pane is choosing it, the way clicking it
                // is; otherwise the chips land in a composer that isn't the
                // one with the caret.
                app->focusedPane = pane;
                app->paneFocusPending = pane;
            }
            if (const std::string why = add_to(*app, pane, path); !why.empty())
                refusals.emplace(pane, why);
        }
        for (const auto& [pane, why] : refusals) {
            const api::OutgoingTarget target = app->composer_target_for(pane);
            model::pane_states()
                .touch(model::pane_key(target.pane_index, target.draft_key))
                .attachmentNotice = why;
        }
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

    // Stage one file into one pane's composer. Answers the refusal sentence
    // when it couldn't, having also written it where the composer reads it,
    // so a batch can put the first refusal back after later successes.
    static std::string add_to(AppComponent& app, int pane, const char* path,
                              const std::string& captureText = {}) {
        const api::OutgoingTarget target = app.composer_target_for(pane);
        auto& state = model::pane_states().touch(
            model::pane_key(target.pane_index, target.draft_key));
        const std::string persistedKey = model::persisted_reply_key(
            target.pane_index, target.draft_key);
        if (!state.replyDraftLoaded) {
            const api::disk_cache::Draft saved =
                api::disk_cache::load_draft_state(persistedKey);
            state.replyDraft = saved.text;
            state.attachments = saved.attachments;
            state.promptStash = api::disk_cache::load_prompt_stash(persistedKey);
            state.persistedReplyDraft = saved.text;
            state.persistedAttachments = saved.attachments;
            state.replyDraftLoaded = true;
        }
        // ONE home for a complaint. Each of these used to set the note AND
        // raise a toast, so a refused file said the same sentence twice in two
        // places and neither could be dismissed. The note feeds the composer's
        // single notice channel (ecs/composer_notice.h), which has a dismiss.
        const api::Client* owner = target.session_id.empty()
                                       ? app.client.get()
                                       : app.client_for(target.session_id);
        if (owner && !owner->supports_attachments() && !target.session_id.empty()) {
            state.attachmentNotice = "Attachments don't work in this chat yet.";
            return state.attachmentNotice;
        }
        if (state.attachments.size() >= api::attachments::kMaxCount) {
            state.attachmentNotice = "A message can carry at most five files.";
            return state.attachmentNotice;
        }
        auto staged = api::attachments::stage(path);
        if (!staged.ok) {
            state.attachmentNotice = staged.error;
            return state.attachmentNotice;
        }
        auto retained = api::disk_cache::retain_attachment(staged.value);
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

    // A large text paste, as a named file in the focused composer.
    // True when the paste was the composer's to answer at all -- a
    // refusal (five files already, a backend without uploads) still
    // answers it, with a notice naming the chord that pastes the
    // words instead, because quietly dropping 40 KiB into the field
    // after all would teach the reader the rule is a coin flip.
    static bool add_large_paste(AppComponent& app, const std::string& text) {
        auto prepared = hanabi::large_paste::prepare(text);
        if (!prepared) return false;
        const api::OutgoingTarget target = app.current_composer_target();
        auto& state = model::pane_states().touch(
            model::pane_key(target.pane_index, target.draft_key));
        const std::string persistedKey = model::persisted_reply_key(
            target.pane_index, target.draft_key);
        if (!state.replyDraftLoaded) {
            const api::disk_cache::Draft saved =
                api::disk_cache::load_draft_state(persistedKey);
            state.replyDraft = saved.text;
            state.attachments = saved.attachments;
            state.promptStash = api::disk_cache::load_prompt_stash(persistedKey);
            state.persistedReplyDraft = saved.text;
            state.persistedAttachments = saved.attachments;
            state.replyDraftLoaded = true;
        }
        const api::Client* owner = target.session_id.empty()
                                       ? app.client.get()
                                       : app.client_for(target.session_id);
        if (owner && !owner->supports_attachments() && !target.session_id.empty()) {
            state.attachmentNotice =
                "That paste is too large for the box, and this chat can't take "
                "files yet. Cmd+Shift+V pastes the words anyway.";
            return true;
        }
        if (state.attachments.size() >= api::attachments::kMaxCount) {
            state.attachmentNotice =
                "A message can carry at most five files. Cmd+Shift+V pastes "
                "those words into the box instead.";
            return true;
        }
        auto retained =
            api::disk_cache::retain_pasted_text(prepared->name, prepared->text);
        if (!retained.ok) {
            state.attachmentNotice = retained.error +
                                     " Cmd+Shift+V pastes the words instead.";
            return true;
        }
        state.attachments.push_back(std::move(retained.value));
        // The guard read the paste before the file was written; its
        // labels raise the same chip a key in the draft does.
        state.heldSecrets.insert(state.heldSecrets.end(),
                                 prepared->labels.begin(),
                                 prepared->labels.end());
        state.attachmentNotice.clear();
        api::disk_cache::save_draft_state_async(
            persistedKey,
            api::disk_cache::Draft{state.replyDraft, state.attachments});
        state.persistedAttachments = state.attachments;
        return true;
    }

  private:
    bool dropTestFired_ = false;
    int dropTestFrames_ = 0;
};

}  // namespace ecs
