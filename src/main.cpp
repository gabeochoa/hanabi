#include <argh.h>
#include <branding.h>
#include "build_stamp.h"
#include "resize_drive.h"
#include "pinch_bridge.h"
#include "native_menu.h"
#include "native_snooze_prompt.h"
#include "pointer_probe.h"
#include "native_e2e_guard.h"
#include "launch_policy.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <set>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <thread>
#include <memory>
#include <vector>
#include <unistd.h>
#include <pthread.h>

#include <afterhours/src/logging.h>
#include <afterhours/src/plugins/files.h>

#include "api/attachments.h"
#include "menubar.h"
#include "native_extras.h"
#include "ui/appearance_sink.h"
#include "ecs/ui_clock.h"
#include "preload.h"
#include "rl.h"
#include "settings.h"
#include "command_line.h"
#include "test_hooks.h"
#include "util/capture_clock.h"
#include "util/no_sigpipe.h"
#include "util/draw_budget.h"
#include "util/autorelease.h"
#include "util/prof.h"
#include "frame_activity_collect.h"
#include "api/mock_hooks.h"
#include "ui/status_mark.h"
#include <mach/mach.h>
#include "util/gpu_mem.h"
#include "util/launch_curve.h"
#include "util/prewarm.h"
#include "util/mem_ladder.h"
#include "util/breaker.h"
#include "util/atlas_guard.h"
#include "util/bounds_audit.h"
#include "util/soak.h"
#include "util/stress.h"
#include "util/switch_probe.h"
#include "util/notify_events.h"
#include "ui/session_sound.h"
#include "util/quiet_hours.h"
#include "util/spotlight_catalog.h"
#include "version.h"
#include "ui_context.h"
#include "ui/inline_image.h"
#include "ui/font_system.h"
#include "ui/link_detect.h"
#include "ui/theme.h"
#include "ui/theme_config.h"
#include "util/click_latch.h"
#include "util/click_sweep.h"
#include "util/gfx_resize.h"

#include <afterhours/src/ecs.h>

#include "api/client.h"
#include "api/disk_cache.h"
#include "api/butterfly_client.h"
#include "api/chat_providers.h"
#include "api/http_client.h"
#include "api/token_store.h"
#include "ecs/system_prelude.h"  // the components and the UI layer, precompiled
#include "core/surface_tabs.h"
#include "core/layout_import.h"
#include "ecs/catalog_board_data.h"
#include "ecs/snooze_wake.h"
#include "ecs/keyboard_focus.h"
#include "ecs/bug_report_open.h"
#include "ecs/companion_open.h"
#include "ecs/pane_state.h"
#include "api/issue_runner.h"
#include "ecs/e2e_unit.h"
#include "ui/accessibility.h"
// The systems, by factory rather than by header. This file decides the order
// they run in and nothing else about them, so it shouldn't have to compile
// them: ecs/system_units.h says what that cost and why splitting them is safe.
#include "ecs/system_units.h"
#include "ui/theme.h"

// A no-op render system so begin/clear happen in app_frame.
struct MainRenderSystem : afterhours::System<> {
    void once(float) override {}
};

// AppKit seam (sokol_impl.mm): bring the app + its window to the front. Reused
// by the menu-bar "Show hanabi" action. Declared here (no header) to match the
// existing extern "C" style; the windowed link pulls in the .mm definition.
extern "C" void metal_activate_app(void);
// The real NSWindow resize, for the windowed GPU watch below.
extern "C" void metal_set_window_size(int width, int height);
extern "C" void metal_constrain_window_to_screen(void);
extern "C" void metal_frame_activity_install(void);
extern "C" void metal_pointer_edges_install(void);
extern "C" int metal_pointer_edges_installed(void);
extern "C" int metal_take_pointer_edge(int* button, int* down, float* x, float* y);
extern "C" void metal_configure_shell_window(void);
extern "C" unsigned metal_take_window_activity(void);
extern "C" void metal_graphics_census(void);

static unsigned frame_input_activity() {
    namespace md = afterhours::graphics::metal_detail;
    auto& input = md::input_state();
    unsigned activity = 0;
    if (input.mouse_dx != 0.0f || input.mouse_dy != 0.0f ||
        input.scroll_x != 0.0f || input.scroll_y != 0.0f)
        activity |= 1u;
    for (int i = 0; i < md::MAX_MOUSE_BUTTONS; ++i)
        if (input.mouse_pressed[i] || input.mouse_released[i]) activity |= 1u;
    for (int i = 0; i < md::MAX_KEYS; ++i)
        if (input.key_pressed[i] || input.key_released[i] || input.key_repeat[i])
            activity |= 2u;
    if (input.char_queue_head != input.char_queue_tail) activity |= 2u;
    return activity;
}

namespace app_state {
afterhours::SystemManager* systemManager = nullptr;
std::chrono::high_resolution_clock::time_point startTime;
}  // namespace app_state

// Wall-clock epoch seconds — drives the device-code flow's poll schedule +
// expiry. Kept trivial (no monotonic-vs-wall subtlety needed; the flow only
// uses deltas within a session).
static int64_t now_epoch_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

static void play_tone(hanabi::session_sound::Tone tone) {
    const hanabi::session_sound::Sequence seq = hanabi::session_sound::notes(tone);
    if (seq.count == 0) return;
    double hz[3] = {}, secs[3] = {};
    for (std::size_t i = 0; i < seq.count; ++i) {
        hz[i] = seq.notes[i].hz;
        secs[i] = seq.notes[i].seconds;
    }
    native_play_tone(std::string(hanabi::session_sound::wire(tone)).c_str(), hz, secs,
                     static_cast<int>(seq.count));
}

// Is the wall clock inside the user's quiet window right now? The window
// itself is pure and tested (util/quiet_hours.h); reading the local clock is
// the part that cannot be, so it is kept to these four lines.
static bool in_quiet_hours_now() {
    const int start = Settings::get().get_quiet_start_minutes();
    const int end = Settings::get().get_quiet_end_minutes();
    if (start == end) return false;
    const std::time_t t = std::time(nullptr);
    std::tm local{};
    localtime_r(&t, &local);
    return hanabi::quiet::in_window(local.tm_hour * 60 + local.tm_min, start,
                                    end);
}


// --- The layout the reader asked this launch to open ---------------------
//
// `layout_file` in .settings.json, `--layout-file`, or HANABI_LAYOUT_FILE
// names a layout document written by another client. It's read once, before
// any window exists, because the live window's size is part of the answer and
// a window created at the stock size then resized is a window the reader
// watches jump. The file is never written: everything this launch saves goes
// to this client's own store, which is also why a path that turns out to be
// that store isn't imported as an external file at all.
static std::string g_layoutFileArg;

static const api::BackendSettings& backend_settings_once() {
    // Butterfly first, when this launch has one, and at this seam rather
    // than beside the client construction: the layout import below and
    // the appearance in setup both read these settings before a client
    // exists, and a service list that arrived without the reader's
    // windows and theme wouldn't be the same setup. launch_settings()
    // answers nothing when Butterfly isn't in use, which leaves the
    // local file -- and every gate that depends on it -- untouched.
    static const api::BackendSettings settings = [] {
        if (auto butterfly = api::butterfly::launch_settings())
            return std::move(*butterfly);
        return api::load_backend_settings();
    }();
    return settings;
}

struct LaunchLayoutImport {
    bool requested = false;
    std::filesystem::path path;
    ecs::model::LayoutImport result;
};

static LaunchLayoutImport& launch_layout_import_cache() {
    static LaunchLayoutImport launch = [] {
        namespace M = ecs::model;
        LaunchLayoutImport out;
        const api::BackendSettings& settings = backend_settings_once();
        const char* environment = std::getenv("HANABI_LAYOUT_FILE");
        const M::LayoutFileSelection choice = M::layout_file_selection(
            g_layoutFileArg, environment != nullptr ? environment : "", settings.layout_file);
        if (choice.value.empty()) return out;
        out.requested = true;
        std::error_code ec;
        const std::filesystem::path base =
            choice.fromSettings ? std::filesystem::path(settings.path).parent_path()
                                : std::filesystem::current_path(ec);
        const char* home = std::getenv("HOME");
        out.path = M::layout_file_path(choice.value, home != nullptr ? home : "", base);
        out.result = M::load_layout_import(out.path);
        if (out.result.document)
            std::fprintf(stderr, "[layout] imported %zu window(s) from %s (read-only)\n",
                         out.result.document->windows.size(), out.path.string().c_str());
        else
            std::fprintf(stderr, "[layout] couldn't import %s: %s\n",
                         out.path.string().c_str(), out.result.error.c_str());
        return out;
    }();
    return launch;
}

static const LaunchLayoutImport& launch_layout_import() {
    return launch_layout_import_cache();
}

// The own-store check has to wait until setup, because the files plugin that
// knows where the store lives isn't initialized when the window is sized --
// asking it then answers with a directory under the working directory and
// creates it. Sizing a window from that document first is harmless; treating
// it as an external import afterwards wouldn't be, since a save writes it.
static const LaunchLayoutImport& launch_layout_import_for_setup() {
    namespace M = ecs::model;
    LaunchLayoutImport& launch = launch_layout_import_cache();
    if (launch.result.document) {
        const std::filesystem::path own =
            M::layout_document_path(Settings::get().get_settings_path());
        if (M::layout_same_file(launch.path, own) ||
            M::layout_same_file(launch.path, own.string() + ".bak") ||
            M::layout_same_file(launch.path, own.string() + ".tmp")) {
            launch.result.document.reset();
            launch.result.error =
                "that path is this client's own layout store, so it wasn't "
                "imported as an external file";
            std::fprintf(stderr, "[layout] couldn't import %s: %s\n",
                         launch.path.string().c_str(), launch.result.error.c_str());
        }
    }
    return launch;
}

// The size to open at: the imported window's, where the file stated one.
static std::pair<int, int> launch_window_size(int fallbackWidth = 1100,
                                              int fallbackHeight = 760) {
    const LaunchLayoutImport& launch = launch_layout_import();
    if (!launch.result.document) return {fallbackWidth, fallbackHeight};
    return ecs::model::layout_window_size(*launch.result.document, fallbackWidth,
                                          fallbackHeight);
}

// The real window opens where the reader left it. Nothing ever read the
// saved geometry back -- launch_window_size only knew an imported layout,
// and set_window_geometry had no caller at all -- so every relaunch was
// 1100x760 whatever the reader had dragged it to. An imported layout still
// wins, because naming that file is the instruction. Headless captures
// keep launch_window_size(): their size is the harness's to state, and a
// saved window shouldn't move a baseline.
static std::pair<int, int> windowed_launch_size() {
    if (launch_layout_import().result.document) return launch_window_size();
    // The store's path needs the files plugin, which app_init initializes
    // after the window exists. init() only ensures the singleton, so
    // asking early is the same call made twice.
    Preload::get().init(product_branding::kAppName);
    Settings::get().auto_save_enabled = false;
    Settings::get().load_save_file();
    const int w = Settings::get().get_window_width();
    const int h = Settings::get().get_window_height();
    if (w < 480 || h < 360) return {1100, 760};
    return {w, h};
}

// A headless capture's size. An imported layout opens at its own window size;
// HANABI_WIN_W/H still wins, because a capture that names a size means it.
static std::pair<int, int> headless_window_size() {
    auto [w, h] = launch_window_size();
    if (const char* ew = std::getenv("HANABI_WIN_W"); ew && *ew) w = atoi(ew);
    if (const char* eh = std::getenv("HANABI_WIN_H"); eh && *eh) h = atoi(eh);
    return {w, h};
}

// Build the app's entities + state (client, layout, restored session).
static void setup_app_state() {
    using namespace afterhours;

    Settings::get().auto_save_enabled = false;
    Settings::get().load_save_file();
    // Appearance from the local settings file, folded into this store
    // before anything reads a theme, a backdrop or a text size. The file
    // is the same one that names the endpoints and the layout, because a
    // setup is one thing and shouldn't need three files to describe.
    const std::string appearanceError = backend_settings_once().appearance_error;
    if (!appearanceError.empty())
        std::fprintf(stderr, "[settings] %s\n", appearanceError.c_str());
    Settings::get().apply_appearance_file(backend_settings_once().appearance);
    api::mock_hooks::set_seed_rss_reader(hanabi::soak::rss_kb);

    // Apply persisted theme. "system" resolves against the live OS appearance
    // (gap #16 fixed via macos_is_dark_mode); "light"/"dark" are explicit;
    // anything else (or unset) defaults to dark.
    {
        // The custom colour choices go on FIRST: set_mode re-layers them over
        // the palette it loads, so the first frame is already the user's
        // accent rather than the stock blue for a frame.
        theme::set_accent_choice(Settings::get().get_accent_choice());
        theme::set_highlight_choice(Settings::get().get_highlight_choice());
        const theme::Look look =
            theme::look_for_choice(Settings::get().get_theme(), hanabi::os_is_dark_mode());
        theme::set_look(look);
    }

    {
        auto& fontMgr =
            afterhours::EntityHelper::get_singleton_cmp_enforce<
                afterhours::ui::FontManager>();
        auto& settings = Settings::get();
        hanabi::fonts::apply(fontMgr, settings.get_font_choice(),
                             settings.get_font_weight());
        hanabi::fonts::apply_code(fontMgr, settings.get_code_font(),
                                  settings.get_code_font_size());
        hanabi::fonts::side_face(true, settings.get_user_font(),
                                 settings.get_side_font_weight(true));
        hanabi::fonts::side_face(false, settings.get_assistant_font(),
                                 settings.get_side_font_weight(false));
    }

    ui_imm::initUIContext(Settings::get().get_window_width(),
                          Settings::get().get_window_height());

    auto& styling = afterhours::ui::imm::UIStylingDefaults::get();
    // apply() above put the library default on the ramp's 12pt body step, in
    // the chosen face's own pixel height, and it restates that on every swap.
    // The raw 14 that stood here drew 10.9pt, so a label that forgot its size
    // landed off the ramp rather than on it.
    styling.set_scaling_mode(afterhours::ui::ScalingMode::Adaptive);

    // Supersampled capture (HANABI_UI_SCALE, see src/test_hooks.h). Unset is a
    // hard no-op: theme.ui_scale is left at its 1.0 default and nothing below
    // this line behaves differently, so every windowed run and the whole
    // scripted UI suite are unaffected.
    if (const float uis = hanabi::test_hooks::ui_scale(); uis != 1.0f) {
        afterhours::ui::imm::ThemeDefaults::get().theme.ui_scale = uis;
        // Or begin_frame restores ui_scale 1.0 on frame one (ui/theme_config.h).
        hanabi::ui::publish_app_theme();
    }

    // App singleton: build the client from the environment (mock by default).
    auto& appEntity = EntityHelper::createEntity();
    auto& app = appEntity.addComponent<ecs::AppComponent>();
    // The choice as stored, not the look it resolved to: "system" has to
    // still say System in Settings after a relaunch on a light Mac.
    app.themeChoice = Settings::get().get_theme();
    app.sync_transcript_cache_limits();
    app.sync_message_index_limit();
    if (!appearanceError.empty())
        app.raise_toast("Some of the appearance in .settings.json didn't "
                        "apply: " + appearanceError,
                        "", ecs::AppComponent::ToastUndo::None);
    api::Config cfg = api::Config::from_env();

    // Phase AUTH: a previously-authed user is silently logged in. If a token is
    // persisted at ~/.config/hanabi/token.json, adopt it (unless a static
    // HANABI_TOKEN already set one via env — that takes precedence) and select
    // the http backend so the flow never re-prompts. The token value is never
    // logged.
    if (cfg.token.empty()) {
        api::StoredToken stored = api::load_token();
        if (stored.valid()) {
            cfg.token = stored.access_token;
            if (cfg.backend != "http" && cfg.http_ready()) cfg.backend = "http";
        }
    }

    // Named endpoints first, the old environment when there's no file.
    // A malformed file gets an unavailable client and its error in
    // Settings, never sample data dressed as the backend it named.
    app.backendBaseConfig = cfg;
    app.backendSettings = backend_settings_once();
    // A file that only names a layout, a look, a web panel or a chat provider doesn't
    // describe a backend, so it doesn't replace one. A file that tried to
    // and got it wrong still does, error and all. A Butterfly document
    // keeps both halves of that rule: a Butterfly that didn't answer
    // arrives present with its error and becomes the unavailable client
    // below, while one holding only chat services doesn't invent a
    // journal backend -- or refuse the mock and environment the same
    // settings in a file would have kept.
    const bool endpointFile =
        app.backendSettings.present &&
        (!app.backendSettings.endpoints.empty() ||
         !app.backendSettings.error.empty());
    if (!app.backendSettings.web_panels_error.empty())
        std::fprintf(stderr, "[settings] %s\n",
                     app.backendSettings.web_panels_error.c_str());
    if (!app.backendSettings.chat_providers_error.empty()) {
        std::fprintf(stderr, "[settings] %s\n",
                     app.backendSettings.chat_providers_error.c_str());
        app.raise_toast("A chat provider in .settings.json didn't open: " +
                            app.backendSettings.chat_providers_error,
                        "", ecs::AppComponent::ToastUndo::None);
    }
    if (!endpointFile) {
        if (auto env = api::environment_endpoint(cfg))
            app.backendSettings.endpoints.push_back(std::move(*env));
        // What the environment itself would have started, before a
        // remembered choice or a one-launch override has its say.
        const std::string envLabel = api::make_client(cfg)->backend_label();
        app.backendSettings.default_endpoint =
            envLabel == "mock" ? api::kMockEndpointId
                               : api::kEnvironmentEndpointId;
    }
    {
        const char* overrideId = std::getenv("HANABI_BACKEND_ENDPOINT");
        // An explicit HANABI_BACKEND=mock still means Mock for this
        // launch. Every gate and capture script says it that way, and a
        // developer's endpoint file must not turn their fixtures live.
        const char* backendEnv = std::getenv("HANABI_BACKEND");
        const std::string overrideValue =
            overrideId != nullptr && *overrideId != '\0' ? overrideId
            : backendEnv != nullptr && std::string(backendEnv) == "mock"
                ? "mock"
                : "";
        // `make live` names the environment outright, and Butterfly may
        // hold journal services of its own beside it. The explicit name
        // has to keep meaning the socket this launch configured, rather
        // than becoming unknown because a providers folder exists.
        if (overrideValue == api::kEnvironmentEndpointId &&
            app.backendSettings.find(overrideValue) == nullptr) {
            if (auto env = api::environment_endpoint(cfg))
                app.backendSettings.endpoints.push_back(std::move(*env));
        }
        const api::EndpointSelection choice =
            app.backendSettings.error.empty() || overrideValue == "mock"
                ? api::select_backend_endpoint(
                      app.backendSettings,
                      Settings::get().get_backend_endpoint(),
                      overrideValue)
                : api::EndpointSelection{{}, app.backendSettings.error};
        app.backendError = choice.error;
        app.backendEndpointId = choice.id;
        const api::BackendEndpoint* endpoint =
            app.backendSettings.find(choice.id);
        if (!choice.error.empty()) {
            app.client = api::with_chat_providers(
                api::make_unavailable_client(choice.error), app.backendSettings);
            api::disk_cache::set_namespace("endpoint:unavailable", false);
        } else if (endpoint != nullptr) {
            app.client = api::with_chat_providers(
                api::make_endpoint_client(*endpoint, cfg), app.backendSettings);
            app.webBaseUrl = endpoint->web_base_url;
            // The environment's own HTTP launch keeps its old cache and
            // the one-time flat migration. Every named endpoint, and a
            // remembered trip away from the default, gets its own
            // namespace and adopts nothing.
            if (!endpointFile &&
                choice.id == app.backendSettings.default_endpoint) {
                if (endpoint->type == "http")
                    api::disk_cache::set_namespace(cfg.base_url);
            } else {
                api::disk_cache::set_namespace(endpoint->cache_key(), false);
            }
        } else {
            app.client = api::with_chat_providers(api::make_client(api::Config{}),
                                                  app.backendSettings);
            // Mock has no endpoint record to carry a web base, so the
            // ordinary configured one still applies. A selected endpoint
            // above keeps its own, empty included, and never borrows this.
            app.webBaseUrl = cfg.web_base_url;
            if (endpointFile ||
                choice.id != app.backendSettings.default_endpoint)
                api::disk_cache::set_namespace("endpoint:mock", false);
        }
    }
    app.backend_label = app.client ? app.client->backend_label() : "none";
    // The Issues filer runs the real CLI only against a real backend in a
    // shipping build. The mock backend and every scripted run file into a
    // fake (api/issue_runner.h) -- a real run would file a real issue under
    // a real name.
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
    api::issues::runner_override() = api::issues::MockRunner::run;
#else
    if (app.backend_label == "mock" || app.backend_label == "unavailable")
        api::issues::runner_override() = api::issues::MockRunner::run;
#endif
    app.trackerBaseUrl = cfg.tracker_base_url;  // empty => ids stay prose
    app.codeBaseUrl = cfg.code_base_url;
    app.configuredContextBudget = cfg.context_budget_tokens;
    app.requestListRefresh = true;

    // Phase AUTH: decide whether the in-app device-code login is needed. Only
    // when auth is CONFIGURED (auth_ready), the http backend is selected, and
    // we have NO token yet. Otherwise the app behaves exactly as before: no
    // overlay, mock (or static-token http) loads. The pure DeviceCodeFlow gets
    // the REAL http transport (endpoints read from cfg, nothing hardcoded).
    const bool wantAuthDemo = [] {
        const char* v = std::getenv("HANABI_AUTH_DEMO");
        return v && *v && std::string(v) != "0";
    }();
    if (wantAuthDemo) {
        // Screenshot affordance: force the overlay into AwaitingUser with a
        // FAKE code + URL (no real service, no network) so the panel can be
        // captured headlessly. Mirrors HANABI_VIEW.
        app.authFlow = std::make_shared<api::DeviceCodeFlow>(
            cfg, [](const std::string&, const std::string&,
                    const std::string&, const std::string&) {
                return api::AuthResponse{};  // never called in demo mode
            });
        const std::string demo = std::getenv("HANABI_AUTH_DEMO");
        if (demo == "failed")
            app.authFlow->set_demo_failed("The approval server rejected this request.");
        else if (demo == "expired")
            app.authFlow->set_demo_expired();
        else if (demo == "requesting")
            app.authFlow->set_demo_requesting();
        else if (demo == "begin-pending") {
            app.authFlow->set_demo_awaiting(
                "FLOWREAD", "https://example.invalid/flow-was-read");
            app.authBeginPending = true;
        }
        else if (demo == "success")
            app.authFlow->set_demo_success();
        else
            app.authFlow->set_demo_awaiting(
                "ZKRFZQ", "https://example.invalid/cli/auth?code=ZKRFZQ");
        app.showAuth = true;
    } else if (!endpointFile && app.backendEndpointId == api::kEnvironmentEndpointId &&
               cfg.auth_ready() && cfg.backend == "http" && cfg.token.empty()) {
        app.authFlow = std::make_shared<api::DeviceCodeFlow>(
            cfg, api::make_http_auth_transport(cfg));
        app.authConfig = cfg;  // remembered so success can rebuild the client
        // Launch-perf: DO NOT call begin() here — it does a BLOCKING device-code
        // POST that would sit on the windowed launch critical path (the single
        // biggest OURS cost: ~hundreds of ms to ~1s against a real auth server,
        // up to the full connect timeout ~5s if it's unreachable). Defer it:
        // the window paints immediately with the overlay in a "requesting
        // code…" state, and LoaderSystem kicks begin() on a worker thread (see
        // AppComponent::authNeedsBegin / authBeginFuture). The old synchronous
        // begin() is preserved ONLY behind HANABI_AUTH_LOG (an opt-in real-run
        // proof aid that must observe the round-trip inline).
        if (const char* lg = std::getenv("HANABI_AUTH_LOG"); lg && *lg &&
            std::string(lg) != "0") {
            app.authFlow->begin(now_epoch_seconds());
            // Real-run proof aid: log the userCode the LIVE server issued
            // WITHOUT completing the browser step. Never logs the token.
            using S = api::DeviceCodeFlow::State;
            const auto st = app.authFlow->current_state();
            if (st == S::AwaitingUser) {
                std::fprintf(stderr,
                             "[HANABI_AUTH] awaiting user: userCode=%s "
                             "authUrl=%s\n",
                             app.authFlow->user_code().c_str(),
                             app.authFlow->verification_uri().c_str());
                // One poll to prove the poll round-trips (pending expected).
                app.authFlow->poll_step(now_epoch_seconds() +
                                        cfg.auth_poll_interval);
                std::fprintf(stderr, "[HANABI_AUTH] after one poll: state=%s\n",
                             app.authFlow->current_state() == S::AwaitingUser
                                 ? "AwaitingUser(pending)"
                                 : "terminal");
            } else {
                std::fprintf(stderr,
                             "[HANABI_AUTH] begin() did not reach AwaitingUser "
                             "(error=%s)\n",
                             app.authFlow->error().c_str());
            }
            std::fflush(stderr);
        } else {
            // Normal path: defer the blocking begin() off the launch path.
            app.authNeedsBegin = true;
        }
        app.showAuth = true;
        // Do not fire the initial list refresh until we have a token.
        app.requestListRefresh = false;
    }

    // The layout document. A file the reader asked this launch to import
    // wins outright, because naming it is the instruction -- over a store
    // with tabs, and just as much over an empty one, which is how a layout
    // that was lost comes back read-only from the file that still has it.
    // Otherwise this client's own store, loaded where there is one and
    // migrated once from what the flat model persisted where there is not.
    // A store that is not a document falls back to the backup that held
    // tabs, and only then to the legacy record beside it.
    {
        namespace M = ecs::model;
        const bool restoring = Settings::get().get_restore_tabs();
        const LaunchLayoutImport& imported = launch_layout_import_for_setup();
        const std::filesystem::path ownStore =
            M::layout_document_path(Settings::get().get_settings_path());
        M::LayoutLoad loaded = restoring || imported.result.document
                                   ? M::load_layout_document(ownStore)
                                   : M::LayoutLoad{};
        if (loaded.rejected && !imported.result.document) {
            // Only a store that won't parse reaches for the backup. A
            // valid empty one may be the reader closing everything, and
            // resurrecting that would be its own kind of not listening.
            M::LayoutLoad backup =
                M::load_layout_document(ownStore.string() + ".bak");
            if (backup.document && M::layout_has_tabs(*backup.document))
                loaded = std::move(backup);
        }
        if (imported.result.document) {
            app.layoutDocument = *imported.result.document;
            // A bare reference document doesn't carry the sidebar's width or
            // its fold, so what it didn't state stays this client's own
            // rather than jumping to a stock value.
            if (!imported.result.sidebarCollapsedStated)
                app.layoutDocument.sidebar.collapsed =
                    Settings::get().get_sidebar_collapsed();
            if (!imported.result.sidebarWidthStated && loaded.document)
                app.layoutDocument.sidebar.width = loaded.document->sidebar.width;
            Settings::get().set_sidebar_collapsed(app.layoutDocument.sidebar.collapsed);
            // The themes the document stored on its conversations, where
            // this client files that look. The rest of the appearance
            // isn't in a layout at all, which is what the settings file
            // keys are for.
            Settings::get().apply_imported_thread_themes(
                M::imported_thread_themes(app.layoutDocument),
                backend_settings_once().appearance);
        } else if (loaded.document && restoring) {
            app.layoutDocument = *loaded.document;
        } else {
            M::LegacyLayout legacy;
            if (restoring) {
                legacy.openTabs = Settings::get().get_open_tabs();
                legacy.pinnedTabs = Settings::get().get_pinned_tabs();
                legacy.activeTab = Settings::get().get_active_tab();
                if (!Settings::get().get_tab_layout().empty())
                    legacy.tabLayout = nlohmann::json::parse(Settings::get().get_tab_layout(),
                                                             nullptr, false);
                legacy.splitOpen = Settings::get().get_split_open();
                legacy.splitRatio = hanabi::clamp_split_ratio(Settings::get().get_split_ratio());
                legacy.left = Settings::get().get_split_pane(0);
                legacy.right = Settings::get().get_split_pane(1);
                legacy.focusedPane = Settings::get().get_split_focused_pane();
            }
            legacy.lastSession = Settings::get().get_last_session();
            legacy.sidebarCollapsed = Settings::get().get_sidebar_collapsed();
            legacy.frame = M::LayoutFrame{0.0, 0.0,
                                          static_cast<double>(Settings::get().get_window_width()),
                                          static_cast<double>(Settings::get().get_window_height())};
            app.layoutDocument = M::layout_migrate_legacy(legacy);
        }
        // A layout saved against another endpoint names that endpoint's
        // threads, and their attaches here may well fail. The tabs stay
        // anyway. This used to drop them and keep the sidebar, on the
        // theory that a malformed file was the typo worth protecting
        // against -- but a renamed or repointed endpoint id is a valid
        // file, so an ordinary settings edit produced an empty document
        // that the periodic save then wrote over the real one. A pane
        // saying why it can't attach is recoverable; a forgotten window
        // isn't, and closing a tab stays the reader's move. The original
        // tag stays too, since claiming these threads for this endpoint
        // would only hide what happened. An imported layout is retagged,
        // because the reader pointed at that file on purpose.
        if (app.backendError.empty()) {
            const std::string savedFor =
                app.layoutDocument.extra.value("backend_endpoint", std::string{});
            if (!imported.result.document && !savedFor.empty() &&
                savedFor != app.backendEndpointId &&
                M::layout_has_tabs(app.layoutDocument)) {
                std::fprintf(stderr,
                             "[layout] kept the tabs saved for endpoint %s; "
                             "this launch is %s\n",
                             savedFor.c_str(), app.backendEndpointId.c_str());
                app.raise_toast("These tabs were saved for another endpoint, so they "
                                "may not attach here. Nothing was closed.",
                                "", ecs::AppComponent::ToastUndo::None);
            } else {
                app.layoutDocument.extra["backend_endpoint"] = app.backendEndpointId;
            }
        }
        app.layoutDocumentPending = true;
        // A fresh install opens on the welcome tour. An older settings
        // file without the key already read as seen, and a layout with
        // tabs wins too: the tour never lands over work.
        if (!Settings::get().get_seen_welcome() &&
            !imported.result.document &&
            !M::layout_has_tabs(app.layoutDocument)) {
            Settings::get().set_seen_welcome(true);
            app.requestOpenTab = M::surface_tab_id(M::Surface::Welcome);
            app.requestOpenTabKeep = true;
        }
        // The page this launch opens, now that the document is known.
        // HANABI_WEB_PANEL names one outright, which is how a make target
        // lands somebody on the page they asked for: its tab opens, or
        // takes the focus where it already lives. "off" opens and focuses
        // nothing, and it closes nothing either, since a page in the layout
        // is the reader's work. An id the file no longer holds opens
        // nothing rather than somebody else's link.
        //
        // The drawer's remembered panel migrates here, once. If the layout
        // holds no Browser tab yet, that panel becomes one; either way the
        // setting is cleared, because the document is the persistence from
        // now on and closing the tab has to stick.
        {
            const char* asked = std::getenv("HANABI_WEB_PANEL");
            const std::string want =
                asked != nullptr && *asked != '\0' ? asked : "";
            const std::string remembered = Settings::get().get_web_panel();
            std::string migration;
            if (want != "off" && M::browser_tab_ids(app.layoutDocument).empty())
                if (const api::WebPanel* panel =
                        app.backendSettings.web_panel(remembered))
                    migration = M::web_entrance_tab_id(*panel);
            std::string request = migration;
            if (want != "off" && !want.empty())
                if (const api::WebPanel* panel = app.backendSettings.web_panel(want))
                    request = M::web_entrance_tab_id(*panel);
            if (!migration.empty() && migration != request) {
                // The launch asked for a different page than the drawer
                // left open. Both survive; the asked-for one is where the
                // reader lands.
                M::LayoutOpen background;
                background.background = true;
                M::layout_open(app.layoutDocument, migration, background);
            }
            if (!remembered.empty()) Settings::get().set_web_panel("");
            if (!request.empty()) {
                app.requestOpenTab = request;
                app.requestOpenTabKeep = true;
                app.view = ecs::SmartView::Chat;
            }
        }
        // Where the reader was standing in that layout. Trimmed against the
        // document on the first frame, so a path naming panes this layout
        // doesn't have lands on the nearest level that exists.
        app.paneZoomEnabled = Settings::get().pane_zoom_enabled();
        if (restoring)
            app.paneZoom.path =
                M::pane_zoom_decode(Settings::get().get_pane_zoom_path());
        // What the warm open below paints: the focused pane's conversation.
        if (const M::LayoutWindow* window = app.layoutDocument.live_window()) {
            const auto panes = M::layout_panes(*window);
            if (!panes.empty())
                app.restoreActiveId = panes[M::layout_focused_pane(*window)].selected;
            if (M::is_reserved_tab(app.restoreActiveId)) app.restoreActiveId.clear();
        }
        app.splitRatio = hanabi::clamp_split_ratio(Settings::get().get_split_ratio());
        // A layout file that couldn't be read has to be said out loud. The
        // reader asked for somebody else's windows and got their own saved
        // ones, which looks plausible enough to waste an afternoon on.
        if (imported.requested && !imported.result.document)
            app.raise_toast("Couldn't import the layout file: " + imported.result.error +
                                ". Opened the saved layout instead.",
                            "", ecs::AppComponent::ToastUndo::None);
    }
    app.expandedParents = Settings::get().get_expanded_parents();
    // The lit saved view comes back only if the store still has it; a view
    // deleted on another day is not resurrected as a dangling id.
    if (const std::string& sv = Settings::get().get_selected_view();
        !sv.empty() && Settings::get().saved_views().find(sv) != nullptr)
        app.savedViewId = sv;
    // The panel gets the same question now: a panel hidden while it was
    // lit isn't in the store, and
    // taking its name on trust opened the app on that panel's carve with no
    // row lit anywhere. The store answers, so Spaces (a board now) and
    // Settings land on Home by the same rule, and Settings takes the
    // correction too rather than keeping the stale name to save later.
    app.sidebarPanel = Settings::get().saved_views().restored_panel(
        Settings::get().get_sidebar_panel());
    Settings::get().set_sidebar_panel(app.sidebarPanel);
    for (const auto& key : Settings::get().get_collapsed_sections())
        app.collapsedFolders.insert(key);
    // WARM-OPEN the restored active thread from the disk cache RIGHT NOW,
    // before the first frame, so a relaunch paints the cached conversation
    // instead of flashing the Home screen until the network list/transcript
    // arrive (the owner: "it defaults to the last thread but shows Home until it
    // loads — looks like a bug"). We're already on that thread (selectedId), so
    // show its content. Only when the http cache has a stored transcript for
    // it; otherwise leave the normal async open path (TabFlowSystem restores
    // the tab once the list loads). Guarded to the http backend (the mock
    // doesn't cache).
    if (!app.restoreActiveId.empty() && app.backend_label == "http") {
        if (auto cached = api::disk_cache::load_transcript(app.restoreActiveId)) {
            app.pane().openSession = std::move(*cached);
            app.pane().note_transcript_reset();
            app.pane().selectedId = app.restoreActiveId;
            app.pane().transcriptState = ecs::LoadState::Loaded;
            app.view = ecs::SmartView::Chat;  // paint the transcript, not Home
            // A background refresh still runs (requestListRefresh below +
            // TabFlowSystem's tab restore), swapping in fresh data when it lands.
            app.transcriptCache.put(*app.pane().openSession);
        }
    }

    for (const auto& key : Settings::get().get_collapsed_shelves())
        app.collapsedShelves.insert(key);

    // Layout singleton.
    auto& layoutEntity = EntityHelper::createEntity();
    auto& layoutComp = layoutEntity.addComponent<ecs::LayoutComponent>();
    // Restore the persisted sidebar fold state (survives relaunch — see
    // Settings::get_sidebar_collapsed). The toggle writes it back on flip.
    // The document is the answer, imported or saved: setup above folded an
    // unstated sidebar back to this client's own, so there's one value to read.
    layoutComp.sidebarCollapsed = app.layoutDocument.sidebar.collapsed;
    layoutComp.sidebarAnimCollapsed = layoutComp.sidebarCollapsed;
    layoutComp.sidebarWidth = static_cast<float>(std::clamp(
        app.layoutDocument.sidebar.width, 200.0, 560.0));
    layoutComp.sidebarAnimWidth = layoutComp.sidebarAnimTarget =
        layoutComp.sidebarAnimFrom =
            layoutComp.sidebarCollapsed ? layoutComp.sidebarRailWidth
                                        : layoutComp.sidebarWidth;

    // Tab strip singleton.
    auto& stripEntity = EntityHelper::createEntity();
    stripEntity.addComponent<ecs::TabStripComponent>();

    Settings::get().auto_save_enabled = true;
}

