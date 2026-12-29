#pragma once

#include <deque>
#include <memory>
#include "../api/artifact_policy.h"
#include "../api/chat_widgets.h"
#include "../api/shortcode.h"
#include "../ui/md_image.h"
#include "../ui/reading_column.h"
#include "../ui/code_wrap.h"
#include "../ui/link_globe.h"
#include "../ui/md_table_align.h"
#include "../ui/selection_quote.h"
#include "../api/list_failure.h"
#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cctype>
#include <branding.h>

// Renders the main pane (right of the sidebar, below the tab strip). Dispatches
// on AppComponent::view: the smart views (Home / Blocked / Review / Starred)
// are digest lists over the thread set; Chat renders the active tab's
// transcript as message bubbles.

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "../ui/md_blocks.h"
#include "../ui/run_text.h"
#include "../ui/md_list_gap.h"
#include "../ui/work_stretch.h"
#include "../ui/audio_player.h"
#include "../api/ask_file.h"
#include "../api/attachments.h"
#include "../ui/attachment_chip_draw.h"
#include "../ui/screen_capture.h"
#include "../api/compaction.h"
#include "../api/tool_kinds.h"
#include "../api/notice_kinds.h"
#include "../api/disk_cache.h"
#include "../test_hooks.h"
#include "../native_extras.h"
#include "../util/capture_clock.h"
#include "../util/diff.h"
#include "../util/format.h"
#include "../util/small_vector.h"
#include "../util/ellipsize.h"
#include "../util/textscan.h"
#include "../ui/harness_names.h"
#include "../ui/thinking_tags.h"
#include "../ui/thinking_elapsed.h"
#include "../ui/reader_name.h"
#include "../ui/run_outcome_label.h"
#include "../ui/tool_clock.h"
#include "../ui/transcript_chrome.h"
#include "../ui/transcript_metrics.h"
#include "../ui/transcript_display.h"
#include "../api/ask_history.h"
#include "element_card.h"
#include "../api/element_ladder.h"
#include "companion_open.h"
#include "../util/day_jump.h"
#include "markdown_host.h"
#include "keyboard_focus.h"
#include "digest_layout.h"
#include "home_buckets.h"
#include "background_pane.h"
#include "pane_geometry.h"
#include "pane_layout.h"
#include "pane_state.h"
#include "bug_report_open.h"
#include "thread_model.h"
#include "../ui/status_mark.h"
#include "../util/prof.h"
#include "../util/text_cache.h"
#include "../api/element_rows.h"
#include "../util/wrap_count.h"
#include "transcript_ledger.h"
#include "transcript_render_cache.h"
#include "redact_secrets.h"
#include "composer_strip.h"
#include "../core/surface_tabs.h"
#include "search_panel.h"
#include "catalog_boards_pane.h"
#include "artifacts_pane.h"
#include "../ui/accessibility.h"
#include "../ui/act_on_press.h"
#include "../ui/control_state.h"
#include "../ui/overlay_lifecycle.h"
#include "../ui/slash_row.h"
#include "../ui/edged_field.h"
#include "../ui/field_chrome.h"
#include "../ui/find_highlight.h"
#include "../ui/find_nav.h"
#include "../ui/link_detect.h"
#include "../ui/inline_math.h"
#include "../ui/display_math.h"
#include "../ui/md_spans.h"
#include "../ui/md_live.h"
#include "../ui/minimap.h"
#include "../ui/find_operators.h"
#include "../ui/reply_quote.h"
#include "../ui/text_select.h"
#include "../ui/inline_image.h"
#include "../ui/slash_commands.h"
#include "../ui/slash_rank.h"
#include "../ui/composer_templates.h"
#include "../ui/thread_mention.h"
#include "../ui/scroll_memory.h"
#include "scroll_keep.h"
#include "../api/session_changes.h"
#include "../ui/syntax_highlighter.h"
#include "../core/model_menu.h"
#include "../ui/effort_menu.h"
#include "../ui/fold_menu.h"
#include "../ui/measure_probe.h"
#include "../ui/secondary_surface.h"
#include "../keys.h"
#include "../return_keys.h"
#include "../settings.h"
#include "line_draw_state.h"
#include "../line_spacing.h"
#include "../ui/chart_spec.h"
#include "../text_zoom.h"
#include "text_edit_actions.h"
#include "shell_chrome.h"
#include "shell_layout.h"
#include "tab_model.h"
#include "numeric_text.h"
#include "ui_imports.h"
#include "../ui/context_menu.h"
#include "../ui/transcript_copy.h"
#include "../ui/share.h"
#include "../ui/send_chords.h"
#include "../ui/changed_files.h"
#include "../ui/unified_diff.h"
#include "../ui/diff_view.h"
#include "raw_patch_pager.h"
#include "../ui/md_table_ops.h"
#include "../ui/read_cursor.h"
#include "../ui/slash_extras.h"
#include "../ui/session_theme.h"
#include "../util/switch_probe.h"
#include "../util/send_diag.h"
#include "../util/clipboard.h"
#include "pointer_state_system.h"
#include "activate_system.h"

#include <afterhours/src/plugins/clipboard.h>

namespace ecs {

namespace find_ops = hanabi::find_ops;

// The declarations and the small helpers. Large render methods are defined
// in main_pane_unit.cpp and the main_pane_*_unit.cpp files beside it,
// grouped by what they draw, because this class defined whole in its header
// was one 23,600-line translation unit. Helpers under about forty lines
// stayed here on purpose: they're called per line and per row, and moving
// them would trade inlining for a build-graph saving nobody would feel.
struct MainPaneSystem : afterhours::System<UIContext<InputAction>> {
    // The most cards any ONE Home section renders. See the note at the
    // sections themselves; the value is Recent's original cap, shared so the
    // four sections cannot drift apart again.
    static constexpr size_t kMaxSection = 20;
    static constexpr float kPageHeaderH = 46.0f;
    model::ShellFrame shellFrame_;
    std::vector<float> composerHeights_;

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float dt) override;

    // What a submission becomes, decided in one place.
    //
    // This used to live at the top of render_composer, which put it two
    // frames from the keystroke: the field submits during one frame's
    // composer build, the next frame's composer routes it after that
    // frame's transcript is already built, and the loader appends the
    // bubble on the frame after that. SendRoutingSystem runs this
    // before the loader instead, so the bubble is in the transcript
    // the same frame builds. The composer still calls it for a
    // submission the early pass left alone -- a slash command is the
    // composer's own business, and it comes back here as `slash`.
    struct RoutedSubmission {
        std::optional<AppComponent::ComposerSubmission> slash;
        // The field this send empties, or hands a stashed draft back to.
        std::optional<std::pair<api::OutgoingTarget, std::string>> field;
    };
    static RoutedSubmission route_submission(
        AppComponent& app, AppComponent::ComposerSubmission submitted);

    // Empty (or refill) the field a send came from, by entity. The
    // widget owns its storage, so the draft alone isn't the field.
    static void set_composer_field(AppComponent& app,
                                   const api::OutgoingTarget& target,
                                   const std::string& text) {
        staged_state(target).replyDraft = text;
        const int pane = app.clamp_pane(target.pane_index);
        if (pane < 0 ||
            pane >= static_cast<int>(app.composerFieldEntities.size()))
            return;
        auto ent = afterhours::ui::UICollectionHolder::getEntityForID(
            static_cast<afterhours::EntityID>(
                app.composerFieldEntities[static_cast<std::size_t>(pane)]));
        if (!ent.valid() ||
            !ent->has<afterhours::text_input::HasTextAreaState>())
            return;
        auto& st = ent->get<afterhours::text_input::HasTextAreaState>();
        st.storage.clear();
        st.storage.insert(0, text);
        st.cursor_position = text.size();
        st.clear_selection();
    }

    // Return, read before anything builds.
    //
    // The field still owns editing, and this only takes the keystroke
    // when Return is the whole of the frame's keyboard input -- a
    // character, a Backspace or a paste riding in the same frame means
    // the field hasn't applied it yet, so the send goes the old way
    // and loses nothing. Menus keep Return too: a slash or mention
    // popover is choosing, not sending.
    static void route_early_send(AppComponent& app, afterhours::EntityID focusId);

  private:
    // The one AppComponent (transcript render needs it for expand/fold state).
    static AppComponent* app_singleton() {
        // The AppComponent is a process-lifetime singleton entity, so its
        // address is stable — cache it after the first resolve instead of
        // running an EntityQuery on every call. This function is hit MANY times
        // per frame (measured(), is_folded(), tool rows, per message), and the
        // query showed up as avoidable per-frame cost (REFACTOR_REVIEW #3).
        static AppComponent* cached = nullptr;
        if (cached != nullptr) return cached;
        auto q = afterhours::EntityQuery({.force_merge = true})
                     .whereHasComponent<AppComponent>()
                     .gen();
        cached = q.empty() ? nullptr : &q[0].get().get<AppComponent>();
        return cached;
    }

    // ---- Which pane is being built right now -------------------------------
    // Everything down to the per-message painters takes `Pane&` explicitly.
    // The five leaves below the message loop (live_query, paint_query_for,
    // fold_mode and the two that call them) do not: they are reached fifteen
    // signatures deep, and every one of them ALREADY reached for a global --
    // app_singleton() -- to answer the same question. So the global they reach
    // for is narrowed rather than added to: not "the app", but "the pane whose
    // transcript this build pass is painting".
    //
    // It is a CURSOR over the build, not state. It is set by a scoped guard at
    // the top of render_transcript and restored when that pane's build
    // returns, nothing written through it outlives the frame, and -- unlike
    // the openSession swap it replaces -- an early return in the middle of a
    // pane cannot leave one pane's session parked in the other pane's field.
    //
    // Null outside a transcript build (the composer strip, the popovers), and
    // there "the pane" means the focused one, which is what painting_pane
    // falls back to.
    static Pane*& building_pane() {
        static Pane* p = nullptr;
        return p;
    }
    struct PaneBuildScope {
        Pane* prev;
        explicit PaneBuildScope(Pane& p) : prev(building_pane()) {
            building_pane() = &p;
        }
        ~PaneBuildScope() { building_pane() = prev; }
        PaneBuildScope(const PaneBuildScope&) = delete;
        void operator=(const PaneBuildScope&) = delete;
    };
    // Which of the app's panes this is. The Pane is handed around by
    // reference, and the ONE thing a reference cannot answer is "which one of
    // the two are you" -- which the per-pane widget names and the per-pane
    // memory keys both have to know.
    static int pane_index(const AppComponent& app, const Pane& pane) {
        for (std::size_t i = 1; i < app.panes.size(); ++i)
            if (&pane == &app.panes[i]) return static_cast<int>(i);
        return 0;
    }
    // This pane's view of a thread (pane_state.h): the ledger, the render
    // cache and the scroll state all take this key, and nothing the composer
    // owns does.
    static std::string view_key(const AppComponent& app, const Pane& pane,
                                const std::string& id) {
        return model::transcript_view_key(pane.layoutTabs,
                                          pane_index(app, pane), id);
    }
    static std::string rollup_key(const AppComponent& app, const Pane& pane) {
        return model::subagent_rollup_key(
            pane.layoutTabs, pane_index(app, pane),
            pane.openSession ? pane.openSession->summary.id : std::string());
    }

    // ---- Per-pane widget names (afterhours_gaps.md #147) -------------------
    // A scroll view is reachable from outside this app ONLY by its debug name
    // (src/util/soak.h, scroll_named), so with two panes on screen a name that
    // used to identify one widget identifies two and the driver gets whichever
    // the entity walk reaches first. Pane 0 keeps the name it has always had,
    // so every existing driver, gate and assertion addresses exactly what it
    // addressed before; pane 1 gets its own.
    //
    // A static table returned BY REFERENCE rather than two literals at the
    // call site. Both names are inside libc++'s 22-character small-string
    // buffer (measured: capacity 22, heap allocation starts at 23), so this
    // saves no allocation and is not claimed to -- it is here so the two
    // spellings sit next to each other, one line apart, instead of at two
    // ends of an 8,800-line file where they can drift.
    static const std::string& scroll_name(int paneIndex) {
        // Grown on demand and never shrunk. A fixed table clamped
        // pane 32 and everything past it onto one name, which is the
        // collision this function exists to prevent.
        static std::vector<std::string> names{"transcript_scroll"};
        const std::size_t at = static_cast<std::size_t>(std::max(0, paneIndex));
        while (names.size() <= at)
            names.push_back("transcript_scroll_" +
                            std::to_string(names.size() + 1));
        return names[at];
    }

    static Pane* painting_pane() {
        if (Pane* p = building_pane()) return p;
        AppComponent* app = app_singleton();
        return app == nullptr ? nullptr : &app->pane();
    }

    static void header(UIContext<InputAction>& ctx, Entity& parent,
                       const std::string& title, const std::string& sub,
                       float titlePx = theme::type::LG);

    // The connecting banner: 31pt in the header's own ground, a three-dot
    // ellipsis and "Your last copy" on the left, the copy's age on the
    // right. The transcript under it is the real one, header and all.
    static float connecting_banner(UIContext<InputAction>& ctx, Entity& parent,
                                   Pane& pane, float paneW);

    // The earlier-history row at the top of the column. At rest it's the
    // reader's control; while a page is in flight it's three quiet dots
    // in a row of their own, not a labelled pill floating over the
    // divider behind it.
    static void earlier_history_row(UIContext<InputAction>& ctx, Entity& parent,
                                    Pane& pane, float colW);

    // Floating "jump to bottom" button: a small circular down-chevron pinned
    // to the bottom-right of the transcript pane (just above the composer),
    // shown only when the user has scrolled up. Clicking snaps the transcript
    // scroll to the newest message, placed from the transcript
    // scroll itself -- its top and height, so a refusal banner can't leave
    // the button behind. pinnedY is the ledger's exact bottom this frame,
    // because a sentinel would clamp against last frame's content size.
    static void jump_to_bottom_button(UIContext<InputAction>& ctx,
                                      Entity& parent, Entity& scrollEnt,
                                      AppComponent& app, Pane& pane,
                                      float paneW, float listTop, float listH,
                                      float pinnedY);

    // Centered "loading this thread" spinner: a small accent ring + caption.
    // Shown when the transcript is fetching a DIFFERENT thread than what's
    // currently displayed (a fresh switch), so the UI stays interactive with a
    // clear indicator instead of a blank/empty pane or wrong content. The
    // async loader (data layer) sets transcriptState=Loading + transcriptLoadingId
    // immediately on switch, so this paints on the very next frame while the
    // heavy fetch/parse runs on a worker (never the UI thread).
    static void loading_spinner(UIContext<InputAction>& ctx, Entity& parent,
                                const std::string& caption);

    // A pane whose surface this build cannot draw yet, or cannot draw at all.
    // The words come from the vocabulary (surface_tabs.h) so a layout from a
    // newer build, a board waiting on the catalog and an empty grid cell stay
    // three different sentences, and none of them is a blank pane.
    static void panel_placeholder(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
                                  const std::string& id);
    // A configured page in the pane body: a slim navigation row under the
    // strip, which already carries the title and the close button, over
    // the placeholder the native view covers. The shell recorded the host
    // rect before this ran; nothing here knows where the pane stands.
    static void render_web_panel_pane(UIContext<InputAction>& ctx, Entity& parent,
                                      AppComponent& app, const std::string& tabId,
                                      float paneW, float paneH);
    static void render_welcome_pane(UIContext<InputAction>& ctx, Entity& parent,
                                    AppComponent& app, Pane& pane,
                                    float paneW, float paneH);

    static void note(UIContext<InputAction>& ctx, Entity& parent,
                     const std::string& text, float paneW, Pane& pane);

    // A transcript fetch failed while a copy is on screen. Rows stay
    // readable under it; an empty copy gets this instead of a claim that
    // the conversation hasn't started. Retry repeats the read that
    // failed and stays disabled while another read owns the pane, so the
    // banner can't race the answer it's waiting for.
    static float fetch_failure_banner(
        UIContext<InputAction>& ctx, Entity& parent, Pane& pane,
        const AppComponent::TranscriptFetchFailure& failure, float paneW);

    // A representative glyph (drawn shape) for a smart view's empty state.
    enum class EmptyGlyph { Check, Inbox, Star, Archive, None };
    static EmptyGlyph view_glyph(SmartView v) {
        switch (v) {
            case SmartView::Blocked:
            case SmartView::Review:  return EmptyGlyph::Check;
            case SmartView::Starred: return EmptyGlyph::Star;
            case SmartView::Archived:return EmptyGlyph::Archive;
            default:                 return EmptyGlyph::Inbox;
        }
    }
    // A polished, VERTICALLY-CENTERED empty state (a soft glyph + a message),
    // instead of a top-left note — the Apple-native "intentional empty" look.
    // Centered in the pane's usable height (paneH minus the header).
    // The thread list could not be read and there is nothing saved to show.
    void list_failure_card(UIContext<InputAction>& ctx, Entity& wrap, AppComponent& app, float w) {
        const auto v = api::list_failure::view_for(app.listError, product_branding::kAppName);
        list_extent(26.0f + 8.0f + 40.0f + 12.0f + 30.0f);
        div(ctx, mk(wrap, 820),
            ComponentConfig{}
                .with_label(v.headline)
                .with_size(ComponentSize{pixels(w), pixels(26)})
                .with_margin(Margin{.top = pixels(8)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::H1)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("list_failure_headline"));
        div(ctx, mk(wrap, 821),
            ComponentConfig{}
                .with_label(v.detail)
                .with_size(ComponentSize{pixels(w), pixels(40)})
                .with_margin(Margin{.top = pixels(8)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("list_failure_detail"));
        if (button(ctx, mk(wrap, 822),
                   ComponentConfig{}
                       .with_label("Try again")
                       .with_size(ComponentSize{pixels(110), pixels(30)})
                       .with_margin(Margin{.top = pixels(12)})
                       .with_custom_background(theme::button_primary())
                       .with_custom_text_color(theme::window_bg())
                       .with_font_size(theme::type::SM)
                       .with_corner_radius(hanabi::surface::kControlCorner)
                       .with_cursor(afterhours::ui::CursorType::Pointer)
                       .with_debug_name("list_failure_retry")))
            app.requestListRefresh = true;
    }

    static void empty_state(UIContext<InputAction>& ctx, Entity& parent,
                            EmptyGlyph glyph, const std::string& title,
                            const std::string& detail, float paneW,
                            float paneH);

    // Content wrapper capped so the reading column stays comfortable but fills
    // more of the wide (~820px) main pane than the old 720 cap did (which left
    // a ~76px dead margin on the right). 900px keeps line lengths sane while
    // reading as an intentionally-composed column, not a half-used pane. When
    // the pane is narrower than the cap the wrap just tracks the pane width.
    // Left-aligned so it lines up with the header title's left inset (the
    // header is a separate fixed row, so left-align keeps the h1 and the card
    // column on the same left edge rather than drifting apart).
    // Shared reading-column width: the wrap caps at kCap but tracks a narrower
    // pane. Callers pass the FULL pane width; the wrap sits inside a scroll
    // padded 24px each side, so the usable inner width is paneW - 48.
    static constexpr float kWrapCap = 900.0f;
    // ONE content inset shared by the transcript header, message body, and
    // composer so their left edges line up (Apple-native: a single consistent
    // margin, not three slightly-different paddings). 24px matches the mock's
    // .hdr padding (16px 24px).
    static constexpr float kContentInset = 24.0f;
    // The text factor of the pane being built, which isn't always the
    // stored zoom: a Multiplex mini window scales its text to 90% through
    // the text scale rather than a transform, so its prose, composer, queue
    // and cards are smaller while its strip keeps its own ladder. Zero
    // means no pane is being built, and there the stored zoom is the answer.
    static double& pane_text_factor_ref() {
        static double value = 0.0;
        return value;
    }
    static double text_zoom() {
        return pane_text_factor_ref() > 0.0 ? pane_text_factor_ref()
                                            : Settings::get().get_text_scale();
    }
    static double pane_factor(bool mini) {
        return Settings::get().get_text_scale() *
               (mini ? theme::geometry::multiplex::kMiniTextScale : 1.0);
    }
    // One pane's text factor, for as long as that pane is measured or built.
    // It moves no ramp by itself: pane chrome has to hold at 90% prose, so
    // the column opens its own point-scale scope and the dock asks for
    // text_points where its words belong to the prose. The theme carries
    // the same factor because element cards and keycaps size their code
    // face from it without knowing which pane they're in.
    struct PaneTextScope {
        double prev;
        float prevTheme;
        explicit PaneTextScope(double factor)
            : prev(pane_text_factor_ref()), prevTheme(theme::type::text_factor()) {
            pane_text_factor_ref() = factor;
            theme::type::set_text_factor(static_cast<float>(factor));
        }
        ~PaneTextScope() {
            pane_text_factor_ref() = prev;
            theme::type::set_text_factor(prevTheme);
        }
        PaneTextScope(const PaneTextScope&) = delete;
        PaneTextScope& operator=(const PaneTextScope&) = delete;
    };
    // Which composer is being measured or built. A new conversation types a
    // step up from a reply -- 16, the title step, against 12 -- and one
    // composer serves both, so its line and box have to know which one they
    // are. A cursor over the build, like the pane above it.
    static bool& composer_kickoff_ref() {
        static bool value = false;
        return value;
    }
    static bool& new_chat_capsule_ref() {
        static bool value = false;
        return value;
    }
    struct ComposerTypeScope {
        bool prev;
        bool prevCapsule;
        explicit ComposerTypeScope(bool kickoff, bool capsule = false)
            : prev(composer_kickoff_ref()), prevCapsule(new_chat_capsule_ref()) {
            composer_kickoff_ref() = kickoff;
            new_chat_capsule_ref() = capsule;
        }
        ~ComposerTypeScope() {
            composer_kickoff_ref() = prev;
            new_chat_capsule_ref() = prevCapsule;
        }
        ComposerTypeScope(const ComposerTypeScope&) = delete;
        ComposerTypeScope& operator=(const ComposerTypeScope&) = delete;
    };
    static float composer_points() {
        return composer_kickoff_ref() ? theme::type::HEADING_PT
                                      : theme::type::INPUT_PT;
    }
    // The New Chat form's one geometry (reference sheet 07): the welcome
    // page and the composer caller both read it, so the pill, the name
    // card, the capsule and the hints can't disagree about the column or
    // where the stack starts. The harness card isn't here yet, so the
    // hints take their 330 gate; when it lands, its height and the 780
    // gate belong in this function rather than at either call site.
    struct NewChatForm {
        float x = 0.0f;
        float w = 0.0f;
        float top = 0.0f;
        float name_y = 0.0f;
        float composer_y = 0.0f;
        float hints_y = 0.0f;
        bool sharing = false;
        bool hints = false;
    };
    static constexpr float kNewChatNameH = 60.0f;
    static NewChatForm new_chat_form(float paneW, float paneH, float composerH) {
        NewChatForm f;
        const float inset = paneW < 600.0f ? 16.0f : 40.0f;
        const float available = std::max(0.0f, paneW - 2.0f * inset);
        f.w = std::max(std::min(available, 720.0f), 0.65f * available);
        f.x = std::max(0.0f, (paneW - f.w) * 0.5f);
        f.sharing = paneH >= 280.0f;
        f.hints = paneH >= 330.0f;
        const float headerH = 38.0f + (f.sharing ? 28.0f : 0.0f);
        const float headerGap = f.hints ? 18.0f : 4.0f;
        const float hintsH = f.hints ? 38.0f : 0.0f;
        const float total = headerH + headerGap + kNewChatNameH + 12.0f +
                            composerH + hintsH;
        f.top = std::max(0.0f, (paneH - total) * 0.5f);
        f.name_y = f.top + headerH + headerGap;
        f.composer_y = f.name_y + kNewChatNameH + 12.0f;
        f.hints_y = f.composer_y + composerH + 18.0f;
        return f;
    }
    // The face's own line at `pt`, from the measured table. The reference
    // adds nothing at 100%, so a pinned pitch is only ever right for one
    // face: 12 is 15 in both faces, 16 is 20 in the chrome face and 18 in
    // the system one.
    static float chrome_line_pt(float pt) {
        const std::string& choice = Settings::get().get_font_choice();
        const bool system =
            choice == "system" ||
            (choice == "default" && hanabi::fonts::default_source() == "system");
        const auto measured = theme::type_scale::measured_line_height(
            system ? theme::type_scale::MeasuredFace::System
                   : theme::type_scale::MeasuredFace::Chrome,
            pt);
        return measured ? *measured : std::round(pt * 1.25f);
    }
    static float composer_font_px() {
        return theme::type::chrome_points(composer_points()) *
               static_cast<float>(text_zoom());
    }
    // Code at a requested point size. Thirteen is a ratio rather than a
    // drawn size, so the request scales by the reader's resolved code size
    // over 13 and rounds -- a 12pt block at 90% draws 11, not 10.8, and
    // inline code matching 13pt prose draws 12. Code never takes a side's
    // size, which is why the zoom is the only factor here.
    static float code_px_for(float requested_pt) {
        const float points = std::round(
            requested_pt * static_cast<float>(text_zoom()) *
            hanabi::fonts::code_resolved_points() /
            theme::type_scale::kCodeReferenceSize);
        return points * hanabi::fonts::mono_point_scale();
    }
    static double side_zoom(bool user) { return Settings::get().get_side_text_scale(user); }
    static bool any_side_zoom() { return side_zoom(true) != 1.0 || side_zoom(false) != 1.0; }
    static double& side_pitch_factor() {
        static double value = 1.0;
        return value;
    }
    // The face the bubble being measured or drawn wears, and the chrome
    // scale it replaced. Measurement reads the same value the draw does,
    // because a wrap taken in one face and drawn in another clips.
    static std::string& message_face_ref() {
        static std::string value;
        return value;
    }
    static float& chrome_scale_ref() {
        static float value = 1.0f;
        return value;
    }
    static float caption_px(float pt = 10.0f) {
        return pt * (message_face_ref().empty() ? theme::type::point_scale()
                                                 : chrome_scale_ref());
    }
    static std::string measure_face() {
        return message_face_ref().empty()
                   ? std::string(afterhours::ui::UIComponent::DEFAULT_FONT)
                   : message_face_ref();
    }
    struct SideScale {
        float prev;
        double prevPitch;
        std::string prevFace;
        float prevChrome;
        explicit SideScale(bool user)
            : prev(theme::type::point_scale()), prevPitch(side_pitch_factor()),
              prevFace(message_face_ref()), prevChrome(chrome_scale_ref()) {
            const double z = side_zoom(user);
            side_pitch_factor() = prevPitch * z;
            // Chrome inside the bubble keeps the column's chrome scale. A
            // side's size scales its prose, headings and tables, not its
            // timestamps or code headers, and multiplying by z here grew
            // both for a reader who only asked for larger replies.
            chrome_scale_ref() = prev;
            const hanabi::fonts::Face face = side_face_info(user);
            message_face_ref() = face.name;
            if (!face.name.empty())
                theme::type::set_point_scale(
                    face.point_scale * static_cast<float>(text_zoom() * z));
            else if (z != 1.0)
                theme::type::set_point_scale(prev * static_cast<float>(z));
        }
        ~SideScale() {
            theme::type::set_point_scale(prev);
            side_pitch_factor() = prevPitch;
            message_face_ref() = prevFace;
            chrome_scale_ref() = prevChrome;
        }
        SideScale(const SideScale&) = delete;
        SideScale& operator=(const SideScale&) = delete;
    };
    // A whole line in the real italic, where this machine has one. The
    // scope moves the measure face with the drawn one, because a quote
    // wrapped upright and drawn italic clips its last line; with no italic
    // file it changes nothing.
    struct ItalicLine {
        std::string prev;
        bool moved = false;
        explicit ItalicLine(bool slanted) : prev(message_face_ref()) {
            if (!slanted) return;
            const std::string face = hanabi::fonts::italic_face(prev);
            if (face.empty()) return;
            message_face_ref() = face;
            moved = true;
        }
        ~ItalicLine() {
            if (moved) message_face_ref() = prev;
        }
        ItalicLine(const ItalicLine&) = delete;
        ItalicLine& operator=(const ItalicLine&) = delete;
    };
    // A table body is regular whatever weight the side wears. The font
    // loader registers @regular as a base of its own, so bold and italic
    // runs inside a cell still resolve to real faces.
    struct RegularMessageFace {
        std::string prev;
        bool moved = false;
        explicit RegularMessageFace(bool regular) : prev(message_face_ref()) {
            if (!regular || prev.empty()) return;
            message_face_ref() = prev + "@regular";
            moved = true;
        }
        ~RegularMessageFace() {
            if (moved) message_face_ref() = prev;
        }
        RegularMessageFace(const RegularMessageFace&) = delete;
        RegularMessageFace& operator=(const RegularMessageFace&) = delete;
    };
    static float zoomed(float px) { return std::round(px * static_cast<float>(text_zoom())); }
    // The font's own line height: 15 for a 12pt reply, where this used to
    // pin 21 and make a three-line draft visibly airier than the message it
    // became.
    static float composer_line_h() { return zoomed(chrome_line_pt(composer_points())); }
    static std::string zoom_key() {
        if (text_zoom() == 1.0 && !any_side_zoom() &&
            Settings::get().get_line_spacing() == hanabi::line_spacing::kDefault)
            return std::string();
        return "|z" + std::to_string(theme::type::BODY) + "/" + std::to_string(line_pitch()) + "/" +
               std::to_string(line_gap()) + "/" + std::to_string(code_line_pitch()) + "/" +
               std::to_string(Settings::get().get_line_spacing()) + "/u" +
               std::to_string(side_zoom(true)) + "/a" + std::to_string(side_zoom(false));
    }

    static constexpr size_t kComposerMaxRows = 6;
    // The outlined box at ONE row. Every reference measurement in the composer
    // band below is written against it (the box is y=884..930 on
    // ref/01_home.png), so it is the anchor and growth is added to it rather
    // than derived through the field.
    static constexpr float kComposerBoxH1 = 56.0f;

    static size_t composer_max_rows() {
        return new_chat_capsule_ref() ? 12 : kComposerMaxRows;
    }
    static size_t composer_rows_clamped(size_t rows) {
        const size_t most = composer_max_rows();
        return rows < 1 ? 1 : rows > most ? most : rows;
    }
    static float composer_base_h() {
        return new_chat_capsule_ref() ? 144.0f : kComposerBaseH;
    }
    static float composer_box_h(size_t rows) {
        // The floor follows text zoom, (56 * entryScale).rounded(), while
        // the 120 ceiling doesn't move. composer_extra_h still measures
        // against the unscaled 56 in the 98 base, so a zoomed field grows
        // the dock and a shrunk one gives the transcript its points back.
        if (new_chat_capsule_ref())
            return std::clamp(static_cast<float>(composer_rows_clamped(rows)) *
                                      composer_line_h() + 12.0f,
                              zoomed(83.0f),
                              12.0f * composer_line_h() + 12.0f);
        return std::clamp(static_cast<float>(composer_rows_clamped(rows)) *
                                  composer_line_h() + 12.0f,
                          zoomed(kComposerBoxH1), 120.0f);
    }
    static float composer_extra_h(size_t rows) {
        return composer_box_h(rows) -
               (new_chat_capsule_ref() ? 83.0f : kComposerBoxH1);
    }

    // The FIELD's height, which is not the box's and is not a round number.
    //
    // text_area gives its field a fixed padding of h720(4) top and bottom --
    // a 720p-REFERENCE size, so it resolves to 4 * screenH/720 each, 5.27 at
    // this app's 949 and 4.22 at the scripted suite's 760. Its own auto-grow
    // then sizes the field `rows * line_height + kVerticalPadding` with
    // kVerticalPadding a raw `8.f` (text_area.h:21, :141). The two agree at
    // exactly one screen height, 720. Above it the field is SHORTER than the
    // padding it carries plus the lines it holds, and the last line div hangs
    // out of its own parent's content box -- 21.0 in an 18.5 box, over by 2.5,
    // which is what `make bounds-gate` caught the moment this composer became
    // a text_area. (The comment used to cite gap #309, which has never
    // existed in the ledger or the index -- at origin/main either; the
    // finding is real, the id was not.)
    //
    // So the field's height is stated here instead, with the padding resolved
    // the way the widget will actually resolve it, and with_auto_grow is not
    // used -- it would put `+ 8` back. The box above is unaffected: it stays
    // 46 at one row whatever the padding resolves to, so nothing in the
    // reference band moves.
    static float composer_field_pad() {
        float h = 720.0f;
        if (auto* pcr = afterhours::EntityHelper::get_singleton_cmp<
                afterhours::window_manager::ProvidesCurrentResolution>())
            h = static_cast<float>(pcr->current_resolution.height);
        return 8.0f * h / 720.0f;
    }
    static float composer_field_h(size_t rows) {
        // Never taller than the box it sits in, in the box's own terms:
        // the box carries 12 around its lines where the field carries its
        // resolved padding, so the ceiling is the box with that swapped.
        // Uncapped, a six-row field stood 134 tall inside a 120 box, the
        // widget saw a viewport every row fitted, and the row the caret
        // was on painted under the toolbar instead of scrolling into
        // view. Below the ceiling the two numbers agree exactly, so
        // nothing that fits moves.
        return std::min(static_cast<float>(composer_rows_clamped(rows)) *
                                composer_line_h() +
                            composer_field_pad(),
                        composer_box_h(rows) - 12.0f + composer_field_pad());
    }
    static float wrap_width(float paneW) {
        float innerW = paneW - 48.0f;
        return innerW < kWrapCap ? innerW : kWrapCap;
    }

    static Entity& centered_wrap(UIContext<InputAction>& ctx, Entity& scroll,
                                 int id, float innerW,
                                 float cap = kWrapCap, bool center = false,
                                 float availW = 0.0f) {
        float wrapW = innerW < cap ? innerW : cap;
        (void)center;
        (void)availW;
        auto row = div(ctx, mk(scroll, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_justify_content(JustifyContent::FlexStart)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sv_center"));
        auto wrap = div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(wrapW), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sv_wrap"));
        return wrap.ent();
    }

    // A one-line note under a digest's header (the Pinned view's "where your
    // pins live"); empty draws nothing. Set by the caller for one call.
    std::string digestNote_;
    static constexpr float kDigestNoteH = 22.0f;

    // ---------------- Digest views (Blocked / Review / Starred) ------------
    template <typename Pred>
    void render_digest(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app, const std::string& title,
                       float paneW, float paneH, Pred pred,
                       const std::string& emptyTitle,
                       const std::string& emptyDetail,
                       bool includeCold = false) {
        // Reused across frames so the collection costs no allocation once the
        // catalog has been seen at its largest. clear() keeps the capacity;
        // the old local vector malloc'd a pointer per matching session on
        // EVERY frame -- the same round trip sidebar.collect was taught to
        // stop making, one pane over.
        std::vector<const api::SessionSummary*>& rows = digestRows_;
        rows.clear();
        {
            hanabi::prof::Scope _t("digest.collect");
            hanabi::prof::AllocScope _a("digest.collect.allocs");
            for (const auto& s : app.sessions)
                if (pred(s)) rows.push_back(&s);
            if (includeCold) {
                // The Archived digest is the one screen that lists the
                // whole archive, so it's the one that hydrates it -- once
                // a catalog generation, and the rows go when another
                // digest takes the pane.
                if (digestColdGeneration_ != app.coldSessions.generation()) {
                    digestColdGeneration_ = app.coldSessions.generation();
                    digestCold_.clear();
                    app.scan_cold([&](const api::SessionSummary& row) {
                        if (pred(row)) digestCold_.push_back(row);
                    });
                }
                for (const auto& s : digestCold_) rows.push_back(&s);
                std::stable_sort(rows.begin(), rows.end(),
                                 [](const auto* a, const auto* b) {
                                     return a->updated_at > b->updated_at;
                                 });
            } else if (!digestCold_.empty()) {
                digestCold_.clear();
                digestColdGeneration_ = 0;
            }
        }

        header(ctx, parent, title, std::to_string(rows.size()), theme::type::H1);
        const float noteH = digestNote_.empty() ? 0.0f : kDigestNoteH;
        if (!digestNote_.empty())
            div(ctx, mk(parent, 3),
                ComponentConfig{}
                    .with_label(digestNote_)
                    .with_size(ComponentSize{pixels(std::max(40.0f, paneW - 48.0f)), pixels(kDigestNoteH)})
                    .with_margin(Margin{.left = pixels(24)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("digest_sync_note"));

        if (rows.empty()) {
            empty_state(ctx, parent, view_glyph(app.view), emptyTitle, emptyDetail, paneW, paneH - noteH);
            return;
        }

        float listH = paneH - kPageHeaderH - noteH;
        // The audit is a real row when it is on, so the list gives it the
        // height rather than overflowing the pane by it.
        if (hanabi::test_hooks::card_audit()) listH -= 16.0f;
        if (listH < 40.0f) listH = 40.0f;
        auto scroll = div(ctx, mk(parent, 2),
            preset::ScrollPanel()
                .with_size(ComponentSize{percent(1.0f), pixels(listH)})
                .with_custom_background(theme::chrome::content())
                .with_padding(Padding{.top = pixels(6), .right = pixels(24),
                                      .bottom = pixels(6), .left = pixels(24)})
                .with_debug_name("digest_scroll"));
        // (scrollbar now drawn by afterhours)
        hanabi::apply_scroll_prefs(scroll.ent());
        // Each digest view keeps its own place, across a trip away and a
        // switch between them (they share this one scroll entity).
        keep_place(scroll.ent(), digestScroll_, static_cast<int>(app.view));

        int i = 0;
        Entity& wrap = centered_wrap(ctx, scroll.ent(), 9000, paneW - 48.0f);
        const float cardW = wrap_width(paneW);

        // Which of the matched cards is on screen. The list is not shortened:
        // the two spacers below are the exact height of the cards that were
        // skipped, so the content size, the scrollbar thumb, the clamp and the
        // y of any given card are the numbers they would have been with all of
        // them built. Blocked's job is to show everything blocked on you and
        // it still does -- this is docs/perf/SCROLL.md's fix for the sidebar's
        // rows, which is why it is a window and not the cap Home uses.
        const int n = static_cast<int>(rows.size());
        pitches_.clear();
        pitches_.reserve(static_cast<size_t>(n));
        {
            hanabi::prof::Scope _t("digest.pitch");
            hanabi::prof::AllocScope _a("digest.pitch.allocs");
            for (const auto* s : rows)
                pitches_.push_back(
                    digest::card_pitch(*s, false, subScratch_));
        }

        float viewH = 0.0f, offsetY = 0.0f, targetY = 0.0f;
        if (scroll.ent().has<afterhours::ui::HasScrollView>()) {
            const auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
            viewH = sv.viewport_or_zero().y;
            offsetY = sv.scroll_offset.y;
            targetY = sv.scroll_target.y;
        }
        // Frame one has measured nothing, and "build the lot until it has" is
        // not a harmless fallback here: nothing retires a widget (gap upstream 2393fe3),
        // so one uncapped frame mints four entities per matched session and
        // the app carries all 2276 of them for the rest of the process. The
        // frame after it builds thirty and the census still reads 2276.
        //
        // listH is the height this pane just asked the scroll view to be, so
        // it is the viewport to within its own 12 px of padding -- a guess
        // that is one card out, on one frame, against a plateau that never
        // comes down. It is also why every measurement in this branch is an
        // entity count and not only a frame time: the frame time was already
        // right with the fallback in.
        if (viewH <= 0.0f) viewH = listH;
        const digest::CardWindow win = digest::card_window(
            n, [this](int k) { return pitches_[static_cast<size_t>(k)]; },
            viewH, offsetY, targetY);

        // The keyboard cursor walks EVERY row, built or not. Its order is the
        // list's order and its y is a sum over the list's heights, so arrowing
        // off the bottom of the window scrolls to a card the next frame builds
        // rather than stopping at the edge of what happens to be on screen.
        // This is why digest_card is told not to do its own bookkeeping below:
        // it would count the built cards a second time and put every skipped
        // one at the wrong y.
        for (int k = 0; k < n; ++k) {
            const float h = pitches_[static_cast<size_t>(k)];
            listRows_.push_back(rows[static_cast<size_t>(k)]->id);
            if (!app.listCursorId.empty() &&
                rows[static_cast<size_t>(k)]->id == app.listCursorId) {
                listCursorY_ = listY_;
                listCursorH_ = h;
            }
            list_extent(h);
        }

        hanabi::prof::Scope _tbuild("digest.build");
        hanabi::prof::AllocScope _abuild("digest.build.allocs");
        card_spacer(ctx, wrap, 90, win.above);
        // Keyed on the window SLOT, never the card index. mk() retains an
        // entity per distinct id forever and nothing retires one (gap upstream 2393fe3),
        // so index keys would mint four entities for every card ever scrolled
        // past -- the virtualization would be perfect and the leak would be
        // exactly the one it was written to remove. SCROLL.md section 3
        // measured that at +180 live blocks per 1000 frames on the sidebar.
        for (int k = win.first; k < win.last; ++k)
            digest_card(ctx, wrap, ++i, *rows[static_cast<size_t>(k)], app,
                        false, cardW, false, false);
        card_spacer(ctx, wrap, 91, win.below);

        cardsBuilt_ = i;
        cardsMatched_ = n;
        cardsFirst_ = win.first;
        hanabi::test_hooks::card_audit_counts() = {i, n, win.first};
        digest_audit(ctx, parent);
        scroll_cursor_into_view(scroll.ent(), listH);
    }

    // The stand-in for cards that were not built. One entity, the exact height
    // of the cards it replaces, so every measurement downstream of it is the
    // number it would have been.
    void card_spacer(UIContext<InputAction>& ctx, Entity& parent, int id,
                     float h) {
        if (h <= 0.0f) return;
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("digest_spacer"));
    }

    void home_cards(UIContext<InputAction>& ctx, Entity& wrap,
                    AppComponent& app,
                    const std::vector<const api::SessionSummary*>& rows,
                    size_t cap, float cardW, bool emphasizeMeta, bool grouped,
                    int spacerBase, int& shown, float viewH, float offsetY,
                    float targetY);

    // Reused across frames so the pitch pass costs no allocation once the
    // catalog has been seen at its largest. clear() keeps the capacity.
    std::vector<float> pitches_;
    int homeMatched_ = 0;
    int homeFirstBuilt_ = -1;
    std::vector<const api::SessionSummary*> digestRows_;
    std::deque<api::SessionSummary> digestCold_;
    std::uint64_t digestColdGeneration_ = 0;
    model::HomeBuckets homeBuckets_{kMaxSection};
    std::string subScratch_;

    // The cards this frame BUILT, against the sessions that matched, and the
    // row the build started at. See test_hooks::card_audit.
    int cardsBuilt_ = 0;
    int cardsMatched_ = 0;
    int cardsFirst_ = 0;

    void digest_audit(UIContext<InputAction>& ctx, Entity& parent) {
        if (!hanabi::test_hooks::card_audit()) return;
        div(ctx, mk(parent, 8),
            ComponentConfig{}
                .with_label("digest cards " + std::to_string(cardsBuilt_) +
                            " of " + std::to_string(cardsMatched_) + " @ " +
                            std::to_string(cardsFirst_))
                .with_size(ComponentSize{percent(1.0f), pixels(14)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_render_layer(2)
                .with_debug_name("digest_audit"));
    }

    // Collapse internal runs of whitespace to single spaces and trim ends, so
    // titles with stray double-spaces ("watchdog   mana…") read cleanly and
    // don't waste width before the ellipsis. Cheap, allocation-light.
    // Display-only strip of a single leading "[P] " / "[P]" parked marker. The
    // sidebar strips this for its row labels (the status glyph already conveys
    // parked/attention); the Home digest cards must match so "[P] Foo" shows as
    // "Foo". This is a LABEL-only transform — the underlying SessionSummary is
    // never mutated, so state derivation is unaffected. Conservative: one
    // leading marker only.
    static std::string strip_parked_marker(const std::string& in) {
        return fmtutil::display_title(in);  // shared canonical impl
    }

    static std::string normalize_title(const std::string& in) {
        // The VIEW, not the owning form: strip_parked_marker's only job is to
        // drop a leading "[P] ", and copying the whole title to do it was one
        // malloc per card per frame for a transform that removes bytes.
        const std::string_view src = fmtutil::display_title_view(in);
        std::string out;
        out.reserve(src.size());
        bool prev_space = false;
        for (char c : src) {
            const bool ws = (c == ' ' || c == '\t' || c == '\n' || c == '\r');
            if (ws) {
                if (!out.empty() && !prev_space) out.push_back(' ');
                prev_space = true;
            } else {
                out.push_back(c);
                prev_space = false;
            }
        }
        if (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }

    // Display-only secret redaction for transcript text. Delegates to
    // hanabi::redact::redact_secrets (src/ecs/redact_secrets.h), which masks
    // only credential-shaped values and never breaks link structure — the
    // previous length-based mask fired on ordinary https URLs and left
    // literal "[label](https://…•••[redacted])" text on screen.
    static std::string redact_secrets(const std::string& in) {
        return hanabi::redact::redact_secrets(in);
    }

    // Strip inline-markdown DELIMITERS from a display string so the body reads
    // cleanly instead of showing literal backticks/asterisks (messages critique
    // #3 — the fastest "not a real product" tell). We can't yet COLOR the runs
    // (afterhours' styled-label spans don't word-wrap — gap upstream a1b9a4b), so the honest
    // interim is to drop the markers: `code` -> code, **bold** -> bold,
    // __bold__ -> bold. Display-only (api::Message untouched). Conservative:
    // only removes matched paired delimiters, leaves lone `*`/`_`/`` ` `` alone
    // (e.g. "a * b" or a path with underscores is untouched).
    static std::string display_source(const api::Message& m) {
        std::string t = redact_secrets(m.text);
        if (m.role == api::Role::Assistant && m.kind == api::EventKind::Text &&
            m.subtitle != "thinking")
            t = hanabi::thinking_tags::unwrap(t);
        return t;
    }
    static bool draws_no_bubble(const api::Message& m) {
        return m.role == api::Role::Assistant && m.kind == api::EventKind::Text &&
               m.subtitle != "thinking" && m.attachments.empty() && m.widgets_json.empty() &&
               !hanabi::thinking_tags::is_blank(m.text) &&
               hanabi::thinking_tags::is_blank(hanabi::thinking_tags::unwrap(m.text));
    }

    static std::string strip_inline_md(const std::string& in) {
        // Inline markers (**bold**/`code`/_italic_) are NO LONGER stripped here:
        // the rich (assistant) path renders them as colored spans (md_to_spans)
        // and the flat (user) path strips them via strip_inline_markers(). This
        // now only applies per-line normalization (bullets / rules).
        return normalize_md_lines(in);
    }
    // Remove matched inline markers (**bold**/__bold__/`code`) WITHOUT styling —
    // used for the flat (user-bubble) path, which renders a single plain label
    // and has no per-line span rendering. The rich (assistant) path keeps the
    // markers and renders them as colored spans via md_to_spans instead.
    static std::string strip_inline_markers(const std::string& in) {
        std::string out;
        std::size_t at = 0;
        while (at <= in.size()) {
            const std::size_t nl = in.find('\n', at);
            const std::size_t end = nl == std::string::npos ? in.size() : nl;
            out += md_visible(std::string_view(in).substr(at, end - at));
            if (nl == std::string::npos) break;
            out += '\n';
            at = nl + 1;
        }
        return out;
    }

    // ---- Inline markdown -> colored spans (gap upstream a1b9a4b now unblocked) ----------
    // Styled labels word-wrap and a run carries its own weight, so bold
    // is bold rather than a colour nobody could see. A run still can't
    // carry a face or a slant, so code and italics stay in the prose face.
    // Returns the VISIBLE text (markers removed) + the runs; the
    // visible text is what BOTH measure and render use for wrap/height, so the
    // virtualization mirror stays exact (markers never affect layout).
    using InlineParse = hanabi::md::Spans;
    static InlineParse md_to_spans(std::string_view line,
                                   theme::Color ink = theme::text_primary()) {
        hanabi::prof::tick("text.md_spans");
        hanabi::prof::tick("text.md_bytes", line.size());
        const hanabi::md::Palette palette{ink, ink, ink, theme::message_link()};
        if (Settings::get().get_render_math() &&
            line.find('$') != std::string_view::npos)
            return hanabi::md::inline_spans(hanabi::inline_math::rewrite_line(line, prose_glyph_check()),
                                            palette);
        return hanabi::md::inline_spans(line, palette);
    }
    static const hanabi::inline_math::GlyphCheck& prose_glyph_check() {
        static std::string facesKey;
        static std::unordered_map<std::uint32_t, bool> memo;
        static const hanabi::inline_math::GlyphCheck check = [](std::uint32_t cp) {
            const auto it = memo.find(cp);
            if (it != memo.end()) return it->second;
            const std::string user = side_face(true);
            const std::string assistant = side_face(false);
            const bool ok = hanabi::fonts::face_has_glyph(user.c_str(), cp) &&
                            hanabi::fonts::face_has_glyph(assistant.c_str(), cp);
            memo.emplace(cp, ok);
            return ok;
        };
        const std::string key = side_face(true) + "|" + side_face(false);
        if (key != facesKey) {
            facesKey = key;
            memo.clear();
        }
        return check;
    }
    // Visible (marker-free) length of a line, for wrap/height math. MUST match
    // md_to_spans(line).visible.size() so measure and render agree.
    static std::string md_visible(std::string_view line) {
        return md_to_spans(line).visible;
    }
    // Line-by-line: bullet markers -> "•", ordered "1." kept, hr -> dashes.
    // The face a side's message text draws in. A side's own choice wins.
    // With none, and with the app face left at its default, bodies take
    // the platform face while the chrome keeps the reference's -- that
    // split is the reference's unset default, and it's why its sidebar
    // and its sentences don't look like one typeface. Picking an app face
    // outright reaches messages too, and a machine without the platform
    // face keeps the bundled one.
    static hanabi::fonts::Face side_face_info(bool user) {
        const std::string& key = user ? Settings::get().get_user_font()
                                      : Settings::get().get_assistant_font();
        return hanabi::fonts::side_face(
            user, key, Settings::get().get_side_font_weight(user));
    }
    static std::string side_face(bool user) {
        if (!message_face_ref().empty()) return message_face_ref();
        return side_face_info(user).name;
    }
    // A label in the message face at `px`, weights and all.
    static ComponentConfig& in_message_face(ComponentConfig& cfg, float px) {
        if (message_face_ref().empty()) cfg.with_font_size(px);
        else cfg.with_font(message_face_ref(), px);
        return cfg;
    }

    // A parse as runs in the face this bubble wears, code at the prose
    // size in the code face's own metrics.
    static hanabi::run_text::Runs resolved_runs(
        const InlineParse& ip, float prosePx = theme::type::BODY,
        float prosePt = theme::type::BODY_PT) {
        return hanabi::run_text::resolve(ip, message_face_ref(), prosePx,
                                         code_px_for(prosePt));
    }

    static std::string normalize_md_lines(const std::string& in);
    // Approx char budget that fits in `widthPx` at the given font size, so a
    // title uses the card's REAL available width before ellipsizing rather
    // than a fixed 40-char cap that leaves wide cards ~60% empty (defect #4).
    // ~0.52*fontSize per glyph is a good average for this proportional font;
    // clamped to a sane floor so a narrow pane still shows a few chars.
    static size_t char_budget(float widthPx, float fontPx) {
        float per = fontPx * 0.52f;
        if (per < 5.0f) per = 5.0f;
        long n = static_cast<long>(widthPx / per);
        if (n < 6) n = 6;
        return static_cast<size_t>(n);
    }

    // The card's displayed title: whitespace-normalised, "[P] " stripped, and
    // ellipsized to the title column -- memoized on the whole argument tuple.
    //
    // Pure in (raw title, card width, title fraction): char_budget is pure in
    // (width, font px) and theme::type::TITLE is a compile-time constant, so
    // there is nothing here that can go stale behind the key. It was three
    // heap allocations per card per frame -- the strip's copy, the normalised
    // string, and the ellipsized result -- for an answer that is the same one
    // every frame until the pane is resized.
    //
    // 128 entries: 63 cards are on screen at 1180x949 and the Home view has no
    // animated width the way the sidebar's fold does, so the working set is
    // the cards themselves and the tail is short. LRU rather than clear-when-
    // full, for the reason src/util/text_cache.h gives.
    static const std::string& card_title(const std::string& raw,
                                         float cardWidthPx, float titleFrac) {
        static constexpr std::size_t kCardTitleEntries = 128;
        static hanabi::text::TextKeyCache<std::string> memo(kCardTitleEntries);
        if (const std::string* hit = memo.find(raw, cardWidthPx, titleFrac)) {
            hanabi::prof::tick("cache.cardtitle_hit");
            return *hit;
        }
        hanabi::prof::tick("cache.cardtitle_miss");
        const std::string norm = normalize_title(raw);
        std::string cut;
        if (cardWidthPx > 0.0f) {
            // Inner width = card width - 32px L/R padding, times the title's
            // flex fraction, minus slack for the ellipsis glyph.
            const float titlePx = (cardWidthPx - 32.0f) * titleFrac - 6.0f;
            cut = fmtutil::ellipsize(norm,
                                     char_budget(titlePx, theme::type::TITLE));
        } else {
            cut = fmtutil::ellipsize(norm, 40);
        }
        return memo.put(raw, cardWidthPx, titleFrac, std::move(cut));
    }

    // A digest card's sub-line and its height live in ecs/digest_layout.h.
    // They moved out of this file when the digest lists were windowed: the
    // window has to know a card's height WITHOUT building the card, so the
    // height stopped being something the card decides on the way past and
    // became arithmetic two callers share. It is also the only part of this
    // 8000-line UI header that a unit test can reach
    // (tests/unit/test_digest_layout.cpp).

    static const char* tag_label(api::ThreadTag t) {        switch (t) {
            case api::ThreadTag::Blocked: return "BLOCKED";
            case api::ThreadTag::Waiting: return "WAITING";
            case api::ThreadTag::Review: return "REVIEW";
            case api::ThreadTag::Done: return "DONE";
            case api::ThreadTag::Failed: return "FAILED";
            default: return "";
        }
    }    static theme::Color tag_fg(api::ThreadTag t) {
        switch (t) {
            case api::ThreadTag::Blocked: return theme::tag_blocked_fg();
            // The same green the row's Waiting mark uses, so the chip and the
            // mark agree about which kind of wanting this is.
            case api::ThreadTag::Waiting: return theme::tag_ready_fg();
            case api::ThreadTag::Review: return theme::tag_ready_fg();
            case api::ThreadTag::Done: return theme::tag_done_fg();
            case api::ThreadTag::Failed: return theme::destructive();
            default: return theme::text_faint();
        }
    }
    static theme::Color tag_bg(api::ThreadTag t) {
        // The tag_*_bg tokens are intentionally low-alpha "soft tints". The UI
        // rect fill can't alpha-blend (afterhours gap #13), so pre-composite the
        // tint OVER the card surface (panel_bg_2) into an opaque color — giving
        // the intended subtle pill instead of a saturated solid block.
        const theme::Color surface = theme::chrome::raised();
        switch (t) {
            case api::ThreadTag::Blocked:
                return theme::over(theme::tag_blocked_bg(), surface);
            case api::ThreadTag::Waiting:
                return theme::over(theme::tag_ready_bg(), surface);
            case api::ThreadTag::Review:
                return theme::over(theme::tag_ready_bg(), surface);
            case api::ThreadTag::Done:
                return theme::over(theme::tag_done_bg(), surface);
            case api::ThreadTag::Failed:
                return hanabi::surface::destructive_surface();
            default: return surface;
        }
    }

    // Effective chip for a card. Digest cards get a chip whenever they carry a
    // derived verdict — that's tag != None (BLOCKED/REVIEW/DONE) OR, for a
    // self-running thread that carries no tag, a green RUNNING chip so running
    // cards reach chip-parity with blocked/done ones (v3 defect #7) instead of
    // looking unfinished in a chip-bearing layout. Returns "" label when the
    // card is genuinely calm (no chip).
    static bool has_chip(const api::SessionSummary& s) {
        return s.tag != api::ThreadTag::None ||
               s.state == api::ThreadState::Running;
    }
    static const char* chip_label(const api::SessionSummary& s) {
        if (s.tag != api::ThreadTag::None) return tag_label(s.tag);
        if (s.state == api::ThreadState::Running) return "RUNNING";
        return "";
    }
    // RUNNING reuses the green ready tokens (tag_ready_fg/bg) — an existing
    // green already in theme.h, so no new token and no theme.h edit.
    static theme::Color chip_fg(const api::SessionSummary& s) {
        if (s.tag != api::ThreadTag::None) return tag_fg(s.tag);
        if (s.state == api::ThreadState::Running) return theme::tag_ready_fg();
        return theme::text_faint();
    }
    static theme::Color chip_bg(const api::SessionSummary& s) {
        if (s.tag != api::ThreadTag::None) return tag_bg(s.tag);
        if (s.state == api::ThreadState::Running)
            return theme::over(theme::tag_ready_bg(), theme::chrome::raised());
        return theme::chrome::raised();
    }

    // Renders one digest card. `emphasizeMeta` gives the subtitle/metadata a
    // bit more weight/contrast — used for the actionable "waiting on you"
    // rows so the most-actionable signal reads stronger than passive ones.
    // ---- Keyboard cursor over a digest list --------------------------------
    // The rows of the list drawn last frame, in draw order, and a running
    // content-y for the one being drawn now. Every element that takes vertical
    // space in a list adds its own extent as it renders (list_extent), so the
    // cursor's y is a sum of what actually got drawn rather than a mirror of
    // the layout kept in a second place.
    std::vector<std::string> listRows_, listRowsPrev_;
    // How many VISUAL rows the composer's draft occupied on the frame just
    // rendered, clamped to kComposerMaxRows.
    //
    // Read one frame late, and that is the point rather than a compromise:
    // text_area's own `with_auto_grow` sizes the FIELD from
    // `state.layout_cache.line_count()` at the top of its call, which is the
    // count the PREVIOUS frame's rebuild left there. Taking the same number
    // from the same place, one frame after it was written, is the only way the
    // box around the field and the field itself can be guaranteed to agree --
    // and they must, or a three-line draft either clips against a one-line box
    // or leaves a gap under a six-line one. It also costs nothing: the count
    // is already computed, so nothing here wraps the draft a second time.
    //
    // The alternative was hanabi::text::wrapped_line_count over the draft with
    // the composer's own width, memoized like the transcript's. That is a
    // second wrap of the same string against a width this side has to derive
    // from the widget's padding rules, and it can disagree by a line. This
    // cannot.
    // Last frame's wrapped row count of each pane's field, for next frame's
    // box; one per pane, because two composers with one count grew each
    // other's field.
    // Per-pane composer memory, grown with the panes. Nothing caps the
    // document at 32 panes -- splitting a long strip down a few dozen
    // times gets past it, and so does restoring a layout somebody else
    // split -- so the fixed arrays these used to be were reads and writes
    // past the end on a window a person can actually make.
    std::vector<size_t> composerRows_;
    void grow_composer_memory(std::size_t panes) {
        if (composerRows_.size() < panes) composerRows_.resize(panes, 1);
        if (composerFocusedLast_.size() < panes)
            composerFocusedLast_.resize(panes, false);
        if (composerIdsLast_.size() < panes) composerIdsLast_.resize(panes);
        if (dockExtra_.size() < panes) dockExtra_.resize(panes, 0.0f);
        if (toolbarRung_.size() < panes) toolbarRung_.resize(panes, -1);
    }
    double lastTextZoom_ = 1.0;
    bool liveBody_ = false;
    std::string renderSessionId_;
    const std::vector<api::Message>* renderMessages_ = nullptr;
    int lastLineSpacing_ = hanabi::line_spacing::kDefault;
    std::string lastDiffSettings_;
    // Whether each pane's field had the caret last frame (the caret-follow
    // rule acts on the rising edge).
    std::vector<bool> composerFocusedLast_;
    // Each pane's shelf sentence and settled toolbar: the sentence's
    // height next frame's dock pricing reads (the composerRows_ idiom,
    // because the exact notice only exists inside render_composer), and
    // the last rung, for
    // the ladder's hysteresis on a drag. Vectors, grown with the panes in
    // grow_composer_memory, for the reason stated there.
    std::vector<float> dockExtra_;
    std::vector<int> toolbarRung_;
    std::vector<model::ComposerIds> composerIdsLast_;
    float listY_ = 0.0f;
    float listCursorY_ = -1.0f;
    float listCursorH_ = 0.0f;
    bool listScrollPending_ = false;
    static constexpr float kListTopPad = 6.0f;  // the scroll panel's own pad

    // One-shot: HANABI_FIND_STEP is a stand-in for a keypress, so it fires
    // once and not every frame.
    bool findStepApplied_ = false;
    model::CaretYield composerYield_;
    // Last frame's verdict, for the edge where the composer takes the keyboard
    // back. Starts held: the app opens with no surface up and no other field
    // carrying a caret, which is exactly what composer_holds_keyboard says.
    bool composerHeldKeyboard_ = true;
    bool modelPopoverWasOpen_ = false;
    bool contextPopoverWasOpen_ = false;
    bool planPopoverWasOpen_ = false;
    bool changesPopoverWasOpen_ = false;
    bool nodePopoverWasOpen_ = false;
    bool foldPopoverWasOpen_ = false;
    bool folderPopoverWasOpen_ = false;
    bool optionsPopoverWasOpen_ = false;
    // The @ picker's rows for the last draft that asked (render_composer).
    struct MentionMemo {
        std::string draft;
        std::uint64_t revision = ~std::uint64_t{0};
        std::string exclude;
        std::string webBase;
        std::uint64_t spacesRevision = 0;
        std::vector<hanabi::mention::Row> rows;
    } mentionMemo_;
    // The thread names drawn in the reply being rendered (render_rich_body's
    // caller sets it), so its lines can make them links.
    std::vector<std::pair<std::string, std::string>> richTitleLabels_;
    // Home's and the digests' places across a trip away (ui/scroll_memory.h).
    hanabi::ui::ScrollMemory homeScroll_;
    hanabi::ui::ScrollMemory digestScroll_;
    static void keep_place(Entity& scrollEnt, hanabi::ui::ScrollMemory& memory, int key) {
        keep_scroll_place(scrollEnt, memory, key);
    }
    // The files-changed fold for each session a strip shows, kept until a
    // tool row it reads changes (changes_for). One slot was the sluggishness
    // with three panes open: every pane evicted the previous pane's fold, so
    // every frame re-parsed every edit's JSON and re-diffed its lines for
    // every pane -- 50ms of a 56ms frame on the edit-bearing fixture, and
    // the reason a scroll arrived in steps rather than gliding. Bounded, and
    // the bound only has to cover the panes a window can show.
    struct ChangesMemo {
        std::string sessionId;
        std::size_t signature = 0;
        std::uint64_t revision = 0;
        std::size_t messages = 0;
        bool derived = false;
        std::vector<api::changes::File> files;
    };
    // The newest seq a pane's transcript holds, on the same terms as
    // the strip facts below. Marking a thread read asks for it in every
    // frame the reader sits at the bottom, and the answer used to walk
    // and re-parse every message id in the thread each time.
    struct ReadSeqMemo {
        std::string sessionId;
        std::uint64_t revision = 0;
        std::size_t messages = 0;
        int64_t seq = 0;
    };
    std::vector<ReadSeqMemo> readSeqMemos_;
    std::vector<ChangesMemo> changesMemos_;
    // The strip's other whole-transcript facts, on the same terms: the
    // distinct skills and the token estimate each walked every message,
    // three walks a pane a frame, to answer questions that only move when
    // the transcript does. Keyed by the pane's mutation revision, so a
    // streamed token or a settled tool row re-derives them and a scroll
    // never does.
    struct StripFacts {
        std::string sessionId;
        std::uint64_t revision = 0;
        std::size_t messages = 0;
        std::size_t skills = 0;
        int64_t tokens = 0;
    };
    std::vector<StripFacts> stripFacts_;
    struct AskRowId {
        const std::string* question;
        const std::string* option;
        afterhours::EntityID id;
    };
    std::vector<AskRowId> askRowIds_;
    afterhours::EntityID askEnterRow_ = 0;
    afterhours::EntityID askFocusedRow_ = 0;
    // A paged ask card turned its page by Next or Return: put the caret on
    // the new page's primary button once it is built.
    bool askFocusPrimary_ = false;
    // The pane whose ask card is being measured or drawn. A card belongs
    // to its thread's dock, not to the keyboard: reading app.pane()
    // throughout made a waiting approval vanish whenever its pane wasn't
    // focused, even though the thread and dock were both on screen. This
    // is a build cursor like building_pane(), narrowed to the ask helpers
    // because they sit many signatures below render_composer; nothing
    // written through it outlives the scope. Width, content height and
    // dock chrome travel with it, since the last-pane globals describe
    // whichever composer happened to render last.
    struct AskPane {
        const Pane* pane = nullptr;
        float width = 0.0f;
        float contentH = 0.0f;
        float chromeH = 0.0f;
        bool focused = true;
    };
    static AskPane& ask_pane_cursor() {
        static AskPane value;
        return value;
    }
    struct AskPaneScope {
        AskPane prev;
        AskPaneScope(const Pane& pane, float width, float contentH,
                     float chromeH, bool focused)
            : prev(ask_pane_cursor()) {
            ask_pane_cursor() = AskPane{&pane, width, contentH, chromeH, focused};
        }
        ~AskPaneScope() { ask_pane_cursor() = prev; }
        AskPaneScope(const AskPaneScope&) = delete;
        void operator=(const AskPaneScope&) = delete;
    };
    static const Pane& ask_pane(const AppComponent& app) {
        const Pane* pane = ask_pane_cursor().pane;
        return pane != nullptr ? *pane : app.pane();
    }

    void list_extent(float h) { listY_ += h; }

    // True when this frame's arrow press moved the cursor.
    bool move_list_cursor(AppComponent& app) {
        const std::vector<std::string>& rows = listRowsPrev_;
        // A cursor whose row is gone — the view switched, a filter changed, a
        // section folded — is dropped rather than carried onto a list that
        // never had it.
        const auto at = std::find(rows.begin(), rows.end(), app.listCursorId);
        if (!app.listCursorId.empty() && at == rows.end())
            app.listCursorId.clear();
        if (app.arrow != ArrowIntent::List || rows.empty()) return false;

        size_t idx = 0;
        if (app.listCursorId.empty()) {
            // The first press lands on the near end, so Down enters the list
            // from the top and Up from the bottom.
            idx = (app.arrowDelta > 0) ? 0 : rows.size() - 1;
        } else {
            const size_t cur = static_cast<size_t>(at - rows.begin());
            // Clamped, not wrapped: jumping from the last row back to the
            // first reads as a bug in a list whose end you can see.
            idx = (app.arrowDelta > 0) ? std::min(cur + 1, rows.size() - 1)
                                       : (cur == 0 ? 0 : cur - 1);
        }
        app.listCursorId = rows[idx];
        listScrollPending_ = true;
        return true;
    }

    // Bring the cursor row into the viewport. Called after the list is built,
    // so the extents it reads are this frame's.
    void scroll_cursor_into_view(Entity& scrollEnt, float listH) {
        if (!listScrollPending_) return;
        listScrollPending_ = false;
        if (listCursorY_ < 0.0f) return;
        if (!scrollEnt.has<afterhours::ui::HasScrollView>()) return;
        auto& sv = scrollEnt.get<afterhours::ui::HasScrollView>();
        const float viewH =
            (sv.viewport_or_zero().y > 1.0f) ? sv.viewport_or_zero().y : listH;
        const float top = listCursorY_;
        const float bot = listCursorY_ + listCursorH_;
        float off = sv.scroll_offset.y;
        if (top < off) off = top;
        else if (bot > off + viewH) off = bot - viewH;
        else return;
        sv.scroll_offset.y = off;
        hanabi::set_scroll_target_y(sv, off);
        sv.clamp_scroll();
    }

    void digest_card(UIContext<InputAction>& ctx, Entity& parent, int id,
                     const api::SessionSummary& s, AppComponent& app,
                     bool emphasizeMeta = false, float cardWidthPx = 0.0f,
                     bool grouped = false, bool trackCursor = true);

    // A calm skeleton placeholder card shown while the FIRST session list is
    // still loading and no cache exists yet. It mirrors a real card's footprint
    // (same ~52px height + margins) with two dim bars (a wide "title" + a short
    // "meta"), so a cold-launch pane reads as "loading content" instead of
    // flashing a false "all caught up". No animation (afterhours has no shimmer
    // primitive — gap AN-11); the muted static bars are enough to signal pending.
    void skeleton_card(UIContext<InputAction>& ctx, Entity& parent, int idx) {
        auto card = div(ctx, mk(parent, 700 + idx),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(52)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.top = pixels(3), .right = pixels(0),
                                    .bottom = pixels(5), .left = pixels(0)})
                .with_padding(Padding{.top = pixels(11), .right = pixels(16),
                                      .bottom = pixels(11), .left = pixels(16)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border_raised(), pixels(1.0f))
                .with_roundness(theme::layout::ROUNDNESS_BOX)
                .with_debug_name("skeleton_card"));
        // Title bar (~55% width). Use a clearly-visible raised tone (border
        // level, composited over the card) — the old hover_bg-over-panel wash
        // was near-invisible on the card (~#37 on #2a2a31), so the skeleton read
        // as a broken page rather than "loading" (critique #10). The bars take
        // the raised hairline, which clears 3:1 on panel_bg_2 by construction;
        // border() under the reference palette is ~1.05:1 there and the bars
        // vanished again.
        div(ctx, mk(card.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(0.55f), pixels(12)})
                .with_custom_background(theme::border_raised())
                .with_margin(Margin{.bottom = pixels(8)})
                .with_roundness(0.4f)
                .with_debug_name("skeleton_title"));
        // Metadata bar (~30% width, one step dimmer than the title).
        div(ctx, mk(card.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(0.30f), pixels(10)})
                .with_custom_background(theme::over(
                    theme::Color{theme::border_raised().r, theme::border_raised().g,
                                 theme::border_raised().b, 160},
                    theme::panel_bg_2()))
                .with_roundness(0.4f)
                .with_debug_name("skeleton_meta"));
    }

    // ---------------- Home digest ------------------------------------------
    void render_home(UIContext<InputAction>& ctx, Entity& parent,
                     AppComponent& app, float paneW, float paneH);

    static std::string upper(std::string s) {
        return fmtutil::to_upper(std::move(s));
    }

    // Section header: a distinct LABEL — uppercase, letter-spaced, faint —
    // so it reads as a quiet grouping label vs the larger primary-color card
    // titles beneath it. `first` drops the leading margin so the top section
    // doesn't push a gap under the h1.
    //
    // Clicking one folds its shelf. Returns true when the shelf is folded, so
    // the caller skips its cards. The chevron is DRAWN, not typed: the font has
    // no triangles (gap #48) and a missing codepoint paints nothing at all.
    bool section_label(UIContext<InputAction>& ctx, Entity& parent,
                              int id, const std::string& text, bool first,
                              theme::Color glyphColor, AppComponent& app,
                              const std::string& shelfKey);

    // ---------------- Sub-agent panel (transcript-only) --------------------
    //
    // The mock (mock/assets/ui.js `subItemHtml` / `renderTranscript`) renders a
    // panel at the TOP of the transcript listing each sub-agent as a row with a
    // status shape (working ring / done dot / blocked triangle), a title, and a
    // status note. Per docs/decisions.md this visualization lives ONLY here in
    // the transcript, never in the sidebar.
    //
    // IMPORTANT — data source: the current api types (api::Session / api::Message
    // in src/api/types.h) carry NO sub-agent / sub-session / child field, and the
    // MockClient seeds none. The mock HTML's `subs:[{title,state,note}]` array has
    // no representation in the C++ model. So we drive this panel from the one real
    // per-step signal that DOES exist: Tool-role messages. Each tool message is a
    // discrete agent work-step (a shell/sql/etc run), which is exactly the "a
    // sub-task ran" notion the panel visualizes. We render them as "done" steps
    // (they carry a completed result), keyed for collapse by message id. See the
    // task report for the precise api-type addition needed to fully populate the
    // mock's richer running/blocked sub-agent rows.
    enum class SubGlyph { Working, Done, Blocked };

    static theme::Color sub_glyph_color(SubGlyph g) {
        switch (g) {
            case SubGlyph::Working: return theme::accent();
            // DONE reads GREEN (v3 #12): the "done" success token, not the blue
            // tag_done_fg (which reads as "just another accent" next to the
            // running ring). tag_ready_fg is the theme's green success color.
            case SubGlyph::Done: return theme::tag_ready_fg();
            case SubGlyph::Blocked: return theme::tag_blocked_fg();
        }
        return theme::text_faint();
    }

    // Draw the sub-agent status shape centered in `rect`. Replicates the sidebar's
    // shape vocabulary locally (no dependency on sidebar_system.h): a hollow ring
    // for a running sub-agent, a filled dot for done, an up-triangle for blocked.
    static void draw_sub_glyph(RectangleType rect, SubGlyph g) {
        const theme::Color c = sub_glyph_color(g);
        const float cx = rect.x + rect.width * 0.5f;
        const float cy = rect.y + rect.height * 0.5f;
        switch (g) {
            case SubGlyph::Working:
                // Hollow ring (outline, not filled) — mirrors the mock's
                // .glyph.g-working animated pulse ring, minus the animation.
                afterhours::draw_ring(cx, cy, 3.0f, 4.6f, 24, c);
                break;
            case SubGlyph::Done: {
                // Filled GREEN dot with a small check inside — a positive,
                // finished affordance (v3 #12) that reads distinctly from the
                // hollow accent running-ring. The check is drawn in the pane
                // surface color so it "cuts" out of the dot.
                afterhours::draw_circle_v(afterhours::vec2{cx, cy}, 5.0f, c);
                const theme::Color k = theme::panel_bg_2();
                afterhours::draw_line_ex(
                    afterhours::vec2{cx - 2.4f, cy + 0.2f},
                    afterhours::vec2{cx - 0.6f, cy + 2.2f}, 1.4f, k);
                afterhours::draw_line_ex(
                    afterhours::vec2{cx - 0.6f, cy + 2.2f},
                    afterhours::vec2{cx + 2.6f, cy - 2.2f}, 1.4f, k);
                break;
            }
            case SubGlyph::Blocked:
                afterhours::draw_triangle(
                    afterhours::vec2{cx, cy - 4.5f},
                    afterhours::vec2{cx - 5.0f, cy + 4.5f},
                    afterhours::vec2{cx + 5.0f, cy + 4.5f}, c);
                break;
        }
    }

    // Map a sub-agent state to its status glyph (used by the rollup chips).
    static SubGlyph sub_glyph_for(api::SubAgentState st) {
        switch (st) {
            case api::SubAgentState::Running: return SubGlyph::Working;
            case api::SubAgentState::Done: return SubGlyph::Done;
            case api::SubAgentState::Blocked: return SubGlyph::Blocked;
            case api::SubAgentState::Failed:
                return SubGlyph::Blocked;
        }
        return SubGlyph::Working;
    }

    // Quiet, collapsible sub-agent ROLLUP (target: "N sub-agents • done" one
    // line that expands to compact chips). De-emphasized (no shouty ALL-CAPS
    // panel). Returns the total height it occupied (for virtualization math).
    // Only shown when the session carries REAL sub-agents — tool activity now
    // has its own dense rows, so we no longer duplicate it here.
    static constexpr float kSubAgentRowH = hanabi::control::kComfortableHitTarget;
    static constexpr float kSubRollupHeadChrome = 34.0f;
    static constexpr float kSubAgentMargin = 8.0f;
    static constexpr float kSubAgentChipH = 26.0f;

    // Trailing spacer under the last message, so it can be scrolled clear of
    // the pane bottom instead of sitting flush against it.
    static constexpr float kTranscriptBottomPad = 28.0f;
    // The transcript scroll view's own vertical padding. Named because the
    // layout ledger's clamp has to count it the way the scroll view does.
    static constexpr float kTranscriptScrollPadTop = 12.0f;
    static constexpr float kTranscriptScrollPadBottom = 12.0f;

    // Height of the sub-agent rollup, WITHOUT rendering it — the transcript
    // needs the number during its measure pass, before it knows where in the
    // column the rollup will actually sit.
    static float sub_agent_panel_height(AppComponent& app, const Pane& pane) {
        const auto& subs = pane.openSession->sub_agents;
        if (subs.empty()) return 0.0f;
        float total = kSubAgentMargin + kSubAgentRowH + kSubAgentMargin;
        if (app.expandedPiles.count(rollup_key(app, pane)) != 0) {
            const int rows = (chip_count(subs) + 2) / 3;
            total += 6.0f + rows * (kSubAgentChipH + 6.0f);
        }
        return total;
    }

    // Does this sub-agent get a chip of its own? A finished one does not,
    // unless the reader has asked for finished work: on a thread that spawned
    // a dozen helpers it is the done ones that bury the two still running.
    // Global, so the answer is the same in every thread — Settings ->
    // Behavior -> Sub-agents.
    static bool sub_agent_listed(const api::SubAgent& sa) {
        return sa.state != api::SubAgentState::Done ||
               Settings::get().get_show_finished_subagents();
    }

    // How many chips the expanded rollup draws: the listed sub-agents, plus one
    // more saying how many were left out. The measure pass and the render have
    // to agree on this or the transcript reserves the wrong height.
    static int chip_count(const std::vector<api::SubAgent>& subs) {
        int listed = 0;
        for (const auto& sa : subs)
            if (sub_agent_listed(sa)) ++listed;
        const int hidden = static_cast<int>(subs.size()) - listed;
        return listed + (hidden > 0 ? 1 : 0);
    }

    float sub_agent_panel(UIContext<InputAction>& ctx, Entity& col,
                          AppComponent& app, const Pane& pane, float colWidth);

    // One compact sub-agent chip: glyph + short title.
    void sub_chip(UIContext<InputAction>& ctx, Entity& parent, int id,
                  SubGlyph g, const std::string& title) {
        auto chip = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{children(), pixels(kSubAgentChipH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(3), .right = pixels(10),
                                      .bottom = pixels(3), .left = pixels(8)})
                .with_margin(Margin{.right = pixels(6), .bottom = pixels(6)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border(), pixels(1.0f))
                .with_roundness(0.5f)
                .with_debug_name("sub_chip"));
        div(ctx, mk(chip.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(12), pixels(16)})
                .with_transparent_bg()
                .with_margin(Margin{.right = pixels(5)})
                .with_on_draw_fg([g](RectangleType rr) {
                    draw_sub_glyph(rr, g);
                })
                .with_debug_name("sub_chip_glyph"));
        div(ctx, mk(chip.ent(), 2),
            ComponentConfig{}
                .with_label(fmtutil::ellipsize(title, 28))
                .with_size(ComponentSize{children(), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_debug_name("sub_chip_title"));
    }

    // ---------------- Chat transcript --------------------------------------

    // ---- Minimap rail -----------------------------------------------------
    static model::FollowMemory& seeded_latch(model::PaneState& state) {
        if (!state.latchSeeded) {
            state.latchSeeded = true;
            state.latch.follow = Settings::get().get_jump_to_latest();
        }
        return state.latch;
    }

    // The mark a row wears on the rail: the row's kind, and for a bubble its
    // author. O(1) from the ledger's classification and the message's role.
    // The web keys a turn star to the input that earned it, as
    // `user-<seq>`. Hanabi's local copy uses the same key now, so the two
    // can't drift apart when the route lands; an older local mark under
    // the bare seq still reads.
    static std::string turn_star_key(std::string_view id) {
        const bool numeric = !id.empty() &&
            std::all_of(id.begin(), id.end(), [](char c) { return c >= '0' && c <= '9'; });
        return numeric ? "user-" + std::string(id) : std::string(id);
    }
    bool turn_starred_at(int index) const {
        if (renderMessages_ == nullptr) return false;
        const std::string_view key = hanabi::transcript_copy::turn_key_at(*renderMessages_, index);
        return !key.empty() &&
               (Settings::get().is_turn_starred(renderSessionId_, turn_star_key(key)) ||
                Settings::get().is_turn_starred(renderSessionId_, std::string(key)));
    }

    hanabi::minimap::Mark row_mark(const model::RowGeom& g,
                                   const api::Message& m, int index) const {
        if (g.kind == model::RowGeom::Bubble && turn_starred_at(index))
            return hanabi::minimap::Mark::Starred;
        switch (g.kind) {
            case model::RowGeom::ToolPile:
            case model::RowGeom::ToolBlock:
                return hanabi::minimap::Mark::Machinery;
            case model::RowGeom::Spawn:
            case model::RowGeom::Delivery:
            case model::RowGeom::Event:
            case model::RowGeom::Element:
                return hanabi::minimap::Mark::Notice;
            case model::RowGeom::Bubble:
                return m.role == api::Role::User ? hanabi::minimap::Mark::Ask
                                                 : hanabi::minimap::Mark::Reply;
            default:
                return hanabi::minimap::Mark::Note;
        }
    }

    // The rail's marks, read through the height index at the rail's own
    // resolution. A rail `railH` tall can draw railH / kMinDotH marks and no
    // more, so that is the number of samples: each covers a slice of content
    // height, the rows in the slice are found by two O(log N) lookups, and
    // the slice wears the highest-priority visible mark among them. A slice
    // holding more rows than a bounded probe count is sampled at evenly
    // spaced ranks -- at 2 px per slice nothing finer could be drawn anyway.
    // A short thread (fewer rows than the rail has slots) keeps one exact
    // mark per row, which is the density the navigator test expects; that
    // walk is bounded by the rail, not the thread. Never O(N) on a width
    // step, a token or a total change: O(cap * (log N + probes)).
    std::vector<hanabi::minimap::Slot> sample_minimap_slots(
        const model::TranscriptLedger& led,
        const std::vector<api::Message>& msgs, float leadH, float totalH,
        float railH, std::string_view hiddenMarks, std::size_t& rowsVisited);

    void minimap_rail(UIContext<InputAction>& ctx, Entity& parent,
                      Entity& scrollEnt, const model::TranscriptLedger& led,
                      const std::vector<api::Message>& msgs, float leadH,
                      float paneW, float railTopY, float listH, float totalH,
                      float viewH, float scrollY, bool& follow,
                      hanabi::minimap::DragState& drag, model::PaneState& state,
                      bool itemsChanged, bool shown);

    static ecs::model::TranscriptRenderCache& render_cache() {
        static ecs::model::TranscriptRenderCache c;
        // It holds line counts, measured heights and hugged widths -- all of
        // them measurements, none of them keyed by anything that moves when
        // the reader swaps the face behind DEFAULT_FONT from Settings. One
        // check here covers both the per-message memo and the hug memo, which
        // share this store on purpose (see transcript_render_cache.h).
        static unsigned epoch = hanabi::text::font_epoch();
        if (epoch != hanabi::text::font_epoch()) {
            epoch = hanabi::text::font_epoch();
            c.clear();
        }
        // Math on or off changes what a body says and how tall it stands,
        // and no cache key carries it. The ledger re-measures on the fact;
        // this keeps that re-measure from being served the old answer.
        static bool math = Settings::get().get_render_math();
        if (math != Settings::get().get_render_math()) {
            math = Settings::get().get_render_math();
            c.clear();
        }
        return c;
    }

    // A New Conversation is a form, not a greeting (reference sheet 07):
    // a Space pill and its sharing line, the optional thread name in its
    // own card, the composer capsule the caller places from this same
    // geometry, then the key hints. The hero and its suggestion chips are
    // gone because the reference never had them. The harness card, owner
    // chip, and folder choice still aren't here; the geometry function is
    // where their height belongs when they land.
    void render_chat_welcome(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, float paneW, float paneH,
                             int paneIndex);

    // ---- SPLIT VIEW: two transcripts side by side ---------------------------
    // Left is panes[0], right is panes[1], and both go through the SAME
    // render_transcript with their own Pane. There is no swap: what used to
    // happen here was to move panes[0]'s session out to a local, move the
    // right-hand thread in, render, and move both back -- so for the duration
    // of the right pane's build every global that said "the open thread" was
    // lying, and an early return anywhere inside would have left one pane's
    // transcript parked in the other pane's field.
    //
    // The divider is draggable. Its own hit strip is wider than the line it
    // draws (a 1px target is not a target), and the drag lives on the app
    // rather than in a local static for the reason every gesture in this app
    // does: the widget is rebuilt every frame, so the gesture cannot be.
    // The divider's WIDTH is its hit target; the line it paints is 1px.
    static constexpr float kDividerW = model::kDividerW;
    static constexpr float kMinimumPaneW = model::kMinimumPaneW;

    static float queued_row_h(const hanabi::composer_queue::Row& row, bool expanded) {
        // Queued words are exactly the composer font, so an opened row
        // pitches like the field they were typed in -- and a closed one
        // only grows past its resting card when the line needs it.
        if (!expanded) return std::max(34.0f, composer_line_h() + 14.0f);
        const std::size_t lines = std::clamp<std::size_t>((row.text.size() + 69) / 70, 2, 8);
        return 14.0f + static_cast<float>(lines) * composer_line_h();
    }
    static float queue_h(const AppComponent& app, int paneIndex) {
        const Pane& pane = app.panes[static_cast<std::size_t>(app.clamp_pane(paneIndex))];
        if (pane.selectedId.empty()) return 0.0f;
        const auto rows = app.queue_rows(
            pane.selectedId, pane.openSession ? &*pane.openSession : nullptr);
        const bool clear = app.clearConfirming.count(pane.selectedId) != 0 ||
                           app.clearArmed.count(pane.selectedId) != 0;
        if (rows.empty() && !clear) return 0.0f;
        float h = 8.0f + 4.0f;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (i != 0) h += 5.0f;
            h += queued_row_h(rows[i], rows[i].input != 0 &&
                                           app.expandedQueued.count(rows[i].input) != 0);
        }
        if (clear) h += (rows.empty() ? 0.0f : 5.0f) + 34.0f;
        // Past eight rows, or with one opened, the queue scrolls in a
        // 300pt window rather than eating the transcript.
        return std::min(h, 300.0f);
    }

    // One card's ground: the shadow, then the pane body below its strip.
    // The strip itself belongs to the tab bar, which paints the solid rail.
    void shell_card(UIContext<InputAction>& ctx, Entity& uiRoot, int id,
                    RectangleType card, float stripH, bool mini,
                    bool settings, const std::string& selected = "");

    void render_shell(UIContext<InputAction>& ctx, Entity& uiRoot,
                      AppComponent& app, int settingsPane);

    void render_empty_cell(UIContext<InputAction>& ctx, Entity& parent,
                           AppComponent& app, int paneIndex, float w, float h);

    // A divider nudge a chord asked for. The divider enclosing the focused
    // pane on the side the reader pointed moves, or the one on the other
    // side when the pane stands at that edge; the clamp is the drag's own, so
    // a chord can't make a pane the mouse couldn't.
    void apply_pane_nudge(AppComponent& app);

    void shell_divider(UIContext<InputAction>& ctx, Entity& uiRoot,
                       AppComponent& app, const model::ShellDivider& d, int which);

    void render_split(UIContext<InputAction>& ctx, Entity& parent,
                      AppComponent& app, float paneW, float paneH,
                      float composerH) {
        const int panes = static_cast<int>(app.active_pane_count());
        const std::vector<float> widths = pane_widths(app, paneW);

        auto rowWrap = div(ctx, mk(parent, 4100),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(paneW), pixels(paneH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("split_row"));

        // Both panes carry a composer now, so both give up the strip's
        // height (this used to be the focused pane's alone). The ask card
        // rides only the focused pane's composer, so the other pane keeps
        // the card's share of the row for its transcript.
        const float askH = ask_card_h(app);
        for (int i = 0; i < panes; ++i) {
            if (i > 0) divider_bar(ctx, rowWrap.ent(), app, paneW, i - 1);
            const float h = paneH - composerH + (app.focusedPane == i ? 0.0f : askH);
            pane_column(ctx, rowWrap.ent(), app, i, widths[static_cast<std::size_t>(i)], h);
        }
        close_split_button(ctx, parent, app, paneW);
    }

    // Close-split affordance: a small x pinned to the top-right of the whole
    // main pane. Clicking it goes back to one pane.
    void close_split_button(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float paneW) {
        auto closeBtn = div(ctx, mk(parent, 4150),
            ComponentConfig{}
                .with_label("\xc3\x97")
                .with_size(ComponentSize{
                    pixels(hanabi::control::kComfortableHitTarget),
                    pixels(hanabi::control::kComfortableHitTarget)})
                .with_absolute_position()
                .with_translate(paneW - 30.0f, 8.0f)
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_corner_radius(5.0f)
                .with_render_layer(4)
                .with_debug_name("split_close"));
        closeBtn.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (closeBtn.ent().get<afterhours::ui::HasClickListener>().down)
            app.requestSplitClose = true;
    }

    // The left pane's width in pixels, from the persisted ratio, clamped so a
    // drag can never reduce either side to nothing.
    static constexpr float kAskUsablePaneW = model::kAskUsablePaneW;

    static bool split_fits(float usable) { return model::split_fits(usable); }

    static float clamped_split_left(float desired, float usable) {
        return model::clamped_split_left(desired, usable);
    }

    static float split_left_width(const AppComponent& app, float paneW) {
        return model::split_left_width(hanabi::clamp_split_ratio(app.splitRatio), paneW);
    }

    static std::vector<float> pane_widths(const AppComponent& app, float paneW) {
        return model::pane_widths(static_cast<int>(app.active_pane_count()),
                                  hanabi::clamp_split_ratio(app.splitRatio), app.paneShares, paneW);
    }

    // ONE pane of the split. The debug name carries the pane index, and that
    // is not cosmetic: a scroll view is reachable from outside this app only
    // by its debug name (afterhours_gaps.md #147), so with two of them on
    // screen a name that used to identify one widget now identifies two --
    // whichever the entity walk happens to reach first. Every named widget
    // inside a pane gets the same treatment (see pane_suffix).
    //
    // Pane 0 keeps the UNSUFFIXED names it has always had, so every scripted
    // assertion, every soak arm and every screenshot of the single-pane app
    // still addresses exactly what it addressed before.
    void pane_column(UIContext<InputAction>& ctx, Entity& parent,
                     AppComponent& app, int index, float w, float h);

    // The focused pane's marker: an accent hairline along the top of the pane.
    void focus_edge(UIContext<InputAction>& ctx, Entity& parent, float h) {
        (void)h;
        div(ctx, mk(parent, 4180),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(2.0f)})
                .with_absolute_position()
                .with_translate(0.0f, 0.0f)
                .with_custom_background(theme::accent())
                .with_roundness(0.0f)
                .with_render_layer(5)
                .with_debug_name("split_focus_edge"));
    }

    // Where a pane sits on SCREEN, for the hit tests that cannot ask the
    // widget tree (the click-to-focus above runs before the pane is built, and
    // afterhours hands out no rect until layout has run).
    RectangleType pane_screen_rect(const AppComponent& app, int index) const {
        (void)app;
        if (const model::ShellLeaf* leaf = shellFrame_.leaf_for_pane(index))
            return RectangleType{static_cast<float>(leaf->rect.x), static_cast<float>(leaf->rect.y),
                                 static_cast<float>(leaf->rect.width),
                                 static_cast<float>(leaf->rect.height)};
        auto* layout = find_singleton<LayoutComponent>();
        if (layout == nullptr) return RectangleType{0, 0, 0, 0};
        const auto& ws = layout->workspace;
        return RectangleType{ws.x, ws.y, ws.width, ws.height};
    }

    // The divider, and the drag along it.
    //
    // imm::divider is the LIBRARY's separator, not a hand-rolled one, and the
    // first version of this was hand-rolled before that was checked. What it
    // gets right and the hand-rolled one did not: the movement it reports is a
    // DELTA, so grabbing the bar 3px off centre moves it by what the mouse
    // moved rather than snapping the bar to the cursor. The hand-rolled one
    // set the ratio from the absolute mouse x and jumped on every grab.
    //
    // The 5px width is the hit target -- a 1px bar is not something a person
    // can reliably grab -- and the line the reader sees is 1px, painted down
    // the middle. The reference app has no 5px rules anywhere and the parity captures
    // would have caught it; the widget being wider than its ink is the way to
    // have both.
    void divider_bar(UIContext<InputAction>& ctx, Entity& parent,
                     AppComponent& app, float paneW, int which = 0) {
        const bool dragging = app.splitDragging;
        auto d = divider(ctx, mk(parent, which == 0 ? 2 : 4200 + which), Axis::X,
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kDividerW), percent(1.0f)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([dragging](RectangleType r) {
                    const float x = std::round(r.x + (r.width - 1.0f) * 0.5f);
                    afterhours::draw_rectangle(
                        RectangleType{x, r.y, 1.0f, r.height},
                        dragging ? theme::accent() : theme::border());
                })
                .with_debug_name(which == 0 ? std::string("split_divider")
                                            : "split_divider_" + std::to_string(which + 1)));
        // `down` on the element is the gesture; the app keeps the flag only so
        // the line can say it is being dragged. The library owns the gesture's
        // lifetime, which is what the old bool on the app was standing in for.
        const bool down =
            d.ent().template has<afterhours::ui::HasDragListener>() &&
            d.ent().template get<afterhours::ui::HasDragListener>().down;
        app.splitDragging = (which == 0 ? false : app.splitDragging) || down;
        if (!d) return;
        const int panes = static_cast<int>(app.active_pane_count());
        if (panes > 2) {
            const float usable = paneW - kDividerW * static_cast<float>(panes - 1);
            if (usable <= 1.0f) return;
            app.paneShares = model::shares_after_drag(model::normalized_shares(app.paneShares, panes),
                                                      which, d.template as<float>(), usable,
                                                      model::kPaneMinWidth);
            return;
        }
        const float usable = paneW - kDividerW;
        if (usable <= 1.0f) return;
        const float delta = d.template as<float>();
        const float nextLeft = split_left_width(app, paneW) + delta;
        app.splitRatio = clamped_split_left(nextLeft, usable) / usable;
    }

    // ---------------- "New since you last looked" --------------------------
    // A thread that gained twelve messages overnight looks exactly like one
    // that gained none: you reopen it, land at the bottom, and have no idea
    // where to start reading. Every mature client draws a line.
    //
    // The boundary is the newest message timestamp from the last time this
    // thread was open, persisted per thread. Messages after it are new.
    static constexpr float kNewDividerH = 26.0f;

    static void new_divider(UIContext<InputAction>& ctx, Entity& parent,
                            int id, int count, float rowW);

    // ---------------- Date dividers ----------------------------------------
    // Every row carries how long ago it was ("3h", "2d"), which answers
    // "recently?" and never answers "which day?". A thread worked over a week
    // reads as one undifferentiated column, and the moment a night passed
    // mid-conversation is invisible.
    //
    // So a row naming the day is drawn above the first message of each new
    // local calendar day. The day boundary is the rule rather than the
    // breakdown's "more than four hours": this row says a DAY's name, and a
    // gap rule would print "Tuesday, August 18" twice on a Tuesday and print
    // nothing at all when a conversation ran past midnight.
    //
    // Nothing above the first message: a thread's opening line does not need
    // to be told it is the first thing that happened.
    static constexpr float kDateDividerH = 26.0f;

    static bool starts_new_day(const api::Message& prev,
                               const api::Message& curr) {
        if (prev.created_at <= 0 || curr.created_at <= 0) return false;
        return !fmtutil::same_local_day(prev.created_at, curr.created_at);
    }

    // The rule is DRAWN, not typed: Roboto has no Box Drawing block and a
    // codepoint the font lacks paints nothing at all (afterhours_gaps.md #48).
    // The label is a real text element for the same reason as in new_divider —
    // drawn text never reaches the visible-text registry, so a divider painted
    // wholesale would be invisible to every assertion about it.
    static void date_divider(UIContext<InputAction>& ctx, Entity& parent,
                             int id, int64_t at, float rowW);

    // ---------------- Run-outcome divider ----------------------------------
    // A run ending is the one thing in a transcript that is not somebody
    // speaking, and the reference app draws it as such: a hairline across the column with
    // the server's own word for how the run ended centred in it
    // (`TranscriptView.runSeparator`, an `HStack(spacing: 8)` of
    // rule / 9pt text / rule with 2pt of vertical padding). Without it a run
    // that DIED and a run that is merely quiet look identical — the thread
    // just stops, and the reader has to infer from the sidebar's tag that
    // nothing is coming.
    //
    // Only a failure is red. The reference app's own comment records why: painting
    // everything that was not `completed` in the danger colour made the user's
    // own deliberate stop read as an error, and so would any outcome invented
    // after this build. Anything else prints in the faint text colour, and the
    // word is the backend's own string rather than an enum, so an outcome
    // hanabi has never heard of still reads.
    static constexpr float kRunOutcomeH = 17.0f;
    // Air above the divider row, on top of the turn's own kTurnGapBot.
    //
    // Measured, not derived: with the rule centred in a 22px row the reference
    // wants it at y299 and hanabi put it at y296. The reference app's separator is a
    // stack ITEM -- `bubbleBreathing = 9` under the bubble plus
    // `itemSpacing = 6` before the next row plus its own
    // `.padding(.vertical, 2)` -- where hanabi's turn gap is one number, so
    // there is no single the reference app constant this equals. The 3 is the difference
    // between the two arithmetics on the frozen frame.
    static constexpr float kRunOutcomeGapTop = 6.0f;
    // And the air under it. The rule stood 15pt above the next bubble
    // where the reference leaves 22, so a divider read as a caption on
    // the turn below it rather than a boundary between two.
    static constexpr float kRunOutcomeGapBot = 7.0f;

    // Every rule hanabi draws inside a transcript: one hairline over the
    // pane ground. The quarter-opacity muted grey this used to carry came
    // from an older reference palette, and two greys of rule in one pane is
    // still a defect a reader sees and a metric can't.
    static theme::Color transcript_rule() {
        return theme::hairline_on(theme::panel_bg());
    }


    // The reference app's `TranscriptGrouping.drawsOutcome`: a completed run is only
    // announced when it is the last thing in the thread. Mid-thread, a
    // successful run ending is noise — the next turn is the announcement.
    static bool draws_outcome(const std::string& outcome, bool isLast) {
        if (outcome.empty()) return false;
        return outcome != "completed" || isLast;
    }
    static bool draws_outcome(const api::Message& m, bool isLast) {
        return !m.run_note.empty() || draws_outcome(m.run_outcome, isLast);
    }
    static std::string outcome_label(const api::Message& m) {
        return hanabi::run_outcome::label(m.run_outcome, m.run_note);
    }

    static bool outcome_is_failure(const std::string& outcome) {
        return outcome == "failed" || outcome == "error";
    }

    // The rule is DRAWN and the word is a real text element, for the reasons
    // date_divider gives: Roboto has no Box Drawing block (gaps #48), and text
    // painted in on_draw_fg never reaches the visible-text registry, so a
    // divider drawn wholesale is invisible to every assertion about it.
    static void run_outcome_divider(UIContext<InputAction>& ctx, Entity& parent,
                                    int id, const api::Message& m, float rowW);

    static bool caret_on_first_line(const std::string& text, size_t caret) {
        const size_t firstBreak = text.find('\n');
        return firstBreak == std::string::npos || firstBreak >= caret;
    }

    static bool caret_on_last_line(const std::string& text, size_t caret) {
        return text.find('\n', caret) == std::string::npos;
    }

    // Is any text field holding the keyboard? While one is, the reading keys
    // belong to it: Home and End move the caret, and space is a character.
    // Make one text element selectable: hit-testable, tracked for press and
    // drag, and showing an I-beam. The listener is empty — an element with no
    // click or drag listener is never eligible to be the hot element
    // (gap #38), so it exists purely to make the pointer visible here.
    // ---- Work-tracker ids -------------------------------------------------
    // The ids this deployment can actually open. Empty whenever no tracker
    // host is configured, which is what keeps an id prose instead of a link
    // that goes nowhere (src/ui/link_detect.h says why).
    // A user message's thread references drawn by their CURRENT titles (the
    // reference's iss-xxxx; ui/thread_mention.h titled): only threads this
    // client holds are named, the rest stay their URL. Cheap when the text
    // holds no reference -- one find.
    // Whether raw message text could hold a thread reference: one find on the
    // wire text, so the per-frame paths pay nothing for the common message.
    static const std::vector<std::string>& thread_ref_prefixes(const AppComponent& app) {
        // Rebuilt only when the web base changes: this runs per message per
        // frame and must not allocate. The web app's second host rides here
        // too, or the cheap check would turn away a reference the reader
        // itself accepts.
        static std::string base;
        static std::vector<std::string> prefixes;
        if (base != app.webBaseUrl) {
            base = app.webBaseUrl;
            prefixes = hanabi::mention::readable_prefixes(base);
        }
        return prefixes;
    }
    static bool may_hold_thread_ref(const std::string& raw) {
        AppComponent* app = app_singleton();
        if (app == nullptr || app->webBaseUrl.empty()) return false;
        for (const std::string& prefix : thread_ref_prefixes(*app))
            if (raw.find(prefix) != std::string::npos) return true;
        return false;
    }
    static hanabi::mention::Titled titled_refs_of(const api::Message& m) {
        if (!may_hold_thread_ref(m.text)) return {};
        return titled_refs(display_source(m));
    }

    static hanabi::mention::Titled titled_refs(const std::string& text) {
        AppComponent* app = app_singleton();
        if (app == nullptr || !may_hold_thread_ref(text)) {
            hanabi::mention::Titled t;
            t.text = text;
            return t;
        }
        return hanabi::mention::titled(text, app->webBaseUrl, [app](const std::string& id) {
            const api::SessionSummary* s = app->find_summary(id);
            return s == nullptr ? std::string() : hanabi::mention::row_title(*s);
        });
    }

    // The drawn names' spans in the final body, in order, as thread links --
    // found by searching each name after the last, since the body has been
    // through the line normaliser since it was substituted.
    static void add_title_links(const std::string& body, const hanabi::mention::Titled& t,
                                std::vector<hanabi::links::Link>& out) {
        if (t.labels.empty()) return;
        std::size_t from = 0;
        for (const auto& [label, id] : t.labels) {
            const std::size_t at = body.find(label, from);
            if (at == std::string::npos) continue;
            out.push_back(hanabi::links::Link{at, label.size(),
                                              std::string(hanabi::links::kThreadPrefix) + id});
            from = at + label.size();
        }
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.off < b.off; });
    }

    static std::vector<hanabi::links::Link> links_in(const std::string& text) {
        AppComponent* app = app_singleton();
        if (app == nullptr) return {};
        std::vector<hanabi::links::Link> out;
        if (!app->trackerBaseUrl.empty()) out = hanabi::links::find(text);
        // Thread references (an @ mention's URL): opened in a tab here, not
        // handed to a browser, when this client holds the thread.
        if (!app->webBaseUrl.empty()) {
            const auto threads = hanabi::mention::find_threads(text, app->webBaseUrl);
            if (!threads.empty()) {
                for (const auto& f : threads)
                    out.push_back(hanabi::links::Link{
                        f.off, f.len, std::string(hanabi::links::kThreadPrefix) + f.id});
                std::sort(out.begin(), out.end(),
                          [](const auto& a, const auto& b) { return a.off < b.off; });
            }
        }
        return out;
    }

    // Where a link goes: a tracker id to the tracker, a thread reference to
    // the web app's page for it (what the message menu copies or opens).
    static std::string link_url(const AppComponent& app, const std::string& id) {
        if (id.starts_with("http://") || id.starts_with("https://")) return id;
        const std::string_view tp = hanabi::links::kThreadPrefix;
        if (id.rfind(tp, 0) == 0)
            return hanabi::mention::link_for(app.webBaseUrl, id.substr(tp.size()));
        return hanabi::links::url_for(app.trackerBaseUrl, id);
    }

    // Recolour the spans covering each link so an id reads as one. The runs
    // are split, never re-measured: the VISIBLE text is untouched, so wrap and
    // height are exactly what the measure pass computed.
    static void add_inline_links(const InlineParse& ip,
                                 std::vector<hanabi::links::Link>& out) {
        for (const auto& l : ip.links) {
            const bool taken = std::any_of(out.begin(), out.end(), [&](const auto& o) {
                return l.off < o.off + o.len && o.off < l.off + l.len;
            });
            if (!taken) out.push_back(hanabi::links::Link{l.off, l.len, l.url});
        }
        std::sort(out.begin(), out.end(),
                  [](const auto& a, const auto& b) { return a.off < b.off; });
    }
    static void colour_links(InlineParse& ip,
                             const std::vector<hanabi::links::Link>& links);

    // Where a built element actually paints. rect() stays in layout
    // space, while the draw callbacks get the rect after every ancestor
    // has had its say -- the transcript's scroll above all. Testing the
    // pointer against the layout rect put every link and selection one
    // scroll offset away from its glyphs, which nobody saw until a
    // settled reply left the transcript scrolled by 13pt and a click on
    // the underline missed the link under it.
    static RectangleType painted_rect(Entity& el) {
        return afterhours::ui::detail::apply_ancestor_transform(
            el, el.get<afterhours::ui::UIComponent>().rect());
    }

    // A press on an id opens it. The hit test re-derives where the run landed
    // (afterhours_gaps.md #51 — there is still no way to ask), and the pointer
    // cursor over an id comes from the same answer.
    static void link_hotspot(UIContext<InputAction>& ctx, Entity& el,
                             const std::string& text,
                             const std::vector<hanabi::links::Link>& links,
                             float fontPx,
                             const hanabi::find_highlight::Leading& lead = {},
                             const ecs::LineDrawState* drawn = nullptr);

    static void selectable_text(
        UIContext<InputAction>& ctx, Entity& el, std::string_view text,
        float fontPx, const hanabi::find_highlight::Leading& lead = {},
        std::span<const hanabi::run_text::Run> runs = {},
        float lineH = 0.0f, const std::string& face = {});

    // ---- What find can actually paint --------------------------------------
    //
    // The count and the highlight must agree. The highlight is drawn per
    // RENDERED line — the string the renderer hands to draw_text_in_rect after
    // markdown normalization and inline-marker parsing — while the obvious
    // thing to count is the message's stored text. Those are different
    // strings: "**ledger**" stores ten characters and paints six, so a naive
    // scan finds matches that can never be highlighted, and the tally says 3
    // where the reader can see 2. A count that disagrees with the highlighting
    // is worse than a lower count, so counting is done over exactly the
    // strings that get painted, and nothing else is counted.
    //
    // Deliberately NOT included, because none of them are highlighted:
    // markdown tables and fenced code blocks (their own render paths), tool
    // rows, and the sub-agent chips. A match inside a code block is real and
    // this will not find it — that is a gap in the feature, not a lie about
    // it, and it is noted in the PR.
    static std::vector<std::string> paintable_lines(const api::Message& m,
                                                    bool rich);

    // Times on transcript rows are a preference: a reader who knows when the
    // conversation happened is only being crowded by four more stamps. Read
    // per use rather than cached — the toggle takes effect on the next frame,
    // with the settings sheet still open over the transcript.
    static bool show_times() { return Settings::get().get_show_timestamps(); }

    // The other three transcript preferences, read the same way and for the
    // same reason: each is answered per use so the sheet open over the
    // transcript shows the change on the very next frame.
    static bool show_date_dividers() {
        return Settings::get().get_show_date_dividers();
    }
    static bool show_reasoning() {
        return Settings::get().get_show_reasoning();
    }
    static bool fold_long_messages() {
        return Settings::get().get_fold_long_messages();
    }

    // One match: which message, and where in it.
    //
    // WHAT THE TALLY IS. Every paintable match in the loaded thread — not the
    // ones currently on screen. Bands are painted only for the messages the
    // virtualization window built, so `bands <= findCount`, and equality holds
    // only when the whole thread fits the window. That gap is the feature:
    // "3 of 47" answers "how many are in this thread", which is what it
    // answers in every other editor, and the chevrons are how you walk to the
    // 44 that are not in front of you.
    //
    // The rule that IS load-bearing runs the other way — nothing is counted
    // that find could not paint. Same rows (user and assistant, no tool rows,
    // no system captions, no thinking blocks), same normalization
    // (paintable_lines), same operator predicate on both sides, and the same
    // LOGICAL line on both sides: find_highlight::paint_bands matches over the
    // whole line and then places the hit on the wrapped ones, so a multi-word
    // query broken across a soft wrap is painted rather than counted-only
    // (docs/SEARCH.md S12). A match that survives all of that is one a scroll
    // can bring under a band.
    //
    // The remaining exception is a match in the folded tail of a long message,
    // which is at least reachable by a click on the fold rather than by
    // nothing at all.
    using Match = hanabi::find_memo::Match;

    static const std::vector<Match>& collect_matches(
        Pane& pane, const api::Session& s, const find_ops::Query& q,
        float wrapWidth, std::uint64_t foldRevision) {
        const auto before = pane.findMemo.stats();
        hanabi::find_memo::PaintPolicy policy;
        policy.wrap_width = wrapWidth;
        policy.fold_long_messages = fold_long_messages();
        policy.show_reasoning = show_reasoning();
        policy.broadcast_mode = hanabi::redact::broadcast_mode();
        policy.fold_revision = foldRevision;
        const auto& out = pane.findMemo.collect(
            s, pane.transcriptVersion, q, policy,
            [](const api::Message& m, bool rich) {
                return paintable_lines(m, rich);
            });
        const auto after = pane.findMemo.stats();
        hanabi::prof::tick("find.memo_hit",
                           after.result_hits - before.result_hits);
        hanabi::prof::tick("find.memo_miss",
                           after.result_misses - before.result_misses);
        hanabi::prof::tick("find.rows_visited",
                           after.rows_visited - before.rows_visited);
        hanabi::prof::tick("find.message_work",
                           after.message_work - before.message_work);
        hanabi::prof::tick("find.normalize",
                           after.normalized - before.normalized);
        hanabi::prof::tick("find.normalize_reused",
                           after.normalized_reused - before.normalized_reused);
        hanabi::prof::gauge("find.memo_entries", pane.findMemo.entries());
        return out;
    }

    static const find_ops::Query& live_query() {
        static const find_ops::Query empty;
        const Pane* p = painting_pane();
        return p == nullptr ? empty : p->findMemo.query();
    }

    // What find should paint inside message `index` — the query's text, or
    // nothing at all when an operator has excluded that row.
    static std::string paint_query_for(int index) {
        const Pane* p = painting_pane();
        if (p == nullptr || !p->findOpen || p->findQuery.empty() ||
            !p->openSession)
            return std::string();
        const find_ops::Query& q = live_query();
        if (q.invalid || q.text.empty()) return std::string();
        if (!p->findMemo.row_is_paintable(static_cast<std::size_t>(index)))
            return std::string();
        return q.text;
    }

    static const std::vector<std::size_t>* paint_offsets_for(
        int messageIndex, std::size_t lineIndex) {
        const Pane* p = painting_pane();
        if (p == nullptr || messageIndex < 0) return nullptr;
        return p->findMemo.line_hits(static_cast<std::size_t>(messageIndex),
                                     lineIndex);
    }

    // Move the current match one step and ask the transcript to scroll it into
    // view. The Cmd+G chord and the find bar's chevrons both come through
    // here, so they cannot drift onto different matches.
    static void apply_find_step(Pane& pane, hanabi::find_nav::Step s) {
        if (s == hanabi::find_nav::Step::None || pane.findCount <= 0) return;
        pane.findIndex =
            hanabi::find_nav::advance(pane.findIndex, pane.findCount, s);
        pane.findCurrent = {};
        pane.findScrollPending = true;
    }

    // The find bar: an overlay pinned to the transcript's top-right, so it
    // never displaces the conversation under it.
    void find_bar(UIContext<InputAction>& ctx, Entity& parent,
                  AppComponent& app, Pane& pane, float paneW, int matchCount,
                  const find_ops::Query& q, float topOffset = 0.0f);

    // The prompt for the turn under the viewport, once that prompt has
    // scrolled away. Returns the room it took at the top, so find can sit
    // under it instead of on it.
    float sticky_prompt_strip(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app, Pane& pane,
                              const model::TranscriptLedger& led,
                              float ledgerOriginY, float scrollY,
                              float listTop, float gutter, float colW);

    static theme::PaneScope pane_theme_scope(const std::string& sessionId) {
        const hanabi::session_theme::Resolved r = hanabi::session_theme::resolve(
            hanabi::session_theme::parse(Settings::get().get_session_theme(sessionId)),
            theme::mode() == theme::Mode::Light, theme::accent_choice());
        return theme::PaneScope(r.light ? theme::Mode::Light : theme::Mode::Dark, r.accent, r.palette);
    }


    // Bare metadata: held ink and a canvas halo over a backdrop, filed ink
    // and nothing behind it on the flat canvas. There are no pills here --
    // the reference tried a row of them and removed it.
    static bool backdrop_drawing() {
        return background_pane::preset() != hanabi::background::Preset::Off;
    }
    static theme::Color metadata_ink(theme::color::Rgb ink, bool glyph = false) {
        return theme::color::to_color(hanabi::transcript::metadata_ink(
            ink, theme::roles().canvas, backdrop_drawing(), glyph));
    }
    static theme::Color stamp_ink(bool glyph = false) {
        return metadata_ink(theme::roles().stamp, glyph);
    }
    static ComponentConfig& haloed(ComponentConfig& cfg) {
        if (backdrop_drawing()) with_metadata_halo(cfg);
        return cfg;
    }
    static void numeric_row(UIContext<InputAction>& ctx, Entity& parent,
                            const std::string& text, float height,
                            theme::Color ink, float pt, bool zoomed = true,
                            float maxW = 0.0f,
                            afterhours::colors::FontWeight weight =
                                afterhours::colors::FontWeight::Regular) {
        hanabi::a11y::set_name(parent, text);
        numeric_text::render(ctx, parent, text, height, ink, pt, zoomed,
                             weight, maxW, backdrop_drawing());
    }

    // The pane header: a 40pt band stacked above the transcript, solid in
    // the pane's filed header so the tab opens into its own header. No fade
    // below it and no resting/scrolled shares -- content clips at the
    // transcript's top.
    //
    // The band stays, and so does the Working capsule. A hosted transcript
    // that isn't a layout panel paints neither at rest, which is what the
    // comparison film caught; the reference's preview baseline and its
    // Multiplex film both show the solid band, and Multiplex shows the
    // capsule and the orange dot inside it. Hanabi's panes are layout
    // panels, so matching the hosted film here would be matching the
    // wrong surface.
    void render_pane_header(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, Pane& pane, float paneW);

    void render_transcript(UIContext<InputAction>& ctx, Entity& parent,
                           AppComponent& app, Pane& pane, float paneW,
                           float paneH);

    // Persistent composer pinned to the bottom of the transcript pane. A real,
    // functional afterhours text_input + a Send affordance.
    //
    // WIRING (Phase SEND): the api::Client interface now exposes
    // send_message(session_id, prompt) + supports_send(). When the backend
    // supports replies (the mock DOES; a chat-path-configured http backend
    // does), the Send button is ENABLED whenever the draft is non-empty: on
    // click it sets app.requestSendPrompt (serviced by LoaderSystem, which runs
    // send_message async and appends the user prompt + assistant reply to
    // app.pane().openSession->messages) and clears the local draft. When the backend
    // can't reply (an unconfigured http backend), the button stays disabled-
    // styled with an honest caption instead of faking it.
    // The model picker: a popover over the composer strip listing the models
    // this deployment serves (src/core/model_menu.h says where the list comes
    // from), with the current one marked. Choosing writes the default-model
    // preference and nothing else — there is no in-flight state to show a
    // spinner for, because there is no per-session model verb in this client
    // to wait on. The settings sheet's Model row reads and writes the same
    // value, so the two can never disagree.
    static void publish_popover_occluder(Entity& popEnt) {
        if (!popEnt.has<afterhours::ui::UIComponent>()) return;
        const auto r = popEnt.get<afterhours::ui::UIComponent>().rect();
        if (r.width <= 0.0f || r.height <= 0.0f) return;
        hanabi::overlay::publish_occluder(
            hanabi::surface::Rect{r.x, r.y, r.width, r.height});
    }

    // The reference's one model panel (ModelPopover), drawn to the first
    // native capture of it (/tmp/hz-ref5/strip/model.png, 2x; the source
    // constants agree: ModelPopover.inset = 12, VStack spacing 10,
    // EffortMeter 4x8 cells gap 2): a 259pt panel; "Model" header (body,
    // semibold) with a `default` capsule and an info glyph at the right;
    // hairline; the model rows on a 20pt pitch -- 8pt radio at x 12.5, label
    // at x 30, accent + primary when current, muted otherwise -- and a
    // `default` row that names the resolved model right-aligned; hairline;
    // "Effort" (micro, semibold, muted) with the five-cell meter at the
    // right, the level rows, and `default` naming the resolved level;
    // hairline; "Harness" with a `Locked` capsule, the session's harness as
    // a checked row, and the two-line note. BOTH the resolved model's row and
    // the `default` row are lit when the session has no pin: the capture
    // shows it and it is the meaning (what runs, and that it runs by
    // default). Every row changes THIS SESSION's tuning through
    // `patch_session_options` (spec 115) -- never a Settings default -- and
    // "current" is read off the session's FOLDED tuning, so the radio moves
    // when the server's echo lands, not when the row is pressed. The harness
    // is read off the attach (`hello.state.harness`); there is no pick list,
    // the reference has none either: a harness cannot change after the first
    // message. Dismissal is the reference's InWindowPanel rule: a click
    // anywhere outside the panel and its chip closes it -- a click into the
    // other split pane included -- and so does Escape; a dismissal never
    // writes anything.
    //
    // UNVERIFIED against the capture until hanabi's own is taken beside it:
    // the exact glyph shapes (info circle, lock, checkmark), the capsule
    // stroke, and nano (8pt) text, which hanabi draws at MICRO (9pt) for
    // want of a token.
    void render_model_popover(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app, Entity& anchorEnt,
                              const Pane& ownPane);

    static model::PaneState& staged_state(const api::OutgoingTarget& target) {
        return model::pane_states().touch(
            model::pane_key(target.pane_index, target.draft_key));
    }

    static model::PaneState& staged_state(AppComponent& app) {
        return staged_state(app.current_composer_target());
    }

    static api::OutgoingMessage snapshot_composer_message(
        AppComponent& app, std::string text,
        api::OutgoingTarget target = {}) {
        if (!target.valid()) target = app.current_composer_target();
        auto& state = staged_state(target);
        const api::Client* owner =
            target.session_id.empty() ? app.client.get()
                                      : app.client_for(target.session_id);
        return model::snapshot_outgoing(
            state, std::move(text), std::move(target),
            owner && owner->supports_attachments());
    }

    static bool running_for(AppComponent& app, const api::OutgoingTarget& target) {
        return app.sending_for(target.session_id) || app.should_steer(target);
    }
    // One send path for Return, the button, and the verbs that send words.
    // A running thread's message goes to the server's queue at its stamped
    // boundary; an idle one streams, because there's a reply to read.
    static void dispatch_message(AppComponent& app, api::OutgoingMessage message) {
        const std::string id = message.target.session_id;
        if (app.clearArmed.count(id) != 0) {
            app.clearArmed.erase(id);
            AppComponent::QueueJob job;
            job.kind = AppComponent::QueueJob::Kind::ExecClear;
            job.sessionId = id;
            job.pane = app.clamp_pane(message.target.pane_index);
            job.message = std::move(message);
            app.queueJobs.push_back(std::move(job));
            return;
        }
        // The conversation's own client decides. The primary backend's
        // server queue must never swallow a provider chat's send, and
        // a provider that streams shouldn't wait on a backend that
        // can't.
        const api::Client* owner = app.client_for(id);
        if (owner && owner->supports_server_queue() &&
            running_for(app, message.target)) {
            app.send_to_queue(std::move(message));
            return;
        }
        // The loader's slot may be another conversation's for minutes,
        // and its request may already hold an older send it dispatched
        // at the end of its pass. Either way this message goes where
        // the reader can see it now, never over the top of a request.
        const model::SendSlot slot = app.send_slot_for(id);
        std::optional<api::OutgoingMessage>& request =
            slot == model::SendSlot::Stream ? app.requestStream
                                            : app.requestSend;
        const model::SendRoute route =
            app.send_route(slot, id, request.has_value());
        if (route == model::SendRoute::Start)
            request = std::move(message);
        else
            app.queue_blocked_send(std::move(message), route);
    }
    // Let a held edit go: the words given go back to the queue (or out as
    // an ordinary send when nothing is running any more).
    static void close_queued_edit(AppComponent& app, const api::OutgoingTarget& target,
                                  const std::string& words, bool discardUnchangedRead = false) {
        const auto it = app.heldEdits.find(target.session_id);
        if (it == app.heldEdits.end()) return;
        const api::HeldQueuedEdit held = it->second;
        if (discardUnchangedRead && held.already_read && words == held.original) {
            app.heldEdits.erase(it);
            api::disk_cache::clear_held_edit(target.session_id);
            return;
        }
        api::OutgoingMessage message;
        message.text = words;
        message.target = target;
        message.apply = held.apply;
        message.local_id = api::attachments::make_local_id();
        if (app.client_for(target.session_id) &&
            app.client_for(target.session_id)->supports_server_queue() &&
            running_for(app, target)) {
            app.send_to_queue(std::move(message), true);
        } else {
            app.heldEdits.erase(it);
            api::disk_cache::clear_held_edit(target.session_id);
            dispatch_message(app, std::move(message));
        }
    }

    static void consume_composer_snapshot(const api::OutgoingMessage& message) {
        if (!message.target.valid()) return;
        auto& state = staged_state(message.target);
        for (const auto& sent : message.attachments) {
            const auto found = std::find(state.attachments.begin(),
                                         state.attachments.end(), sent);
            if (found != state.attachments.end()) state.attachments.erase(found);
        }
        state.replyDraft.clear();
        if (!message.attachments.empty()) state.attachmentNotice.clear();
        state.persistedReplyDraft.clear();
        state.persistedAttachments = state.attachments;
        api::disk_cache::save_draft_state_async(
            model::persisted_reply_key(message.target.pane_index,
                                       message.target.draft_key),
            api::disk_cache::Draft{"", state.attachments});
    }

    static void remember_composer_snapshot(
        const api::OutgoingMessage& message) {
        if (!message.target.valid()) return;
        auto& state = staged_state(message.target);
        state.sent.push_back(message.text);
        state.walkIndex = 0;
        state.stashedDraft.clear();
    }

    static std::vector<api::Attachment>& staged_attachments(AppComponent& app) {
        return staged_state(app).attachments;
    }

    static constexpr float kAttachChipH = 38.0f;
    static constexpr float kAttachNoteH = 16.0f;
    // A capture's card: the shot at a size a reader can recognise, its app
    // text beside it. Fixed, because the preview's line count is fixed --
    // the band shouldn't jump as drafts restore.
    static constexpr float kCaptureCardH = 156.0f;
    static std::size_t capture_cards(const std::vector<api::Attachment>& attachments) {
        std::size_t n = 0;
        for (const auto& a : attachments)
            if (!a.capture_text.empty()) ++n;
        return n;
    }
    static float attachment_content_w(const AppComponent& app,
                                      float paneW = 0.0f) {
        // Staged files stand on the dock shelf at 14/14, like the ask card.
        // The reading-column gutter the dock itself abandoned used to
        // price them, so at a 796 pane they started at the shelf's 14 and
        // left 46 trailing. No 80 floor either: a floor wider than the
        // shelf only pushes chips out of a narrow pane.
        const float width = paneW > 0.0f ? paneW : app.lastComposerPaneW;
        return std::max(0.0f, width - kDockShelfInset * 2.0f);
    }
    // A staged chip is as wide as its name needs, to a cap, and never
    // wider than the shelf. Chips used to divide the whole shelf between
    // them, so one short filename stretched across a wide pane and four
    // long ones got a slot each whether they needed it or not.
    static float attachment_chip_w(const api::Attachment& att, float contentW) {
        const float name = std::min(
            180.0f, std::ceil(theme::text_px(att.name, theme::type::SM)) +
                        2.0f * afterhours::ui::kTextInset);
        return std::clamp(64.0f + name, 0.0f,
                          std::max(0.0f, contentW - 8.0f));
    }
    static std::size_t attachment_rows(
        const std::vector<api::Attachment>& attachments, float contentW) {
        if (attachments.empty()) return 0;
        std::size_t rows = 1;
        float used = 0.0f;
        for (const auto& att : attachments) {
            const float slot = attachment_chip_w(att, contentW) + 8.0f;
            if (used > 0.0f && used + slot > contentW) {
                ++rows;
                used = slot;
            } else {
                used += slot;
            }
        }
        return rows;
    }
    // The strip's height for the FOCUSED pane's composer; the two-target form
    // below is what a split's shared row uses (the taller of the two).
    static float attachments_h(AppComponent& app) {
        return attachments_h(app, app.current_composer_target());
    }
    static float attachments_h(AppComponent& app, const api::OutgoingTarget& target,
                               float paneW = 0.0f) {
        auto& state = staged_state(target);
        const std::size_t count = state.attachments.size();
        if (count == 0) {
            if (state.attachmentLayoutGrace > 0) {
                --state.attachmentLayoutGrace;
                return state.attachmentLayoutHeight;
            }
            state.attachmentLayoutHeight = 0.0f;
            return 0.0f;
        }
        const std::size_t rows = attachment_rows(
            state.attachments, attachment_content_w(app, paneW));
        state.attachmentLayoutHeight =
            kAttachChipH * static_cast<float>(rows) + kAttachNoteH + 6.0f +
            (rows > 1 ? 8.0f : 0.0f) +
            (kCaptureCardH + 8.0f) * static_cast<float>(capture_cards(state.attachments));
        state.attachmentLayoutGrace = 2;
        return state.attachmentLayoutHeight;
    }

    static std::size_t open_ask_index(const AppComponent& app) {
        const auto* asks = app.asks_for(ask_pane(app).openSession->summary.id);
        if (asks == nullptr || asks->empty()) return 0;
        hanabi::SmallVector<hanabi::ask::AskShown, 8> rows;
        for (const auto& a : *asks) {
            hanabi::ask::AskShown row;
            row.chosen = a.id() == app.askState.shownId;
            const auto at = app.askState.answers.find(a.id());
            row.has_draft = at != app.askState.answers.end() &&
                            hanabi::ask::has_draft(a, at->second);
            rows.push_back(row);
        }
        return hanabi::ask::shown_index(rows);
    }

    // The whole ask on screen: what a Submit, a Decline or a Cancel sends,
    // and what "is anything still unanswered" reads.
    static const api::PendingAsk* open_ask_full(const AppComponent& app) {
        if (app.view != SmartView::Chat || !ask_pane(app).openSession)
            return nullptr;
        const auto* asks = app.asks_for(ask_pane(app).openSession->summary.id);
        if (asks == nullptr || asks->empty()) return nullptr;
        return &(*asks)[open_ask_index(app)];
    }

    static int ask_page(const AppComponent& app, const api::PendingAsk& full) {
        return hanabi::ask::clamp_page(full, app.askState.page_of(full.id()));
    }

    // The ask as its current PAGE shows it (hanabi::ask::page_view): every
    // layout, draw and keyboard path reads this. Rebuilt only when the page or
    // the question on it changes -- callers hold a reference to it across
    // helpers that call back in here, so it must not be reassigned under them.
    static const api::PendingAsk* open_ask(const AppComponent& app) {
        const api::PendingAsk* full = open_ask_full(app);
        if (full == nullptr || !hanabi::ask::paged(*full)) return full;
        static api::PendingAsk view;
        static std::string viewKey;
        const int page = ask_page(app, *full);
        std::string key = full->id();
        key.reserve(key.size() + full->message.size() + 64);
        key += '#';
        key += std::to_string(page);
        key += '/';
        key += std::to_string(full->questions.size());
        if (page < static_cast<int>(full->questions.size())) {
            const auto& q = full->questions[static_cast<std::size_t>(page)];
            key += '|';
            key += q.key;
            key += '|';
            key += std::to_string(q.prompt.size());
            key += '|';
            key += std::to_string(q.options.size());
            key += '|';
            key += std::to_string(static_cast<int>(q.control));
        }
        key += '|';
        key += full->message;
        if (key != viewKey) {
            view = hanabi::ask::page_view(*full, page);
            viewKey = std::move(key);
        }
        return &view;
    }

    // The body's natural height for a page: its question (or the review),
    // plus the tab row a paged form carries above it.
    static float ask_body_natural(const AppComponent& app,
                                  const api::PendingAsk& pageAsk, int inputLines,
                                  const std::vector<hanabi::ask::QuestionMetrics>& metrics) {
        const api::PendingAsk* full = open_ask_full(app);
        if (full == nullptr || !hanabi::ask::paged(*full) ||
            full->id() != pageAsk.id())
            return hanabi::ask::body_h(pageAsk, inputLines, metrics, ask_scale());
        const int page = ask_page(app, *full);
        const float base = hanabi::ask::is_review(*full, page)
                               ? hanabi::ask::review_h(*full, ask_scale())
                               : hanabi::ask::body_h(pageAsk, inputLines, metrics, ask_scale());
        return base + hanabi::ask::kTabsH;
    }

    static constexpr float kComposerBaseH = 98.0f;
    // The dock shelf's inset, leading and trailing. The dock takes the
    // pane width rather than the reading column, and everything standing
    // on the shelf -- the ask card included -- reads this one number.
    static constexpr float kDockShelfInset = 14.0f;
    static constexpr float kAskMinTranscriptH = 120.0f;
    static constexpr float kAskActionW = 96.0f;
    static constexpr float kAskActionGap = 8.0f;
    static constexpr float kAskScrollbarW = 10.0f;
    static constexpr float kAskArityW = 64.0f;
    // The question dock's words at this pane's text factor. Prose and
    // choices are in the reference's continuous set, so 90% prose doesn't
    // leave a full-size question under it; the action buttons stay chrome.
    static float ask_scale() { return static_cast<float>(text_zoom()); }
    static float ask_px() { return theme::type::text_points(theme::type::CHROME_BODY_PT); }

    static float ask_arity_w(float rowW) {
        if (rowW < kAskArityW * 2.5f) return 0.0f;
        return kAskArityW;
    }
    static constexpr float kAskOptionInset = 26.0f;

    static float ask_option_text_w(float bodyTextW) {
        // A floor, because a narrow tile can otherwise hand the wrapper
        // nothing at all and the option lines come out w=0. The inset is
        // what gives at that size, not the words.
        return std::max(40.0f, bodyTextW - kAskOptionInset * 2.0f);
    }
    static constexpr const char* kAskFileHint =
        "A file cannot be attached from hanabi.";
    static constexpr const char* kAskChildUnknownHint =
        "Couldn't reach the sub-agent — answer this in its own thread.";
    static constexpr const char* kAskChildFileHint =
        "This one may take a file — answer it in the sub-agent's thread.";
    // The transcript's reading column for a band: the transcript-width
    // setting's column, capped at the band. "full" is the band itself.
    // The composer dock doesn't take this column at all.
    static constexpr float kComposerReadCol = 768.0f;
    static float read_column(float paneW) {
        const std::string& tw = Settings::get().get_transcript_width();
        if (tw == "full") return paneW;
        if (tw == "wide") return hanabi::reading_column::fixed(paneW, hanabi::reading_column::kWide);
        if (tw == "comfortable") return std::min(paneW, kComposerReadCol);
        return hanabi::reading_column::fit(paneW);
    }
    static constexpr float kComposerColInset = 12.0f;

    static std::string ask_retry_label(api::AskAction failed,
                                       const std::string& submitLabel,
                                       const std::string& declineLabel) {
        switch (failed) {
            case api::AskAction::Accept: return submitLabel;
            case api::AskAction::Decline: return declineLabel;
            case api::AskAction::Cancel: return "Escape";
        }
        return submitLabel;
    }

    static void ask_set_tab_stop(Entity& e, bool focusable) {
        const bool skipping = e.has<afterhours::ui::SkipWhenTabbing>();
        if (focusable && skipping)
            e.removeComponent<afterhours::ui::SkipWhenTabbing>();
        else if (!focusable && !skipping)
            e.addComponent<afterhours::ui::SkipWhenTabbing>();
    }

    static bool ask_theme_is_dark() { return theme::is_dark(); }

    // A disabled action keeps its SHAPE: the raised hairline, halved toward
    // the card. Halving the window hairline (#262F38) gave an edge the same
    // colour as the card under the reference palette, so a disabled pair --
    // the unanswerable-backend card's Approve/Deny -- drew no buttons at all.
    static theme::Color ask_disabled_border() {
        const theme::Color c = theme::border_raised();
        const theme::Color bg = theme::panel_bg_2();
        const auto mix = [](unsigned char a, unsigned char b) {
            return static_cast<unsigned char>((static_cast<int>(a) + b) / 2);
        };
        return theme::Color{mix(c.r, bg.r), mix(c.g, bg.g), mix(c.b, bg.b),
                            c.a};
    }

    static void draw_ask_action_label(RectangleType r, const std::string& text,
                                      theme::Color ink) {
        const float px = theme::type::SM;
        const float w = theme::text_px(text.c_str(), px);
        const float x = r.x + (r.width - w) * 0.5f;
        const float y = r.y + (r.height - px) * 0.5f;
        afterhours::draw_text(text.c_str(), x, y, px, ink);
    }

    static theme::Color ask_disabled_ink() {
        return theme::ask_action_disabled_ink();
    }

    static theme::Color ask_enabled_action_ink() {
        return theme::ask_action_enabled_ink();
    }

    static int ask_action_count(const AppComponent& app) {
        if (!ask_pane(app).openSession) return 2;
        const auto* all = app.asks_for(ask_pane(app).openSession->summary.id);
        return (all != nullptr && all->size() > 1) ? 3 : 2;
    }

    static float ask_action_w(const AppComponent& app) {
        const float n = static_cast<float>(ask_action_count(app));
        const float inner = ask_text_w(app);
        const float each = (inner - kAskActionGap * (n - 1.0f)) / n;
        if (each >= kAskActionW) return kAskActionW;
        return each < 1.0f ? 1.0f : each;
    }

    static float ask_card_w(const AppComponent& app) {
        const float scopedW = ask_pane_cursor().width;
        const float paneW = scopedW > 0.0f ? scopedW
                            : app.lastComposerPaneW > 0.0f
                                ? app.lastComposerPaneW
                                : hanabi::viewport::width();
        // The card stands on the dock shelf at 14/14. It used to centre
        // on the reading column with a 24 floor, which the dock itself
        // stopped doing: at a 796 pane the card started at the shelf's
        // 14 and left 34 trailing. No minimum card either -- a floor
        // wider than the shelf only pushes the card out of its pane, and
        // what a tile that narrow should look like needs a ruling.
        return std::max(0.0f, paneW - kDockShelfInset * 2.0f);
    }

    static float ask_text_w(const AppComponent& app) {
        return std::max(40.0f, ask_card_w(app) - hanabi::ask::kPad * 2.0f);
    }

    static int ask_message_lines(const api::PendingAsk& ask, float textW) {
        if (ask.message.empty()) return 0;
        return hanabi::ask::clamp_message_lines(
            ask_wrap_lines(ask.message, textW));
    }

    static std::string ask_input_text(const api::PendingAsk& ask) {
        return api::elicitation::capped_input(ask.input);
    }

    // The approval body reserves height for exactly the spans that will be
    // DRAWN, by asking the same wrapper the draw asks.
    //
    // Count and spans share one core now (the library breaks an over-wide
    // word itself at cc889090), but the history is why this asks for the
    // spans: count_lines() used to leave an over-long word whole while the
    // draw split it. A command line is nothing BUT over-long words, so the
    // two disagreed by
    // a factor of two: at 340x620 the longapproval fixture reserved 8 lines
    // and the span list had 16, so render_ask_wrapped() ellipsised at line 8
    // and `--allow-outside-workspace` was never on screen -- with Approve
    // enabled, because the body reported itself as fitting.
    //
    // One wrapper, one answer. Height, scroll extent and tooShort all come
    // from this count, so none of them can disagree with the glyphs.
    static int ask_input_lines(const api::PendingAsk& ask, float textW) {
        if (ask.kind != api::AskKind::Approval || ask.input.empty()) return 0;
        const auto& spans = ask_wrap_spans(ask_input_text(ask), textW);
        return spans.empty() ? 1 : static_cast<int>(spans.size());
    }

    static const std::vector<std::pair<std::size_t, std::size_t>>&
    ask_wrap_spans(const std::string& text, float textW) {
        using Spans = std::vector<std::pair<std::size_t, std::size_t>>;
        constexpr std::size_t kAskSpanEntries = 64;
        static hanabi::text::TextKeyCache<Spans> memo(kAskSpanEntries);
        if (const Spans* hit = memo.find(text, textW, ask_px())) {
            hanabi::prof::tick("cache.ask_spans_hit");
            return *hit;
        }
        hanabi::prof::tick("cache.ask_spans_miss");
        Spans out;
        hanabi::text::wrapped_line_spans(
            text, text_wrap_width(textW),
            [](const std::string& s) {
                return afterhours::ui::measure_text_line(
                           s, afterhours::ui::UIComponent::DEFAULT_FONT,
                           ask_px())
                    .x;
            },
            out);
        const Spans& kept = memo.put(text, textW, ask_px(), std::move(out));
        hanabi::prof::gauge("cache.ask_spans_entries", memo.size());
        return kept;
    }

    static int ask_wrap_lines(const std::string& text, float textW) {
        if (text.empty()) return 1;
        const auto& spans = ask_wrap_spans(text, textW);
        return spans.empty() ? 1 : static_cast<int>(spans.size());
    }

    static int ask_note_lines(const std::string& note, float textW) {
        if (note.empty()) return 1;
        const auto& spans = ask_wrap_spans(note, textW);
        return hanabi::ask::note_lines(
            spans.empty() ? 1 : static_cast<int>(spans.size()),
            note.find("file question will be left unanswered") !=
                std::string::npos);
    }

    static std::string_view ask_wrapped_line(
        const std::string& text,
        const std::vector<std::pair<std::size_t, std::size_t>>& spans,
        std::size_t index) {
        if (index >= spans.size()) return {};
        return std::string_view(text).substr(
            spans[index].first, spans[index].second - spans[index].first);
    }

    static const std::vector<hanabi::ask::QuestionMetrics>& ask_metrics(
        const api::PendingAsk& ask, float textW) {
        static std::string memoId;
        static float memoW = -1.0f;
        static unsigned memoEpoch = 0;
        static float memoPx = -1.0f;
        static std::vector<hanabi::ask::QuestionMetrics> memo;
        const unsigned epoch = hanabi::text::font_epoch();
        const std::string key = hanabi::ask::metrics_key(ask);
        if (memoW == textW && memoEpoch == epoch && memoPx == ask_px() && memoId == key) {
            hanabi::prof::tick("cache.ask_metrics_hit");
            return memo;
        }
        hanabi::prof::tick("cache.ask_metrics_miss");
        memoId = key;
        memoW = textW;
        memoEpoch = epoch;
        memoPx = ask_px();
        memo = build_ask_metrics(ask, textW);
        return memo;
    }

    static std::vector<hanabi::ask::QuestionMetrics> build_ask_metrics(
        const api::PendingAsk& ask, float textW) {
        std::vector<hanabi::ask::QuestionMetrics> out;
        if (ask.kind == api::AskKind::Approval) return out;
        out.reserve(ask.questions.size());
        for (const api::AskQuestion& q : ask.questions) {
            hanabi::ask::QuestionMetrics m;
            m.arity_stacked = ask_arity_w(textW) <= 0.0f;
            m.prompt_lines = hanabi::ask::clamp_prompt_lines(
                ask_wrap_lines(q.prompt, textW - ask_arity_w(textW)));
            m.option_lines.reserve(q.options.size());
            for (const api::AskOption& o : q.options)
                m.option_lines.push_back(hanabi::ask::clamp_option_lines(
                    ask_wrap_lines(ask_option_text(o),
                                   ask_option_text_w(textW))));
            out.push_back(std::move(m));
        }
        return out;
    }

    static std::string ask_option_text(const api::AskOption& o) {
        return o.detail.empty() ? o.label : o.label + "  —  " + o.detail;
    }

    static bool ask_can_resolve(const AppComponent& app) {
        const Pane& pane = ask_pane(app);
        const api::Client* owner = app.client_for(pane.selectedId);
        return owner != nullptr && owner->supports_resolve_ask();
    }

    static bool ask_expired(const AppComponent& app,
                            const api::PendingAsk& ask) {
        const auto at = app.askState.seenAt.find(ask.id());
        if (at == app.askState.seenAt.end()) return false;
        return hanabi::ask::expired_at(
            ask.timeout_ms, at->second,
            static_cast<int64_t>(std::time(nullptr)), ask.deadline_unix_ms);
    }

    // The whole ask a page belongs to (or the ask itself when it is not one
    // page of the open form): the note speaks for the form, not the page.
    static const api::PendingAsk& whole_of(const AppComponent& app,
                                           const api::PendingAsk& ask) {
        const api::PendingAsk* full = open_ask_full(app);
        return full != nullptr && full->id() == ask.id() ? *full : ask;
    }

    static bool ask_note_shown(const AppComponent& app,
                               const api::PendingAsk& page) {
        const api::PendingAsk& ask = whole_of(app, page);
        if (!ask_can_resolve(app)) return true;
        if (ask_expired(app, ask)) return true;
        if (!app.askState.errorText.empty() &&
            app.askState.errorId == ask.id())
            return true;
        if (app.askState.busyId == ask.id()) return true;
        if (ask.has_file_question()) return true;
        const auto known = app.askState.answers.find(ask.id());
        const api::AskAnswer empty;
        return hanabi::ask::submit_blocked(
            ask, known == app.askState.answers.end() ? empty : known->second);
    }

    static bool ask_tight_row(const AppComponent& app,
                              const api::PendingAsk& ask) {
        const float actionW = ask_action_w(app);
        const auto fits = [actionW](const char* a, const char* b) {
            const float pad = 12.0f;
            return theme::text_px(a, theme::type::SM) + pad <= actionW &&
                   theme::text_px(b, theme::type::SM) + pad <= actionW;
        };
        return ask.kind == api::AskKind::Approval ? !fits("Approve", "Deny")
                                                  : !fits("Submit", "Decline");
    }

    static std::string ask_submit_label(const AppComponent& app,
                                        const api::PendingAsk& ask) {
        const bool tight = ask_tight_row(app, ask);
        if (ask.kind == api::AskKind::Approval)
            return tight ? "OK" : "Approve";
        return tight ? "Send" : "Submit";
    }

    static std::string ask_decline_label(const AppComponent& app,
                                         const api::PendingAsk& ask) {
        const bool tight = ask_tight_row(app, ask);
        if (ask.kind == api::AskKind::Approval) return tight ? "No" : "Deny";
        return tight ? "Skip" : "Decline";
    }

    static std::string ask_note_text(const AppComponent& app,
                                     const api::PendingAsk& page,
                                     bool tooShort) {
        const api::PendingAsk& ask = whole_of(app, page);
        const std::string askId = ask.id();
        if (app.askState.busyId == askId) return "Sending your answer…";
        if (!ask_can_resolve(app))
            return "This backend cannot answer an agent's question.";
        if (ask_expired(app, ask))
            return "This question timed out — the agent stopped waiting.";
        if (!app.askState.errorText.empty() && app.askState.errorId == askId)
            return app.askState.errorText + " — press " +
                   ask_retry_label(app.askState.errorAction,
                                   ask_submit_label(app, ask),
                                   ask_decline_label(app, ask)) +
                   " to try again.";
        if (tooShort)
            return hanabi::ask::with_file_caveat(
                ask, "Too short to show the questions — make the window taller.");
        const auto known = app.askState.answers.find(askId);
        const api::AskAnswer none;
        const api::AskAnswer& answer =
            known == app.askState.answers.end() ? none : known->second;
        if (hanabi::ask::submit_blocked(ask, answer))
            return hanabi::ask::with_file_caveat(
                ask, hanabi::ask::blocked_reason(ask));
        return hanabi::ask::with_file_caveat(ask, std::string());
    }

    static theme::Color ask_note_ink(const AppComponent& app,
                                     const api::PendingAsk& ask,
                                     bool tooShort) {
        if (app.askState.busyId == ask.id()) return theme::text_secondary();
        if (!ask_can_resolve(app)) return theme::text_secondary();
        if (ask_expired(app, ask)) return theme::status_blocked();
        if (!app.askState.errorText.empty() &&
            app.askState.errorId == ask.id())
            return theme::status_blocked();
        if (tooShort) return theme::status_blocked();
        return theme::text_secondary();
    }

    static int ask_note_lines_for(const AppComponent& app,
                                  const api::PendingAsk& ask, bool tooShort) {
        if (!ask_note_shown(app, ask)) return 1;
        return ask_note_lines(ask_note_text(app, ask, tooShort),
                              ask_text_w(app));
    }

    static float ask_height_budget(const AppComponent& app) {
        const AskPane& scoped = ask_pane_cursor();
        const float contentH = scoped.contentH > 0.0f ? scoped.contentH
                               : app.lastPaneContentH > 0.0f
                                   ? app.lastPaneContentH
                                   : hanabi::viewport::height();
        const float chrome = scoped.chromeH > 0.0f ? scoped.chromeH
                             : app.lastComposerChromeH > 0.0f
                                 ? app.lastComposerChromeH
                                 : kComposerBaseH;
        float budget = contentH - chrome - kAskMinTranscriptH - 8.0f;
        const float withoutTranscript = contentH - chrome - 8.0f;
        if (budget < hanabi::ask::kMinBodyH)
            budget = withoutTranscript < hanabi::ask::kMinBodyH
                         ? withoutTranscript
                         : hanabi::ask::kMinBodyH;
        const api::PendingAsk* ask = open_ask(app);
        const float floor =
            ask == nullptr
                ? 0.0f
                : hanabi::ask::irreducible_h(
                      *ask, ask_note_lines_for(app, *ask, false), ask_scale());
        if (budget < floor) budget = floor;
        return budget < 0.0f ? 0.0f : budget;
    }

    static float ask_body_text_w(const AppComponent& app,
                                 const api::PendingAsk& ask) {
        static std::string memoId;
        static float memoTextW = -1.0f;
        static float memoBudget = -1.0f;
        static unsigned memoEpoch = 0;
        static float memoPx = -1.0f;
        static float memo = 0.0f;
        const float textW = ask_text_w(app);
        const unsigned epoch = hanabi::text::font_epoch();
        const float chrome = hanabi::ask::chrome_h(
            ask, ask_message_lines(ask, textW), ask_note_shown(app, ask),
            ask_note_lines_for(app, ask, false), ask_scale());
        const float budget = ask_height_budget(app) - chrome;
        if (memoTextW == textW && memoBudget == budget &&
            memoEpoch == epoch && memoPx == ask_px() && memoId == ask.id())
            return memo;
        const float narrow = textW - kAskScrollbarW;
        const float natural = ask_body_natural(
            app, ask, ask_input_lines(ask, narrow), ask_metrics(ask, narrow));
        memoId = ask.id();
        memoTextW = textW;
        memoBudget = budget;
        memoEpoch = epoch;
        memoPx = ask_px();
        memo = natural > budget ? narrow : textW;
        return memo;
    }

    struct AskLayout {
        int noteLines = 1;
        int messageLines = 0;
        float chromeH = 0.0f;
        float bodyNaturalH = 0.0f;
        float bodyH = 0.0f;
        bool tooShort = false;
    };

    static AskLayout ask_layout(const AppComponent& app,
                                const api::PendingAsk& ask) {
        const float textW = ask_text_w(app);
        const float bodyTextW = ask_body_text_w(app, ask);
        const bool showNote = ask_note_shown(app, ask);
        const float budget = ask_height_budget(app);
        const int wantedMessageLines = ask_message_lines(ask, textW);
        AskLayout out;
        out.bodyNaturalH = ask_body_natural(
            app, ask, ask_input_lines(ask, bodyTextW), ask_metrics(ask, bodyTextW));
        for (int pass = 0; pass < 3; ++pass) {
            out.noteLines = ask_note_lines_for(app, ask, out.tooShort);
            out.messageLines = hanabi::ask::message_lines_for(
                ask, wantedMessageLines, showNote, out.noteLines, budget,
                ask_scale());
            out.chromeH = hanabi::ask::chrome_h(ask, out.messageLines, showNote,
                                                out.noteLines, ask_scale());
            out.bodyH = hanabi::ask::body_view_h(out.bodyNaturalH,
                                                 budget - out.chromeH, ask_scale());
            const bool next = hanabi::ask::body_too_short(
                out.bodyH, out.bodyNaturalH, ask_scale());
            if (next == out.tooShort || pass == 2) break;
            out.tooShort = next;
        }
        return out;
    }

    // The card's height is the layout's: chrome plus the body's view, the
    // same two numbers render_ask_card draws with (hanabi::ask::card_h is the
    // same arithmetic over the whole ask, which a paged form no longer draws).
    static float ask_card_h(const AppComponent& app) {
        const api::PendingAsk* ask = open_ask(app);
        if (ask == nullptr) return 0.0f;
        const AskLayout layout = ask_layout(app, *ask);
        return layout.chromeH + layout.bodyH + 8.0f;
    }

    static void draw_ask_glyph(RectangleType r, api::AskControl control,
                               bool on) {
        const float cx = r.x + 12.0f;
        const float cy = r.y + r.height * 0.5f;
        const theme::Color ink = on ? theme::accent() : theme::text_secondary();
        if (control == api::AskControl::Multi) {
            afterhours::draw_rectangle_outline(
                RectangleType{cx - 5.5f, cy - 5.5f, 11.0f, 11.0f}, ink);
            if (on) {
                afterhours::draw_line_ex(afterhours::vec2{cx - 3.0f, cy},
                                         afterhours::vec2{cx - 1.0f, cy + 2.5f},
                                         1.6f, ink);
                afterhours::draw_line_ex(afterhours::vec2{cx - 1.0f, cy + 2.5f},
                                         afterhours::vec2{cx + 3.5f, cy - 3.0f},
                                         1.6f, ink);
            }
            return;
        }
        afterhours::draw_ring_segment(cx, cy, 4.6f, 5.6f, 0.0f, 360.0f, 24, ink);
        if (on) afterhours::draw_ring_segment(cx, cy, 0.0f, 2.8f, 0.0f, 360.0f,
                                              20, ink);
    }

    void submit_ask(AppComponent& app, const api::PendingAsk& ask,
                    api::AskAction action) {
        if (ask_expired(app, ask)) return;
        if (!app.askState.busyId.empty()) return;
        if (!ask_pane(app).openSession) return;
        if (!ask_can_resolve(app)) return;
        if (action == api::AskAction::Accept &&
            hanabi::ask::submit_blocked(ask,
                                        app.askState.answer_for(ask.id())))
            return;
        // An approval the reader cannot SEE is not one they can give. The
        // measured condition for that is the layout's own tooShort -- the
        // body view is smaller than one option row, so the card is drawing
        // "Too short to show the questions" where the command should be.
        //
        // This used to ask input_unreadable(), which compared the widest
        // wrapped span against the column it was wrapped to. Spans wrapped to
        // a column always fit inside it, so the answer was false on every
        // input this app can build, and Approve stayed live behind it.
        if (action == api::AskAction::Accept && ask_layout(app, ask).tooShort)
            return;
        app.requestAskSessionId = ask_pane(app).openSession->summary.id;
        app.requestAsk = ask;
        app.requestAskAction = action;
    }

    static void scroll_ask_cursor_into_view(Entity& body,
                                            const std::string& rowName) {
        if (!body.has<afterhours::ui::HasScrollView>()) return;
        auto& sv = body.get<afterhours::ui::HasScrollView>();
        const auto& bodyBox = body.get<afterhours::ui::UIComponent>();
        std::vector<afterhours::EntityID> pending(bodyBox.children.begin(),
                                                  bodyBox.children.end());
        while (!pending.empty()) {
            const auto childId = pending.back();
            pending.pop_back();
            auto opt = afterhours::ui::UICollectionHolder::getEntityForID(childId);
            if (!opt.valid() || !opt->has<afterhours::ui::UIComponent>())
                continue;
            const auto& box = opt->get<afterhours::ui::UIComponent>();
            if (!opt->has<afterhours::ui::UIComponentDebug>() ||
                opt->get<afterhours::ui::UIComponentDebug>().name_value !=
                    rowName) {
                pending.insert(pending.end(), box.children.begin(),
                               box.children.end());
                continue;
            }
            const auto row = box.rect();
            const auto view = bodyBox.rect();
            const float top = row.y - view.y + sv.scroll_offset.y;
            const float bottom = top + row.height;
            if (top < sv.scroll_target.y)
                sv.scroll_target.y = top;
            else if (bottom > sv.scroll_target.y + view.height)
                sv.scroll_target.y = bottom - view.height;
            return;
        }
    }

    afterhours::EntityID ask_row_id(const std::string& question,
                                    const std::string& option) const {
        for (const AskRowId& row : askRowIds_)
            if (*row.question == question && *row.option == option)
                return row.id;
        return 0;
    }

    void drive_ask_keyboard(UIContext<InputAction>& ctx, AppComponent& app,
                            const api::PendingAsk& ask, Entity* body,
                            bool widgetOwnsEnter, bool keysLive);

    void render_ask_wrapped(UIContext<InputAction>& ctx, Entity& parent,
                            int keyBase, const std::string& text, int lines,
                            float textW, float lineH, theme::Color ink,
                            const std::string& name,
                            bool selectable = false, float gap = 0.0f) {
        if (lines <= 0) return;
        const auto& spans = ask_wrap_spans(text, textW);
        for (int li = 0; li < lines; ++li) {
            const bool last = li == lines - 1;
            const bool cut = last && spans.size() > static_cast<size_t>(lines);
            const std::string_view whole =
                ask_wrapped_line(text, spans, static_cast<size_t>(li));
            std::string cutLine;
            if (cut) cutLine = hanabi::ask::with_ellipsis(std::string(whole));
            const std::string_view line = cut ? cutLine : whole;
            auto rowCfg = hanabi::ui::built_config(ComponentConfig(line)
                    .with_size(ComponentSize{percent(1.0f), pixels(lineH)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(ask_px())
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(cut ? TextOverflow::Ellipsis
                                            : TextOverflow::Clip)
                    .with_debug_name(name + "_" + std::to_string(li)));
            // Line spacing over 100% opens the room BETWEEN lines only.
            if (li > 0 && gap > 0.0f)
                rowCfg.with_margin(Margin{.top = pixels(gap)});
            auto row = div(ctx, mk(parent, keyBase + li), rowCfg);
            if (selectable)
                selectable_text(ctx, row.ent(), line, ask_px());
        }
    }

    void render_ask_card(UIContext<InputAction>& ctx,
                         afterhours::ui::imm::ElementResult& bar,
                         AppComponent& app, float gutter);

    // Staged files stay attached to one pane. The capability line below tells
    // the truth for adapters that can still send only the text.
    void render_attachments(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float gutter,
                            const api::OutgoingTarget& target,
                            const std::string& debugName, float paneW);
    static const char* goal_phase_label(api::GoalPhase phase) {
        switch (phase) {
            case api::GoalPhase::Active: return "ACTIVE";
            case api::GoalPhase::Paused: return "PAUSED";
            case api::GoalPhase::Blocked: return "BLOCKED";
            case api::GoalPhase::Completed: return "COMPLETED";
            case api::GoalPhase::Cleared: return "CLEARED";
            case api::GoalPhase::Unknown: return "UPDATED";
        }
        return "UPDATED";
    }

    static const char* plan_status_label(api::SessionPlanStep::Status status) {
        switch (status) {
            case api::SessionPlanStep::Status::Completed: return "complete";
            case api::SessionPlanStep::Status::InProgress: return "in progress";
            case api::SessionPlanStep::Status::Pending: return "pending";
            case api::SessionPlanStep::Status::Cancelled: return "cancelled";
            case api::SessionPlanStep::Status::Unknown: return "unknown";
        }
        return "unknown";
    }

    static theme::Color plan_status_color(api::SessionPlanStep::Status status) {
        switch (status) {
            case api::SessionPlanStep::Status::Completed:
                return theme::status_review();
            case api::SessionPlanStep::Status::InProgress:
                return theme::accent();
            case api::SessionPlanStep::Status::Pending:
                return theme::text_secondary();
            case api::SessionPlanStep::Status::Cancelled:
            case api::SessionPlanStep::Status::Unknown:
                return theme::text_faint();
        }
        return theme::text_faint();
    }

    static void draw_plan_status(RectangleType r,
                                 api::SessionPlanStep::Status status) {
        const float cx = r.x + 13.0f;
        const float cy = r.y + r.height * 0.5f;
        const theme::Color color = plan_status_color(status);
        switch (status) {
            case api::SessionPlanStep::Status::Completed:
                afterhours::draw_line_ex(afterhours::vec2{cx - 4.0f, cy},
                                         afterhours::vec2{cx - 1.0f, cy + 3.0f},
                                         1.6f, color);
                afterhours::draw_line_ex(afterhours::vec2{cx - 1.0f, cy + 3.0f},
                                         afterhours::vec2{cx + 5.0f, cy - 4.0f},
                                         1.6f, color);
                break;
            case api::SessionPlanStep::Status::InProgress:
                afterhours::draw_triangle(
                    afterhours::vec2{cx - 3.0f, cy - 5.0f},
                    afterhours::vec2{cx - 3.0f, cy + 5.0f},
                    afterhours::vec2{cx + 5.0f, cy}, color);
                break;
            case api::SessionPlanStep::Status::Pending:
                afterhours::draw_ring_segment(cx, cy, 3.0f, 4.0f, 0.0f,
                                              360.0f, 20, color);
                break;
            case api::SessionPlanStep::Status::Cancelled:
                afterhours::draw_line_ex(afterhours::vec2{cx - 4.0f, cy - 4.0f},
                                         afterhours::vec2{cx + 4.0f, cy + 4.0f},
                                         1.4f, color);
                afterhours::draw_line_ex(afterhours::vec2{cx + 4.0f, cy - 4.0f},
                                         afterhours::vec2{cx - 4.0f, cy + 4.0f},
                                         1.4f, color);
                break;
            case api::SessionPlanStep::Status::Unknown:
                afterhours::draw_ring_segment(cx, cy, 0.0f, 2.0f, 0.0f,
                                              360.0f, 16, color);
                break;
        }
    }

    // The context meter's popover, the reference's ContextPopover in the two
    // states Appearance's "Full context detail" gives it. Header "Context"
    // and the fill line (how full the window is, and whether the count is
    // stale). OFF: a "Details" disclosure row, closed for each showing;
    // opened, it draws the ledger. ON: the ledger is drawn outright. The
    // ledger is what the attach reported (hello.state.tokens, spec 081),
    // each row only when its number was reported: Conversation (lifetime in
    // / out), the cache split, the last call, the last compaction, the
    // sub-agent rollup, and the reference's closing sentence. No "Compact
    // now": hanabi's client has no compaction verb, so the button would be
    // a fake control -- it stays open (api-parity.md).
    // "Compact now" (the reference's compactButton + compactStatusLine).
    // The state is the FOLDS': queued = the attach's pending slot or the
    // stream's compact_requested; running = the compacting signal; offline =
    // no live subscription; the gesture's own receipt (sent / refused /
    // unconfirmed) shows beneath while no fold has answered it. The button
    // is enabled only when available; a backend without the verb keeps the
    // button, disabled, and says why -- nothing is sent.
    enum class CompactState { Available, Sending, Queued, Running, Offline, Unsupported, ReadOnly };
    static CompactState compact_state(const AppComponent& app, const Pane& pane) {
        if (!app.client_for(pane.selectedId) ||
            !app.client_for(pane.selectedId)->supports_compact())
            return CompactState::Unsupported;
        // The reference's first test: a viewer without write access sees no
        // button at all ("Only this session's owner can compact it.").
        // Unknown access is NOT read-only -- the server enforces the write.
        if (pane.openSession && api::access_is_read_only(pane.openSession->access))
            return CompactState::ReadOnly;
        const bool streamingThis = app.transfer && app.streamPendingSession == pane.selectedId;
        if (streamingThis && app.transfer->compacting.load()) return CompactState::Running;
        if (pane.openSession && pane.openSession->pending_compaction) return CompactState::Queued;
        if (streamingThis && app.transfer->compactQueued.load()) return CompactState::Queued;
        if (app.compactionInFlight && app.compactionInFlight->sessionId == pane.selectedId)
            return CompactState::Sending;  // in flight: not pressable twice, and not queued
        // The reference's `.offline` is "the session's connection is not
        // live". hanabi holds no standing socket per session -- every verb
        // opens its own attach (rename, options, compact alike) -- so the
        // fact it CAN know is whether the last attach to this session was
        // refused (an attach refusal on record); `liveSubs` is the http
        // backend's SSE fan-in, absent on the journal transport and the mock alike,
        // and read as "offline" it disabled the button everywhere (measured
        // in the debug slot: "Not connected" on the mock).
        if (app.attachRefusals.count(pane.selectedId) != 0) return CompactState::Offline;
        return CompactState::Available;
    }

    void render_context_popover(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, Entity& anchorEnt, const Pane& ownPane,
                                const api::ContextUsage& usage, int64_t tok,
                                int64_t budget, bool counted);

    // The files this session changed, re-folded only when an edit/write row
    // changed: the signature walks the rows (no allocation) and the parse runs
    // when it moves.
    const std::vector<api::changes::File>& changes_for(const api::Session& session,
                                                       std::uint64_t revision) {
        ChangesMemo* memo = nullptr;
        for (ChangesMemo& m : changesMemos_)
            if (m.sessionId == session.summary.id) memo = &m;
        // A scroll doesn't move the transcript, so it doesn't owe even
        // the signature walk -- that walk touched every message, up to
        // three times a pane a frame, to prove the fold still stood.
        if (memo != nullptr && memo->derived && memo->revision == revision &&
            memo->messages == session.messages.size())
            return memo->files;
        // Only the rows the fold reads: counting every message meant a
        // live prose row landing re-parsed and re-diffed every edit in the
        // thread, in the frame that showed it.
        std::size_t sig = 0;
        for (std::size_t i = 0; i < session.messages.size(); ++i) {
            const api::Message& m = session.messages[i];
            if (m.tool_input.empty()) continue;
            sig = sig * 1000003u + i * 31u + m.tool_input.size() * 7u +
                  m.tool_status.size();
        }
        if (memo == nullptr) {
            if (changesMemos_.size() >= 8) changesMemos_.erase(changesMemos_.begin());
            changesMemos_.push_back(ChangesMemo{session.summary.id});
            memo = &changesMemos_.back();
            memo->signature = sig + 1;  // fold below, whatever sig is
        }
        memo->revision = revision;
        memo->messages = session.messages.size();
        memo->derived = true;
        if (memo->signature != sig) {
            hanabi::prof::Scope _p("composer.changes_fold");
            hanabi::prof::tick("composer.changes_folds");
            std::vector<api::changes::Call> calls;
            for (const api::Message& m : session.messages) {
                if (m.tool_input.empty()) continue;
                calls.push_back({m.subtitle, m.tool_input, m.tool_status == "completed",
                                 m.tool_node});
            }
            memo->files = api::changes::fold(calls);
            memo->signature = sig;
        }
        return memo->files;
    }

    int64_t newest_seq_for(const api::Session& session, std::uint64_t revision) {
        for (ReadSeqMemo& m : readSeqMemos_)
            if (m.sessionId == session.summary.id && m.revision == revision &&
                m.messages == session.messages.size())
                return m.seq;
        const int64_t seq = hanabi::read_cursor::newest_seq(session.messages);
        for (ReadSeqMemo& m : readSeqMemos_)
            if (m.sessionId == session.summary.id) {
                m = {session.summary.id, revision, session.messages.size(), seq};
                return seq;
            }
        if (readSeqMemos_.size() >= 8) readSeqMemos_.erase(readSeqMemos_.begin());
        readSeqMemos_.push_back(
            {session.summary.id, revision, session.messages.size(), seq});
        return seq;
    }

    const StripFacts& strip_facts(const api::Session& session, std::uint64_t revision) {
        for (StripFacts& f : stripFacts_)
            if (f.sessionId == session.summary.id && f.revision == revision &&
                f.messages == session.messages.size())
                return f;
        if (stripFacts_.size() >= 8) stripFacts_.erase(stripFacts_.begin());
        StripFacts f;
        f.sessionId = session.summary.id;
        f.revision = revision;
        f.messages = session.messages.size();
        f.skills = ecs::model::distinct_skills_loaded(session);
        f.tokens = estimated_tokens(session);
        stripFacts_.push_back(std::move(f));
        return stripFacts_.back();
    }

    // The files-changed panel: the list (name, folder, +adds -dels), and one
    // file's edits as diffs with context -- or its whole text, when the last
    // write and every later edit place exactly.
    void render_changes_popover(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, Entity& anchorEnt,
                                const std::vector<api::changes::File>& files);

    void render_drafts_menu(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
                            float absX, float absY, float inputW, float gutter);

    void render_plan_popover(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, Entity& anchorEnt,
                             const api::Session& session);

    // The tool-fold picker: three modes, per session, written straight to
    // settings. Picking one clears the per-row overrides, because a reader who
    // asks for "Expand all" means all of them and not "all except the four I
    // closed before I found this menu".
    void render_fold_popover(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, Entity& anchorEnt,
                             hanabi::fold::Mode current);


    void render_folder_popover(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app, Entity& anchorEnt);

    void render_options_popover(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, Entity& anchorEnt);

    void render_node_popover(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, Entity& anchorEnt,
                             const api::Session* session);

    // The strip's rungs and chip labels: src/ecs/composer_strip.h (pure, so
    // tests/unit/test_composer_strip.cpp can hold them to the reference's rules).
    using StripFit = ecs::model::StripFit;
    static std::string sub_agents_chip_label(int total, int running, const StripFit& fit) {
        return ecs::model::sub_agents_chip_label(total, running, fit);
    }
    static std::string nodes_chip_label(std::size_t n, const StripFit& fit) {
        return ecs::model::nodes_chip_label(n, fit);
    }
    static std::string skills_chip_label(std::size_t distinct, const StripFit& fit) {
        return ecs::model::skills_chip_label(distinct, fit);
    }
    static std::size_t distinct_skills_loaded(const api::Session& s) {
        return ecs::model::distinct_skills_loaded(s);
    }

    // One strip chip, the reference's StripChipFace: a glyph and a label, no outline
    // ("an outlined capsule made the two counting chips the loudest things in
    // a row"). The label's ink is the chip's tint; the glyph shares it.
    static float strip_chip_w(const std::string& label,
                              afterhours::colors::FontWeight weight =
                                  afterhours::colors::FontWeight::Regular) {
        // Glyph-only is the 24 hit floor; words take the glyph, its gap,
        // and the chip's own padding. Counts measure in the code face and
        // their words in chrome, which is how the chip draws them.
        return label.empty()
                   ? 24.0f
                   : 20.0f + numeric_text::width(label, theme::type::STRIP_LABEL_PT,
                                                 false, weight) +
                         4.0f;
    }
    static void strip_chip_label(UIContext<InputAction>& ctx, Entity& chip,
                                 const std::string& label, theme::Color tint,
                                 afterhours::colors::FontWeight weight =
                                     afterhours::colors::FontWeight::Regular) {
        if (label.empty()) return;
        hanabi::a11y::set_name(chip, label);
        auto row = div(ctx, mk(chip, 91),
                       ComponentConfig{}
                           .with_size(ComponentSize{
                               pixels(std::ceil(numeric_text::width(
                                   label, theme::type::STRIP_LABEL_PT, false, weight))),
                               pixels(24)})
                           .with_margin(Margin{.left = pixels(kStripChipTextX)})
                           .with_flex_direction(FlexDirection::Row)
                           .with_flex_wrap(FlexWrap::NoWrap)
                           .with_align_items(AlignItems::Center)
                           .with_transparent_bg()
                           .with_roundness(0.0f)
                           .with_debug_name("strip_chip_label"));
        numeric_text::render(ctx, row.ent(), label, 24.0f, tint,
                             theme::type::STRIP_LABEL_PT, false, weight);
    }
    static ComponentConfig strip_chip_cfg(
        const std::string& label, const char* icon, theme::Color tint,
        const std::string& debugName,
        afterhours::colors::FontWeight weight =
            afterhours::colors::FontWeight::Regular) {
        constexpr float kIcon = 12.0f;
        constexpr float kPad = 4.0f;
        std::string iconName = icon;
        const bool glyphOnly = label.empty();
        return hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{pixels(strip_chip_w(label, weight)), pixels(24)})
            // The label is a child row, so a button's default padding would
            // push its 24pt line below the chip instead of centring it.
            .with_padding(Padding{})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_margin(Margin{.right = pixels(10)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
            .with_custom_text_color(tint)
            .with_font_size(theme::type::STRIP_LABEL)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_alignment(TextAlignment::Left)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(6.0f)
            .with_on_draw_fg([iconName, tint, glyphOnly](RectangleType rr) {
                hanabi::icons::draw_at(
                    iconName,
                    glyphOnly ? rr.x + rr.width * 0.5f : rr.x + kPad + kIcon * 0.5f,
                    rr.y + rr.height * 0.5f, kIcon, tint);
            })
            .with_debug_name(debugName));
    }
    static constexpr float kStripChipTextX = 4.0f + 12.0f + 4.0f;
    // New Chat's chips are real 26pt pills, unlike the dock's bare strip
    // faces. Icon-only keeps the same 26pt side as Send.
    static float launch_chip_w(const std::string& label, bool effortBars = false) {
        return label.empty() ? 26.0f
                             : 34.0f + numeric_text::width(label, theme::type::CHROME_BODY_PT, false,
                                                        theme::type::EMPHASIS) +
                                   (effortBars ? 38.0f : 18.0f);
    }
    static ComponentConfig launch_chip_cfg(const std::string& label, const char* icon,
                                           theme::Color tint,
                                           const std::string& debugName,
                                           int effortFilled = 0, int effortTotal = 0);


    // Opening a queued message for editing takes it off the server queue
    // first. That's the whole lifecycle: a run finishing mid-edit can't
    // send words somebody is still rewriting, Return puts the edit back,
    // and Escape puts the original back.
    static bool open_queued_edit(AppComponent& app, int paneIndex,
                                 const hanabi::composer_queue::Row& row,
                                 const std::string& stashed) {
        const auto target = app.composer_target_for(paneIndex);
        if (target.session_id.empty() || row.input == 0 || !row.full_text) return false;
        if (app.heldEdits.count(target.session_id) != 0) return false;
        api::HeldQueuedEdit held;
        held.session_id = target.session_id;
        held.input = row.input;
        held.original = row.text;
        held.apply = row.apply;
        held.stashed_draft = stashed;
        app.heldEdits[target.session_id] = held;
        api::disk_cache::save_held_edit(held);
        AppComponent::QueueJob job;
        job.kind = AppComponent::QueueJob::Kind::Op;
        job.sessionId = target.session_id;
        job.pane = paneIndex;
        job.op = api::QueueOpKind::Remove;
        job.input = row.input;
        job.opensEdit = true;
        app.queueJobs.push_back(std::move(job));
        auto& state = staged_state(target);
        state.editingQueued = row.input;
        state.stashedDraft = stashed;
        state.replyDraft = row.text;
        return true;
    }

    void render_queue(UIContext<InputAction>& ctx, Entity& parent,
                      AppComponent& app, int paneIndex, float paneW);

    void render_composer(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app, int paneIndex, float paneW,
                         float composerH, bool kickoff = false,
                         float absX = -1.0f, float absY = -1.0f);

    // A rough size for the open conversation, in tokens, for a backend that
    // reports no count of its own. Counts the characters the thread actually
    // carries — message bodies plus captured tool output — and divides by four,
    // the usual English rule of thumb. Deliberately approximate and labelled
    // "~": an exact count needs the tokenizer the model uses, which is the
    // backend's to know, and a wrong precise number is worse than an honest
    // estimate.
    static int64_t estimated_tokens(const api::Session& s) {
        size_t chars = 0;
        for (const auto& m : s.messages) {
            chars += m.text.size();
            chars += m.tool_result.size();
        }
        return static_cast<int64_t>(chars / 4);
    }

    static const char* role_label(api::Role r) {
        switch (r) {
            case api::Role::User: return "You";
            case api::Role::Assistant: return "Assistant";
            case api::Role::System: return "System";
            case api::Role::Tool: return "Tool";
        }
        return "";
    }
    static theme::Color role_color(api::Role r) {
        switch (r) {
            case api::Role::User: return theme::role_user();
            case api::Role::Assistant: return theme::role_assistant();
            case api::Role::System: return theme::role_system();
            case api::Role::Tool: return theme::role_tool();
        }
        return theme::text_secondary();
    }
    // The user's avatar: a filled circle with their initial. Drawn, not a
    // rounded box — see the note at the call site.
    static void draw_user_avatar(RectangleType rc, const std::string& name = {},
                                 float factor = 1.0f) {
        const float cx = rc.x + rc.width * 0.5f;
        const float cy = rc.y + rc.height * 0.5f;
        const std::string letters = hanabi::transcript::initials(name, rc.width);
        const theme::Color fill = letters.empty()
            ? theme::color::to_color(theme::color::deepened(theme::roles().stripe,4.5))
            : theme::color::to_color(hanabi::transcript::avatar_fill(name));
        afterhours::draw_circle_v({cx, cy}, rc.width * 0.5f, fill);
        if (letters.empty()) {
            // No name, no invented initial: a person glyph.
            afterhours::draw_circle_v({cx, cy - 3.0f}, 2.6f, theme::Color{255,255,255,255});
            afterhours::draw_circle_v({cx, cy + 6.0f}, 4.0f, theme::Color{255,255,255,255});
            return;
        }
        // Points, like every other size here. Drawing the raw 11 made
        // the letter a quarter smaller than the disc was priced for.
        // Captured at build time, because this runs in a draw callback
        // after the column's scope closed: the disc scaled with the zoom
        // and its letters didn't.
        const float fp = theme::type::chrome_points(
                             hanabi::transcript::initials_size(letters, rc.width)) *
                         factor;
        afterhours::draw_text(letters.c_str(), cx - theme::text_px(letters, fp) * 0.5f,
                              cy - fp * 0.6f, fp, theme::Color{255,255,255,255});
    }

    static theme::Color bubble_bg(api::Role r) {
        switch (r) {
            case api::Role::User: return theme::bubble_user_bg();
            case api::Role::Assistant: return theme::bubble_assistant_bg();
            // Tool activity reads as a distinct, subtler surface than the
            // conversational bubbles: a faint accent-over-panel tint (mirrors
            // the mock's monospace-ish "Tool · shell … · lint clean" block).
            // theme::over pre-blends the low-alpha tint over the pane surface
            // into an opaque color (afterhours gap #13 workaround).
            case api::Role::Tool:
                return theme::over(theme::accent_soft(), theme::panel_bg());
            default: return theme::bubble_other_bg();
        }
    }

    // Text-metrics model for height/line estimation. Calibrated against the
    // real rendered font (FontSize::Medium ~13-14px): the proportional UI face
    // averages ~6.2px/glyph and wraps at ~15px line pitch. The old 8px/18px
    // model massively OVER-estimated — a body box came out ~2x its text, so the
    // wrapped text rendered bottom-aligned inside a tall empty box (a big gap
    // above every assistant turn). Keeping all three helpers on one model so
    // box height, line count, and truncation stay consistent.
    // Line counting used to divide by a fudged average glyph width, calibrated
    // to over-estimate so a box never clipped. Two things were wrong with it:
    // it guessed where afterhours would break a line, and the constant was
    // tuned for ONE font while hanabi lets the reader pick another.
    //
    // afterhours exposes its own wrapper now (ui::wrap_text), so the count is
    // measured with the same function and the same font the renderer draws
    // with -- they agree by construction rather than by calibration.
    static constexpr float kLinePitchPt = 16.0f;  // px per wrapped line
    // The pitch of ONE line at the current zoom: Line spacing never makes a
    // line taller. Over 100% the extra room goes between the lines of a
    // message (line_gap / prose_h), so a one-line bubble keeps its 100%
    // height and the gaps above and below the text stay what they are at
    // 100% (the reference's D123456789 / D123456789).
    static float prose_inset_x() {
        return afterhours::ui::imm::ThemeDefaults::get().theme.text_inset.x;
    }
    static float line_pitch() {
        return std::round(kLinePitchPt * static_cast<float>(text_zoom() * side_pitch_factor()));
    }
    // The room between two lines of a message at the current Line spacing,
    // sized from the line it opens (MessageLineSpacing.points, D123456789).
    static float line_gap() {
        return hanabi::line_spacing::gap_px(line_pitch(), Settings::get().get_line_spacing());
    }
    // `lines` lines of message prose: each at line_pitch(), line_gap() between.
    static float prose_h(int lines) {
        return hanabi::line_spacing::block_px(lines, line_pitch(), Settings::get().get_line_spacing());
    }
    // Blank-line (paragraph / list-item gap) height. This is the vertical space
    // between paragraphs and numbered-list items in an assistant turn. Was
    // kLinePitch*0.5 (8px) which stacked into a loose, airy feed vs the web app's
    // tighter spacing (the owner: "the whitespace is still way too high"). 5px reads
    // as a clear paragraph break without the big gap. ONE constant so the
    // measure + render paths can never drift.
    static constexpr float kBlankPitch = theme::type_scale::transcript::kParagraphSpacing;
    // The width afterhours actually wraps within: the label rect less the
    // horizontal inset the renderer applies. (Not wrap_width() above -- that
    // one is the pane's width, a different question.)
    static float text_wrap_width(float widthPx) {
        const float w = widthPx - 2.0f * afterhours::ui::kTextInset;
        return w < 24.0f ? 24.0f : w;
    }

    // Real wrapped lines for `text` at `widthPx`, via afterhours' own wrapper.
    // `fontPx` is a parameter because a run set larger than the body — a
    // markdown heading — breaks at a different word than the same string at
    // body size, and measuring it at BODY would under-count its lines.
    static std::vector<std::string> wrapped_lines(
        const std::string& text, float widthPx,
        float fontPx = theme::type::BODY) {
        hanabi::prof::Scope _p("text.wrap_text");
        hanabi::prof::tick("text.wrap_bytes", text.size());
        if (text.find(afterhours::ui::kInlineObjectText) ==
            std::string::npos)
            return afterhours::ui::wrap_text(text, text_wrap_width(widthPx),
                                             measure_face(), fontPx);
        // The vendor's plain wrapper prices a globe's placeholder as a
        // missing glyph. Hanabi's own spans wrapper is checked line for
        // line against it, so it can take the priced measure instead.
        std::vector<std::pair<std::size_t, std::size_t>> spans;
        hanabi::text::wrapped_line_spans(
            text, text_wrap_width(widthPx),
            [fontPx, face = measure_face()](const std::string& s) {
                return hanabi::md::advance_with_globes(
                    s, fontPx, [&](std::string_view v) {
                        return afterhours::ui::measure_text_line(
                                   std::string(v), face, fontPx)
                            .x;
                    });
            },
            spans);
        std::vector<std::string> lines;
        for (const auto& [a, b] : spans) lines.push_back(text.substr(a, b - a));
        if (lines.empty()) lines.push_back(text);
        return lines;
    }

    // Estimated WRAPPED line count of `text` at `widthPx`. Used to decide
    // whether a body is long enough to fold.
    static int count_lines(std::string_view text, float widthPx,
                           float fontPx = theme::type::BODY);

    // The wrapped lines of a styled line, each run measured in its own
    // face. Count and draw ask this one function, because a paragraph
    // counted in prose and drawn with mono identifiers in it loses its
    // last line to a box that was a line short. Memoized on the text, the
    // width and everything about the runs that moves a break.
    static const std::vector<hanabi::run_text::Line>& styled_lines(
        const InlineParse& ip, std::span<const hanabi::run_text::Run> runs,
        float widthPx, float prosePx = theme::type::BODY) {
        constexpr std::size_t kEntries = 256;
        static hanabi::text::TextKeyCache<std::vector<hanabi::run_text::Line>>
            memo(kEntries);
        std::string key;
        key.reserve(ip.visible.size() + runs.size() * 40);
        key = ip.visible;
        // The run facts as bytes, not spelled: to_string on a float is
        // snprintf, and this key is built for every styled line on
        // screen every frame just to ask the memo whether it knows it.
        for (const auto& run : runs) {
            key += '\0';
            key += run.face;
            const std::uint32_t facts[] = {
                static_cast<std::uint32_t>(run.weight),
                std::bit_cast<std::uint32_t>(run.px),
                static_cast<std::uint32_t>(run.text.size()),
                run.object ? 1u : 0u};
            key.append(reinterpret_cast<const char*>(facts), sizeof(facts));
        }
        if (const auto* hit = memo.find(key, widthPx, prosePx)) return *hit;
        auto lines = hanabi::run_text::wrap(ip.visible, runs,
                                            text_wrap_width(widthPx), prosePx);
        if (lines.empty()) lines.push_back({});
        return memo.put(key, widthPx, prosePx, std::move(lines));
    }

    // Lines a styled line takes, bold measured as bold and code as code.
    // The plain counter would undercount a bold-lead bullet by the line its
    // lead costs, and the renderer drops a line that doesn't fit its box
    // rather than clipping it, so the last line would simply not be there.
    static int count_styled_lines(const InlineParse& ip, float widthPx,
                                  float prosePx = theme::type::BODY,
                                  float prosePt = theme::type::BODY_PT) {
        const bool styled =
            ip.needs_line_host() ||
            std::any_of(ip.spans.begin(), ip.spans.end(), [](const auto& sp) {
                return sp.object ||
                       sp.weight != afterhours::colors::FontWeight::Regular;
            });
        if (!styled) return count_lines(ip.visible, widthPx, prosePx);
        const int lines = static_cast<int>(
            styled_lines(ip, resolved_runs(ip, prosePx, prosePt), widthPx, prosePx)
                .size());
        if (hanabi::text::FitInterval* sink = fit_interval_sink()) {
            const float w = text_wrap_width(widthPx);
            sink->merge(hanabi::text::FitInterval{
                w, std::nextafter(w, std::numeric_limits<float>::infinity())});
        }
        return lines < 1 ? 1 : lines;
    }

    // Where count_lines reports the widths each answer holds at, while
    // measured() is building one message's render. Null when nobody is
    // collecting. Main-thread state, like every memo around it; the
    // ScopedFitSink below arms it and restores what it found.
    static hanabi::text::FitInterval*& fit_interval_sink() {
        static hanabi::text::FitInterval* sink = nullptr;
        return sink;
    }
    struct ScopedFitSink {
        hanabi::text::FitInterval* prev;
        explicit ScopedFitSink(hanabi::text::FitInterval* s)
            : prev(fit_interval_sink()) {
            fit_interval_sink() = s;
        }
        ~ScopedFitSink() { fit_interval_sink() = prev; }
        ScopedFitSink(const ScopedFitSink&) = delete;
        ScopedFitSink& operator=(const ScopedFitSink&) = delete;
    };

    // Return the first `maxLines` WRAPPED lines of `text` (approx: we cut on
    // newline boundaries and, within a long unbroken line, on perLine chars).
    // Used to render a folded preview of a very long message so a huge paste
    // doesn't build thousands of glyph quads (RAM) or dominate the pane.
    static std::string first_n_lines(const std::string& text, float widthPx,
                                     int maxLines) {
        std::string out;
        int used = 0;
        size_t start = 0;
        while (start <= text.size() && used < maxLines) {
            size_t nl = text.find('\n', start);
            size_t end = (nl == std::string::npos) ? text.size() : nl;
            std::string seg = text.substr(start, end - start);
            // Real wrapped extent of this segment, not a length/width guess.
            int segLines = seg.empty() ? 1 : count_lines(seg, widthPx);
            if (used + segLines > maxLines) {
                int allow = maxLines - used;
                // Keep the first `allow` measured lines of this segment rather
                // than guessing a character count for them.
                const std::vector<std::string> wl = wrapped_lines(seg, widthPx);
                if (static_cast<int>(wl.size()) > allow) {
                    std::string cut;
                    for (int i = 0; i < allow; ++i) {
                        if (i) cut += " ";
                        cut += wl[static_cast<size_t>(i)];
                    }
                    seg = cut;
                }
                out += seg;
                used = maxLines;
                break;
            }
            if (!out.empty()) out += "\n";
            out += seg;
            used += segLines;
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        return out;
    }

    // ---- Shared transcript layout constants (denser doc-feed) --------------
    // SINGLE source of truth for the vertical rhythm, used by BOTH the
    // height/measure pass (virtualization) and the render methods so a spacer
    // div's height always matches what its item would take. Tightened from the
    // old loose feed (~18-24px turn gaps → ~100px dead space) to a dense ~10px
    // rhythm matching the web app chat.
    static constexpr int kFoldLines = 40;
    // The air around a turn. The reference app's transcript spends 24pt between two
    // messages and says so twice: `bubbleBreathing = 9` padded above and below
    // every row, plus the `LazyVStack`'s `itemSpacing = 6` between them
    // (`TranscriptView`), and its own comment — "the air belongs to
    // the conversation, not to the stack: two messages sit 24pt apart while
    // the machinery between them stays tight". hanabi has no stack spacing, so
    // the 24 is carried by the two margins alone: 10 below a turn and 14 above
    // the next one (kTurnGapTop + the 8 an assistant turn adds; a user turn
    // adds 10 and so breathes 2px more, which is hanabi's own asymmetry and
    // predates this).
    //
    // It used to be 4 + 14, with a 24px hover row reserved under every message
    // making up the difference and then some — 43px of real air against
    // The reference app's 24. The row is an overlay now (see message_actions), so the air
    // has to be stated rather than left over.
    // Items sit 6 apart and a bubble adds 6 of breathing above and below
    // itself. Hanabi carries the item spacing under each row, so the first
    // row keeps the reading inset the reference gives it and every pair
    // after that lands on the same rhythm.
    static constexpr float kTurnGapTop = hanabi::transcript::kReference.bubble_breathing;
    static constexpr float kTurnGapBot = hanabi::transcript::kReference.bubble_breathing +
                                         hanabi::transcript::kReference.item_spacing;
    static constexpr float kAuthorH = 13.0f;
    static constexpr float kAuthorGap = 2.0f;
    static constexpr float kFooterH = hanabi::transcript::kFooterGap +
                                      hanabi::transcript::kFooterVerb;
    // A reply that's still arriving keeps its footer. Reserving the row
    // only once it settles moved everything under it by 30pt at the
    // moment the reader was most likely to be reading it, and left the
    // live bubble with no time at all.
    static float footer_h(bool) { return kFooterH; }
    static bool bare_replies() { return Settings::get().get_bare_replies(); }
    static std::string raw_key(const api::Message& m, int index) {
        const Pane* pane = painting_pane();
        const std::string sid = pane && pane->openSession ? pane->openSession->summary.id : "";
        return sid + "/" + (m.id.empty() ? "i" + std::to_string(index) : m.id);
    }
    static bool raw_message(const api::Message& m, int index) {
        AppComponent* app = app_singleton();
        return app != nullptr && app->rawMsgs.count(raw_key(m, index)) != 0;
    }

    // What the assistant turn's meta row has to say, if anything. The relative
    // time that used to lead this row is gone, so the row carries the run
    // subtitle and nothing else. It also used to say "streaming…" while a
    // turn arrived, but only when the turn showed an author row, so a
    // continuation lost the one sign it was live. The bubble says it itself
    // now, with the thinking row before its words and the caret after them.
    // Empty means the row is not drawn at all.
    static std::string turn_meta_text(const api::Message& m, bool isLive) {
        (void)isLive;
        return m.subtitle;
    }
    // The tool a live turn is running between its words, when this row is
    // that turn. Empty while it is thinking, and for every settled row.
    static std::string live_activity(const api::Message& m) {
        AppComponent* app = app_singleton();
        if (app == nullptr || !app->streamActive) return {};
        if (!app->streamLiveId.empty() && m.id != app->streamLiveId) return {};
        return app->streamActivity;
    }
    static constexpr float kStreamActivityGap = 6.0f;

    // THE ONE predicate for "does this turn have an author row". bubble_height,
    // the body's start-Y and the draw all ask it, so the measure and the draw
    // cannot disagree about an 18px row (see src/ui/measure_probe.h).
    static bool has_author_row(const api::Message& m, bool isLive,
                               bool showAuthor) {
        return showAuthor && !turn_meta_text(m, isLive).empty();
    }
    static constexpr float kBodyPad = 2.0f;
    static constexpr float kUserPadV = 14.0f;
    static constexpr float kFoldBtnH = 26.0f;

    static float body_text_h(int lines) {
        if (lines < 1) lines = 1;
        return prose_h(lines) + 2.0f * kBodyPad;
    }

    // ---- Line spacing over 100% (the reference's D123456789 / D123456789) --
    //
    // The extra room goes BETWEEN the lines of a message, never above the
    // first. afterhours lays a wrapped label's lines out itself, packed at the
    // face's own height and centred in the box (afterhours_gaps.md #606: no
    // leading on a label), so a block that both wraps and is spaced is drawn
    // as a HOST over one label per wrapped line: each line_pitch() tall,
    // line_gap() between them. The host keeps everything that reads the block
    // as one text -- selection, find bands, links, the text surface -- and
    // tells their layout where the lines went (find_highlight::Leading). The
    // host is the box prose_h() measured, so measure and ink agree.
    static bool spaced_block(int lines) { return lines > 1 && line_gap() > 0.0f; }
    // A tall block gets the same host however the spacing is set. One label
    // that merely TOUCHES its clip draws every glyph it holds -- the renderer
    // culls entities, not lines -- so a few thousand lines in one turn spent
    // Sokol's whole 262,144-vertex frame in the transcript, and Sokol then
    // dropped everything drawn after it in silence: tab bars, headers,
    // composer docks and the sibling pane all gone, only the early layers
    // left standing. One label per line lets that same cull do its job, and
    // the frame's text cost follows the window instead of the message.
    // Thirty-two lines is well past an ordinary paragraph and well under
    // what a few panes could stack up off screen between them.
    static constexpr int kTallBlockLines = 32;
    static bool line_host_block(int lines) {
        return spaced_block(lines) || lines > kTallBlockLines;
    }
    static bool line_host_block(std::size_t lines) {
        return line_host_block(static_cast<int>(lines));
    }
    // The plain-text version of the host below, for the blocks that carry no
    // styled runs (a compaction summary, raw source, a heading that ran
    // long). `make` builds one line's config, so each site keeps its own
    // face and ink.
    template <typename Make>
    static void render_plain_lines(UIContext<InputAction>& ctx, Entity& host,
                                   const std::vector<std::string>& lines,
                                   Make&& make) {
        for (std::size_t i = 0; i < lines.size(); ++i)
            div(ctx, mk(host, static_cast<afterhours::EntityID>(i)),
                make(lines[i].empty() ? std::string(" ") : lines[i]));
    }
    // A reply's paragraph can span several source lines (hard breaks); the
    // room goes between those too, as it does between wrapped lines -- but
    // not above a list item, which the reference spaces as a list
    // (MarkdownBlockView's bulletSpacing), not as lines of one paragraph.
    static float prose_gap_before(bool afterProse, std::string_view line) {
        if (!afterProse || hanabi::md::is_list_item(line)) return 0.0f;
        return line_gap();
    }
    static hanabi::find_highlight::Leading spaced_leading(float top) {
        return hanabi::find_highlight::Leading{line_pitch(), line_gap(), top};
    }
    static ComponentConfig spaced_host_cfg(float h, const char* name) {
        return hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(h)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(name));
    }
    // The lines themselves, one label per run.
    //
    // A label names one base face, so a line holding prose, an identifier
    // and a slanted phrase is three labels standing in a row, each as wide
    // as its own face measured it. That is the whole of the workaround for
    // a span that can't carry a face (afterhours_gaps.md #659), and it's
    // why the host exists for a short paragraph now as well as for a spaced
    // or a tall one: the host keeps selection, find and links reading the
    // block as one text, and they read the same run layout this drew.
    //
    // Lines with nothing but prose in them keep the single styled label
    // they always had. Most of a transcript is that, and a row of labels
    // per colour change would cost entities for no pixel.
    static void render_spaced_lines(
        UIContext<InputAction>& ctx, Entity& host, const std::string& text,
        const InlineParse* parse, float textW, theme::Color ink,
        const std::string& face, float top,
        std::span<const hanabi::run_text::Run> runs = {});

    // A markdown code-fence line: ``` or ```lang (trimmed of trailing space).
    // Real assistant messages wrap code in fences; without handling them the
    // literal ``` markers render as body text (a clear "not a product" tell).
    // We render the fence markers as ZERO-height (skipped) and the inner lines
    // in a monospace, sunken code style — this keeps every OTHER line's height
    // identical, so the render/measure mirror below stays in lock-step.
    static bool is_code_fence(std::string_view line) {
        size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        return line.compare(i, 3, "```") == 0;
    }
    // Language token after the opening fence (```ts -> "ts"), upper-cased for
    // the block's lang bar; empty if none.
    static std::string fence_lang(std::string_view line) {
        size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        i += 3;  // past ```
        std::string lang;
        while (i < line.size() && line[i] != ' ' && line[i] != '`')
            lang += line[i++];
        return fmtutil::to_upper(std::move(lang));  // shared ASCII flip (1c)
    }
    // Fenced-code-block geometry (a single atomic segment in the body scan):
    // a lang-bar header + one row per inner code line, wrapped in a rounded
    // sunken container with a hairline border + vertical margin, matching the
    // mock's `.block`. Heights are shared by render + measure so the
    // virtualization mirror stays exact.
    static constexpr float kCodeBarH = 36.0f;    // lang-bar header height
    // A bare fence gets the same header as a labelled one. It used to
    // get none, which left its copy button nowhere to live and made
    // the reader select the code by hand; the language is optional,
    // copying the block isn't.
    static constexpr float kCodeBarBareH = kCodeBarH;
    // The per-line chip's horizontal padding. Measured off the reference's
    // short line: "exit 65" is 7 mono glyphs and its chip runs x374..435.
    static constexpr float kCodeChipPadX = 6.0f;
    // A code line's own row height, and it is NOT kLinePitch.
    //
    // The reference's two chips are 21px each and stack with no gap between
    // them (`ref/02_thread.png`: x384..1018 y204..224, then x374..435
    // y225..245). Prose in the same bubble is on hanabi's 16px kLinePitch, and
    // sharing one constant put the fence's ink five pixels a line tighter than
    // the frame it is being compared with. The two rhythms are separate in
    // The reference app too -- prose is `scaledFont(size: 13)` laid out by SwiftUI and
    // code is an `NSFont.monospacedSystemFont` inside an AttributedString --
    // so they have no reason to share a number here either.
    static constexpr float kCodeLinePitchPt = 15.0f;
    static float code_line_pitch() {
        const float points = code_font_px() / hanabi::fonts::mono_point_scale();
        return std::round(kCodeLinePitchPt * points / 12.0f);
    }
    // Air ABOVE the block and INSIDE its top, and none at all below.
    //
    // Measured, not derived: prose ink ends at y176 in the reference, the
    // first chip starts at y204 and the last ends at y245, and the prose under
    // the fence starts inking at y254. That is 28px of air above the chips and
    // 9 below, and the checkout's own arithmetic does not reproduce it --
    // `CodeBlockView` spends 8 above and 8+4 below inside a `VStack(spacing:
    // 6)`, which would put the prose below the fence at y263. The frozen frame
    // is v0.5.5 and the checkout is v0.5.2 (REFERENCE.md), so the PNG wins on
    // pixels: hanabi spends its whole allowance above the block, where the
    // reference spends it.
    static constexpr float kCodeVMarginTop = 0.0f;
    static constexpr float kCodeVMarginBot = 0.0f;
    static constexpr float kCodePadVTop = 4.0f;
    static constexpr float kCodePadVBot = 8.0f;
    // Total height of a code block with `nLines` inner lines.
    // How many code columns fit a block drawn at text width `textW`: the body's
    // 12px left and kLabelInsetX right padding and the chip's own padding come
    // off, and the code font is fixed-width (kt: code wraps between tokens).
    // A markdown image line (ui/md_image.h): the picture when it is a file on
    // this Mac, else a chip. One height function for measure and draw.
    static constexpr float kMdImageMaxH = 320.0f;  // the reference's maxHeight
    static constexpr float kMdImageChipH = 30.0f;
    // The web app's origin, only when local configuration names one.
    static std::string md_web_base() {
        const AppComponent* app = app_singleton();
        return app ? app->webBaseUrl : std::string();
    }
    static hanabi::md_image::Target md_image_target(const hanabi::md_image::Image& im) {
        const std::string base = md_web_base();
        const AppComponent* app = app_singleton();
        auto t = hanabi::md_image::resolve(im.source, base,
                                         app ? app->codeBaseUrl : std::string(),
                                         [](const std::string& p) {
                                             std::error_code ec;
                                             return std::filesystem::is_regular_file(p, ec);
                                         });
        // First-party pictures load here. Other web pictures keep their
        // chip: Hanabi shouldn't send its credential around, and a gated
        // page isn't an image just because markdown called it one.
        std::string path;
        const std::string image_route = app && app->client ? app->client->file_image_path() : "/api/tracker-file-image";
        if (im.source.rfind("/api/attachments/view",0)==0 ||
            im.source.rfind(image_route,0)==0) path=im.source;
        else if (t.kind==hanabi::md_image::Kind::Web &&
                 hanabi::md_image::host_of(t.where)==hanabi::md_image::host_of(base)) {
            const auto at=t.where.find("/api/");
            if(at!=std::string::npos) path=t.where.substr(at);
            if(path.rfind("/api/attachments/view",0)!=0 &&
               path.rfind(image_route,0)!=0) path.clear();
        }
        if (path.empty()) return t;
        const std::string local = web_image_local(path);
        if (!local.empty()) return {hanabi::md_image::Kind::Local, local};
        return t;
    }
    // A first-party picture, fetched once into the artifact cache. Markdown
    // images and bubble attachments share this, because a sent screenshot
    // and a picture an agent linked are the same route and the same bytes.
    // Empty while the fetch runs or after it failed; geometry invalidates
    // when it lands, so the chip can grow into its thumbnail.
    static std::string web_image_local(const std::string& path) {
        struct Slot { std::string local; bool failed=false; std::future<std::string> future; };
        static std::unordered_map<std::string,Slot> slots;
        const std::uint64_t epoch=api::disk_cache::epoch();
        const std::string slotKey=std::to_string(epoch)+":"+path;
        auto it=slots.find(slotKey);
        if(it==slots.end()){
            Slot slot;
            AppComponent* app=app_singleton();
            if(app&&app->client){
                auto c=app->client;
                slot.future=std::async(std::launch::async,[c,path,epoch]{
                    auto r=c->fetch_web_image(path);
                    if(api::disk_cache::epoch()!=epoch) return std::string();
                    if(!r.ok||r.value.body.empty()) return std::string();
                    std::size_t h=std::hash<std::string>{}(path);
                    const std::string ext=r.value.body.rfind("\x89PNG",0)==0?".png":
                        r.value.body.rfind("\xff\xd8",0)==0?".jpg":
                        r.value.body.rfind("GIF",0)==0?".gif":".webp";
                    const std::string target=api::disk_cache::artifact_path("web-image",std::to_string(h),"picture",ext);
                    if(target.empty()||!api::disk_cache::store_artifact(target,r.value.body)) return std::string();
                    return target;
                });
            } else slot.failed=true;
            it=slots.emplace(slotKey,std::move(slot)).first;
        }
        Slot& slot=it->second;
        if(slot.future.valid()&&slot.future.wait_for(std::chrono::seconds(0))==std::future_status::ready){
            slot.local=slot.future.get(); slot.failed=slot.local.empty();
            invalidate_item_geometry();
        }
        return slot.local;
    }
    // Where a bubble attachment's picture is on this Mac, if it has one:
    // the retained local copy first, else the durable file fetched through
    // the route markdown images already use. A real transcript attachment
    // arrives with only a name, a media type and a file_id, so without the
    // second arm every sent screenshot degrades to an icon.
    static std::string attachment_picture(const api::Attachment& a) {
        if (hanabi::attachment_chip::kind_of(a.name, a.media_type) !=
            hanabi::attachment_chip::Kind::Image)
            return {};
        if (!a.path.empty() && hanabi::inline_image::available(a.path))
            return a.path;
        const std::string route = hanabi::attachment_chip::view_path(a.file_id);
        if (route.empty()) return {};
        const std::string local = web_image_local(route);
        return !local.empty() && hanabi::inline_image::available(local) ? local
                                                                          : std::string{};
    }
    // The room inside a bubble that isn't a label's. The bubble pads 6
    // and a label insets 6 more, so words start 12 from the edge; a
    // picture and a chip have to start there too, and stop 12 short of
    // the far edge, or they hang out of the column the words keep to.
    static float attachment_room(float textW) {
        return std::max(0.0f, textW - 2.0f * kLabelInsetX);
    }
    static hanabi::attachment_chip::PictureSize attachment_picture_size(
        const std::string& picture, float textW) {
        float nw = 0.0f, nh = 0.0f;
        hanabi::inline_image::natural_size(picture, nw, nh);
        return hanabi::attachment_chip::picture_size(nw, nh,
                                                     attachment_room(textW));
    }
    static bool has_attachment_picture(const std::vector<api::Attachment>& all) {
        for (const auto& a : all)
            if (!attachment_picture(a).empty()) return true;
        return false;
    }
    static float attachment_stack_h(const std::vector<api::Attachment>& all,
                                    float textW) {
        float h = 0.0f;
        for (const auto& a : all) {
            const std::string picture = attachment_picture(a);
            h += hanabi::attachment_chip::kStackGap +
                 (picture.empty()
                      ? hanabi::attachment_chip::kChipH
                      : attachment_picture_size(picture, textW).h);
        }
        return h;
    }
    // What the bubble holds, the same on both sides of the conversation.
    // A picture this Mac has stands in the bubble at up to 260pt wide,
    // with rounded corners and no filename; everything else is a quiet
    // one-line chip in the stamp ink. A click opens what it can: the
    // local file where there is one, the durable file in the web app
    // otherwise.
    void render_attachment_chips(UIContext<InputAction>& ctx, Entity& parent,
                                 const std::vector<api::Attachment>& all,
                                 float available, bool user);

    static float md_image_h(const hanabi::md_image::Image& im, float textW) {
        const auto t = md_image_target(im);
        if (t.kind == hanabi::md_image::Kind::Local && hanabi::inline_image::available(t.where))
            return 6.0f + hanabi::inline_image::fitted_height(t.where, textW, kMdImageMaxH) + 6.0f;
        return 4.0f + kMdImageChipH + 4.0f;
    }
    static constexpr std::size_t kMinCodeCols = 8;
    // The block sits 5 in from the label box either side, and its text
    // 10 in from the block.
    static constexpr float kCodeChrome = 10.0f + 2.0f * 10.0f;
    static float code_font_px() {
        // Twelve points in the mono face's own scale, at the window's zoom.
        // Code doesn't take a side's prose size, and it shouldn't take the
        // chrome face's scale either: both made the block's size depend on
        // choices that weren't about code.
        return code_px_for(theme::type_scale::transcript::kCodeBlock);
    }
    static bool shell_lang(const std::string& lang) {
        return lang == "BASH" || lang == "SH" || lang == "SHELL" ||
               lang == "ZSH" || lang == "CONSOLE";
    }
    static float mono_char_w() {
        return std::max(1.0f, theme::text_px_mono("0", code_font_px()));
    }
    static std::size_t code_cols(float textW, bool shell = false) {
        const float avail = textW - kCodeChrome - (shell ? 15.0f : 0.0f);
        return static_cast<std::size_t>(
            std::max(static_cast<float>(kMinCodeCols), std::floor(avail / mono_char_w())));
    }
    // The text width at which `cols` code columns first fit.
    static float code_cols_need(std::size_t cols) {
        return static_cast<float>(cols) * mono_char_w() + kCodeChrome;
    }
    // WHERE A WRAPPED FENCE'S HEIGHT HOLDS, for the render cache's fit
    // interval (wrap-width units, like count_lines'): a fence whose longest
    // line fits holds at every width down to where that line would wrap; one
    // that wraps holds only while the column count stays the same.
    static hanabi::text::FitInterval code_fit(std::size_t longest, float textW) {
        const float inset2 = 2.0f * afterhours::ui::kTextInset;
        hanabi::text::FitInterval f = hanabi::text::FitInterval::everywhere();
        const std::size_t cols = code_cols(textW);
        if (longest <= cols) {
            if (longest > kMinCodeCols) f.lo = code_cols_need(longest) - inset2;
        } else {
            if (cols > kMinCodeCols) f.lo = code_cols_need(cols) - inset2;
            f.hi = code_cols_need(cols + 1) - inset2;
        }
        return f;
    }
    static std::size_t code_points(const std::string& s) {
        std::size_t n = 0;
        for (const unsigned char c : s) n += (c & 0xC0) != 0x80;
        return n;
    }
    // Where a local picture's drawn height holds: at every width that shows
    // it at its natural width or at the height cap; below that it scales
    // with the width, so only this width.
    static float md_image_settles_at(const std::string& path) {
        float w = 0.0f, h = 0.0f;
        hanabi::inline_image::natural_size(path, w, h);
        if (w <= 0.0f || h <= 0.0f) return 0.0f;
        return std::min(w, kMdImageMaxH * w / h);
    }
    static hanabi::text::FitInterval md_image_fit(const hanabi::md_image::Image& im, float textW) {
        hanabi::text::FitInterval f = hanabi::text::FitInterval::everywhere();
        const auto t = md_image_target(im);
        if (t.kind != hanabi::md_image::Kind::Local || !hanabi::inline_image::available(t.where))
            return f;
        const float inset2 = 2.0f * afterhours::ui::kTextInset;
        const float settle = md_image_settles_at(t.where);
        if (textW >= settle) {
            f.lo = settle - inset2;
        } else {
            f.lo = textW - inset2;
            f.hi = std::nextafter(f.lo, std::numeric_limits<float>::infinity());
        }
        return f;
    }
    static float code_block_h(int nLines, bool labelled = true) {
        if (nLines < 1) nLines = 1;
        return kCodeVMarginTop + (labelled ? kCodeBarH : kCodeBarBareH) +
               (static_cast<float>(nLines) * code_line_pitch() +
                (labelled ? kCodePadVTop : 8.0f) + kCodePadVBot) +
               kCodeVMarginBot;
    }

    // ---- Display math (iss-xxxx, ui/display_math.h) -----------------------
    // One atomic segment, measured and drawn by the same count of typeset
    // (or preserved-source) lines so the virtualisation mirror stays exact.
    static constexpr float kMathPadTop = 6.0f;
    static constexpr float kMathPadBot = 6.0f;
    static float display_math_h(int nLines) {
        if (nLines < 1) nLines = 1;
        return kMathPadTop + prose_h(nLines) + kMathPadBot;
    }
    // The one door to a display block, so measure, draw, find and the hug
    // can't disagree about whether math is being rendered at all.
    static std::optional<hanabi::display_math::Found> display_math_at(
        std::string_view body, std::size_t start) {
        if (!Settings::get().get_render_math()) return std::nullopt;
        return hanabi::display_math::block_at(body, start);
    }
    static std::vector<std::string> display_math_drawn(const std::string& source,
                                                       bool* typeset = nullptr) {
        return hanabi::display_math::rendered_lines(source, prose_glyph_check(), typeset);
    }
    void render_display_math(UIContext<InputAction>& ctx, Entity& parent, int seg,
                             const std::vector<std::string>& lines, bool typeset,
                             const std::string& findQuery, int messageIndex,
                             std::size_t findLine);

    // ---- Markdown pipe-tables -------------------------------------------
    // A GitHub-style table is a header row of "| a | b |", a separator row of
    // "|---|:--:|---|", then N body rows. We render it as a real grid (header
    // band + zebra-free bordered rows) instead of dumping the raw pipes as
    // text (the owner: "lets render markdown as table here"). Detection + geometry
    // are shared by render + measure so the virtualization mirror stays exact.
    static constexpr float kTableRowH = 24.0f;    // a body row: 16 line + 4 either side
    static constexpr float kTableHeaderH = 27.0f;  // 15 line + 6 either side
    // The pitches follow the type. Type dropped to 10.8/11.7 at 90% while
    // 27/24 rows stayed, so a table looked padded rather than smaller; the
    // padding itself is geometry and holds.
    static float table_line_h(bool header) {
        return std::round((header ? 15.0f : 16.0f) *
                          static_cast<float>(text_zoom() * side_pitch_factor()));
    }
    static float table_row_h(bool header) {
        return hanabi::md_table_ops::row_height(1, header, table_line_h(header));
    }
    static constexpr float kTableVMargin = 0.0f;  // the block gap carries the air

    // Split a "| a | b | c |" row into trimmed cells (drops the leading/trailing
    // empty cells the outer pipes create).
    static std::vector<std::string> table_cells(std::string_view line) {
        std::vector<std::string> cells;
        std::string cur;
        // Skip a single leading pipe if present.
        size_t i = 0;
        // A table cell separator is a bare '|' (we don't handle escaped \| —
        // rare in agent output; kept simple + safe).
        for (; i < line.size(); ++i) {
            if (line[i] == '|') {
                cells.push_back(cur);
                cur.clear();
            } else {
                cur += line[i];
            }
        }
        cells.push_back(cur);
        // Trim whitespace on each cell; drop the empty first/last from outer |.
        for (auto& c : cells) {
            size_t a = c.find_first_not_of(" \t");
            size_t b = c.find_last_not_of(" \t");
            c = (a == std::string::npos) ? "" : c.substr(a, b - a + 1);
        }
        if (!cells.empty() && cells.front().empty()) cells.erase(cells.begin());
        if (!cells.empty() && cells.back().empty()) cells.pop_back();
        return cells;
    }
    static bool is_table_separator(std::string_view line) {
        return hanabi::md_table_ops::is_separator(line);
    }
    // True if the line at `start` begins a table: a pipe row immediately
    // followed by a separator row. Returns the cell count via out-param.
    static bool is_table_start(const std::string& body, size_t start) {
        size_t nl = body.find('\n', start);
        if (nl == std::string::npos) return false;  // need a 2nd line
        const std::string_view view(body);
        if (view.substr(start, nl - start).find('|') ==
            std::string_view::npos)
            return false;
        size_t nl2 = body.find('\n', nl + 1);
        return is_table_separator(view.substr(
            nl + 1,
            nl2 == std::string::npos ? std::string_view::npos
                                     : nl2 - (nl + 1)));
    }
    // Scan a table starting at `start`; fill `rows` (each a cell vector; row 0
    // is the header, the separator row is skipped) and return the byte offset
    // just past the table. Shared by render + measure.
    static size_t scan_table(const std::string& body, size_t start,
                             std::vector<std::vector<std::string>>* rows,
                             std::vector<hanabi::md_table::Align>* aligns = nullptr) {
        size_t p = start;
        int lineIdx = 0;
        while (p <= body.size()) {
            size_t nl = body.find('\n', p);
            size_t end = (nl == std::string::npos) ? body.size() : nl;
            const std::string_view line =
                std::string_view(body).substr(p, end - p);
            // A table ends at the first line with no pipe (or EOF).
            if (line.find('|') == std::string_view::npos) break;
            if (lineIdx == 1 && is_table_separator(line)) {
                // The separator row draws nothing; it says how each column
                // aligns (iss-xxxx).
                if (aligns) *aligns = hanabi::md_table::alignments(line);
            } else if (rows) {
                rows->push_back(table_cells(line));
            }
            ++lineIdx;
            if (nl == std::string::npos) { p = body.size() + 1; break; }
            p = nl + 1;
        }
        return p;
    }
    static float table_h(int nRows) {
        if (nRows < 1) nRows = 1;
        return kTableVMargin + table_row_h(true) +
               static_cast<float>(nRows - 1) * table_row_h(false) + kTableVMargin;
    }
    static std::string table_key(const std::vector<std::vector<std::string>>& rows, int seg) {
        return hanabi::md_table_ops::table_key(rows, seg);
    }
    static int table_rows_drawn(const std::vector<std::vector<std::string>>& rows, bool expanded) {
        const auto cap = hanabi::md_table_ops::cap_rows(static_cast<int>(rows.size()), expanded);
        return cap.shown + (cap.hidden > 0 ? 1 : 0);
    }
    // The order body rows draw in, asked by the measure as well as the
    // draw: a capped table that sorts shows a different set of rows, and
    // rows aren't all the same height any more.
    static std::vector<std::size_t> table_order(
        const std::vector<std::vector<std::string>>& rows,
        const std::string& tableKey, bool live,
        std::pair<int, int>* sort_out = nullptr) {
        std::pair<int, int> sort{-1, 0};
        if (AppComponent* app = live ? nullptr : app_singleton();
            app != nullptr && !tableKey.empty()) {
            const auto it = app->tableSorts.find(tableKey);
            if (it != app->tableSorts.end()) sort = it->second;
        }
        if (sort_out) *sort_out = sort;
        if (sort.first >= 0 && sort.second != 0)
            return hanabi::md_table_ops::sorted_rows(
                rows, static_cast<std::size_t>(sort.first), sort.second > 0);
        std::vector<std::size_t> order;
        for (std::size_t i = 1; i < rows.size(); ++i) order.push_back(i);
        return order;
    }
    // A table's real geometry at a width. Cells wrap when the table fits
    // its lane, so a narrow pane grows the header instead of truncating a
    // column's name to "Before n..." -- the one place the review found
    // Hanabi destroying information rather than restyling it. A table too
    // wide for its lane still scrolls sideways at its natural width, and
    // there a cell keeps one line. One function for measure and draw, or
    // every spacer below a wrapped table would be placed from a guess.
    struct TableLayout {
        float avail_w = 0.0f;
        float grid_w = 0.0f;
        float col_w = 0.0f;
        bool wide = false;
        std::vector<float> row_h;  // by original row, header first
        float total = 0.0f;
    };
    static TableLayout table_layout(
        const std::vector<std::vector<std::string>>& rows, float textW,
        bool expanded, const std::vector<std::size_t>& order);
    static float table_h(const std::vector<std::vector<std::string>>& rows,
                         float textW, bool expanded,
                         const std::string& tableKey, bool live) {
        return table_layout(rows, textW, expanded,
                            table_order(rows, tableKey, live))
            .total;
    }
    // The width at which a table's cells all hold one line and the table
    // stops scrolling, in the wrap units the render cache reasons in.
    static float table_natural_advance(
        const std::vector<std::vector<std::string>>& rows) {
        if (rows.empty()) return 0.0f;
        std::size_t nCols = 0;
        for (const auto& r : rows) nCols = std::max(nCols, r.size());
        if (nCols == 0) return 0.0f;
        float widest = 0.0f;
        for (std::size_t ri = 0; ri < rows.size(); ++ri) {
            RegularMessageFace regular(ri != 0);
            for (const std::string& cell : rows[ri]) {
                const InlineParse ip = md_to_spans(cell);
                const float px = ri == 0 ? theme::type::TABLE_HEADER
                                         : theme::type::TABLE_BODY;
                widest = std::max(widest, hanabi::run_text::advance(
                    resolved_runs(ip, px, ri == 0 ? theme::type::TABLE_HEADER_PT
                                                  : theme::type::TABLE_BODY_PT),
                    px));
            }
        }
        const float grid = std::max(
            static_cast<float>(nCols) * (widest + 16.0f),
            hanabi::md_table_ops::natural_width(rows, 6.1f, 16.0f));
        return grid + 10.0f - 2.0f * afterhours::ui::kTextInset;
    }

    // ---- Markdown headings (H1-H4) --------------------------------------
    // An assistant that structures a long answer writes "## Findings", and the
    // transcript printed the hashes as if they were prose. Detection + geometry
    // live here so the measure pass (rich_body_h) and the draw (render_rich_body)
    // read the SAME numbers: a heading is taller than the body line it replaces,
    // and a height only one of them knows about desyncs every virtualization
    // spacer below it.
    //
    // ATX only ("## Text"), 1-4 hashes, at column 0, with a space after them.
    // Level 5 and 6 stay body text: four sizes already reach body size, and a
    // fifth step would be a heading nobody can see is one. Returns 0 for
    // "not a heading".
    static int md_heading_level(std::string_view line) {
        size_t i = 0;
        while (i < line.size() && line[i] == '#') ++i;
        if (i == 0 || i > 4) return 0;
        if (i >= line.size() || line[i] != ' ') return 0;
        if (line.find_first_not_of(' ', i) == std::string_view::npos) return 0;
        return static_cast<int>(i);
    }
    // The heading's own text: hashes, the space after them, and a closing run
    // of hashes ("## Text ##") removed. Inline markers are resolved the same
    // way a body line's are, so "## **Done**" is not drawn with its asterisks.
    static InlineParse md_heading_parse(std::string_view line) {
        size_t b = line.find_first_not_of('#');
        if (b == std::string_view::npos) return {};
        b = line.find_first_not_of(' ', b);
        if (b == std::string_view::npos) return {};
        size_t e = line.find_last_not_of(" \t");
        while (e > b && line[e] == '#') --e;
        while (e > b && (line[e] == ' ' || line[e] == '\t')) --e;
        return md_to_spans(line.substr(b, e - b + 1));
    }
    static std::string md_heading_text(std::string_view line) {
        return md_heading_parse(line).visible;
    }
    static float heading_points(int level) {
        const int held = level < 1 ? 1 : (level > 4 ? 4 : level);
        return theme::type_scale::transcript::kHeading[
            static_cast<std::size_t>(held - 1)];
    }
    // The heading type scale, from the tokens: 20/17/15/13, with 4/3/2/0
    // above each level. Hanabi had its own four numbers here, chosen against
    // each other, and H4 sat at 13.5 so it would stay above the body — the
    // reference puts it at the body size and lets the weight say it's a
    // heading.
    //
    // The font goes through theme::type, so it carries the face's point scale
    // as well as the zoom and the side scale the scope already applied. The
    // old constants multiplied by the zoom alone, which drew every heading
    // about a fifth smaller than its point size.
    static float heading_font(int level) {
        return theme::type::transcript_heading(level);
    }
    // Row height is the measured line for the size, not a multiplier on the
    // fontstash pixel height. Measure and render still agree on the first
    // frame, because neither one asks the font context.
    static float heading_line_h(int level) {
        const int held = level < 1 ? 1 : (level > 4 ? 4 : level);
        const float pt =
            theme::type_scale::transcript::kHeading[static_cast<std::size_t>(held - 1)];
        const float line = theme::type_scale::measured_line_height(
                               theme::type_scale::MeasuredFace::System, pt)
                               .value_or(pt * 1.3f);
        return std::round(line * static_cast<float>(text_zoom() * side_pitch_factor()));
    }
    static float heading_gap_top(int level) {
        const int held = level < 1 ? 1 : (level > 4 ? 4 : level);
        return theme::type_scale::transcript::kHeadingSpaceAbove[
            static_cast<std::size_t>(held - 1)];
    }
    // Total height of a heading segment: the leading gap plus the text row.
    // The ONE place either path gets this number.
    static float heading_seg_h(int level, int lines) {
        if (lines < 1) lines = 1;
        return heading_gap_top(level) +
               static_cast<float>(lines) * heading_line_h(level);
    }
    // Measured height of the heading on `line` when wrapped to `textW`.
    static float heading_seg_h_for(std::string_view line, float textW) {
        const int level = md_heading_level(line);
        return heading_seg_h(
            level, count_styled_lines(md_heading_parse(line), textW,
                                      heading_font(level), heading_points(level)));
    }

    // Total pixel height of `render_rich_body(body, textW)` — MUST mirror that
    // method's per-segment layout exactly (blank line = half pitch, else
    // segLines*pitch) so virtualization spacers line up with what renders.
    // The measure the line counter probes with (count_lines' lambda), so a
    // "does the whole line fit" answer here is the counter's own first probe.
    static float line_advance(const std::string& line, float fontPx) {
        return hanabi::md::advance_with_globes(
            line, fontPx, [&](std::string_view v) {
                return afterhours::ui::measure_text_line(std::string(v),
                                                         measure_face(), fontPx)
                    .x;
            });
    }

    // The widest hard line of a FLAT body, at the body font: the wrap width
    // at or above which count_lines(body, w) is the hard line count.
    static float natural_advance_flat(const std::string& body) {
        hanabi::prof::Scope _p("text.natural_advance");
        float widest = 0.0f;
        std::size_t start = 0;
        static std::string line;
        while (start <= body.size()) {
            const std::size_t nl = body.find('\n', start);
            const std::size_t end = (nl == std::string::npos) ? body.size() : nl;
            line.assign(body, start, end - start);
            if (!line.empty())
                widest = std::max(widest, line_advance(line, theme::type::BODY));
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        return widest;
    }

    // The same for a RICH body: one segment walk, mirroring rich_body_h's --
    // a heading line is measured at its heading font, a paragraph line as
    // md_visible() at the body font, and a table contributes the width at
    // which its cells stop wrapping. Any line
    // this over-measures (a trailing space, say) only makes the rule fire
    // later; it cannot make it fire wrongly, because the counter's own probe
    // on that line measures a prefix of what is measured here.
    //
    // This covers the HEIGHT only. A rich entry's line_count is count_lines
    // over the RAW body -- markers, fences and table rows included, every
    // line at the body font -- and "**bold text**" is wider than "bold text",
    // so a raw line can still wrap where its visible text fits; served at a
    // wider width, that count is stale by the lines the markers cost, and
    // the fold at kFoldLines can go the wrong way. measured() takes the max
    // of this and natural_advance_flat(body) -- the raw pass is exactly the
    // counter's first probe per hard line -- so `unwrapped` means both the
    // height and the count are the hard-line answer at every wider width.
    static float natural_advance_rich(const std::string& body);

    // What a segment is, for the air between segments. A blank source line
    // isn't one height: the reference's film of the message fixture puts
    // 22pt before a list, 16 between ordinary blocks, 6 after a heading
    // or a code block, and 10 either side of a rule.
    enum class Seg { None, Prose, Bullet, Ordered, Quote, Rule, Heading, Code, Table, Other };
    static Seg seg_of(const std::string& body, std::size_t start,
                      std::string_view line) {
        if (line.empty()) return Seg::None;
        if (is_table_start(body, start)) return Seg::Table;
        if (is_code_fence(line)) return Seg::Code;
        if (md_heading_level(line) > 0) return Seg::Heading;
        switch (hanabi::md::classify_block(line).kind) {
            case hanabi::md::BlockKind::Bullet: return Seg::Bullet;
            case hanabi::md::BlockKind::Ordered: return Seg::Ordered;
            case hanabi::md::BlockKind::Quote: return Seg::Quote;
            case hanabi::md::BlockKind::Rule: return Seg::Rule;
            default: return Seg::Prose;
        }
    }
    static Seg next_seg(const std::string& body, std::size_t start) {
        while (start <= body.size()) {
            const std::size_t nl = body.find('\n', start);
            const std::size_t end = nl == std::string::npos ? body.size() : nl;
            const std::string_view line = std::string_view(body).substr(start, end - start);
            if (!line.empty()) return seg_of(body, start, line);
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        return Seg::None;
    }
    static float block_gap(Seg prev, Seg next) {
        if (prev == Seg::None || next == Seg::None) return 0.0f;
        if (prev == Seg::Heading) return next == Seg::Code ? 9.0f : 6.0f;
        if (next == Seg::Heading) return prev == Seg::Rule ? 10.0f : 18.0f;
        if (prev == Seg::Code || prev == Seg::Table)
            return next == Seg::Rule ? 10.0f : 6.0f;
        if (next == Seg::Rule || prev == Seg::Rule) return 10.0f;
        if (next == Seg::Bullet) return 22.0f;
        if (next == Seg::Code || next == Seg::Table) return 16.0f;
        return 16.0f;
    }
    // The width a block's text wraps in: its indent comes off, and
    // nothing else. A quote used to lose another 64pt for a corner copy
    // pill this renderer never drew, which turned three lines at 380pt
    // into five with an empty strip beside them; if that pill arrives,
    // it can reserve its own line then.
    static float block_text_w(const hanabi::md::Block& b, float textW) {
        return std::max(40.0f, textW - hanabi::md::block_indent(b));
    }

    static float rich_body_h(const std::string& bodyIn, float textW,
                             bool live = false);

    // Renderer-accurate height for a SINGLE wrapped box (user bubble / tool).
    //
    // This used to say afterhours "wraps on spaces only and treats \n as a
    // char", and counted length/perLine accordingly. That stopped being true:
    // the wrapper honours hard newlines now, so a three-line message measured
    // as one line and the bubble clipped. Measuring with the wrapper itself
    // cannot drift from it again.
    static float flat_body_h(const std::string& body, float textW) {
        return prose_h(count_lines(body, textW)) + 2.0f * kBodyPad;
    }
    // A whole flat body as one parse: inline markdown per source line, the
    // hard newlines kept as runs of their own. The reader's bubble, its
    // height and its natural width all read this, so an identifier is mono
    // in all three or in none.
    static InlineParse parse_flat_body(const std::string& source) {
        InlineParse out;
        std::size_t at = 0;
        while (at <= source.size()) {
            const std::size_t nl = source.find('\n', at);
            const std::size_t e = nl == std::string::npos ? source.size() : nl;
            InlineParse lip = md_to_spans(std::string_view(source).substr(at, e - at));
            for (auto& l : lip.links) {
                l.off += out.visible.size();
                out.links.push_back(l);
            }
            out.visible += lip.visible;
            for (const auto& sp : lip.spans) out.spans.push_back(sp);
            for (const auto style : lip.styles) out.styles.push_back(style);
            if (nl == std::string::npos) break;
            out.visible += '\n';
            out.spans.push_back(afterhours::ui::TextSpan{"\n", theme::text_primary()});
            out.styles.push_back({});
            at = nl + 1;
        }
        return out;
    }
    static float flat_runs_advance(const InlineParse& ip) {
        const auto runs = resolved_runs(ip);
        float widest = 0.0f;
        std::size_t start = 0;
        while (start <= ip.visible.size()) {
            const std::size_t nl = ip.visible.find('\n', start);
            const std::size_t end = nl == std::string::npos ? ip.visible.size() : nl;
            widest = std::max(widest, hanabi::run_text::measure_range(
                                          runs, start, end, theme::type::BODY));
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        return widest;
    }

    // Memoized display body + measured height for a message, keyed by
    // (id, wrap width). Recomputed only on a miss / width change — a static
    // transcript is measured ONCE, not every frame (the core perf fix).
    // `rich` selects the assistant per-line layout vs the flat single-box one.
    const ecs::model::MsgRender& measured(const api::Message& m, float textW,
                                          bool isLive, int index,
                                          AppComponent::StreamPhase phase,
                                          bool rich);

    // A change to how a body itself lays out: a table expanded or sorted,
    // or code wrapping flipped. Dirtying the ledgers alone wasn't enough,
    // because the re-measure then asked the render cache, whose key is the
    // source and the width, and got the old height back. The draw grew the
    // table while the ledger kept the capped total, so End stopped five
    // rows short of the last shard.
    static void invalidate_body_geometry() {
        render_cache().invalidate_measurements();
        model::transcript_ledgers().mark_all_dirty();
    }

    static void invalidate_item_geometry(int messageIndex = -1) {
        const Pane* pane = painting_pane();
        if (pane == nullptr || !pane->openSession) return;
        const std::string& id = pane->openSession->summary.id;
        if (messageIndex < 0) {
            model::transcript_ledgers().mark_all_dirty();
            return;
        }
        // Both views of a duplicated session, however many panes hold it.
        // The old loop asked pane_key for panes 0 and 1, which was the same
        // thread key twice and no other pane at all.
        model::transcript_ledgers().mark_dirty_ending_with(
            std::string(1, '\x1f') + id,
            static_cast<std::size_t>(messageIndex));
    }

    bool is_folded(const api::Message& m, int index, int lineCount,
                   bool isLive) {
        if (isLive || lineCount <= kFoldLines) return false;
        // Folding is a preference: a reader who would rather scroll than
        // click can turn it off, and then nothing is ever hidden behind a
        // button. Answered before the fold state so an off setting cannot
        // leave a stale "Show more" measured into the height.
        if (!fold_long_messages()) return false;
        AppComponent* app = app_singleton();
        // A folded message shows its first few lines, so a match below the
        // fold is counted and cannot be painted. Rather than exclude those
        // matches — they are real, and hiding them would make find useless on
        // exactly the long messages it is for — a live query unfolds any
        // message that contains one.
        // An operator that excludes this row excludes it here too: unfolding
        // a message find will not highlight would open it for nothing.
        Pane* pane = painting_pane();
        if (pane && pane->findOpen &&
            pane->findMemo.message_has_match(static_cast<std::size_t>(index)))
            return false;
        const std::string mkey =
            m.id.empty() ? ("msg" + std::to_string(index)) : m.id;
        return !(app && app->expandedMsgs.count(mkey) != 0);
    }

    // TEMPORARY (HANABI_PROBE_MEASURE=1): read back the height the LAYOUT
    // ENGINE resolved for each turn drawn last frame and hold it against what
    // bubble_height promised the virtualizer. afterhours offers no "how tall
    // did that element come out" call, so this walks the UI collection for the
    // turn elements by debug name.
    static void probe_drawn_turns() {
        if (!hanabi::mprobe::on()) return;
        auto q = afterhours::EntityQuery<>(
                     afterhours::ui::UICollectionHolder::get().collection,
                     {.ignore_temp_warning = true})
                     .whereHasComponent<afterhours::ui::UIComponent>()
                     .whereHasComponent<afterhours::ui::UIComponentDebug>()
                     .gen();
        for (afterhours::Entity& e : q) {
            const std::string& n =
                e.get<afterhours::ui::UIComponentDebug>().name();
            const bool user = n.rfind("user_turn#", 0) == 0;
            const bool asst = n.rfind("asst_turn#", 0) == 0;
            if (!user && !asst) continue;
            if (!e.get<afterhours::ui::UIComponent>().was_rendered_to_screen)
                continue;
            const std::string idx = n.substr(n.find('#') + 1);
            // The resolved rect is the turn's CONTENT box; its own margins are
            // outside it and are the same two constants the measure adds.
            (void)user;
            const float margins = kTurnGapTop + kTurnGapBot;
            hanabi::mprobe::observe(
                "turn#" + idx,
                e.get<afterhours::ui::UIComponent>().rect().height + margins);
        }
    }

    // ---- Item height functions (mirror the render layout exactly) ----------
    float bubble_height(const api::Message& m, float paneWidth, bool isLive,
                        int index, bool showAuthor = true);

    // ---- Link-preview cards (api/link_preview.h; reference_gaps.md D53) -------
    // A diff, task or issue named in a message draws as a card under it: an id row
    // (id, then a task's or issue's priority badge, then the status badge), the
    // title, and a footer (board, type, owner, "Created 3d ago"). The card is
    // the link-preview service's layout, capped at its 320px. A message with three or more
    // shows a count and the first two, with "Show all N" -- the reference
    // scrolls such a run sideways, which afterhours has no gesture for; the
    // point either way is that a pasted list of fifty diffs cannot push the
    // rest of the conversation a hundred screens away. A card is a link: a
    // click opens its page. Nothing draws while a reply streams, and a
    // reference with no card (not fetched yet, or not one this viewer may
    // see) draws nothing at all -- the plain id stays.
    static constexpr float kCardMaxW = 344.0f;
    static constexpr float kCardPadV = 8.0f;
    static constexpr float kCardIdRowH = 16.0f;
    static constexpr float kCardTitleH = 17.0f;
    static constexpr float kCardFooterH = 14.0f;
    static constexpr float kCardGap = 4.0f;
    static constexpr float kStripTop = 2.0f;
    static constexpr float kStripCountH = 16.0f;
    static constexpr float kStripMoreH = 22.0f;
    static constexpr std::size_t kStripCollapsed = 2;
    std::uint64_t linkRevisionSeen_ = 0;

    // A card's type is chrome inside a bubble, so it reads caption_px
    // rather than the ramp the side scope moved: the title was 11.0pt
    // regular on one line against 12 semibold on two, because it borrowed
    // the message face's ratio and drew in the chrome face.
    static int link_title_lines(const api::link_preview::Card& c, float textW) {
        const float w = std::min(kCardMaxW, textW) - 24.0f;
        if (w <= 0.0f || c.title.empty()) return 1;
        return std::min(2, count_lines(c.title, w + 10.0f, caption_px(12.0f)));
    }
    static float link_title_h(const api::link_preview::Card& c, float textW) {
        return 2.0f + std::round(15.0f * static_cast<float>(text_zoom())) *
                          static_cast<float>(link_title_lines(c, textW));
    }
    static float link_card_h(const api::link_preview::Card& c, float textW = kCardMaxW) {
        const bool footer = !api::link_preview::footer(c, capture_clock::display_now()).empty();
        return kCardPadV + kCardIdRowH + kCardGap + link_title_h(c, textW) +
               (footer ? 3.0f + kCardFooterH : 0.0f) + kCardPadV;
    }
    static float link_strip_h(const AppComponent& app, const api::Message& m,
                              const std::string& mkey, float textW = kCardMaxW) {
        if (!api::link_preview::shows_cards(m.role)) return 0.0f;
        const auto cards = app.link_cards(m.text);
        if (cards.empty()) return 0.0f;
        const bool run = cards.size() > kStripCollapsed;
        const bool all = !run || app.linkPreviews.expanded.count(mkey) != 0;
        const std::size_t shown = all ? cards.size() : kStripCollapsed;
        float h = kStripTop + (run ? kStripCountH + kCardGap : 0.0f);
        for (std::size_t i = 0; i < shown; ++i) h += link_card_h(cards[i], textW) + kCardGap;
        if (run) h += kStripMoreH;
        return h;
    }

    static theme::Color tone_color(api::link_preview::Tone t) {
        switch (t) {
            case api::link_preview::Tone::Settled: return theme::status_review();
            case api::link_preview::Tone::Active: return theme::accent();
            case api::link_preview::Tone::Wrong: return theme::status_blocked();
            case api::link_preview::Tone::Quiet: break;
        }
        return theme::text_faint();
    }

    // What kind of thing the id names: a branch for a diff, a ticked
    // square for a task, two linked rings for an issue. The card had no id
    // glyph at all, so the prefix letter did all the work.
    static void draw_link_kind(api::link_preview::Kind kind, RectangleType r,
                               theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        const auto line = [&](float x1, float y1, float x2, float y2) {
            afterhours::draw_line_ex(afterhours::vec2{cx + x1, cy + y1},
                                     afterhours::vec2{cx + x2, cy + y2}, 1.2f, c);
        };
        const auto ring = [&](float x, float y, float rad) {
            afterhours::draw_ring_segment(cx + x, cy + y, rad - 1.2f, rad,
                                          0.0f, 360.0f, 20, c);
        };
        switch (kind) {
            case api::link_preview::Kind::Diff:
                ring(-3.4f, -3.6f, 2.0f);
                ring(-3.4f, 3.6f, 2.0f);
                ring(3.6f, 3.6f, 2.0f);
                line(-3.4f, -1.6f, -3.4f, 1.6f);
                line(-3.4f, 0.6f, 1.0f, 0.6f);
                line(1.0f, 0.6f, 3.0f, 2.2f);
                return;
            case api::link_preview::Kind::Task:
                afterhours::draw_rectangle_lines_ex(
                    RectangleType{cx - 4.6f, cy - 4.6f, 9.2f, 9.2f}, 1.2f, c);
                line(-2.6f, 0.2f, -0.8f, 2.2f);
                line(-0.8f, 2.2f, 2.8f, -2.4f);
                return;
            case api::link_preview::Kind::Issue:
                ring(-2.4f, 0.0f, 3.4f);
                ring(2.4f, 0.0f, 3.4f);
                return;
        }
    }

    void render_link_strip(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
                           const api::Message& m, const std::string& mkey, float textW);
    // Cards a message carried, and the transcript rect they must stay
    // inside. The scroll view records its own rect as it builds, because
    // it's the only thing that knows where the column ends and the
    // composer begins.
    RectangleType widgetViewport_{};
    void render_chat_widgets(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, const api::Message& m,
                             float available);

    // Max bubble content width — caps the reading column so a conversational
    // message doesn't run edge-to-edge across the wide pane (v3 #8). The reference app
    // does not spell this cap as a number: its user row is
    // `HStack(spacing: 6) { Spacer(minLength: 60); avatar; bubble }` inside the
    // 736px content column, so the cap is whatever is left once the spacer,
    // the two 6pt gaps and the 20pt avatar have taken their share — 644. It
    // was 620 here, guessed as "~70 characters at this font"; the arithmetic
    // is the same shape and lands 24px wider.
    static constexpr float kBubbleCap = 644.0f;

    // ---- Bubble geometry --------------------------------------------------
    // A user message is a right-aligned indigo bubble that HUGS its text, with
    // a circular avatar to its left; an assistant message is a left-aligned
    // dark bubble of fixed width. Every number here is used by BOTH the
    // measure pass and the draw — see user_box() / asst_text_w(), which exist
    // so there is only one copy.
    //
    // These were read off the 1x reference PNG. They are now read off the reference app's
    // own source instead (`Sources/Views/TranscriptView.swift`,
    // `BubbleRowView` / `BubbleAvatar`), because a downsample cannot tell a
    // 20pt circle from a 22pt one and cannot tell a corner radius at all. Each
    // constant below names the Swift it came from; where the PNG and the
    // source disagree the source wins, EXCEPT for kBubblePadX — see below.
    //
    // afterhours insets a label's text horizontally inside its own rect (the
    // wrap width is the rect less ~10px, and the first glyph lands ~6px in), so
    // a 13px visual gap between the bubble edge and the first glyph is a 7px
    // padding plus that inset. kLabelInsetX is that fudge, named so the next
    // reader knows it is the library's, not a design choice.
    static constexpr float kLabelInsetX = 6.0f;
    // The reference app's `.padding(.horizontal, 12)` and this 13 are not in conflict:
    // 12 is text-origin to bubble edge, 13 is first INK to bubble edge, and
    // the leading side bearing of a lowercase glyph at 13px is the 1px between
    // them. Measured on the reference: bubble left 752, first lit pixel 765.
    static constexpr float kBubblePadX = 12.0f;   // bubble edge -> first glyph
    static constexpr float kBubbleCfgPadX = kBubblePadX - kLabelInsetX;
    // The sheet's 9 either side of the line, read from the metrics value
    // rather than restated. The old 8/7 were measured off a capture, and
    // subtracting the user label box's 2 from them left both sides 3 short.
    static constexpr float kBubblePadTop =
        hanabi::transcript::kReference.bubble_pad_y;
    static constexpr float kBubblePadBot =
        hanabi::transcript::kReference.bubble_pad_y;
    // `RoundedRectangle(cornerRadius: 10)`. Confirmed on the reference: the
    // top row of the bubble is inset 6.9px from its left edge, which is the
    // chord of a radius-10 arc at half a pixel down and nothing else.
    static constexpr float kBubbleCorner = 10.0f;  // px, not a fraction
    // These three were taken from the Swift and then confirmed, to the pixel,
    // against a reference the source was not consulted for: in
    // ref/02_thread.png the avatar disc is x 791..811 (20 across), its left
    // edge is 6 clear of the bubble at x 817, and its top is 6 below the
    // bubble's at y 95. When the source and an independent measurement agree
    // exactly, the constant is settled and the next reader need not re-derive
    // it.
    static constexpr float kAvatarD = 20.0f;      // BubbleAvatar.diameter
    static constexpr float kAvatarGap = 6.0f;     // the user row's HStack spacing
    static constexpr float kAvatarTop = 6.0f;     // BubbleAvatar .padding(.top, 6)
    static float avatar_d() { return std::round(kAvatarD * static_cast<float>(text_zoom())); }
    static float avatar_gap() { return std::round(kAvatarGap * static_cast<float>(text_zoom())); }
    // The assistant bubble is NOT content-sized: in the reference a one-line
    // answer still fills a fixed 670 of the 736 column. That 66 is
    // `Spacer(minLength: 60)` plus the same 6pt HStack spacing, so the two
    // sides of the transcript are inset by the same rule.
    static constexpr float kAsstInsetR = 66.0f;
    static constexpr float kMetaLineCloseGutter = 30.0f;

    // The wrap width inside an assistant bubble at this column width. ONE
    // function, called by the measure pass and the draw, so the two cannot
    // drift the way two copies of `paneWidth - 34.0f` did.
    // LANES (the reference's TranscriptLane, D123456789): with the column
    // growing to fit its pane, a reply and the reader's question each ran
    // almost its full width, and the agent's work ran exactly as wide as its
    // replies. Each kind of row now keeps to a share of the column, flush to
    // its side: messages at most 80% (the reader's avatar included), tool
    // calls and thinking at most 75%, so the two sides of the conversation
    // always leave open column between them and a run of work ends short of
    // the replies. Whole points: a fractional lane typesets differently.
    static float message_lane(float col) { return std::floor(col * 0.8f); }
    static float work_lane(float col) { return std::floor(col * 0.75f); }
    static float asst_text_w(float paneWidth) {
        if (bare_replies()) return std::max(40.0f, paneWidth);
        const float w = message_lane(paneWidth) - 2.0f * kBubbleCfgPadX;
        return w < 40.0f ? 40.0f : w;
    }
    static float asst_bubble_w(float paneWidth) {
        if (bare_replies()) return std::max(40.0f, paneWidth);
        const float w = message_lane(paneWidth);
        return w < 40.0f ? 40.0f : w;
    }

    // A short reply hugs its text up to the lane. Code, tables, images
    // and maths take the lane, because they are sized from it; so does
    // any reply whose widest line wouldn't fit inside it.
    static float asst_hug_text_w(const std::string& body, float laneTextW) {
        float widest = 0.0f;
        std::size_t start = 0;
        while (start <= body.size()) {
            const std::size_t nl = body.find('\n', start);
            const std::size_t end = nl == std::string::npos ? body.size() : nl;
            const std::string_view line = std::string_view(body).substr(start, end - start);
            if (is_code_fence(line) || is_table_start(body, start) ||
                hanabi::md_image::parse_line(line) ||
                display_math_at(body, start))
                return laneTextW;
            if (!line.empty()) {
                if (const int level = md_heading_level(line); level > 0) {
                    widest = std::max(widest, line_advance(md_heading_text(line), heading_font(level)));
                } else {
                    const auto block = hanabi::md::classify_block(line);
                    if (block.kind == hanabi::md::BlockKind::Rule) return laneTextW;
                    const InlineParse ip = md_to_spans(block.text);
                    const float w = hanabi::run_text::advance(resolved_runs(ip),
                                                              theme::type::BODY);
                    widest = std::max(widest, hanabi::md::block_indent(block) + w +
                        (block.kind == hanabi::md::BlockKind::Quote ? 64.0f : 0.0f));
                }
            }
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        const float need = widest + 2.0f * kLabelInsetX;
        return need >= laneTextW ? laneTextW : std::max(24.0f, need);
    }

    // The user bubble's box: outer width and the wrap width inside it. Also
    // ONE function for both passes.
    struct UserBox {
        float bubbleW = 0.0f;
        float textW = 0.0f;
    };
    // Room the bubble owes its chips: the widest chip at the size its name
    // draws at, never past the lane. A flat 190 truncated a long filename
    // in a pane with room to spare and overflowed a narrow one.
    static float attachment_floor(const api::Message& m, float maxTextW) {
        // A picture takes the message lane, the way the reference's
        // attachment stack does: the bubble doesn't hug a short sentence
        // and then squeeze the picture into what's left of it.
        if (has_attachment_picture(m.attachments)) return maxTextW;
        float need = 190.0f;
        for (const auto& a : m.attachments)
            need = std::max(need, hanabi::attachment_chip::chip_w(
                                      theme::text_px(a.name, caption_px(10.0f)),
                                      attachment_room(maxTextW), false) +
                                      2.0f * kLabelInsetX);
        return std::min(maxTextW, need);
    }

    UserBox user_box(const api::Message& m, float paneWidth, bool isLive,
                     int index, AppComponent::StreamPhase phase);

    // The box the hugged text width implies. One place, so the memoized path
    // and the computed path cannot produce different boxes from the same
    // number.
    static UserBox box_from_text_w(float textW) {
        UserBox box;
        box.textW = textW < 24.0f ? 24.0f : textW;
        box.bubbleW = box.textW + 2.0f * kBubbleCfgPadX;
        return box;
    }

    // Render an assistant body as one wrapped text box PER newline-delimited
    // segment. afterhours' word-wrap splits only on spaces and treats "\n" as a
    // regular character (gap upstream a1b9a4b), so a single box collapses a numbered/bulleted
    // list into a run-on paragraph AND leaves a tall empty gap (the box is sized
    // for N logical lines but the renderer draws far fewer). Splitting on "\n"
    // and giving each segment its own box restores real list breaks + makes the
    // measured height match the render exactly (no gap). A blank segment becomes
    // a small vertical gap (paragraph spacing). Bounded by virtualization — only
    // the visible turns build these per-line boxes.
    // Renders the assistant body one div per newline-segment. When a visible
    // window is supplied (winTop..winBot, in the SAME y-space as bodyStartY —
    // i.e. content-column coordinates), segments fully outside the window are
    // NOT built; instead their height is accumulated into a single spacer div.
    // This is INTRA-message virtualization: a 260-line message off the top of
    // the viewport builds ~0 text entities, not 260. winBot<=winTop disables
    // culling (build everything). The spacer keeps total height exact so the
    // scrollbar and outer virtualization spacer math stay correct.

    // The streaming caret, drawn after layout on the element that holds the
    // last glyph. It is a shape and not text, so it cannot terminate a table
    // row, sit inside a code line's source, or travel to the clipboard --
    // the three things the old literal " |" did. It blinks on the composer
    // caret's own half-cycle; a capture pins the animation clock at zero,
    // which is a visible phase, and Reduce Motion keeps it steady. The
    // element exists either way, so a script can assert where it landed
    // without racing the blink.
    void render_stream_caret(UIContext<InputAction>& ctx, Entity& anchor,
                             float x, float y, float h) {
        div(ctx, mk(anchor, 777001),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(2.0f), pixels(h)})
                .with_absolute_position(std::max(0.0f, x), std::max(0.0f, y))
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([](RectangleType r) {
                    const double t = capture_clock::anim_time(
                        afterhours::graphics::get_time());
                    if (!hanabi::status_mark::faces_motion().reduceMotion &&
                        std::fmod(t, 1.06) >= 0.53)
                        return;
                    afterhours::draw_rectangle(r, theme::accent());
                })
                .with_debug_name("stream_caret"));
    }
    // Where the last glyph of a styled line landed: how many lines the
    // renderer's own wrapper made of it, and how wide the last one is, bold
    // measured as bold.
    static std::pair<int, float> styled_last_line(const InlineParse& ip,
                                                  float widthPx) {
        const auto runs = resolved_runs(ip);
        const auto& lines = styled_lines(ip, runs, widthPx);
        if (lines.empty()) return {1, 0.0f};
        return {static_cast<int>(lines.size()),
                hanabi::run_text::measure_range(runs, lines.back().begin,
                                                lines.back().end,
                                                theme::type::BODY)};
    }

    // A fenced code block as ONE rounded sunken container (matches the mock's
    // `.block`): a lang-bar header (uppercase language, left) + one mono row per
    // code line, hairline border + vertical margin. Height == code_block_h().
    // Render a markdown table as a real bordered grid: a raised header band +
    // body rows, columns evenly split. `rows[0]` is the header. Height mirrors
    // table_h() so virtualization stays exact.
    void render_table(UIContext<InputAction>& ctx, Entity& parent, int id,
                      const std::vector<std::vector<std::string>>& rows,
                      float textW, const std::vector<hanabi::md_table::Align>& aligns = {},
                      const std::string& tableKey = {}, bool expanded = true,
                      bool streamCaret = false);

    // A syntax token's colour. The one place the scanner's vocabulary meets
    // the palette.
    static theme::Color syntax_color(hanabi::syntax::Tok t) {
        switch (t) {
            case hanabi::syntax::Tok::Keyword: return theme::syntax_keyword();
            case hanabi::syntax::Tok::Type: return theme::syntax_type();
            case hanabi::syntax::Tok::String: return theme::syntax_string();
            case hanabi::syntax::Tok::Comment: return theme::syntax_comment();
            case hanabi::syntax::Tok::Number: return theme::syntax_number();
            case hanabi::syntax::Tok::Property: return theme::syntax_property();
            case hanabi::syntax::Tok::Punct: return theme::syntax_punct();
            case hanabi::syntax::Tok::Plain: break;
        }
        return theme::syntax_plain();
    }

    // Counts of what was coloured, for the HANABI_SYNTAX_AUDIT caption. Filled
    // by the span builder itself, so what the caption reports is what the draw
    // was handed rather than a second run of the scanner.
    struct SyntaxAudit {
        int kw = 0, ty = 0, str = 0, com = 0, num = 0, pr = 0;
        // No spaces: `assert_ui name text=<value>` splits its arguments on
        // whitespace and cannot be given a value that contains any
        // (afterhours_gaps.md #61), so a spaced caption is unassertable.
        std::string summary() const {
            return "kw" + std::to_string(kw) + "/ty" + std::to_string(ty) +
                   "/str" + std::to_string(str) + "/com" +
                   std::to_string(com) + "/num" + std::to_string(num) +
                   "/pr" + std::to_string(pr);
        }
    };

    // Turn the scanner's coloured runs into the renderer's span list, filling
    // the gaps between them with plain code text.
    static std::vector<afterhours::ui::TextSpan> code_spans(
        const std::string& line, const std::vector<hanabi::syntax::Run>& runs,
        SyntaxAudit* audit) {
        std::vector<afterhours::ui::TextSpan> spans;
        size_t at = 0;
        const auto plain = [&](size_t from, size_t to) {
            if (to > from)
                spans.push_back(afterhours::ui::TextSpan{
                    line.substr(from, to - from), theme::syntax_plain()});
        };
        for (const hanabi::syntax::Run& r : runs) {
            if (r.off >= line.size() || r.len == 0) continue;
            plain(at, r.off);
            const size_t len = std::min(r.len, line.size() - r.off);
            spans.push_back(afterhours::ui::TextSpan{line.substr(r.off, len),
                                                     syntax_color(r.tok)});
            if (audit != nullptr) {
                switch (r.tok) {
                    case hanabi::syntax::Tok::Keyword: ++audit->kw; break;
                    case hanabi::syntax::Tok::Type: ++audit->ty; break;
                    case hanabi::syntax::Tok::String: ++audit->str; break;
                    case hanabi::syntax::Tok::Comment: ++audit->com; break;
                    case hanabi::syntax::Tok::Number: ++audit->num; break;
                    // A shell variable is its own token now, and the audit
                    // has to say so: without this the caption only showed
                    // the string splitting around it, which reads the same
                    // as a scanner that lost the variable.
                    case hanabi::syntax::Tok::Property: ++audit->pr; break;
                    default: break;
                }
            }
            at = r.off + len;
        }
        plain(at, line.size());
        return spans;
    }

    // ---- ```chart fences (iss-xxxx, the reference's D123456789) -------------
    //
    // A settled ```chart fence whose body parses (ui/chart_spec.h) draws as a
    // chart -- the reference's ChartBlockView: an optional title, a 220pt plot
    // (scaled with the text, 0.7x..2x) with four gridlines and their values,
    // at most eight category labels placed so they never overlap, bars or
    // lines (each later line dashed, alternate series marked with squares,
    // every bar numbered with its series), the axis names, and a legend whose
    // numbers match the marks, so colour never carries a series alone. A fence
    // that does not parse keeps its source and says why above it, as the
    // reference does ("Chart not drawn: ..."). One height function,
    // chart_block_h, sizes both the measure and the draw.
    struct ChartEntry {
        hanabi::chart::Parse parse;
        std::optional<hanabi::chart::Layout> layout;
        std::string summary;
    };
    // Parsed once per body: a transcript redraw does not re-read the JSON. A
    // small LRU, like the reference's memo of 16; an oversized body is
    // refused before it is hashed into it.
    static std::shared_ptr<const ChartEntry> chart_entry(const std::string& body) {
        if (hanabi::chart::detail::utf16_len(body) > hanabi::chart::kMaxSourceUtf16) {
            auto e = std::make_shared<ChartEntry>();
            e->parse = hanabi::chart::parse(body);
            return e;
        }
        static std::unordered_map<std::string, std::shared_ptr<const ChartEntry>> memo;
        static std::deque<std::string> order;
        constexpr std::size_t kLimit = 32;
        if (const auto it = memo.find(body); it != memo.end()) return it->second;
        auto e = std::make_shared<ChartEntry>();
        e->parse = hanabi::chart::parse(body);
        if (e->parse.ok()) {
            e->layout.emplace(*e->parse.spec);
            e->summary = hanabi::chart::summary(*e->parse.spec);
        }
        memo.emplace(body, e);
        order.push_back(body);
        if (order.size() > kLimit) {
            memo.erase(order.front());
            order.pop_front();
        }
        return e;
    }
    // The fence's body, when the fence is a ```chart and is CLOSED. A fence
    // still open is still arriving and is not a chart yet.
    static bool chart_fence_body(const std::string& body, std::size_t from,
                                 std::string& out, std::size_t& after) {
        out.clear();
        std::size_t p = from;
        while (p <= body.size()) {
            const std::size_t n2 = body.find('\n', p);
            const std::size_t e2 = (n2 == std::string::npos) ? body.size() : n2;
            const std::string cl = body.substr(p, e2 - p);
            if (is_code_fence(cl)) {
                after = (n2 == std::string::npos) ? body.size() : n2 + 1;
                return true;
            }
            if (p != from) out += '\n';
            out += cl;
            if (n2 == std::string::npos) return false;
            p = n2 + 1;
        }
        return false;
    }

    // A diff card as it will be drawn: the visual rows both passes share,
    // the patch exactly as written for Copy, and the title. Measure and
    // draw call this one function, so a split card's height can't disagree
    // with its rows however the two sides wrap.
    struct DiffDraw {
        bool split = false;
        float gutter_w = 0.0f;
        std::vector<hanabi::diff_view::VisualRow> rows;
        std::vector<std::string> source;
        std::string title;
        // Set instead of rows when the drawn diff can't carry the patch
        // (ui/raw_patch.h): too large to build a row per line, or a
        // patch the parser couldn't read. The window the reader is on
        // lives in the app, not here, so paging doesn't re-prepare it.
        std::optional<hanabi::raw_patch::Patch> raw;
        std::string rawKey;
        std::string rawReason;
    };
    static constexpr std::size_t kRawPage = 24;
    static constexpr float kRawReasonH = 20.0f;
    static hanabi::raw_patch::Window diff_raw_window(const DiffDraw& d) {
        AppComponent* app = app_singleton();
        std::size_t offset = 0;
        if (app != nullptr) {
            const auto it = app->rawPatchOffsets.find(d.rawKey);
            if (it != app->rawPatchOffsets.end()) offset = it->second;
        }
        return hanabi::raw_patch::window(d.raw ? d.raw->lines() : 0, offset,
                                         kRawPage);
    }
    // The rows a card draws and the height they stand at, for measure
    // and draw alike. A raw card adds its reason and its pager; its
    // window is the same size on every page but the last, and the pager
    // re-measures when it moves.
    static int diff_card_rows(const DiffDraw& d) {
        return d.raw ? static_cast<int>(diff_raw_window(d).count())
                     : static_cast<int>(d.rows.size());
    }
    static float diff_card_h(const DiffDraw& d, float textW) {
        return code_block_h(diff_card_rows(d), true) +
               (d.raw ? kRawReasonH +
                            raw_patch_ui::pager_h(std::max(40.0f, textW - kCodeChrome))
                      : 0.0f);
    }
    static bool diff_blue_orange() {
        return Settings::get().get_diff_colors() == "blue_orange";
    }
    static std::shared_ptr<const DiffDraw> diff_card_draw(
        const std::string& lang, const std::string& body, std::size_t from,
        float textW, std::size_t* afterOut = nullptr) {
        std::string src;
        std::size_t after = 0;
        if (!chart_fence_body(body, from, src, after)) return nullptr;
        const bool labelled = hanabi::unified_diff::is_lang(lang);
        const bool looks = hanabi::unified_diff::looks_like(src);
        if (!labelled && !(lang.empty() && looks)) return nullptr;
        // A patch past the native budget shows as itself, paged, even
        // with diff cards off: cards off asks for plain code, and a
        // plain block of twelve thousand rows is the hang the fallback
        // exists to prevent. A small patch the parser can't read only
        // falls back where a card was promised; with cards off it's
        // already the plain block the reader asked for.
        const bool tooBig = hanabi::raw_patch::shape_of(src).too_big();
        const bool raw = tooBig || !looks;
        if (!tooBig && !Settings::get().get_diff_cards()) return nullptr;
        const bool split = Settings::get().get_diff_layout() == "split";
        const bool hide = Settings::get().get_diff_hide_whitespace();
        const bool wrap = !(app_singleton() && !app_singleton()->wrapCodeLines);
        const float inner = std::max(40.0f, textW - kCodeChrome);
        // Pairing a run is real work and the draw asks every frame. The
        // source plus everything that can move a row is the whole key, so
        // an entry can't go stale when a setting flips.
        // A raw patch doesn't wrap or pair, so width and the diff
        // settings can't move its lines; its key is the patch alone,
        // fingerprinted rather than copied whole every frame.
        const std::string key =
            raw ? "raw/" + hanabi::raw_patch::fingerprint(src)
                : std::to_string(static_cast<int>(inner)) + "/" +
                      std::to_string(static_cast<int>(mono_char_w() * 100.0f)) +
                      (split ? "/split" : "/stacked") + (hide ? "/hide" : "") +
                      (wrap ? "/wrap\n" : "\n") + src;
        static std::unordered_map<std::string, std::shared_ptr<const DiffDraw>> memo;
        static std::deque<std::string> order;
        if (afterOut) *afterOut = after;
        if (const auto it = memo.find(key); it != memo.end()) return it->second;
        auto draw = std::make_shared<DiffDraw>();
        if (raw) {
            draw->raw = hanabi::raw_patch::prepare(src);
            draw->rawKey = key;
            draw->rawReason =
                tooBig ? "Too large for the diff view, so this is the patch itself."
                       : "The diff view couldn't read this patch, so this is the patch itself.";
            // The file it names, from its first lines alone: reading
            // the whole patch for a title is the work this avoids.
            std::string path;
            for (std::size_t i = 0; i < draw->raw->lines() && i < 8 && path.empty(); ++i) {
                const std::string_view l = draw->raw->line(i);
                if (l.rfind("+++ ", 0) == 0) {
                    const std::string p =
                        hanabi::unified_diff::strip_path_prefix(l.substr(4));
                    if (!p.empty() && p != "/dev/null") path = p;
                }
            }
            draw->title = (path.empty() ? std::string("Raw patch") : path + "  \xc2\xb7  Raw patch") +
                          "  \xc2\xb7  " +
                          hanabi::raw_patch::line_count_label(draw->raw->lines());
            memo.emplace(key, draw);
            order.push_back(key);
            if (order.size() > 16) {
                memo.erase(order.front());
                order.pop_front();
            }
            return draw;
        }
        draw->split = split;
        // Tabs become two spaces before anything reads the patch, the way
        // the code block has always drawn and copied them.
        std::string expanded;
        for (const char c : src) {
            if (c == '\t') expanded += "  ";
            else expanded.push_back(c);
        }
        std::size_t at = 0;
        while (at <= expanded.size()) {
            const std::size_t nl = expanded.find('\n', at);
            draw->source.push_back(expanded.substr(
                at, (nl == std::string::npos ? expanded.size() : nl) - at));
            if (nl == std::string::npos) break;
            at = nl + 1;
        }
        const auto parse = hanabi::unified_diff::parse(expanded);
        if (!parse.ok) return nullptr;
        const auto shown = hanabi::diff_view::filter(parse.lines, hide);
        draw->title = parse.title() + "  \xc2\xb7  " +
                      hanabi::unified_diff::counts(shown.additions, shown.deletions);
        if (shown.hidden > 0)
            draw->title += "  \xc2\xb7  " + std::to_string(shown.hidden) +
                           " whitespace-only hidden";
        if (split) {
            int widest = 0;
            for (const auto& l : shown.lines)
                widest = std::max({widest, l.old_no, l.new_no});
            if (widest > 0)
                draw->gutter_w =
                    static_cast<float>(std::to_string(widest).size()) * mono_char_w() +
                    10.0f;
            const float side = std::floor((inner - 1.0f) / 2.0f);
            const auto side_cols = static_cast<std::size_t>(std::max(
                static_cast<float>(kMinCodeCols),
                std::floor((side - draw->gutter_w) / mono_char_w())));
            draw->rows = hanabi::diff_view::visual_split(shown.lines, side_cols,
                                                         code_cols(textW), wrap);
        } else {
            for (const auto& l : shown.lines) {
                const auto pieces =
                    wrap ? hanabi::code_wrap::wrap(l.text, code_cols(textW))
                         : std::vector<std::string>{l.text};
                bool first = true;
                for (const std::string& piece : pieces) {
                    hanabi::diff_view::VisualRow row;
                    row.full = true;
                    row.left = {true, l.kind, piece, 0, first};
                    draw->rows.push_back(std::move(row));
                    first = false;
                }
            }
        }
        memo.emplace(key, draw);
        order.push_back(key);
        if (order.size() > 16) {
            memo.erase(order.front());
            order.pop_front();
        }
        return draw;
    }

    static float chart_scale() {
        return std::min(2.0f, std::max(0.7f, static_cast<float>(text_zoom())));
    }
    static float chart_plot_h() { return std::round(220.0f * chart_scale()); }
    static float chart_title_h() { return std::round(caption_px(12.0f) * 1.5f); }
    static float chart_text_h() { return std::round(caption_px(10.0f) * 1.6f); }
    static constexpr float kChartGap = 6.0f;
    static constexpr float kChartPadX = 10.0f;
    static constexpr float kChartPadTop = 4.0f;
    static constexpr float kChartPadBot = 8.0f;
    static constexpr float kChartLegendGap = 12.0f;
    static constexpr float kChartLegendNumGap = 4.0f;

    // The legend: one row, as the reference's HStack -- each item the series
    // number (in its ink) and its name, the names sharing what the row has
    // left so the row never wraps. One row at any width keeps the chart's
    // height a function of the spec and the text size alone.
    struct LegendItem {
        std::size_t series = 0;
        std::string num;
        std::string name;
        float numW = 0.0f;
        float nameW = 0.0f;
    };
    static std::vector<LegendItem> chart_legend(const hanabi::chart::Spec& spec, float innerW) {
        std::vector<LegendItem> items;
        const float px = caption_px(10.0f);
        const float inset2 = 2.0f * afterhours::ui::kTextInset;
        float fixed = 0.0f;
        for (std::size_t i = 0; i < spec.series.size(); ++i) {
            LegendItem it;
            it.series = i;
            it.num = std::to_string(i + 1);
            it.name = hanabi::chart::display_label(spec.series[i].name, 48);
            it.numW = std::ceil(theme::text_px(it.num, px)) + inset2;
            it.nameW = std::ceil(theme::text_px(it.name, px)) + inset2;
            fixed += it.numW + kChartLegendNumGap + (i ? kChartLegendGap : 0.0f);
            items.push_back(std::move(it));
        }
        float names = 0.0f;
        for (const auto& it : items) names += it.nameW;
        const float room = std::max(0.0f, innerW - fixed);
        if (names > room && !items.empty()) {
            // Share the room: no name narrower than its share is cut, and
            // what it leaves goes to the longer ones.
            std::vector<float> w;
            for (const auto& it : items) w.push_back(it.nameW);
            std::vector<std::size_t> order(items.size());
            for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
            std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return w[a] < w[b]; });
            float left = room;
            std::size_t remaining = items.size();
            for (const std::size_t i : order) {
                const float share = left / static_cast<float>(remaining);
                items[i].nameW = std::floor(std::min(w[i], share));
                left -= items[i].nameW;
                --remaining;
            }
        }
        return items;
    }

    // THE height of a drawn chart, measure and draw alike.
    static float chart_block_h(const hanabi::chart::Spec& spec) {
        float h = kCodeVMarginTop + kCodeBarH + kChartPadTop;
        if (spec.title) h += chart_title_h() + kChartGap;
        h += chart_plot_h() + kChartGap;
        if (spec.xLabel || spec.yLabel) h += chart_text_h() + kChartGap;
        h += chart_text_h();  // the legend's one row
        h += kChartPadBot + kCodeVMarginBot;
        return h;
    }
    // The line that says why a chart fence did not draw, above its source.
    static float chart_reason_h(const std::string& reason, float textW) {
        return kChartPadTop + static_cast<float>(count_lines("Chart not drawn: " + reason, textW,
                                                             caption_px(12.0f))) *
                                  std::round(caption_px(12.0f) * 1.4f);
    }

    // The reference's inks, in its order, at their dark-appearance values.
    static theme::Color chart_ink(std::size_t i) {
        static const theme::Color kInks[] = {
            {10, 132, 255, 255}, {255, 159, 10, 255}, {48, 209, 88, 255},  {191, 90, 242, 255},
            {255, 69, 58, 255},  {64, 200, 224, 255}, {255, 55, 95, 255}, {94, 92, 230, 255}};
        return kInks[i % 8];
    }

    // A polyline stroked with an on/off dash, the phase carried across its
    // joints; afterhours draws only solid lines (afterhours_gaps.md #612).
    static void draw_dashed(const std::vector<afterhours::vec2>& pts, float on, float off,
                            float width, theme::Color c) {
        float phase = 0.0f;  // distance into the current on+off period
        for (std::size_t i = 1; i < pts.size(); ++i) {
            const afterhours::vec2 a = pts[i - 1], b = pts[i];
            const float dx = b.x - a.x, dy = b.y - a.y;
            const float len = std::sqrt(dx * dx + dy * dy);
            if (len <= 0.0f) continue;
            float t = 0.0f;
            while (t < len) {
                const float period = on + off;
                const float inPeriod = std::fmod(phase, period);
                const bool drawing = inPeriod < on;
                const float left = drawing ? on - inPeriod : period - inPeriod;
                const float step = std::min(left, len - t);
                if (drawing) {
                    const float t0 = t / len, t1 = (t + step) / len;
                    afterhours::draw_line_ex(afterhours::vec2{a.x + dx * t0, a.y + dy * t0},
                                             afterhours::vec2{a.x + dx * t1, a.y + dy * t1}, width, c);
                }
                t += step;
                phase += step;
            }
        }
    }

    // The plot itself: gridlines, their values, the category labels, and the
    // marks. Drawn, not laid out, from the entry the measure parsed.
    static void draw_chart_plot(const ChartEntry& e, RectangleType rc, float scale,
                                float tickPx);

    void render_chart_block(UIContext<InputAction>& ctx, Entity& parent, int id,
                            const std::shared_ptr<const ChartEntry>& entry,
                            const std::string& lang, const std::string& source,
                            float textW);

    void render_chart_reason(UIContext<InputAction>& ctx, Entity& parent, int id,
                             const std::string& reason, float textW) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label("Chart not drawn: " + reason)
                .with_size(ComponentSize{percent(1.0f), pixels(chart_reason_h(reason, textW) - kChartPadTop)})
                .with_margin(Margin{.top = pixels(kChartPadTop)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(caption_px(12.0f))
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("chart_reason"));
    }

    void render_code_block(UIContext<InputAction>& ctx, Entity& parent, int id,
                           const std::string& lang,
                           const std::vector<std::string>& lines,
                           float blockW = 0.0f,
                           const std::vector<unsigned char>* starts = nullptr,
                           const DiffDraw* diff = nullptr,
                           bool streamCaret = false);
    void render_diff_rows(UIContext<InputAction>& ctx, Entity& body,
                          const DiffDraw& diff, float innerW,
                          bool streamCaret = false);

    // "In progress / thinking" indicator: a pulsing accent dot + a muted label
    // + an elapsed timer, shown on a live assistant turn while it has no
    // words yet, and again under them while a tool runs. The label is
    // "Thinking…" or the tool the sink last reported; the dot pulse and the
    // elapsed timer are fully client-side.
    //
    // WHAT IT IS ANCHORED TO, which is the whole of its geometry: this row is
    // the PLACEHOLDER for the assistant's first line of prose. render_rich_body
    // replaces it the instant a token arrives, so anything about it that does
    // not match that line is a jump the eye catches. Two consequences, and
    // neither is a tuned constant:
    //
    //   * its height is body_text_h(1) -- one wrapped line -- not a round 24.
    //   * its content starts on the TEXT column, which is kLabelInsetX inside
    //     the bubble's own content box and not on it. kBubbleCfgPadX is
    //     deliberately 6 short of the 13px the design wants (kBubblePadX)
    //     because afterhours adds that 6 back when it draws a LABEL into an
    //     element's rect and adds nothing at all for a custom draw. So a text
    //     child of this bubble lands at 13 and a drawn child lands at 7, and
    //     the dot was drawing into the bubble's left padding: measured on the
    //     parity capture its ink ran x=372..383 where every line of assistant
    //     prose above it began at x=374. Padding here (not a margin -- a
    //     percent-sized child plus a margin is the overflow this branch just
    //     fixed one pane over) puts the row's children on the text column.
    static constexpr float kDotInk = 10.0f;    // the dot grid's own extent
    static constexpr float kDotLabelGap = 8.0f;  // dot ink -> first glyph
    static constexpr float kThinkingTimerGap = 8.0f;
    // The indicator's own parts, measured once and used twice: the hug sizes
    // the bubble from them, and the draw hands each label the width it was
    // measured at. The hug used to price the placeholder word "thinking…"
    // instead, so the bubble came out 60pt wide around 122pt of dot, label
    // and timer, and the row painted straight through its right edge.
    struct ThinkingParts {
        std::string label;
        std::string timer;
        float labelW = 0.0f;
        float timerW = 0.0f;
        float textW = 0.0f;  // the bubble text width the whole row needs
    };
    static ThinkingParts thinking_parts(AppComponent* app,
                                        const std::string& activity) {
        ThinkingParts parts;
        parts.label = activity.empty() ? "Thinking\xe2\x80\xa6" : activity;
        // Elapsed seconds since the turn began. During a headless capture the
        // clock is frozen, so this subtracts two readings of the same instant
        // and the photographed number is the one the demo asked for.
        long elapsed = 0;
        if (app && app->streamStartedAt > 0) {
            long now = static_cast<long>(capture_clock::now());
            elapsed = now - app->streamStartedAt;
            if (elapsed < 0) elapsed = 0;
        }
        parts.timer = std::to_string(elapsed) + "s";
        const float inset = 2.0f * afterhours::ui::kTextInset;
        parts.labelW =
            std::ceil(theme::text_px(parts.label, theme::type::BODY)) + inset;
        parts.timerW =
            std::ceil(theme::text_px_mono(parts.timer, theme::type::mono_points(12.0f))) + inset;
        // The row's left padding, the dot and its margin, both labels and
        // the gap between them, and the same inset the text column keeps on
        // the right of a hugged line.
        parts.textW = kLabelInsetX + kDotInk + (kDotLabelGap - kLabelInsetX) +
                      parts.labelW + kThinkingTimerGap + parts.timerW +
                      kLabelInsetX;
        return parts;
    }
    void render_thinking_indicator(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent* app,
                                   const std::string& activity = {},
                                   float topGap = 0.0f);

    // Draw one markdown heading: a leading gap, then the text row at its
    // level's size and weight in the message ink. Height comes from heading_seg_h_for
    // — the same call the measure pass makes — and is split between the two
    // elements here, so what this builds occupies exactly what was measured.
    void render_heading(UIContext<InputAction>& ctx, Entity& parent, int seg,
                        int level, std::string_view source, float blockH,
                        const std::string& findQuery, int messageIndex,
                        std::size_t findLine, float textW = 0.0f,
                        bool streamCaret = false);

    // The picture (a file on this Mac) or the chip that stands in for it --
    // never the bare alt text, which a reader could not tell from prose.
    void render_md_image(UIContext<InputAction>& ctx, Entity& parent, int id,
                         const hanabi::md_image::Image& im, float textW, float blockH);

    void render_rich_body(UIContext<InputAction>& ctx, Entity& parent,
                          const std::string& shownIn, float textW,
                          float winTop = 0.0f, float winBot = -1.0f,
                          float bodyStartY = 0.0f,
                          const std::string& findQuery = std::string(),
                          int messageIndex = -1);

    // ---- Per-message actions (hover) --------------------------------------
    // afterhours has no text selection on read-only labels (see
    // afterhours_gaps.md #36), so there is no way to drag across an answer and
    // copy it. A per-message Copy is the affordance that replaces it, painted
    // only while the pointer is over that turn and confirmed in place for a
    // moment after a click.
    //
    // It is an OVERLAY on the bubble's top-right corner, which is what the reference app
    // does (`.overlay(alignment: .topTrailing) { copyButton }`, and the button
    // carries the bubble's own fill so it masks the text it covers). It used
    // to be a reserved row UNDER every turn, and the air that row held was
    // never free: 22px plus a 2px gap on every message put 43px between two
    // turns where the reference app puts 24, so the whole transcript ran progressively
    // further down the pane than the reference with every exchange. On
    // `ref/01_home.png` that cost nothing measurable — the reference had no
    // transcript to disagree with — and on `ref/02_thread.png`, which does,
    // removing it is worth 0.62 structural points on `main`, the largest
    // single item in the region.
    //
    // Absolute, so it is skipped everywhere its size would feed into its
    // parent's and the bubble does not grow around it. Its width has to be
    // handed in as a PIXEL value: afterhours refuses percent() on an absolute
    // widget outright (`VALIDATE(false, "Absolute widgets should not use
    // Percent"`), so "as wide as the thing I am overlaying" is not sayable —
    // see afterhours_gaps.md #97.
    static constexpr float kMsgActionsH = 22.0f;

    static model::PaneState* message_action_state() {
        AppComponent* app = app_singleton();
        Pane* pane = painting_pane();
        if (app == nullptr || pane == nullptr || !pane->openSession) return nullptr;
        return &model::pane_states().touch(model::pane_key(
            pane_index(*app, *pane), pane->openSession->summary.id));
    }
    static bool recent_action(const std::string& key,
                              const std::string& recordedKey,
                              std::chrono::steady_clock::time_point at) {
        if (recordedKey != key) return false;
        return std::chrono::steady_clock::now() - at <
               std::chrono::milliseconds(1600);
    }
    static bool recently_copied(const std::string& key) {
        const model::PaneState* state = message_action_state();
        return state != nullptr &&
               recent_action(key, state->copiedMessageKey,
                             state->copiedMessageAt);
    }
    static bool recently_retried(const std::string& key) {
        const model::PaneState* state = message_action_state();
        return state != nullptr &&
               recent_action(key, state->retriedMessageKey,
                             state->retriedMessageAt);
    }
    static void record_copied(const std::string& key) {
        model::PaneState* state = message_action_state();
        if (state == nullptr) return;
        state->copiedMessageKey = key;
        state->copiedMessageAt = std::chrono::steady_clock::now();
    }
    static void record_retried(const std::string& key) {
        model::PaneState* state = message_action_state();
        if (state == nullptr) return;
        state->retriedMessageKey = key;
        state->retriedMessageAt = std::chrono::steady_clock::now();
    }
    enum class ActionIcon { Copy, Quote, Retry };

    static std::string_view icon_debug_stem(ActionIcon icon) {
        switch (icon) {
            case ActionIcon::Retry: return "msg_retry";
            case ActionIcon::Quote: return "msg_quote";
            case ActionIcon::Copy: return "msg_copy";
        }
        return "msg_copy";
    }

    static void draw_copy_action(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_rectangle_outline({cx - 4.0f, cy - 4.0f, 7.0f, 8.0f}, c);
        afterhours::draw_rectangle_outline({cx - 2.0f, cy - 2.0f, 7.0f, 8.0f}, c);
    }
    static void draw_retry_action(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_ring(cx, cy, 3.2f, 4.4f, 18, c);
        afterhours::draw_line_ex({cx + 2.0f, cy - 4.0f},
                                 {cx + 5.0f, cy - 4.0f}, 1.4f, c);
        afterhours::draw_line_ex({cx + 5.0f, cy - 4.0f},
                                 {cx + 4.0f, cy - 1.0f}, 1.4f, c);
    }
    static void draw_quote_action(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex({cx - 4.0f, cy - 1.0f},
                                 {cx + 2.0f, cy - 1.0f}, 1.4f, c);
        afterhours::draw_line_ex({cx + 2.0f, cy - 1.0f},
                                 {cx + 2.0f, cy + 4.0f}, 1.4f, c);
        afterhours::draw_line_ex({cx - 4.0f, cy - 1.0f},
                                 {cx - 1.0f, cy - 4.0f}, 1.4f, c);
        afterhours::draw_line_ex({cx - 4.0f, cy - 1.0f},
                                 {cx - 1.0f, cy + 2.0f}, 1.4f, c);
    }

    // The reserved footer under every settled bubble. Hover mounts the
    // verbs, but the row itself never appears or disappears, so a pointer
    // can't move a word. A set star stays in its own slot at rest.
    void message_actions(UIContext<InputAction>& ctx, Entity& turn, Entity& hoverTurn,
                         bool isUser, int index, const std::string& key,
                         const std::string& rawText, int64_t sentAt = 0,
                         bool retryable = false,
                         const std::string& localId = {},
                         const std::vector<api::Attachment>& attachments = {},
                         const std::string& pending = {},
                         bool live = false, float paneWidth = 100000.0f);

    // A conversational message (User / Assistant). Assistant = full-column
    // doc-feed turn (no bubble); User = compact right-aligned MUTED-GREY bubble.
    // Heights match bubble_height() exactly so virtualization spacers line up.
    static void offer_message_menu(UIContext<InputAction>& ctx, Entity& rowEnt,
                                   const api::Message& m) {
        if (!ctx.is_right_click(rowEnt.id)) return;
        AppComponent* app = app_singleton();
        Pane* pane = building_pane();
        if (app == nullptr || pane == nullptr || !pane->openSession || m.id.empty()) return;
        app->open_message_menu(pane->openSession->summary.id, m.id, ctx.mouse.pos.x,
                               ctx.mouse.pos.y);
    }

    void render_message_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app);

    void render_bubble(UIContext<InputAction>& ctx, Entity& parent, int index,
                       const api::Message& m, float paneWidth,
                       bool isLive = false,
                       AppComponent::StreamPhase streamPhase =
                           AppComponent::StreamPhase::Idle,
                       float winTop = 0.0f, float winBot = -1.0f,
                       float itemTopY = 0.0f, bool showAuthor = true);

    // A System message: a quiet, centered, muted caption — conversation
    // metadata (a session boundary / mode note), NOT a dialogue bubble.
    void render_meta_line(UIContext<InputAction>& ctx, Entity& parent,
                          int index, const api::Message& m, float paneWidth) {
        std::string txt = m.text;
        std::string age =
            show_times() ? fmtutil::relative_time(m.created_at) : std::string();
        if (!age.empty() && !txt.empty()) txt += "   \xc2\xb7   " + age;
        const float budget = paneWidth - kMetaLineCloseGutter;
        div(ctx, mk(parent, 200 + index * 10),
            ComponentConfig{}
                .with_label(hanabi::text::fit_to_width(
                    txt, budget,
                    [](const char* s) {
                        return theme::text_px(s, theme::type::SM);
                    }))
                .with_size(ComponentSize{percent(1.0f), pixels(22)})
                .with_margin(Margin{.top = pixels(8), .right = pixels(0),
                                    .bottom = pixels(8), .left = pixels(0)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_roundness(0.0f)
                .with_debug_name("meta_line"));
    }
    // ---- Tool-row metadata derivation ------------------------------------
    // api::Message now carries the real tool fields the backend supplies
    // (tool_node / tool_status / tool_duration_ms / tool_result), so the
    // renderer reads those directly — no fabricated per-message values. Counts
    // come from the real pile size (one Tool message == one call).
    static std::string format_tool_duration(int64_t durationMs) {
        if (durationMs <= 0) return "";
        long long s = durationMs / 1000;
        if (s < 1) return std::to_string(durationMs) + "ms";
        if (s < 60) return std::to_string(s) + "s";
        long long mn = s / 60;
        long long rs = s % 60;
        return rs ? (std::to_string(mn) + "m" + std::to_string(rs) + "s")
                  : (std::to_string(mn) + "m");
    }
    static std::string tool_duration(const api::Message& m) {
        return format_tool_duration(m.tool_duration_ms);
    }
    static std::string tool_node(const api::Message& m) {
        // Prefer the REAL node the backend supplied (tool input -> tool_node).
        if (!m.tool_node.empty()) return m.tool_node;
        // Back-compat: some paths embed it as a "[node] cmd" text prefix.
        if (m.text.size() > 2 && m.text.front() == '[') {
            size_t close = m.text.find(']');
            if (close != std::string::npos && close > 1)
                return m.text.substr(1, close - 1);
        }
        return "";  // unknown node -> show nothing (no fabricated cli:NNNNNN)
    }
    static std::string tool_command(const api::Message& m) {
        std::string t = redact_secrets(m.text);
        size_t nl = t.find('\n');
        if (nl != std::string::npos) t = t.substr(0, nl);
        const std::string node = tool_node(m);
        const std::string prefix = node.empty() ? "" : ("[" + node + "] ");
        if (!prefix.empty() && t.starts_with(prefix)) t.erase(0, prefix.size());
        if (t.empty()) t = !m.subtitle.empty() ? m.subtitle : std::string("tool call");
        return t;
    }
    static std::string tool_label(const api::Message& m) {
        if (const std::string line = narration_text(m); !line.empty()) return line;
        const std::string command = tool_command(m);
        std::string out;
        const std::string name = api::tool_kinds::display_name(m.subtitle);
        if (!name.empty() && name != command) out = name;
        const std::string node = tool_node(m);
        if (!node.empty()) {
            if (!out.empty()) out += "  \xc2\xb7  ";
            out += "[" + node + "]";
        }
        if (!command.empty() && command != out) {
            if (!out.empty()) out += "  \xc2\xb7  ";
            out += command;
        }
        return out;
    }
    static bool tool_failed(const api::Message& m) {
        return hanabi::tool_clock::failed(m.subtitle, m.tool_status, m.tool_result);
    }
    static bool session_running_now() {
        const Pane* pane = painting_pane();
        if (!pane || !pane->openSession) return false;
        if (pane->openSession->summary.state == api::ThreadState::Running)
            return true;
        // A turn this client is streaming is live before the catalog
        // gets around to saying so. Without this the settled rule
        // below would still a call the reader just watched start.
        const AppComponent* app = app_singleton();
        return app && app->streamActive &&
               app->streamSessionId == pane->openSession->summary.id;
    }
    static bool tool_live(const api::Message& m) {
        return tool_outcome_of(m) ==
               hanabi::status_glyph::Outcome::Running;
    }
    static std::string tool_caption(const api::Message& m) {
        if (m.tool_status == "running" && !tool_live(m))
            return "no finish recorded";
        // Fixtures and older caches may only have the row second. A settled
        // row needs no invented clock; a running one can still age from it.
        hanabi::tool_clock::Timing t;
        t.intent_ms = m.tool_intent_ms ? m.tool_intent_ms
            : (m.tool_status == "running" || !m.tool_result.empty() ? m.created_at * 1000 : 0);
        t.dispatched_ms = m.tool_dispatched_ms;
        t.detached_ms = m.tool_detached_ms;
        // Output alone doesn't settle a call. A running tool that has
        // already said something used to lose its clock entirely here,
        // because the partial result stood in for a settled stamp.
        t.settled_ms = m.tool_settled_ms ? m.tool_settled_ms
            : (m.tool_status != "running" && !m.tool_result.empty()
                   ? m.created_at * 1000
                   : 0);
        t.timeout_ms = m.tool_timeout_ms;
        t.background = m.tool_background;
        t.session_running = session_running_now();
        t.tool = m.subtitle;
        std::string c = hanabi::tool_clock::caption(t, capture_clock::now() * 1000);
        if (!c.empty()) return c;
        // A settled call says how much came back and how long it took.
        // The row used to keep only the duration and then add a red
        // "failed" beside it, which spent the slot restating the glyph.
        if (m.tool_status != "running")
            if (const std::string done = hanabi::tool_clock::settled_detail(
                    m.tool_result, m.tool_duration_ms);
                !done.empty())
                return done;
        if (!tool_duration(m).empty()) return tool_duration(m);
        return m.tool_status == "running" ? "running" : "";
    }
    static std::string pile_duration(const std::vector<api::Message>& msgs,
                                     int lo, int hi) {
        int64_t total = 0;
        for (int i = lo; i < hi; ++i)
            if (msgs[i].tool_duration_ms > 0) total += msgs[i].tool_duration_ms;
        return format_tool_duration(total);
    }
    static std::string pile_status(const std::vector<api::Message>& msgs,
                                   int lo, int hi) {
        std::string status;
        for (int i = lo; i < hi; ++i) {
            if (tool_failed(msgs[i])) return "failed";
            if (tool_live(msgs[i])) status = "running";
            else if (status.empty() && !msgs[i].tool_status.empty())
                status = msgs[i].tool_status;
        }
        return status;
    }

    static void draw_wrench(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.2f, cy + 3.2f},
                                 afterhours::vec2{cx + 1.6f, cy - 1.6f}, 1.6f,
                                 c);
        afterhours::draw_ring(cx + 2.6f, cy - 2.6f, 1.4f, 2.8f, 16, c);
    }
    static void draw_terminal(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.0f, cy - 1.5f},
                                 afterhours::vec2{cx - 1.0f, cy}, 1.3f, c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 1.0f, cy},
                                 afterhours::vec2{cx - 3.0f, cy + 1.5f}, 1.3f,
                                 c);
        afterhours::draw_line_ex(afterhours::vec2{cx + 0.5f, cy + 1.8f},
                                 afterhours::vec2{cx + 3.2f, cy + 1.8f}, 1.3f,
                                 c);
    }
    // Each tool kind's own mark, drawn from the same primitives the wrench
    // is, so a reader tells a read from a grep from a shell at a glance.
    static void draw_page(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        for (int i = -1; i <= 1; ++i) {
            const float y = cy + i * 2.6f;
            const float w = (i == 1) ? 2.2f : 3.4f;
            afterhours::draw_line_ex(afterhours::vec2{cx - 3.4f, y},
                                     afterhours::vec2{cx + w, y}, 1.3f, c);
        }
    }
    static void draw_pen(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.2f, cy + 3.2f},
                                 afterhours::vec2{cx + 2.8f, cy - 2.8f}, 1.7f,
                                 c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.4f, cy + 3.6f},
                                 afterhours::vec2{cx - 0.6f, cy + 3.6f}, 1.3f,
                                 c);
    }
    static void draw_pen_over_line(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 2.6f, cy + 1.6f},
                                 afterhours::vec2{cx + 3.0f, cy - 4.0f}, 1.6f,
                                 c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.6f, cy + 4.0f},
                                 afterhours::vec2{cx + 3.6f, cy + 4.0f}, 1.2f,
                                 c);
    }
    static void draw_magnifier(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_ring(cx - 1.0f, cy - 1.0f, 1.8f, 3.0f, 16, c);
        afterhours::draw_line_ex(afterhours::vec2{cx + 1.2f, cy + 1.2f},
                                 afterhours::vec2{cx + 3.6f, cy + 3.6f}, 1.6f,
                                 c);
    }
    static void draw_asterisk(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx, cy - 3.6f},
                                 afterhours::vec2{cx, cy + 3.6f}, 1.3f, c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.1f, cy - 1.8f},
                                 afterhours::vec2{cx + 3.1f, cy + 1.8f}, 1.3f,
                                 c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.1f, cy + 1.8f},
                                 afterhours::vec2{cx + 3.1f, cy - 1.8f}, 1.3f,
                                 c);
    }
    static void draw_globe(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_ring(cx, cy, 2.6f, 3.8f, 20, c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.6f, cy},
                                 afterhours::vec2{cx + 3.6f, cy}, 1.1f, c);
        afterhours::draw_line_ex(afterhours::vec2{cx, cy - 3.6f},
                                 afterhours::vec2{cx, cy + 3.6f}, 1.1f, c);
    }
    static void draw_agent_mark(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_ring(cx, cy - 1.4f, 1.2f, 2.4f, 14, c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.2f, cy + 3.4f},
                                 afterhours::vec2{cx + 3.2f, cy + 3.4f}, 1.4f,
                                 c);
    }
    static void draw_tool_kind(api::tool_kinds::Kind kind, RectangleType r,
                               theme::Color c) {
        using api::tool_kinds::Kind;
        switch (kind) {
            case Kind::Read: draw_page(r, c); return;
            case Kind::Write: draw_pen(r, c); return;
            case Kind::Edit: draw_pen_over_line(r, c); return;
            case Kind::Shell: draw_terminal(r, c); return;
            case Kind::Grep: draw_magnifier(r, c); return;
            case Kind::Glob: draw_asterisk(r, c); return;
            case Kind::Web: draw_globe(r, c); return;
            case Kind::SubAgent: draw_agent_mark(r, c); return;
            case Kind::Step: draw_quote(r, c); return;
            case Kind::Generic: break;
        }
        draw_wrench(r, c);
    }
    static void draw_quote(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        for (int i = -1; i <= 1; i += 2) {
            const float x = cx + i * 2.4f;
            afterhours::draw_line_ex(afterhours::vec2{x + 0.8f, cy - 2.6f},
                                     afterhours::vec2{x - 0.8f, cy + 0.6f}, 1.5f, c);
        }
    }
    static std::string narration_text(const api::Message& m) {
        if (api::tool_kinds::classify(m.subtitle) != api::tool_kinds::Kind::Step) return {};
        if (!m.tool_input.empty()) return api::tool_kinds::step_text(m.tool_input);
        std::string t = m.text;
        if (const size_t nl = t.find('\n'); nl != std::string::npos) t.resize(nl);
        if (t.empty() || t == m.subtitle || t.size() > api::tool_kinds::kStepTextCap) return {};
        return t;
    }
    static bool is_narration(const api::Message& m) { return !narration_text(m).empty(); }
    static int narration_rows(const std::vector<api::Message>& msgs, int lo, int hi) {
        int n = 0;
        for (int i = lo; i < hi; ++i)
            if (is_narration(msgs[i])) ++n;
        return n;
    }
    static void draw_check(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.0f, cy + 0.2f},
                                 afterhours::vec2{cx - 0.8f, cy + 2.6f}, 1.7f,
                                 c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 0.8f, cy + 2.6f},
                                 afterhours::vec2{cx + 3.4f, cy - 2.8f}, 1.7f,
                                 c);
    }

    // A single checkmark centered on a point (cx,cy), tinted `c`.
    static void draw_check_at(float cx, float cy, theme::Color c) {
        afterhours::draw_line_ex({cx - 3.0f, cy + 0.2f}, {cx - 0.8f, cy + 2.6f},
                                 1.5f, c);
        afterhours::draw_line_ex({cx - 0.8f, cy + 2.6f}, {cx + 3.4f, cy - 2.8f},
                                 1.5f, c);
    }

    // Local-first sync badge (messaging-style), drawn RIGHT-anchored at (rx,cy)
    // — rx is the RIGHT edge of the glyph. Gray single check = LocalOnly, gray
    // clock-ish dot = Persisting, accent DOUBLE check = Synced, amber check +
    // dot = Failed.
    static void draw_sync_check(api::SyncState st, float rx, float cy) {
        switch (st) {
            case api::SyncState::LocalOnly:
                // single gray check
                draw_check_at(rx - 4.0f, cy, theme::text_faint());
                break;
            case api::SyncState::Persisting: {
                // small gray filled dot (in-flight to the server)
                afterhours::draw_circle_v({rx - 4.0f, cy}, 2.6f,
                                          theme::text_faint());
                break;
            }
            case api::SyncState::Synced: {
                // double accent check (two overlapping checks)
                const theme::Color a = theme::status_active();
                draw_check_at(rx - 4.0f, cy, a);
                draw_check_at(rx - 8.5f, cy, a);
                break;
            }
            case api::SyncState::Failed: {
                // amber check + a small dot (held, will retry)
                const theme::Color amber = theme::tag_ready_fg();
                (void)amber;
                const theme::Color warn = theme::status_blocked();
                draw_check_at(rx - 4.0f, cy, warn);
                afterhours::draw_circle_v({rx - 11.0f, cy}, 1.4f, warn);
                break;
            }
            default:  // includes SyncState::None
                break;
        }
    }

    // ---- Tool row heights (mirror render exactly for virtualization) ------
    static constexpr float kToolRowH = hanabi::transcript::kToolHeaderH;
    static constexpr float kToolRowGap = 6.0f;
    static constexpr float kSubRowH = 22.0f;

    // ---- Diff colouring (src/util/diff.h decides WHAT a line is) ---------
    //
    // The theme's diff pair (theme.h): its status red and green by default,
    // blue and orange for a reader who picked those. Every surface that
    // colours a diff asks the same pair, so the choice can't apply to one
    // viewer and quietly miss another.
    static theme::Color diff_line_fg(hanabi::diff::LineKind kind) {
        switch (kind) {
            case hanabi::diff::LineKind::Added: return theme::diff_added(diff_blue_orange());
            case hanabi::diff::LineKind::Removed: return theme::diff_removed(diff_blue_orange());
            case hanabi::diff::LineKind::Hunk: return theme::accent();
            case hanabi::diff::LineKind::Marker: return theme::text_faint();
            case hanabi::diff::LineKind::Context: break;
        }
        return theme::text_secondary();
    }
    // The band behind a changed row. Pre-composited over the panel fill
    // because a UI rect cannot alpha-blend (afterhours gap #13): passing a
    // low-alpha token straight in paints a harsh near-opaque block.
    static std::optional<theme::Color> diff_line_bg(
        hanabi::diff::LineKind kind) {
        const auto wash = [](theme::Color c) {
            return theme::over(theme::Color{c.r, c.g, c.b, 28},
                               theme::code_bg());
        };
        switch (kind) {
            case hanabi::diff::LineKind::Added:
                return wash(theme::diff_added(diff_blue_orange()));
            case hanabi::diff::LineKind::Removed:
                return wash(theme::diff_removed(diff_blue_orange()));
            default: break;
        }
        return std::nullopt;
    }
    // The row's debug name says what the line was read as. A test can assert a
    // name; it cannot assert a colour (the harness has no colour property), so
    // the name IS how the classification is checked from outside.
    static std::string diff_line_name(hanabi::diff::LineKind kind, size_t i,
                                      const std::string& prefix = "tool_out") {
        const std::string idx = "_" + std::to_string(i);
        switch (kind) {
            case hanabi::diff::LineKind::Added: return prefix + "_add" + idx;
            case hanabi::diff::LineKind::Removed: return prefix + "_del" + idx;
            case hanabi::diff::LineKind::Hunk: return prefix + "_hunk" + idx;
            case hanabi::diff::LineKind::Marker: return prefix + "_meta" + idx;
            case hanabi::diff::LineKind::Context: break;
        }
        return prefix + "_line" + idx;
    }

    // Every call opens. Expandability used to mean "has a result", so a
    // running call got a blank chevron slot and "Waiting for the call…"
    // could never appear, because the row that needed it wouldn't open.
    // A narration step is the exception: the reference gives it no chevron.
    static bool tool_block_expandable(const api::Message& m) {
        return narration_text(m).empty();
    }
    static hanabi::status_glyph::Outcome tool_outcome_of(const api::Message& m) {
        return hanabi::status_glyph::settled_tool_outcome(
            m.tool_status, tool_failed(m), session_running_now(),
            m.tool_background);
    }
    static std::string tool_empty_note(const api::Message& m) {
        return tool_outcome_of(m) == hanabi::status_glyph::Outcome::Running
                   ? "Waiting for the call\xe2\x80\xa6"
                   : "No input or output recorded";
    }
    // The dot grid every live row shares, in the slot its outcome will
    // take. It was a breathing accent disc, which is a different
    // vocabulary from the reference's and the loudest thing in a run of
    // quiet rows.
    static void draw_streaming_dot(RectangleType r) {
        hanabi::status_glyph::draw_dot_grid(
            r.x + r.width * 0.5f, r.y + r.height * 0.5f, stamp_ink(true),
            capture_clock::anim_time(afterhours::graphics::get_time()),
            hanabi::status_mark::faces_motion().reduceMotion);
    }

    // ---- Tool fold defaults (src/ui/fold_menu.h) --------------------------
    // The mode belongs to the THREAD being rendered, so it is read off the
    // pane that is being painted rather than off the app: two panes on two
    // threads have two answers, and the composer strip's own popover (built
    // outside any pane) means the focused one.
    static hanabi::fold::Mode fold_mode() {
        const Pane* p = painting_pane();
        if (p == nullptr || !p->openSession) return hanabi::fold::kDefault;
        const std::string& id = p->openSession->summary.id;
        const Settings& s = Settings::get();
        // A choice made IN this conversation wins; with none, the Appearance
        // default decides whether the rows start open.
        if (s.has_tool_fold(id)) return hanabi::fold::from_int(s.get_tool_fold(id));
        return s.get_disclosure_chips_open() ? hanabi::fold::Mode::Expand
                                             : hanabi::fold::kDefault;
    }
    // Auto's rule: a short captured result is worth the space, a long one is a
    // log. No result at all means there is nothing to open.
    static bool auto_opens(const api::Message& m) {
        return !m.tool_result.empty() &&
               m.tool_result.size() < hanabi::fold::kAutoResultChars;
    }
    // The result Auto judges a PILE by: the first call in it that captured
    // one. `msgs[lo]` may have run silently while the call after it is the one
    // with output, and folding on that would be judging a row by a result it
    // does not have.
    static const api::Message& pile_result_row(
        const std::vector<api::Message>& msgs, int lo, int hi) {
        for (int k = lo; k < hi; ++k)
            if (!msgs[k].tool_result.empty()) return msgs[k];
        return msgs[lo];
    }
    // The ONE answer to "is this tool row open" — read by the measure pass and
    // by the draw. A second copy of this decision is precisely how a row
    // measures one height and paints another, which desyncs every
    // virtualization spacer below it.
    static bool tool_is_open(AppComponent& app, const std::string& key,
                             const api::Message& resultRow) {
        if (!key.empty() && app.collapsedPiles.count(key) != 0) return false;
        if (!key.empty() && app.expandedPiles.count(key) != 0) return true;
        switch (fold_mode()) {
            case hanabi::fold::Mode::Expand: return true;
            case hanabi::fold::Mode::Auto: return auto_opens(resultRow);
            case hanabi::fold::Mode::Fold: break;
        }
        return false;
    }
    // A click records what the reader wants for THAT row, as an override on
    // the mode — so closing one row under "Expand all" does not silently
    // demote the whole thread back to folded.
    static void tool_toggle(AppComponent& app, const std::string& key,
                            bool wasOpen, int messageIndex) {
        if (key.empty()) return;
        app.expandedPiles.erase(key);
        app.collapsedPiles.erase(key);
        if (wasOpen) app.collapsedPiles.insert(key);
        else app.expandedPiles.insert(key);
        invalidate_item_geometry(messageIndex);
    }

    // Max output lines shown when a single tool block is expanded (keeps a huge
    // dump from dominating the pane; the row stays a peek, not the full log).
    static constexpr int kToolOutLines = 16;

    // The lines the expanded panel shows — the ONE list, built once and read
    // by both the measure (tool_out_height, below) and the draw
    // (render_tool_block). It used to be two walks of the same string that
    // happened to agree: the measure counted newlines and capped the count,
    // the draw cut the string at the Nth newline and split what was left. Two
    // readings of one text is exactly how a panel ends up a row taller than
    // the space reserved for it, and every virtualization spacer below it
    // moves. Now there is nothing to disagree about — the height is this
    // vector's size, and the rows are its elements.
    static std::vector<std::string> tool_out_lines(const api::Message& m,
                                                   int cap) {
        hanabi::prof::Scope _p("text.tool_out_lines");
        std::vector<std::string> out;
        size_t start = 0;
        const std::string text = m.tool_result.substr(0, 2000);
        if (text.empty()) return out;
        while (start <= text.size() && out.size() < static_cast<size_t>(cap)) {
            const size_t nl = text.find('\n', start);
            std::string line =
                text.substr(start, (nl == std::string::npos ? text.size() : nl) -
                                       start);
            // Tabs -> 2 spaces for stable columns (same as code lines).
            for (size_t t = line.find('\t'); t != std::string::npos;
                 t = line.find('\t', t))
                line.replace(t, 1, "  ");
            out.push_back(std::move(line));
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        return out;
    }

    // Height of the expanded output panel for a single tool block (0 if not
    // The expanded output panel's own box height (0 if not expanded / no
    // output). It counts the SAME vector render_tool_block draws from, so the
    // two cannot disagree, and it asks tool_is_open so the session's fold mode
    // decides what counts as open rather than a second copy of that rule.
    float tool_out_box_h(AppComponent& app, const api::Message& m) {
        if (!tool_block_expandable(m)) return 0.0f;
        const std::string key = m.id.empty() ? "" : m.id;
        if (!tool_is_open(app, key, m)) return 0.0f;
        const std::size_t n = tool_out_lines(m, kToolOutLines).size();
        return static_cast<float>(n == 0 ? 1 : n) * code_line_pitch() +
               12.0f;  // + panel pad; an empty call still says why
    }
    // The space that panel takes in the column: its box plus its own bottom
    // margin, which the measure used to leave out (same 4px omission as
    // sub_out_height, found the same way).
    float tool_out_height(AppComponent& app, const api::Message& m) {
        const float box = tool_out_box_h(app, m);
        return box <= 0.0f ? 0.0f : 5.0f + box;
    }
    float tool_block_height(AppComponent& app, const api::Message& m) {
        hanabi::prof::Scope _p("measure.tool_block_h");
        return kToolRowH + tool_out_height(app, m) + kToolRowGap;
    }
    // Whether this row sits in a run whose header the reader opened, in
    // which case the rows indent under its rail and no second header
    // repeats what the first one said.
    static bool in_open_run(AppComponent& app, const std::vector<api::Message>& msgs, int i) {
        if (i < 0 || i >= static_cast<int>(msgs.size())) return false;
        int lo = i;
        while (lo > 0 && (msgs[lo-1].role == api::Role::Tool || is_thinking(msgs[lo-1]))) --lo;
        const auto& m = msgs[lo];
        const std::string key = !m.id.empty() ? m.id : !m.local_id.empty() ? "local:"+m.local_id : "i"+std::to_string(lo);
        return app.expandedStretches.count(key) != 0;
    }
    static std::string tool_row_key(const api::Message& m, int i) {
        return (m.id.empty() ? "tool"+std::to_string(i) : m.id) + ":row";
    }
    float tool_pile_height(AppComponent& app,
                           const std::vector<api::Message>& msgs, int lo,
                           int hi) {
        hanabi::prof::Scope _p("measure.tool_pile_h");
        const std::string key =
            msgs[lo].id.empty() ? ("pile" + std::to_string(lo)) : msgs[lo].id;
        const bool inRun = in_open_run(app, msgs, lo);
        const bool open = inRun || tool_is_open(app, key, pile_result_row(msgs, lo, hi));
        float h = inRun ? 0.0f : hanabi::transcript::kRunHeaderH;
        if (open) {
            // Its own header wants 2 before the rows. Inside an open run
            // the header or the thinking row above already paid it.
            if (!inRun) h += 2.0f;
            for (int k = lo; k < hi; ++k) {
                h += kToolRowH + (k + 1 < hi ? hanabi::transcript::kRowCardSpacing : 0.0f);
                if (tool_block_expandable(msgs[k]) && tool_is_open(app, tool_row_key(msgs[k], k), msgs[k]))
                    h += 5.0f + sub_out_box_h(msgs[k]);
            }
        }
        return h + kToolRowGap;
    }

    static void draw_tool_fail(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.0f, cy - 3.0f},
                                 afterhours::vec2{cx + 3.0f, cy + 3.0f}, 1.7f, c);
        afterhours::draw_line_ex(afterhours::vec2{cx + 3.0f, cy - 3.0f},
                                 afterhours::vec2{cx - 3.0f, cy + 3.0f}, 1.7f, c);
    }

    void tool_count_badge(UIContext<InputAction>& ctx, Entity& parent,
                          int count, float rowW) {
        constexpr float badgeW = 82.0f;
        auto badge = div(ctx, mk(parent, 31),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(badgeW), pixels(18)})
                .with_absolute_position((rowW - badgeW) * 0.5f, 5.0f)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_custom_background(theme::panel_bg())
                .with_roundness(0.5f)
                .with_debug_name("tool_count"));
        div(ctx, mk(badge.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(12), pixels(18)})
                .with_transparent_bg()
                .with_margin(Margin{.right = pixels(2)})
                .with_on_draw_fg([](RectangleType r) {
                    hanabi::icons::draw_at("layers", r.x + r.width * 0.5f,
                                           r.y + r.height * 0.5f, 11.0f,
                                           theme::text_secondary());
                })
                .with_debug_name("tool_count_icon"));
        div(ctx, mk(badge.ent(), 2),
            ComponentConfig{}
                .with_label(std::to_string(count) + " tool calls")
                .with_size(ComponentSize{children(), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::MICRO)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("tool_count_n"));
    }

    static constexpr float kToolOpenChipW = 48.0f;
    static constexpr float kToolOpenChipH = 15.0f;
    static float tool_status_width(const std::string& dur,
                                   const std::string& status,
                                   bool openChip = false) {
        float width = 0.0f;
        if (!dur.empty())
            width += std::min(240.0f, theme::text_px_mono(dur, theme::type::mono_points(10.0f)));
        if (!status.empty())
            width += (width > 0.0f ? 6.0f : 0.0f) +
                     theme::text_px_mono(status, theme::type::mono_points(10.0f));
        if (openChip)
            width += (width > 0.0f ? 6.0f : 0.0f) + kToolOpenChipW;
        return width;
    }

    // The trailing detail, which never clips: monospace, because it's
    // mostly numbers a reader compares between rows, and the Open chip
    // a finished read earns. The chip sits inside the row's own click,
    // so pressing it opens the call the way pressing the row does.
    void tool_status_cluster(UIContext<InputAction>& ctx, Entity& parent,
                             const std::string& dur,
                             const std::string& status, float rowW,
                             bool openChip = false);

    Entity& tool_row(UIContext<InputAction>& ctx, Entity& parent, int idbase,
                     float rowW, bool expandable, bool open,
                     const std::string& command, int count,
                     const std::string& dur, const std::string& status,
                     bool showCount = true,
                     api::tool_kinds::Kind kind = api::tool_kinds::Kind::Generic,
                     const api::Message* msg = nullptr);

    // A bare work header: 10pt held ink, a 10pt chevron slot, and nothing
    // behind it. The inline clock uses the same stamp as the sentence.
    Entity& run_header_row(UIContext<InputAction>& ctx, Entity& parent, int idbase,
                           float rowW, bool open, const std::string& text,
                           int64_t at = 0, bool live = false);

    // Collapsed PILE of >=2 consecutive tool messages: one dense header that
    // expands to indented nested per-node sub-rows.
    // ---- Stretches of unattended work (ui/work_stretch.h) -------------------
    static constexpr float kStretchHeadH = hanabi::transcript::kRunHeaderH + kToolRowGap;
    // An open run's header sits 2pt above its rows, not an item gap away:
    // the rows are its contents, and spending 6 there pushed the whole
    // run 4pt down the column.
    static constexpr float kStretchOpenHeadH =
        hanabi::transcript::kRunHeaderH + 2.0f;

    template <class KindAt>
    static hanabi::stretch::Facts stretch_facts(const std::vector<api::Message>& msgs, int lo,
                                                int hi, KindAt&& kind_at) {
        using K = hanabi::stretch::Kind;
        hanabi::stretch::Facts f;
        bool inRun = false;
        bool wakePending = false;
        std::int64_t oldest = 0, newest = 0;
        for (int k = lo; k < hi; ++k) {
            const api::Message& m = msgs[k];
            const K kind = kind_at(k);
            if (kind == K::Step) {
                if (!inRun) { ++f.runs; if (wakePending) { ++f.attributed_wakes; wakePending=false; } }
                inRun = true;
                if (!is_narration(m)) {
                    ++f.steps;
                    if (tool_failed(m)) ++f.errors;
                    if (m.tool_status == "cancelled" || m.tool_status == "canceled") ++f.cancelled;
                    if (m.tool_duration_ms > 0) f.active_ms += m.tool_duration_ms;
                    else if (tool_live(m) && m.tool_intent_ms > 0)
                        f.active_ms += std::max<std::int64_t>(0, capture_clock::now()*1000-m.tool_intent_ms);
                    if (m.subtitle == "wait" && tool_live(m)) {
                        const std::int64_t from = m.tool_intent_ms ? m.tool_intent_ms : m.created_at*1000;
                        if (from > 0) f.waiting_ms = capture_clock::now()*1000-from;
                    }
                }
                if (tool_live(m)) { f.streaming = true; f.has_running = true; }
            } else {
                inRun = false;
                if (kind == K::Wake) { ++f.wakes; wakePending = true; }
                if (kind == K::Thinking) {
                    ++f.steps;
                    if (m.thinking_streaming && session_running_now()) f.streaming = true;
                }
            }
            if (kind == K::Step || kind == K::Thinking || kind == K::Wake) {
                const std::int64_t started =
                    m.tool_intent_ms > 0 ? m.tool_intent_ms : m.created_at * 1000;
                if (started > 0) {
                    if (f.first_ms == 0 || started < f.first_ms) f.first_ms = started;
                    if (kind != K::Wake && started > f.last_start_ms)
                        f.last_start_ms = started;
                }
            }
            if (m.created_at > 0) {
                if (oldest == 0 || m.created_at < oldest) oldest = m.created_at;
                if (m.created_at > newest) newest = m.created_at;
            }
        }
        if (newest > oldest) f.span_ms = (newest - oldest) * 1000;
        f.now_ms = capture_clock::now() * 1000;
        // Anything after the block is a boundary, and a boundary closes
        // the header however the calls inside it ended.
        f.closed = hi < static_cast<int>(msgs.size());
        return f;
    }

    static std::string stretch_key(const std::vector<api::Message>& msgs, int lo) {
        const api::Message& m = msgs[lo];
        if (!m.id.empty()) return m.id;
        if (!m.local_id.empty()) return "local:" + m.local_id;
        return "i" + std::to_string(lo);
    }

    static void stretch_toggle(AppComponent& app, const std::string& key, bool open) {
        if (key.empty()) return;
        if (open) app.expandedStretches.erase(key);
        else app.expandedStretches.insert(key);
        ++app.stretchEpoch;
        invalidate_item_geometry();
    }

    template <class KindAt>
    void stretch_row(UIContext<InputAction>& ctx, Entity& parent, int keyIndex,
                     const std::vector<api::Message>& msgs, int lo, int hi, KindAt&& kind_at,
                     float paneWidth) {
        AppComponent* app = app_singleton();
        const std::string key = stretch_key(msgs, lo);
        const hanabi::stretch::Facts f = stretch_facts(msgs, lo, hi, kind_at);
        float rowW = paneWidth;
        auto wrap = div(ctx, mk(parent, 260 + keyIndex * 10),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rowW), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_margin(Margin{.bottom=pixels(kToolRowGap)}).with_debug_name("stretch_" + key));
        Entity& head = run_header_row(ctx, wrap.ent(), 1, rowW, false, hanabi::stretch::line(f),
                                      msgs[lo].created_at, f.streaming);
        hanabi::a11y::describe(head, {.value = hanabi::stretch::line(f),
                                      .role = hanabi::a11y::Role::Button,
                                      .expanded = false});
        head.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
        if (app && head.get<afterhours::ui::HasClickListener>().down)
            stretch_toggle(*app, key, false);
    }

    template <class KindAt>
    void stretch_head(UIContext<InputAction>& ctx, Entity& parent, int keyIndex,
                      const std::vector<api::Message>& msgs, KindAt&& kind_at, float paneWidth) {
        AppComponent* app = app_singleton();
        const int n = static_cast<int>(msgs.size());
        const hanabi::stretch::Block b = hanabi::stretch::block_at(
            static_cast<std::size_t>(keyIndex), static_cast<std::size_t>(n),
            [&](std::size_t j) { return kind_at(static_cast<int>(j)); });
        const std::string key = stretch_key(msgs, keyIndex);
        const hanabi::stretch::Facts f =
            stretch_facts(msgs, keyIndex, static_cast<int>(b.hi), kind_at);
        float rowW = paneWidth;
        auto wrap = div(ctx, mk(parent, 265 + keyIndex * 10),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rowW), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_margin(Margin{.bottom=pixels(2.0f)}).with_debug_name("stretch_open_" + key));
        Entity& head = run_header_row(ctx, wrap.ent(), 1, rowW, true, hanabi::stretch::line(f),
                                      msgs[keyIndex].created_at, f.streaming);
        hanabi::a11y::describe(head, {.value = hanabi::stretch::line(f),
                                      .role = hanabi::a11y::Role::Button,
                                      .expanded = true});
        head.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
        if (app && head.get<afterhours::ui::HasClickListener>().down)
            stretch_toggle(*app, key, true);
    }

    void tool_pile(UIContext<InputAction>& ctx, Entity& parent, int keyIndex,
                   const std::vector<api::Message>& msgs, int lo, int hi,
                   float paneWidth);

    // A pile's rows go through tool_row above. A second, denser row used
    // to live here, and keeping it let a pile drift a size below a lone
    // call without anything failing.

    // How many output lines a sub-row's detail panel shows (a peek, not a dump).
    static constexpr int kSubOutLines = 16;
    // The sub-row's lines — the same ONE list the single-tool panel uses, at
    // the sub-row's tighter cap. It was a second pair of walks over the same
    // string (count the newlines here, split them there), which is the same
    // way to be wrong the single panel had: this panel's height is mirrored in
    // tool_pile_height, so a row more than was measured moves every spacer
    // below the pile.
    static int sub_out_lines(const api::Message& m) {
        return static_cast<int>(tool_out_lines(m, kSubOutLines).size());
    }
    // The output panel's own box height (what the draw asks for).
    static float sub_out_box_h(const api::Message& m) {
        const int n = sub_out_lines(m);
        return static_cast<float>(n <= 0 ? 1 : n) * code_line_pitch() + 8.0f + 4.0f;
    }
    // The space that panel takes in the column: its box PLUS its own bottom
    // margin. Mirrored in tool_pile_height so the virtualization spacers line
    // up. The margin used to be left out, so every expanded sub-row measured
    // 4px shorter than it drew and a pile of them threw the column off by a
    // multiple of that. Found by the measure-vs-draw probe.
    static float sub_out_height(const api::Message& m) {
        const float box = sub_out_box_h(m);
        return box <= 0.0f ? 0.0f : box + kToolRowGap;
    }
    // Compact output preview under a pile sub-row: a sunken mono panel with the
    // first kSubOutLines of the captured tool_result — the "tool details".
    void tool_sub_output(UIContext<InputAction>& ctx, Entity& parent, int id,
                         const api::Message& m, float rowW);

    // ---- Spawned sub-agent inline card -----------------------------------
    // A spawn is a Tool-role message whose tool name (subtitle) marks a
    // sub-agent launch. We detect it by name so the http adapter + mock both
    // work, and render a DISTINCT inline card (sparkle + "Spawned agent" +
    // the task) at the point in the transcript where it happened (the owner: "add UI
    // for when a thing is spawned"), instead of a generic tool row.
    // ---------------- Thinking disclosure ----------------------------------
    //
    // The adapter marks a reasoning block by subtitle (journal_client.cpp:
    // "it is not the answer"), and until now the transcript rendered it as an
    // ordinary assistant bubble — so the model's private reasoning read as
    // something it said to you, at full length, above the actual reply.
    //
    // It renders folded: one quiet row saying how much reasoning there is.
    // Open it and the text appears in the same dimmed treatment. The chevron
    // is drawn rather than typed (the font has no triangles, gap #48).
    static constexpr float kThinkingRowH = hanabi::transcript::kThinkingHeaderH;
    static constexpr float kThinkingInset = 6.0f;
    static constexpr float kThinkingPadBot = 6.0f;

    static bool thinking_is_blank(const api::Message& m) {
        return hanabi::thinking_tags::is_blank(hanabi::thinking_tags::unwrap(m.text));
    }

    static bool is_thinking(const api::Message& m) {
        // The kind is the answer; the subtitle is how the adapter used to say
        // it and how the http adapter and the mock's literals still do.
        return m.kind == api::EventKind::Thinking ||
               (m.role == api::Role::Assistant && m.subtitle == "thinking");
    }

    // ---- Event rows -------------------------------------------------------
    //
    // A session emits things that are not speech: a skill loading, a node
    // attaching, a delivery the platform made, the agent's own status. They
    // are NOT painted alike, deliberately — he named them separately because
    // he wants to tell them apart, and a row that says only "something
    // happened" is the same gap as no row at all. Each carries its own word,
    // its own colour and its own shape: a one-line stamp for the facts, a
    // disclosure for a delivery (which has a body worth reading), and the
    // spawn card for a sub-agent.
    static bool is_one_line_event(const api::Message& m) {
        switch (m.kind) {
            case api::EventKind::Node:
            case api::EventKind::Skill:
            case api::EventKind::Notice:
            case api::EventKind::Status:
            case api::EventKind::Plan:
            case api::EventKind::Goal:
            case api::EventKind::ForkBoundary:
            case api::EventKind::Unsupported: return true;
            default: return false;
        }
    }
    static bool is_delivery(const api::Message& m) {
        return m.kind == api::EventKind::Delivery;
    }

    struct EventStyle {
        const char* word;
        theme::Color tint;
    };
    static EventStyle event_style(const api::Message& m) {
        switch (m.kind) {
            case api::EventKind::Node:     return {"node", theme::status_active()};
            case api::EventKind::Skill:    return {"skill", theme::link()};
            case api::EventKind::Status:   return {"status", theme::status_review()};
            case api::EventKind::Plan:     return {"plan", theme::accent()};
            case api::EventKind::Goal:     return {"goal", theme::status_active()};
            case api::EventKind::Notice: {
                // The kind says how loudly (api/notice_kinds.h): only an
                // alert wears the alarm colour, an informational notice is
                // faint, and the rest take the highlight ink. Drawing every
                // notice red made a settings note read as a failure.
                switch (api::notice_kinds::severity(
                            api::notice_kinds::from_wire(m.subtitle))) {
                    case api::notice_kinds::Severity::Alert:
                        return {"notice", theme::destructive()};
                    case api::notice_kinds::Severity::Informational:
                        return {"notice", theme::text_faint()};
                    case api::notice_kinds::Severity::Attention:
                        return {"notice", theme::warning()};
                }
                return {"notice", theme::warning()};
            }
            case api::EventKind::Delivery: return {"delivered", theme::accent()};
            case api::EventKind::Unsupported:
                return {"unknown", theme::text_faint()};
            default:                       return {"event", theme::text_faint()};
        }
    }

    // "node · attached laptop-1" — the verb and the subject, in that
    // order, because the verb is what changed and the subject is which one.
    static std::string event_line(const api::Message& m) {
        switch (m.kind) {
            case api::EventKind::Node:
                return m.text + "  " + m.subtitle;
            case api::EventKind::Skill:
                return m.subtitle;
            case api::EventKind::Status:
                return m.text.empty() ? m.subtitle : m.subtitle + "  " + m.text;
            case api::EventKind::Notice:
                // The kind's own heading, then the message (api/notice_kinds.h);
                // an unruled kind keeps the message alone.
                return api::notice_kinds::display_line(m.subtitle, m.text);
            default:
                return m.text.empty() ? m.subtitle : m.text;
        }
    }

    static constexpr float kEventRowH = 19.0f;
    static constexpr float kEventRowGap = 3.0f;
    static constexpr float kEventInset = 8.0f;

    static float event_row_height() {
        return kEventRowH + 2.0f * kEventRowGap;
    }

    // The class word in its own colour, then the fact in the body colour, as
    // ONE label. `with_styled_label` takes coloured runs and sets the label to
    // their concatenation, so the row measures, aligns and overflows like any
    // other label -- a two-child row with a fixed-width first column would
    // have to guess that width in pixels and would drift with the font.
    static std::vector<afterhours::ui::TextSpan> event_spans(
        const api::Message& m) {
        const EventStyle st = event_style(m);
        // Bare words on the field, so both runs take the held ink the
        // timestamps take. They didn't: a status row kept its filed
        // secondary and its status tint, and the canvas halo under ink
        // that quiet is most of what read as a smear.
        return {{std::string(st.word) + "   ",
                 metadata_ink(theme::color::from_color(st.tint))},
                {fmtutil::ellipsize(event_line(m), 110),
                 metadata_ink(theme::resolved().text_secondary)}};
    }

    static std::string notice_key(const api::Message& m,int i){return m.id.empty()?"n"+std::to_string(i):"n"+m.id;}
    static std::string notice_full(const api::Message& m){
        std::string t=m.text;
        if(!m.notice_info.empty()){ if(!t.empty()) t+="\n"; t+=m.notice_info; }
        return t;
    }
    static constexpr float kNoticeH = 23.0f;  // a 13pt line, 5 either side
    static float notice_height(AppComponent& app,const api::Message& m,int i,float colW){
        if(app.expandedNotices.count(notice_key(m,i))==0) return kNoticeH+6.0f;
        return kNoticeH+6.0f+rich_body_h(strip_inline_md(notice_full(m)),colW-22.0f)+22.0f;
    }
    static float ask_history_height(const api::Message& m,float colW){
        if(m.ask().action.empty()) return 32.0f+6.0f;
        float h=12.0f+16.0f;
        if(!m.text.empty()) h+=2.0f+rich_body_h(strip_inline_md(m.text),colW-24.0f);
        const std::string d=api::ask_history::detail(m.ask());
        if(!d.empty()) h+=2.0f+rich_body_h(strip_inline_md(d),colW-24.0f);
        return h+12.0f+6.0f;
    }
    void render_notice_row(UIContext<InputAction>& ctx,Entity& parent,int index,const api::Message& m,float colW);

    void render_ask_history(UIContext<InputAction>& ctx,Entity& parent,int index,const api::Message& m,float colW){
        const bool pending=m.ask().action.empty();
        auto card=div(ctx,mk(parent,3600+index*10),ComponentConfig{}
            .with_size(ComponentSize{pixels(colW),children()})
            .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.bottom=pixels(6)})
            .with_padding(pending?Padding{.top=pixels(8),.right=pixels(12),.bottom=pixels(8),.left=pixels(12)}
                                 :Padding{.top=pixels(12),.right=pixels(12),.bottom=pixels(12),.left=pixels(12)})
            .with_custom_background(theme::row_card_fill())
            .with_corner_radius(12.0f).with_debug_name("ask_history"));
        std::string head=api::ask_history::head(m.ask());
        if(!m.ask().tool.empty()) head+=" \xc2\xb7 "+m.ask().tool;
        if(m.ask().settled_at>0) head+=" \xe2\x80\x94 "+fmtutil::clock_time_12(m.ask().settled_at);
        div(ctx,mk(card.ent(),1),ComponentConfig{}.with_label(head)
            .with_size(ComponentSize{pixels(colW-24.0f),pixels(16)}).with_transparent_bg()
            .with_custom_text_color(theme::color::to_color(theme::roles().bot_ink))
            .with_font_size(caption_px(12.0f)).with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left).with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f).with_debug_name("ask_history_head"));
        if(pending)return;
        if(!m.text.empty()){
            auto b=div(ctx,mk(card.ent(),2),ComponentConfig{}.with_size(ComponentSize{pixels(colW-24.0f),children()})
                .with_flex_direction(FlexDirection::Column).with_margin(Margin{.top=pixels(2)})
                .with_transparent_bg().with_debug_name("ask_history_body"));
            render_rich_body(ctx,b.ent(),strip_inline_md(m.text),colW-24.0f);
        }
        const std::string d=api::ask_history::detail(m.ask());
        if(!d.empty()){
            auto b=div(ctx,mk(card.ent(),3),ComponentConfig{}.with_size(ComponentSize{pixels(colW-24.0f),children()})
                .with_flex_direction(FlexDirection::Column).with_margin(Margin{.top=pixels(2)})
                .with_transparent_bg().with_debug_name("ask_history_detail"));
            render_rich_body(ctx,b.ent(),strip_inline_md(d),colW-24.0f);
        }
    }

    void render_event_row(UIContext<InputAction>& ctx, Entity& parent,
                          int index, const api::Message& m, float colW) {
        if (m.kind == api::EventKind::Ask) { render_ask_history(ctx,parent,index,m,colW); return; }
        if (m.kind == api::EventKind::Notice) { render_notice_row(ctx,parent,index,m,colW); return; }
        if (m.kind == api::EventKind::ForkBoundary) {
            // A boundary, drawn as one: the compaction divider's
            // rule-label-rule, with no glyph and nothing to press. The
            // words stop where the contract does -- the row knows this
            // journal forked, not what it forked from.
            compaction_divider_row(
                ctx, parent, 3600 + index * 10,
                "Forked from another conversation", theme::text_faint(),
                colW, false, [](RectangleType) {}, "fork_boundary",
                "fork_boundary");
            return;
        }
        div(ctx, mk(parent, 3600 + index * 10),
            haloed(ComponentConfig{}
                .with_styled_label(event_spans(m))
                .with_size(ComponentSize{pixels(colW - kEventInset),
                                         pixels(kEventRowH)})
                .with_margin(Margin{.top = pixels(kEventRowGap),
                                    .bottom = pixels(kEventRowGap),
                                    .left = pixels(kEventInset)})
                .with_transparent_bg()
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                // The 110-character cap in event_spans is a character count,
                // not a width: in a narrow pane the line ran past the box and
                // the clip cut it mid-word with nothing saying so.
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("event_row")));
    }

    // A delivery has a BODY — a child's settlement, a peer session's message,
    // a subscription's payload — so it folds like reasoning does rather than
    // being ellipsized into a stamp. Its head names the source and, when the
    // wire said so, whether it actually landed.
    static std::string delivery_head(const api::Message& m) {
        std::string head = m.subtitle.empty() ? std::string("delivery")
                                              : m.subtitle;
        if (!m.tool_status.empty()) head += "  \xc2\xb7  " + m.tool_status;
        return head;
    }
    static std::string delivery_key(const api::Message& m, int index) {
        return m.id.empty() ? ("deliv" + std::to_string(index)) : ("d" + m.id);
    }
    // Measure and draw ask this one function, as they do for thinking.
    static bool delivery_is_open(AppComponent& app, const std::string& key) {
        return app.deliveryRows.is_open(
            key, Settings::get().get_deliveries_open_by_default());
    }
    static float delivery_height(AppComponent& app, const api::Message& m,
                                 int index, float colW) {
        if (!delivery_is_open(app, delivery_key(m, index)))
            return event_row_height();
        return event_row_height() +
               rich_body_h(strip_inline_md(m.text),
                           colW - kEventInset - kThinkingInset) +
               kThinkingPadBot;
    }

    void render_delivery_row(UIContext<InputAction>& ctx, Entity& parent,
                             int index, const api::Message& m,
                             AppComponent& app, float colW);

    static bool is_element(const api::Message& m) {
        return m.kind == api::EventKind::Element;
    }
    static constexpr float kElementProvenanceH = 16.0f;
    static constexpr float kElementBodyGap = 2.0f;
    static float element_text_w(float colW) {
        return colW - kEventInset - kThinkingInset;
    }
    static std::string element_body(const api::Message& m) {
        // An artifact card can arrive with a title and no words. The head
        // already says the title, so repeating it as the body made every
        // such card read its name twice.
        return m.element().projection.empty() &&
                       m.element().table_text.empty()
                   ? std::string()
                   : m.text;
    }
    // A projection-only std/Table is still a table. The server's text
    // projection omits markdown's separator row, so add that one row and
    // let the transcript table renderer do the rest. Notes and other
    // projections stay literal; export still reads the original bytes.
    static std::string element_table_markdown(const api::Message& m) {
        if (m.element().element != "std/Table") return {};
        std::vector<std::string> lines;
        std::size_t at = 0;
        const std::string body = element_body(m);
        while (at <= body.size()) {
            const std::size_t end = body.find('\n', at);
            std::string line = body.substr(at, end == std::string::npos ? std::string::npos : end - at);
            while (!line.empty() && (line.back() == ' ' || line.back() == '\r')) line.pop_back();
            const std::size_t first = line.find_first_not_of(' ');
            if (first != std::string::npos) lines.push_back(line.substr(first));
            if (end == std::string::npos) break;
            at = end + 1;
        }
        if (lines.size() < 2) return {};
        std::size_t cells = 0;
        for (const std::string& line : lines) {
            if (line.front() != '|' || line.back() != '|') return {};
            const std::size_t n = static_cast<std::size_t>(std::count(line.begin(), line.end(), '|')) - 1;
            if (n == 0 || (cells != 0 && n != cells)) return {};
            cells = n;
        }
        if (!is_table_separator(lines[1])) {
            std::string sep = "|";
            for (std::size_t i = 0; i < cells; ++i) sep += " --- |";
            lines.insert(lines.begin() + 1, sep);
        }
        std::string out;
        for (const std::string& line : lines) { if (!out.empty()) out += '\n'; out += line; }
        return out;
    }
    // The fence chart entry for an element Chart's plot, when its data
    // parsed (api/element_chart.h carried it as fence JSON).
    static std::shared_ptr<const ChartEntry> element_chart_entry(const api::Message& m) {
        if (m.element().chart_source.empty()) return nullptr;
        auto e = chart_entry(m.element().chart_source);
        return e && e->parse.ok() ? e : nullptr;
    }
    // The element renderer's host: what only the transcript owns. The
    // pieces themselves live in element_unit.cpp.
    element_ui::Host element_host(int index = -1) {
        element_ui::Host h;
        AppComponent* app = app_singleton();
        Pane* pane = painting_pane();
        if (app != nullptr) {
            h.client = app->client;
            if (pane != nullptr && pane->openSession) {
                h.session_id = pane->openSession->summary.id;
                h.session_page = model::web_url_for(app->webBaseUrl, h.session_id);
                h.origin = model::web_base_for(app->webBaseUrl);
                h.tracker_base = app->trackerBaseUrl;
                h.advertised = pane->openSession->elements_advertised;
                h.owner = api::access_is_owner(pane->openSession->access);
                h.sends = pane->openSession->element_sends;
            }
        }
        h.markdown_h = [](const std::string& text, float w) { return rich_body_h(text, w); };
        h.markdown = [this](UIContext<InputAction>& ctx, Entity& parent,
                            const std::string& text, float w) {
            render_rich_body(ctx, parent, text, w);
        };
        h.dirty = [index] { invalidate_item_geometry(index); };
        h.open_url = [](const std::string& url) { hanabi::links::open(url); };
        h.frame = pointer_state().frame;
        h.table_tools = Settings::get().get_element_table_tools();
        h.session_running = session_running_now();
        return h;
    }
    std::shared_ptr<const api::elements::CardPlan> element_plan(
        const api::Message& m, const element_ui::Host& h) {
        if (m.element().tree_json.empty()) return nullptr;
        const bool broker = h.client && h.client->supports_web_routes();
        return api::elements::plan_cache().plan(
            h.session_id, m.element().instance, m.element().revision,
            m.element().tree_json, {broker, h.owner});
    }
    float element_height(const api::Message& m, float colW) {
        // An annotated tree draws piece by piece; anything else keeps the
        // projection reading below exactly as it was.
        element_ui::Host host = element_host();
        if (const auto plan = element_plan(m, host)) {
            // A planned card is content at the transcript's own margin,
            // not an event row: the event and thinking insets together
            // hung it 14pt off the left edge while its right edge stayed.
            return element_ui::card(host, m.element(), nullptr, *plan, colW,
                                    nullptr, theme::panel_bg()) +
                   kThinkingPadBot;
        }
        float h = event_row_height() + kElementBodyGap + kThinkingPadBot;
        if (const auto ce = element_chart_entry(m)) return h + chart_block_h(*ce->parse.spec);
        if (const std::string table = element_table_markdown(m); !table.empty())
            return h + rich_body_h(table, element_text_w(colW));
        const int lines = ask_wrap_lines(element_body(m), element_text_w(colW));
        return h + (lines > 0 ? prose_h(lines) : 0.0f);
    }

    void render_element_row(UIContext<InputAction>& ctx, Entity& parent,
                            int index, const api::Message& m, float colW);

    // The fold's own comment has always said this row is "one quiet row
    // saying how much reasoning there is", and the label was the constant
    // "Thought for a moment" — the same six words above four lines of
    // reasoning and above four hundred. Six seconds of thought and six
    // minutes of it are different facts about the turn, and a reader deciding
    // whether to open the fold has nothing else to decide on.
    static std::string thinking_summary(const api::Message& m) {
        return hanabi::thinking_elapsed::summary(m.text, m.thinking_duration_ms);
    }

    // ---- The compaction divider ------------------------------------------
    // A full-width rule–label–rule at the point in the transcript where
    // earlier messages are being, or were, summarized. Two states of one row:
    // RUNNING ("Summarizing earlier messages… 3m 01s · 9.9k tokens", the
    // elapsed counted from the server's anchor) and COMPLETE ("Earlier
    // messages summarized", the summary behind the row's own disclosure).
    // The rule is drawn and the word is a real text element, for the reasons
    // run_outcome_divider gives.
    static bool is_compaction(const api::Message& m) {
        return m.kind == api::EventKind::Compaction;
    }

    static bool is_artifact(const api::Message& m) {
        return m.kind == api::EventKind::Artifact;
    }
    static constexpr float kArtifactImageMaxW = 640.0f;
    static constexpr float kArtifactImageMaxH = 420.0f;
    static constexpr float kArtifactImageGapTop = 6.0f;
    static constexpr float kArtifactImageGapBot = 6.0f;

    static float artifact_inner_width(float colW) {
        return std::max(40.0f, colW - kEventInset - kThinkingInset);
    }
    static float artifact_image_width(float colW) {
        return std::min(kArtifactImageMaxW, artifact_inner_width(colW));
    }
    static constexpr float kArtifactAudioH = 30.0f;
    static bool artifact_playable(const api::Message& m) {
        return m.artifact().is_audio() && m.artifact().fetch == api::ArtifactFetch::Ready &&
               !m.artifact().local_path.empty();
    }
    static float artifact_height(const api::Message& m, float colW) {
        float h = event_row_height();
        if (m.artifact().hidden) return h;
        if (artifact_playable(m)) return h + kArtifactAudioH + kArtifactImageGapBot;
        if (m.artifact().is_image() && !m.image_path.empty() &&
            hanabi::inline_image::available(m.image_path))
            h += kArtifactImageGapTop +
                 hanabi::inline_image::fitted_height(
                     m.image_path, artifact_image_width(colW),
                     kArtifactImageMaxH) +
                 kArtifactImageGapBot;
        return h;
    }
    void render_artifact_row(UIContext<InputAction>& ctx, Entity& parent,
                             int index, const api::Message& m,
                             AppComponent& app, float colW);
    static const char* row_zone(model::RowGeom::Kind kind) {
        switch (kind) {
            case model::RowGeom::Spawn: return "render.row.spawn";
            case model::RowGeom::ToolPile: return "render.row.tool_pile";
            case model::RowGeom::Stretch: return "render.row.stretch";
            case model::RowGeom::ToolBlock: return "render.row.tool";
            case model::RowGeom::Delivery: return "render.row.delivery";
            case model::RowGeom::Compaction: return "render.row.compaction";
            case model::RowGeom::Artifact: return "render.row.artifact";
            case model::RowGeom::Element: return "render.row.element";
            case model::RowGeom::Event: return "render.row.event";
            case model::RowGeom::RunOutcome: return "render.row.outcome";
            case model::RowGeom::Thinking: return "render.row.thinking";
            case model::RowGeom::System: return "render.row.system";
            case model::RowGeom::Bubble:
            case model::RowGeom::KindCount: break;
        }
        return "render.row.bubble";
    }
    static std::string compaction_key(const api::Message& m, int index) {
        return m.id.empty() ? ("compaction" + std::to_string(index)) : m.id;
    }
    static constexpr float kCompactionRowH = 22.0f;
    static constexpr float kCompactionGapTop = 3.0f;
    // The summary sits 12px in from the rules, as the reference's own does,
    // and breathes below so the next bubble does not sit on its last line.
    static constexpr float kCompactionSummaryInset = 12.0f;
    static constexpr float kCompactionSummaryPadBot = 6.0f;
    static constexpr float kCompactionLabelGap = 8.0f;  // rule -> label -> rule
    static constexpr float kCompactionGlyphW = 14.0f;

    static float compaction_row_height() {
        return kCompactionGapTop + kCompactionRowH;
    }
    static float compaction_summary_width(float colW) {
        return colW - kCompactionSummaryInset;
    }
    // Measured with the library's own wrapper at the width the label will be
    // drawn in, less the 10px the renderer insets text by (gap #85), so the
    // spacer the index reserves is the height the block paints.
    static float compaction_summary_height(const std::string& summary,
                                           float colW) {
        if (summary.empty()) return 0.0f;
        const auto m = afterhours::ui::measure_text_wrapped(
            summary, text_wrap_width(compaction_summary_width(colW)),
            afterhours::ui::UIComponent::DEFAULT_FONT, theme::type::XS);
        return m.height + kCompactionSummaryPadBot;
    }
    // Measure and draw read this one function, so a fold cannot desync the
    // virtualization spacers from what is painted.
    static float compaction_height(AppComponent& app, const api::Message& m,
                                   int index, float colW) {
        float h = compaction_row_height();
        if (!m.text.empty() &&
            app.expandedCompaction.count(compaction_key(m, index)) != 0)
            h += compaction_summary_height(m.text, colW);
        return h;
    }

    // The row itself: rule, [glyph] label, rule. `open` is a tri-state for the
    // glyph -- <0 none (running, or nothing to open), 0 a closed chevron,
    // 1 an open one. Returns the label group so a caller can hang a click on
    // it; the rules are slack and never a target.
    template <typename Glyph>
    static afterhours::ui::imm::ElementResult compaction_divider_row(UIContext<InputAction>& ctx,
                                                Entity& parent, int id,
                                                const std::string& label,
                                                theme::Color ink, float rowW,
                                                bool showGlyph, Glyph&& glyph,
                                                const char* debugName,
                                                const char* partPrefix = "compaction") {
        const float lw = std::min(
            std::max(12.0f, rowW - 2.0f * afterhours::ui::kTextInset -
                                (showGlyph ? kCompactionGlyphW : 0.0f) -
                                2.0f * kCompactionLabelGap),
            numeric_text::width(label, theme::type::CAPTION_PT, true));
        // The renderer insets a label kTextInset each side (gap #85, named
        // upstream in cc26cbc); the label box is sized to the words plus that
        // inset so the rules meet it at the reference's 8px gap rather than at
        // the box's dead margin.
        const float labelBoxW = lw + 2.0f * afterhours::ui::kTextInset;
        const float groupW = labelBoxW + (showGlyph ? kCompactionGlyphW : 0.0f);
        auto row = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kCompactionRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_margin(Margin{.top = pixels(kCompactionGapTop)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(debugName));
        // Explicit widths, never percent(1.0): a percent child in a NoWrap row
        // resolves against the whole ROW and shoves its siblings out (gap #53).
        float ruleW = std::max(
            0.0f, (rowW - groupW - 2.0f * kCompactionLabelGap) * 0.5f);
        const auto rule = [&](int childId) {
            div(ctx, mk(row.ent(), childId),
                ComponentConfig{}

                    .with_size(ComponentSize{pixels(ruleW),
                                             pixels(kCompactionRowH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_fg([](RectangleType r) {
                        const float cy = r.y + r.height * 0.5f;
                        afterhours::draw_line_ex(
                            afterhours::vec2{r.x, cy},
                            afterhours::vec2{r.x + r.width, cy}, 1.0f,
                            transcript_rule());
                    })
                    .with_debug_name(std::string(partPrefix) + "_rule"));
        };
        rule(1);
        auto group = div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(groupW + 2.0f * kCompactionLabelGap),
                                         pixels(kCompactionRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(std::string(partPrefix) + "_group"));
        if (showGlyph)
            div(ctx, mk(group.ent(), 1),
                ComponentConfig{}

                    .with_size(ComponentSize{pixels(kCompactionGlyphW),
                                             pixels(kCompactionRowH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_fg(std::forward<Glyph>(glyph))
                    .with_debug_name(std::string(partPrefix) + "_glyph"));
        auto labelRow = div(
            ctx, mk(group.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(labelBoxW),
                                         pixels(kCompactionRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(std::string(partPrefix) + "_label"));
        numeric_row(ctx, labelRow.ent(), label, kCompactionRowH, ink,
                    theme::type::CAPTION_PT, true, lw);
        rule(3);
        return group;
    }

    // COMPLETE: the durable marker. A click on the words opens the summary
    // that stands in for the earlier messages; the rules are not a target.
    void render_compaction_divider(UIContext<InputAction>& ctx, Entity& parent,
                                   int index, const api::Message& m,
                                   AppComponent& app, float colW);

    // RUNNING: the ephemeral, read off the worker's atomics this frame. The
    // clock is the capture clock so a frozen screenshot photographs the
    // number the fixture asked for; unpinned it is the wall clock, in whole
    // seconds, which is the resolution the label prints.
    void render_compacting_divider(UIContext<InputAction>& ctx, Entity& parent,
                                   int index,
                                   const AppComponent::TransferShared& t,
                                   float colW) {
        api::compaction::Progress p;
        p.started_at_unix_ms = t.compactStartedAtMs.load();
        p.output_tokens = t.compactOutputTokens.load();
        const int64_t nowMs = capture_clock::now() * 1000;
        const theme::Color ink = theme::accent();
        compaction_divider_row(
            ctx, parent, 3700 + index * 10 + 5,
            api::compaction::running_label(p, nowMs), ink, colW, true,
            [ink](RectangleType r) {
                // Two chevrons pointing at each other: the earlier messages
                // being pressed into a summary.
                RectangleType top{r.x, r.y + r.height * 0.5f - 6.0f, r.width, 6.0f};
                RectangleType bot{r.x, r.y + r.height * 0.5f, r.width, 6.0f};
                hanabi::glyph::chevron(top, false, ink, 2.6f);
                hanabi::glyph::chevron(bot, true, ink, 2.6f);
            },
            "compacting_divider");
    }

    static std::string thinking_key(const api::Message& m, int index) {
        return m.id.empty() ? ("think" + std::to_string(index)) : m.id;
    }
    static bool thinking_is_open(AppComponent& app, const std::string& key) {
        return app.thinkingRows.is_open(
            key, Settings::get().get_thinking_open_by_default());
    }

    // Expanded thinking isn't an answer: the reference sets it in 12pt
    // italic muted, and markdown isn't interpreted. Keep the source itself
    // and let wrapping be the only layout.
    static float thinking_body_px() { return caption_px(12.0f); }
    static float thinking_line_h() {
        return std::round(chrome_line_pt(12.0f) * static_cast<float>(text_zoom()));
    }
    static std::vector<std::string> thinking_lines(const std::string& text,
                                                    float width) {
        ItalicLine slanted(true);
        return wrapped_lines(text, width + 2.0f * afterhours::ui::kTextInset,
                             thinking_body_px());
    }
    static float thinking_body_h(const std::string& text, float width) {
        return static_cast<float>(thinking_lines(text, width).size()) *
               thinking_line_h();
    }

    // Measure and draw read this one function, so a fold cannot desync the
    // virtualization spacers from what is painted.
    float thinking_height(AppComponent& app, const api::Message& m,
                                 int index, float colW) {
        const bool inRun = renderMessages_ && in_open_run(app, *renderMessages_, index);
        const float pad = inRun ? 2.0f : kThinkingPadBot;
        if (!thinking_is_open(app, thinking_key(m, index)))
            return kThinkingRowH + pad;
        // The draw indents an open run's rows 20 and pads them 2. Measuring
        // the expanded body at the unindented width with the other pad put
        // the ledger and the paint a wrap apart.
        const float indent = inRun ? 20.0f : 0.0f;
        return kThinkingRowH + 4.0f +
               thinking_body_h(m.text, work_lane(colW) - indent - 12.0f) +
               pad;
    }
    // A thinking row still streaming. The block says so itself where the
    // wire carried it, because calls can land after an open block; the
    // last row of a live session is the other honest case, for a durable
    // row a refetch landed without the fact.
    bool thinking_live(int index) const {
        if (!session_running_now() || renderMessages_ == nullptr) return false;
        if (index >= 0 && index < static_cast<int>(renderMessages_->size()) &&
            (*renderMessages_)[static_cast<std::size_t>(index)].thinking_streaming)
            return true;
        return index == static_cast<int>(renderMessages_->size()) - 1;
    }

    void render_thinking_block(UIContext<InputAction>& ctx, Entity& parent,
                               int index, const api::Message& m,
                               AppComponent& app, float columnW);

    static bool is_spawn_tool(const api::Message& m) {
        // A spawn the FOLD recognized: three events (intent, spawned,
        // settled) already collapsed into one row carrying the child's title
        // and its outcome. That is the real thing; the tool-name list below
        // is the guess that came before it and only ever fired on the mock —
        // the tool a real session calls is `subagent__spawn`, which was not
        // in it, which is why "i dont see any subagents".
        if (m.kind == api::EventKind::SubAgent) return true;
        if (m.role != api::Role::Tool) return false;
        const std::string& n = m.subtitle;
        return n == "subagent__spawn" || n == "spawn_agent" || n == "spawn" ||
               n == "Task" || n == "task" || n == "sub_agent" ||
               n == "spawn_sub_agent";
    }
    static constexpr float kSpawnCardH = 38.0f;
    static float spawn_card_height() {
        return kSpawnCardH + kToolRowGap;
    }
    void render_spawn_card(UIContext<InputAction>& ctx, Entity& parent,
                           int index, const api::Message& m, float paneWidth);

    // A lone Tool message: one dense collapsed tool row (not expandable).
    void render_tool_block(UIContext<InputAction>& ctx, Entity& parent,
                           int index, const api::Message& m, float paneWidth);

};

// Return and any standing submission, before the loader. The loader
// appends the reader's bubble and starts the worker later in this same
// frame, and the transcript built after that already holds both.
struct SendRoutingSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (app != nullptr) MainPaneSystem::route_early_send(*app, ctx.focus_id);
    }
};

}  // namespace ecs
