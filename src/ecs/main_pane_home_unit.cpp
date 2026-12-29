// The welcome pane, Home and its cards.
//
// Split out of main_pane_unit.cpp for build speed: the methods here
// are unchanged, and a one-line edit now recompiles this unit rather
// than every method the class draws with. docs/perf/BUILD_SPEED.md has
// the measurements.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "system_units.h"
#include "bidi_preview.h"
#include "main_pane_system.h"
#include "../plugins/native_plugins.h"
#include "../ui/screen_capture.h"
#include "../ui/title_emoji.h"
#include "../ui/welcome_setup.h"

namespace ecs {

void MainPaneSystem::render_welcome_pane(UIContext<InputAction>& ctx, Entity& parent,
                                         AppComponent& app, Pane& pane,
                                         float paneW, float paneH) {
    (void)pane;
    // Setup, not a tour. Four steps check the backend and its models,
    // offer the notification kinds, turn capture on with the permissions
    // it needs, and then start a thread. What each row may claim lives in
    // ui/welcome_setup.h; this draws the readings and owns the presses.
    //
    // "Start without an agent" sits in the header of every step, the
    // broken ones included. Setup that only lets you out once everything
    // works is setup that can strand somebody whose backend is down.
    namespace ws = hanabi::welcome_setup;
    auto& settings = Settings::get();
    const int at = ws::clamp_step(settings.get_welcome_setup_step());
    const bool sample = app.backend_label == "mock" ||
                        app.backendEndpointId == api::kMockEndpointId;
    const api::BackendEndpoint* endpoint =
        app.backendSettings.find(app.backendEndpointId);
    ws::Backend backend;
    backend.name = endpoint != nullptr && !endpoint->name.empty()
                       ? endpoint->name
                       : "The backend";
    backend.sample = sample;
    backend.answered = !sample && app.liveListSeen;
    backend.chat_services =
        static_cast<int>(app.backendSettings.chat_providers.size());
    if (!app.backendError.empty()) backend.error = app.backendError;
    else if (app.listState == LoadState::Error) backend.error = app.listError;

    // Ask this client for its menu once. A service connected from inside
    // setup replaces the client, so the identity is what decides whether
    // the card owes the reader another ask. Sample data is never asked:
    // its menu would dress fixtures up as an agent's models.
    if (!sample && app.client &&
        (!app.welcomeModelAsked ||
         !model::ModelMenuCache::same(
             std::weak_ptr<const api::Client>(app.client),
             app.welcomeModelAskedFor))) {
        app.welcomeModelAsked = true;
        app.welcomeModelAskedFor = app.client;
        if (app.modelMenu.request_if_stale(app.client,
                                           std::chrono::steady_clock::now())) {
            std::shared_ptr<api::Client> c = app.client;
            app.modelMenu.launched(
                c, std::async(std::launch::async, [c] { return c->model_menu(); }));
        }
    }
    ws::Models models;
    models.sample = sample;
    models.listed = app.client && app.client->supports_model_menu();
    models.loaded = app.modelMenu.loaded;
    models.error = app.modelMenu.error;
    models.chosen = settings.get_default_model();
    models.menu = &app.modelMenu.menu;

    const int notifyState = native_permission_notifications();
    const int screenState = native_permission_screen_recording();
    const int accessState = native_permission_accessibility();
    const bool captureOn = settings.get_capture_hotkey_enabled();
    const bool textOn = settings.get_capture_app_text();

    auto ground = div(ctx, mk(parent, 83),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(paneH)})
            .with_custom_background(theme::panel_bg())
            .with_roundness(0.0f)
            .with_debug_name("welcome_pane"));
    const float cardW = std::min(560.0f, std::max(240.0f, paneW - 32.0f));
    const float cardH = std::min(500.0f, std::max(360.0f, paneH - 32.0f));
    auto card = div(ctx, mk(ground.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(cardW), pixels(cardH)})
            .with_absolute_position()
            .with_translate((paneW - cardW) * 0.5f, (paneH - cardH) * 0.5f)
            .with_custom_background(theme::canvas())
            .with_border(theme::over_opacity(theme::text_secondary(),
                                             theme::canvas(), 0.14),
                         pixels(1.0f))
            .with_corner_radius(12.0f)
            .with_debug_name("welcome_card"));
    Entity& c = card.ent();
    const float pad = cardW < 420.0f ? 18.0f : 28.0f;
    const float inner = cardW - pad * 2.0f;

    struct Step { const char* icon; const char* title; const char* subtitle; };
    static constexpr std::array<Step, ws::kSteps> kStepText{{
        {"brand", "Welcome to Hanabi",
         "First, let's see what's actually connected."},
        {"bell", "Notifications",
         "A fresh install doesn't interrupt. Turn on the moments that are "
         "worth a banner, and leave the rest quiet."},
        {"panel_left", "Screenshot capture",
         "Photograph the window in front straight into the composer, with "
         "its text beside the pixels if you want it."},
        {"plus", "You're set",
         "Cmd+N starts another thread any time, and Cmd+K reaches any "
         "thread, setting or command."},
    }};
    const Step& step = kStepText[static_cast<std::size_t>(at)];

    div(ctx, mk(c, 1),
        ComponentConfig{}
            .with_label("Step " + std::to_string(at + 1) + " of " +
                        std::to_string(ws::kSteps))
            .with_size(ComponentSize{pixels(110), pixels(30)})
            .with_absolute_position().with_translate(pad, 18.0f)
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f).with_debug_name("welcome_step"));
    const float escapeW = std::min(178.0f, std::max(132.0f, inner - 116.0f));
    if (button(ctx, mk(c, 2),
               hanabi::surface::action_button(escapeW, false, 3)
                   .with_label("Start without an agent")
                   .with_size(ComponentSize{pixels(escapeW), pixels(31)})
                   .with_absolute_position()
                   .with_translate(cardW - pad - escapeW, 16.0f)
                   .with_debug_name("welcome_start_without_agent"))) {
        settings.set_seen_welcome(true);
        settings.set_welcome_setup_step(0);
        // Sample data only when nothing answered. A backend that's
        // working stays selected, because skipping setup isn't a reason
        // to disconnect it; a dead one would leave a draft that can't send.
        if (ws::start_without_needs_sample(backend))
            app.requestBackendSwitch = api::kMockEndpointId;
        else
            app.requestNewThread = true;
        return;
    }

    div(ctx, mk(c, 3),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(34), pixels(34)})
            .with_absolute_position().with_translate(pad, 62.0f)
            .with_transparent_bg().with_roundness(0.0f)
            .with_on_draw_fg([icon = step.icon](RectangleType r) {
                hanabi::icons::draw_at(icon, r.x + r.width * 0.5f,
                                       r.y + r.height * 0.5f, 30.0f,
                                       theme::accent());
            })
            .with_debug_name("welcome_mark"));
    div(ctx, mk(c, 4),
        ComponentConfig{}
            .with_label(step.title)
            .with_size(ComponentSize{pixels(inner - 46.0f), pixels(36)})
            .with_absolute_position().with_translate(pad + 46.0f, 62.0f)
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::chrome_points(21.0f))
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f).with_debug_name("welcome_title"));
    div(ctx, mk(c, 5),
        ComponentConfig{}
            .with_label(step.subtitle)
            .with_size(ComponentSize{pixels(inner), pixels(44)})
            .with_absolute_position().with_translate(pad, 104.0f)
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::BODY)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Wrap)
            .with_roundness(0.0f).with_debug_name("welcome_subtitle"));

    // One row shape for a reading and for a choice, so a toggle doesn't
    // look like a different kind of fact from the check above it. The
    // mark carries the tone in shape as well as colour.
    int rowId = 10;
    float y = 158.0f;
    const float rowsEnd = cardH - 74.0f;
    auto draw_row = [&](const ws::Row& row, const std::string& key, float wanted,
                        std::string_view action, std::string_view actionKey,
                        float actionW) -> bool {
        const float h = std::max(44.0f, std::min(wanted, rowsEnd - y));
        if (h <= 20.0f) return false;
        auto box = div(ctx, mk(c, rowId++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(inner), pixels(h)})
                .with_absolute_position().with_translate(pad, y)
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::hairline_on(theme::panel_bg_2()), pixels(1.0f))
                .with_corner_radius(10.0f)
                .with_debug_name("welcome_row_" + key));
        y += h + 10.0f;
        Entity& r = box.ent();
        const ws::Tone tone = row.tone;
        div(ctx, mk(r, 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(22), pixels(22)})
                .with_absolute_position().with_translate(14.0f, (h - 22.0f) * 0.5f)
                .with_transparent_bg().with_roundness(0.0f)
                .with_on_draw_fg([tone](RectangleType rect) {
                    const float cx = rect.x + rect.width * 0.5f;
                    const float cy = rect.y + rect.height * 0.5f;
                    if (tone == ws::Tone::Ready) {
                        afterhours::draw_circle_v({cx, cy}, 9.0f, theme::success());
                        afterhours::draw_line_ex({cx - 4.0f, cy - 0.5f},
                                                 {cx - 1.0f, cy + 3.0f}, 1.8f,
                                                 theme::canvas());
                        afterhours::draw_line_ex({cx - 1.0f, cy + 3.0f},
                                                 {cx + 4.5f, cy - 3.5f}, 1.8f,
                                                 theme::canvas());
                    } else if (tone == ws::Tone::Attention) {
                        afterhours::draw_circle_v({cx, cy}, 9.0f,
                                                  theme::destructive());
                        afterhours::draw_line_ex({cx, cy - 4.5f}, {cx, cy + 1.5f},
                                                 2.0f, theme::canvas());
                        afterhours::draw_circle_v({cx, cy + 4.5f}, 1.3f,
                                                  theme::canvas());
                    } else if (tone == ws::Tone::Waiting) {
                        afterhours::draw_circle_v({cx, cy}, 9.0f, theme::accent());
                        afterhours::draw_circle_v({cx, cy}, 3.0f, theme::canvas());
                    } else {
                        theme::Color ink = theme::text_secondary();
                        ink.a = static_cast<unsigned char>(ink.a * 0.55f);
                        afterhours::draw_circle_v({cx, cy}, 9.0f, ink);
                        afterhours::draw_line_ex({cx - 4.0f, cy}, {cx + 4.0f, cy},
                                                 2.0f, theme::canvas());
                    }
                })
                .with_debug_name("welcome_mark_" + key));
        if (inner < 380.0f) actionW = std::min(actionW, 118.0f);
        const float held = action.empty() ? 14.0f : actionW + 24.0f;
        const float textW = std::max(70.0f, inner - 48.0f - held);
        div(ctx, mk(r, 2),
            ComponentConfig{}
                .with_label(row.name)
                .with_size(ComponentSize{pixels(textW), pixels(22)})
                .with_absolute_position().with_translate(48.0f, 9.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::BODY)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("welcome_name_" + key));
        div(ctx, mk(r, 3),
            ComponentConfig{}
                .with_label(row.detail)
                .with_size(ComponentSize{pixels(textW), pixels(h - 34.0f)})
                .with_absolute_position().with_translate(48.0f, 31.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Wrap)
                .with_roundness(0.0f)
                .with_debug_name("welcome_detail_" + key));
        if (action.empty()) return false;
        return static_cast<bool>(button(
            ctx, mk(r, 4),
            hanabi::surface::action_button(actionW, false, 3)
                .with_label(std::string(action))
                .with_size(ComponentSize{pixels(actionW), pixels(31)})
                .with_absolute_position()
                .with_translate(inner - 12.0f - actionW, (h - 31.0f) * 0.5f)
                .with_debug_name(std::string(actionKey))));
    };
    auto row = [&](const ws::Row& r, const std::string& key, float h) {
        (void)draw_row(r, key, h, "", "", 0.0f);
    };
    auto note = [&](const std::string& text, const std::string& key) {
        if (rowsEnd - y < 20.0f) return;
        div(ctx, mk(c, rowId++),
            ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{pixels(inner),
                                         pixels(std::min(42.0f, rowsEnd - y))})
                .with_absolute_position().with_translate(pad, y + 2.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Wrap)
                .with_roundness(0.0f).with_debug_name(key));
        y += 46.0f;
    };
    auto choice = [&](bool on, const char* name, const std::string& detail,
                      const std::string& key) -> bool {
        return draw_row({name, detail, on ? ws::Tone::Ready : ws::Tone::Quiet},
                        key, 58.0f, on ? "Turn off" : "Turn on",
                        "welcome_" + key + "_toggle", 84.0f);
    };

    if (at == 0) {
        const bool connect = sample || !backend.answered;
        if (draw_row(ws::backend_row(backend), "backend", 90.0f,
                     connect ? "Connect a service\xe2\x80\xa6" : "Connection",
                     connect ? "welcome_connect" : "welcome_connection",
                     connect ? 156.0f : 112.0f)) {
            if (connect) {
                // The sheet Settings uses, over the card that asked for it.
                // Saving there reloads discovery, and the new client gets
                // its own model ask above.
                app.connectService.close();
                app.connectService.open = true;
                app.connectService.focusFrames = 3;
            } else {
                app.settingsPane = "connection";
                settings.set_settings_pane("connection");
                app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
                app.requestOpenTabKeep = true;
            }
        }
        if (sample) {
            row(ws::model_row(models), "models", 90.0f);
        } else if (draw_row(ws::model_row(models), "models", 90.0f, "Check again",
                            "welcome_check_again", 112.0f)) {
            app.requestListRefresh = true;
            if (app.client && app.modelMenu.request_again(app.client)) {
                std::shared_ptr<api::Client> client = app.client;
                app.modelMenu.launched(client, std::async(std::launch::async,
                    [client] { return client->model_menu(); }));
            }
        }
        note(sample ? "Threads, tabs and search all work on sample data while "
                      "you look around. Connect a service in Settings \xe2\x86\x92 "
                      "Connection whenever you're ready."
                    : "The model check reads what this backend offers; it "
                      "doesn't start anything or spend a turn.",
             "welcome_backend_note");
    } else if (at == 1) {
        const ws::Row permission =
            ws::notification_row(settings.get_notifications_enabled(), notifyState);
        if (notifyState == 2 && settings.get_notifications_enabled()) {
            if (draw_row(permission, "notifications", 72.0f, "System Settings",
                         "welcome_notifications_open", 136.0f))
                native_open_notifications_settings();
        } else {
            row(permission, "notifications", 72.0f);
        }
        // Turning a kind on turns notifications on with it. A banner kind
        // that's lit under a master switch that's off would be a lie the
        // reader only finds in Settings.
        auto kind = [&](bool on, const char* name, const char* detail,
                        const std::string& key, auto set) {
            if (choice(on, name, detail, key)) {
                set(!on);
                if (!on) settings.set_notifications_enabled(true);
            }
        };
        kind(settings.get_notify_waiting(), "Waiting on you",
             "A run asked a question and can't go on without an answer.",
             "notify_waiting",
             [&](bool v) { settings.set_notify_waiting(v); });
        kind(settings.get_notify_blocked(), "Blocked",
             "A run hit something it couldn't get past on its own.",
             "notify_blocked",
             [&](bool v) { settings.set_notify_blocked(v); });
        kind(settings.get_notify_finished(), "Finished",
             "A long run came back with the work done.", "notify_finished",
             [&](bool v) { settings.set_notify_finished(v); });
    } else if (at == 2) {
        if (choice(captureOn, "Screenshot to composer",
                   std::string(hanabi::screen_capture::kChordLabel) +
                       " photographs the front window.",
                   "capture")) {
            settings.set_capture_hotkey_enabled(!captureOn);
            native_capture_hotkey_set(!captureOn);
        }
        if (choice(textOn, "Include app text",
                   "The window's text and controls ride along too.",
                   "capture_text")) {
            settings.set_capture_app_text(!textOn);
            // The same move Settings makes: the helper now, while capture
            // is what the reader is thinking about.
            if (!textOn && accessState != 1) app.captureHelperOpen = true;
        }
        const bool needsHelper =
            (captureOn && screenState != 1) || (textOn && accessState != 1);
        if (needsHelper) {
            if (draw_row(ws::screen_row(captureOn, screenState), "screen", 66.0f,
                         "Set up capture\xe2\x80\xa6", "welcome_capture_helper",
                         140.0f))
                app.captureHelperOpen = true;
        } else {
            row(ws::screen_row(captureOn, screenState), "screen", 66.0f);
        }
        row(ws::app_text_row(textOn, accessState), "accessibility", 66.0f);
    } else {
        row(ws::backend_row(backend), "backend", 62.0f);
        row(ws::model_row(models), "models", 62.0f);
        const int kinds = (settings.get_notify_waiting() ? 1 : 0) +
                          (settings.get_notify_blocked() ? 1 : 0) +
                          (settings.get_notify_finished() ? 1 : 0);
        row(ws::notification_summary(kinds, notifyState), "notifications", 62.0f);
        row(ws::capture_summary(captureOn, textOn, screenState, accessState,
                                hanabi::screen_capture::kChordLabel),
            "capture", 62.0f);
    }

    if (cardW >= 460.0f) div(ctx, mk(c, 40),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(90), pixels(31)})
            .with_absolute_position()
            .with_translate((cardW - 90.0f) * 0.5f, cardH - 58.0f)
            .with_transparent_bg().with_roundness(0.0f)
            .with_on_draw_fg([at](RectangleType r) {
                for (int i = 0; i < ws::kSteps; ++i) {
                    theme::Color ink = theme::text_secondary();
                    ink.a = static_cast<unsigned char>(ink.a * 0.45f);
                    afterhours::draw_circle_v(
                        {r.x + r.width * 0.5f +
                             (static_cast<float>(i) - 1.5f) * 14.0f,
                         r.y + r.height * 0.5f},
                        3.0f, i == at ? theme::accent() : ink);
                }
            })
            .with_debug_name("welcome_dots"));
    if (at > 0 &&
        button(ctx, mk(c, 41),
               hanabi::surface::action_button(68.0f, false, 3)
                   .with_label("Back")
                   .with_size(ComponentSize{pixels(68), pixels(31)})
                   .with_absolute_position().with_translate(pad, cardH - 58.0f)
                   .with_debug_name("welcome_back")))
        settings.set_welcome_setup_step(at - 1);
    const bool last = at == ws::kSteps - 1;
    const float nextW = last ? 170.0f : 92.0f;
    if (button(ctx, mk(c, 42),
               hanabi::surface::action_button(nextW, true, 3)
                   .with_label(last ? "Start a conversation" : "Continue")
                   .with_size(ComponentSize{pixels(nextW), pixels(31)})
                   .with_absolute_position()
                   .with_translate(cardW - pad - nextW, cardH - 58.0f)
                   .with_debug_name(last ? "welcome_finish" : "welcome_next"))) {
        if (last) {
            settings.set_seen_welcome(true);
            settings.set_welcome_setup_step(0);
            app.requestNewThread = true;
        } else {
            settings.set_welcome_setup_step(at + 1);
        }
    }
}