// Register the full system pipeline into a SystemManager. Shared by the
// windowed and headless (screenshot) paths so both render identically.
// Books the systems since the last marker under one prof label
// (util/prof.h segment). Costs one bool read a marker when the
// profiler is off.
struct ProfMarkerSystem : afterhours::System<> {
    const char* label;
    explicit ProfMarkerSystem(const char* l) : label(l) {}
    [[nodiscard]] bool should_iterate() const override { return false; }
    void once(float) override { hanabi::prof::segment(label); }
};

static void build_systems(afterhours::SystemManager& sm) {
    using namespace afterhours;
    const auto marker = [&sm](const char* label) {
        sm.register_update_system(std::make_unique<ProfMarkerSystem>(label));
    };
    marker(nullptr);
    hanabi::gfx::pre_frame_hook() = &ecs::render_backdrop_gpu_pass;

    // CRITICAL: populate the InputCollector each frame. add_singleton_components
    // (preload) only ADDS the collector component; the InputSystem that FILLS it
    // (raw keys -> mapped actions: TextBackspace, WidgetPress/Enter, etc.) is a
    // SEPARATE registration that was never made — so ctx.pressed(WidgetPress)
    // and pressed_or_repeat(TextBackspace) never fired. Result: Enter didn't
    // send and Backspace didn't delete (typing worked because that's the char
    // queue, a different path). Must run BEFORE the UI pre-layout bridge, which
    // READS the collector into the UIContext.
    afterhours::input::register_update_systems(sm);
    // The window's CURRENT size, refetched every frame, BEFORE the UI bridge
    // reads the mouse. afterhours letterboxes the pointer against
    // ProvidesCurrentResolution (input_system.h letterboxed_mouse_position ->
    // window_manager::window_to_content), while paint and this app's own
    // layout use the real window 1:1. Nothing here kept that resolution
    // current: it was written once at launch from Settings and again by the
    // scripted `resize` (gfx_resize.h), so a native drag, a restored frame
    // that differed from Settings, or the constrain-to-screen on first frame
    // left it stale -- and a window 60 px taller than the recorded size put a
    // 30 px letterbox bar the pointer crossed and the paint did not: hover
    // and clicks landed one row above the pointer, in every pane. Measured
    // with HANABI_POINTER_PROBE (pointer_probe.mm) through AppKit's own
    // event path. CollectCurrentResolution is the library's own refresher
    // (window_manager.h); registered here it runs before the pre-layout
    // bridge below, so the frame that reads the pointer already has the size
    // the pointer was delivered in.
    afterhours::window_manager::register_update_systems(sm);

    ui_imm::registerUIPreLayoutSystems(sm);
    marker("seg.input_prelayout");

    sm.register_update_system(ecs::make_widget_retire_system());

    // Data + layout must run before UI-creating systems.
    sm.register_update_system(ecs::make_tab_flow_system());
    sm.register_update_system(ecs::make_send_routing_system());
    sm.register_update_system(ecs::make_loader_system());
    sm.register_update_system(ecs::make_artifact_fetch_system());
    sm.register_update_system(ecs::make_memory_system());
    sm.register_update_system(ecs::make_issue_system());
    sm.register_update_system(ecs::make_layout_system());
    marker("seg.data_layout");

    // Ahead of every UI-creating system: a rotation lands the new palette
    // before this frame's widgets read their colours, so a flip is never half
    // a frame old.
    sm.register_update_system(ecs::make_theme_rotation_system());
    sm.register_update_system(ecs::make_command_system());
    marker("seg.prep_theme_command");

    // Resolve Esc before anything reads it, so one keystroke means one thing.
    sm.register_update_system(
        ecs::make_scrollbar_occlusion_reset_system());
    sm.register_update_system(ecs::make_escape_system());
    // The pinch and the zoom root: after Escape's ladder and this frame's
    // layout, before focus routing decides where the caret goes.
    sm.register_update_system(ecs::make_pane_zoom_system());
    // Same for Up/Down, which the composer, the transcript and the lists all
    // want.
    sm.register_update_system(ecs::make_arrow_system());
    marker("seg.prep_escape_zoom_arrow");
    sm.register_update_system(ecs::make_inbox_triage_system());
    sm.register_update_system(ecs::make_bulk_select_system());
    sm.register_update_system(ecs::make_activate_system());
    marker("seg.prep_triage_bulk");
    // And for the focus ring: decided once, ahead of every widget, so nothing
    // renders a ring the keyboard has not earned (ui/focus_visible.h).
    sm.register_update_system(ecs::make_focus_visible_system());
    // Cmd+Backspace turns into a selection here, and the focused field's own
    // Backspace deletes it later this frame -- so this has to be ahead of the
    // UI systems that build the fields (text_edit_chords_system.h).
    sm.register_update_system(ecs::make_text_edit_chords_system());
    // Where a bare keystroke and a pane click put the caret. Ahead of the UI
    // systems for the same reason: the composer built later this frame is what
    // adopts the character (ecs/focus_routing.h).
    sm.register_update_system(ecs::make_focus_routing_system());
    marker("seg.prep_focus");
    // Pasted images / dropped files become composer attachments here, before
    // systems: MainPaneSystem reserves the composer strip from that list.
    sm.register_update_system(ecs::make_attachment_intake_system());
    marker("seg.prep");

    // UI-creating systems (draw order: later on top).
    sm.register_update_system(ecs::make_sidebar_system());
    sm.register_update_system(ecs::make_main_pane_system());
    sm.register_update_system(ecs::make_tab_bar_system());
    sm.register_update_system(ecs::make_settings_system());
    sm.register_update_system(ecs::make_shortcuts_system());
    sm.register_update_system(ecs::make_bug_report_system());
    sm.register_update_system(ecs::make_markup_system());
    sm.register_update_system(ecs::make_capture_helper_system());
    sm.register_update_system(ecs::make_plugin_system());
    sm.register_update_system(ecs::make_companion_container_system());
    sm.register_update_system(ecs::make_companion_system());
    sm.register_update_system(ecs::make_new_thread_system());
    sm.register_update_system(ecs::make_catalog_board_panels_system());
    sm.register_update_system(ecs::make_palette_system());
    sm.register_update_system(ecs::make_rename_modal_system());
    sm.register_update_system(ecs::make_view_editor_system());
    sm.register_update_system(ecs::make_artifact_viewer_system());
    sm.register_update_system(ecs::make_toast_system());
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
    // Test-only: the flat marker the capture receipt is proven on. Draws
    // nothing until a script switches it on.
    sm.register_update_system(hanabi::e2e_unit::make_capture_marker_system());
#endif
    // Auth overlay draws on top of everything (login gates the app). No-op
    // unless AppComponent::showAuth is true, so it costs nothing when auth is
    // not configured.
    sm.register_update_system(ecs::make_auth_system());
    sm.register_update_system(ecs::make_tooltip_system());
    marker("seg.ui_build");

    // Post-layout (autolayout, interactions).
    ui_imm::registerUIPostLayoutSystems(sm);
    marker("seg.postlayout");
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
    // After HandleClicks: what the pointer pipeline decided on a press frame,
    // for the scripts' `dump_last_press`.
    sm.register_update_system(hanabi::e2e_unit::make_click_observer_system());
#endif
    sm.register_update_system(ecs::make_scroll_snap_system());
    sm.register_update_system(ecs::make_pointer_state_system());
    sm.register_update_system(
        ecs::make_scrollbar_occlusion_system());
    sm.register_update_system(
        ecs::make_publish_accessibility_system());
    sm.register_update_system(
        ecs::make_accessibility_action_system());
    sm.register_update_system(ecs::make_keyboard_claim_system());
    sm.register_update_system(ecs::make_char_backlog_system());
    marker("seg.post");

    // Render systems.
    sm.register_render_system(std::make_unique<ProfMarkerSystem>("seg.render_start"));
    sm.register_render_system(std::make_unique<MainRenderSystem>());
    // Hanabi-side eased scrolling: runs BEFORE the UI render systems read
    // scroll_offset, gliding the offset toward the wheel's destination so
    // scrolling isn't stepped/"chunky" (works against pinned afterhours; idles
    // if the vendor smooth-scroll patch is present). No-op with
    // HANABI_SCROLL_SMOOTH=1. Safe with the transcript follow-latch (a pin to
    // the end is detected as a snap, not eased).
    ui_imm::registerUIRenderSystems(sm);
    sm.register_render_system(std::make_unique<ProfMarkerSystem>("seg.render"));
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
    sm.register_render_system(
        std::make_unique<hanabi::a11y::RegisterAccessibleNames>());
#endif
}

// The WINDOWED e2e runner (defined after the e2e headers below; no-ops when
// the build has no e2e support or HANABI_E2E_WINDOWED is unset).
static void windowed_e2e_arm(const std::string& script);
static void request_test_opens(ecs::AppComponent* app);
static void apply_test_knobs(ecs::AppComponent* app);
static void windowed_e2e_register_handlers(afterhours::SystemManager& sm);
static void windowed_e2e_load_script();
static void windowed_e2e_tick(float dt);
static int windowed_e2e_exit_code();  // -1 when not a windowed e2e run
static bool windowed_e2e_running();   // a script is loaded and not finished

static void app_init() {
    // app_init runs AFTER graphics::run has created the Metal/Cocoa window + GPU
    // context. Profiling (2026-08-02) showed that window+GPU init is ~130-220ms
    // (cold: up to ~1.4s on the first launch after a build, as Metal compiles
    // its pipeline/shader cache + dyld warms) while ALL of our own init below is
    // ~3ms. So the historical single "Startup" number was dominated by
    // unavoidable OS/Metal window creation inside the vendored backend, not our
    // code. We now log BOTH: `Gfx init` (window+GPU, from process start to here)
    // and `App init` (our preload+state+systems), so the metric reflects what
    // hanabi actually controls. See afterhours_gaps.md (graphics-init cost).
    auto gfxReady = std::chrono::high_resolution_clock::now();
    auto gfxMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                     gfxReady - app_state::startTime).count();

    // HANABI_STARTUP_PROF=1: emit a sub-millisecond breakdown of our OWN
    // App-init phases so we can attribute the launch cost. Off by default (the
    // steady-state startup log below is enough for the perf gate). Uses micros
    // because every one of these phases is <1ms — a ms-granularity log would
    // round them all to 0 and hide where App-init's few ms actually go.
    const bool prof = [] {
        const char* v = std::getenv("HANABI_STARTUP_PROF");
        return v && *v && std::string(v) != "0";
    }();
    auto us_since = [](auto a, auto b) {
        return std::chrono::duration_cast<std::chrono::microseconds>(b - a)
            .count();
    };
    auto t0 = std::chrono::high_resolution_clock::now();

    Preload::get().init(product_branding::kAppName);
    auto t1 = std::chrono::high_resolution_clock::now();
    Preload::get().make_singleton();
    auto t2 = std::chrono::high_resolution_clock::now();
    setup_app_state();
    auto t3 = std::chrono::high_resolution_clock::now();

    static afterhours::SystemManager sm;
    app_state::systemManager = &sm;
    windowed_e2e_register_handlers(sm);
    build_systems(sm);
    windowed_e2e_load_script();
    auto t4 = std::chrono::high_resolution_clock::now();

    auto readyTime = t4;
    auto appMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                     readyTime - gfxReady).count();
    auto startupMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         readyTime - app_state::startTime).count();
    // Startup = total (kept for the perf gate + back-compat); the split shows
    // where it goes.
    log_info("Startup: {} ms", startupMs);
    log_info("  Gfx init: {} ms (window + GPU/Metal context — vendored/OS)",
             gfxMs);
    log_info("  App init: {} ms (preload + state + systems — ours)", appMs);
    if (prof) {
        log_info("  [prof] Preload::init   : {} us (files::init)", us_since(t0, t1));
        log_info("  [prof] make_singleton  : {} us (font load + UI plugin)", us_since(t1, t2));
        log_info("  [prof] setup_app_state : {} us (settings + client + cache)", us_since(t2, t3));
        log_info("  [prof] build_systems   : {} us", us_since(t3, t4));
    }
    fflush(stdout);
}

// The windowed frame diagnostic. HANABI_IDLE_DIAG_SECS=<n> measures n
// seconds of the real loop after HANABI_IDLE_DIAG_WARMUP_SECS (default 0)
// have let launch settle, then quits. It reports presented drawables
// beside rendered frames, because the pair is the whole question for an
// animated backdrop: a fast frame behind a texture that steps twice a
// second still reads as a slideshow, and a rendered count on its own
// can't tell the two apart. Backdrop counters come from the profiler, so
// run it with HANABI_PROF=1 to see them.
//
// HANABI_IDLE_DIAG_TOGGLE_AT=1,3 also folds the sidebar at those seconds
// of the measured window, the way a click does -- the state flips at the
// end of a rendered frame, settings write included, with no synthetic
// input afterwards to rescue the animation -- and prints every frame for
// a second after each flip. The scripted harness can't answer this one:
// it forces full cadence, so a fold the frame policy never wakes for
// looks smooth there and nowhere else.
struct IdleDiagnostic {
    int seconds = 0;
    double warmup = 0.0;
    std::vector<double> toggles;
    bool armed = false;
    bool measuring = false;
    std::uint64_t firstUs = 0, startUs = 0;
    unsigned long long startCpu = 0, startAllocs = 0, startProcessCpu = 0;
    unsigned long long callbacks = 0, frames = 0;
    std::size_t presentedAtStart = 0;
    hanabi::prof::Snapshot countersAtStart;
    unsigned long long frameCpu0 = 0;
    double frameCpuMs = 0.0, worstFrameMs = 0.0;
    double toggleAt = -1.0;  // measured seconds of the latest flip
    std::size_t nextToggle = 0;
};

static IdleDiagnostic& idle_diagnostic() {
    static IdleDiagnostic d = [] {
        IdleDiagnostic out;
        const char* value = std::getenv("HANABI_IDLE_DIAG_SECS");
        out.seconds = value != nullptr && *value != '\0' ? std::atoi(value) : 0;
        if (const char* w = std::getenv("HANABI_IDLE_DIAG_WARMUP_SECS"); w && *w)
            out.warmup = std::atof(w);
        if (const char* t = std::getenv("HANABI_IDLE_DIAG_TOGGLE_AT"); t && *t) {
            std::string spec(t);
            std::size_t i = 0;
            while (i < spec.size()) {
                std::size_t j = spec.find(',', i);
                if (j == std::string::npos) j = spec.size();
                out.toggles.push_back(std::atof(spec.substr(i, j - i).c_str()));
                i = j + 1;
            }
        }
        return out;
    }();
    return d;
}

static double idle_diag_seconds(const IdleDiagnostic& d, std::uint64_t nowUs) {
    return static_cast<double>(nowUs - d.startUs) / 1000000.0;
}

static void record_idle_diagnostic(bool rendered, std::uint64_t nowUs) {
    IdleDiagnostic& d = idle_diagnostic();
    if (d.seconds <= 0) return;
    if (!d.armed) {
        d.armed = true;
        d.firstUs = nowUs;
        hanabi::resize_drive::presented_probe_install();
    }
    if (!d.measuring) {
        if (static_cast<double>(nowUs - d.firstUs) / 1000000.0 < d.warmup) return;
        d.measuring = true;
        d.startUs = nowUs;
        d.startCpu = hanabi::prof::cpu_nanos();
        d.startProcessCpu = hanabi::prof::process_cpu_nanos();
        d.startAllocs = hanabi::prof::alloc_count();
        d.presentedAtStart = hanabi::resize_drive::presented_ms().size();
        d.countersAtStart = hanabi::prof::snapshot();
    }
    ++d.callbacks;
    if (rendered) {
        ++d.frames;
        d.frameCpu0 = hanabi::prof::cpu_nanos();
    }

    const double elapsed = idle_diag_seconds(d, nowUs);
    if (elapsed < static_cast<double>(d.seconds)) return;
    // Let the drawables already handed over reach the screen, so the
    // presented count isn't short by whatever was in flight.
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const std::vector<double> presentedAll = hanabi::resize_drive::presented_ms();
    std::vector<double> gaps;
    const std::size_t presented =
        presentedAll.size() > d.presentedAtStart
            ? presentedAll.size() - d.presentedAtStart
            : 0;
    for (std::size_t i = d.presentedAtStart + 1; i < presentedAll.size(); ++i)
        gaps.push_back(presentedAll[i] - presentedAll[i - 1]);
    std::sort(gaps.begin(), gaps.end());
    const auto pct = [&gaps](double q) {
        if (gaps.empty()) return 0.0;
        return gaps[static_cast<std::size_t>(q * static_cast<double>(gaps.size() - 1))];
    };
    const double cpuMs = static_cast<double>(hanabi::prof::cpu_nanos() - d.startCpu) /
                         1000000.0;
    const unsigned long long allocations =
        hanabi::prof::alloc_count() - d.startAllocs;
    const auto counter = [&d](const char* label) {
        const auto now = hanabi::prof::table().find(label);
        return (now == hanabi::prof::table().end() ? 0ULL : now->second.calls) -
               hanabi::prof::snapshot_calls(d.countersAtStart, label);
    };
    const double processCpuMs =
        static_cast<double>(hanabi::prof::process_cpu_nanos() -
                            d.startProcessCpu) / 1000000.0;
    std::printf("IdleActivity: wall=%.3fs callbacks=%llu frames=%llu "
                "cpu_ms_per_sec=%.3f process_cpu_ms_per_sec=%.3f "
                "allocs_per_sec=%.1f "
                "cpu_ms_per_frame=%.4f allocs_per_frame=%.1f\n",
                elapsed, d.callbacks, d.frames, cpuMs / elapsed,
                processCpuMs / elapsed,
                static_cast<double>(allocations) / elapsed,
                d.frames == 0 ? 0.0 : cpuMs / static_cast<double>(d.frames),
                d.frames == 0 ? 0.0
                              : static_cast<double>(allocations) /
                                    static_cast<double>(d.frames));
    std::printf("Presented: presented=%zu presented_fps=%.2f gap_p50_ms=%.1f "
                "gap_p95_ms=%.1f gap_max_ms=%.1f backdrop_installed=%llu "
                "backdrop_async=%llu backdrop_sync=%llu\n",
                presented, static_cast<double>(presented) / elapsed, pct(0.5),
                pct(0.95), gaps.empty() ? 0.0 : gaps.back(),
                counter("smoke.installed"), counter("smoke.async_regen"),
                counter("smoke.sync_regen"));
    std::printf("FrameCpu: mean_ms=%.3f worst_ms=%.3f callback_cpu_ms_per_sec=%.3f\n",
                d.frames == 0 ? 0.0 : d.frameCpuMs / static_cast<double>(d.frames),
                d.worstFrameMs, (cpuMs - d.frameCpuMs) / elapsed);
    // Footprint beside the CPU, because the windowed process isn't the
    // headless one: drawables, AppKit and the post-frame catalog work all
    // live only here, and external footprint/vmmap hang on this Mac.
    {
        task_vm_info_data_t vm{};
        mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
        if (task_info(mach_task_self(), TASK_VM_INFO,
                      reinterpret_cast<task_info_t>(&vm), &count) == KERN_SUCCESS) {
            const auto heap = hanabi::soak::heap_in_use();
            std::printf("Memory: phys=%llu rss_kb=%ld heap=%zu blocks=%u gpu=%llu "
                        "internal=%llu compressed=%llu device=%llu graphics=%lld "
                        "gpu_ledger=%zu\n",
                        (unsigned long long)vm.phys_footprint, hanabi::soak::rss_kb(),
                        heap.bytes, heap.count, hanabi::gpu::device_bytes(),
                        (unsigned long long)vm.internal,
                        (unsigned long long)vm.compressed,
                        (unsigned long long)vm.device,
                        (long long)vm.ledger_tag_graphics_footprint,
                        hanabi::gpu::ledger_bytes());
        }
    }
    {
        auto q = afterhours::EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::AppComponent>()
                     .gen();
        if (!q.empty()) {
            auto& app = q[0].get().get<ecs::AppComponent>();
            std::size_t messages = 0, message_cap = 0;
            for (const auto& pane : app.panes)
                if (pane.openSession) {
                    messages += pane.openSession->messages.size();
                    message_cap += pane.openSession->messages.capacity();
                }
            std::printf("Holders: sessions=%zu/%zu children=%zu/%zu summary=%zu "
                        "search=%zu search_text=%zu docs=%zu vocab=%zu messages=%zu/%zu "
                "cache=%zu live=%zu known_modes=%zu list_pending=%d cold=%zu "
                "cold_bytes=%zu cold_children=%zu cold_child_bytes=%zu\n",
                        app.sessions.size(), app.sessions.capacity(),
                        app.subagentSessions.size(), app.subagentSessions.capacity(),
                        sizeof(api::SessionSummary),
                        app.searchIndex.index.accounted_bytes(),
                        app.searchIndex.index.bytes(), app.searchIndex.index.size(),
                        app.searchIndex.index.vocabulary(), messages, message_cap,
                        app.transcriptCache.size(), app.liveSubs.size(),
                app.knownControlModes.size(), app.listPending ? 1 : 0,
                app.coldSessions.size(), app.coldSessions.file_bytes(),
                app.coldChildren.size(), app.coldChildren.file_bytes());
        }
    }
    {
        auto q = afterhours::EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::AppComponent>()
                     .gen();
        if (!q.empty()) {
            auto& app = q[0].get().get<ecs::AppComponent>();
            // Why the hot catalog is the size it is, and whether the
            // panels the layout restored are still standing.
            for (int k = 0; k < 2; ++k) {
                const auto& rows = k ? app.subagentSessions : app.sessions;
                std::size_t archived = 0, working = 0, starred = 0, hidden = 0;
                for (const auto& row : rows) {
                    archived += ecs::model::is_archived(row);
                    working += row.state == api::ThreadState::Working ||
                               row.state == api::ThreadState::Running;
                    starred += row.starred;
                    hidden += row.hidden;
                }
                std::printf(
                    "CatalogDiag: %s n=%zu archived=%zu working=%zu "
                    "starred=%zu hidden=%zu\n",
                    k ? "children" : "roots", rows.size(), archived, working,
                    starred, hidden);
            }
            std::printf("Panels: panes=%zu groups=%d visible=%d\n",
                        app.panes.size(), app.groupCount, app.visiblePaneCount);
        }
    }
    {
        thread_act_array_t threads = nullptr;
        mach_msg_type_number_t count = 0;
        if (task_threads(mach_task_self(), &threads, &count) == KERN_SUCCESS) {
            std::vector<double> cpu;
            for (mach_msg_type_number_t i = 0; i < count; ++i) {
                thread_basic_info_data_t info{};
                mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
                if (thread_info(threads[i], THREAD_BASIC_INFO,
                                reinterpret_cast<thread_info_t>(&info),
                                &n) == KERN_SUCCESS)
                    cpu.push_back(
                        (info.user_time.seconds + info.system_time.seconds) *
                            1000.0 +
                        (info.user_time.microseconds +
                         info.system_time.microseconds) /
                            1000.0);
                mach_port_deallocate(mach_task_self(), threads[i]);
            }
            vm_deallocate(mach_task_self(),
                          reinterpret_cast<vm_address_t>(threads),
                          count * sizeof(thread_t));
            std::sort(cpu.begin(), cpu.end(), std::greater<>());
            std::printf("Threads: n=%zu cpu_ms=", cpu.size());
            for (std::size_t i = 0; i < std::min<std::size_t>(cpu.size(), 12);
                 ++i)
                std::printf("%s%.0f", i ? "," : "", cpu[i]);
            std::printf("\n");
        }
    }
    std::printf("Window: %.0fx%.0f scale=%.2f vertices=%d/%d commands=%d/%d\n",
                hanabi::viewport::width(), hanabi::viewport::height(),
                hanabi::viewport::scale(),
                hanabi::draw_budget::counts().last_vertices,
                hanabi::draw_budget::counts().max_vertices,
                hanabi::draw_budget::counts().last_commands,
                hanabi::draw_budget::counts().max_commands);
    metal_graphics_census();
    hanabi::heapwalk::dump_sizes(0);
    std::fflush(stdout);
    afterhours::graphics::request_quit();
}

