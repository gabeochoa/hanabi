#pragma once

// Prompt links, applied: a parsed link becomes a draft, and nothing
// else happens until the person says so.
//
// The parser (core/prompt_link.h) already refused every shape except
// words and two small tokens. This system holds the other half of the
// boundary:
//
//   * It never sends. There is no requestSend, requestKickoff or
//     requestStream anywhere below, and a draft that opens with "/"
//     lands with the slash disarmed and the last-seen draft set to it,
//     so the composer reads it as prose somebody is reviewing -- the
//     same treatment a paste gets. Pressing Return on it sends words;
//     it can't run a command a link chose.
//   * A new conversation gets a fresh tab of its own, never the
//     kickoff surface somebody may already be typing in. A model the
//     link named stages on that draft alone.
//   * An existing thread keeps its own model, permissions and files.
//     When its composer already holds words or files -- including a
//     draft still only on disk -- the sheet below asks, showing both
//     drafts. Escape and the backdrop keep the person's.

#include <string>

#include "../api/disk_cache.h"
#include "../core/model_menu.h"
#include "../native_extras.h"
#include "../ui/overlay_lifecycle.h"
#include "../ui/secondary_surface.h"
#include "new_thread.h"
#include "ui_imports.h"

namespace ecs {

struct PromptLinkSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (!app) return;
        if (!app->promptLinkAsk) {
            // Buffers sized from the parser's caps: a prompt at the
            // character cap in four-byte characters, plus its tokens.
            static thread_local char prompt[40000];
            char thread[512] = {}, model[256] = {}, change[64] = {},
                 refusal[256] = {};
            int removed = 0;
            const int kind = native_take_prompt_link(
                thread, sizeof(thread), prompt, sizeof(prompt), model,
                sizeof(model), change, sizeof(change), refusal,
                sizeof(refusal), &removed);
            if (kind != 0) {
                Link link;
                link.kind = kind == 1   ? hanabi::prompt_link::Kind::NewThread
                            : kind == 2 ? hanabi::prompt_link::Kind::Thread
                                        : hanabi::prompt_link::Kind::Refused;
                link.thread_id = thread;
                link.prompt = prompt;
                link.model = model;
                link.change = change;
                link.refusal = refusal;
                link.removed = static_cast<std::size_t>(removed);
                apply(*app, link);
            }
        }
        if (!app->promptLinkAsk) return;
        if (app->escape == EscapeIntent::ClosePromptLink) {
            app->promptLinkAsk.reset();
            return;
        }
        render_ask(ctx, *app);
    }

  private:
    using Link = hanabi::prompt_link::Link;

    // The composer's state with its disk draft read in, exactly as the
    // composer itself would load it. Asking about an overwrite before
    // this read would call a saved draft empty and replace it unseen.
    static model::PaneState& loaded_state(int pane, const std::string& key) {
        model::PaneState& state =
            model::pane_states().touch(model::pane_key(pane, key));
        if (!state.replyDraftLoaded) {
            const api::disk_cache::Draft saved = api::disk_cache::load_draft_state(
                model::persisted_reply_key(pane, key));
            if (state.replyDraft.empty()) state.replyDraft = saved.text;
            if (state.attachments.empty()) state.attachments = saved.attachments;
            if (state.linkModel.empty()) state.linkModel = saved.link_model;
            state.persistedReplyDraft = state.replyDraft;
            state.persistedAttachments = state.attachments;
            state.persistedLinkModel = state.linkModel;
            state.replyDraftLoaded = true;
            state.lastSlashDraft = state.replyDraft;
        }
        return state;
    }

    static void place(AppComponent& app, int pane, const std::string& key,
                      const Link& link, bool stage_model) {
        model::PaneState& state = loaded_state(pane, key);
        state.replyDraft = hanabi::prompt_link::draft_text(link);
        // Prose, however it opens. lastSlashDraft moves with it so the
        // composer's typing check doesn't read the link's arrival as a
        // keystroke and arm a command nobody typed.
        state.slashArmed = false;
        state.tabExample.clear();
        state.lastSlashDraft = state.replyDraft;
        state.linkModel = stage_model ? link.model : std::string();
        state.linkNotice = hanabi::prompt_link::notice(
            link, hanabi::models::display_name(link.model), stage_model);
        api::disk_cache::save_draft_state_async(
            model::persisted_reply_key(pane, key),
            api::disk_cache::Draft{state.replyDraft, state.attachments,
                                   state.linkModel});
        state.persistedReplyDraft = state.replyDraft;
        state.persistedLinkModel = state.linkModel;
        app.view = SmartView::Chat;
        app.requestOpenTab = key;
        app.requestOpenTabPane = pane;
        app.requestOpenTabKeep = true;
        app.request_composer_focus();
        app.composerEscape.disarm();
    }

    static void apply(AppComponent& app, const Link& link) {
        using hanabi::prompt_link::Kind;
        const int pane = app.clamp_pane(app.focusedPane);
        if (link.kind == Kind::Refused) {
            app.raise_toast(link.refusal, "", AppComponent::ToastUndo::None);
            return;
        }
        if (link.kind == Kind::NewThread) {
            Pane& own = app.panes[static_cast<std::size_t>(pane)];
            if (!own.selectedId.empty() && !model::is_new_panel(own.selectedId))
                own.newThreadReturnId = own.selectedId;
            place(app, pane, model::mint_new_panel_id(), link, true);
            return;
        }
        if (link.kind != Kind::Thread) return;
        model::PaneState& state = loaded_state(pane, link.thread_id);
        if (state.editingQueued != 0 ||
            api::disk_cache::load_held_edit(link.thread_id).has_value()) {
            // The composer is rewriting a queued message. A link's
            // words in that field would be saved as the edit, which is
            // a kind of sending; the person finishes the edit first.
            app.view = SmartView::Chat;
            app.requestOpenTab = link.thread_id;
            app.requestOpenTabPane = pane;
            app.requestOpenTabKeep = true;
            app.raise_toast(
                "That thread is editing a queued message, so the link's "
                "draft wasn't put in it.",
                "", AppComponent::ToastUndo::None);
            return;
        }
        if (state.replyDraft.empty() && state.attachments.empty()) {
            place(app, pane, link.thread_id, link, false);
            return;
        }
        // Open the thread behind the question, so the person can see
        // whose draft this is about.
        app.view = SmartView::Chat;
        app.requestOpenTab = link.thread_id;
        app.requestOpenTabPane = pane;
        app.requestOpenTabKeep = true;
        app.promptLinkAsk = AppComponent::PromptLinkAsk{
            link, state.replyDraft, pane, !state.attachments.empty()};
    }

    // Enough of a draft to recognize it, cut on a character boundary.
    static std::string preview(const std::string& text) {
        if (text.size() <= 360) return text;
        std::size_t cut = 360;
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xc0) == 0x80)
            --cut;
        return text.substr(0, cut) + "\xe2\x80\xa6";
    }

    void render_ask(UIContext<InputAction>& ctx, AppComponent& app) {
        const AppComponent::PromptLinkAsk& ask = *app.promptLinkAsk;
        Entity& uiRoot = ui_imm::getUIRootEntity();
        const float sw = hanabi::viewport::width();
        const float sh = hanabi::viewport::height();
        const auto panelRect = hanabi::surface::centered(sw, sh, 520.0f, 398.0f);

        auto backdrop = button(
            ctx, mk(uiRoot, 8750),
            hanabi::surface::scrim(sw, sh, 14)
                .with_debug_name("prompt_link_backdrop"));
        if (hanabi::overlay::dismisses(static_cast<bool>(backdrop),
                                       ctx.mouse.pos.x, ctx.mouse.pos.y,
                                       panelRect)) {
            app.promptLinkAsk.reset();
            return;
        }
        auto panel = div(ctx, mk(uiRoot, 8760),
                         hanabi::surface::sheet(panelRect, 15)
                             .with_debug_name("prompt_link_panel"));

        const api::SessionSummary* summary = app.find_summary(ask.link.thread_id);
        const std::string who =
            summary != nullptr && !summary->title.empty()
                ? summary->title
                : std::string("this thread");
        div(ctx, mk(panel.ent(), 1),
            ComponentConfig{}
                .with_label("Replace the draft in " + who + "?")
                .with_size(ComponentSize{percent(1.0f), pixels(52)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(FontSize::Large)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Wrap)
                .with_roundness(0.0f)
                .with_debug_name("prompt_link_title"));
        std::string note = hanabi::prompt_link::notice(
            ask.link, hanabi::models::display_name(ask.link.model), false);
        if (ask.hasFiles) note += " Files in the composer stay either way.";
        div(ctx, mk(panel.ent(), 2),
            ComponentConfig{}
                .with_label(note)
                .with_size(ComponentSize{percent(1.0f), pixels(36)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Wrap)
                .with_roundness(0.0f)
                .with_debug_name("prompt_link_note"));

        const auto words = [&](int id, const char* label,
                               const std::string& text, const char* name) {
            div(ctx, mk(panel.ent(), id),
                ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{percent(1.0f), pixels(18)})
                    .with_margin(Margin{.top = pixels(10)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_font_weight(theme::type::EMPHASIS)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name(std::string(name) + "_label"));
            auto well = div(ctx, mk(panel.ent(), id + 1),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f), pixels(76)})
                    .with_margin(Margin{.top = pixels(4)})
                    .with_padding(Padding{.top = pixels(8), .right = pixels(10),
                                          .bottom = pixels(8), .left = pixels(10)})
                    .with_custom_background(theme::well_on(theme::panel_bg()))
                    .with_border(theme::hairline_on(theme::panel_bg()),
                                 pixels(theme::stroke::kHairline))
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_render_layer(15)
                    .with_debug_name(std::string(name) + "_well"));
            div(ctx, mk(well.ent(), 1),
                ComponentConfig{}
                    .with_label(text.empty() ? std::string("(no words, only files)")
                                             : preview(text))
                    .with_size(ComponentSize{percent(1.0f), pixels(60)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Wrap)
                    .with_roundness(0.0f)
                    .with_debug_name(name));
        };
        words(3, "Your draft", ask.existing, "prompt_link_existing");
        words(5, "From the link", hanabi::prompt_link::draft_text(ask.link),
              "prompt_link_incoming");

        auto row = div(ctx, mk(panel.ent(), 8),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(48)})
                .with_padding(Padding{.top = pixels(14)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("prompt_link_actions"));
        auto keep = button(ctx, mk(row.ent(), 1),
            hanabi::surface::action_button(110.0f, false, 15)
                .with_label("Keep mine")
                .with_margin(Margin{.right = pixels(8)})
                .with_font_size(FontSize::Medium)
                .with_justify_content(JustifyContent::Center)
                .with_debug_name("prompt_link_keep"));
        if (keep) {
            app.promptLinkAsk.reset();
            return;
        }
        auto replace = button(ctx, mk(row.ent(), 2),
            hanabi::surface::action_button(110.0f, true, 15)
                .with_label("Replace")
                .with_font_size(FontSize::Medium)
                .with_justify_content(JustifyContent::Center)
                .with_debug_name("prompt_link_replace"));
        if (replace) {
            const AppComponent::PromptLinkAsk chosen = ask;
            // The draft behind the sheet may have moved while it was
            // up. Replace only ever removes the words that were shown.
            model::PaneState& state =
                loaded_state(chosen.pane, chosen.link.thread_id);
            if (state.replyDraft != chosen.existing) {
                app.promptLinkAsk->existing = state.replyDraft;
                app.promptLinkAsk->hasFiles = !state.attachments.empty();
                return;
            }
            app.promptLinkAsk.reset();
            place(app, chosen.pane, chosen.link.thread_id, chosen.link, false);
        }
    }
};

}  // namespace ecs