void MainPaneSystem::note(UIContext<InputAction>& ctx, Entity& parent,
                 const std::string& text, float paneW, Pane& pane) {
    const float cardW = std::max(40.0f, paneW - 48.0f);
    // A multiplex cell can't hold the sentence and the button side by
    // side: the body was left 24pt wide and drew two letters a line, so
    // a refused pane said nothing a reader could use. Stack them there.
    const bool narrow = cardW < 360.0f;
    auto card = div(ctx, mk(parent, 80),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(cardW), pixels(narrow ? 212.0f : 104.0f)})
            .with_margin(Margin{.top = pixels(24), .right = pixels(24),
                                .left = pixels(24)})
            .with_padding(Padding{.top = pixels(14), .left = pixels(16),
                                  .bottom = pixels(14), .right = pixels(16)})
            .with_custom_background(hanabi::surface::destructive_surface())
            .with_border(theme::destructive(), pixels(1.0f))
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_corner_radius(hanabi::surface::kControlCorner)
            .with_debug_name("main_error"));
    div(ctx, mk(card.ent(), 1),
        ComponentConfig{}
            .with_label("Couldn\xe2\x80\x99t load this conversation")
            .with_size(ComponentSize{percent(1.0f),
                                     pixels(narrow ? 48.0f : 24.0f)})
            .with_transparent_bg()
            .with_custom_text_color(theme::destructive())
            .with_font_size(theme::type::LG)
            .with_text_overflow(TextOverflow::Wrap)
            .with_alignment(TextAlignment::Left)
            .with_debug_name("main_error_title"));
    auto details = div(ctx, mk(card.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(narrow ? 124.0f : 40.0f)})
            .with_margin(Margin{.top = pixels(6)})
            .with_flex_direction(narrow ? FlexDirection::Column : FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(narrow ? AlignItems::FlexStart : AlignItems::Center)
            .with_transparent_bg()
            .with_debug_name("main_error_details"));
    div(ctx, mk(details.ent(), 1),
        ComponentConfig{}
            .with_label(text.empty() ? "Try again in a moment." : text)
            .with_size(ComponentSize{
                pixels(std::max(24.0f, cardW - (narrow ? 32.0f : 126.0f))),
                pixels(narrow ? 84.0f : 40.0f)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_text_overflow(TextOverflow::Wrap)
            .with_alignment(TextAlignment::Left)
            .with_debug_name("main_error_body"));
    auto retry = button(ctx, mk(details.ent(), 2),
        hanabi::surface::action_button(78.0f, false, 2)
            .with_label("Try again")
            .with_margin(narrow ? Margin{.top = pixels(8)}
                                : Margin{.left = pixels(8)})
            .with_font_size(theme::type::SM)
            .with_justify_content(JustifyContent::Center)
            .with_debug_name("main_error_retry"));
    if (retry && !pane.selectedId.empty()) {
        pane.transcriptError.clear();
        pane.transcriptState = LoadState::Loading;
        pane.requestOpenId = pane.selectedId;
    }
}

float MainPaneSystem::fetch_failure_banner(
    UIContext<InputAction>& ctx, Entity& parent, Pane& pane,
    const AppComponent::TranscriptFetchFailure& failure, float paneW) {
    constexpr float kBannerH = 44.0f;
    constexpr float kBannerTop = 12.0f;
    constexpr float kRetryW = 66.0f;
    const float cardW = std::max(40.0f, paneW - 48.0f);
    const bool hasRows =
        pane.openSession && !pane.openSession->messages.empty();
    const bool pending = pane.transcriptPending || pane.diskReadPending ||
                         pane.transcriptFetchWaitsForDisk ||
                         !pane.requestOpenId.empty() ||
                         pane.loadingOlder || pane.requestLoadOlder;
    auto card = div(ctx, mk(parent, 82),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(cardW), pixels(kBannerH)})
            .with_margin(Margin{.top = pixels(kBannerTop),
                                .right = pixels(24), .left = pixels(24)})
            .with_padding(Padding{.top = pixels(8), .left = pixels(12),
                                  .bottom = pixels(8), .right = pixels(8)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_custom_background(hanabi::surface::destructive_surface())
            .with_border(theme::destructive(), pixels(1.0f))
            .with_corner_radius(hanabi::surface::kControlCorner)
            .with_debug_name("main_fetch_error"));
    auto text = div(ctx, mk(card.ent(), 1),
        ComponentConfig{}
            .with_label(hasRows ? failure.why +
                                      "  \xc2\xb7  showing the last copy hanabi saved"
                                : failure.why)
            .with_size(ComponentSize{
                pixels(std::max(24.0f, cardW - 20.0f - kRetryW - 8.0f)),
                pixels(20)})
            .with_transparent_bg()
            .with_custom_text_color(theme::destructive())
            .with_font_size(theme::type::SM)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_alignment(TextAlignment::Left)
            .with_debug_name("main_fetch_error_text"));
    hanabi::a11y::set_name(text.ent(), failure.why, hanabi::a11y::Role::Row);
    hanabi::control::State retryState;
    retryState.disabled = pending;
    auto retryCfg = hanabi::surface::action_button(kRetryW, false, 2,
                                                    retryState);
    retryCfg.with_size(ComponentSize{pixels(kRetryW), pixels(28)});
    const bool retry = button(ctx, mk(card.ent(), 2),
        retryCfg.with_label("Retry")
            .with_margin(Margin{.left = pixels(8)})
            .with_font_size(theme::type::SM)
            .with_justify_content(JustifyContent::Center)
            .with_debug_name("main_fetch_retry"));
    if (retry && !pending && !pane.selectedId.empty()) {
        if (failure.history && pane.openSession && pane.hasMoreOlder) {
            pane.requestLoadOlder = true;
        } else {
            // A fresh window may still fold to an empty tail. Let the
            // pane make its one automatic history ask again, because
            // the reader explicitly retried the open.
            pane.emptyTailHistoryId.clear();
            pane.transcriptState = LoadState::Loading;
            pane.requestOpenBypassesCache = true;
            pane.requestOpenId = pane.selectedId;
        }
    }
    return kBannerH + kBannerTop;
}

void MainPaneSystem::empty_state(UIContext<InputAction>& ctx, Entity& parent,
                        EmptyGlyph glyph, const std::string& title,
                        const std::string& detail, float paneW,
                        float paneH) {
    const char* icon = glyph == EmptyGlyph::Check    ? "check"
                       : glyph == EmptyGlyph::Star   ? "star"
                       : glyph == EmptyGlyph::Archive ? "archive"
                                                       : "layers";
    board_ui::empty_state(ctx, parent, 80, paneW, paneH - kPageHeaderH, icon,
                          title, detail, "empty_state");
}

void MainPaneSystem::home_cards(UIContext<InputAction>& ctx, Entity& wrap,
                AppComponent& app,
                const std::vector<const api::SessionSummary*>& rows,
                size_t cap, float cardW, bool emphasizeMeta, bool grouped,
                int spacerBase, int& shown, float viewH, float offsetY,
                float targetY) {
    const size_t n = std::min(rows.size(), cap);
    if (n == 0) return;
    pitches_.clear();
    pitches_.reserve(n);
    for (size_t k = 0; k < n; ++k)
        pitches_.push_back(
            digest::card_pitch(*rows[k], grouped, subScratch_));

    const float sectionY = listY_ - kListTopPad;
    for (size_t k = 0; k < n; ++k) {
        const float h = pitches_[k];
        listRows_.push_back(rows[k]->id);
        if (!app.listCursorId.empty() && rows[k]->id == app.listCursorId) {
            listCursorY_ = listY_;
            listCursorH_ = h;
        }
        list_extent(h);
    }

    const digest::CardWindow win = digest::section_window(
        static_cast<int>(n),
        [this](int k) { return pitches_[static_cast<size_t>(k)]; }, viewH,
        offsetY, targetY, sectionY);

    const int base = homeMatched_;
    homeMatched_ += static_cast<int>(n);
    if (win.built() > 0 && homeFirstBuilt_ < 0)
        homeFirstBuilt_ = base + win.first;

    card_spacer(ctx, wrap, spacerBase, win.above);
    for (int k = win.first; k < win.last; ++k)
        digest_card(ctx, wrap, ++shown, *rows[static_cast<size_t>(k)], app,
                    emphasizeMeta, cardW, grouped, false);
    card_spacer(ctx, wrap, spacerBase + 1, win.below);
}

std::string MainPaneSystem::normalize_md_lines(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    size_t i = 0;
    bool inFence = false;
    while (i <= in.size()) {
        size_t nl = in.find('\n', i);
        size_t end = (nl == std::string::npos) ? in.size() : nl;
        std::string line = in.substr(i, end - i);
        if (is_code_fence(line)) inFence = !inFence;
        if (inFence || is_code_fence(line)) {
            out += line;
            if (nl == std::string::npos) break;
            out += '\n';
            i = nl + 1;
            continue;
        }
        // leading spaces (preserve indent for nested lists)
        size_t s = 0;
        while (s < line.size() && line[s] == ' ') ++s;
        const std::string indent = line.substr(0, s);
        const std::string rest = line.substr(s);
        // bullet: "- x" / "* x" / "+ x"  (marker + at least one space)
        if (rest.size() >= 2 && (rest[0] == '-' || rest[0] == '*' ||
                                 rest[0] == '+') &&
            rest[1] == ' ') {
            line = indent + "\xe2\x80\xa2  " + rest.substr(2);
        } else if (rest == "---" || rest == "***" || rest == "___" ||
                   rest == "----" || rest == "-----") {
            // horizontal rule -> a light dashed line
            line = "\xe2\x80\x94\xe2\x80\x94\xe2\x80\x94\xe2\x80\x94"
                   "\xe2\x80\x94\xe2\x80\x94\xe2\x80\x94\xe2\x80\x94";
        }
        out += line;
        if (nl == std::string::npos) break;
        out += '\n';
        i = nl + 1;
    }
    return out;
}

void MainPaneSystem::digest_card(UIContext<InputAction>& ctx, Entity& parent, int id,
                 const api::SessionSummary& s, AppComponent& app,
                 bool emphasizeMeta, float cardWidthPx,
                 bool grouped, bool trackCursor) {
    // The card is a raised surface (panel_bg_2, one step ELEVATED above the
    // pane's panel_bg) plus a hairline border so it reads as floating above
    // the pane in BOTH modes — in light the border is what sells the lift
    // (panel_bg_2 is a hair darker than the white pane, so fill alone would
    // read recessed). Consistent 14/16 padding keeps text off the edges.
    // Compute the sub-line ONCE up front so the layout can adapt to it.
    // On a real backend a card has no rich preview, so the sub-line is just
    // a bare relative age ("1h") — putting that alone on its own row wastes
    // ~half the card and makes a preview-less list look empty (the owner: "the
    // spacing is messed up"). So: a SPARSE sub-line (short, no " · " detail —
    // essentially just an age) rides INLINE on the title row, right-aligned,
    // and the card collapses to a single tight row. A RICH sub-line (mock
    // preview, or a state+detail line) keeps the roomier two-line card.
    std::string subScratch;
    const std::string_view subLine = digest::sub_line(s, grouped, subScratch);
    const bool sparseSub = digest::sub_is_sparse(subLine);
    const float cardH = digest::card_body_height(subLine);

    // Every card in every list comes through here, so this is where the
    // keyboard cursor is both drawn and counted: the order below IS the
    // order on screen. The cursor row wears the hover surface plus an
    // accent border — a keyboard hover, reading like the mouse one.
    const bool onCursor = !app.listCursorId.empty() && s.id == app.listCursorId;
    if (trackCursor) {
        listRows_.push_back(s.id);
        if (onCursor) {
            listCursorY_ = listY_;
            listCursorH_ = digest::card_pitch(subLine);
        }
        list_extent(digest::card_pitch(subLine));
    }

    auto card = div(ctx, mk(parent, 100 + id),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(cardH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top = pixels(digest::kCardMarginTop),
                                .right = pixels(0),
                                .bottom = pixels(digest::kCardMarginBot),
                                .left = pixels(0)})
            .with_padding(Padding{.top = pixels(7), .right = pixels(16),
                                  .bottom = pixels(7), .left = pixels(16)})
            .with_custom_background(onCursor
                                        ? theme::hover_over(theme::chrome::raised())
                                        : theme::chrome::raised())
            .with_border(onCursor ? theme::accent() : theme::border_raised(),
                         pixels(1.0f))
            .with_custom_hover_bg(theme::hover_over(theme::chrome::raised()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_roundness(theme::layout::ROUNDNESS_BOX)
            .with_debug_name("digest_card"));
    if (onCursor && card.ent().has<afterhours::ui::UIComponent>()) {
        const auto rect = card.ent().get<afterhours::ui::UIComponent>().rect();
        if (rect.width > 0.0f) {
            app.listCursorRectX = rect.x;
            app.listCursorRectY = rect.y;
            app.listCursorRectW = rect.width;
            app.listCursorRectH = rect.height;
        }
    }
    card.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (card.ent().get<afterhours::ui::HasClickListener>().down)
        app.requestOpenTab = s.id;

    // The same context menu the sidebar row has, on the same state — a
    // session's menu should follow the session, and an archived thread has
    // no sidebar row left to right-click, so this is the only way back.
    // SidebarSystem draws it; it runs before this one, so the menu appears
    // on the next frame.
    if (ctx.is_right_click(card.ent().id)) {
        app.rowMenuOpen = true;
        app.rowMenuSessionId = s.id;
        app.rowMenuX = ctx.mouse.pos.x;
        app.rowMenuY = ctx.mouse.pos.y;
    }

    // Title row: name (grows) + tag chip pinned right, both vertically
    // centered. space-between pushes the chip to the trailing edge so it
    // sits consistently top-right rather than floating mid-card.
    auto top = div(ctx, mk(card.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(18)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::SpaceBetween)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("dc_top"));
    // In a grouped section the header already names (and colors) the state,
    // so we suppress the per-card chip to kill the "N identical chips" noise
    // (v5 #4). The title then gets the full card width.
    const bool hasTag = has_chip(s) && !grouped;
    // A sparse card rides its age inline on the title row (right-aligned),
    // so the title leaves room for it; otherwise the title (or title+chip)
    // owns the row and the age/preview sits on the second line.
    const float titleFrac = hasTag ? 0.78f : (sparseSub && !subLine.empty()
                                                  ? 0.82f
                                                  : 1.0f);
    // Decouple truncation from a fixed char cap: budget from the card's
    // REAL available title width so a wide card fills its line before
    // ellipsizing (defect #4). Fall back to the old 40-char cap only when
    // the caller didn't pass a width (keeps other call sites unchanged).
    const std::string& title = card_title(s.title, cardWidthPx, titleFrac);
    div(ctx, mk(top.ent(), 1),
        ComponentConfig{}
            .with_label(title)
            .with_size(ComponentSize{percent(titleFrac), pixels(18)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::TITLE)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("dc_name"));
    if (hasTag) {
        div(ctx, mk(top.ent(), 2),
            ComponentConfig{}
                .with_label(chip_label(s))
                .with_size(ComponentSize{children(), pixels(16)})
                .with_padding(Padding{.top = pixels(2), .right = pixels(7),
                                      .bottom = pixels(2),
                                      .left = pixels(7)})
                .with_custom_background(chip_bg(s))
                .with_custom_text_color(chip_fg(s))
                .with_font_size(theme::type::CHIP)
                .with_alignment(TextAlignment::Center)
                .with_roundness(theme::layout::ROUNDNESS_BADGE)
                .with_debug_name("dc_tag"));
    } else if (sparseSub && !subLine.empty()) {
        // Sparse card: the age rides here, right-aligned on the title row,
        // instead of alone on a wasted second line. Muted so the title leads.
        div(ctx, mk(top.ent(), 2),
            ComponentConfig(subLine)
                .with_size(ComponentSize{percent(0.16f), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Right)
                .with_roundness(0.0f)
                .with_debug_name("dc_age_inline"));
    }

    // Second line: only for a RICH sub-line (mock preview, or a state+detail
    // line). A sparse card already showed its age inline above, so it has no
    // second row — keeping preview-less real-backend cards tight (~34px)
    // instead of a title over a mostly-empty slab.
    if (!sparseSub) {
        const theme::Color ink = emphasizeMeta ? theme::text_primary()
                                               : theme::text_secondary();
        if (!bidi::needs_bidi(subLine)) {
            div(ctx, mk(card.ent(), 2),
                ComponentConfig(subLine)
                    .with_size(ComponentSize{percent(1.0f), pixels(16)})
                    .with_margin(Margin{.top = pixels(3), .right = pixels(0),
                                        .bottom = pixels(0), .left = pixels(0)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("dc_sub"));
        } else {
            // The library reverses every word in a label holding Arabic
            // and orders Hebrew not at all, so a mixed preview becomes a
            // row of runs in visual order instead (ecs/bidi_preview.h).
            // Each Arabic run is pure enough for the library's shaper to
            // be right about it, which is the whole trick. The row keeps
            // the label's box and clip, and the 5pt text inset becomes
            // padding so the line still starts under the title.
            auto row = div(ctx, mk(card.ent(), 2),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f), pixels(16)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_margin(Margin{.top = pixels(3), .right = pixels(0),
                                        .bottom = pixels(0), .left = pixels(0)})
                    .with_padding(Padding{.left = pixels(5)})
                    .with_transparent_bg()
                    .with_overflow(Overflow::Hidden)
                    .with_roundness(0.0f)
                    .with_debug_name("dc_sub"));
            hanabi::a11y::set_name(row.ent(), std::string(subLine),
                                   hanabi::a11y::Role::None);
            const auto& runs = bidi::preview_runs(subLine);
            // A preview can alternate direction for thousands of
            // characters and the row shows one clipped line of it, so
            // the runs past a generous screenful aren't built.
            const size_t shown = std::min<size_t>(runs.size(), 64);
            for (size_t i = 0; i < shown; ++i)
                div(ctx, mk(row.ent(), 1 + static_cast<int>(i)),
                    ComponentConfig{}
                        .with_label(runs[i].text)
                        .with_size(ComponentSize{children(), pixels(16)})
                        .with_text_inset(0.0f, 0.0f)
                        .with_transparent_bg()
                        .with_custom_text_color(ink)
                        .with_font_size(theme::type::MD)
                        .with_alignment(TextAlignment::Left)
                        .with_roundness(0.0f)
                        .with_debug_name("dc_sub_run"));
        }
    }
}

void MainPaneSystem::render_home(UIContext<InputAction>& ctx, Entity& parent,
                 AppComponent& app, float paneW, float paneH) {
    hanabi::prof::tick("home.frames");
    header(ctx, parent, "Home", "", theme::type::H1);

    // The composer is rendered ONCE at the pane level (always visible), so
    // Home just fills its content height with the digest list.
    float listH = paneH - kPageHeaderH;
    if (listH < 40.0f) listH = 40.0f;
    auto scroll = div(ctx, mk(parent, 2),
        preset::ScrollPanel()
            .with_size(ComponentSize{percent(1.0f), pixels(listH)})
            .with_custom_background(theme::chrome::content())
            .with_padding(Padding{.top = pixels(6), .right = pixels(24),
                                  .bottom = pixels(6), .left = pixels(24)})
            .with_debug_name("home_scroll"));
    // (scrollbar now drawn by afterhours)
    hanabi::apply_scroll_prefs(scroll.ent());

    // Coming back to Home keeps your place (ui/scroll_memory.h,
    // afterhours_gaps.md #163).
    keep_place(scroll.ent(), homeScroll_, 0);
    float homeViewH = 0.0f, homeOffsetY = 0.0f, homeTargetY = 0.0f;
    if (scroll.ent().has<afterhours::ui::HasScrollView>()) {
        const auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
        homeViewH = sv.viewport_or_zero().y;
        homeOffsetY = sv.scroll_offset.y;
        homeTargetY = sv.scroll_target.y;
    }
    if (homeViewH <= 0.0f) homeViewH = listH;
    homeMatched_ = 0;
    homeFirstBuilt_ = -1;

    Entity& wrap = centered_wrap(ctx, scroll.ent(), 9000, paneW - 48.0f);
    const float cardW = wrap_width(paneW);

    // COLD-CACHE LOADING STATE. On a true-cold launch (no on-disk cache yet)
    // over a slow network, the list fetch can take several seconds. Without
    // this the pane fell through to the "You're all caught up" empty state —
    // a FALSE "nothing to do" flashed for the whole fetch (the owner: slow to
    // open / looks frozen). Instead, while the list is genuinely loading and
    // we have nothing to show yet, render calm skeleton placeholder rows so
    // the app reads as "loading" rather than empty. (A WARM launch paints the
    // stale disk cache instantly, so sessions is non-empty and this is
    // skipped — this only bites the first-ever launch.)
    const bool noRows = app.catalog_size() == 0;
    if (noRows && app.listState == LoadState::Loading) {
        for (int k = 0; k < 6; ++k) skeleton_card(ctx, wrap, k);
        return;
    }
    // A list that FAILED with nothing to show is not "all caught up" --
    // that sentence was the empty state lying about an error. It says
    // what happened, in words (signed out is never a status code), and
    // offers the one move: try again (iss-xxxx).
    if (noRows && app.listState == LoadState::Error) {
        list_failure_card(ctx, wrap, app, paneW - 48.0f);
        return;
    }

    homeBuckets_.update(app.sessionCatalogRevision, app.sessions);
    const auto& waiting = homeBuckets_.waiting();
    const auto& finished = homeBuckets_.finished();
    const auto& selfRunning = homeBuckets_.running();
    const auto& recent = homeBuckets_.recent();
    const bool anyAttention =
        !waiting.empty() || !finished.empty() || !selfRunning.empty();

    int shown = 0;
    bool first = true;  // tracks the first rendered section (tighter top).
    // Every section on this pane renders at most kMaxSection cards.
    //
    // Recent has been capped since it was written, on the reasoning that a
    // huge list must not build hundreds of cards. The three attention
    // sections above it were left uncapped on the reasoning that they are
    // empty on a calm backend -- which is true of a calm backend and says
    // nothing about a busy one. At a 2020-session catalog they build 696
    // cards, four entities each, and afterhours walks all 2784 in the
    // layout and render passes of EVERY frame whether or not one of them
    // is on screen. That, and not the sidebar, is the whole of the idle
    // curve's slope (soak census, commit b39304b).
    //
    // The section HEADER still carries the true total ("Waiting on you
    // \xc2\xb7 333"), so a cap hides rows and never a number. The cap is the
    // one Recent already used, shared now so the four sections cannot
    // drift apart -- and it is provably a no-op on the twenty-session
    // fixture the suite renders, because twenty sessions cannot put
    // twenty-one rows in any one section.
    if (!waiting.empty()) {
        const bool folded = section_label(
            ctx, wrap, 1,
            "Waiting on you \xc2\xb7 " + std::to_string(waiting.size()),
            first, theme::status_blocked(), app, "waiting");
        first = false;
        // Actionable rows: emphasize the "waiting on you \xc2\xb7 8m" metadata.
        if (!folded)
            home_cards(ctx, wrap, app, waiting, kMaxSection, cardW, true,
                       true, 7100, shown, homeViewH, homeOffsetY,
                       homeTargetY);
    }
    if (!finished.empty()) {
        const bool folded = section_label(
            ctx, wrap, 900,
            "Finished since you looked \xc2\xb7 " +
                std::to_string(finished.size()),
            first, theme::tag_done_fg(), app, "finished");
        first = false;
        if (!folded)
            home_cards(ctx, wrap, app, finished, kMaxSection, cardW, false,
                       true, 7102, shown, homeViewH, homeOffsetY,
                       homeTargetY);
    }
    // Self-running work: a real section with real cards (title + relative
    // age), headed "SELF-RUNNING (N)" like the mock. Rendering the actual
    // running threads (not a lone caption) kills the old orphaned-caption
    // void (defect #14) — the count now sits ON a populated section.
    if (!selfRunning.empty()) {
        const bool folded = section_label(
            ctx, wrap, 1800,
            "Self-running \xc2\xb7 " + std::to_string(selfRunning.size()),
            first, theme::status_review(), app, "self_running");
        first = false;
        if (!folded)
            home_cards(ctx, wrap, app, selfRunning, kMaxSection, cardW,
                       false, true, 7104, shown, homeViewH, homeOffsetY,
                       homeTargetY);
    }

    if (!anyAttention && recent.empty()) {
        list_extent(260.0f);
        if (board_ui::empty_state(
                ctx, wrap, 800, cardW, 260.0f, "check",
                "You're all caught up",
                "Nothing needs you and there's no recent work to revisit. "
                "Start a conversation when the next piece of work is ready.",
                "home_empty", "New conversation"))
            app.requestNewThread = true;
    } else if (!anyAttention) {
        list_extent(2.0f + 30.0f + 6.0f);
        div(ctx, mk(wrap, 800),
            preset::EmptyStateText("You're all caught up.")
                .with_size(ComponentSize{percent(1.0f), pixels(30)})
                .with_margin(Margin{.top = pixels(2), .right = pixels(0),
                                    .bottom = pixels(6), .left = pixels(2)})
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_debug_name("home_caught_up"));
    }
    if (!recent.empty()) {
        const bool folded = section_label(ctx, wrap, 2600, "Recent", first,
                                          theme::text_faint(), app,
                                          "recent");
        constexpr size_t kMaxRecent = kMaxSection;
        if (!folded)
            home_cards(ctx, wrap, app, recent, kMaxRecent, cardW, false,
                       false, 7106, shown, homeViewH, homeOffsetY,
                       homeTargetY);
    }
    hanabi::test_hooks::card_audit_counts() = {
        shown, homeMatched_,
        homeFirstBuilt_ < 0 ? 0 : homeFirstBuilt_};
    scroll_cursor_into_view(scroll.ent(), listH);
}

bool MainPaneSystem::section_label(UIContext<InputAction>& ctx, Entity& parent,
                          int id, const std::string& text, bool first,
                          theme::Color glyphColor, AppComponent& app,
                          const std::string& shelfKey) {
    const bool collapsed = app.collapsedShelves.count(shelfKey) != 0;
    list_extent((first ? theme::chrome::SPACE_2 : theme::chrome::SPACE_6) +
                hanabi::control::kComfortableHitTarget + theme::chrome::SPACE_2);

    auto row = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{
                percent(1.0f), pixels(hanabi::control::kComfortableHitTarget)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_margin(Margin{.top = pixels(first ? theme::chrome::SPACE_2
                                                       : theme::chrome::SPACE_6),
                                .right = pixels(0),
                                .bottom = pixels(theme::chrome::SPACE_2),
                                .left = pixels(0)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_roundness(0.3f)
            .with_debug_name("home_section"));

    row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (row.ent().get<afterhours::ui::HasClickListener>().down) {
        if (collapsed) app.collapsedShelves.erase(shelfKey);
        else app.collapsedShelves.insert(shelfKey);
        Settings::get().set_shelf_collapsed(shelfKey, !collapsed);
    }
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(14), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([collapsed, glyphColor](RectangleType r) {
                hanabi::glyph::chevron(r, collapsed, glyphColor, 3.2f);
            })
            .with_debug_name("home_section_chev"));

    // Content-sized, not percent(1.0): the chevron takes 14px off the row
    // and afterhours has no flex-grow (gap #18), so a full-width label
    // overflows its parent and floods the log with wrap/overflow warnings
    // — which also costs a solve_violations pass every frame. The row
    // itself still spans the pane, so the hover band does too.
    div(ctx, mk(row.ent(), 2),
        ComponentConfig{}
            .with_label(upper(text))
            .with_size(ComponentSize{children(), pixels(20)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_faint())
            .with_font_size(theme::type::LABEL)
            .with_letter_spacing(1.0f)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("home_section_text"));

    return collapsed;
}

float MainPaneSystem::sub_agent_panel(UIContext<InputAction>& ctx, Entity& col,
                      AppComponent& app, const Pane& pane, float colWidth) {
    const auto& subs = pane.openSession->sub_agents;
    if (subs.empty()) return 0.0f;

    const size_t count = subs.size();
    int done = 0, blocked = 0;
    for (const auto& sa : subs) {
        if (sa.state == api::SubAgentState::Done) ++done;
        if (sa.state == api::SubAgentState::Blocked ||
            sa.state == api::SubAgentState::Failed)
            ++blocked;
    }
    std::string verdict = blocked ? "blocked"
                          : (done == static_cast<int>(count) ? "done"
                                                             : "running");
    const std::string key = rollup_key(app, pane);
    const bool open = app.expandedPiles.count(key) != 0;

    constexpr float kRowH = kSubAgentRowH;
    constexpr float kMargin = kSubAgentMargin;
    const float total = sub_agent_panel_height(app, pane);

    auto wrap = div(ctx, mk(col, 8000),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top = pixels(kMargin),
                                .bottom = pixels(kMargin)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("subrollup"));

    auto head = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{children(), pixels(kRowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.right = pixels(4)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_roundness(0.3f)
            .with_debug_name("subrollup_head"));
    head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (head.ent().get<afterhours::ui::HasClickListener>().down) {
        if (open) app.expandedPiles.erase(key);
        else app.expandedPiles.insert(key);
    }
    div(ctx, mk(head.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(14), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([open](RectangleType r) {
                hanabi::glyph::chevron(r, !open, theme::text_faint(), 3.2f);
            })
            .with_debug_name("subrollup_chev"));
    div(ctx, mk(head.ent(), 2),
        ComponentConfig{}
            .with_label(hanabi::text::fit_to_width(
                std::to_string(count) +
                    (count == 1 ? " sub-agent  \xc2\xb7  "
                                : " sub-agents  \xc2\xb7  ") +
                    verdict,
                colWidth - kSubRollupHeadChrome,
                [](const char* s) {
                    return theme::text_px(s, theme::type::MD);
                }))
            .with_size(ComponentSize{children(), pixels(18)})
            .with_margin(Margin{.left = pixels(4)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::MD)
            .with_alignment(TextAlignment::Left)
            .with_debug_name("subrollup_label"));

    if (open) {
        auto chips = div(ctx, mk(wrap.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::Wrap)
                // The 16px indent is PADDING, not a left margin. A
                // percent()-sized child resolves against its parent's
                // content box and its own margin is never subtracted from
                // that (autolayout.h, Dim::Percent: "margins are external
                // spacing and not included in computed"), so `percent(1)`
                // plus `margin.left = 16` is a row exactly as wide as the
                // parent, shifted 16px right -- 16px of chips outside the
                // rollup, and the last chip on a line wrapping 16px late.
                // Padding indents the CHILDREN and leaves the row the size
                // the parent gave it, which is the same indent and the
                // right box. (Padding is inert on a label-only element,
                // gap #85 -- these are child divs, so it applies.)
                .with_margin(Margin{.top = pixels(6)})
                .with_padding(Padding{.left = pixels(16)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("subrollup_chips"));
        int i = 0;
        int hidden = 0;
        for (const auto& sa : subs) {
            if (!sub_agent_listed(sa)) {
                ++hidden;
                continue;
            }
            sub_chip(ctx, chips.ent(), 10 + i, sub_glyph_for(sa.state),
                     sa.title);
            ++i;
        }
        // What was left out, said out loud. A list that quietly omits rows
        // is a list you cannot trust; this is also the way back — the
        // control it names is one global setting, not a per-thread one.
        if (hidden > 0)
            sub_chip(ctx, chips.ent(), 10 + i, SubGlyph::Done,
                     std::to_string(hidden) + " finished hidden");
    }
    return total;
}

std::vector<hanabi::minimap::Slot> MainPaneSystem::sample_minimap_slots(
    const model::TranscriptLedger& led,
    const std::vector<api::Message>& msgs, float leadH, float totalH,
    float railH, std::string_view hiddenMarks, std::size_t& rowsVisited) {
    std::vector<hanabi::minimap::Slot> out;
    const std::size_t n = led.rows();
    if (n == 0 || totalH <= 0.0f || railH <= 0.0f) return out;
    const std::size_t cap =
        static_cast<std::size_t>(railH / hanabi::minimap::kMinDotH) + 2;
    const float ledgerH = led.total();
    if (n <= cap) {
        // One mark per visible row, exact, bounded by the rail.
        out.reserve(n);
        for (std::size_t r = 0; r < n; ++r) {
            const model::RowGeom& g = led.geom(r);
            ++rowsVisited;
            if (g.hidden || g.total() <= 0.0f) continue;
            const auto mark = row_mark(g, msgs[r], static_cast<int>(r));
            if (hanabi::minimap::mark_hidden(hiddenMarks, mark)) continue;
            out.push_back(hanabi::minimap::Slot{static_cast<int>(r),
                                                leadH + led.top_of(r),
                                                g.total(), mark});
        }
        return out;
    }
    constexpr std::size_t kProbes = 6;
    out.reserve(cap);
    const float slice = ledgerH / static_cast<float>(cap);
    for (std::size_t k = 0; k < cap; ++k) {
        const float y0 = slice * static_cast<float>(k);
        const float y1 = (k + 1 == cap) ? ledgerH : y0 + slice;
        const std::size_t r0 = led.visible_row_at(y0);
        const std::size_t r1 = led.visible_row_at(std::max(y0, y1 - 0.01f));
        int bestPri = 1 << 20;
        hanabi::minimap::Mark best = hanabi::minimap::Mark::Note;
        bool any = false;
        const std::size_t span = r1 >= r0 ? r1 - r0 + 1 : 1;
        const std::size_t step = std::max<std::size_t>(1, span / kProbes);
        for (std::size_t r = r0; r <= r1 && r < n; r += step) {
            const model::RowGeom& g = led.geom(r);
            ++rowsVisited;
            if (g.hidden) continue;
            const auto mark = row_mark(g, msgs[r], static_cast<int>(r));
            if (hanabi::minimap::mark_hidden(hiddenMarks, mark)) continue;
            const int pri = hanabi::minimap::mark_priority(mark);
            if (!any || pri < bestPri) {
                bestPri = pri;
                best = mark;
                any = true;
            }
        }
        if (!any) continue;
        out.push_back(hanabi::minimap::Slot{static_cast<int>(r0), leadH + y0,
                                            y1 - y0, best});
    }
    return out;
}

void MainPaneSystem::minimap_rail(UIContext<InputAction>& ctx, Entity& parent,
                  Entity& scrollEnt, const model::TranscriptLedger& led,
                  const std::vector<api::Message>& msgs, float leadH,
                  float paneW, float railTopY, float listH, float totalH,
                  float viewH, float scrollY, bool& follow,
                  hanabi::minimap::DragState& drag, model::PaneState& state,
                  bool itemsChanged, bool shown) {
    // A gesture outlives the frame that started it; a rail does not. When
    // the rail stops being drawn under a held button — the thread shrank,
    // the reader switched tabs, the pane got narrow — the state has to go
    // with it, or the next press inherits a drag nobody started.
    // `shown` is the caller's one predicate, already used to reserve this
    // lane in the reading band; asking again here with this frame's total
    // is how the two came to disagree.
    if (!shown || led.rows() == 0 ||
        !scrollEnt.has<afterhours::ui::HasScrollView>()) {
        drag = {};
        return;
    }
    const float railH = listH - 12.0f;
    const float railX = hanabi::minimap::rail_x(paneW);
    const float railY = railTopY + 6.0f;

    auto rail = div(ctx, mk(parent, 7400),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(hanabi::minimap::kRailW),
                                     pixels(railH)})
            .with_absolute_position()
            .with_translate(railX, railY)
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(8)
            .with_debug_name("minimap_rail"));

    // ---- press, drag, release --------------------------------------
    // The whole gesture is arithmetic on ONE rectangle and the pointer.
    //
    // The rectangle is the rail's LAID-OUT rect, read back off the entity,
    // and not the railX/railY above. Those are what the config was given,
    // and a config's translate is in the PARENT's space while the pointer
    // is in the window's: hit-testing the pointer against them is off by
    // the pane's origin — 280px here — and reads as a gesture that simply
    // never starts (afterhours_gaps.md #286). The rect is one frame old,
    // which for a rail that has not moved is the same rect.
    const auto railRect = rail.ent().get<afterhours::ui::UIComponent>().rect();
    auto& sv = scrollEnt.get<afterhours::ui::HasScrollView>();
    const bool onRail = ctx.mouse.pos.x >= railRect.x &&
                        ctx.mouse.pos.x <= railRect.x + railRect.width &&
                        ctx.mouse.pos.y >= railRect.y &&
                        ctx.mouse.pos.y <= railRect.y + railRect.height;
    // Where the press LANDED decides whether this button-hold is ours.
    // Asked once, on the press frame, because the cursor leaves the rail
    // constantly during a real drag and the answer must not change when it
    // does.
    if (ctx.mouse.just_pressed) drag.armed = onRail;
    // Release ENDS it, wherever the pointer is — off the rail, over the
    // composer, outside the window. The gesture belongs to the button, not
    // to the rectangle it started in, so this is a plain "the button is
    // up" test and not a hit test that a cursor 400px away would fail.
    if (!ctx.mouse.left_down) drag = {};
    if (drag.armed && !drag.live && ctx.mouse.press_moved) {
        // afterhours' own 6px threshold (MousePointerState::
        // press_drag_threshold_px), which is also the one that withholds a
        // widget's click — so a press is a click or a drag and never both
        // halves of one, and the two answers cannot disagree.
        drag.live = true;
        drag.anchorY = ctx.mouse.pos.y;
        drag.anchorOffset = sv.scroll_offset.y;
    }
    if (drag.live) {
        // Clamped to the real extent, not through clamp_scroll: that
        // one still holds last frame's content size.
        const float want = std::min(
            hanabi::minimap::scrub_offset(drag.anchorOffset,
                                          ctx.mouse.pos.y - drag.anchorY,
                                          railH, viewH, totalH),
            std::max(0.0f, totalH - viewH));
        sv.scroll_offset.y = want;
        hanabi::set_scroll_target_y(sv, want);
        // Scrubbing is leaving the bottom, exactly as clicking a mark or
        // scrolling up by hand is: without this the follow-latch drags the
        // view back to the newest message between frames and the drag
        // fights it.
        follow = false;
        // Draw the band from THIS frame's offset rather than the one read
        // before the transcript was built, so it sits under the cursor on
        // the frame the cursor moved and not the frame after. The content
        // still lands a frame late (the virtualizer reads last frame's
        // scroll), which is what every wheel scroll here already does.
        scrollY = sv.scroll_offset.y;
    }

    const bool hot = drag.live || onRail;
    const bool rebuildSlots = itemsChanged || !state.minimapSlots ||
                              state.minimapTotalH != totalH ||
                              state.minimapRailH != railH ||
                              state.minimapLeadH != leadH;
    if (rebuildSlots) {
        std::size_t visited = 0;
        state.minimapSlots =
            std::make_shared<const std::vector<hanabi::minimap::Slot>>(
                sample_minimap_slots(led, msgs, leadH, totalH, railH,
                                     Settings::get().get_minimap_hidden_marks(),
                                     visited));
        hanabi::prof::tick("minimap.slot_rebuild");
        hanabi::prof::tick("minimap.rows_visited", visited);
        hanabi::prof::gauge("minimap.frame_probes_max", visited);
        state.minimapTotalH = totalH;
        state.minimapRailH = railH;
        state.minimapLeadH = leadH;
    } else {
        hanabi::prof::tick("minimap.slot_cache_hit");
    }
    const auto slots = state.minimapSlots;
    hanabi::prof::gauge("minimap.items", led.rows());
    hanabi::prof::gauge("minimap.marks", slots->size());

    const float hitW = std::max(hanabi::minimap::kRailW,
                                hanabi::control::kComfortableHitTarget);
    const float markOffset = hanabi::minimap::mark_hit_offset(hitW);
    auto marks = button(ctx, mk(rail.ent(), 901),
        ComponentConfig{}

            .with_size(ComponentSize{
                pixels(hitW),
                pixels(railH)})
            .with_absolute_position()
            .with_translate(markOffset, 0.0f)
            .with_transparent_bg()
            .with_custom_hover_bg(afterhours::Color{0, 0, 0, 0})
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_roundness(0.0f)
            .with_skip_tabbing(true)
            .with_on_draw_fg([slots, totalH, hot,
                              markOffset](RectangleType r) {
                for (const auto& slot : *slots) {
                    const float h = hanabi::minimap::slot_h(
                        slot.height, totalH, r.height);
                    if (h <= 0.0f) continue;
                    const float y = r.y + hanabi::minimap::slot_h(
                                              slot.topY, totalH, r.height);
                    hanabi::minimap::draw_mark(
                        RectangleType{r.x - markOffset, y,
                                      hanabi::minimap::kRailW, h},
                        slot.mark, hot);
                }
            })
            .with_debug_name("minimap_marks"));
    if (marks && !slots->empty() && railRect.height > 0.0f) {
        const float ratio = std::clamp(
            (ctx.mouse.pos.y - railRect.y) / railRect.height, 0.0f, 1.0f);
        const float contentY = ratio * totalH;
        // The first slot starts under the rollup's share of the total,
        // so the rail's first point or so lands before it. Clamp to
        // that slot rather than doing nothing: clicking the very top
        // of the rail means the top of the thread.
        const hanabi::minimap::Slot* selected = &slots->front();
        for (const auto& slot : *slots) {
            if (slot.topY > contentY) break;
            selected = &slot;
        }
        const float want = std::clamp(selected->topY - 12.0f, 0.0f,
                                      std::max(0.0f, totalH - viewH));
        sv.scroll_offset.y = want;
        hanabi::set_scroll_target_y(sv, want);
        follow = false;
    }

    // Where the viewport is, drawn LAST: the render buffer takes a
    // parent's own foreground before its children, so a scrubber painted
    // by the rail itself would sit under every mark.
    div(ctx, mk(rail.ent(), 950),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(hanabi::minimap::kRailW),
                                     pixels(railH)})
            .with_absolute_position()
            .with_translate(0.0f, 0.0f)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg([scrollY, viewH, totalH](RectangleType r) {
                hanabi::minimap::draw_scrubber(r, scrollY, viewH, totalH);
            })
            .with_debug_name("minimap_scrubber"));
}


}  // namespace ecs