// The end of a rendered frame, for the diagnostic above: file the frame
// while a fold is being watched, then flip the sidebar if one is due.
// Flipping here, after the systems and the post-frame work, leaves the
// layout exactly where a click leaves it -- LayoutSystem already ran, so
// the tween hasn't started and the next callback's signals are the real
// ones.
static void idle_diagnostic_frame_end() {
    IdleDiagnostic& d = idle_diagnostic();
    if (d.seconds <= 0 || !d.measuring) return;
    const auto nowUs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    const double t = idle_diag_seconds(d, nowUs);
    const double frameMs =
        static_cast<double>(hanabi::prof::cpu_nanos() - d.frameCpu0) / 1.0e6;
    d.frameCpuMs += frameMs;
    d.worstFrameMs = std::max(d.worstFrameMs, frameMs);
    auto* layout = ecs::find_singleton<ecs::LayoutComponent>();
    if (layout == nullptr) return;
    if (d.toggleAt >= 0.0 && t - d.toggleAt <= 1.0) {
        std::printf("[frame-diag] frame t=%.3f cpu_ms=%.3f sidebar_w=%.1f "
                    "anim_t=%.3f collapsed=%d\n",
                    t,
                    frameMs,
                    static_cast<double>(layout->sidebarAnimWidth),
                    static_cast<double>(layout->sidebarAnimT),
                    layout->sidebarCollapsed ? 1 : 0);
        std::fflush(stdout);
    }
    if (d.nextToggle >= d.toggles.size() || t < d.toggles[d.nextToggle]) return;
    ++d.nextToggle;
    const unsigned long long cpu0 = hanabi::prof::cpu_nanos();
    const auto wall0 = std::chrono::steady_clock::now();
    layout->sidebarCollapsed = !layout->sidebarCollapsed;
    Settings::get().set_sidebar_collapsed(layout->sidebarCollapsed);
    d.toggleAt = t;
    std::printf("[frame-diag] toggle t=%.3f collapsed=%d flip_cpu_ms=%.3f "
                "flip_wall_ms=%.3f sidebar_w=%.1f anim_t=%.3f\n",
                t, layout->sidebarCollapsed ? 1 : 0,
                static_cast<double>(hanabi::prof::cpu_nanos() - cpu0) / 1.0e6,
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - wall0)
                    .count(),
                static_cast<double>(layout->sidebarAnimWidth),
                static_cast<double>(layout->sidebarAnimT));
    std::fflush(stdout);
}

extern "C" bool metal_mark_frame_begin(void);
extern "C" void metal_mark_frame_end(void);
extern "C" unsigned metal_sync_draw_count(void);
extern "C" void metal_live_resize_frame_begin(void);
extern "C" void metal_live_resize_frame_capture(void);
extern "C" void metal_live_resize_frame_end(void);

// The frame callback. A draw that arrives while a frame is already running
// -- AppKit's zoom animation pumping a nested run loop inside a system, say
// -- is refused here rather than opening a second Sokol pass inside the
// first (see sokol_impl.mm). This is the choke point every synchronous draw
// goes through, including the library's resize draw.
static void app_frame_body();
static void persist_app_state_periodically();
static void app_frame() {
    if (!metal_mark_frame_begin()) return;
    app_frame_body();
    metal_mark_frame_end();
}

// The work that lands after the frame: menu counts, the Spotlight catalog
// and notification transitions, plus the auth poll and the new-task
// request the menu bar left. It is a function rather than the tail of
// app_frame_body so the click sweep can measure a step whole -- the
// headless loop never ran this work, which is exactly where the resize
// stall hid (docs/perf/RESIZE.md). The native calls no-op unbundled, so
// the sweep runs the shipping code rather than a copy of it.
static void post_frame_work() {
    hanabi::prof::Scope _ppost("frame.post_work");
    // Reflect the current blocked count onto the menu-bar title + status row.
    // `ecs::model::in_blocked_view` is the ONE rule -- Blocked OR Failed, the
    // same predicate the sidebar's Blocked badge counts and the reference app's own
    // `case .blocked` filter uses. This read its own `tag == Blocked` until
    // feat/vis-statusmove, so the menu bar said 3 where the badge said 6.
    // menubar_set_blocked no-ops when unchanged.
    // Also service requestNewTask here (open composer) so the menu action lands
    // even on a frame where no system consumed it.
    {
        auto q = afterhours::EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::AppComponent>()
                     .gen();
        if (!q.empty()) {
            auto& app = q[0].get().get<ecs::AppComponent>();
            if (app.requestNewTask) {
                app.requestNewThread = true;
                app.requestNewTask = false;
            }

            // Phase AUTH: drive the device-code flow. Poll on a schedule (the
            // flow rate-limits itself to once per `interval`), and react to
            // terminal states: on Success persist the token + rebuild the live
            // client to the http backend so the app switches from the login
            // overlay to real data; the offline escape keeps the mock client.
            // Don't touch the flow while the deferred begin() is still in
            // flight on the worker thread (DeviceCodeFlow is not thread-safe).
            // LoaderSystem clears authBeginPending once begin() resolves; until
            // then the overlay simply shows its pre-code state.
            if (app.showAuth && app.authFlow && !app.authBeginPending) {
                using S = api::DeviceCodeFlow::State;
                app.authFlow->poll_step(now_epoch_seconds());
                if (app.authFlow->current_state() == S::Success) {
                    api::StoredToken tok;
                    tok.access_token = app.authFlow->token();
                    tok.refresh_token = app.authFlow->refresh_token();
                    api::save_token(tok);  // never logged
                    api::Config cfg = app.authConfig;
                    cfg.token = tok.access_token;
                    cfg.backend = "http";
                    app.backendBaseConfig = cfg;
                    if (auto env = api::environment_endpoint(cfg);
                        !app.backendSettings.endpoints.empty())
                        app.backendSettings.endpoints.front() = std::move(*env);
                    app.client = api::with_chat_providers(api::make_client(cfg),
                                                          app.backendSettings);
                    app.on_client_replaced();
                    app.backend_label =
                        app.client ? app.client->backend_label() : "none";
                    app.showAuth = false;
                    app.requestListRefresh = true;
                    // A different client is about to read this window's
                    // choices; a pending settings burst goes to disk
                    // first, the way a backend switch flushes it.
                    Settings::get().write_save_file();
                }
            }

            // Everything from here to the notification snapshot is a pure
            // function of the catalog, and none of it belongs on a frame that
            // changed only the window's size. Measured on a real corner drag
            // at 1709x1050 with the nested layout and a 9,000-session catalog
            // (docs/perf/RESIZE.md), this post-frame work cost 6.6 ms of a
            // 12.7 ms resize step -- half the step, after the frame the
            // profiler reports, so a cheap frame still presented at 72 Hz.
            // The sidebar buckets already trust sessionCatalogRevision for
            // exactly this; the counts, the Spotlight catalog and the
            // notification transitions now do too. Visibility settings join
            // the counts' key because they change the answer without touching
            // the catalog.
            ecs::model::VisibilityRules alertRules;
            alertRules.showHidden = Settings::get().get_show_hidden_sessions();
            alertRules.hidePattern = Settings::get().get_hide_sessions_matching();
            const std::set<std::string> snoozedNow = ecs::parked_snoozes(app);
            // A question parking mid-run doesn't move the catalog row, so the
            // asks carry their own signature into every key below. Open
            // threads only, which keeps this cheap.
            std::string askSignature;
            for (const auto& [id, asks] : app.attachAsks) {
                askSignature += id;
                askSignature += ':';
                for (const auto& ask : asks) askSignature += ask.id() + ',';
                askSignature += ';';
            }
            struct CatalogCounts {
                std::uint64_t revision = 0;
                std::uint64_t childRevision = 0;
                bool showHidden = false;
                bool subagents = false;
                std::string hidePattern;
                std::string asks;
                std::set<std::string> snoozed;
                int blocked = 0, needsYou = 0, working = 0, badge = 0;
            };
            static CatalogCounts counts;
            if (counts.revision != app.sessionCatalogRevision ||
                counts.childRevision != app.subagentCatalogRevision ||
                counts.showHidden != alertRules.showHidden ||
                counts.subagents != Settings::get().get_notify_subagents() ||
                counts.hidePattern != alertRules.hidePattern ||
                counts.asks != askSignature || counts.snoozed != snoozedNow) {
                hanabi::prof::tick("catalog.counts_rebuild");
                hanabi::prof::Scope _pcounts("catalog.counts");
                counts = {};
                counts.revision = app.sessionCatalogRevision;
                counts.childRevision = app.subagentCatalogRevision;
                counts.showHidden = alertRules.showHidden;
                counts.subagents = Settings::get().get_notify_subagents();
                counts.hidePattern = alertRules.hidePattern;
                counts.asks = askSignature;
                counts.snoozed = snoozedNow;
                // Hidden for alerts is hidden, whatever the list is showing:
                // "show hidden sessions" is a way to look at the machinery,
                // not a request to be interrupted by it.
                ecs::model::VisibilityRules hiddenRules = alertRules;
                hiddenRules.showHidden = false;
                const auto sensitiveIds = api::disk_cache::known_sensitive_ids();
                std::vector<hanabi::notify::BadgeRow> badgeRows;
                badgeRows.reserve(app.sessions.size() + app.subagentSessions.size());
                std::unordered_set<std::string_view> counted;
                counted.reserve(badgeRows.capacity());
                const auto count_row = [&](const api::SessionSummary& s, bool childRow) {
                    if (s.id.empty() || !counted.insert(s.id).second) return;
                    const bool child = childRow || !s.parent_id.empty();
                    if (!child && ecs::model::sidebar_visible(s, alertRules) &&
                        !ecs::model::is_archived(s)) {
                        if (ecs::model::in_blocked_view(s)) ++counts.blocked;
                        const auto g = ecs::model::status_glyph(s);
                        if (g == ecs::model::StatusGlyph::Asking ||
                            g == ecs::model::StatusGlyph::Waiting ||
                            g == ecs::model::StatusGlyph::Blocked ||
                            app.asks_for(s.id) != nullptr)
                            ++counts.needsYou;
                        if (g == ecs::model::StatusGlyph::Running) ++counts.working;
                    }
                    hanabi::notify::BadgeRow row;
                    row.attention = ecs::model::needs_you(s) || app.asks_for(s.id) != nullptr;
                    row.muted = s.muted;
                    row.silent = ecs::model::is_hidden_session(s, hiddenRules) ||
                                 ecs::model::is_archived(s) || snoozedNow.count(s.id) != 0;
                    row.sensitive = api::session_is_sensitive(s) ||
                                    sensitiveIds.count(s.id) != 0;
                    row.child = child;
                    badgeRows.push_back(row);
                };
                for (const auto& s : app.sessions) count_row(s, false);
                for (const auto& s : app.subagentSessions) count_row(s, true);
                // Chat unread joins this count in the reference. This client
                // has no chat surface yet, so there is nothing honest to add.
                counts.badge = hanabi::notify::badge_count(badgeRows, counts.subagents);
            }
            const int blocked = counts.blocked;
            const int needsYou = counts.needsYou;
            const int working = counts.working;
            menubar_set_blocked(blocked);
            // The badge repaints on its switch rather than at the next poll:
            // the call is per frame and change-guarded on the native side.
            native_set_dock_badge(Settings::get().get_dock_badge() ? counts.badge : 0);
            if (Settings::get().get_menu_bar_counts()) {
                const std::string chip = hanabi::notify::menu_bar_chip(working, needsYou);
                menubar_set_chip(chip.c_str());
            } else {
                menubar_set_chip(nullptr);
            }
            // Music while a run works: the focused thread only, foreground only.
            {
                bool runWorks = false;
                if (app.view == ecs::SmartView::Chat && app.pane().openSession) {
                    const api::SessionSummary* sum =
                        app.find_summary(app.pane().openSession->summary.id);
                    const api::SessionSummary& row =
                        sum != nullptr ? *sum : app.pane().openSession->summary;
                    runWorks = row.state == api::ThreadState::Running;
                }
                native_set_run_music(Settings::get().get_run_music() && runWorks &&
                                     hanabi::os_app_active());
            }
            // The Faces face says what the catalog adds up to (ui/face_menubar.h);
            // an unreadable catalog outranks its rows.
            menubar_set_faces_mood(needsYou, working,
                                 app.listState == ecs::LoadState::Error || app.showAuth);
            menubar_set_faces(Settings::get().get_icon_set() == "faces");

            if (app.backend_label != "mock" && app.backend_label != "none") {
                // The catalog itself is cached by revision and sensitive set;
                // the gate still runs every frame, because a refused sync
                // becomes due again on its own clock while the catalog sits
                // still, and a retraction that waits for the next catalog
                // change is a retraction that may never happen. The switch
                // sits around that gate (util/spotlight_catalog.h): off
                // builds no catalog at all and clears the index instead, and
                // clearing doesn't wait for a list to load, because the
                // titles already indexed aren't waiting either. The mock is
                // still excluded both ways, so a test run can't wipe the real
                // index on this Mac.
                struct SpotlightCatalog {
                    std::uint64_t revision = 0;
                    std::unordered_set<std::string> sensitive;
                    std::vector<hanabi::spotlight::Item> items;
                    std::vector<hanabi::spotlight::Candidate> cold;
                    std::uint64_t coldGeneration = 0;
                    std::size_t sig = 0;
                };
                static SpotlightCatalog spotlight;
                static hanabi::spotlight::Indexing indexing;
                const bool enabled = Settings::get().get_spotlight_indexing();
                std::optional<std::size_t> sig;
                if (enabled && app.listState == ecs::LoadState::Loaded) {
                    auto sensitive = api::disk_cache::known_sensitive_ids();
                    if (spotlight.revision != app.sessionCatalogRevision ||
                        spotlight.sensitive != sensitive) {
                        hanabi::prof::tick("catalog.spotlight_rebuild");
                        hanabi::prof::Scope _pspot("catalog.spotlight");
                        spotlight.revision = app.sessionCatalogRevision;
                        // A newly latched id retracts its archived row
                        // too, so the cached candidates can't outlive
                        // the set they were filtered by.
                        if (spotlight.sensitive != sensitive)
                            spotlight.coldGeneration = 0;
                        spotlight.sensitive = std::move(sensitive);
                        if (spotlight.coldGeneration !=
                            app.coldSessions.generation()) {
                            spotlight.coldGeneration =
                                app.coldSessions.generation();
                            spotlight.cold =
                                hanabi::spotlight::cold_candidates(
                                    spotlight.sensitive,
                                    [&app](const std::function<void(
                                               std::string_view)>& fn) {
                                        app.coldSessions.scan_packed(fn);
                                    });
                        }
                        spotlight.items = hanabi::spotlight::make_catalog(
                            app.sessions, spotlight.sensitive,
                            spotlight.cold);
                        spotlight.sig = hanabi::spotlight::signature(spotlight.items);
                    }
                    sig = spotlight.sig;
                }
                const auto action = indexing.step(
                    enabled, sig, now_epoch_seconds(),
                    static_cast<hanabi::spotlight::SyncOutcome>(
                        native_spotlight_state()));
                if (action == hanabi::spotlight::Indexing::Action::Clear) {
                    native_spotlight_clear();
                } else if (action == hanabi::spotlight::Indexing::Action::Sync) {
                    std::vector<NativeSpotlightItem> native_items;
                    native_items.reserve(spotlight.items.size());
                    for (const auto& item : spotlight.items) {
                        native_items.push_back({item.id.c_str(), item.title.c_str(),
                                                static_cast<long long>(item.updated_at),
                                                item.url.c_str()});
                    }
                    native_spotlight_sync(native_items.data(),
                                          static_cast<int>(native_items.size()));
                }
            }

            // Post native notifications when threads' states CHANGE to
            // something worth interrupting for. The rules live in
            // util/notify_events.h, batching included; this gathers the facts
            // and hands every banner over. There is no rate limit any more --
            // it dropped banners while the snapshot advanced, so the busiest
            // afternoon was the quietest one.
            //
            // Quiet hours suppress the BANNERS but not the tracking: the
            // snapshot still advances and finish watches still spend, so the
            // morning does not open with news from 3am. Windowed path only.
            static hanabi::notify::Snapshot lastSeen;
            static std::set<std::string> knownAskThreads;

            if (const int pick = app.requestTonePreview; pick != 0) {
                app.requestTonePreview = 0;
                play_tone(hanabi::session_sound::from_int(pick));
            }
            if (app.requestUpdateBanner) {
                app.requestUpdateBanner = false;
                if (Settings::get().get_notifications_enabled() && Settings::get().get_notify_updates() &&
                    !in_quiet_hours_now())
                    native_notify("An update is ready", "Restart to use the new build", "",
                                  Settings::get().get_notification_sound());
            }

            // Transitions exist only when something that feeds them moved:
            // either catalog, the pending asks, or a snooze waking. An
            // unchanged world cannot produce one whatever the switches say,
            // so a resize frame still skips the gather entirely.
            static std::uint64_t notifiedRevision = 0;
            static std::uint64_t notifiedChildRevision = 0;
            static std::string notifiedAsks;
            static std::set<std::string> notifiedSnoozed;
            if (notifiedRevision != app.sessionCatalogRevision ||
                notifiedChildRevision != app.subagentCatalogRevision ||
                notifiedAsks != askSignature || notifiedSnoozed != snoozedNow) {
                notifiedRevision = app.sessionCatalogRevision;
                notifiedChildRevision = app.subagentCatalogRevision;
                notifiedAsks = askSignature;
                notifiedSnoozed = snoozedNow;
                hanabi::prof::tick("catalog.notify_rebuild");
                hanabi::prof::Scope _pnotify("catalog.notify");
                // The first look at a thread's asks is a baseline, not news:
                // opening a thread that was already waiting must not banner
                // the wait. From then on a pending ask makes the thread
                // Waiting here, which is how a question parking mid-run
                // alerts even though its catalog row never moved.
                for (const auto& [id, asks] : app.attachAsks) {
                    if (!knownAskThreads.insert(id).second) continue;
                    if (!asks.empty())
                        if (const auto seen = lastSeen.find(id); seen != lastSeen.end())
                            seen->second = hanabi::notify::Activity::Waiting;
                }
                ecs::model::VisibilityRules hiddenRules = alertRules;
                hiddenRules.showHidden = false;
                const auto sensitiveIds = api::disk_cache::known_sensitive_ids();
                std::set<std::string> onScreen;
                if (hanabi::os_app_active() && app.view == ecs::SmartView::Chat)
                    for (std::size_t i = 0; i < app.active_pane_count(); ++i)
                        if (app.panes[i].openSession)
                            onScreen.insert(app.panes[i].openSession->summary.id);
                std::vector<std::pair<std::string, hanabi::notify::Activity>> now;
                hanabi::notify::FactsById facts;
                std::unordered_set<std::string_view> gathered;
                gathered.reserve(app.sessions.size() + app.subagentSessions.size());
                now.reserve(app.sessions.size() + app.subagentSessions.size());
                const auto gather_row = [&](const api::SessionSummary& s, bool childRow) {
                    if (s.id.empty() || !gathered.insert(s.id).second) return;
                    const auto* asks = knownAskThreads.count(s.id) ? app.asks_for(s.id)
                                                                   : nullptr;
                    auto activity = hanabi::notify::Activity::Other;
                    if (asks != nullptr)
                        activity = hanabi::notify::Activity::Waiting;
                    else if (s.tag == api::ThreadTag::Blocked)
                        activity = hanabi::notify::Activity::Blocked;
                    else if (s.tag == api::ThreadTag::Failed)
                        activity = hanabi::notify::Activity::Failed;
                    else if (s.tag == api::ThreadTag::Waiting)
                        activity = hanabi::notify::Activity::Waiting;
                    else if (s.tag == api::ThreadTag::Done)
                        activity = hanabi::notify::Activity::Finished;
                    else if (s.state == api::ThreadState::Running)
                        activity = hanabi::notify::Activity::Running;
                    now.emplace_back(s.id, activity);
                    // The gate reads facts only for a thread that moved, so
                    // only those threads pay for them.
                    const auto seen = lastSeen.find(s.id);
                    if (seen == lastSeen.end() || seen->second == activity) return;
                    hanabi::notify::Facts f;
                    f.title = s.title;
                    f.muted = s.muted;
                    f.child = childRow || !s.parent_id.empty();
                    // Hidden, archived and snoozed are one silence here. A
                    // routine automation is its own fact, because only its
                    // finish is quiet -- the old code folded all of these
                    // together, which let a hidden thread banner the moment
                    // it blocked.
                    f.silent = ecs::model::is_hidden_session(s, hiddenRules) ||
                               ecs::model::is_archived(s) || snoozedNow.count(s.id) != 0;
                    f.sensitive = api::session_is_sensitive(s) || sensitiveIds.count(s.id) != 0;
                    f.routine_automation = !s.starred && api::is_automation_born(s);
                    f.focused = onScreen.count(s.id) != 0;
                    f.approval = asks != nullptr &&
                                 std::any_of(asks->begin(), asks->end(), [](const api::PendingAsk& a) {
                                     return a.kind == api::AskKind::Approval;
                                 });
                    facts[s.id] = std::move(f);
                };
                for (const auto& s : app.sessions) gather_row(s, false);
                for (const auto& s : app.subagentSessions) gather_row(s, true);

                hanabi::notify::Wants wants;
                wants.subagents = Settings::get().get_notify_subagents();
                wants.finished = Settings::get().get_notify_finished();
                wants.blocked = Settings::get().get_notify_blocked();
                wants.waiting = Settings::get().get_notify_waiting();
                hanabi::notify::SpeechWants speech;
                speech.master = Settings::get().get_spoken_alerts();
                speech.blocked = Settings::get().get_spoken_blocked();
                speech.waiting = Settings::get().get_spoken_waiting();
                speech.finished = Settings::get().get_spoken_finished();
                // One gather for both voices: a kind either of them wants is
                // gathered, then banners and speech each take their own cut.
                hanabi::notify::Wants gatheredWants = wants;
                if (speech.master) {
                    gatheredWants.blocked = gatheredWants.blocked || speech.blocked;
                    gatheredWants.waiting = gatheredWants.waiting || speech.waiting;
                    gatheredWants.finished = gatheredWants.finished || speech.finished;
                }
                const auto result = hanabi::notify::gather(
                    lastSeen, now, facts, gatheredWants, Settings::get().finish_watches());
                for (const auto& id : result.spent_watches)
                    Settings::get().set_finish_watch(id, false);
                const bool quiet = in_quiet_hours_now();
                const auto finished = hanabi::notify::finished_event(
                    lastSeen, now, facts, wants.subagents);
                const std::optional<hanabi::session_sound::Tone> tone =
                    finished.has_value() ? Settings::get().chime_for(finished->id)
                                         : std::nullopt;
                if (hanabi::notify::cue_for(quiet ? std::nullopt : finished,
                                            tone.has_value()).chime && tone)
                    play_tone(*tone);
                if (!quiet) {
                    std::vector<hanabi::notify::Event> audible;
                    for (const auto& e : result.events)
                        if (e.one_shot || hanabi::notify::kind_wanted(e.kind, wants))
                            audible.push_back(e);
                    if (Settings::get().get_notifications_enabled())
                        for (const auto& banner : hanabi::notify::banners(audible)) {
                            // A one-shot finish pops up silently, unless that
                            // chat has a tone of its own -- and then the tone
                            // itself plays, not the system's sound beside it.
                            bool sound = false;
                            if (banner.one_shot) {
                                const auto own = hanabi::session_sound::from_int(
                                    Settings::get().get_sound_override(banner.ids.front()));
                                if (own != hanabi::session_sound::Tone::Inherit &&
                                    own != hanabi::session_sound::Tone::Silent)
                                    play_tone(own);
                            } else {
                                sound = std::any_of(banner.ids.begin(), banner.ids.end(),
                                                    [](const std::string& id) {
                                                        return Settings::get().sound_for(id);
                                                    });
                            }
                            std::vector<const char*> ids;
                            for (const auto& id : banner.ids) ids.push_back(id.c_str());
                            NativeBanner native{banner.title.c_str(), banner.subtitle.c_str(),
                                                banner.category.c_str(), ids.data(),
                                                static_cast<int>(ids.size()), sound};
                            native_notify_banner(&native);
                        }
                    // Speech has no chat Do-not-disturb to honour yet --
                    // this client has no chat presence store -- so the gate
                    // gets Focus and quiet hours from here, and the banner
                    // gate already honoured mute, hidden and attending.
                    const int focus = native_focus_state();
                    const auto focusState = focus == 1 ? hanabi::notify::Focus::On
                                            : focus == 0 ? hanabi::notify::Focus::Off
                                                         : hanabi::notify::Focus::Unknowable;
                    for (const auto& banner : hanabi::notify::banners(result.events)) {
                        const hanabi::notify::Event representative{
                            banner.kind, banner.ids.front(), "", banner.child, false,
                            banner.one_shot};
                        if (hanabi::notify::speaks(representative, speech, focusState))
                            native_speak_alert(hanabi::notify::utterance(banner).c_str());
                    }
                }
                hanabi::notify::advance_snapshot(lastSeen, now);
            }
        }
    }
}

