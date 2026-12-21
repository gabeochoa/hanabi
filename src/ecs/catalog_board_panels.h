#pragma once

// Catch Up and Live Agents, the two boards that float.
//
// Neither is modal and neither has a backdrop: catching up happens in the
// thread the walk opens, so a panel that closed on the click that mattered
// would be the whole feature defeating itself. Afterhours has one window,
// so these can't be the reference's nonactivating panels that join other
// apps' full-screen spaces -- they're panels drawn in this window, and the
// keyboard claim is explicit state for the same reason. Opening a stop
// hands the keyboard to the thread; pressing a panel's own controls takes
// it back; a text field holding it outranks both.
//
// A panel appears only while it holds real data, which the commands check
// before opening one. Data leaving while a panel stands is a different
// sentence -- the walk ends on "You're all caught up" and Live Agents says
// nothing is running -- because closing a panel out from under a reader who
// is looking at it would read as a crash.

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "../keys.h"
#include "../ui/accessibility.h"
#include "../ui/status_mark.h"
#include "../ui/viewport.h"
#include "../util/capture_clock.h"
#include "../util/prof.h"
#include "catalog_board_ui.h"
#include "components.h"
#include "keyboard_focus.h"
#include "plain_preview.h"
#include "ui_imports.h"

namespace ecs {

struct CatalogBoardPanelsSystem : afterhours::System<UIContext<InputAction>> {
    static constexpr float kPanelW = 420.0f;
    static constexpr int kLayer = 9;

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr || (!app->boards.catchOpen && !app->boards.liveOpen))
            return;
        hanabi::prof::Scope _sys("system.catalog_boards");
        if (app->escape == EscapeIntent::CloseBoardPanel) {
            if (app->boards.catchOpen && app->boards.catchKeyboard) {
                app->boards.catchOpen = false;
                app->boards.catchKeyboard = false;
            } else {
                app->boards.liveOpen = false;
                app->boards.liveKeyboard = false;
            }
            app->escape = EscapeIntent::None;
            return;
        }
        const float sw = hanabi::viewport::width();
        const float sh = hanabi::viewport::height();
        const float w = std::min(kPanelW, std::max(280.0f, sw - 32.0f));
        const float x = std::max(8.0f, sw - w - 16.0f);
        float y = 64.0f;
        if (app->boards.catchOpen) y += render_catch_up(ctx, *app, x, y, w) + 12.0f;
        if (app->boards.liveOpen)
            render_live(ctx, *app, x, y, w, std::max(160.0f, sh - y - 16.0f));
    }

   private:

    static Entity& panel(UIContext<InputAction>& ctx, int id, float x, float y,
                         float w, float h, const char* dbg) {
        Entity& uiRoot = ui_imm::getUIRootEntity();
        auto box = div(ctx, mk(uiRoot, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(h)})
                .with_absolute_position()
                .with_translate(x, y)
                .with_custom_background(theme::header())
                .with_border(theme::hairline_on(theme::header()),
                             pixels(theme::stroke::kHairline))
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_soft_shadow(0.0f, theme::shadow::kPopover.y,
                                  theme::shadow::kPopover.radius,
                                  theme::color::to_color(
                                      theme::color::kBlack,
                                      theme::shadow::kPopover.alpha))
                .with_corner_radius(theme::radius::kPopover)
                .with_render_layer(kLayer)
                .with_debug_name(dbg));
        return box.ent();
    }

    static void head(UIContext<InputAction>& ctx, Entity& box,
                     const std::string& title, const std::string& detail,
                     float w, const std::string& dbg) {
        auto row = div(ctx, mk(box, 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(40)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(14), .right = pixels(14)})
                .with_transparent_bg()
                .with_render_layer(kLayer)
                .with_debug_name(dbg + "_head"));
        const float titleW = std::max(
            90.0f, theme::text_px(title, theme::type::HEADING) + 12.0f);
        board_ui::label(ctx, row.ent(), 1, title, titleW, 24.0f, theme::text_primary(),
              theme::type::HEADING, dbg + "_title", TextAlignment::Left, true,
              kLayer);
        if (!detail.empty())
            board_ui::label(ctx, row.ent(), 2, detail, w - 28.0f - titleW, 18.0f,
                  theme::text_faint(), theme::type::CHROME_BODY, dbg + "_detail",
                  TextAlignment::Right, false, kLayer);
    }

    static void open_thread(AppComponent& app, const std::string& id) {
        app.requestOpenTab = id;
        app.requestOpenTabKeep = true;
        app.view = SmartView::Chat;
        app.boards.catchKeyboard = false;
        app.boards.liveKeyboard = false;
    }

    float render_catch_up(UIContext<InputAction>& ctx, AppComponent& app,
                          float x, float y, float w) {
        namespace B = hanabi::boards;
        auto& boards = catalog_boards(app);
        auto owed = boards.walk.owed(boards.catchQueue);
        boards.walk.reconcile(owed);

        // The keyboard, while this panel holds it and no field does: Return
        // opens, Tab and Shift-Tab step. Escape is EscapeSystem's, resolved
        // once for the whole app rather than polled again here.
        const bool keys = boards.catchKeyboard && !any_text_field_focused() &&
                          !app.paletteOpen;
        if (keys && app.activate == ActivateIntent::BoardPanel) {
            if (const std::string id = boards.walk.read_current(owed); !id.empty())
                open_thread(app, id);
            app.activate = ActivateIntent::None;
            owed = boards.walk.owed(boards.catchQueue);
            boards.walk.reconcile(owed);
        } else if (keys && hanabi::keys::pressed(hanabi::keys::kTab) &&
                   !hanabi::keys::cmd_down() && !hanabi::keys::ctrl_down() &&
                   !hanabi::keys::option_down()) {
            if (hanabi::keys::shift_down()) boards.walk.back(owed);
            else boards.walk.next(owed);
        }

        const B::Stop* stop = boards.walk.stop(owed);
        const float h = stop != nullptr ? 196.0f : 144.0f;
        Entity& box = panel(ctx, 8700, x, y, w, h, "catch_up_panel");
        head(ctx, box, "Catch Up",
             stop != nullptr ? boards.walk.counter(owed) : "", w, "catch_up");
        auto body = div(ctx, mk(box, 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(h - 40.0f - 48.0f)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.left = pixels(14), .right = pixels(14),
                                      .top = pixels(4)})
                .with_transparent_bg()
                .with_render_layer(kLayer)
                .with_debug_name("catch_up_body"));
        if (stop == nullptr) {
            board_ui::label(ctx, body.ent(), 1, "You\xe2\x80\x99re all caught up", w - 28.0f,
                  24.0f, theme::text_primary(), theme::type::HEADING,
                  "catch_up_done", TextAlignment::Left, true, kLayer);
            board_ui::label(ctx, body.ent(), 2,
                  "Nothing is blocked, failed or waiting on you.", w - 28.0f,
                  20.0f, theme::text_faint(), theme::type::CHROME_BODY,
                  "catch_up_done_detail", TextAlignment::Left, false, kLayer);
        } else {
            const api::SessionSummary& s = *stop->row;
            const std::string age =
                model::sidebar_age(s.updated_at, capture_clock::inbox_now());
            board_ui::label(ctx, body.ent(), 1,
                  age.empty() ? stop->reason : stop->reason + "  \xc2\xb7  " + age,
                  w - 28.0f, 18.0f,
                  stop->pile == 0 ? theme::status_blocked() : theme::text_faint(),
                  theme::type::CAPTION, "catch_up_reason", TextAlignment::Left,
                  true, kLayer);
            board_ui::label(ctx, body.ent(), 2,
                  std::string(model::display_title_without_hide_prefix(s.title)),
                  w - 28.0f, 26.0f, theme::text_primary(), theme::type::HEADING,
                  "catch_up_stop_title", TextAlignment::Left, true, kLayer);
            // The agent's own headline, unless the title already is it. No
            // summary is generated for a thread that didn't write one.
            if (const std::string& headline = plain_preview(s.preview);
                !headline.empty() && headline != s.title)
                board_ui::label(ctx, body.ent(), 3, headline, w - 28.0f, 40.0f,
                      theme::text_secondary(), theme::type::CHROME_BODY,
                      "catch_up_headline", TextAlignment::Left, false, kLayer);
            hanabi::a11y::set_name(body.ent(), s.title + ", " + stop->reason,
                                   hanabi::a11y::Role::Row);
        }
        auto actions = div(ctx, mk(box, 3),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(48)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(14), .right = pixels(14)})
                .with_transparent_bg()
                .with_render_layer(kLayer)
                .with_debug_name("catch_up_actions"));
        int slot = 1;
        const auto gap = [&] {
            div(ctx, mk(actions.ent(), slot++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(8), pixels(1)})
                    .with_transparent_bg()
                    .with_debug_name("catch_up_gap"));
        };
        if (stop != nullptr) {
            if (board_ui::text_button(ctx, actions.ent(), slot++, "Open", 84.0f,
                            "catch_up_open", true, true, kLayer)) {
                if (const std::string id = boards.walk.read_current(owed);
                    !id.empty())
                    open_thread(app, id);
            }
            gap();
            if (board_ui::text_button(ctx, actions.ent(), slot++, "Back", 76.0f,
                            "catch_up_back", false, boards.walk.index > 0,
                            kLayer)) {
                boards.catchKeyboard = true;
                boards.walk.back(owed);
            }
            gap();
            if (board_ui::text_button(ctx, actions.ent(), slot++, "Next", 76.0f,
                            "catch_up_next", false, true, kLayer)) {
                boards.catchKeyboard = true;
                boards.walk.next(owed);
            }
            gap();
        }
        if (board_ui::text_button(ctx, actions.ent(), slot++, "Close", 80.0f,
                        "catch_up_close", false, true, kLayer)) {
            boards.catchOpen = false;
            boards.catchKeyboard = false;
        }
        return h;
    }

    void render_live(UIContext<InputAction>& ctx, AppComponent& app, float x,
                     float y, float w, float room) {
        namespace B = hanabi::boards;
        auto& boards = catalog_boards(app);
        constexpr float kCardH = 68.0f;
        const float listH =
            boards.live.empty()
                ? 56.0f
                : std::min(room - 40.0f - 48.0f,
                           static_cast<float>(boards.live.size()) * kCardH);
        const float h = 40.0f + std::max(56.0f, listH) + 48.0f;
        Entity& box = panel(ctx, 8710, x, y, w, h, "live_agents_panel");
        head(ctx, box, "Live Agents",
             boards.live.empty() ? "" : std::to_string(boards.live.size()), w,
             "live_agents");
        if (boards.live.empty()) {
            auto body = div(ctx, mk(box, 2),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(w), pixels(56)})
                    .with_padding(Padding{.left = pixels(14), .right = pixels(14),
                                          .top = pixels(8)})
                    .with_transparent_bg()
                    .with_render_layer(kLayer)
                    .with_debug_name("live_agents_body"));
            board_ui::label(ctx, body.ent(), 1, "No agents are running or waiting.",
                  w - 28.0f, 20.0f, theme::text_faint(),
                  theme::type::CHROME_BODY, "live_agents_empty",
                  TextAlignment::Left, false, kLayer);
        } else {
            Entity& scroll = board_ui::scroller(ctx, box, 2, w - 16.0f,
                                      std::max(56.0f, listH),
                                      "live_agents_scroll", nullptr, 0, 8.0f);
            const board_ui::Window win = board_ui::window_for(scroll, boards.live.size(), kCardH,
                                          std::max(56.0f, listH));
            board_ui::spacer(ctx, scroll, 1, win.first, kCardH, "live_agents_spacer_above");
            const std::int64_t now = capture_clock::inbox_now() * 1000;
            for (std::size_t i = win.first; i < win.last; ++i) {
                const B::LiveRow& live = boards.live[i];
                const api::SessionSummary& s = *live.row;
                const std::string dbg = "live_agent_" + s.id;
                auto card = div(ctx, mk(scroll, 100 + static_cast<int>(i - win.first)),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(w - 16.0f), pixels(kCardH)})
                        .with_flex_direction(FlexDirection::Column)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_padding(Padding{.left = pixels(8), .right = pixels(8),
                                              .top = pixels(6), .bottom = pixels(6)})
                        .with_transparent_bg()
                        .with_render_layer(kLayer)
                        .with_debug_name(dbg));
                auto titleRow = div(ctx, mk(card.ent(), 1),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(w - 32.0f), pixels(24)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_transparent_bg()
                        .with_render_layer(kLayer)
                        .with_debug_name(dbg + "_head"));
                const auto glyph = model::status_glyph(s);
                const bool failed = s.tag == api::ThreadTag::Failed || s.status == "failed";
                div(ctx, mk(titleRow.ent(), 1),
                    ComponentConfig{}
                        .with_label(" ")
                        .with_size(ComponentSize{pixels(16), pixels(18)})
                        .with_transparent_bg()
                        .with_render_layer(kLayer)
                        .with_on_draw_fg([glyph, failed](RectangleType r) {
                            hanabi::status_mark::draw(r, glyph, theme::header(), failed);
                        })
                        .with_debug_name(dbg + "_mark"));
                const float answerW = live.asking ? 92.0f : 0.0f;
                auto open = button(ctx, mk(titleRow.ent(), 2),
                    ComponentConfig{}
                        .with_label(std::string(
                            model::display_title_without_hide_prefix(s.title)))
                        .with_size(ComponentSize{
                            pixels(w - 32.0f - 16.0f - 6.0f - answerW), pixels(24)})
                        .with_margin(Margin{.left = pixels(6)})
                        .with_transparent_bg()
                        .with_custom_hover_bg(theme::hover_over(theme::header()))
                        .with_custom_text_color(theme::text_primary())
                        .with_font_size(theme::type::CHROME_BODY)
                        .with_font_weight(theme::type::EMPHASIS)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(6.0f)
                        .with_render_layer(kLayer)
                        .with_debug_name(dbg + "_open"));
                hanabi::a11y::set_name(
                    open.ent(),
                    s.title + ", " + B::status_words(s, boards.options),
                    hanabi::a11y::Role::Row);
                if (open) open_thread(app, s.id);
                // Answer only where a question is really parked. It opens
                // that thread, because the card that can answer it lives
                // there and a second answering surface would drift.
                if (live.asking &&
                    board_ui::text_button(ctx, titleRow.ent(), 3, "Answer", 84.0f,
                                dbg + "_answer", true, true, kLayer))
                    open_thread(app, s.id);
                if (const std::string& headline = plain_preview(s.preview);
                    !headline.empty() && headline != s.title)
                    board_ui::label(ctx, card.ent(), 2, headline, w - 32.0f, 18.0f,
                          theme::text_secondary(), theme::type::CHROME_BODY,
                          dbg + "_headline", TextAlignment::Left, false, kLayer);
                std::string facts = live.needs_you ? "Needs you" : "Running";
                if (const std::string ago = B::active_ago(B::clock_ms(s), now);
                    !ago.empty())
                    facts += "  \xc2\xb7  " + ago;
                board_ui::label(ctx, card.ent(), 3, facts, w - 32.0f, 16.0f,
                      live.needs_you ? theme::status_blocked()
                                     : theme::text_faint(),
                      theme::type::CAPTION, dbg + "_facts", TextAlignment::Left,
                      live.needs_you, kLayer);
            }
            board_ui::spacer(ctx, scroll, 2, boards.live.size() - win.last, kCardH,
                   "live_agents_spacer_below");
        }
        auto actions = div(ctx, mk(box, 3),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(48)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(14), .right = pixels(14)})
                .with_transparent_bg()
                .with_render_layer(kLayer)
                .with_debug_name("live_agents_actions"));
        if (board_ui::text_button(ctx, actions.ent(), 1, "Close", 80.0f,
                        "live_agents_close", false, true, kLayer)) {
            boards.liveOpen = false;
            boards.liveKeyboard = false;
        }
    }
};

}  // namespace ecs