static void app_frame_body() {
    hanabi::click_sweep::step_begin();
    hanabi::resize_drive::callback();
    metal_configure_shell_window();
    // Every frame gets a pool, because Metal hands back autoreleased objects
    // and a render loop is not a Cocoa run loop: six per frame, ~2.5 KB, never
    // freed. See util/autorelease.h for the measurement.
    const hanabi::AutoreleaseFrame pool;
    // Phase G: the menu-bar extra installs on the FIRST windowed frame — by
    // now sokol has created NSApp + the window (it may not exist yet at
    // app_init). Idempotent + windowed-only: run_headless_screenshot never
    // reaches here, so no status item leaks into a capture. Guarded so we only
    // attempt install once (menubar_install is itself idempotent regardless).
    static bool menubarInstalled = false;
    if (!menubarInstalled) {
        hanabi::appearance::install_sink(
            [](hanabi::appearance::Scheme s) { macos_set_app_appearance(s == hanabi::appearance::Scheme::Dark); });
        menubar_install();
        if (const char* v = std::getenv("HANABI_NATIVE_MENU_DIAGNOSTIC");
            v && *v && std::string(v) != "0") {
            char status[512] = {};
            menubar_diagnostics(status, sizeof(status));
            std::fprintf(stderr, "[HANABI_NATIVE_MENU] %s\n", status);
        }
        // Phase G extras: register the global hotkey (Cmd+Shift+N) on the same
        // windowed-only, install-once path. Idempotent; headless never reaches
        // here so no global listener lingers after a --screenshot capture.
        {
            const auto reqs = Settings::get().get_global_requests();
            const auto& nt =
                reqs[hanabi::globals::index(hanabi::globals::Slot::NewTask)];
            const auto& pl =
                reqs[hanabi::globals::index(hanabi::globals::Slot::Palette)];
            native_set_global_hotkeys(
                GlobalHotkeyRequest{nt.shortcut.key, nt.shortcut.modifiers,
                                    nt.enabled},
                GlobalHotkeyRequest{pl.shortcut.key, pl.shortcut.modifiers,
                                    pl.enabled});
        }
        native_hotkey_install();
        native_capture_hotkey_set(Settings::get().get_capture_hotkey_enabled());
        native_notifications_start();
        // Phase G extra: install the hanabi:// URL / Apple-event handler so a
        // tapped Spotlight result (hanabi://thread/<id>) opens that thread.
        // Windowed-only + install-once, same as the hotkey.
        native_openurl_install();
        metal_frame_activity_install();
        metal_pointer_edges_install();
        hanabi::resize_drive::install();
        hanabi::pinch_bridge::install();
        menubarInstalled = true;
        // Ensure the window fits ON-SCREEN: a restored/dragged frame taller
        // than the display pushes the bottom (composer + status bar) below the
        // visible area — the composer renders but is unreachable ("how do I
        // send a message"). Constrain once on the first frame.
        metal_constrain_window_to_screen();
        // Diagnostic (windowed-only, fires once): HANABI_NOTIFY_TEST=<thread-id>
        // posts a single native notification carrying that id, so the
        // notification banner + click->open-thread path can be exercised
        // manually. Ignored when unset; never runs on the headless path.
        if (const char* nt = std::getenv("HANABI_NOTIFY_TEST");
            nt && *nt && Settings::get().get_notifications_enabled()) {
            const std::string title =
                std::string(product_branding::kAppName) + ": thread needs you";
            native_notify(title.c_str(), "Click to open this thread", nt,
                          Settings::get().sound_for(nt));
        }
        if (const char* sid = std::getenv("HANABI_SPOTLIGHT_TEST"); sid && *sid) {
            if (std::string(sid) == "clear") {
                native_spotlight_clear();
            } else {
                const std::string url =
                    std::string(product_branding::kUrlScheme) + "://thread/" +
                    hanabi::spotlight::path_segment(sid);
                const std::string title =
                    std::string(product_branding::kAppName) +
                    " Spotlight verification";
                const NativeSpotlightItem item{sid, title.c_str(), 0, url.c_str()};
                native_spotlight_sync(&item, 1);
            }
        }
    }

    // Drain menu-bar action flags into ECS state (single-owner: only the frame
    // loop mutates AppComponent). Show brings the window front; New task opens
    // the new-thread surface (via requestNewTask, mirrored below into
    // requestNewThread).
    // The global hotkey (Cmd+Shift+N) folds into the SAME activate+new-task
    // path, so a press behaves exactly like the "New task" menu item.
    bool nativeWake = false;
    {
        bool hotkey = native_hotkey_take_triggered();
        const bool paletteHotkey = native_palette_hotkey_take_triggered();
        // Screenshot to composer: the press already recorded the app in front.
        if (NativeCaptureRequest press; native_capture_take_triggered(&press)) {
            nativeWake = true;
            auto qc = afterhours::EntityQuery({.force_merge = true}).whereHasComponent<ecs::AppComponent>().gen();
            if (!qc.empty())
                qc[0].get().get<ecs::AppComponent>().requestCapture =
                    ecs::AppComponent::CapturePress{press.pid, press.app};
        }
        bool wantShow = menubar_take_show() || hotkey || paletteHotkey;
        bool wantNewTask = menubar_take_new_task() || hotkey;
        nativeWake = hotkey || paletteHotkey || wantShow || wantNewTask;
        if (wantShow) metal_activate_app();
        if (wantNewTask) {
            auto q = afterhours::EntityQuery({.force_merge = true})
                         .whereHasComponent<ecs::AppComponent>()
                         .gen();
            if (!q.empty()) q[0].get().get<ecs::AppComponent>().requestNewTask = true;
        }
        if (paletteHotkey) {
            auto q = afterhours::EntityQuery({.force_merge = true})
                         .whereHasComponent<ecs::AppComponent>()
                         .gen();
            if (!q.empty())
                q[0].get().get<ecs::AppComponent>().paletteOpen = true;
        }
        // Phase G extra: a hanabi://thread/<id> open (tapped Spotlight result)
        // opens + navigates to that thread — same seam a sidebar row click
        // uses (requestOpenTab), so the tab loader fetches + focuses it.
        char openId[256];
        char settingsPane[128] = {};
        if (native_take_open_settings(settingsPane, sizeof(settingsPane))) {
            nativeWake = true;
            auto qs = afterhours::EntityQuery({.force_merge = true})
                          .whereHasComponent<ecs::AppComponent>()
                          .gen();
            if (!qs.empty()) {
                auto& a = qs[0].get().get<ecs::AppComponent>();
                a.settingsRoute = settingsPane;
                a.requestOpenTab =
                    ecs::model::surface_tab_id(ecs::model::Surface::Settings);
                a.requestOpenTabKeep = true;
                metal_activate_app();
            }
        }
        if (native_take_open_new()) {
            nativeWake = true;
            auto q = afterhours::EntityQuery({.force_merge = true})
                         .whereHasComponent<ecs::AppComponent>()
                         .gen();
            if (!q.empty()) {
                q[0].get().get<ecs::AppComponent>().requestNewTask = true;
                metal_activate_app();
            }
        }
        if (native_take_open_thread(openId, sizeof(openId))) {
            nativeWake = true;
            auto q = afterhours::EntityQuery({.force_merge = true})
                         .whereHasComponent<ecs::AppComponent>()
                         .gen();
            if (!q.empty()) {
                auto& a = q[0].get().get<ecs::AppComponent>();
                a.requestOpenTab = openId;
                a.requestOpenTabKeep = true;
                metal_activate_app();
            }
        }
        // `hanabi app <path>` reaches this window through its private
        // socket (command_line.h). Listening starts here rather than in
        // app_init, so headless renders never claim the socket, and one
        // request a frame is plenty for a person typing in a terminal.
        hanabi::command::control_install();
        if (const auto path = hanabi::command::take_open_path()) {
            nativeWake = true;
            auto q = afterhours::EntityQuery({.force_merge = true})
                         .whereHasComponent<ecs::AppComponent>()
                         .gen();
            if (!q.empty()) {
                auto& a = q[0].get().get<ecs::AppComponent>();
                a.requestNewThreadDraft =
                    hanabi::command::draft_for_path(*path);
                a.requestNewThread = true;
                metal_activate_app();
            }
        }
        // A reply typed into a banner sends through the ordinary send path,
        // one a frame, and never brings the app forward. It waits in the
        // native queue while another send request stands, rather than
        // replacing a message the reader typed here.
        {
            auto q = afterhours::EntityQuery({.force_merge = true})
                         .whereHasComponent<ecs::AppComponent>()
                         .gen();
            if (!q.empty()) {
                auto& a = q[0].get().get<ecs::AppComponent>();
                char replyId[256] = {};
                char replyText[8192] = {};
                if (!a.requestSend && !a.requestStream &&
                    native_take_notification_reply(replyId, sizeof(replyId), replyText,
                                                   sizeof(replyText))) {
                    nativeWake = true;
                    api::OutgoingTarget target;
                    target.pane_index = a.clamp_pane(a.focusedPane);
                    target.session_id = replyId;
                    target.draft_key = replyId;
                    a.requestSend = api::attachments::outgoing(replyText, {}, target);
                }
            }
        }
    }

    // The window has to exist before it can be a drag destination, and on the
    // very first frame it may not — so this is asked every frame rather than
    // once (it early-returns the moment it is installed). The drops it lets in
    // are drained by AttachmentIntakeSystem, which runs in the scripted-UI
    // loop as well as this one.
    native_filedrop_install();
    nativeWake = nativeWake || hanabi::pinch_bridge::pending() ||
                 native_file_drop_activity() ||
                 menubar_command_pending() ||
                 menubar_recorded_shortcut_pending();

    static hanabi::FrameActivityPolicy framePolicy = [] {
        const char* disabled = std::getenv("HANABI_IDLE_DISABLE");
        return hanabi::FrameActivityPolicy(
            disabled == nullptr || *disabled == '\0' ||
            std::string_view(disabled) == "0");
    }();
    const auto now = std::chrono::steady_clock::now();
    const auto nowUs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            now.time_since_epoch())
            .count());
    // A click that began and ended since the last rendered frame is
    // queued here and presented one transition per rendered frame
    // below (util/click_latch.h). Without this the UI, which samples
    // the button's level, never sees a tap at all.
    static hanabi::ClickLatch clickLatch;
    const auto latched_buttons = [] {
        auto& input = afterhours::graphics::metal_detail::input_state();
        std::array<hanabi::LatchedButton, hanabi::ClickLatch::kButtons> buttons;
        for (int i = 0; i < hanabi::ClickLatch::kButtons; ++i)
            buttons[i] = {input.mouse_down[i], input.mouse_pressed[i],
                          input.mouse_released[i]};
        return buttons;
    };
    const auto write_buttons =
        [](const std::array<hanabi::LatchedButton,
                            hanabi::ClickLatch::kButtons>& buttons) {
            auto& input = afterhours::graphics::metal_detail::input_state();
            for (int i = 0; i < hanabi::ClickLatch::kButtons; ++i) {
                input.mouse_down[i] = buttons[i].down;
                input.mouse_pressed[i] = buttons[i].pressed;
                input.mouse_released[i] = buttons[i].released;
            }
        };
    {
        auto buttons = latched_buttons();
        if (metal_pointer_edges_installed()) {
            // The events' own points, not the backend's flags: see
            // util/click_latch.h for the drag that distinction saves.
            int button = 0, down = 0;
            float x = 0.0f, y = 0.0f;
            while (metal_take_pointer_edge(&button, &down, &x, &y))
                clickLatch.observe_edge(button, down != 0, x, y);
            clickLatch.hold(buttons);
        } else {
            clickLatch.observe(buttons);
        }
        write_buttons(buttons);
    }
    hanabi::FrameSignals frameSignals;
    const unsigned inputActivity = frame_input_activity();
    frameSignals.pointer_input = (inputActivity & 1u) != 0 || clickLatch.pending();
    frameSignals.key_input = (inputActivity & 2u) != 0;
    const unsigned windowActivity = metal_take_window_activity();
    frameSignals.window_resize = (windowActivity & 1u) != 0;
    frameSignals.window_exposure = (windowActivity & 2u) != 0;
    frameSignals.native_notification = nativeWake;

    if (auto* appPtr = hanabi::first_component<ecs::AppComponent>()) {
        auto& app = *appPtr;
        frameSignals.merge_from(hanabi::collect_app_frame_signals(app));
        static long long lastEventMs = 0;
        const long long eventMs = app.lastEventMs.load();
        frameSignals.sse_event = eventMs != 0 && eventMs != lastEventMs;
        lastEventMs = eventMs;
    }
    hanabi::collect_ui_frame_signals(frameSignals);
    // A windowed e2e script drives the app at full cadence: the runner ticks
    // once per rendered frame, and an idle cadence would stretch a 60-line
    // script past the harness's wall clock. HANABI_E2E_REAL_CADENCE=1 leaves
    // the policy alone, because that favour is also a blindfold: a drag that
    // only works while something else keeps the frames coming is a drag the
    // reader watches snap back, and no script could see it before.
    static const bool realCadence = [] {
        const char* v = std::getenv("HANABI_E2E_REAL_CADENCE");
        return v != nullptr && *v != '\0' && std::string_view(v) != "0";
    }();
    if (windowed_e2e_running() && !realCadence) frameSignals.pointer_input = true;

    static const bool fixedTenFps = [] {
        const char* value = std::getenv("HANABI_IDLE_FIXED_10FPS");
        return value != nullptr && *value != '\0' &&
               std::string_view(value) != "0";
    }();
    if (fixedTenFps) {
        frameSignals = {};
        frameSignals.timer = true;
    }

    const hanabi::FrameDecision frameDecision =
        framePolicy.decide(nowUs, frameSignals);
    record_idle_diagnostic(frameDecision.render, nowUs);
    if (!frameDecision.render) {
        hanabi::click_sweep::cancel();
        return;
    }
    // The edge's own point for this frame alone. The live pointer comes
    // back after the systems, because no event can dispatch while they run
    // and the next frame has to see where the hand actually is -- that gap
    // between the two points is what turns the press into a drag.
    std::optional<std::pair<float, float>> livePointer;
    {
        auto buttons = latched_buttons();
        if (const auto at = clickLatch.present(buttons)) {
            auto& input = afterhours::graphics::metal_detail::input_state();
            livePointer = {{input.mouse_x, input.mouse_y}};
            input.mouse_x = at->first;
            input.mouse_y = at->second;
        }
        write_buttons(buttons);
    }

    float dt = afterhours::graphics::get_frame_time();
    if (framePolicy.started()) {
        dt = static_cast<float>(nowUs - framePolicy.last_frame_us()) / 1000000.0f;
        // The Faces faces keep real time across a frame gap the cap would
        // shorten (a 4.5 s rest is one gap).
        hanabi::status_mark::faces_motion().clock += std::max(0.0f, dt - 0.1f);
        dt = std::min(dt, 0.1f);
    }
    framePolicy.rendered(nowUs);
    windowed_e2e_tick(dt);
    metal_live_resize_frame_begin();
    hanabi::resize_drive::frame_begin();
    const unsigned long long frameCpu0 = hanabi::prof::cpu_nanos();
    hanabi::gfx::run_pre_frame();
    afterhours::graphics::begin_drawing();
    hanabi::resize_drive::phase(0);
    afterhours::graphics::clear_background(theme::window_bg());
    ecs::drive_caret_clocks(dt);
    {
        hanabi::prof::Scope _psystems("frame.systems");
        app_state::systemManager->run(dt);
    }
    if (livePointer) {
        auto& input = afterhours::graphics::metal_detail::input_state();
        input.mouse_x = livePointer->first;
        input.mouse_y = livePointer->second;
    }
    hanabi::click_sweep::systems_end();
    if (hanabi::resize_drive::armed()) {
        const auto* layout = ecs::find_singleton<ecs::LayoutComponent>();
        const auto* res = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::window_manager::ProvidesCurrentResolution>();
        float rootW = 0, rootH = 0, panelR = 0, panelB = 0;
        auto q = afterhours::EntityQuery({.force_merge = true})
                     .whereHasComponent<afterhours::ui::UIComponent>()
                     .whereHasComponent<afterhours::ui::UIComponentDebug>()
                     .gen();
        for (auto& ref : q) {
            const std::string& name =
                ref.get().get<afterhours::ui::UIComponentDebug>().name();
            const auto r = ref.get().get<afterhours::ui::UIComponent>().rect();
            if (name == "ui_root") { rootW = r.width; rootH = r.height; }
            if (name.rfind("shell_corners_", 0) == 0) {
                panelR = std::max(panelR, r.x + r.width);
                panelB = std::max(panelB, r.y + r.height);
            }
        }
        if (layout != nullptr)
            hanabi::resize_drive::layout_sample(
                hanabi::viewport::width(), hanabi::viewport::height(),
                res ? static_cast<float>(res->current_resolution.width) : 0,
                res ? static_cast<float>(res->current_resolution.height) : 0,
                layout->workspace.x + layout->workspace.width,
                layout->workspace.y + layout->workspace.height, rootW, rootH,
                panelR, panelB, layout->sidebarAnimWidth);
    }
    hanabi::resize_drive::phase(1);
    {
        // Sokol drops the rest of an overrun frame without a word, so
        // this is the only place that knows it happened.
        const auto e = sgl_error();
        hanabi::draw_budget::record(sgl_num_vertices(), sgl_num_commands(),
                                    e.any);
        static bool said = false;
        if (e.any && !said) {
            said = true;
            std::fprintf(stderr,
                         "[draw-budget] frame overran Sokol: vertices=%d "
                         "commands=%d vertices_full=%d commands_full=%d "
                         "uniforms_full=%d; the rest of that frame didn't "
                         "draw\n",
                         sgl_num_vertices(), sgl_num_commands(),
                         e.vertices_full, e.commands_full, e.uniforms_full);
        }
    }
    metal_live_resize_frame_capture();
    {
        hanabi::prof::Scope _pend("frame.end_drawing");
        afterhours::graphics::end_drawing();
    }
    metal_live_resize_frame_end();
    hanabi::resize_drive::service_drawable_pixels();
    hanabi::click_sweep::frame_end();
    hanabi::resize_drive::phase(2);
    // The windowed loop is a profiled path too (HANABI_PROF=1, dumped when
    // the window closes), so a resize drag's phases can be read the way the
    // soak loop's are.
    hanabi::prof::frame_cpu(hanabi::prof::cpu_nanos() - frameCpu0);
    hanabi::prof::frame();
    hanabi::resize_drive::frame_end();
    // A context menu the frame queued for AppKit is handed to the run loop
    // HERE, after rendering -- never popped up inside the frame. No-op when
    // nothing is queued (every headless frame).
    hanabi::native_menu::pump_after_frame();
    hanabi::native_snooze_prompt::pump_after_frame();
    hanabi::pointer_probe::frame();
    if (hanabi::resize_drive::finished()) afterhours::graphics::request_quit();

    // Windowed FirstFrame instrumentation — the perf gate's headless
    // FirstFrame does NOT reflect the real windowed cold launch (no Cocoa
    // window, no on-screen swap, different Metal pipeline warm-up). This logs
    // the REAL windowed process-start -> first on-screen frame once, gated so
    // it only fires the first time. HANABI_QUIT_AFTER_FIRST_FRAME=1 makes the
    // windowed run self-terminate right after emitting the number, so a
    // windowed launch can be profiled in a loop without the app running
    // forever (it otherwise never exits). Both are diagnostic-only: a normal
    // user launch (neither env set) logs nothing here and runs as before.
    // HANABI_GPU_WATCH=<n>: print the device's GPU byte total every n frames of
    // the WINDOWED loop. The only memory instrument that runs on this path --
    // docs/perf/GATES.md's "Anything only the windowed app does" says every
    // gate in this repo is headless, and a resize, a menu, a hotkey and the
    // window-restore path are invisible to all of them. This does not gate
    // anything; it is the one command that answers "does dragging the real
    // window leak?" without a profiler.
    {
        static const int watch = [] {
            const char* v = std::getenv("HANABI_GPU_WATCH");
            return (v != nullptr && *v != '\0') ? std::atoi(v) : 0;
        }();
        // HANABI_GPU_WATCH_RESIZE=1 also DRAGS the window, every watch frames,
        // through metal_set_window_size -- the same NSWindow frame change a
        // person's drag makes, and the same one set_window_size's windowed
        // branch calls. That is the only way to answer it for a real window
        // from inside the process: osascript cannot resize it without
        // assistive access, which is not a permission to grant on somebody's
        // daily machine to settle a measurement.
        static const bool watchResize = [] {
            const char* v = std::getenv("HANABI_GPU_WATCH_RESIZE");
            return v != nullptr && *v != '\0' && std::string(v) != "0";
        }();
        if (watch > 0) {
            static long n = 0;
            if (watchResize && n > 0 && n % watch == 0) {
                static int step = 0;
                ++step;
                metal_set_window_size(900 + (step % 8) * 60,
                                      700 + (step % 5) * 50);
            }
            if (n++ % watch == 0) {
                const auto [w, h] = std::pair<int, int>{
                    static_cast<int>(afterhours::graphics::get_screen_width()),
                    static_cast<int>(afterhours::graphics::get_screen_height())};
                std::printf("[gpuwatch] frame %6ld  %dx%d  GPU %8llu KB  "
                            "images %zu (%zu KB)  poolFail %zu\n",
                            n - 1, w, h, hanabi::gpu::device_bytes() / 1024,
                            hanabi::inline_image::cached_count(),
                            hanabi::inline_image::cached_bytes() / 1024,
                            hanabi::decode_to_fit::pool_exhaustions());
                std::fflush(stdout);
            }
        }
    }

    static bool firstFrameLogged = false;
    if (!firstFrameLogged) {
        firstFrameLogged = true;
        auto firstFrame = std::chrono::high_resolution_clock::now();
        auto firstFrameMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                firstFrame - app_state::startTime).count();
        const bool profFrame = [] {
            const char* v = std::getenv("HANABI_STARTUP_PROF");
            return v && *v && std::string(v) != "0";
        }();
        const bool quitAfter = [] {
            const char* v = std::getenv("HANABI_QUIT_AFTER_FIRST_FRAME");
            return v && *v && std::string(v) != "0";
        }();
        if (profFrame || quitAfter) {
            log_info("WindowedFirstFrame: {} ms (process start -> first "
                     "on-screen frame — REAL windowed cold launch)",
                     firstFrameMs);
            fflush(stdout);
            fflush(stderr);
        }
        if (quitAfter)
            afterhours::graphics::request_quit();
    }

    hanabi::click_sweep::plant_if_asked();
    post_frame_work();
    persist_app_state_periodically();
    idle_diagnostic_frame_end();
    hanabi::resize_drive::post_end();
    hanabi::click_sweep::step_end();
}

static void persist_app_state(bool onlyIfChanged = false) {
    hanabi::prof::Scope _ppersist("frame.persist");
    static std::string lastPersisted;
    std::string signature;
    using namespace afterhours;
    if (auto* appPtr = hanabi::first_component<ecs::AppComponent>()) {
        auto& app = *appPtr;
        if (!app.pane().selectedId.empty())
            Settings::get().set_last_session(app.pane().selectedId);
        {
            nlohmann::json wj;
            wj["active"] = app.workspaces.activeIndex;
            wj["workspaces"] = nlohmann::json::array();
            for (const auto& w : app.workspaces.workspaces) {
                nlohmann::json entry;
                entry["name"] = w.name;
                entry["sessions"] = w.sessionIds;
                wj["workspaces"].push_back(std::move(entry));
            }
            Settings::get().set_workspaces_json(wj.dump());
        }
        // The layout document is the save now: windows, panes, selections,
        // the closed stack and the sidebar. Written HERE rather than from a
        // drag, for the reason the tab set was -- a divider drag is sixty
        // writes a second. The flat model's record is cleared only once the
        // document is safely on disk, so a failed write cannot leave the
        // reader with neither.
        if (const auto* layoutStrip = ecs::find_singleton<ecs::TabStripComponent>())
            ecs::model::sync_layout_from_ui(*layoutStrip, app);
        if (const auto* layout = ecs::find_singleton<ecs::LayoutComponent>()) {
            app.layoutDocument.sidebar.collapsed = layout->sidebarCollapsed;
            app.layoutDocument.sidebar.width = layout->sidebarWidth;
        }
        // The window's own size, in the settings store (where launch reads
        // it) and in the document's frame (where an export would). Logical
        // points, so a Retina panel doesn't save a window twice the size of
        // the one on screen.
        const int winW = static_cast<int>(std::lround(hanabi::viewport::width()));
        const int winH = static_cast<int>(std::lround(hanabi::viewport::height()));
        if (winW >= 480 && winH >= 360) {
            Settings::get().set_window_geometry(winW, winH);
            if (auto* window = app.layoutDocument.live_window()) {
                if (!window->info.frame) window->info.frame = ecs::model::LayoutFrame{};
                window->info.frame->width = winW;
                window->info.frame->height = winH;
            }
        }
        // Tabs again means the next empty document needs its own
        // provenance, however this one came to be empty before them.
        if (ecs::model::layout_has_tabs(
                ecs::model::layout_document_for_save(app.layoutDocument)))
            app.layoutEmptyIsReaders = false;
        if (onlyIfChanged) {
            // Everything this call would write, workspaces included:
            // a signature that left one out would keep that change off
            // disk until a layout change happened to carry it.
            signature =
                ecs::model::layout_document_json(
                    ecs::model::layout_document_for_save(app.layoutDocument))
                    .dump();
            signature += "|" + std::to_string(winW) + "x" + std::to_string(winH) +
                         "|" + app.pane().selectedId + "|" +
                         Settings::get().get_workspaces_json() +
                         (app.layoutEmptyIsReaders ? "|reader-emptied" : "");
            if (signature == lastPersisted) return;
        }
        const ecs::model::LayoutSave saved =
            ecs::model::save_layout_document_outcome(
                ecs::model::layout_document_path(Settings::get().get_settings_path()),
                app.layoutDocument, app.layoutEmptyIsReaders);
        if (saved != ecs::model::LayoutSave::Failed) {
            // Only a settled state counts as persisted. Stamping the
            // signature first would make a failed write look done and
            // lose the layout until something else changed; stamping a
            // kept one is right, because nothing about retrying it in
            // three seconds would make the empty document worth saving.
            lastPersisted = std::move(signature);
        }
        if (saved == ecs::model::LayoutSave::Saved) {
            Settings::get().set_open_tabs({}, "", {});
            Settings::get().set_tab_layout("");
            Settings::get().set_split(false, app.splitRatio, "", "", 0);
        }
    }
    if (Settings::get().get_theme() != "system")
        Settings::get().set_theme(theme::choice_for_look(theme::look()));
    Settings::get().write_save_file();
}

// The layout reaches disk while the app runs, not only when it quits
// cleanly. Quit was the one writer, and quit isn't always reachable: the
// confirmation alert is a separate window a person can miss, a crash or a
// kill skips cleanup entirely, and either way every tab and the window's
// size went with the process. A few seconds apart and only when the saved
// bytes would actually change, so a divider drag still isn't sixty writes
// a second and an idle app writes nothing at all.
static void persist_app_state_periodically() {
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(3)) return;
    last = now;
    persist_app_state(true);
}

static void app_cleanup() {
    // The windowed loop's profile (HANABI_PROF=1), dumped here because a
    // quit through sokol never returns from run().
    hanabi::prof::dump();
    hanabi::command::control_shutdown();
    persist_app_state();
    // Queued transcript writes reach the disk before the process goes
    // (bounded: a stalled disk must not hang the quit).
    if (!api::disk_cache::flush_transcript_writes(std::chrono::milliseconds(3000)))
        std::fprintf(stderr, "[cache] quit: transcript writes did not finish in 3 s\n");
    api::disk_cache::flush_session_writes(std::chrono::milliseconds(3000));

    // FAST, non-hanging quit. AppComponent holds ~9 std::future<>s from
    // std::async (transcript/list/send/stream/steer/split/settings-sync). A
    // future returned by std::async BLOCKS in its destructor until the worker
    // thread finishes — so if a network fetch is in flight against the real
    // https backend when the window closes, the normal teardown (static dtors
    // after main() returns) would hang waiting on that socket (the owner: "closing
    // the window takes forever, it just hangs and freezes mid close"). We've
    // already persisted everything durable above, so there is nothing left to
    // flush — terminate the process immediately and let the OS reclaim the
    // threads/sockets/memory instead of blocking on future destructors.
    std::fflush(nullptr);
    // A windowed e2e run exits with the runner's verdict; a run that armed the
    // runner and never reached its results is a failure (exit code 1 set at
    // arm time), never a silent 0.
    if (const int code = windowed_e2e_exit_code(); code >= 0) std::_Exit(code);
    std::_Exit(0);
}

#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
#include <afterhours/src/plugins/e2e_testing/e2e_testing.h>
#include <afterhours/src/plugins/e2e_testing/platform_test_input.h>
// The command handlers themselves, hanabi's and the library's, compile in
// ecs/e2e_unit.cpp. This file keeps the runner.
#endif

// --- The WINDOWED e2e runner ------------------------------------------------
// `--e2e` runs a script against the headless backend: no Cocoa window, so no
// NSEvent has anywhere to land and the native input path (resize_drive.h's
// bridge) cannot be exercised. HANABI_E2E_WINDOWED=1 runs the same script
// inside the real windowed frame loop instead: app_init registers the runner's
// systems, app_frame ticks the runner before the systems each frame, and the
// app quits with the runner's verdict when the script is done. Everything a
// script asserts (widgets, text, backend receipts) reads the same state
// either way; what differs is that `native_*` commands now reach a window.
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
namespace {
std::string g_windowedScript;
std::optional<afterhours::testing::E2ERunner> g_windowedRunner;
int g_windowedExit = -1;
int g_windowedSettle = 0;
}  // namespace
static void windowed_e2e_arm(const std::string& script) {
    g_windowedScript = script;
    g_windowedExit = 1;  // until the runner says otherwise: a run that never
                         // reached print_results is a failure
}
static void windowed_e2e_register_handlers(afterhours::SystemManager& sm) {
    if (g_windowedScript.empty()) return;
    namespace t = afterhours::testing;
    hanabi::latency::reset();
    hanabi::e2e_unit::clear_delayed_latency_inputs();
    // Registered before build_systems, so it runs before the frame's render
    // pass: in native mode the visible-text registry is cleared here once per
    // frame (afterhours only clears it in test mode).
    hanabi::e2e_unit::register_script_handlers(sm, /*windowed=*/true);
}
static void windowed_e2e_load_script() {
    if (g_windowedScript.empty()) return;
    namespace t = afterhours::testing;
    t::platform_input::set_test_mode(true);
    g_windowedRunner.emplace();
    auto& runner = *g_windowedRunner;
    if (std::filesystem::is_directory(g_windowedScript))
        runner.load_scripts_from_directory(g_windowedScript);
    else
        runner.load_script(g_windowedScript);
    runner.set_screenshot_callback(
        [](const std::string& p) { afterhours::graphics::capture_frame(p); });
    auto q = afterhours::EntityQuery({.force_merge = true})
                 .whereHasComponent<ecs::AppComponent>()
                 .gen();
    if (!q.empty()) {
        request_test_opens(&q[0].get().get<ecs::AppComponent>());
        apply_test_knobs(&q[0].get().get<ecs::AppComponent>());
    }
}
static void windowed_e2e_tick(float dt) {
    if (!g_windowedRunner) return;
    namespace t = afterhours::testing;
    auto& runner = *g_windowedRunner;
    // The first 45 frames are the settle the headless runner also takes: the
    // list loads and the restored tab opens before the first command.
    if (g_windowedSettle < 45) {
        ++g_windowedSettle;
        return;
    }
    if (!runner.is_finished()) {
        t::test_input::reset_frame();
        if (hanabi::e2e_unit::within_failed()) {
            hanabi::e2e_unit::clear_within_failed();
            runner.skip_current_script();
        } else if (!hanabi::e2e_unit::within_barrier_holds()) {
            runner.tick(dt);
        }
        return;
    }
    runner.print_results();
    g_windowedExit = runner.has_failed() ? 1 : 0;
    std::fflush(nullptr);
    g_windowedRunner.reset();
    afterhours::graphics::request_quit();
}
static int windowed_e2e_exit_code() { return g_windowedExit; }
static bool windowed_e2e_running() {
    return g_windowedRunner.has_value() && !g_windowedRunner->is_finished();
}
#else
static bool windowed_e2e_running() { return false; }
static void windowed_e2e_arm(const std::string&) {}
static void windowed_e2e_register_handlers(afterhours::SystemManager&) {}
static void windowed_e2e_load_script() {}
static void windowed_e2e_tick(float) {}
static int windowed_e2e_exit_code() { return -1; }
#endif

// State-only test knobs, shared by the two headless entry points (the
// screenshot capture and the scripted-UI runner) so a state reachable in one is
// reachable in the other. Every one is ignored when its variable is unset, does
// no network, and only writes app state — the knobs that need frames pumped
// through them stay with the capture path that can pump them.
// Knobs that ask the LOADER for something and therefore need frames pumped
// afterwards. Split from apply_test_knobs so each headless entry point can run
// them before its own settle loop rather than growing a pump of its own.
static bool test_opens_already_restored() {
    const char* oid = std::getenv("HANABI_OPEN");
    const char* sid = std::getenv("HANABI_SPLIT");
    // The split half doesn't need the primary named beside it. A
    // script that restores a window split and names only the second
    // thread used to have that thread moved into a Multiplex on the
    // first pane, which is a different window from the one it declared.
    return sid && Settings::get().get_split_open() &&
           (!oid || Settings::get().get_split_pane(0) == oid) &&
           Settings::get().get_split_pane(1) == sid;
}

static void request_test_opens(ecs::AppComponent* app) {
    if (app == nullptr) return;
    // Restore puts the saved panes in the first frame now, focused pane
    // included. Asking for the same split again would refocus the first
    // pane and undo the state the script declared.
    if (test_opens_already_restored()) {
        app->view = ecs::SmartView::Chat;
        return;
    }
    // HANABI_OPEN=<id> opens a specific thread (the long perf fixture "rbig",
    // say). Sets requestOpenTab; the caller's settle frames land it.
    if (const char* oid = std::getenv("HANABI_OPEN"); oid && *oid) {
        app->requestOpenTab = oid;
        app->view = ecs::SmartView::Chat;
    }
    // HANABI_SPLIT=<id> opens a SECOND thread in the right pane. Needs
    // HANABI_OPEN to have named the primary.
    if (const char* sid = std::getenv("HANABI_SPLIT"); sid && *sid) {
        app->requestSplitOpen = sid;
        app->requestSplitOpenKeepsFocus = true;
    }
}


// HANABI_SHELL_DEMO=nested|multiplex[:<first>[,<second>]] builds that tree
// from the open tabs through the document's own operations, so a capture
// photographs the real renderer. The threads default to t6 and t1, which is
// what every shell state in scripts/screens.sh has always shown; naming
// them is how a fixture thread gets a pane in context instead of only ever
// standing alone. HANABI_QUEUE_DEMO=1 seeds the server queue and a send in
// flight.
static void apply_shell_demo(ecs::AppComponent* app) {
    if (app == nullptr) return;
    namespace M = ecs::model;
    auto* strip = ecs::find_singleton<ecs::TabStripComponent>();
    if (strip == nullptr) return;
    if (const char* q = std::getenv("HANABI_QUEUE_DEMO"); q && *q && std::string(q) != "0") {
        // Two rows the server holds, then one send still in flight below
        // them. That's the state that proves "Deliver now": it stands in
        // the last server row, not on the send that hasn't arrived.
        static bool queued = false;
        auto& pane = app->pane();
        if (!queued && pane.openSession && pane.openSession->queue.empty()) {
            queued = true;
            const std::string id = pane.openSession->summary.id;
            api::QueuedInput first;
            first.input = 910002;
            first.text = "can you look into storage usage and fix it";
            first.full_text = true;
            api::QueuedInput second;
            second.input = 910004;
            second.text = "yes, install it";
            second.full_text = true;
            second.apply = api::Apply::EndOfTurn;
            pane.openSession->queue = {first, second};
            pane.openSession->queue_known = true;
            api::OutgoingMessage m;
            m.text = "and tell me what it freed";
            m.target = app->composer_target_for(app->focusedPane);
            app->enqueue_send(id, m);
        }
    }
    const char* demo = std::getenv("HANABI_SHELL_DEMO");
    if (demo == nullptr || !*demo) return;
    static bool done = false;
    if (done) return;
    done = true;
    const std::string spec(demo);
    const std::size_t colon = spec.find(':');
    const std::string shape = spec.substr(0, colon);
    std::string first = "t6", second = "t1";
    if (colon != std::string::npos) {
        const std::string named = spec.substr(colon + 1);
        const std::size_t comma = named.find(',');
        if (!named.substr(0, comma).empty()) first = named.substr(0, comma);
        if (comma != std::string::npos && !named.substr(comma + 1).empty())
            second = named.substr(comma + 1);
    }
    M::sync_layout_from_ui(*strip, *app);
    auto panes = [&] { return M::layout_panes(*app->layoutDocument.live_window()); };
    if (shape == "nested") {
        if (panes().size() == 1)
            M::layout_split_beside(app->layoutDocument, first, panes()[0].tabs,
                                   M::LayoutDirection::Right);
        if (panes().size() >= 2)
            M::layout_split_beside(app->layoutDocument, second, panes()[1].tabs,
                                   M::LayoutDirection::Down);
    } else if (shape == "multiplex") {
        std::string group;
        if (M::layout_convert_to_group(app->layoutDocument, first, "Multiplex view", &group)) {
            const auto cells = M::shell_cell_leaves(app->layoutDocument.live_window()->root);
            if (!cells.empty())
                M::layout_move_to_tabs(app->layoutDocument, second, cells.front()->id);
            M::layout_select(app->layoutDocument, group);
            M::layout_set_grid(app->layoutDocument, group, 2, 2);
            M::layout_select(app->layoutDocument, group);
        }
    }
    M::materialize_layout(*strip, *app);
    app->view = ecs::SmartView::Chat;
}

// HANABI_THINK_DEMO=1 forces the live "thinking" indicator (pulsing dot +
// Thinking… + timer) into the open thread so it can be captured and scripted.
//
// Idempotent ON PURPOSE, and that is the whole fix: the loader finishes its
// async transcript fetch during the settle frames and REPLACES openSession,
// which used to drop the injected live message and take the indicator with it
// — the 26_thinking_dark screenshot has been photographing a thread with no
// indicator in it. Re-applying after the settle is what makes the knob honest,
// so it must be safe to call twice.
static bool stream_demo_wanted() {
    return std::getenv("HANABI_THINK_DEMO") != nullptr ||
           std::getenv("HANABI_MESSAGE_LIVE_DEMO") != nullptr;
}

static void apply_stream_demo(ecs::AppComponent* app) {
    if (app == nullptr || !app->pane().openSession) return;
    // The message fixture's live run (api/message_fixture.h). The mock seeds
    // the rows; the reader's side of the state lives here, because neither
    // half is a fact about the data. The run stands open, the way it does
    // for somebody who opened it -- untouched, the rows a comparison wants
    // are behind a folded header. And the reply, when there is one, is
    // pointed at by the real stream state under the same hold the thinking
    // demo uses, so the half-written markdown and the caret are the ones a
    // live turn draws rather than a settled likeness of them.
    if (const char* lv = std::getenv("HANABI_MESSAGE_LIVE_DEMO");
        lv && (std::string(lv) == "reply" || std::string(lv) == "work") &&
        app->pane().openSession->summary.id == "rmessagelive") {
        auto& msgs = app->pane().openSession->messages;
        for (const auto& m : msgs)
            if (m.kind == api::EventKind::Thinking ||
                m.role == api::Role::Tool) {
                if (app->expandedStretches.insert(m.id).second)
                    ++app->stretchEpoch;
                break;
            }
        if (std::string(lv) == "reply" && !msgs.empty() &&
            msgs.back().role == api::Role::Assistant) {
            app->streamActive = true;
            app->streamSessionId = app->pane().openSession->summary.id;
            app->streamPaneIndex = app->focusedPane;
            app->streamMsgIndex = msgs.size() - 1;
            app->streamLiveId = msgs.back().id;
            app->streamBuffer = msgs.back().text;
            app->streamHasText = true;
            app->streamActivity.clear();
            app->pane().selectedId = app->pane().openSession->summary.id;
            app->streamPhase = ecs::AppComponent::StreamPhase::Streaming;
            app->streamDemoHold = true;
            // The run started seven seconds after the reader asked.
            app->streamStartedAt = msgs.front().created_at + 7;
        }
        app->view = ecs::SmartView::Chat;
        return;
    }
    const char* th = std::getenv("HANABI_THINK_DEMO");
    if (!(th && *th && std::string(th) != "0")) return;

    auto& msgs = app->pane().openSession->messages;
    if (msgs.empty() || msgs.back().id != "__thinking_demo__") {
        api::Message live;
        live.role = api::Role::Assistant;
        live.id = "__thinking_demo__";
        live.text = "";
        const std::size_t first = msgs.size();
        msgs.push_back(live);
        app->pane().note_transcript_append(first, 1);
    }
    app->streamActive = true;
    app->streamSessionId = app->pane().openSession->summary.id;
    app->streamPaneIndex = app->focusedPane;
    app->streamMsgIndex = msgs.size() - 1;
    app->pane().selectedId = app->pane().openSession->summary.id;
    app->streamPhase = ecs::AppComponent::StreamPhase::Thinking;
    // Without this the loader finds a stream with no chunks left and finishes
    // it on the next tick, one frame after the knob runs.
    app->streamDemoHold = true;
    // Re-stamped on every application so the timer reads the same 32s however
    // many times this runs — a drifting number would rot every baseline. The
    // capture clock is what makes the reading exact: the renderer subtracts
    // this stamp from ITS reading of now, and both are the same frozen instant.
    app->streamStartedAt = capture_clock::now() - 32;
    app->view = ecs::SmartView::Chat;
}

static void apply_loading_demo(ecs::AppComponent* app) {
    if (app == nullptr) return;
    const char* d = std::getenv("HANABI_LOADING_DEMO");
    if (!(d && *d && std::string(d) != "0")) return;
    app->view = ecs::SmartView::Chat;
    app->pane().transcriptState = ecs::LoadState::Loading;
    // The thread on screen is the one loading, so the capture gets its
    // last copy under the connecting banner. A mismatched id here used
    // to force the blank spinner over a conversation the pane held.
    app->pane().transcriptLoadingId =
        app->pane().openSession ? app->pane().openSession->summary.id
                                : std::string("__loading_demo__");
}

static void apply_test_knobs(ecs::AppComponent* app) {
    if (app == nullptr) return;
    apply_stream_demo(app);
    // Screenshot affordance: HANABI_VIEW=blocked|review|starred|home forces
    // the landing smart-view so a headless capture can photograph any view
    // (including an empty one) without a click. Set AFTER the wait loop so a
    // restored tab's auto-open (which sets view=Chat) can't clobber it; we
    // also drop the selection so the smart-view — not a stale transcript —
    // renders. Ignored when unset.
    if (const char* v = std::getenv("HANABI_VIEW")) {
        // Panels carve the sidebar list; they aren't main-pane destinations.
        // The knob lights the panel and leaves Home (or the welcome chat)
        // standing beside it, which is what a click does too.
        std::string vs(v);
        if (vs == "starred") vs = "pinned";
        static const char* kPanels[] = {"home", "blocked", "review", "pinned",
                                        "archived", "snoozed", "automations"};
        bool panel = false;
        for (const char* id : kPanels) panel = panel || vs == id;
        if (vs == "artifacts") {
            app->requestOpenTab =
                ecs::model::surface_tab_id(ecs::model::Surface::Artifacts);
            app->requestOpenTabKeep = true;
            app->view = ecs::SmartView::Chat;
        } else if (vs == "spaces" && ecs::spaces_hold_data(*app)) {
            app->requestOpenTab =
                ecs::model::surface_tab_id(ecs::model::Surface::Spaces);
            app->requestOpenTabKeep = true;
            app->view = ecs::SmartView::Chat;
        } else if (panel) {
            app->sidebarPanel = vs;
            app->savedViewId.clear();
            app->view = ecs::SmartView::Home;
            app->pane().selectedId.clear();
        } else if (vs == "chat") {
            app->view = ecs::SmartView::Chat;
            app->pane().selectedId.clear();
            app->pane().openSession.reset();
        }
    }

    if (const char* q = std::getenv("HANABI_TEST_SEARCH"); q && *q)
        app->searchQuery = q;
    // Screenshot affordance: HANABI_TEST_OVERLAY selects an otherwise
    // keyboard- or pointer-only secondary surface for deterministic capture.
    if (const char* ov = std::getenv("HANABI_TEST_OVERLAY"); ov && *ov) {
        std::string os(ov);
        if (os == "settings") {
            app->requestOpenTab =
                ecs::model::surface_tab_id(ecs::model::Surface::Settings);
            app->requestOpenTabKeep = true;
        }
        else if (os == "composer") app->requestNewThread = true;
        else if (os == "shortcuts") app->showShortcuts = true;
        else if (os == "shortcuts-recording") {
            ecs::request_settings_pane(*app, "keyboard");
            app->shortcutRecording = static_cast<int>(
                hanabi::shortcuts::Command::OpenPalette);
        }
        else if (os == "find") app->pane().findOpen = true;
        else if (os == "palette") app->paletteOpen = true;
        else if (os == "search") {
            app->requestOpenTab = ecs::model::surface_tab_id(ecs::model::Surface::Search, app->searchQuery);
            app->requestOpenTabKeep = true;
        }
        else if (os == "model") app->modelPopoverOpen = true;
        else if (os.rfind("model:",0)==0) { app->modelPopoverOpen=true; app->modelMenuPage=os.substr(6); }
        else if (os == "effort") app->modelPopoverOpen = true;  // one panel now
        else if (os == "plan") app->planPopoverOpen = true;
        else if (os == "changes") app->changesPopoverOpen = true;
        else if (os == "bug_report") ecs::open_bug_report(*app, "menu");
        else if (os == "companion-roster") app->companionRosterOpen = true;
        else if (os == "companion" || os == "companion-task" || os == "companion-stage" ||
                 os == "companion-tabs") {
            const std::string session = ecs::companion_open::focused_session(*app);
            if (!session.empty()) {
                ecs::companion_open::open(
                    *app, session,
                    ecs::companion_container::entity_payload(
                        os == "companion" ? 'D' : 'T', os == "companion" ? "1234" : "555"),
                    os == "companion-stage" ? ecs::companion_container::Posture::Stage
                                            : ecs::companion_container::Posture::Split,
                    ecs::companion_container::kSplitWidth);
                if (os == "companion-tabs")
                    ecs::companion_open::open(
                        *app, session,
                        ecs::companion_container::entity_payload('D', "948120"));
                if (os == "companion") app->companion.requestFile = 0;
            }
        }
        else if (os == "context") app->contextPopoverOpen = true;
        else if (os == "nodes") app->nodePopoverOpen = true;
        else if (os == "slash") {
            const std::string id = app->pane().openSession
                                       ? app->pane().openSession->summary.id
                                       : std::string("__kickoff__");
            auto& state = ecs::model::pane_states().touch(
                ecs::model::pane_key(app->focusedPane, id));
            if (const char* d = std::getenv("HANABI_SLASH_DEMO"); d && *d)
                state.replyDraft = d;
            else
                state.replyDraft = "/";
            state.slashArmed = true;  // the capture stands in for typing it
        }
        else if (os == "toast")
            app->raise_toast("2 threads archived", "bulk-archive",
                             ecs::AppComponent::ToastUndo::BulkArchive);
        else if (os == "row-menu") {
            app->rowMenuOpen = true;
            app->rowMenuSessionId = "t2";
            app->rowMenuX = 320.0f;
            app->rowMenuY = 300.0f;
        }
        else if (os == "tab-menu") {
            auto tabs = afterhours::EntityQuery({.force_merge = true})
                            .whereHasComponent<ecs::TabStripComponent>()
                            .gen();
            if (!tabs.empty()) {
                auto& strip = tabs[0].get().get<ecs::TabStripComponent>();
                if (!strip.tabOrder.empty()) {
                    strip.menuOpen = true;
                    strip.menuTabId = strip.tabOrder.front();
                    strip.menuX = 360.0f;
                    strip.menuY = 88.0f;
                }
            }
        }
    }
    if (const char* d = std::getenv("HANABI_PALETTE_DEMO"); d && *d) {
        app->paletteOpen = true;
        app->paletteQuery = d;
    }
    // Screenshot affordance: HANABI_UNREAD_DEMO=<n> marks the open thread as
    // last read just before its Nth-from-last message, so the "new messages"
    // divider can be captured and tested. Writes the same persisted stamp a
    // real read would; the isolated HOME every harness uses keeps it out of a
    // real settings file.
    if (const char* u = std::getenv("HANABI_UNREAD_DEMO"); u && *u) {
        const int back = std::atoi(u);
        if (app->pane().openSession && back > 0) {
            const auto& ms = app->pane().openSession->messages;
            if (static_cast<int>(ms.size()) > back) {
                const int64_t at = ms[ms.size() - back - 1].created_at;
                if (at > 0)
                    Settings::get().set_last_read(app->pane().openSession->summary.id,
                                                  at);
            }
        }
    }

    // Screenshot affordance: HANABI_CONTEXT_USAGE=<used>[,stale] stands in for
    // the token accounting the journal backend sends on attach, so the composer's
    // proportion bar and its stale marker can be captured and tested against
    // the mock. The DENOMINATOR is not here — that is the real config key
    // (HANABI_CONTEXT_BUDGET_TOKENS); this supplies only the counted numerator
    // a mock session has no way to know.
    if (const char* u = std::getenv("HANABI_CONTEXT_USAGE"); u && *u) {
        if (app->pane().openSession) {
            const std::string spec(u);
            const size_t comma = spec.find(',');
            app->pane().openSession->context.used_tokens =
                std::atoll(spec.substr(0, comma).c_str());
            app->pane().openSession->context.stale =
                comma != std::string::npos && spec.substr(comma + 1) == "stale";
        }
    }

    if (const char* d = std::getenv("HANABI_UPLOAD_DEMO"); d && *d &&
        std::string(d) != "0") {
        app->transfer = std::make_shared<ecs::AppComponent::TransferShared>();
        app->transfer->phase.store(
            static_cast<int>(api::UploadPhase::Uploading));
        app->transfer->sentBytes.store(50);
        app->transfer->totalBytes.store(100);
    }

    // Screenshot affordance: HANABI_SELECT_DEMO=<text> pre-selects a run of
    // the open thread's first assistant message, so the selection band can be
    // photographed without a live drag. Render-only.
    if (const char* d = std::getenv("HANABI_SELECT_DEMO"); d && *d) {
        app->selectDemo = d;
    }

    // Screenshot affordance: HANABI_XSEARCH_DEMO=<text> opens the
    // across-threads search with a query already typed, so its results, its
    // snippets and — the point of the panel — the line admitting how much of
    // your history it could actually read can be photographed and scripted.
    // The chord that really opens it is Cmd+Shift+F, which no script can press
    // (afterhours_gaps.md #49). Render-only; reads the local cache, no network.
    if (const char* d = std::getenv("HANABI_XSEARCH_DEMO"); d && *d) {
        app->requestOpenTab =
            ecs::model::surface_tab_id(ecs::model::Surface::Search, d);
        app->requestOpenTabKeep = true;
    }

    // Screenshot affordance: HANABI_FIND_DEMO=<text> opens find-in-conversation
    // with a query already typed, so the match highlighting and the "N of M"
    // tally can be photographed. Render-only; no network.
    if (const char* d = std::getenv("HANABI_FIND_DEMO"); d && *d) {
        app->pane().findOpen = true;
        app->pane().findQuery = d;
    }
    if (const char* d = std::getenv("HANABI_TRANSCRIPT_ERROR_DEMO"); d && *d) {
        app->pane().transcriptState = ecs::LoadState::Error;
        app->pane().transcriptError = d;
    }

    // Screenshot affordance: HANABI_SKELETON_DEMO=1 forces the cold-cache
    // loading state (empty list + Loading) so the skeleton placeholder rows
    // can be photographed headlessly — the harness otherwise waits PAST
    // Loading and would never capture it. No network; render-only.
    if (const char* d = std::getenv("HANABI_SKELETON_DEMO"); d && *d &&
        std::string(d) != "0") {
        app->replace_sessions({});
        app->listState = ecs::LoadState::Loading;
        app->view = ecs::SmartView::Home;
        app->pane().selectedId.clear();
    }

    // Screenshot affordance: HANABI_LOADING_DEMO=1 forces the open
    // thread's connecting state, so the pane keeps its last copy under
    // the banner rather than blanking. Render-only; no network.
    apply_loading_demo(app);
    // Screenshot affordance: HANABI_OLDER_DEMO=1 forces the
    // earlier-history row into its paging ellipsis (loadingOlder=true),
    // so a headless capture can photograph it. Render-only.
    if (const char* d = std::getenv("HANABI_OLDER_DEMO"); d && *d &&
        std::string(d) != "0") {
        app->pane().loadingOlder = true;
        // A page is in flight because the reader went to the top, so the
        // capture stands there too rather than at the bottom with the row
        // scrolled away.
        app->pane().scrollTopPending = true;
    }
    // Screenshot affordance: HANABI_KICKOFF_DEMO=<text> fires the Home
    // landing composer's kickoff ONCE (create_session for a NEW thread),
    // proving the full Home -> type -> new tab -> Chat flow headlessly. The
    // loader creates the session, opens it in a tab, and switches to Chat —
    // exactly as a real Send/Enter from the landing composer would. Mock
    // backend generates the session; no real network.
    if (const char* d = std::getenv("HANABI_KICKOFF_DEMO"); d && *d &&
        std::string(d) != "0") {
        app->view = ecs::SmartView::Home;
        // Through the one kickoff door, so the demo's new thread carries the
        // launch defaults the same way a typed kickoff does.
        app->request_kickoff(api::attachments::outgoing(
            d, {}, api::OutgoingTarget{app->focusedPane, "", "__kickoff__"}));
    }
}

// ---------------------------------------------------------------------------
// The memory ladder (HANABI_MEMLADDER=1). See util/mem_ladder.h for why this
// exists and how to read what it prints; this is only the driver — the rungs,
// in the order a person climbs them.
//
// It runs INSIDE the headless capture path because that is the only place the
// app can be driven a step at a time: the windowed path hands the loop to the
// platform and never gives it back, and a rung is precisely "do one thing,
// then read". Nothing here draws to a file; the process exits after the table.
// ---------------------------------------------------------------------------

// What the app is holding right now, by container. The point of naming them
// individually is that a teardown rung that does not return its bytes is a
// question ("what is still held?") until this line answers it.
static std::string hold_note(const ecs::AppComponent& app) {
    char buf[768];
    std::size_t findEntries = 0;
    for (const auto& pane : app.panes) findEntries += pane.findMemo.entries();
    std::size_t tabs = 0;
    auto tabsQ = afterhours::EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::Tab>()
                     .gen();
    tabs = tabsQ.size();
    // GPU bytes are reported as the device's own total, because the estimate
    // beside it is an estimate: nothing in afterhours will say how many bytes
    // a texture is (afterhours_gaps.md #126), so the two columns are "what
    // hanabi believes it asked for" and "what the driver actually holds", and
    // the gap between them is the finding.
    char gpu[128];
    if (hanabi::gpu::device_accounting())
        std::snprintf(gpu, sizeof(gpu),
                      "gpu=%llu KB(ledger %zu KB) poolFail=%zu",
                      hanabi::gpu::device_bytes() / 1024,
                      hanabi::gpu::ledger_bytes() / 1024,
                      hanabi::decode_to_fit::pool_exhaustions());
    else
        std::snprintf(gpu, sizeof(gpu), "gpu=not measured poolFail=%zu",
                      hanabi::decode_to_fit::pool_exhaustions());
    std::snprintf(buf, sizeof(buf),
                  "sessions=%zu tabs=%zu lru=%zu paneStates=%zu(drafts %zu) "
                  "liveSubs=%zu find=%zu ledger=%zu/%zu outbox=%zu "
                  "sendQueue=%zu stream=%zu/%zuB entities=%zu "
                  "images=%zu(%zu KB) %s",
                  app.catalog_size(), tabs, app.transcriptCache.size(),
                  ecs::model::pane_states().size(),
                  ecs::model::pane_states().drafts(), app.liveSubs.size(),
                  findEntries, ecs::model::transcript_ledgers().slots(),
                  ecs::model::transcript_ledgers().total_rows(),
                  app.outboxRetry.size(), app.pendingSendQueue.size(),
                  app.streamQueue ? app.streamQueue->pending() : 0,
                  app.streamBuffer.size(),
                  afterhours::EntityHelper::get_entities().size(),
                  hanabi::inline_image::cached_count(),
                  hanabi::inline_image::cached_bytes() / 1024, gpu);
    return std::string(buf);
}

static int run_mem_ladder(afterhours::SystemManager& sm) {
    using namespace afterhours;

    auto* app = [] () -> ecs::AppComponent* {
        auto q = EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::AppComponent>()
                     .gen();
        return q.empty() ? nullptr : &q[0].get().get<ecs::AppComponent>();
    }();
    if (app == nullptr) {
        fprintf(stderr, "[ladder] no AppComponent\n");
        return 1;
    }
    auto strip_now = [] () -> ecs::TabStripComponent* {
        auto q = EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::TabStripComponent>()
                     .gen();
        return q.empty() ? nullptr : &q[0].get().get<ecs::TabStripComponent>();
    };

    const auto pump = [&sm](int n) {
        for (int i = 0; i < n; ++i) {
            const hanabi::AutoreleaseFrame framePool;
            hanabi::gfx::begin_frame();
            graphics::clear_background(theme::window_bg());
            sm.run(1.0f / 60.0f);
            graphics::end_frame();
        }
    };

    hanabi::memladder::Ladder ladder(pump, [app] { return hold_note(*app); });
    const int want = hanabi::memladder::sessions();
    const int churn = hanabi::memladder::churn();

    ladder.adopt_floor("process floor, before graphics or app state");

    // The list fetch is requested by the AppComponent's initial state, so
    // clearing the request BEFORE the first frame is what makes an empty rung
    // possible at all. Everything else about the app is live.
    app->requestListRefresh = false;
    ladder.mark("window + systems built, no frame yet", 0);
    ladder.mark("+ the app running, empty: no catalog, no tab");

    // 1. The catalog.
    app->requestListRefresh = true;
    for (int guard = 0;
         guard < 300 && (app->catalog_size() == 0 || app->listPending); ++guard)
        pump(1);
    ladder.mark("+ catalog loaded, sidebar drawing it");
    const size_t catalogSize = app->sessions.size();
    std::vector<std::string> ladderIds;
    ladderIds.reserve(app->sessions.size());
    for (const auto& session : app->sessions) {
        if (std::find(ladderIds.begin(), ladderIds.end(), session.id) ==
            ladderIds.end())
            ladderIds.push_back(session.id);
    }

    // 2. One thread. The first open pays for every lazy thing a transcript
    // touches, so it is its own rung — averaging it into the next one would
    // make the per-thread cost look several times larger than it is.
    const auto open_nth = [&](size_t i) {
        if (ladderIds.empty()) return;
        auto* strip = strip_now();
        if (strip == nullptr) return;
        ecs::model::open_session_in_tab(
            *strip, *app, ladderIds[i % ladderIds.size()], true);
        app->view = ecs::SmartView::Chat;
        pump(1);
        for (int guard = 0;
             guard < 7 &&
             (!app->pane().requestOpenId.empty() ||
              app->pane().transcriptPending || app->pane().diskReadPending);
             ++guard)
            pump(1);
    };
    open_nth(0);
    ladder.mark("+ the FIRST thread open");

    // 3. The rest, all left open, which is what a tab strip is.
    for (int k = 1; k < want; ++k) open_nth(static_cast<size_t>(k));
    ladder.mark("+ many threads open at once");

    if (app->sessions.size() > 1) {
        app->requestSplitOpen = app->sessions[1].id;
        pump(8);
    }
    for (std::size_t i = 0; i < app->active_pane_count(); ++i) {
        app->panes[i].findOpen = true;
        app->panes[i].findQuery = "retry";
    }
    app->outboxRetry.adopt("held-outbox", std::string(4096, 'o'));
    if (app->panes[0].openSession &&
        !app->panes[0].openSession->messages.empty()) {
        app->streamActive = true;
        app->streamDemoHold = true;
        app->streamSessionId = app->panes[0].selectedId;
        app->streamPaneIndex = 0;
        app->streamPhase = ecs::AppComponent::StreamPhase::Streaming;
        app->streamMsgIndex = app->panes[0].openSession->messages.size() - 1;
        app->streamBuffer.assign(64 * 1024, 's');
        app->streamQueue = std::make_shared<ecs::model::StreamQueue>();
        for (int q = 0; q < 128; ++q)
            app->streamQueue->push(
                {ecs::model::StreamItem::Kind::Text, std::string(256, 'q'), "", 0});
    }
    app->searchQuery = "retry";
    pump(static_cast<int>(catalogSize / 8) + 4);
    ladder.mark("+ two panes, find, index, outbox and streaming");

    app->searchQuery.clear();
    for (auto& pane : app->panes) {
        pane.findOpen = false;
        pane.findQuery.clear();
        pane.findMemo.clear();
    }
    app->outboxRetry.restore({});
    app->streamActive = false;
    app->streamDemoHold = false;
    app->streamSessionId.clear();
    app->streamBuffer.clear();
    app->streamQueue.reset();
    // A frame with find closed first. Find is per tab now, so closing the
    // split in the same breath let the surviving pane adopt the other
    // tab's still-open search and rebuild the memo this rung just cleared.
    pump(2);
    app->requestSplitClose = true;
    pump(8);
    ladder.mark("- transient holders released");

    // 4. Scrolled: the dial that realizes rows the virtualiser had skipped.
    for (int k = 0; k < 240; ++k) {
        (void)hanabi::soak::scroll_named("transcript_scroll", k < 120 ? 24.0f : -24.0f);
        (void)hanabi::soak::scroll_named("sidebar_scroll", k < 120 ? 18.0f : -18.0f);
        pump(1);
    }
    ladder.mark("+ scrolled both panes end to end");

    // 5. Give it all back. This is the rung the whole ladder is built for: the
    // app is now in exactly the state rung 2 measured, so every byte above
    // that reading is held per thread opened.
    const auto close_all = [&] {
        for (int guard = 0; guard < 4096; ++guard) {
            auto* strip = strip_now();
            if (strip == nullptr || strip->tabOrder.empty()) break;
            {
                auto front = afterhours::EntityHelper::getEntityForID(strip->tabOrder.front());
                if (!front.valid() || !front->has<ecs::Tab>()) break;
                ecs::model::request_close(*strip, *app, front->get<ecs::Tab>().sessionId,
                                          ecs::model::CloseIntent::Forced);
            }
            pump(1);
        }
        pump(4);
    };
    close_all();
    ladder.mark("- every tab closed, back to the empty app");

    // 6. Churn: open and close ONE at a time, `churn` times. Rung 5 answers
    // "what do N open tabs cost"; this answers the different and nastier
    // question "what does the Nth thread you ever opened cost after you closed
    // it" — the shape of the complaint, which is about an app that has been
    // running all day.
    for (int k = 0; k < churn; ++k) {
        // Ids the tab rung never touched, so this measures a thread the app
        // is seeing for the FIRST time — reopening the same eight would
        // measure a cache hit and report zero.
        open_nth(static_cast<size_t>(want + k));
        close_all();
    }
    // 7. Images. Every distinct path the composer has ever shown a chip for
    // becomes a GPU texture in hanabi::inline_image's cache. The attachment
    // LIST is capped at five; the cache behind it is not, and a chip removed
    // does not unload anything. HANABI_MEM_IMAGE_DIR=<dir> attaches every .png
    // in the directory ONE AT A TIME, clearing the list between, which is
    // exactly what a person pasting screenshots all day does.
    if (const char* dir = std::getenv("HANABI_MEM_IMAGE_DIR");
        dir != nullptr && *dir != '\0') {
        std::vector<std::string> pngs;
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec))
            if (e.path().extension() == ".png") pngs.push_back(e.path().string());
        std::sort(pngs.begin(), pngs.end());
        const std::string attachmentId = app->pane().openSession
                                             ? app->pane().openSession->summary.id
                                             : std::string("__kickoff__");
        auto& attachments = ecs::model::pane_states()
                                .touch(ecs::model::pane_key(app->focusedPane,
                                                          attachmentId))
                                .attachments;
        for (const std::string& png : pngs) {
            auto staged = api::attachments::stage(png);
            if (staged.ok) attachments.push_back(std::move(staged.value));
            pump(3);
            attachments.clear();
            pump(1);
        }
        std::printf("[ladder] attached and removed %zu images one at a time\n",
                    pngs.size());
        ladder.mark("+ every image attached, then removed again");
    }

    ladder.mark("- after opening and closing one at a time, N times");
    // Nothing happens between this rung and the one above it. Its delta is
    // therefore the instrument's own residue, and every other delta has to
    // clear it to mean anything.
    ladder.mark("  (the same state again -- this delta is the noise floor)");

    std::printf("\n[ladder] catalog %zu sessions | %d tabs open at the peak | "
                "%d single opens churned\n",
                catalogSize, want, churn);
    ladder.report();
    ladder.compare("+ catalog loaded, sidebar drawing it",
                   "+ scrolled both panes end to end",
                   "- every tab closed, back to the empty app", want);
    ladder.noise();
    ladder.compare("- every tab closed, back to the empty app",
                   "- every tab closed, back to the empty app",
                   "- after opening and closing one at a time, N times", churn);
    if (const int hold = hanabi::memladder::hold_seconds(); hold > 0) {
        std::printf("[ladder] holding %d s at the last rung -- pid %d\n", hold,
                    static_cast<int>(::getpid()));
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::seconds(hold));
    }
    graphics::close_window();
    return 0;
}

// --atlas-stress: FILL the glyph atlas on purpose and check that the detector
// says so.
//
// A detector for a condition nobody has ever reached is a detector nobody has
// ever seen work. afterhours_gaps.md #350/#353 record what is still missing (a 2048x2048
// fontstash atlas with no error callback, whose overflow shows up as
// measure_text returning a WRONG number and then 0.0) and recorded that hanabi
// was nowhere near it -- which is exactly the state in which a guard is
// written, shipped, and never once exercised.
//
// So this mode drives the app's own measurement seam (theme::text_px, the same
// function every label in the app is laid out through) over the printable
// ASCII set at escalating point sizes until the atlas cannot take another
// glyph, and reports:
//
//   * the size at which measurement first went wrong, and what it returned;
//   * whether hanabi::atlas noticed, and with which fault;
//   * whether a DIRECT probe for a fresh glyph agrees.
//
// Exit 0 means the atlas overflowed AND the detector fired. Exit 1 means the
// detector stayed quiet through an overflow, which is the regression this mode
// exists to catch. Exit 2 means the atlas never overflowed at all (the run
// proves nothing; the ceiling moved).
//
// Nothing here is part of a normal run: it is reachable only from the flag.
static int run_atlas_stress() {
    using namespace afterhours;

    graphics::Config gcfg{};
    gcfg.display = graphics::DisplayMode::Headless;
    gcfg.width = 320;
    gcfg.height = 240;
    gcfg.target_fps = 60;
    if (!graphics::init(gcfg)) {
        fprintf(stderr, "[atlas-stress] headless graphics init failed\n");
        return 2;
    }
    Preload::get().init(product_branding::kAppName).make_singleton();

    std::string ascii;
    for (char c = 33; c < 127; ++c) ascii.push_back(c);

    // A reference the atlas is guaranteed to already hold, re-measured every
    // step. It must never move: fontstash caches a glyph per (codepoint,
    // size), so a size already rasterised stays correct even after the atlas
    // fills. If THIS ever changes, the failure is not an atlas overflow.
    const float refPx = 13.0f;
    const float refW = theme::text_px(ascii.c_str(), refPx);

    printf("[atlas-stress] atlas is 2048x2048 R8, allocated once at init and "
           "never grown (afterhours backends/sokol/backend.h:104).\n");
    printf("[atlas-stress] reference: %zu glyphs at %.0fpt measure %.1f px\n",
           ascii.size(), static_cast<double>(refPx),
           static_cast<double>(refW));
    printf("[atlas-stress] %-6s %12s %10s %8s\n", "pt", "width", "faults",
           "probe");
    fflush(stdout);

    float firstBadPx = 0.0f;
    float firstBadW = -1.0f;
    unsigned long long faultsAtFirstBad = 0;
    bool probeSaidFull = false;

    // Sizes climb rather than repeat: fontstash keys a glyph on (codepoint,
    // size*10, blur), so each new size is 94 genuinely new rects. 2048x2048 is
    // ~4.2M pixels; the run is bounded by the size sweep, not by a timer.
    for (float px = 16.0f; px <= 512.0f; px += 4.0f) {
        const unsigned long long before = hanabi::atlas::fault_count();
        const float w = theme::text_px(ascii.c_str(), px);
        const unsigned long long after = hanabi::atlas::fault_count();
        const bool probeOk =
            hanabi::atlas::probe(px, [](const char* t, float p) {
                return afterhours::measure_text(afterhours::Font{}, t, p, 1.0f).x;
            });
        if (!probeOk) probeSaidFull = true;

        const bool interesting =
            (after != before) || !probeOk || (px <= 32.0f) ||
            (static_cast<int>(px) % 64 == 0);
        if (interesting) {
            printf("[atlas-stress] %-6.0f %12.1f %10llu %8s\n",
                   static_cast<double>(px), static_cast<double>(w), after,
                   probeOk ? "ok" : "FULL");
            fflush(stdout);
        }
        if (firstBadW < 0.0f && (after != before || !probeOk)) {
            firstBadPx = px;
            firstBadW = w;
            faultsAtFirstBad = after;
        }
        if (firstBadW >= 0.0f && px > firstBadPx + 64.0f) break;
    }

    const float refAgain = theme::text_px(ascii.c_str(), refPx);
    const bool overflowed = probeSaidFull || firstBadW >= 0.0f;
    const unsigned long long faults = hanabi::atlas::fault_count();

    printf("\n[atlas-stress] RESULT\n");
    printf("  atlas overflowed:        %s\n", overflowed ? "yes" : "no");
    if (firstBadW >= 0.0f)
        printf("  first bad measurement:   %.0fpt -> %.1f px (faults %llu)\n",
               static_cast<double>(firstBadPx),
               static_cast<double>(firstBadW), faultsAtFirstBad);
    printf("  detector fired:          %s (%llu fault%s, first %s)\n",
           faults ? "YES" : "no", faults, faults == 1 ? "" : "s",
           hanabi::atlas::fault_name(hanabi::atlas::first_fault()));
    printf("  cached reference held:   %.1f -> %.1f px at %.0fpt\n",
           static_cast<double>(refW), static_cast<double>(refAgain),
           static_cast<double>(refPx));
    fflush(stdout);

    graphics::close_window();
    if (!overflowed) {
        fprintf(stderr,
                "[atlas-stress] the atlas never overflowed; this run proves "
                "nothing about the detector.\n");
        return 2;
    }
    if (faults == 0) {
        fprintf(stderr,
                "[atlas-stress] THE ATLAS OVERFLOWED AND NOTHING SAID SO. "
                "That is the exact failure src/util/atlas_guard.h exists to "
                "prevent.\n");
        return 1;
    }
    return 0;
}

// Headless one-shot: render the real UI to an offscreen texture and write a
// PNG, with no window and no screen-recording permission. Used for docs and
// smoke tests. Returns process exit code.
static void run_idle_timing(afterhours::SystemManager& sm) {
    const char* value = std::getenv("HANABI_IDLE_TIMING");
    if (value == nullptr || *value == '\0') return;
    int callbacks = std::atoi(value);
    if (callbacks < 120) callbacks = 1200;

    const bool disabled = [] {
        const char* v = std::getenv("HANABI_IDLE_DISABLE");
        return v != nullptr && *v != '\0' && std::string_view(v) != "0";
    }();
    const bool fixedTenFps = [] {
        const char* v = std::getenv("HANABI_IDLE_FIXED_10FPS");
        return v != nullptr && *v != '\0' && std::string_view(v) != "0";
    }();
    hanabi::FrameActivityPolicy policy(!disabled);
    const unsigned long long cpuStart = hanabi::prof::cpu_nanos();
    const unsigned long long allocStart = hanabi::prof::alloc_count();
    int rendered = 0;
    int why[21] = {};
    constexpr std::uint64_t kCallbackUs = 8333;

    // HANABI_IDLE_REALTIME=1: each callback waits for its wall-clock slot, so
    // 1,200 callbacks are ten real seconds -- the live stream, the refetch
    // debounce and any other real-time clock run as they do in the app.
    static const bool realtime = std::getenv("HANABI_IDLE_REALTIME") != nullptr;
    const auto wallStart = std::chrono::steady_clock::now();
    long long lastEventSeen = 0;
    for (int i = 0; i < callbacks; ++i) {
        hanabi::FrameSignals signals;
        if (realtime)
            std::this_thread::sleep_until(wallStart + std::chrono::microseconds(
                                                          static_cast<long long>(i) * kCallbackUs));
        auto query = afterhours::EntityQuery({.force_merge = true})
                         .whereHasComponent<ecs::AppComponent>()
                         .gen();
        // HANABI_AUDIT_LIST_EVERY=<callbacks>: the session list lands again
        // that often, unchanged -- what a live run's events cost the catalog
        // (the loader refetches the list once a second while one streams).
        static const int listEvery = [] {
            const char* v = std::getenv("HANABI_AUDIT_LIST_EVERY");
            return v ? std::atoi(v) : 0;
        }();
        // HANABI_AUDIT_SEND=<text>: a reply to t1 goes out at callback 30 --
        // with HANABI_MOCK_STREAM_HOLD it stays in flight, so the run measures
        // the thinking state a reader sits through while a turn runs.
        static const char* auditSend = std::getenv("HANABI_AUDIT_SEND");
        if (auditSend != nullptr && i == 30 && !query.empty()) {
            auto& a = query[0].get().get<ecs::AppComponent>();
            api::OutgoingMessage m;
            m.text = auditSend;
            m.target = api::OutgoingTarget{0, "t1", "t1"};
            a.requestStream = std::move(m);
        }
        if (listEvery > 0 && i > 0 && i % listEvery == 0 && !query.empty()) {
            auto& a = query[0].get().get<ecs::AppComponent>();
            auto rows = a.sessions;
            a.replace_sessions(std::move(rows));
            a.requestListRefresh = false;
            signals.async_ready = true;  // the list future landing wakes a frame
        }
        if (!query.empty()) {
            auto& a = query[0].get().get<ecs::AppComponent>();
            signals.merge_from(hanabi::collect_app_frame_signals(a));
            // As app_frame does: a live event wakes a frame.
            const long long ev = a.lastEventMs.load();
            signals.sse_event = signals.sse_event || (ev != 0 && ev != lastEventSeen);
            lastEventSeen = ev;
            // HANABI_AUDIT_WARM_TABS=1: every restored tab is in the
            // transcript cache, as it is once a reader has clicked through
            // them (the live pool only subscribes cached tabs).
            // HANABI_AUDIT_CACHE_FILES=<n>: the disk cache already holds n
            // transcripts (~4 KB each), as a reader's does after weeks -- what
            // the cap check walks when it scans.
            static bool seeded = false;
            if (!seeded && i == 0) {
                seeded = true;
                if (const char* nf = std::getenv("HANABI_AUDIT_CACHE_FILES"); nf && std::atoi(nf) > 0) {
                    const std::string dir = api::disk_cache::cache_dir();
                    std::error_code ec;
                    std::filesystem::create_directories(dir, ec);
                    const std::string body(4000, 'x');
                    for (int k = 0; k < std::atoi(nf); ++k) {
                        std::ofstream o(std::filesystem::path(dir) / ("tx_seed" + std::to_string(k) + ".json"));
                        o << "{\"summary\":{},\"pad\":\"" << body << "\"}";
                    }
                }
            }
            static bool warmed = false;
            if (!warmed && i >= 10 && std::getenv("HANABI_AUDIT_WARM_TABS") && a.client) {
                warmed = true;
                int n = 0;
                for (const auto& sid : Settings::get().get_open_tabs()) {
                    auto r = a.client->get_session(sid, 40);
                    if (r.ok) {
                        a.transcriptCache.put(std::move(r.value));
                        ++n;
                    }
                }
                std::fprintf(stderr, "audit: warmed %d tabs\n", n);
            }
        }
        hanabi::collect_ui_frame_signals(signals);
        if (fixedTenFps) {
            signals = {};
            signals.timer = true;
        }

        const std::uint64_t nowUs = static_cast<std::uint64_t>(i) * kCallbackUs;
        const auto decision = policy.decide(nowUs, signals);
        if (!decision.render) continue;
        // Why this frame drew (HANABI_IDLE_WHY prints the tally): the bit
        // that kept the loop awake, per rendered frame.
        for (int b = 0; b < 21; ++b)
            if (static_cast<std::uint32_t>(decision.activity) & (1u << b)) ++why[b];
        float dt = 1.0f / 120.0f;
        if (policy.started()) {
            dt = static_cast<float>(nowUs - policy.last_frame_us()) / 1000000.0f;
            hanabi::status_mark::faces_motion().clock += std::max(0.0f, dt - 0.1f);
            dt = std::min(dt, 0.1f);
        }
        policy.rendered(nowUs);
        const hanabi::AutoreleaseFrame framePool;
        hanabi::gfx::begin_frame();
        afterhours::graphics::clear_background(theme::window_bg());
        ecs::drive_caret_clocks(dt);
        sm.run(dt);
        afterhours::graphics::end_frame();
        ++rendered;
    }

    // A held audit send is let go, so the stream worker can finish and the
    // process can exit.
    if (std::getenv("HANABI_AUDIT_SEND") != nullptr) api::mock_hooks::release_streams();
    const double logicalSeconds =
        static_cast<double>(callbacks) * static_cast<double>(kCallbackUs) /
        1000000.0;
    const double cpuMs = static_cast<double>(hanabi::prof::cpu_nanos() - cpuStart) /
                         1000000.0;
    const unsigned long long allocations =
        hanabi::prof::alloc_count() - allocStart;
    if (std::getenv("HANABI_MOCK_LIVE") != nullptr) {
        const auto st = api::mock_hooks::live_stats();
        {
            auto q = afterhours::EntityQuery({.force_merge = true}).whereHasComponent<ecs::AppComponent>().gen();
            if (!q.empty())
                for (auto& [id, ls] : q[0].get().get<ecs::AppComponent>().liveSubs)
                    if (ls.sub) ls.sub->stop();  // the scripted workers end before the process does
        }
        std::string subs;
        auto q = afterhours::EntityQuery({.force_merge = true}).whereHasComponent<ecs::AppComponent>().gen();
        if (!q.empty())
            for (const auto& [id, ls] : q[0].get().get<ecs::AppComponent>().liveSubs) subs += (subs.empty() ? "" : ",") + id;
        std::printf("LiveFetch: full=%ld incremental=%ld rows=%ld persists=%ld subs=%s\n", st.full,
                    st.incremental, st.rows, ecs::loader_persist_stats().requests,
                    subs.c_str());
        const auto pc = ecs::loader_persist_stats();
        api::disk_cache::flush_transcript_writes();
        const auto ws = api::disk_cache::transcript_writer_stats();
        std::printf("PersistCost: frame_thread_calls=%ld total_ms=%.3f max_ms=%.3f writer_written=%llu "
                    "coalesced=%llu writer_ms=%.3f writer_max_ms=%.3f\n",
                    pc.calls, pc.total_ms, pc.max_ms, static_cast<unsigned long long>(ws.written),
                    static_cast<unsigned long long>(ws.coalesced), ws.workerMs, ws.maxWriteMs);
    }
    if (std::getenv("HANABI_IDLE_WHY") != nullptr) {
        static const char* kNames[21] = {"startup", "pointer", "key", "resize", "exposure", "native",
                                         "async_ready", "sse", "state_request", "split", "animation",
                                         "streaming", "thinking", "scrolling", "dragging", "caret",
                                         "timer", "pending_future", "idle_pulse", "backdrop", "pending_click"};
        std::printf("IdleWhy:");
        for (int b = 0; b < 21; ++b)
            if (why[b] > 0) std::printf(" %s=%d", kNames[b], why[b]);
        std::printf("\n");
    }
    std::printf("IdleTiming: callbacks=%d frames=%d logical_seconds=%.3f "
                "cpu_ms_per_sec=%.3f allocs_per_sec=%.1f "
                "cpu_ms_per_frame=%.4f allocs_per_frame=%.1f\n",
                callbacks, rendered, logicalSeconds, cpuMs / logicalSeconds,
                static_cast<double>(allocations) / logicalSeconds,
                rendered == 0 ? 0.0 : cpuMs / static_cast<double>(rendered),
                rendered == 0 ? 0.0
                              : static_cast<double>(allocations) /
                                    static_cast<double>(rendered));
    std::fflush(stdout);
}

static int run_headless_screenshot(const std::string& path, int w, int h) {
    using namespace afterhours;

    // Rung 0 of the memory ladder, taken before graphics, app state or a
    // single system exists. A no-op unless HANABI_MEMLADDER is set.
    hanabi::memladder::record_floor();

    // HANABI_STARTUP_PROF=1: attribute the HEADLESS FirstFrame. The gate reads
    // FirstFrame (~200-250 ms) while Startup reads ~25 ms, and for a long time
    // nobody could say what the ~175 ms in between was — Startup stops at
    // "systems ready" and FirstFrame is logged inside the capture loop, so
    // every settle frame, sleep and pump in between fell in a hole neither
    // number covered. These marks close that hole.
    const bool hprof = [] {
        const char* v = std::getenv("HANABI_STARTUP_PROF");
        return v && *v && std::string(v) != "0";
    }();
    auto hmark = [&](const char* what) {
        if (!hprof) return;
        auto now = std::chrono::high_resolution_clock::now();
        log_info("  [hprof] {:<26}: {} ms (cumulative from process start)",
                 what,
                 std::chrono::duration_cast<std::chrono::milliseconds>(
                     now - app_state::startTime)
                     .count());
        fflush(stdout);
    };
    int settleFrames = 0;

    // One clock reading for the whole capture, so a duration that is set up in
    // one frame and rendered in a later one cannot straddle a second boundary
    // and photograph a different number (see util/capture_clock.h).
    capture_clock::freeze();
    // A capture has nobody in front of it, so a clicked link must not reach a
    // browser (see src/ui/link_detect.h).
    hanabi::links::headless() = true;
    hanabi::ui_clock::headless_run() = true;

    // NOTE on hi-DPI: the WINDOWED app already runs high_dpi=true, so the real
    // window is crisp on Retina. This HEADLESS capture path renders into a
    // fixed w*h offscreen texture and the Metal backend does not supersample
    // it — `Config.hidpi` is honored only by the raylib backend, and there is
    // no render-scale or sample-count on `graphics::Config` at all
    // (afterhours_gaps.md #101, #92). We do NOT patch vendored afterhours.
    //
    // What DOES work, and the old note here said it did not: pass a 2x w/h AND
    // set HANABI_UI_SCALE=2.0 (src/test_hooks.h). In Adaptive scaling mode —
    // which is what setup_app_state selects — theme.ui_scale multiplies every
    // pixels() value including explicit font sizes, so the result is the same
    // UI at twice the size rather than a thin sidebar in a big canvas. That is
    // what `HANABI_SHOOT_2X=1 scripts/shoot_hanabi.sh` captures and reduces
    // with LANCZOS.
    //
    // It is a layout ZOOM, not a supersample, and for the parity metric that
    // distinction is the whole answer: the strings are re-advanced at the
    // larger size rather than sampled more finely, so a 2x-reduced capture
    // scores WORSE on every text region and better on every drawn shape. Do
    // not make it the default; the numbers are in
    // docs/visual-parity/FRICTION_LOG.md, "Capturing at 2x (feat/vis-hidpi)".
    graphics::Config gcfg{};
    gcfg.display = graphics::DisplayMode::Headless;
    gcfg.width = w;
    gcfg.height = h;
    gcfg.target_fps = 60;
    if (!graphics::init(gcfg)) {
        fprintf(stderr, "headless init failed (no GPU?)\n");
        return 1;
    }
    hmark("graphics::init");

    Preload::get().init(product_branding::kAppName).make_singleton();
    hmark("preload");
    setup_app_state();
    hmark("setup_app_state");

    SystemManager sm;
    app_state::systemManager = &sm;
    build_systems(sm);
    hmark("build_systems");

    // Pay the GPU's first-use costs -- the icon atlas, its blend pipeline, the
    // glyph atlas and the four draw paths -- on a frame that builds no widget
    // tree, so the first REAL frame is warm. See util/prewarm.h and
    // afterhours_gaps.md #155.
    hanabi::prewarm::run();
    hmark("prewarm");

    auto readyTime = std::chrono::high_resolution_clock::now();
    auto startupMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         readyTime - app_state::startTime)
                         .count();
    log_info("Startup: {} ms", startupMs);
    fflush(stdout);
    fflush(stderr);

    // The memory ladder runs INSTEAD of a capture: it needs the app empty at
    // its second rung, and the wait-for-list block below is what fills it.
    if (hanabi::memladder::enabled()) return run_mem_ladder(sm);

    // Wait for the initial session-list fetch to resolve before capturing.
    // The windowed app runs forever and keeps polling the future, so it always
    // populates once the fetch lands; but this headless path renders a FIXED
    // handful of frames then captures. Against a real network backend the
    // list fetch takes a few hundred ms — far longer than kFrames at 60fps —
    // so without this wait the capture happens while listState is still
    // Loading and the sidebar/digest are empty. Pump frames (so the loader
    // system keeps polling the future) until the list leaves the Loading
    // state, capped so a hung/offline backend can't wedge the capture. The
    // mock resolves on the first poll, so this adds ~0 frames for the mock.
    auto* appForWait = [] () -> ecs::AppComponent* {
        auto q = EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::AppComponent>()
                     .gen();
        return q.empty() ? nullptr : &q[0].get().get<ecs::AppComponent>();
    }();
    if (appForWait) {
        // IMPORTANT: gate on WALL-CLOCK time, not a frame count. Headless
        // frames don't sleep to target_fps — the loop runs as fast as the CPU
        // allows, so a fixed frame budget (e.g. 300 "frames") elapses in a few
        // milliseconds, far short of the real network fetch (~hundreds of ms)
        // and the capture fires while listState is still Loading (empty list).
        // Pump frames until the list leaves Loading/Idle OR the deadline hits,
        // sleeping a beat each iteration so we actually wait real time and
        // don't spin the CPU. The mock resolves on the first poll, so it exits
        // this loop immediately (adds ~0 wait).
        // We wait for the session LIST to load AND, if a tab is open, for that
        // tab's TRANSCRIPT to finish loading too — otherwise against the real
        // (async network) backend the capture fires while the transcript is
        // still Loading and the pane shows "Loading…" instead of the messages
        // (afterhours_gaps #21). The mock resolves both synchronously.
        constexpr auto kMaxWait = std::chrono::seconds(10);
        auto deadline = std::chrono::steady_clock::now() + kMaxWait;
        // Is everything the capture needs actually here?
        auto ready = [&] {
            const bool listReady =
                appForWait->listState != ecs::LoadState::Loading &&
                appForWait->listState != ecs::LoadState::Idle;
            // A transcript is "pending" only when a thread is actually open and
            // its fetch hasn't resolved. No open thread => nothing to wait for.
            const bool transcriptPending =
                !appForWait->pane().selectedId.empty() &&
                (appForWait->pane().transcriptState == ecs::LoadState::Loading ||
                 appForWait->pane().transcriptState == ecs::LoadState::Idle);
            return listReady && !transcriptPending;
        };
        // The sleep BACKS OFF rather than sitting at 8 ms. Two bugs it fixes,
        // both measured:
        //
        //  1. The old loop slept AFTER the render and re-checked at the top,
        //     so the iteration that actually resolved the fetch still paid a
        //     full 8 ms sleep before anyone noticed. Every launch bought one
        //     sleep it had no use for.
        //  2. The 8 ms floor was sized for a network backend, but the mock
        //     resolves list_sessions() in 0.118 ms. The mock path took 3
        //     iterations x 8 ms = 24 ms of pure sleep on every headless launch
        //     and every screenshot, which is every scripted test in the suite.
        //
        // 1,2,4,8,8,... reaches the old cadence in four iterations, so a real
        // network fetch of a few hundred ms polls essentially as before (~40
        // renders over 300 ms vs ~37), while the mock pays 3 ms instead of 24.
        int sleepMs = 1;
        while (std::chrono::steady_clock::now() < deadline) {
            if (ready()) break;
            ++settleFrames;
            {
                // Scoped to the RENDER and nothing else. The first version put
                // this at the top of the loop body, so its wall column also
                // carried the backoff sleep below -- and on a box at load 20 a
                // 1 ms sleep is 18 ms of waiting to be rescheduled, which read
                // as a 21 ms second frame that no pre-warm could ever move.
                const hanabi::launch_curve::Frame curveFrame{"settle"};
                const hanabi::AutoreleaseFrame framePool;
                hanabi::gfx::begin_frame();
                graphics::clear_background(theme::window_bg());
                sm.run(1.0f / 60.0f);
                graphics::end_frame();
            }
            // Ask again before sleeping: this render is usually the one that
            // resolved it, and the old shape slept anyway.
            if (ready()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
            if (sleepMs < 8) sleepMs *= 2;
        }
        if (hprof)
            log_info("  [hprof] settle loop ran {} frames", settleFrames);
        hmark("settle-wait loop");

        // Perf/screenshot affordance: HANABI_OPEN=<id> opens a specific thread
        // in the headless capture (used to open the long perf fixture "rbig"
        // or the rich mock "r9"). Sets requestOpenTab so the loader fetches +
        // opens it; a few pump frames below let it land before capture/timing.
        if (const char* oid = std::getenv("HANABI_OPEN");
            oid && *oid && !test_opens_already_restored()) {
            appForWait->requestOpenTab = oid;
            appForWait->view = ecs::SmartView::Chat;
            for (int p = 0; p < 6; ++p) {
                const hanabi::AutoreleaseFrame framePool;
                hanabi::gfx::begin_frame();
                graphics::clear_background(theme::window_bg());
                sm.run(1.0f / 60.0f);
                graphics::end_frame();
            }
        }

        // Screenshot affordance: HANABI_SPLIT=<id> opens a SECOND thread in the
        // right split pane (I2), so the split-view can be captured headlessly.
        // Requires HANABI_OPEN to have set the primary pane first.
        if (const char* sid = std::getenv("HANABI_SPLIT");
            sid && *sid && !test_opens_already_restored()) {
            appForWait->requestSplitOpen = sid;
            appForWait->requestSplitOpenKeepsFocus = true;
            appForWait->view = ecs::SmartView::Chat;
            for (int p = 0; p < 6; ++p) {
                const hanabi::AutoreleaseFrame framePool;
                hanabi::gfx::begin_frame();
                graphics::clear_background(theme::window_bg());
                sm.run(1.0f / 60.0f);
                graphics::end_frame();
            }
        }
        apply_shell_demo(appForWait);
        for (int p = 0; p < 8; ++p) {
            const hanabi::AutoreleaseFrame framePool;
            hanabi::gfx::begin_frame();
            graphics::clear_background(theme::window_bg());
            sm.run(1.0f / 60.0f);
            graphics::end_frame();
        }
        apply_stream_demo(appForWait);
        if (stream_demo_wanted()) {
            for (int p = 0; p < 4; ++p) {
                const hanabi::AutoreleaseFrame framePool;
                hanabi::gfx::begin_frame();
                graphics::clear_background(theme::window_bg());
                sm.run(1.0f / 60.0f);
                graphics::end_frame();
            }
        }
        // Perf/screenshot affordance: HANABI_EXPAND=1 pre-expands every tool
        // pile + the sub-agent rollup in the open thread so a headless capture
        // can photograph the EXPANDED nested sub-rows / chips. Uses the same
        // expandedPiles state the click path toggles; render-only.
        if (const char* ex = std::getenv("HANABI_EXPAND"); ex && *ex &&
            std::string(ex) != "0") {
            ++appForWait->stretchEpoch;
            if (appForWait->pane().openSession) {
                appForWait->expandedPiles.insert(ecs::model::subagent_rollup_key(
                    appForWait->pane().layoutTabs, appForWait->focusedPane,
                    appForWait->pane().openSession->summary.id));
                const auto& ms = appForWait->pane().openSession->messages;
                for (size_t k = 0; k < ms.size(); ++k) {
                    const auto work = [](const api::Message& m) {
                        return m.role == api::Role::Tool || m.kind == api::EventKind::Thinking ||
                               (m.role == api::Role::Assistant && m.subtitle == "thinking");
                    };
                    if (!ms[k].id.empty() && work(ms[k]) && (k == 0 || !work(ms[k-1])))
                        appForWait->expandedStretches.insert(ms[k].id);
                    if (ms[k].role == api::Role::Tool)
                        appForWait->expandedPiles.insert(
                            ms[k].id.empty() ? ("pile" + std::to_string(k))
                                             : ms[k].id);
                }
            }
        }

        apply_test_knobs(appForWait);

    }

    // The soak probe: HANABI_SOAK=<frames> runs the real loop for that long
    // and reports whether frame time, RSS or the entity count is trending up.
    // Nothing else in this project can see a leak -- the suite renders 45
    // frames and the perf gate measures a process under a second old, and a
    // leak is a young process looking fine. See util/soak.h.
    if (const int soakFrames = hanabi::soak::frames(); soakFrames > 0) {
        std::vector<hanabi::soak::Sample> samples;
        const int every = hanabi::soak::bucket();
        hanabi::stress::Driver driver{hanabi::stress::scenario()};
        log_info("[soak] scenario={} frames={} settle={}",
                 hanabi::stress::name(driver.mode), soakFrames,
                 hanabi::stress::settle_frames());

        const hanabi::breaker::Conditions breakOn =
            hanabi::breaker::from_env();
        if (breakOn.any())
            log_info("[break] armed from HANABI_STRESS_UNTIL");

        // One monotonic clock for the scenario, running across the settle
        // pass and on into the measured window without a discontinuity.
        //
        // The settle used to render without DRIVING, which made it a settle
        // for the launch burst and for nothing else: every scenario's own
        // warm-up -- the first tab `threads` opens, the first query `search`
        // types, the whole first sweep of the list `scrollall` expands and
        // scrolls -- landed inside the measured window. On the scroll arm that
        // is a title memo filling with 1800 entries while the first buckets
        // are being sampled, which reads as live blocks trending up and is
        // just a cache arriving. Measured: the block trend across nine clean
        // runs spanned -148 to +847 per 1000 frames with an undriven settle.
        int driveFrame = 0;
        const auto drive = [&]() {
            if (appForWait != nullptr) driver.act(driveFrame, *appForWait);
            if (const float step = driver.scroll_step(driveFrame);
                step != 0.0f) {
                if (!hanabi::soak::scroll_named(driver.scroll_target_name(),
                                                step))
                    hanabi::prof::tick("stress.scroll_target_missing");
            }
            ++driveFrame;
        };

        // Settle first, unmeasured. A first pass on a fresh launch is the
        // launch burst, not the steady state, and averaging it in hides the
        // thing being looked for (the reference app's PERFORMANCE.md, learned the same
        // way).
        //
        // The settle also produces the CPU BASELINE that `cpu:<ratio>` is a
        // ratio of. It has to come from here and not from the measured run:
        // a baseline taken while the scenario is driving would rise with
        // whatever the scenario costs, and the condition would never trip.
        std::vector<double> settleCpuMs;
        hanabi::soak::FrameTail frameTail;
        settleCpuMs.reserve(
            static_cast<size_t>(hanabi::stress::settle_frames()));
        for (int i = 0; i < hanabi::stress::settle_frames(); ++i) {
            drive();
            const double c0 = hanabi::soak::cpu_nanos();
            {
                const hanabi::AutoreleaseFrame framePool;
                hanabi::gfx::begin_frame();
                graphics::clear_background(theme::window_bg());
                sm.run(1.0f / 60.0f);
                graphics::end_frame();
            }
            settleCpuMs.push_back(
                static_cast<double>(hanabi::prof::cpu_nanos() - c0) / 1.0e6);
        }
        const double cpuBaselineMs =
            hanabi::breaker::median_of(std::move(settleCpuMs));
        if (breakOn.any())
            log_info("[break] settled CPU baseline {:.3f} ms/frame (median of "
                     "{} settle frames)",
                     cpuBaselineMs, hanabi::stress::settle_frames());
        // Site attribution starts with the measured window, for the same
        // reason the buckets do. See prof::reset_sites.
        hanabi::prof::reset_sites();
        // The library's measure counters are lifetime totals. Snapshot
        // them here or the text gate divides settle plus measured frames
        // by the measured count alone.
        unsigned long long textHits0 = 0, textMisses0 = 0;
        if (auto* tmc = EntityHelper::get_singleton_cmp<
                afterhours::ui::TextMeasureCache>()) {
            textHits0 = tmc->hits();
            textMisses0 = tmc->misses();
        }

        hanabi::breaker::Verdict broke;
        hanabi::breaker::Streak breakStreak;
        int framesRun = 0;

        auto bucketStart = std::chrono::steady_clock::now();
        // The CPU clock is sampled UNCONDITIONALLY, not behind prof::enabled().
        // The soak's frame-time gate is on thread CPU rather than wall clock
        // (soak.h::verdict says why), so the reading it gates on cannot be
        // behind a diagnostic flag. Two clock_gettime calls a frame.
        double bucketCpu0 = hanabi::soak::cpu_nanos();
        for (int i = 1; i <= soakFrames; ++i) {
            if (appForWait != nullptr) driver.act(i - 1, *appForWait);
            if (const float step = driver.scroll_step(i - 1); step != 0.0f) {
                if (!hanabi::soak::scroll_named(driver.scroll_target_name(),
                                                step))
                    hanabi::prof::tick("stress.scroll_target_missing");
            }
            const hanabi::prof::Snapshot zonesBefore = hanabi::prof::snapshot();
            const unsigned long long cpu0 = hanabi::prof::cpu_nanos();
            {
                const hanabi::AutoreleaseFrame framePool;
                hanabi::gfx::begin_frame();
                graphics::clear_background(theme::window_bg());
                sm.run(1.0f / 60.0f);
                graphics::end_frame();
            }
            const unsigned long long frameCpu = hanabi::prof::cpu_nanos() - cpu0;
            if (hanabi::prof::enabled()) {
                hanabi::prof::frame_cpu(frameCpu);
                const double ms = static_cast<double>(frameCpu) / 1.0e6;
                if (ms > hanabi::soak::slow_frame_ms() && i > hanabi::stress::settle_frames()) {
                    std::printf("[soak] slow frame %d %.2f ms: %s\n", i, ms,
                                hanabi::prof::zones_line(hanabi::prof::since(zonesBefore, 8)).c_str());
                    std::fflush(stdout);
                }
            }
            hanabi::prof::frame();
            frameTail.add(static_cast<double>(frameCpu) / 1.0e6);
            framesRun = i;

            // The failure conditions, checked EVERY FRAME rather than every
            // bucket, and sampling only what is armed. "It broke at 118 tabs"
            // needs the frame the 118th tab landed on; a bucket of 250 frames
            // would report it as somewhere in a range of twelve.
            if (breakOn.any()) {
                hanabi::breaker::State st;
                st.frame = i;
                st.cpuMs = static_cast<double>(frameCpu) / 1.0e6;
                st.cpuBaselineMs = cpuBaselineMs;
                if (breakOn.rssKb > 0) st.rssKb = hanabi::soak::rss_kb();
                if (breakOn.blocks > 0 || breakOn.heapKb > 0) {
                    // The only expensive sample here -- it walks every malloc
                    // zone -- so it is taken only when something is armed on
                    // it.
                    const hanabi::soak::HeapStat h = hanabi::soak::heap_in_use();
                    st.blocks = static_cast<long>(h.count);
                    st.heapKb = static_cast<long>(h.bytes / 1024);
                }
                if (breakOn.entities > 0)
                    st.entities =
                        static_cast<long>(EntityHelper::get_entities().size());
                if (breakOn.tabs > 0)
                    st.tabs = hanabi::stress::Driver::live_tab_count();
                broke = hanabi::breaker::test(breakOn, st, breakStreak);
                if (broke.broke) {
                    // Close the bucket at the break so the trajectory table
                    // includes the frame it broke on rather than stopping at
                    // the last round number before it.
                    const auto now = std::chrono::steady_clock::now();
                    const double cpuNow = hanabi::soak::cpu_nanos();
                    const int span = i - (i / every) * every;
                    if (span > 0)
                        hanabi::soak::report(
                            samples, i,
                            std::chrono::duration<double, std::milli>(
                                now - bucketStart).count() / span,
                            (cpuNow - bucketCpu0) / 1e6 / span,
                            hanabi::soak::rss_kb(),
                            EntityHelper::get_entities().size());
                    break;
                }
            }
            if (i % every == 0) {
                auto now = std::chrono::steady_clock::now();
                const double cpuNow = hanabi::soak::cpu_nanos();
                const double ms =
                    std::chrono::duration<double, std::milli>(now - bucketStart)
                        .count() / static_cast<double>(every);
                const double cpuMs = (cpuNow - bucketCpu0) / 1e6 /
                                     static_cast<double>(every);
                bucketStart = now;
                bucketCpu0 = cpuNow;
                hanabi::soak::report(samples, i, ms, cpuMs,
                                     hanabi::soak::rss_kb(),
                                     EntityHelper::get_entities().size());
            }
        }
        frameTail.print("tail");
        hanabi::soak::census();
        // What the scenario actually did, before the verdict rather than
        // after it: a reader who sees "kept_tabs=0" should not have to get
        // past a PASS to find out the run drove nothing.
        std::printf("[soak] scenario %s did: %s\n",
                    hanabi::stress::name(driver.mode),
                    driver.work_done().c_str());
        if (hanabi::switch_probe::enabled())
            hanabi::switch_probe::print_summary(hanabi::switch_probe::probe().summary());
        {
            const auto fp = api::mock_hooks::seed_footprint();
            if (fp.sessions > 0)
                std::printf("[mock] seed scale=%d sessions=%zu messages=%zu text_kb=%zu rss_delta_kb=%ld "
                            "build_ms=%.1f\n",
                            fp.scale, fp.sessions, fp.messages, fp.text_bytes / 1024,
                            fp.rss_delta_kb, fp.build_ms);
        }
        const std::string idle = driver.did_nothing_reason();
        if (!idle.empty())
            std::printf("[soak] SCENARIO DROVE NOTHING: %s. Whatever this run "
                        "measured,\n[soak] it was not %s -- do not read it as "
                        "a clean %s run.\n",
                        idle.c_str(), hanabi::stress::name(driver.mode),
                        hanabi::stress::name(driver.mode));
        std::fflush(stdout);
        // Fill in whatever the per-frame check did not sample, ONCE, so the
        // final state line is complete. A report that prints "RSS 0 KB"
        // because RSS happened not to be armed reads as a broken instrument.
        if (breakOn.any()) {
            broke.at.frame = broke.broke ? broke.at.frame : framesRun;
            if (broke.at.rssKb == 0) broke.at.rssKb = hanabi::soak::rss_kb();
            if (broke.at.blocks == 0 || broke.at.heapKb == 0) {
                const hanabi::soak::HeapStat h = hanabi::soak::heap_in_use();
                if (broke.at.blocks == 0)
                    broke.at.blocks = static_cast<long>(h.count);
                if (broke.at.heapKb == 0)
                    broke.at.heapKb = static_cast<long>(h.bytes / 1024);
            }
            if (broke.at.entities == 0)
                broke.at.entities =
                    static_cast<long>(EntityHelper::get_entities().size());
            if (broke.at.tabs == 0)
                broke.at.tabs = hanabi::stress::Driver::live_tab_count();
            if (broke.at.cpuBaselineMs == 0.0)
                broke.at.cpuBaselineMs = cpuBaselineMs;
        }
        hanabi::breaker::report(breakOn, broke, framesRun, soakFrames,
                                hanabi::stress::name(driver.mode),
                                driver.work_done().c_str());
        hanabi::soak::VerdictTrends trends;
        int bad = hanabi::soak::verdict(samples, trends);
        // The second reading perf/scroll added: a min-of-half RATIO rather
        // than a slope, and the two answer different questions. A slope
        // catches a leak; a ratio between the halves catches a cost that
        // arrived and stayed. Kept alongside, not instead of -- see soak.h.
        bad |= hanabi::soak::trend_verdict(samples);
        {
            hanabi::soak::ReportInput ri;
            ri.scenario = hanabi::stress::name(driver.mode);
            ri.frames = framesRun > 0 ? framesRun : soakFrames;
            ri.bucket = every;
            const std::string work = driver.work_done();
            ri.work = work.c_str();
            ri.entities = EntityHelper::get_entities().size();
            ri.tabs = hanabi::stress::Driver::live_tab_count();
            ri.verdict = !trends.ready ? "INCONCLUSIVE"
                                       : (bad == 0 ? "PASS" : "FAIL");
            hanabi::soak::write_report(ri, trends.rss, trends.heap,
                                       trends.blocks, trends.cpu,
                                       trends.entities, trends.gpu,
                                       hanabi::soak::budget(),
                                       trends.fitPoints);
        }
        if (hanabi::prof::enabled()) {
            if (auto* tmc = EntityHelper::get_singleton_cmp<
                    afterhours::ui::TextMeasureCache>()) {
                const unsigned long long hits = tmc->hits() - textHits0;
                const unsigned long long misses = tmc->misses() - textMisses0;
                std::printf("[prof] TextMeasureCache: %llu hits / %llu misses "
                            "= %.1f%% hit, %zu entries\n", hits, misses,
                            hits + misses ? 100.0 * hits / (hits + misses) : 100.0,
                            tmc->size());
            }
        }
        hanabi::prof::dump();
        graphics::close_window();
        return bad;
    }

    // Render several frames so async data loads and layout settles.
    constexpr int kFrames = 45;
    hmark("pre-capture pumps done");
    for (int i = 0; i < kFrames; ++i) {
        apply_loading_demo(appForWait);
        {
            const hanabi::launch_curve::Frame curveFrame{"capture"};
            const hanabi::AutoreleaseFrame framePool;
            hanabi::gfx::begin_frame();
            graphics::clear_background(theme::window_bg());
            sm.run(1.0f / 60.0f);
            graphics::end_frame();
        }
        // Test-only instrumentation: log time-to-first-frame once, so the perf
        // harness (scripts/measure_launch.sh) can gate cold launch against the
        // FirstFrame metric in addition to the internal "Startup" init log.
        if (i == 0) {
            auto firstFrame = std::chrono::high_resolution_clock::now();
            auto firstFrameMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    firstFrame - app_state::startTime)
                    .count();
            log_info("FirstFrame: {} ms", firstFrameMs);
            if (const auto fp = api::mock_hooks::seed_footprint(); fp.sessions > 0)
                log_info("FirstFrame mock seed: {:.1f} ms ({} sessions, {} messages)", fp.build_ms,
                         fp.sessions, fp.messages);
            fflush(stdout);
        }
    }

    {
        auto q = EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::AppComponent>()
                     .gen();
        if (!q.empty()) {
            auto& app = q[0].get().get<ecs::AppComponent>();
            // The settle frames are exactly when the loader replaces the open
            // session, so anything injected before them is gone by now. Put it
            // back and give it frames to lay out.
            apply_stream_demo(&app);
            if (stream_demo_wanted()) {
                for (int p = 0; p < 6; ++p) {
                    const hanabi::AutoreleaseFrame framePool;
                    hanabi::gfx::begin_frame();
                    graphics::clear_background(theme::window_bg());
                    sm.run(1.0f / 60.0f);
                    graphics::end_frame();
                }
            }
            log_info("Headless capture: {} sessions, listState={}",
                     app.catalog_size(), (int)app.listState);
        }
    }

    run_idle_timing(sm);

    // Perf affordance: HANABI_FRAME_TIMING=<N> runs N extra frames after warmup
    // and reports the per-frame sm.run() cost (min / median / mean / max) so we
    // can measure the transcript rebuild cost that drives choppy scroll. This
    // is the headline number for the perf work. No capture side effects.
    if (const char* ft = std::getenv("HANABI_FRAME_TIMING"); ft && *ft) {
        int iters = std::atoi(ft);
        if (iters < 10) iters = 60;
        // HANABI_FRAME_SPLIT=1 attributes each frame's cost to the update
        // (tick: our systems re-emit the UI tree) vs render (autolayout + draw)
        // halves, so the T7 idle-frame work has a target. Diagnostic-only.
        const bool split = [] {
            const char* v = std::getenv("HANABI_FRAME_SPLIT");
            return v && *v && std::string(v) != "0";
        }();
        std::vector<double> ms, msU, msR;
        ms.reserve(iters);
        msU.reserve(iters);
        msR.reserve(iters);
        for (int i = 0; i < iters; ++i) {
            // The pool is pushed BEFORE the clock starts and drains after it
            // stops, so it costs the measurement nothing — and without it this
            // diagnostic loop leaks a render pass per frame, which is exactly
            // the defect the numbers it prints are used to hunt.
            const hanabi::AutoreleaseFrame framePool;
            hanabi::gfx::begin_frame();
            graphics::clear_background(theme::window_bg());
            auto a = std::chrono::high_resolution_clock::now();
            if (split) {
                auto& ents = afterhours::EntityHelper::get_entities_for_mod();
                auto u0 = std::chrono::high_resolution_clock::now();
                sm.fixed_tick_all(ents, 1.0f / 60.0f);
                sm.tick_all(ents, 1.0f / 60.0f);
                afterhours::EntityHelper::cleanup();
                auto u1 = std::chrono::high_resolution_clock::now();
                sm.render_all(1.0f / 60.0f);
                auto u2 = std::chrono::high_resolution_clock::now();
                msU.push_back(
                    std::chrono::duration<double, std::milli>(u1 - u0).count());
                msR.push_back(
                    std::chrono::duration<double, std::milli>(u2 - u1).count());
            } else {
                sm.run(1.0f / 60.0f);
            }
            auto b = std::chrono::high_resolution_clock::now();
            hanabi::draw_budget::record(sgl_num_vertices(), sgl_num_commands(),
                                        sgl_error().any);
            graphics::end_frame();
            ms.push_back(
                std::chrono::duration<double, std::milli>(b - a).count());
        }
        std::sort(ms.begin(), ms.end());
        double sum = 0;
        for (double v : ms) sum += v;
        double mean = sum / ms.size();
        double median = ms[ms.size() / 2];
        // Widget count is the number that explains the rest: the tree is torn
        // down and rebuilt every frame, and full-tree layout is re-solved every
        // frame, so per-frame cost tracks it almost linearly.
        size_t widgets = 0;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities())
            if (e && e->has<afterhours::ui::UIComponent>()) ++widgets;
        // `widgets` is the count of SURVIVORS -- what is in the collection
        // after the frame -- and `built` is what this frame actually made
        // (src/ui/widget_epoch.h). They are the same number on a screen the
        // app has sat on. Where they differ, the difference is what the frame
        // is walking for nothing.
        log_info(
            "FrameTiming: frames={} widgets={} min={:.2f}ms median={:.2f}ms "
            "mean={:.2f}ms max={:.2f}ms built={} vertices={} commands={} "
            "overflow={}",
            ms.size(), widgets, ms.front(), median, mean, ms.back(),
            hanabi::widget_epoch::built_this_epoch(),
            hanabi::draw_budget::counts().max_vertices,
            hanabi::draw_budget::counts().max_commands,
            hanabi::draw_budget::counts().overflow_frames);
        // What the last digest frame BUILT against what MATCHED. Zero on a
        // screen that is not a digest view. scripts/digest_gate.sh reads this
        // rather than the widget total, because the widget total is the whole
        // window -- sidebar, tab strip, composer -- and this is the property.
        {
            const auto& cards = hanabi::test_hooks::card_audit_counts();
            log_info("DigestCards: built={} matched={} first={}", cards.built,
                     cards.matched, cards.first);
            const auto& rows = hanabi::test_hooks::row_audit_counts();
            log_info("SidebarRows: built={} matched={} first={}", rows.built,
                     rows.matched, rows.first);
        }
        if (split && !msU.empty()) {
            std::sort(msU.begin(), msU.end());
            std::sort(msR.begin(), msR.end());
            log_info(
                "FrameSplit: update(tick) median={:.2f}ms  "
                "render(layout+draw) median={:.2f}ms",
                msU[msU.size() / 2], msR[msR.size() / 2]);
        }
        fflush(stdout);
    }

    hanabi::launch_curve::report();
    hanabi::bounds_audit::report();

    bool ok = graphics::capture_frame(path);
    graphics::shutdown();
    if (!ok) {
        fprintf(stderr, "capture_frame failed\n");
        return 1;
    }
    printf("wrote %s\n", path.c_str());
    return 0;
}

#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
extern "C" int metal_capture_render_texture_to_memory(
    std::uint32_t color_img_id, int width, int height, std::uint8_t** out_data,
    int* out_size);

static std::optional<hanabi::latency::Frame> capture_latency_frame(
    std::uint64_t& probe_us) {
    auto& target = afterhours::graphics::get_render_texture();
    std::uint8_t* rgba = nullptr;
    int bytes = 0;
    const std::uint64_t started = hanabi::latency::now_us();
    const int ok = metal_capture_render_texture_to_memory(
        target.color_img_id, target.width, target.height, &rgba, &bytes);
    probe_us = hanabi::latency::now_us() - started;
    if (!ok || rgba == nullptr || bytes < 0) {
        std::free(rgba);
        return std::nullopt;
    }
    auto frame = hanabi::latency::Frame::from_rgba(
        target.width, target.height, rgba, static_cast<std::size_t>(bytes));
    std::free(rgba);
    if (!frame.valid()) return std::nullopt;
    return frame;
}

static void observe_latency_frame() {
    std::optional<hanabi::latency::Frame> frame;
    std::uint64_t probe_us = 0;
    if (hanabi::latency::frame_wanted()) {
        std::uint64_t ink_us = 0;
        hanabi::latency::frame_captured(capture_latency_frame(ink_us));
    }
    if (hanabi::latency::needs_probe()) frame = capture_latency_frame(probe_us);
    const std::uint64_t confirmed_at_us = hanabi::latency::now_us();
    hanabi::latency::presented(
        std::move(frame), confirmed_at_us, probe_us,
        [](const hanabi::latency::Watch& watch) {
            return hanabi::e2e_unit::latency_outcome_reached(watch);
        });
}

// Drive the real UI from a script: a headless render loop with synthetic mouse
// and keyboard, so an interaction — hover this, click that, assert the text
// that appeared — can be checked in CI. Only compiled into the dedicated e2e
// binary; the shipping build has no trace of it.
//
// `path` is one .e2e script or a directory of them. Returns a process exit
// code: 0 if every script passed.
static int run_e2e(const std::string& path, int w, int h) {
    using namespace afterhours;
    namespace t = afterhours::testing;

    hanabi::latency::reset();
    hanabi::e2e_unit::clear_delayed_latency_inputs();
    // A windowed UI thread runs at user-interactive QoS; a headless CLI
    // process doesn't, and the scheduler parks it on an efficiency core
    // for stretches at a time. The click sweep learned this first, but it
    // isn't a sweep-only fact: every scripted run is a UI thread doing
    // frame work, and under a parallel runner the default QoS is what
    // decides whether twelve scripts get twelve performance cores or
    // share the efficiency cluster.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    // HANABI_E2E_TIMING=1: where one script's wall actually goes. The suite
    // starts this process once per script, so "the tests are slow" is mostly
    // a question about these phases, and guessing at them isn't measurement.
    const bool timing = std::getenv("HANABI_E2E_TIMING") != nullptr;
    const auto t_start = std::chrono::steady_clock::now();
    const auto ms_since = [](auto a, auto b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };
    auto t_gfx = t_start, t_preload = t_start, t_state = t_start;
    auto t_settle = t_start;
    double ms_begin = 0, ms_systems = 0, ms_end = 0;

    // Same reason as the capture path: a scripted click on a tracker id must
    // stay inside this process.
    hanabi::links::headless() = true;
    hanabi::ui_clock::headless_run() = true;

    graphics::Config gcfg{};
    gcfg.display = graphics::DisplayMode::Headless;
    gcfg.width = w;
    gcfg.height = h;
    gcfg.target_fps = 60;
    if (!graphics::init(gcfg)) {
        fprintf(stderr, "e2e: headless init failed (no GPU?)\n");
        return 2;
    }

    t_gfx = std::chrono::steady_clock::now();
    Preload::get().init(product_branding::kAppName).make_singleton();
    t_preload = std::chrono::steady_clock::now();
    setup_app_state();
    t_state = std::chrono::steady_clock::now();

    SystemManager sm;
    app_state::systemManager = &sm;
    // Command handlers first: they inject the synthetic input for this frame,
    // and the input + UI systems registered by build_systems have to read it
    // in the SAME frame or a click lands one frame late and the script races
    // its own assertions.
    // Hanabi's `resize` handler goes in FIRST, ahead of the builtin it
    // replaces: SystemManager::run walks update_systems_ in registration
    // order, and the builtin returns early once ours has consumed the
    // command. src/util/gfx_resize.h says why the builtin cannot be used.
    hanabi::e2e_unit::register_script_handlers(sm, /*windowed=*/false);
    build_systems(sm);

    t::platform_input::set_test_mode(true);
    int g_settle_frames = 0;
    int g_content_ready_frame = 0;

    t::E2ERunner runner;
    // A soak is thousands of rendered frames on purpose, and the runner's
    // stock ten simulated seconds would stop it a few hundred tabs in. The
    // gate that asks for that much work names its own budget; ordinary
    // scripts keep the tight one, because a hang there should fail fast.
    const double scriptBudget = [] {
        const char* budget = std::getenv("HANABI_E2E_TIMEOUT_SECONDS");
        return budget != nullptr && *budget != '\0' ? std::atof(budget) : 0.0;
    }();
    if (scriptBudget > 0.0)
        runner.set_timeout(static_cast<float>(scriptBudget));
    if (std::filesystem::is_directory(path))
        runner.load_scripts_from_directory(path);
    else
        runner.load_script(path);
    if (!runner.has_commands()) {
        fprintf(stderr, "e2e: no commands in %s\n", path.c_str());
        graphics::shutdown();
        return 2;
    }
    runner.set_screenshot_callback(
        [](const std::string& p) { graphics::capture_frame(p); });

    // Ask for any thread the script wants open BEFORE settling, so the settle
    // frames below are also the frames that service the request.
    {
        auto q = EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::AppComponent>()
                     .gen();
        if (!q.empty())
            request_test_opens(&q[0].get().get<ecs::AppComponent>());
    }

    // A wait frame doesn't need a GPU pass. Most frames in this suite are
    // waits -- the explicit wait_frames a script writes, plus the implicit
    // ones the runner puts after every command, plus the settle below --
    // and on those frames no command is pending, so nothing reads the
    // pixels or the text registry a render would fill. The update still
    // runs in full, because that's where the loader lands, animations
    // advance and layout happens; only the Metal pass waits. It has to,
    // because the GPU is the one resource a parallel runner can't split:
    // measured, twelve scripts at once spent most of their script time
    // queued in begin_frame (docs/perf/TEST_SPEED.md).
    //
    // The render isn't dropped, it's deferred into the next rendered
    // frame, which draws with the whole elapsed time so scroll easing
    // and the other render-side clocks see the time that actually
    // passed. It can't render as a separate catch-up pass before that
    // frame's update: a render clears transient click state, so a click
    // released during a wait would vanish before the button that owns
    // it got an update to read it in. Any
    // frame with a command pending renders normally, which covers every
    // assertion, click and running command; so do frames where a latency
    // watch is probing pixels, because counting frames to ink needs ink
    // every frame. The click sweep renders everything, since the frame
    // cost is what it measures. HANABI_E2E_RENDER_EVERY_FRAME=1 restores
    // the old behaviour for bisecting a harness suspicion.
    const bool defer_render = !hanabi::click_sweep::enabled() &&
                              std::getenv("HANABI_E2E_RENDER_EVERY_FRAME") == nullptr;
    float unrendered_dt = 0.0f;
    int rendered_frames = 0;
    const auto tick_systems = [&](float dt) {
        // SystemManager::run without its render half. The pieces are
        // public for exactly this kind of custom loop, and the library's
        // own text registry notes that an app may tick many times per
        // rendered frame.
        afterhours::mouse_edges::begin_run();
        auto& entities = EntityHelper::get_entities_for_mod();
        sm.fixed_tick_all(entities, dt);
        sm.tick_all(entities, dt);
        EntityHelper::cleanup();
    };
    const auto render_now = [&](float dt) {
        const hanabi::AutoreleaseFrame framePool;
        hanabi::gfx::begin_frame();
        graphics::clear_background(theme::window_bg());
        sm.render_all(dt);
        graphics::end_frame();
        ++rendered_frames;
    };

    // Settle: the session list loads asynchronously, and a script that clicks a
    // sidebar row before the rows exist clicks empty space. A thread requested
    // above also has its transcript fetched on a worker, so this waits for the
    // pane to actually have content rather than counting frames and hoping —
    // 45 was enough for the list and not for a 120-message transcript.
    {
        auto q = EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::AppComponent>()
                     .gen();
        ecs::AppComponent* app = q.empty()
                                     ? nullptr
                                     : &q[0].get().get<ecs::AppComponent>();
        // A thread is expected whenever one was ASKED for (HANABI_OPEN) or
        // RESTORED from the settings a script declares. Waiting only on the
        // former is what "counts frames and hopes" looks like: the mock is
        // fast enough that a restored tab is populated well inside 45 frames
        // today, so no test was actually racing — but that is the backend's
        // speed, not a property of the harness, and a slower fixture would
        // turn every restored-tab script into a pass earned by nothing.
        int contentReady = 0;
        const bool wantsThread =
            std::getenv("HANABI_OPEN") != nullptr ||
            !Settings::get().get_active_tab().empty();
        // The frame the content ARRIVED on, and the frame the loop stopped
        // on. They are different numbers and the difference is how many
        // frames the pane got to settle with content in it -- which is what
        // varies run to run and is the whole of tests/ui's timing risk. See
        // docs/perf/GATES.md.
        int settleFrames = 0;
        for (int i = 0; i < 300; ++i) {
            const hanabi::AutoreleaseFrame framePool;
            if (defer_render) {
                tick_systems(1.0f / 60.0f);
                afterhours::mouse_edges::close_frame();
                unrendered_dt += 1.0f / 60.0f;
            } else {
                hanabi::gfx::begin_frame();
                graphics::clear_background(theme::window_bg());
                sm.run(1.0f / 60.0f);
                graphics::end_frame();
                ++rendered_frames;
            }
            if (hanabi::click_sweep::enabled()) post_frame_work();
            settleFrames = i + 1;
            if (app != nullptr && contentReady == 0 &&
                app->listState != ecs::LoadState::Loading &&
                (!wantsThread ||
                 (app->pane().openSession && !app->pane().openSession->messages.empty())))
                contentReady = i + 1;
            if (i < 45) continue;
            if (app == nullptr) break;
            if (app->listState == ecs::LoadState::Loading) continue;
            if (wantsThread &&
                (!app->pane().openSession || app->pane().openSession->messages.empty()))
                continue;
            break;
        }
        g_settle_frames = settleFrames;
        g_content_ready_frame = contentReady;
        // Say so rather than proceeding into a script that will fail three
        // assertions in and blame the feature.
        if (app != nullptr && wantsThread &&
            (!app->pane().openSession || app->pane().openSession->messages.empty()))
            fprintf(stderr,
                    "e2e: WARNING settle finished with no transcript loaded; "
                    "assertions about message content will not mean what they "
                    "look like\n");
    }

    t_settle = std::chrono::steady_clock::now();
    // What the settle loop actually achieved, so a script can be audited for
    // whether it earned its pass or merely outran the loader. Diagnostic only.
    if (std::getenv("HANABI_DBG_SETTLE")) {
        auto q = EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::AppComponent>()
                     .gen();
        if (!q.empty()) {
            const auto& a = q[0].get().get<ecs::AppComponent>();
            fprintf(stderr,
                    "[SETTLE] frames=%d content_ready_at=%d settled_with_content=%d "
                    "sessions=%zu listState=%d open=%s msgs=%zu\n",
                    g_settle_frames, g_content_ready_frame,
                    g_settle_frames - g_content_ready_frame,
                    a.catalog_size(), static_cast<int>(a.listState),
                    a.pane().openSession ? a.pane().openSession->summary.id.c_str() : "-",
                    a.pane().openSession ? a.pane().openSession->messages.size() : 0u);
        }
    }

    if (unrendered_dt > 0.0f) {
        render_now(unrendered_dt);
        unrendered_dt = 0.0f;
    }
    // Same state knobs the capture path honours, so a script can start from any
    // state a screenshot can — including the overlays whose only real binding
    // is a Cmd chord the injector cannot produce (gap #49).
    {
        auto q = EntityQuery({.force_merge = true})
                     .whereHasComponent<ecs::AppComponent>()
                     .gen();
        if (!q.empty()) {
            apply_shell_demo(&q[0].get().get<ecs::AppComponent>());
            apply_test_knobs(&q[0].get().get<ecs::AppComponent>());
        }
    }
    // A windowed UI thread runs at user-interactive QoS; a headless CLI
    // process does not, and the scheduler parks it on an efficiency core
    // for stretches at a time. Measured, the same idle frame read 10 ms
    // and then 30 ms with identical allocation counts. The sweep asks for
    // the QoS the real app has, so its ceilings are about the work.
    if (hanabi::click_sweep::enabled())
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

    // reset_frame is the host's job — the library never calls it, and without
    // it a synthetic press stays pressed forever and every later click is
    // swallowed. It has to run before the frame's commands are dispatched.
    constexpr float kDt = 1.0f / 60.0f;
    // Two minutes ordinarily. A named budget raises this ceiling with the
    // runner's, or the runner would allow a soak the loop then cut off and
    // reported as a pass with its last commands never run.
    const int kMaxFrames =
        scriptBudget > 0.0 ? static_cast<int>(scriptBudget * 60.0) : 60 * 120;
    int frames = 0;
    int pending_streak = 0;
    while (!runner.is_finished() && frames++ < kMaxFrames) {
        hanabi::click_sweep::step_begin();
        t::test_input::reset_frame();
        // The loader owns openSession and replaces it whenever a fetch lands,
        // which takes any injected demo state with it. A demo state has to be
        // re-asserted, not set once — this is a no-op unless its knob is set.
        if (stream_demo_wanted()) {
            auto q = EntityQuery({.force_merge = true})
                         .whereHasComponent<ecs::AppComponent>()
                         .gen();
            if (!q.empty())
                apply_stream_demo(&q[0].get().get<ecs::AppComponent>());
        }
        if (hanabi::e2e_unit::within_failed()) {
            hanabi::e2e_unit::clear_within_failed();
            runner.skip_current_script();
        } else if (!hanabi::e2e_unit::within_barrier_holds()) {
            runner.tick(kDt);
        }
        hanabi::e2e_unit::stamp_queued_latency_event();
        const bool must_render =
            !defer_render || runner.pending_command_count() > 0 ||
            runner.needs_render() || hanabi::latency::frame_wanted() ||
            hanabi::latency::needs_probe();
        const hanabi::AutoreleaseFrame framePool;
        const auto tf0 = timing ? std::chrono::steady_clock::now() : t_start;
        if (must_render) {
            hanabi::gfx::begin_frame();
            graphics::clear_background(theme::window_bg());
        }
        const auto tf1 = timing ? std::chrono::steady_clock::now() : t_start;
        if (must_render) {
            tick_systems(kDt);
            sm.render_all(kDt + unrendered_dt);
            unrendered_dt = 0.0f;
            ++rendered_frames;
        } else {
            tick_systems(kDt);
            unrendered_dt += kDt;
        }
        hanabi::click_sweep::systems_end();
        const auto tf2 = timing ? std::chrono::steady_clock::now() : t_start;
        if (must_render)
            graphics::end_frame();
        else
            afterhours::mouse_edges::close_frame();
        if (timing) {
            ms_begin += ms_since(tf0, tf1);
            ms_systems += ms_since(tf1, tf2);
            ms_end += ms_since(tf2, std::chrono::steady_clock::now());
        }
        hanabi::click_sweep::frame_end();
        if (hanabi::click_sweep::enabled()) {
            hanabi::native_menu::pump_after_frame();
            hanabi::native_snooze_prompt::pump_after_frame();
            hanabi::click_sweep::plant_if_asked();
            post_frame_work();
        }
        hanabi::click_sweep::step_end();
        observe_latency_frame();
        // A command still pending after a few frames is usually waiting
        // on a worker thread -- a transcript fetch, a search index, an
        // artifact -- and its 30-frame budget was written when a frame
        // cost several milliseconds of wall clock. Deferred renders made
        // frames much cheaper, so the budget quietly became a much
        // shorter deadline for the worker than the one the scripts were
        // authored against. Yielding briefly while a check retries gives
        // the worker back its wall clock without slowing frames that
        // aren't waiting on anything. Running commands (the tab fuzz)
        // own their pacing and don't get this.
        if (runner.pending_command_count() > 0 && !runner.running_command()) {
            if (++pending_streak > 3)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } else {
            pending_streak = 0;
        }
    }

    if (unrendered_dt > 0.0f) render_now(unrendered_dt);
    const bool ranOut = !runner.is_finished();
    if (ranOut) fprintf(stderr, "e2e: hit the %d-frame ceiling\n", kMaxFrames);

    // No drain loop, and no reading the handlers' counter behind the runner's
    // back. Both were working around afterhours bugs that are now fixed: the
    // runner used to declare itself finished in the same tick it dispatched the
    // LAST command (so a trailing assertion was never observed), and in
    // single-script mode it never folded the command error count into
    // has_failed() (so a failing script still exited 0). Upstream 92666b7 fixed
    // both, with the same shape hanabi had worked around here. The 40 extra
    // frames per script were pure suite latency once that landed.
    runner.print_results();
    // The scripted path can DRIVE things the soak loop cannot reach -- a
    // resize drag, a keystroke, a menu -- and until this line the profiler's
    // counters were only ever dumped from the soak loop, so none of that was
    // measurable. HANABI_PROF is a hard no-op when unset, same as everywhere
    // else.
    hanabi::prof::dump();
    const bool failed = runner.has_failed() || ranOut;
    const auto t_script = std::chrono::steady_clock::now();
    persist_app_state();
    api::disk_cache::flush_transcript_writes(std::chrono::milliseconds(3000));
    api::disk_cache::flush_session_writes(std::chrono::milliseconds(3000));
    graphics::shutdown();
    if (timing)
        fprintf(stderr,
                "[e2e-timing] gfx=%.1fms preload=%.1fms state=%.1fms "
                "systems+settle=%.1fms script=%.1fms exit=%.1fms frames=%d "
                "begin=%.1fms systems=%.1fms end=%.1fms rendered=%d\n",
                ms_since(t_start, t_gfx), ms_since(t_gfx, t_preload),
                ms_since(t_preload, t_state), ms_since(t_state, t_settle),
                ms_since(t_settle, t_script),
                ms_since(t_script, std::chrono::steady_clock::now()), frames,
                ms_begin, ms_systems, ms_end, rendered_frames);
    std::fflush(nullptr);
    // The shipping quit's exit, for the shipping quit's reason
    // (app_cleanup above). Returning from main runs static destructors
    // while detached loader and prefetch threads may still be holding
    // mutexes those destructors destroy, which turned a passing script
    // into "mutex lock failed: Invalid argument" under a parallel
    // runner, where a worker is likelier to still be in flight. It also
    // blocks on every std::async future in AppComponent. Everything
    // durable was persisted and flushed above.
    std::_Exit(failed ? 1 : 0);
}
#endif  // AFTER_HOURS_ENABLE_E2E_TESTING

int main(int argc, char* argv[]) {
    // Before anything can open a socket: a peer that closes mid-write
    // must hand the caller EPIPE, not end the process (util/no_sigpipe.h).
    hanabi::net::ignore_sigpipe();
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
    // The drag source a windowed script drags files from, in its own process
    // (resize_drive.h). Before anything else: it reads no settings and opens
    // no store, and the launch policy below is about this app, not it.
    if (argc > 1 && std::string(argv[1]) == "--hanabi-drag-source")
        return hanabi_native_drag_source_main(argc, argv);
#endif
    // The bundled command line, before anything reads a config or sizes a
    // window: `doctor --dry-run` has to be able to promise it changed
    // nothing, and the app's own startup creates folders.
    {
        std::vector<std::string> args;
        for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
        const std::string defaults =
            !args.empty() && args[0] == "doctor"
                ? Settings().serialize_settings()
                : std::string();
        if (const auto code = hanabi::command::run_command(args, defaults))
            return *code;
    }
    argh::parser cmdl;
    // --screenshot takes a path value. It MUST be pre-registered as a param;
    // otherwise argh parses the space-separated form ("--screenshot <path>")
    // as a bare flag plus a positional arg, cmdl.params() comes back empty,
    // and we silently fall through to the windowed run() path — which opens a
    // real Metal window and never exits in a headless/one-shot context.
    cmdl.add_params({"--screenshot", "--e2e", "--parse-thread-url",
                     "--parse-settings-url", "--chime-probe",
                     "--notify-probe", "--layout-file"});
    cmdl.parse(argc, argv);
    // Read where it's used, before a window is sized. The probes that exit
    // below never touch it, so `--version` doesn't read anybody's layout.
    g_layoutFileArg = cmdl("layout-file").str();

    const char* policyValue = std::getenv("HANABI_E2E_HEADLESS_ONLY");
    const hanabi::policy::Policy launchPolicy = hanabi::policy::parse_policy(policyValue);
    const auto entry_request = [&](bool reachedWindow) {
        hanabi::policy::EntryRequest r;
        r.e2e_script = !cmdl("e2e").str().empty();
        r.screenshot = !cmdl("screenshot").str().empty();
        r.atlas_stress = cmdl["--atlas-stress"];
        r.native_diagnostics = cmdl["--native-diagnostics"];
        r.notify_probe = !cmdl("notify-probe").str().empty();
        r.chime_probe = !cmdl("chime-probe").str().empty();
        r.parse_url = !cmdl("parse-thread-url").str().empty() ||
                      !cmdl("parse-settings-url").str().empty();
        r.version = cmdl["--version"] || cmdl["-V"];
        r.default_app = reachedWindow ||
                        !(r.e2e_script || r.screenshot || r.atlas_stress || r.native_diagnostics ||
                          r.notify_probe || r.chime_probe || r.parse_url || r.version);
        r.windowed_env_active = hanabi::policy::windowed_armed(std::getenv("HANABI_E2E_WINDOWED"));
        return r;
    };
    if (const auto v = hanabi::policy::admits(entry_request(false), launchPolicy,
                                              policyValue ? policyValue : "");
        !v.admitted) {
        std::fprintf(stderr, "hanabi: refusing this launch: %s\n", v.reason.c_str());
        return 3;
    }

    // --version prints and exits.
    if (cmdl["--version"] || cmdl["-V"]) {
        // The mode too, because "which binary am I looking at" now has a
        // second half: output/dev/ is unoptimised and output/ is not.
        (void)hanabi::build_mode();
        printf("%s %s (%s)\n", product_branding::kAppName, hanabi::kVersion,
               hanabi::build_mode_display().c_str());
        return 0;
    }
    if (cmdl["--native-diagnostics"]) {
        char status[512];
        native_integration_status(status, sizeof(status));
        printf("%s\n", status);
        return 0;
    }
    // Headless probe for the run-finished cue: drives the SAME decision the
    // windowed frame makes, with the switches read from the same Settings, and
    // prints what it decided. HANABI_CHIME_LOG makes the native boundary
    // append instead of play, so a test can assert cue/no-cue with no speaker.
    // Headless probe for the sub-agent filter: same native_event call the
    // windowed frame makes, same Settings, over a two-thread world where one
    // thread is the other's child. Prints which thread would raise a banner.
    if (std::string spec = cmdl("notify-probe").str(); !spec.empty()) {
        Settings::get().auto_save_enabled = false;
        Settings::get().load_save_file();
        const bool childMoved = spec.find("child") != std::string::npos;
        const hanabi::notify::Activity moved =
            spec.find("finished") != std::string::npos ? hanabi::notify::Activity::Finished
            : spec.find("waiting") != std::string::npos ? hanabi::notify::Activity::Waiting
                                                         : hanabi::notify::Activity::Blocked;
        hanabi::notify::Snapshot prev{
            {"parent", hanabi::notify::Activity::Other},
            {"child", hanabi::notify::Activity::Other}};
        std::vector<std::pair<std::string, hanabi::notify::Activity>> now{
            {"parent", childMoved ? hanabi::notify::Activity::Other : moved},
            {"child", childMoved ? moved : hanabi::notify::Activity::Other}};
        hanabi::notify::Children children{"child"};
        hanabi::notify::Wants wants;
        wants.subagents = Settings::get().get_notify_subagents();
        wants.finished = Settings::get().get_notify_finished();
        wants.blocked = Settings::get().get_notify_blocked();
        wants.waiting = Settings::get().get_notify_waiting();
        const auto events = hanabi::notify::transitions(
            prev, now, {{"parent", "parent"}, {"child", "child"}}, {},
            children, wants);
        printf("%s\n", events.empty() ? "none" : events[0].id.c_str());
        return 0;
    }
    if (std::string spec = cmdl("chime-probe").str(); !spec.empty()) {
        Settings::get().auto_save_enabled = false;
        Settings::get().load_save_file();
        const bool finished = spec.find("finished") != std::string::npos;
        const std::optional<hanabi::notify::Event> event =
            hanabi::notify::Event{finished
                                      ? hanabi::notify::Event::Kind::Finished
                                      : hanabi::notify::Event::Kind::Blocked,
                                  "probe", "probe"};
        const std::optional<hanabi::session_sound::Tone> tone =
            Settings::get().chime_for(event->id);
        const auto cue = hanabi::notify::cue_for(event, tone.has_value());
        if (cue.chime && tone) play_tone(*tone);
        printf("%s notifications=%d chime=%d from=%s\n",
               cue.chime ? "chime" : "silent",
               Settings::get().get_notifications_enabled() ? 1 : 0,
               Settings::get().get_run_chime() ? 1 : 0,
               Settings::get().get_settings_path().c_str());
        return 0;
    }
    if (std::string url = cmdl("parse-settings-url").str(); !url.empty()) {
        char pane[128] = {};
        native_simulate_open_url(url.c_str());
        if (!native_take_open_settings(pane, sizeof(pane))) return 2;
        printf("%s\n", pane);
        return 0;
    }
    if (std::string url = cmdl("parse-thread-url").str(); !url.empty()) {
        char thread[512] = {};
        native_simulate_open_url(url.c_str());
        if (!native_take_open_thread(thread, sizeof(thread))) return 2;
        printf("%s\n", thread);
        return 0;
    }

    app_state::startTime = std::chrono::high_resolution_clock::now();

#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
    // --e2e <script.e2e|dir>: drive the UI from a script and exit with the
    // verdict. Only exists in the e2e build.
    if (std::string script = cmdl("e2e").str(); !script.empty()) {
        const auto [sw, sh] = headless_window_size();
        if (hanabi::policy::windowed_armed(std::getenv("HANABI_E2E_WINDOWED"))) {
            // Before app_init reads a config, adopts a token or opens a
            // store: a windowed script posts real input into a real window,
            // and the only backend it may reach is the offline mock in a
            // private HOME. Decided from the environment alone
            // (native_e2e_guard.h); exit 3, nothing touched.
            if (const auto why = hanabi::native_e2e::refusal(
                    hanabi::native_e2e::from_process())) {
                std::fprintf(stderr, "hanabi: refusing the windowed e2e run: %s\n",
                             why->c_str());
                return 3;
            }
            windowed_e2e_arm(script);
            // Falls through to the windowed run below; the runner's verdict
            // is the exit code.
        } else {
            return run_e2e(script, sw, sh);
        }
    }
#endif

    // --atlas-stress: fill the glyph atlas and prove the detector notices.
    if (cmdl["--atlas-stress"]) return run_atlas_stress();

    // --screenshot <path>: headless one-shot render + capture (docs/smoke).
    // Accepts both "--screenshot <path>" and "--screenshot=<path>".
    std::string shot = cmdl("screenshot").str();
    if (!shot.empty()) {
        const auto [sw, sh] = headless_window_size();
        return run_headless_screenshot(shot, sw, sh);
    }

    afterhours::graphics::RunConfig cfg;
    // An imported layout opens at the size its window had. The frame's origin
    // stays in the document: sokol's window has nowhere to put a position
    // (#620's backend), so claiming otherwise would be a lie in a config.
    std::tie(cfg.width, cfg.height) = windowed_launch_size();
    // Include the build stamp in the title so a screenshot instantly reveals
    // WHICH binary is running (the "am I even on the new build?" blind spot).
    static std::string s_title =
        std::string(product_branding::kAppName) + "  ·  build " +
        hanabi::build_stamp();
    cfg.title = s_title.c_str();
    // 0, no cap: the display link paces frames. Up to Afterhours 60b0b92 the
    // Metal backend ignored target_fps; since upstream 8198a72 (in the 65d5292
    // pin) it skips any frame callback that comes sooner than 1/target_fps
    // after the last one, measured in sapp_frame_duration() steps. At 120 on a
    // 120 Hz display that refused every other tick and every live-resize
    // same-step draw (sokol_impl.mm), and resize_drive_gate failed with 0 of
    // ~100 sizes drawn in their own step. hanabi already decides when a frame
    // is worth drawing; a second clock in the backend only drops them.
    cfg.target_fps = 0;
    cfg.flags = afterhours::graphics::FLAG_WINDOW_RESIZABLE;
    cfg.init = app_init;
    cfg.frame = app_frame;
    cfg.cleanup = app_cleanup;

    if (const auto v = hanabi::policy::admits(entry_request(true), launchPolicy,
                                              policyValue ? policyValue : "");
        !v.admitted) {
        std::fprintf(stderr, "hanabi: a headless-only process refuses to open a window: %s\n",
                     v.reason.c_str());
        return 3;
    }
    afterhours::graphics::run(cfg);
    if (const int code = windowed_e2e_exit_code(); code >= 0) return code;
    return 0;
}
