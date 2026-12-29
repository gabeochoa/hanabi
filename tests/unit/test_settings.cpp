// Unit tests for the SETTINGS rework (wt/settings):
//   (1) each WIRED preference control changes the persisted Settings value
//       (call the set_ method, read it back, assert) — proves the control
//       actually does something.
//   (2) any preference change flips the sync-dirty flag.
//   (3) the mock's settings-WRITE path accepts + stores the pushed settings
//       and reports success (proves update_settings is invoked end-to-end).
//   (4) the http config write-gate is opt-in and OFF by default (the mock is
//       the zero-config default; a real endpoint only comes from local config).
//
// Pure logic only — no network, no graphics. Settings persists to a JSON file;
// we isolate it to a temp config dir so we never touch a real user settings
// file, and disable auto-save churn where it isn't under test.
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../../src/api/mock_client.h"  // pulls in client.h (Config + Client)
#include "../../src/settings.h"
#include "../../src/ui/effort_menu.h"
#include "../../src/ui/fold_menu.h"
#include "../../src/util/quiet_hours.h"

static int g_failures = 0;
#define CHECK(cond)                                                 \
    do {                                                            \
        if (!(cond)) {                                              \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++g_failures;                                           \
        }                                                           \
    } while (0)

struct SettingsSandbox {
    std::string dir;
    std::string originalCwd;
    std::string originalHome;
    std::string originalXdg;
    bool hadHome = false;
    bool hadXdg = false;
    bool live = false;
    bool launcherHadSettingsFile = false;
};

static SettingsSandbox& settings_sandbox() {
    static SettingsSandbox box;
    return box;
}

static std::filesystem::path launcher_settings_file(const SettingsSandbox& box) {
    return std::filesystem::path(box.originalCwd) / "hanabi" / "settings.json";
}

static bool path_is_inside(const std::filesystem::path& p, const std::filesystem::path& dir) {
    auto pi = p.begin();
    for (auto di = dir.begin(); di != dir.end(); ++di, ++pi) {
        if (di->empty()) continue;
        if (pi == p.end() || *pi != *di) return false;
    }
    return true;
}

static bool sandbox_removed(const std::error_code& removeEc, const std::error_code& statEc, bool stillThere) {
    return !removeEc && !statEc && !stillThere;
}

static bool restore_env(const char* name, bool had, const std::string& value) {
    return (had ? setenv(name, value.c_str(), 1) : unsetenv(name)) == 0;
}

static void restore_settings_sandbox() {
    SettingsSandbox& box = settings_sandbox();
    if (!box.live) return;
    box.live = false;
    bool ok = true;
    if (::chdir(box.originalCwd.c_str()) != 0) {
        std::printf("  FAIL: sandbox restore: chdir(%s) failed\n", box.originalCwd.c_str());
        ok = false;
    }
    if (!restore_env("HOME", box.hadHome, box.originalHome)) ok = false;
    if (!restore_env("XDG_CONFIG_HOME", box.hadXdg, box.originalXdg)) ok = false;
    std::error_code removeEc;
    std::filesystem::remove_all(box.dir, removeEc);
    std::error_code statEc;
    const bool stillThere = std::filesystem::exists(box.dir, statEc);
    if (!sandbox_removed(removeEc, statEc, stillThere)) {
        std::printf("  FAIL: sandbox restore: remove_all(%s): remove=%s stat=%s present=%d\n", box.dir.c_str(),
                    removeEc.message().c_str(), statEc.message().c_str(), stillThere ? 1 : 0);
        ok = false;
    }
    if (!ok) {
        std::fflush(stdout);
        std::_Exit(1);
    }
}

[[noreturn]] static void sandbox_setup_failed(SettingsSandbox& box, const char* what) {
    std::printf("  FAIL: sandbox setup: %s; the unit cannot sandbox and will not run\n", what);
    if (!box.originalCwd.empty()) (void)::chdir(box.originalCwd.c_str());
    (void)restore_env("HOME", box.hadHome, box.originalHome);
    (void)restore_env("XDG_CONFIG_HOME", box.hadXdg, box.originalXdg);
    if (!box.dir.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(box.dir, ec);
    }
    std::exit(1);
}

static void isolate_settings() {
    SettingsSandbox& box = settings_sandbox();
    if (box.live) return;
    std::error_code ec;
    box.originalCwd = std::filesystem::current_path(ec).string();
    if (ec || box.originalCwd.empty()) sandbox_setup_failed(box, "current_path() failed");
    if (const char* h = std::getenv("HOME")) {
        box.hadHome = true;
        box.originalHome = h;
    }
    if (const char* x = std::getenv("XDG_CONFIG_HOME")) {
        box.hadXdg = true;
        box.originalXdg = x;
    }
    box.launcherHadSettingsFile = std::filesystem::exists(launcher_settings_file(box), ec);
    const char* base = std::getenv("TMPDIR");
    std::string templ = std::string(base != nullptr && *base != '\0' ? base : "/tmp");
    if (templ.back() != '/') templ += '/';
    templ += "hanabi_test_settings_XXXXXX";
    std::vector<char> buf(templ.begin(), templ.end());
    buf.push_back('\0');
    const char* made = ::mkdtemp(buf.data());
    if (made == nullptr) sandbox_setup_failed(box, "mkdtemp failed");
    box.dir = made;
    const std::string canon = std::filesystem::canonical(made, ec).string();
    if (ec || canon.empty()) sandbox_setup_failed(box, "canonical(sandbox) failed");
    box.dir = canon;
    if (setenv("XDG_CONFIG_HOME", box.dir.c_str(), 1) != 0 || setenv("HOME", box.dir.c_str(), 1) != 0)
        sandbox_setup_failed(box, "setenv failed");
    if (::chdir(box.dir.c_str()) != 0) sandbox_setup_failed(box, "chdir(sandbox) failed");
    if (std::atexit(restore_settings_sandbox) != 0) sandbox_setup_failed(box, "atexit failed");
    box.live = true;
}

static void test_only_a_fresh_install_has_not_seen_the_welcome() {
    std::printf("test_only_a_fresh_install_has_not_seen_the_welcome\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(!s.get_seen_welcome());
    // A file from before the tour existed counts as seen. Upgrading
    // shouldn't open a tour over work already under way.
    { std::ofstream out(s.get_settings_path()); out << "{}"; }
    CHECK(s.load_save_file());
    CHECK(s.get_seen_welcome());
}

static void test_settings_path_stays_inside_the_sandbox() {
    std::printf("test_settings_path_stays_inside_the_sandbox\n");
    isolate_settings();
    const SettingsSandbox& box = settings_sandbox();
    CHECK(box.live);
    std::error_code ec;
    const std::filesystem::path path = Settings::get().get_settings_path();
    const std::filesystem::path canonPath = std::filesystem::weakly_canonical(path, ec);
    CHECK(!ec && path_is_inside(canonPath, std::filesystem::path(box.dir)));
    CHECK(canonPath.parent_path().parent_path() == std::filesystem::path(box.dir));
    CHECK(path.filename() == "settings.json");
    CHECK(std::filesystem::weakly_canonical(path, ec) != std::filesystem::weakly_canonical(launcher_settings_file(box), ec));
    Settings::get().set_yap_level(1);
    Settings::get().write_save_file();
    CHECK(std::filesystem::exists(path, ec));
    CHECK(std::filesystem::exists(launcher_settings_file(box), ec) == box.launcherHadSettingsFile);
    const std::error_code none;
    const std::error_code denied = std::make_error_code(std::errc::permission_denied);
    CHECK(sandbox_removed(none, none, false));
    CHECK(!sandbox_removed(denied, none, false));
    CHECK(!sandbox_removed(none, denied, false));
    CHECK(!sandbox_removed(none, none, true));
    CHECK(!sandbox_removed(none, denied, true));
}

// --- (1)+(2) each wired control changes the persisted value + marks dirty ---
static void test_wired_controls_change_value() {
    std::printf("test_wired_controls_change_value\n");
    isolate_settings();
    auto& s = Settings::get();

    // Yap level: default 2; set 0 -> reads back 0, dirty set.
    s.clear_settings_dirty();
    s.set_yap_level(0);
    CHECK(s.get_yap_level() == 0);
    CHECK(s.is_settings_dirty());

    // Auto-archive days.
    s.clear_settings_dirty();
    s.set_auto_archive_days(30);
    CHECK(s.get_auto_archive_days() == 30);
    CHECK(s.is_settings_dirty());

    // Notification sound (default true -> false).
    s.clear_settings_dirty();
    s.set_notification_sound(false);
    CHECK(s.get_notification_sound() == false);
    CHECK(s.is_settings_dirty());

    // Memory backend.
    s.clear_settings_dirty();
    s.set_memory_backend("hindsight");
    CHECK(s.get_memory_backend() == "hindsight");
    CHECK(s.is_settings_dirty());

    // Default model.
    s.clear_settings_dirty();
    s.set_default_model("reasoning");
    CHECK(s.get_default_model() == "reasoning");
    CHECK(s.is_settings_dirty());

    // Re-setting the SAME value is a no-op: no dirty flip, no churn.
    s.clear_settings_dirty();
    s.set_yap_level(0);  // already 0
    CHECK(!s.is_settings_dirty());
}

// --- (3) the mock accepts + stores a pushed settings snapshot ---------------
static void test_mock_settings_write() {
    std::printf("test_mock_settings_write\n");
    api::MockClient m;
    CHECK(m.supports_settings_write());
    CHECK(m.settings_write_count() == 0);

    api::UserSettings snap;
    snap.ok = true;
    snap.user_id = "someone@example.invalid";
    snap.raw_json =
        R"({"yapLevel":1,"autoArchiveDays":14,"notificationSound":false})";
    const bool ok = m.update_settings(snap);
    CHECK(ok);
    CHECK(m.settings_write_count() == 1);
    CHECK(m.last_written_settings().user_id == "someone@example.invalid");
    CHECK(m.last_written_settings().raw_json == snap.raw_json);

    // A second push increments the count (the loader pushes on each debounced
    // change).
    m.update_settings(snap);
    CHECK(m.settings_write_count() == 2);
}

// --- (4) http write-gate is opt-in + OFF by default -------------------------
static void test_settings_write_config_gate() {
    std::printf("test_settings_write_config_gate\n");
    api::Config c;                     // no base_url, no update path
    CHECK(!c.settings_write_ready());  // nothing configured => off
    c.base_url = "https://example.invalid/api";
    // Base URL alone is NOT enough: settings_update_path is EMPTY by default so
    // the write stays off (the mock is the zero-config default; a real endpoint
    // only comes from local config — never committed).
    CHECK(c.settings_update_path.empty());
    CHECK(!c.settings_write_ready());
    // Setting the path (as a user's local config would) activates it.
    c.settings_update_path = "/some/local/only/path";
    CHECK(c.settings_write_ready());
}

// --- Home shelf folds survive a reload ------------------------------------
static void test_shelf_fold_round_trips() {
    std::printf("test_shelf_fold_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();

    CHECK(!s.is_shelf_collapsed("waiting"));
    s.set_shelf_collapsed("waiting", true);
    CHECK(s.is_shelf_collapsed("waiting"));

    // Reading the file back is the whole point: a fold that lives only in
    // memory is gone on the next launch.
    s.load_save_file();
    CHECK(s.is_shelf_collapsed("waiting"));
    CHECK(!s.is_shelf_collapsed("recent"));

    s.set_shelf_collapsed("waiting", false);
    s.load_save_file();
    CHECK(!s.is_shelf_collapsed("waiting"));
}

// --- Effort level: the ladder, and the settings round-trip ----------------
static void test_confirm_quit_round_trips() {
    std::printf("test_confirm_quit_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(s.get_confirm_quit());
    s.set_confirm_quit(false);
    CHECK(!s.get_confirm_quit());
    s.load_save_file();
    CHECK(!s.get_confirm_quit());
    s.set_confirm_quit(true);
    s.load_save_file();
    CHECK(s.get_confirm_quit());
}

static void test_text_scale_round_trips() {
    std::printf("test_text_scale_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(s.get_text_scale() == 1.0);
    s.set_text_scale(1.3);
    CHECK(std::fabs(s.get_text_scale() - 1.3) < 1e-9);
    s.load_save_file();
    CHECK(std::fabs(s.get_text_scale() - 1.3) < 1e-9);
    s.set_text_scale(7.0);
    CHECK(s.get_text_scale() == 2.0);
    s.set_text_scale(0.0);
    CHECK(s.get_text_scale() == 0.7);
    s.set_text_scale(-1.0);
    CHECK(s.get_text_scale() == 0.7);
    s.set_text_scale(1.02);
    CHECK(std::fabs(s.get_text_scale() - 1.02) < 1e-9);
}

static void test_line_spacing_round_trips() {
    std::printf("test_line_spacing_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(s.get_line_spacing() == 100);
    s.set_line_spacing(130);
    CHECK(s.get_line_spacing() == 130);
    s.load_save_file();
    CHECK(s.get_line_spacing() == 130);
    s.set_line_spacing(20);
    CHECK(s.get_line_spacing() == 100);
    s.set_line_spacing(900);
    CHECK(s.get_line_spacing() == 200);
    s.set_line_spacing(100);
    s.load_save_file();
    CHECK(s.get_line_spacing() == 100);
}

static void test_effort_round_trips() {
    std::printf("test_effort_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    namespace ef = hanabi::effort;

    // A fresh install sits on the ladder's own default rather than an
    // invented one.
    CHECK(s.get_default_effort() == ef::default_id());
    CHECK(ef::display_name("high") == "High");

    s.set_default_effort("xhigh");
    CHECK(s.get_default_effort() == "xhigh");
    // Reading the file back is the whole point: a level that lives only in
    // memory is gone on the next launch.
    s.load_save_file();
    CHECK(s.get_default_effort() == "xhigh");

    // It stays OUT of the backend preference push — there is no confirmed
    // field for it, and a guessed key would ride every other preference.
    s.clear_settings_dirty();
    s.set_default_effort("low");
    CHECK(!s.is_settings_dirty());

    // The tokens are the server's own; anything else is shown as itself
    // rather than quietly redrawn as a level it is not.
    CHECK(ef::index_of("max") < ef::all().size());
    CHECK(ef::index_of("maximum") == ef::all().size());
    CHECK(ef::display_name("maximum") == "maximum");
}

// --- Send key: what each choice MEANS, and the settings round-trip --------
// The meaning half is here rather than in a scripted UI test because the
// injector cannot synthesise a Cmd chord at all (afterhours_gaps.md #49), so
// "Cmd+Return sends" has no other place it can be asserted.
static void test_send_key_round_trips() {
    std::printf("test_send_key_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();

    // A fresh install sends on Return, which is what every chat app has
    // trained people to expect.
    CHECK(s.get_send_key() == hanabi::kSendKeyReturn);

    s.set_send_key(hanabi::kSendKeyCmdReturn);
    CHECK(s.get_send_key() == hanabi::kSendKeyCmdReturn);
    // Reading the file back is the whole point: a choice that lives only in
    // memory is gone on the next launch.
    s.load_save_file();
    CHECK(s.get_send_key() == hanabi::kSendKeyCmdReturn);

    // A settings.json edited to something the app does not know falls back to
    // Return rather than leaving the composer with no send key at all.
    s.set_send_key("f13");
    CHECK(s.get_send_key() == hanabi::kSendKeyReturn);

    // Local-only: no confirmed backend field, so it must not ride the
    // preference push.
    s.clear_settings_dirty();
    s.set_send_key(hanabi::kSendKeyCmdReturn);
    CHECK(!s.is_settings_dirty());

    // --- What the choice means, both ways round ---------------------------
    using hanabi::enter_sends;
    // Return: bare Return sends, and so does Cmd+Return — fingers trained on
    // other apps reach for the chord, and refusing it would only look broken.
    CHECK(enter_sends(hanabi::kSendKeyReturn, /*cmdHeld=*/false));
    CHECK(enter_sends(hanabi::kSendKeyReturn, /*cmdHeld=*/true));
    // Cmd+Return: the chord sends and bare Return does NOT. This is the arm a
    // scripted UI test can only prove half of.
    CHECK(enter_sends(hanabi::kSendKeyCmdReturn, /*cmdHeld=*/true));
    CHECK(!enter_sends(hanabi::kSendKeyCmdReturn, /*cmdHeld=*/false));
    // Shift and Option break the line in both modes. Option was the hole:
    // the widget only knows about Shift, so Option-Return submitted.
    for (const char* mode : {hanabi::kSendKeyReturn, hanabi::kSendKeyCmdReturn}) {
        CHECK(!enter_sends(mode, false, /*shiftHeld=*/true));
        CHECK(!enter_sends(mode, false, false, /*optionHeld=*/true));
        CHECK(!enter_sends(mode, true, /*shiftHeld=*/true));
    }
    // Command-Option is a send chord rather than a newline.
    CHECK(enter_sends(hanabi::kSendKeyReturn, true, false, true));
    CHECK(enter_sends(hanabi::kSendKeyCmdReturn, true, false, true));
}

// --- Quiet hours: the window, and the settings round-trip -----------------
static void test_quiet_hours_window() {
    std::printf("test_quiet_hours_window\n");
    using hanabi::quiet::in_window;

    // A daytime window, both ends on the same day.
    CHECK(in_window(13 * 60, 9 * 60, 17 * 60));
    CHECK(!in_window(8 * 60, 9 * 60, 17 * 60));
    // Half-open: quiet AT the start, noisy again AT the end.
    CHECK(in_window(9 * 60, 9 * 60, 17 * 60));
    CHECK(!in_window(17 * 60, 9 * 60, 17 * 60));

    // The one that matters: 10pm-8am crosses midnight.
    CHECK(in_window(22 * 60, 22 * 60, 8 * 60));
    CHECK(in_window(23 * 60 + 59, 22 * 60, 8 * 60));
    CHECK(in_window(0, 22 * 60, 8 * 60));
    CHECK(in_window(3 * 60, 22 * 60, 8 * 60));
    CHECK(!in_window(8 * 60, 22 * 60, 8 * 60));
    CHECK(!in_window(12 * 60, 22 * 60, 8 * 60));

    // Equal ends mean no window at all, never an all-day silence.
    CHECK(!in_window(8 * 60, 8 * 60, 8 * 60));
    CHECK(!in_window(0, 0, 0));
}

static void test_quiet_hours_persist() {
    std::printf("test_quiet_hours_persist\n");
    isolate_settings();
    auto& s = Settings::get();

    CHECK(s.get_quiet_start_minutes() == s.get_quiet_end_minutes());  // off
    s.set_quiet_window(22 * 60, 8 * 60);
    s.load_save_file();
    CHECK(s.get_quiet_start_minutes() == 22 * 60);
    CHECK(s.get_quiet_end_minutes() == 8 * 60);
}

// --- The archive overlay round-trips, and can say false as well as true ---
static void test_archive_overlay_round_trips() {
    std::printf("test_archive_overlay_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();

    // Nothing said about a thread yet: the caller is meant to fall back to
    // whatever the backend reported, so the answer is "no opinion", not false.
    CHECK(!s.get_archived("r4").has_value());

    s.set_archived("r4", true);
    CHECK(s.get_archived("r4").value_or(false));

    // Reading the file back is the whole point: an archive that lives only in
    // memory is gone on the next launch.
    s.load_save_file();
    CHECK(s.get_archived("r4").value_or(false));
    CHECK(!s.get_archived("r5").has_value());

    // A stored false is a real answer and must survive as one — it is what
    // unarchiving a thread the backend itself calls archived comes down to.
    s.set_archived("r4", false);
    s.load_save_file();
    CHECK(s.get_archived("r4").has_value());
    CHECK(!s.get_archived("r4").value_or(true));
}


static void test_settlement_round_trips_and_the_rule_starts_off() {
    std::printf("test_settlement_round_trips_and_the_rule_starts_off\n");
    isolate_settings();
    auto& s = Settings::get();
    namespace st = hanabi::settlement;

    // A fresh install doesn't refile anybody's sidebar. Seven days is
    // waiting in the stepper for the reader who turns the rule on.
    CHECK(!s.get_auto_settle_idle());
    CHECK(s.get_auto_settle_days() == 7);
    CHECK(s.settlement_record("r4").empty());

    s.set_auto_settle_idle(true);
    s.set_auto_settle_days(500);
    CHECK(s.get_auto_settle_days() == 90);
    s.set_auto_settle_days(14);
    s.set_settlement_record("r4", st::settled_by_hand({}, {1000, 12}, 2000));
    s.set_settlement_record("r5", st::with_auto_opt_out({}, true));
    s.set_settlement_record("r6", st::kept_active({}, {900, 3}));
    s.load_save_file();
    CHECK(s.get_auto_settle_idle());
    CHECK(s.get_auto_settle_days() == 14);
    CHECK(s.settlement_record("r4") == st::settled_by_hand({}, {1000, 12}, 2000));
    CHECK(s.settlement_record("r5").auto_opt_out);
    CHECK(s.settlement_record("r6") == st::kept_active({}, {900, 3}));

    // An empty record is the absence of one, so clearing a thread's
    // last answer drops the key rather than leaving a tombstone.
    s.set_settlement_record("r5", {});
    s.load_save_file();
    CHECK(s.get_thread_settlement().count("r5") == 0);
    CHECK(s.get_thread_settlement().size() == 2);
}

// --- A blocked-message acknowledgement survives a reload ------------------
// The x on a kept-message notice records the record's local_id here; a
// restart must then NOT raise that notice again while every other kept
// record still is. An acknowledgement that lived only in memory would make
// the x a lie one launch later. The record itself is the outbox's, not this
// file's: acknowledging never deletes it (tests/ui/a_blocked_notice_comes_back
// _until_acknowledged.e2e holds that half).
static void test_blocked_acknowledgement_round_trips() {
    std::printf("test_blocked_acknowledgement_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();

    CHECK(!s.is_blocked_acknowledged("m-first"));
    CHECK(!s.is_blocked_acknowledged(""));
    s.set_blocked_acknowledged("m-first");
    CHECK(s.is_blocked_acknowledged("m-first"));
    CHECK(!s.is_blocked_acknowledged("m-second"));

    s.load_save_file();
    CHECK(s.is_blocked_acknowledged("m-first"));
    CHECK(!s.is_blocked_acknowledged("m-second"));

    // Acknowledging twice is one entry, and an empty id is never "seen":
    // a record with no local_id fails open toward being shown.
    s.set_blocked_acknowledged("m-first");
    s.load_save_file();
    CHECK(s.is_blocked_acknowledged("m-first"));
    CHECK(!s.is_blocked_acknowledged(""));
}

// --- A mute survives a reload, and unmuting removes it -------------------
static void test_mute_round_trips() {
    std::printf("test_mute_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();

    CHECK(!s.is_muted("r4"));
    s.set_muted("r4", true);
    CHECK(s.is_muted("r4"));

    // Reading the file back is the whole point: a mute that lives only in
    // memory is gone on the next launch, and the thread starts shouting again.
    s.load_save_file();
    CHECK(s.is_muted("r4"));
    CHECK(!s.is_muted("r5"));

    s.set_muted("r4", false);
    s.load_save_file();
    CHECK(!s.is_muted("r4"));
}

static void test_per_thread_sound_round_trips() {
    std::printf("test_per_thread_sound_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    s.set_notification_sound(true);
    CHECK(s.get_sound_override("r4") == 0);
    CHECK(s.sound_for("r4"));
    s.set_sound_override("r4", -1);
    CHECK(!s.sound_for("r4") && s.sound_for("r5"));
    s.load_save_file();
    CHECK(s.get_sound_override("r4") == -1 && !s.sound_for("r4"));
    s.set_notification_sound(false);
    CHECK(!s.sound_for("r5"));
    s.set_sound_override("r5", 1);
    CHECK(s.sound_for("r5") && !s.sound_for("r4"));
    s.set_sound_override("r4", 0);
    s.load_save_file();
    CHECK(s.get_sound_override("r4") == 0 && !s.sound_for("r4") && s.sound_for("r5"));
    s.set_run_chime(false);
    CHECK(!s.chime_for("r4").has_value());
    CHECK(s.chime_for("r5") == hanabi::session_sound::Tone::TwoTone);
    s.set_sound_override("r6", 3);
    s.load_save_file();
    CHECK(s.get_sound_override("r6") == 3 && s.chime_for("r6") == hanabi::session_sound::Tone::Bright &&
          s.sound_for("r6"));
    s.set_sound_override("r6", 9);
    CHECK(s.get_sound_override("r6") == 1);
    s.set_run_chime(true);
    CHECK(s.chime_for("r4") == hanabi::session_sound::Tone::TwoTone);
    s.set_sound_override("r4", -1);
    CHECK(!s.chime_for("r4").has_value() && !s.sound_for("r4"));
    s.set_sound_override("", 1);
    CHECK(s.get_sound_override("") == 0);
}

static void test_group_by_node_survives_the_setter_and_the_file() {
    std::printf("test_group_by_node_survives_the_setter_and_the_file\n");
    isolate_settings();
    auto& s = Settings::get();
    s.set_session_grouping("node");
    CHECK(s.get_session_grouping() == "node");
    s.load_save_file();
    CHECK(s.get_session_grouping() == "node");
    s.set_session_grouping("nonsense");
    CHECK(s.get_session_grouping() == "space");
    s.set_read_seq("t2", 4);
    CHECK(s.get_read_seq("t2") == 4);
    s.set_read_seq("t2", 3);
    CHECK(s.get_read_seq("t2") == 4);
    // The big maps are written straight to bytes now; an id that needs
    // escaping still has to survive the file.
    s.set_read_seq("odd \" \\ \n \x01 id", 9);
    s.load_save_file();
    CHECK(s.get_read_seq("t2") == 4 && s.get_read_seq("t3") == 0);
    CHECK(s.get_read_seq("odd \" \\ \n \x01 id") == 9);
}

static void test_starred_turns_round_trip() {
    std::printf("test_starred_turns_round_trip\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(!s.is_turn_starred("t2", "m4"));
    s.set_turn_starred("t2", "m4", true);
    s.set_turn_starred("t2", "m9", true);
    CHECK(s.is_turn_starred("t2", "m4") && s.is_turn_starred("t2", "m9"));
    CHECK(!s.is_turn_starred("t3", "m4"));
    CHECK(s.starred_turns("t2").size() == 2);
    s.load_save_file();
    CHECK(s.is_turn_starred("t2", "m4") && s.starred_turns("t2").size() == 2);
    s.set_turn_starred("t2", "m4", false);
    s.set_turn_starred("t2", "m9", false);
    s.load_save_file();
    CHECK(!s.is_turn_starred("t2", "m4") && s.starred_turns("t2").empty());
    s.set_turn_starred("", "m1", true);
    s.set_turn_starred("t2", "", true);
    CHECK(s.starred_turns("").empty() && s.starred_turns("t2").empty());
}

static void test_finished_subagents_round_trips() {
    std::printf("test_finished_subagents_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();

    // Off by default: a thread that spawned a dozen helpers should open showing
    // the ones still working, not the ten that are done.
    CHECK(!s.get_show_finished_subagents());

    s.set_show_finished_subagents(true);
    CHECK(s.get_show_finished_subagents());
    // It is a standing preference, so it has to survive the launch that set it.
    s.load_save_file();
    CHECK(s.get_show_finished_subagents());

    s.set_show_finished_subagents(false);
    s.load_save_file();
    CHECK(!s.get_show_finished_subagents());
}

// --- the read-stamp map is bounded, and so is the file it writes ------------
//
// Reaching the bottom of a thread writes a last_read entry and rewrites the
// WHOLE settings file. Nothing ever removed an entry, so both the map and the
// file grew for the life of the install: measured in the app, 10,000 entries
// is a 360 KB settings.json, +4.8 MB RSS and +0.5 ms per frame.
//
// The assertion is on the FILE, not on a duration: a timing threshold in a
// test is a flake, and the file size is the thing the duration is a function
// of. Without Settings::prune_last_read this writes ~180 KB and the count is
// 5000.
static void test_last_read_is_bounded() {
    std::printf("test_last_read_is_bounded\n");
    isolate_settings();
    auto& s = Settings::get();
    s.load_save_file();

    // Stamps ascend with the index, so the newest thread read is the last
    // one. Auto-save is off for the bulk of them, because this test is
    // about the bound and not about watching the same file be rewritten
    // 5,000 times: with it on, this one test was 22 s of the unit suite's
    // 41 (docs/perf/TEST_SPEED.md). The prune still runs on every call,
    // and the last call goes through the real auto-save path with the
    // file removed first, so a setter that stopped persisting would
    // still fail here rather than pass on a file something else wrote.
    s.auto_save_enabled = false;
    for (int i = 0; i < 4999; ++i)
        s.set_last_read("thread-" + std::to_string(i),
                        1780000000000LL + i * 1000LL);
    std::error_code ec;
    std::filesystem::remove(s.get_settings_path(), ec);
    s.auto_save_enabled = true;
    s.set_last_read("thread-4999", 1780000000000LL + 4999 * 1000LL);
    // The setter asks and the frame loop writes; driving the clock past
    // the deadline is the loop's part, without the wait.
    CHECK(s.settings_save_pending());
    s.drive_settings_save_at(std::chrono::steady_clock::now() +
                             std::chrono::seconds(2));
    CHECK(std::filesystem::exists(s.get_settings_path(), ec));

    CHECK(s.last_read_count() == Settings::kMaxLastRead);
    // The newest survive and the oldest are gone -- an eviction that kept the
    // wrong end would pass a size check and be useless.
    CHECK(s.get_last_read("thread-4999") == 1780000000000LL + 4999 * 1000LL);
    CHECK(s.get_last_read("thread-0") == 0);
    // The boundary: 5000 written, 2000 kept, so 3000..4999 survive.
    CHECK(s.get_last_read("thread-3000") != 0);
    CHECK(s.get_last_read("thread-2999") == 0);

    // And the file the app rewrites on every advance stays small.
    std::FILE* f = std::fopen(s.get_settings_path().c_str(), "rb");
    CHECK(f != nullptr);
    long bytes = 0;
    if (f != nullptr) {
        std::fseek(f, 0, SEEK_END);
        bytes = std::ftell(f);
        std::fclose(f);
    }
    std::printf("  settings.json after 5000 threads read: %ld bytes\n", bytes);
    CHECK(bytes > 0 && bytes < 120 * 1024);

    // A file written by an older build arrives over the cap and shrinks on the
    // first load rather than waiting for the next thread to be read.
    s.load_save_file();
    CHECK(s.last_read_count() <= Settings::kMaxLastRead);
}

// The membership index and the ordered vector must never disagree.
//
// is_starred/is_muted answer from an unordered_set; get_starred() and the JSON
// round-trip use the vector. Two structures holding one fact is a desync bug
// waiting to happen, and the failure is SILENT and user-visible: a star that
// the sidebar draws but the settings file does not contain, or the reverse.
// This walks both and asserts they agree after every kind of mutation.
static void test_star_and_mute_index_agrees_with_the_stored_list() {
    std::printf("test_star_and_mute_index_agrees_with_the_stored_list\n");
    isolate_settings();
    auto& s = Settings::get();

    // Both directions of agreement, over ids that ARE and are NOT present.
    auto agree = [&](const char* where) {
        const auto& v = s.get_starred();
        for (const auto& id : v)
            if (!s.is_starred(id))
                std::printf(
                    "  FAIL: %s: '%s' is in the list but is_starred "
                    "says no\n",
                    where, id.c_str()),
                    ++g_failures;
        for (int i = 0; i < 40; ++i) {
            const std::string id = "t" + std::to_string(i);
            const bool inList = std::find(v.begin(), v.end(), id) != v.end();
            if (inList != s.is_starred(id))
                std::printf("  FAIL: %s: '%s' list=%d is_starred=%d\n", where,
                            id.c_str(), inList ? 1 : 0,
                            s.is_starred(id) ? 1 : 0),
                    ++g_failures;
        }
    };

    for (int i = 0; i < 40; i += 2)
        s.set_starred("t" + std::to_string(i), true);
    agree("after starring");

    // Unstarring is where a set-backed index goes wrong: the vector erase and
    // the set erase are two statements, and dropping either one is invisible
    // until someone reads the other structure.
    for (int i = 0; i < 40; i += 4)
        s.set_starred("t" + std::to_string(i), false);
    agree("after unstarring");

    // Re-star something previously unstarred: catches an index that was left
    // holding a stale entry, which would make the no-change early-out fire.
    s.set_starred("t0", true);
    agree("after re-starring");

    // And across a reload, which rebuilds the index from the file.
    s.load_save_file();
    agree("after reload");
    CHECK(s.is_starred("t2"));
    CHECK(!s.is_starred("t4"));
    CHECK(!s.is_starred("nonexistent"));

    // Mute keeps its own pair of structures; same contract.
    s.set_muted("m1", true);
    s.set_muted("m2", true);
    s.set_muted("m1", false);
    s.load_save_file();
    CHECK(!s.is_muted("m1"));
    CHECK(s.is_muted("m2"));
}

static void test_subagent_sidebar_toggle_round_trips() {
    std::printf("test_subagent_sidebar_toggle_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(!s.get_subagent_sidebar_open());
    s.set_subagent_sidebar_open(true);
    s.load_save_file();
    CHECK(s.get_subagent_sidebar_open());
    s.set_subagent_sidebar_open(false);
    s.load_save_file();
    CHECK(!s.get_subagent_sidebar_open());
}

static void test_tabs_and_pins_round_trip() {
    std::printf("test_tabs_and_pins_round_trip\n");
    isolate_settings();
    auto& s = Settings::get();

    s.set_open_tabs({"t1", "t4", "t5"}, "t4", {"t1", "t4"});
    s.write_save_file();
    s.set_open_tabs({}, "", {});
    s.load_save_file();

    CHECK((s.get_open_tabs() == std::vector<std::string>{"t1", "t4", "t5"}));
    CHECK(s.get_active_tab() == "t4");
    CHECK((s.get_pinned_tabs() == std::vector<std::string>{"t1", "t4"}));

    s.set_open_tabs({}, "", {});
    s.write_save_file();
    s.load_save_file();
    CHECK(s.get_open_tabs().empty());
    CHECK(s.get_active_tab().empty());
    CHECK(s.get_pinned_tabs().empty());
}

static void test_tab_layout_round_trips_and_ignores_what_is_not_an_object() {
    std::printf("test_tab_layout_round_trips_and_ignores_what_is_not_an_object\n");
    isolate_settings();
    auto& s = Settings::get();
    const std::string layout = R"({"groups":[{"tabs":["a","b"],"selected":"b"},{"tabs":["c"]}],"axis":"vertical"})";

    s.set_tab_layout(layout);
    s.write_save_file();
    s.set_tab_layout("");
    s.load_save_file();
    CHECK(s.get_tab_layout() ==
          R"({"axis":"vertical","groups":[{"selected":"b","tabs":["a","b"]},{"tabs":["c"]}]})");

    s.set_tab_layout("not json");
    s.write_save_file();
    s.set_tab_layout("x");
    s.load_save_file();
    CHECK(s.get_tab_layout().empty());

    s.set_tab_layout("");
    s.write_save_file();
    s.load_save_file();
    CHECK(s.get_tab_layout().empty());
}

// Fit to pane is the default; only a width the reader CHOSE is kept. The old
// key was written on every save, so its "comfortable" reads as unset; its
// "wide" and "full" were always choices.
static void test_transcript_width_default_and_choice() {
    std::printf("test_transcript_width_default_and_choice\n");
    isolate_settings();
    auto& s = Settings::get();
    const auto load = [&](const std::string& body) {
        s.write_save_file();  // no pending burst over the hand-written file
        std::ofstream out(s.get_settings_path());
        out << body;
        out.close();
        CHECK(s.load_save_file());
    };
    load(R"({})");
    CHECK(s.get_transcript_width() == "fit");
    load(R"({"transcript_width":"comfortable"})");
    CHECK(s.get_transcript_width() == "fit");
    load(R"({"transcript_width":"wide"})");
    CHECK(s.get_transcript_width() == "wide");
    load(R"({"transcript_width_choice":"comfortable"})");
    CHECK(s.get_transcript_width() == "comfortable");
    load(R"({"transcript_width_choice":"bogus"})");
    CHECK(s.get_transcript_width() == "fit");
    // A choice made in Settings survives a reload, Comfortable included.
    s.set_transcript_width("comfortable");
    CHECK(s.load_save_file());
    CHECK(s.get_transcript_width() == "comfortable");
    load(R"({})");
}

// An install that predates the current look stored the old defaults
// explicitly, because every save writes every key. It moves once, and a
// choice made after the move sticks.
static void test_visual_migration_moves_old_defaults_once() {
    std::printf("test_visual_migration_moves_old_defaults_once\n");
    isolate_settings();
    auto& s = Settings::get();
    const auto load = [&](const std::string& body) {
        s.write_save_file();  // no pending burst over the hand-written file
        std::ofstream out(s.get_settings_path());
        out << body;
        out.close();
        CHECK(s.load_save_file());
    };
    load(R"({"background":"off","font_weight":"regular","theme":"dark"})");
    CHECK(s.get_background() == "smoke");
    CHECK(s.get_font_weight() == "semibold");
    // A preset or weight that was never a default was a choice.
    load(R"({"background":"lava","font_weight":"bold"})");
    CHECK(s.get_background() == "lava" && s.get_font_weight() == "bold");
    // Choosing Off and Regular after the move survives a reload.
    s.set_background("off");
    s.set_font_weight("regular");
    CHECK(s.load_save_file());
    CHECK(s.get_background() == "off" && s.get_font_weight() == "regular");
    load(R"({})");
}

static void test_legacy_split_focus_inference() {
    std::printf("test_legacy_split_focus_inference\n");
    isolate_settings();
    auto& s = Settings::get();
    const auto load = [&](const std::string& body) {
        s.write_save_file();  // no pending burst over the hand-written file
        std::ofstream out(s.get_settings_path());
        out << body;
        out.close();
        CHECK(s.load_save_file());
    };

    load(R"({"active_tab":"t9","split_open":true,"split_panes":["t2","t9"]})");
    CHECK(s.get_split_focused_pane() == 1);

    load(R"({"active_tab":"t2","split_open":true,"split_panes":["t2","t9"]})");
    CHECK(s.get_split_focused_pane() == 0);

    load(R"({"active_tab":"t2","split_open":true,"split_panes":["t2","t2"]})");
    CHECK(s.get_split_focused_pane() == 0);

    load(
        R"({"active_tab":"missing","split_open":true,"split_panes":["t2","t9"]})");
    CHECK(s.get_split_focused_pane() == 0);

    load(
        R"({"active_tab":"t9","split_open":true,"split_panes":["t2","t9"],"split_focused_pane":0})");
    CHECK(s.get_split_focused_pane() == 0);
}

// --- produce a pane of zero width -----------------------------------------
//
// The persistence half is the same round-trip every preference above gets. The
// CLAMP half is here and not in a UI test because the values a UI test can
// produce are the ones a drag produces, and a drag is already clamped -- the
// case worth pinning is a settings.json that was hand-edited, half-written by
// a crash, or left by a build with different limits, which nothing but this
// can reach.
static void test_split_round_trips_and_clamps() {
    std::printf("test_split_round_trips_and_clamps\n");
    isolate_settings();
    auto& s = Settings::get();

    // A fresh install is not split, and the divider is centred.
    CHECK(!s.get_split_open());
    CHECK(s.get_split_ratio() == 0.5f);
    CHECK(s.get_split_pane(0).empty());
    CHECK(s.get_split_pane(1).empty());
    CHECK(s.get_split_focused_pane() == 0);

    s.set_split(true, 0.62f, "t2", "t9", 1);
    CHECK(s.get_split_open());
    CHECK(s.get_split_ratio() == 0.62f);
    CHECK(s.get_split_pane(0) == "t2");
    CHECK(s.get_split_pane(1) == "t9");
    CHECK(s.get_split_focused_pane() == 1);
    // Reading the file back is the whole point: an arrangement that lives only
    // in memory is gone on the next launch.
    s.load_save_file();
    CHECK(s.get_split_open());
    CHECK(s.get_split_ratio() == 0.62f);
    CHECK(s.get_split_pane(0) == "t2");
    CHECK(s.get_split_pane(1) == "t9");
    CHECK(s.get_split_focused_pane() == 1);

    // An out-of-range index is a question with no answer, not a crash.
    CHECK(s.get_split_pane(2).empty());
    CHECK(s.get_split_pane(-1).empty());

    // The clamp, at both ends and through the store.
    CHECK(hanabi::clamp_split_ratio(0.0f) == hanabi::kSplitMinRatio);
    CHECK(hanabi::clamp_split_ratio(1.0f) == hanabi::kSplitMaxRatio);
    CHECK(hanabi::clamp_split_ratio(-3.0f) == hanabi::kSplitMinRatio);
    CHECK(hanabi::clamp_split_ratio(0.5f) == 0.5f);
    // NaN fails every comparison, so a naive min/max clamp passes it straight
    // through and the pane it sizes has a NaN width. It comes out at a legal
    // ratio instead.
    const float nan = std::nanf("");
    const float clamped = hanabi::clamp_split_ratio(nan);
    CHECK(clamped >= hanabi::kSplitMinRatio);
    CHECK(clamped <= hanabi::kSplitMaxRatio);

    s.set_split(true, 5.0f, "t2", "t9", 99);
    CHECK(s.get_split_ratio() == hanabi::kSplitMaxRatio);
    CHECK(s.get_split_focused_pane() == 1);
    s.set_split(true, 0.01f, "t2", "t9", -5);
    CHECK(s.get_split_ratio() == hanabi::kSplitMinRatio);
    CHECK(s.get_split_focused_pane() == 0);

    // A write that changes nothing does not rewrite the file. This one is not
    // hygiene: the ratio is written from a DRAG, and the drag runs sixty times
    // a second over a file that is fully re-serialised on every write.
    s.set_split(true, hanabi::kSplitMinRatio, "t2", "t9");
    CHECK(s.get_split_ratio() == hanabi::kSplitMinRatio);
}

static void test_shortcuts_round_trip_and_reset() {
    std::printf("test_shortcuts_round_trip_and_reset\n");
    isolate_settings();
    auto& s = Settings::get();
    using namespace hanabi::shortcuts;
    using namespace afterhours::keys;

    s.reset_shortcuts();
    const Shortcut custom{
        P, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)};
    CHECK(s.set_shortcut(Command::OpenPalette, custom).ok);
    CHECK(s.get_shortcut(Command::OpenPalette) == custom);
    s.load_save_file();
    CHECK(s.get_shortcut(Command::OpenPalette) == custom);

    const auto before = s.get_shortcut(Command::OpenSettings);
    const auto conflict = s.set_shortcut(Command::OpenSettings, custom);
    CHECK(!conflict.ok);
    CHECK(s.get_shortcut(Command::OpenSettings) == before);

    s.reset_shortcuts();
    s.load_save_file();
    CHECK(s.get_shortcut(Command::OpenPalette) ==
          definition(Command::OpenPalette).shortcut);
}

static void test_a_switched_off_chord_survives_a_reload() {
    std::printf("test_a_switched_off_chord_survives_a_reload\n");
    isolate_settings();
    auto& s = Settings::get();
    using namespace hanabi::shortcuts;

    s.reset_shortcuts();
    CHECK(s.get_shortcut_enabled(Command::ToggleSidebar));
    CHECK(s.get_global_enabled(hanabi::globals::Slot::Palette));
    CHECK(s.shortcuts_are_default());

    s.set_shortcut_enabled(Command::ToggleSidebar, false);
    s.set_global_enabled(hanabi::globals::Slot::Palette, false);
    CHECK(!s.shortcuts_are_default());
    s.load_save_file();
    CHECK(!s.get_shortcut_enabled(Command::ToggleSidebar));
    CHECK(!s.get_global_enabled(hanabi::globals::Slot::Palette));

    // OFF is a flag of its own, never an emptied binding: the chord a switched
    // off command would come back to is still the one it had, and a global
    // that is off is still refused registration rather than registered blank.
    CHECK(s.get_shortcut(Command::ToggleSidebar) ==
          definition(Command::ToggleSidebar).shortcut);
    CHECK(!s.get_shortcut(Command::ToggleSidebar).empty());
    const auto requests = s.get_global_requests();
    CHECK(!requests[hanabi::globals::index(hanabi::globals::Slot::Palette)]
               .enabled);
    CHECK(!requests[hanabi::globals::index(hanabi::globals::Slot::Palette)]
               .shortcut.empty());

    // Restoring defaults switches everything back on, not just the rebinds.
    s.reset_shortcuts();
    s.load_save_file();
    CHECK(s.get_shortcut_enabled(Command::ToggleSidebar));
    CHECK(s.get_global_enabled(hanabi::globals::Slot::Palette));
    CHECK(s.shortcuts_are_default());
}

static void test_font_preferences_round_trip_and_reject_unknown_values() {
    std::printf("test_font_preferences_round_trip_and_reject_unknown_values\n");
    isolate_settings();
    auto& s = Settings::get();
    s.set_font_choice("system");
    const auto familyRevision = s.font_revision();
    CHECK(familyRevision > 0);
    s.set_font_weight("bold");
    CHECK(s.font_revision() > familyRevision);
    s.load_save_file();
    CHECK(s.get_font_choice() == "system");
    CHECK(s.get_font_weight() == "bold");
    s.set_font_choice("untrusted-font-path");
    const auto fallbackFamilyRevision = s.font_revision();
    s.set_font_weight("black");
    CHECK(s.font_revision() > fallbackFamilyRevision);
    CHECK(s.get_font_choice() == "default");
    CHECK(s.get_font_weight() == "regular");
    s.load_save_file();
    CHECK(s.get_font_choice() == "default");
    CHECK(s.get_font_weight() == "regular");
}

static void test_appearance_context_and_chip_defaults_round_trip() {
    std::printf("test_appearance_context_and_chip_defaults_round_trip\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(!s.get_context_detail());
    CHECK(!s.get_disclosure_chips_open());
    s.set_context_detail(true);
    s.set_disclosure_chips_open(true);
    s.load_save_file();
    CHECK(s.get_context_detail());
    CHECK(s.get_disclosure_chips_open());
    s.set_context_detail(false);
    s.load_save_file();
    CHECK(!s.get_context_detail());
    CHECK(s.get_disclosure_chips_open());
    // A per-thread fold choice is a FACT distinct from its value: absent is
    // not "Fold", it is "never chosen" -- the Appearance default's cue.
    CHECK(!s.has_tool_fold("t-never"));
    CHECK(s.get_tool_fold("t-never") == 0);
    s.set_tool_fold("t-chose", 0);
    CHECK(s.has_tool_fold("t-chose"));
    CHECK(s.get_tool_fold("t-chose") == 0);
    // The display modes default to what Hanabi has always drawn, round-trip,
    // and refuse a mode this build doesn't have.
    CHECK(s.get_tool_calls_in_chat() == "show_all");
    CHECK(s.get_response_streaming() == "live");
    CHECK(!s.get_fold_background_updates());
    CHECK(s.get_render_math());
    CHECK(!s.get_open_at_last_message());
    s.set_tool_calls_in_chat("zen");
    s.set_response_streaming("paragraph");
    s.set_fold_background_updates(true);
    s.set_render_math(false);
    s.set_open_at_last_message(true);
    s.load_save_file();
    CHECK(s.get_tool_calls_in_chat() == "zen");
    CHECK(s.get_response_streaming() == "paragraph");
    CHECK(s.get_fold_background_updates());
    CHECK(!s.get_render_math());
    CHECK(s.get_open_at_last_message());
    s.set_tool_calls_in_chat("whisper");
    s.set_response_streaming("sentence");
    CHECK(s.get_tool_calls_in_chat() == "show_all");
    CHECK(s.get_response_streaming() == "live");
}

// The settings file applies once per value. This is the whole precedence
// rule, so it's driven the way a reader lives it: first launch, a change
// in the app, a relaunch with the same file, then an edit to one key.
static void test_an_unchanged_settings_file_cannot_undo_the_app() {
    std::printf("test_an_unchanged_settings_file_cannot_undo_the_app\n");
    isolate_settings();
    auto& s = Settings::get();
    s.set_theme("light");
    s.set_background("smoke");
    s.set_text_scale(1.0);
    s.set_icon_set("normal");
    s.set_session_theme("t-file", "dark");
    s.set_session_theme("t-other", "dark");

    hanabi::appearance_file::Overrides file;
    file.theme = "dark";
    file.background_kind = "shader";
    file.shader_preset = "lava";
    file.text_scale = 0.9;
    file.icon_theme = "faces";
    file.per_thread_themes = {{"t-file", "light"}, {"t-win", "win95+light"}};
    CHECK(s.apply_appearance_file(file));
    CHECK(s.get_theme() == "dark" && s.get_background() == "lava");
    CHECK(std::fabs(s.get_text_scale() - 0.9) < 1e-9);
    CHECK(s.get_icon_set() == "faces");
    CHECK(s.get_session_theme("t-file") == "light");
    CHECK(s.get_session_theme("t-win") == "win95+light");
    CHECK(s.get_session_theme("t-other") == "dark");

    // The reader changes their mind in the app, then relaunches twice:
    // once through the store on disk, once with the unchanged file.
    s.set_theme("light");
    s.set_background("solid");
    s.set_text_scale(1.1);
    s.set_icon_set("normal");
    s.set_session_theme("t-file", "");
    s.set_session_theme("t-win", "dark");
    s.load_save_file();
    CHECK(!s.apply_appearance_file(file));
    CHECK(s.get_theme() == "light" && s.get_background() == "solid");
    CHECK(std::fabs(s.get_text_scale() - 1.1) < 1e-9);
    CHECK(s.get_icon_set() == "normal");
    CHECK(s.get_session_theme("t-file").empty());
    CHECK(s.get_session_theme("t-win") == "dark");

    // Editing one thread applies that thread alone, and editing the
    // preset alone shows the preset even though the backdrop was solid.
    file.per_thread_themes->at("t-file") = "classic+light";
    file.shader_preset = "aurora";
    CHECK(s.apply_appearance_file(file));
    CHECK(s.get_session_theme("t-file") == "classic+light");
    CHECK(s.get_session_theme("t-win") == "dark");
    CHECK(s.get_theme() == "light" && s.get_background() == "aurora");

    // A kind edit wins over the preset it arrived with, and going back
    // to the shader finds the preset the file still names.
    file.background_kind = "photo";
    CHECK(s.apply_appearance_file(file));
    CHECK(s.get_background() == "photo");
    file.background_kind = "shader";
    CHECK(s.apply_appearance_file(file));
    CHECK(s.get_background() == "aurora");

    // Removing a key undoes nothing, and putting it back applies it
    // again, because the record forgot it in between.
    file.theme.reset();
    CHECK(s.apply_appearance_file(file));
    CHECK(s.get_theme() == "light");
    file.theme = "dark";
    CHECK(s.apply_appearance_file(file));
    CHECK(s.get_theme() == "dark");

    // "inherit" is an instruction, not an absence.
    file.per_thread_themes->at("t-file") = "";
    CHECK(s.apply_appearance_file(file));
    CHECK(s.get_session_theme("t-file").empty());

    // An imported layout's stored themes follow the same rule, except
    // where the settings file names the thread: that one is the file's.
    const std::map<std::string, std::string> stored{
        {"t-file", "win95+light"}, {"t-layout", "win95+light"}};
    CHECK(s.apply_imported_thread_themes(stored, file));
    CHECK(s.get_session_theme("t-file").empty());
    CHECK(s.get_session_theme("t-layout") == "win95+light");
    s.set_session_theme("t-layout", "");
    s.load_save_file();
    CHECK(!s.apply_imported_thread_themes(stored, file));
    CHECK(s.get_session_theme("t-layout").empty());
}

static void test_preview_tabs_round_trips() {
    std::printf("test_preview_tabs_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(s.get_preview_tabs());  // the long-standing behaviour
    s.set_preview_tabs(false);
    s.load_save_file();
    CHECK(!s.get_preview_tabs());
    s.set_preview_tabs(true);
    s.load_save_file();
    CHECK(s.get_preview_tabs());
}

static void test_row_marks_round_trip_and_the_age_inherits_timestamps() {
    std::printf("test_row_marks_round_trip_and_the_age_inherits_timestamps\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(s.get_mark_status() && s.get_mark_pin() && s.get_mark_muted_bell() &&
          s.get_mark_archive() && s.get_mark_last_updated() &&
          s.get_mark_subagent_total() && s.get_mark_working_subagents());
    s.set_mark_status(false);
    s.set_mark_pin(false);
    s.set_mark_muted_bell(false);
    s.set_mark_archive(false);
    s.set_mark_last_updated(false);
    s.set_mark_subagent_total(false);
    s.set_mark_working_subagents(false);
    s.load_save_file();
    CHECK(!s.get_mark_status() && !s.get_mark_pin() && !s.get_mark_muted_bell() &&
          !s.get_mark_archive() && !s.get_mark_last_updated() &&
          !s.get_mark_subagent_total() && !s.get_mark_working_subagents());
    // One at a time back on, so a shared slot behind two getters would show.
    s.set_mark_pin(true);
    s.load_save_file();
    CHECK(s.get_mark_pin() && !s.get_mark_status() && !s.get_mark_muted_bell());
    s.set_mark_status(true);
    s.set_mark_muted_bell(true);
    s.set_mark_archive(true);
    s.set_mark_last_updated(true);
    s.set_mark_subagent_total(true);
    s.set_mark_working_subagents(true);

    // A file from before the split: times off, and no mark_last_updated key
    // at all. The age has to stay off, or the split puts back exactly what
    // that reader turned off.
    s.set_show_timestamps(false);
    s.write_save_file();  // the hand edit below starts from the file itself
    {
        std::ifstream in(s.get_settings_path());
        std::string text((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
        const std::size_t at = text.find("\"mark_last_updated\"");
        CHECK(at != std::string::npos);
        const std::size_t line = text.rfind('\n', at) + 1;
        const std::size_t end = text.find('\n', at) + 1;
        text.erase(line, end - line);
        std::ofstream out(s.get_settings_path(), std::ios::trunc);
        out << text;
    }
    s.load_save_file();
    CHECK(!s.get_show_timestamps());
    CHECK(!s.get_mark_last_updated());
    // And the split is real from here: ages on, transcript times still off.
    s.set_mark_last_updated(true);
    s.load_save_file();
    CHECK(s.get_mark_last_updated() && !s.get_show_timestamps());
    s.set_show_timestamps(true);
}

static void test_spotlight_indexing_round_trips() {
    std::printf("test_spotlight_indexing_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(s.get_spotlight_indexing());
    s.set_spotlight_indexing(false);
    s.load_save_file();
    CHECK(!s.get_spotlight_indexing());
    s.set_spotlight_indexing(true);
    s.load_save_file();
    CHECK(s.get_spotlight_indexing());
}

static void test_the_pane_focus_ring_round_trips_and_clamps() {
    std::printf("test_the_pane_focus_ring_round_trips_and_clamps\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(s.get_pane_focus_ring());
    CHECK(s.get_pane_ring_strength() == 100);
    s.set_pane_focus_ring(false);
    s.set_pane_ring_strength(125);
    s.load_save_file();
    CHECK(!s.get_pane_focus_ring());
    CHECK(s.get_pane_ring_strength() == 125);
    // The setter clamps, and so does the loader: a hand-edited file can't
    // draw a ring the token never offered.
    s.set_pane_ring_strength(10000);
    CHECK(s.get_pane_ring_strength() == 150);
    s.write_save_file();  // the hand edit below starts from the file itself
    {
        std::ifstream in(s.get_settings_path());
        std::string text((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
        const std::string from = "\"pane_ring_strength\": 150";
        const std::size_t at = text.find(from);
        CHECK(at != std::string::npos);
        text.replace(at, from.size(), "\"pane_ring_strength\": 3");
        std::ofstream out(s.get_settings_path(), std::ios::trunc);
        out << text;
    }
    s.load_save_file();
    CHECK(s.get_pane_ring_strength() == 50);
    s.set_pane_focus_ring(true);
    s.set_pane_ring_strength(100);
}

static void test_tasks_in_companion_round_trips() {
    std::printf("test_tasks_in_companion_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(s.get_tasks_in_companion());
    s.set_tasks_in_companion(false);
    s.load_save_file();
    CHECK(!s.get_tasks_in_companion());
    s.set_tasks_in_companion(true);
    s.load_save_file();
    CHECK(s.get_tasks_in_companion());
}

static void test_load_earlier_automatically_round_trips() {
    std::printf("test_load_earlier_automatically_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(s.get_load_earlier_automatically());
    s.set_load_earlier_automatically(false);
    s.load_save_file();
    CHECK(!s.get_load_earlier_automatically());
    s.set_load_earlier_automatically(true);
    s.load_save_file();
    CHECK(s.get_load_earlier_automatically());
}

static void test_pin_prompt_at_top_starts_off_and_round_trips() {
    std::printf("test_pin_prompt_at_top_starts_off_and_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(!s.get_pin_prompt_at_top());
    s.set_pin_prompt_at_top(true);
    s.load_save_file();
    CHECK(s.get_pin_prompt_at_top());
    s.set_pin_prompt_at_top(false);
    s.load_save_file();
    CHECK(!s.get_pin_prompt_at_top());
}

static void test_broadcast_mode_starts_off_and_round_trips() {
    std::printf("test_broadcast_mode_starts_off_and_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    CHECK(!s.get_broadcast_mode());
    s.set_broadcast_mode(true);
    s.load_save_file();
    CHECK(s.get_broadcast_mode());
    s.set_broadcast_mode(false);
    s.load_save_file();
    CHECK(!s.get_broadcast_mode());
}

// Every composer chip starts visible, and hiding one survives a reload
// without taking the others with it. An install whose file predates the
// keys gets today's strip.
static void test_composer_chip_choices_round_trip() {
    std::printf("test_composer_chip_choices_round_trip\n");
    isolate_settings();
    auto& s = Settings::get();
    const auto load = [&](const std::string& body) {
        s.write_save_file();  // no pending burst over the hand-written file
        std::ofstream out(s.get_settings_path());
        out << body;
        out.close();
        CHECK(s.load_save_file());
    };
    load(R"({})");
    CHECK(s.get_chip_subagents() && s.get_chip_nodes() && s.get_chip_model());
    CHECK(s.get_chip_context() && s.get_chip_skills() && s.get_chip_changes());
    CHECK(s.get_chip_plan());
    load(R"({"chip_subagents":false,"chip_context":false,"chip_plan":false})");
    CHECK(!s.get_chip_subagents() && s.get_chip_nodes() && s.get_chip_model());
    CHECK(!s.get_chip_context() && s.get_chip_skills() && s.get_chip_changes());
    CHECK(!s.get_chip_plan());
    s.set_chip_subagents(true);
    s.set_chip_nodes(false);
    s.set_chip_model(false);
    s.set_chip_skills(false);
    s.set_chip_changes(false);
    CHECK(s.load_save_file());
    CHECK(s.get_chip_subagents() && !s.get_chip_nodes() && !s.get_chip_model());
    CHECK(!s.get_chip_context() && !s.get_chip_skills() && !s.get_chip_changes());
    CHECK(!s.get_chip_plan());
    load(R"({})");
}


// A row default isn't a seeded set. The reader's answer for a row has to
// survive the default changing under it, in both directions.
static void test_row_defaults_keep_the_readers_own_answers() {
    std::printf("test_row_defaults_keep_the_readers_own_answers\n");
    isolate_settings();
    auto& s = Settings::get();
    const auto load = [&](const std::string& body) {
        s.write_save_file();  // no pending burst over the hand-written file
        std::ofstream out(s.get_settings_path());
        out << body;
        out.close();
        CHECK(s.load_save_file());
    };
    load(R"({})");
    CHECK(!s.get_thinking_open_by_default());
    CHECK(!s.get_deliveries_open_by_default());
    load(R"({"thinking_open_by_default":true})");
    CHECK(s.get_thinking_open_by_default());
    CHECK(!s.get_deliveries_open_by_default());
    s.set_thinking_open_by_default(false);
    s.set_deliveries_open_by_default(true);
    CHECK(s.load_save_file());
    CHECK(!s.get_thinking_open_by_default());
    CHECK(s.get_deliveries_open_by_default());

    hanabi::fold::RowOverrides rows;
    CHECK(!rows.is_open("untouched", false));
    CHECK(rows.is_open("untouched", true));
    rows.record("closed-by-hand", false);
    rows.record("opened-by-hand", true);
    CHECK(!rows.is_open("closed-by-hand", true));
    CHECK(rows.is_open("opened-by-hand", false));
    // Changing one's mind replaces the answer rather than leaving both.
    rows.record("closed-by-hand", true);
    CHECK(rows.is_open("closed-by-hand", false));
    rows.clear();
    CHECK(rows.is_open("closed-by-hand", true));
    CHECK(!rows.is_open("opened-by-hand", false));
    load(R"({})");
}


// Cache counts clamp on the way in from either door, because a hand-edited
// file shouldn't be able to ask for a worker per tab or for no cache at all.
static void test_transcript_cache_counts_round_trip_and_clamp() {
    std::printf("test_transcript_cache_counts_round_trip_and_clamp\n");
    isolate_settings();
    auto& s = Settings::get();
    const auto load = [&](const std::string& body) {
        s.write_save_file();  // no pending burst over the hand-written file
        std::ofstream out(s.get_settings_path());
        out << body;
        out.close();
        CHECK(s.load_save_file());
    };
    load(R"({})");
    CHECK(s.get_transcript_cache_threads() == 5);
    CHECK(s.get_transcript_cache_messages() == 20);
    load(R"({"transcript_cache_threads":0,"transcript_cache_messages":9999})");
    CHECK(s.get_transcript_cache_threads() == 1);
    CHECK(s.get_transcript_cache_messages() == 500);
    s.set_transcript_cache_threads(999);
    s.set_transcript_cache_messages(-2);
    CHECK(s.load_save_file());
    CHECK(s.get_transcript_cache_threads() == 20);
    CHECK(s.get_transcript_cache_messages() == 1);
    s.set_transcript_cache_threads(8);
    s.set_transcript_cache_messages(60);
    CHECK(s.load_save_file());
    CHECK(s.get_transcript_cache_threads() == 8);
    CHECK(s.get_transcript_cache_messages() == 60);
    load(R"({})");
}


// Labs choices live in the experiments map, under the registry's keys.
// Debug reads that map, so the row and the feature can't disagree.
static void test_labs_choices_live_in_the_experiments_map() {
    std::printf("test_labs_choices_live_in_the_experiments_map\n");
    isolate_settings();
    auto& s = Settings::get();
    const auto load = [&](const std::string& body) {
        s.write_save_file();  // no pending burst over the hand-written file
        std::ofstream out(s.get_settings_path());
        out << body;
        out.close();
        CHECK(s.load_save_file());
    };
    load(R"({})");
    CHECK(s.get_node_picker_kinds());
    CHECK(!s.get_element_table_tools());
    CHECK(!s.experiment_choice("nodePickerKinds").has_value());
    load(R"({"experiments":{"nodePickerKinds":false,"elementTableTools":true}})");
    CHECK(!s.get_node_picker_kinds());
    CHECK(s.get_element_table_tools());
    s.set_node_picker_kinds(true);
    s.set_element_table_tools(false);
    CHECK(s.load_save_file());
    CHECK(s.get_node_picker_kinds() && !s.get_element_table_tools());
    CHECK(s.experiment_choice("nodePickerKinds") == std::optional<bool>(true));
    CHECK(s.experiment_choice("elementTableTools") == std::optional<bool>(false));
    load(R"({})");
}

// A pinch works on a fresh install and on one that predates the switches,
// because neither has a choice stored. A stored off still wins, either
// switch arms the machinery, and where the reader was standing comes back
// with the window.
static void test_pane_zoom_switches_and_path_round_trip() {
    std::printf("test_pane_zoom_switches_and_path_round_trip\n");
    isolate_settings();
    auto& s = Settings::get();
    const auto load = [&](const std::string& body) {
        s.write_save_file();  // no pending burst over the hand-written file
        std::ofstream out(s.get_settings_path());
        out << body;
        out.close();
        CHECK(s.load_save_file());
    };
    load(R"({})");
    // No choice stored is exactly what a fresh install and an install from
    // before the feature both look like, and the pinch answers in both.
    // The double-click keeps its own off default.
    CHECK(s.get_pinch_pane_zoom() && !s.get_double_click_tab_handle_zoom());
    CHECK(s.pane_zoom_enabled());
    CHECK(!s.experiment_choice("pinchPaneZoom").has_value());
    // Turning it off is a choice the default must not talk over, including
    // on the next launch.
    s.set_pinch_pane_zoom(false);
    CHECK(!s.pane_zoom_enabled());
    CHECK(s.load_save_file());
    CHECK(!s.get_pinch_pane_zoom() && !s.pane_zoom_enabled());
    s.set_double_click_tab_handle_zoom(true);
    CHECK(s.pane_zoom_enabled() && !s.get_pinch_pane_zoom());
    s.set_pane_zoom_path("w1\x1fg1\x1fp4");
    CHECK(s.load_save_file());
    CHECK(s.get_double_click_tab_handle_zoom());
    CHECK(s.get_pane_zoom_path() == "w1\x1fg1\x1fp4");
    s.set_double_click_tab_handle_zoom(false);
    s.set_pinch_pane_zoom(true);
    CHECK(s.load_save_file());
    CHECK(s.pane_zoom_enabled());
    CHECK(s.experiment_choice("pinchPaneZoom") == std::optional<bool>(true));
    load(R"({})");
}

// One burst, one write, and the write carries the final state. The file
// is also never read stale: a reload, a preview and an export all flush
// first, while undoing an import is the one door that replaces a pending
// burst on purpose.
static void test_a_burst_of_settings_changes_writes_the_file_once() {
    std::printf("test_a_burst_of_settings_changes_writes_the_file_once\n");
    isolate_settings();
    auto& s = Settings::get();
    s.write_save_file();
    { std::ofstream out(s.get_settings_path()); out << "{}"; }
    CHECK(s.load_save_file());
    const auto file_text = [&] {
        std::ifstream in(s.get_settings_path());
        return std::string((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    };
    const std::uint64_t writes = s.settings_file_writes();
    for (int i = 0; i < 100; ++i) {
        s.set_show_timestamps(i % 2 == 0);
        s.set_pane_ring_strength(50 + i);
        s.set_yap_level(i % 3);
    }
    s.set_show_timestamps(false);
    s.set_pane_ring_strength(125);
    s.set_yap_level(1);
    CHECK(s.settings_save_pending());
    CHECK(s.settings_file_writes() == writes);
    CHECK(file_text() == "{}");
    const auto now = std::chrono::steady_clock::now();
    s.drive_settings_save_at(now);  // the burst hasn't been quiet yet
    CHECK(s.settings_save_pending());
    CHECK(s.settings_file_writes() == writes);
    s.drive_settings_save_at(now + Settings::kSaveDelay +
                             std::chrono::milliseconds(50));
    CHECK(!s.settings_save_pending());
    CHECK(s.settings_file_writes() == writes + 1);
    const std::string disk = file_text();
    CHECK(disk.find("\"show_timestamps\": false") != std::string::npos);
    CHECK(disk.find("\"pane_ring_strength\": 125") != std::string::npos);
    CHECK(disk.find("\"yap_level\": 1") != std::string::npos);
    // A burst that never goes quiet still lands: the oldest unsaved
    // change bounds the deadline however fresh the newest one is.
    CHECK(Settings::save_due_after(now, now) == now + Settings::kSaveDelay);
    CHECK(Settings::save_due_after(now, now + std::chrono::milliseconds(900)) ==
          now + Settings::kSaveMaxDelay);

    // Read-through: a reload sees the pending choice, not the file the
    // deadline hadn't reached yet.
    s.set_yap_level(2);
    CHECK(s.load_save_file());
    CHECK(s.get_yap_level() == 2);
    CHECK(!s.settings_save_pending());

    // A preview compares against the pending choice too, and an export
    // carries it.
    const std::filesystem::path dir =
        std::filesystem::path(s.get_settings_path()).parent_path();
    const std::string incoming = (dir / "incoming.json").string();
    { std::ofstream out(incoming); out << R"({"yap_level":0})"; }
    s.set_yap_level(1);
    const auto preview = s.import_preview(incoming);
    CHECK(preview.error.empty());
    CHECK(preview.changes.size() == 1 &&
          preview.changes[0].find("yap_level: 1") == 0);
    s.set_yap_level(2);
    const std::string exported = (dir / "exported.json").string();
    CHECK(s.export_to(exported));
    {
        std::ifstream in(exported);
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        CHECK(text.find("\"yap_level\": 2") != std::string::npos);
    }

    // Undo is the exception that has to stay one. It puts the kept copy
    // over the file, so flushing a pending change on the way in would
    // restore exactly what the reader undid.
    CHECK(s.import_from(incoming).empty());
    CHECK(s.get_yap_level() == 0);
    s.set_yap_level(1);
    CHECK(s.settings_save_pending());
    CHECK(s.undo_import().empty());
    CHECK(s.get_yap_level() == 2);
    CHECK(!s.settings_save_pending());

    // A write that can't land keeps the save pending and retries on its
    // own clock, rather than serialising the file every frame or losing
    // the choice quietly.
    namespace fs = std::filesystem;
    const std::uint64_t beforeFailure = s.settings_file_writes();
    fs::permissions(dir, fs::perms::owner_read | fs::perms::owner_exec);
    s.set_yap_level(0);
    const auto failedAt = std::chrono::steady_clock::now() +
                          std::chrono::seconds(2);
    s.drive_settings_save_at(failedAt);
    CHECK(s.settings_save_pending());
    CHECK(s.settings_file_writes() == beforeFailure);
    CHECK(!s.load_save_file());  // stale disk must not win over memory
    CHECK(s.get_yap_level() == 0);
    fs::permissions(dir, fs::perms::owner_all);
    // The refused reload tried again on the real clock, so the retry
    // deadline runs from there.
    const auto retriedAt = std::chrono::steady_clock::now();
    s.drive_settings_save_at(retriedAt + std::chrono::milliseconds(100));
    CHECK(s.settings_save_pending());  // the retry deadline holds
    s.drive_settings_save_at(retriedAt + Settings::kSaveRetryDelay +
                             std::chrono::seconds(1));
    CHECK(!s.settings_save_pending());
    CHECK(s.settings_file_writes() == beforeFailure + 1);
    CHECK(file_text().find("\"yap_level\": 0") != std::string::npos);
    { std::ofstream out(s.get_settings_path()); out << "{}"; }
    CHECK(s.load_save_file());
}

// The index ceiling defaults to the one the index always had, the
// choices round-trip, and a number nobody offered doesn't invent one.
static void test_message_index_size_round_trips() {
    std::printf("test_message_index_size_round_trips\n");
    isolate_settings();
    auto& s = Settings::get();
    const auto load = [&](const std::string& body) {
        s.write_save_file();  // no pending burst over the hand-written file
        std::ofstream out(s.get_settings_path());
        out << body;
        out.close();
        CHECK(s.load_save_file());
    };
    load(R"({})");
    CHECK(s.get_message_index_bytes() == 96ull * 1024 * 1024);
    for (const std::uint64_t choice : hanabi::message_index_limits::kChoices) {
        s.set_message_index_bytes(choice);
        CHECK(s.load_save_file());
        CHECK(s.get_message_index_bytes() == choice);
    }
    load(R"({"message_index_bytes":12345})");
    CHECK(s.get_message_index_bytes() == 96ull * 1024 * 1024);
    load(R"({})");
}

// --- The settings chassis ---------------------------------------------------

static void chassis_load(Settings& s, const std::string& body, bool ok = true) {
    s.write_save_file();  // no pending burst over the hand-written file
    std::ofstream out(s.get_settings_path());
    out << body;
    out.close();
    CHECK(s.load_save_file() == ok);
}

static bool dropped(Settings& s, const std::string& key) {
    for (const auto& d : s.dropped_keys())
        if (d.key == key) return true;
    return false;
}

// One bad value used to cost every setting the loader hadn't reached yet,
// because nlohmann throws on a wrong type and the catch wrapped the whole
// file. Text scale sits early; the reply length, the templates and the
// read positions all sit after it.
static void test_one_bad_key_drops_only_itself() {
    std::printf("test_one_bad_key_drops_only_itself\n");
    isolate_settings();
    auto& s = Settings::get();
    chassis_load(s, R"({"text_scale": 1.0})");
    chassis_load(s, R"({
        "theme": "light",
        "text_scale": "enormous",
        "yap_level": 1,
        "experiments": {"nodePickerKinds": false, "pinchPaneZoom": "yes"},
        "composer_templates": [{"name": 7, "text": "x"},
                               {"name": "standup", "text": "What moved?"}],
        "open_tabs": "t1",
        "last_read": {"t1": 1234},
        "a_future_builds_key": {"kept": [1, 2]}
    })");
    CHECK(s.get_theme() == "light");
    CHECK(s.get_text_scale() == 1.0);
    CHECK(s.get_yap_level() == 1);
    CHECK(!s.get_node_picker_kinds());
    CHECK(s.get_pinch_pane_zoom());  // its own default, not the typo
    CHECK(s.get_templates().size() == 1);
    CHECK(s.get_last_read("t1") == 1234);
    CHECK(dropped(s, "text_scale"));
    CHECK(dropped(s, "experiments.pinchPaneZoom"));
    CHECK(dropped(s, "composer_templates"));
    CHECK(dropped(s, "open_tabs"));
    // No dropped sentence carries a value somebody might paste anywhere.
    for (const auto& d : s.dropped_keys())
        CHECK(d.problem.find("enormous") == std::string::npos);
    // A key from a newer build rides through a save here, whole.
    CHECK(s.unknown_keys().size() == 1);
    s.write_save_file();
    std::ifstream in(s.get_settings_path());
    const std::string bytes((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    CHECK(bytes.find("a_future_builds_key") != std::string::npos);
    CHECK(bytes.find("\"kept\"") != std::string::npos);
    // Syntax is different: nothing applies, and the refusal is named.
    chassis_load(s, "{ not json", false);
    CHECK(s.get_theme() == "light");
    CHECK(!s.settings_load_problem().empty());
    chassis_load(s, R"({})");
    CHECK(s.settings_load_problem().empty());
    CHECK(s.dropped_keys().empty());
}

static void test_a_row_resets_without_touching_its_neighbours() {
    std::printf("test_a_row_resets_without_touching_its_neighbours\n");
    isolate_settings();
    auto& s = Settings::get();
    chassis_load(s, R"({
        "theme": "light", "text_scale": 1.2, "yap_level": 1,
        "experiments": {"nodePickerKinds": false, "pinchPaneZoom": false},
        "last_read": {"t1": 1234},
        "a_future_builds_key": true
    })");
    CHECK(s.row_changed("text_size"));
    CHECK(s.row_changed("palette"));
    CHECK(s.reset_row("text_size"));
    CHECK(s.get_text_scale() == 1.0);
    CHECK(!s.row_changed("text_size"));
    CHECK(s.get_theme() == "light");
    CHECK(s.get_yap_level() == 1);
    CHECK(s.get_last_read("t1") == 1234);
    CHECK(s.unknown_keys().size() == 1);
    // One switch inside the experiments map, not the map.
    CHECK(s.reset_row("node_picker_kinds"));
    CHECK(s.get_node_picker_kinds());
    CHECK(!s.get_pinch_pane_zoom());
    // Choosing a default on purpose isn't a change to reset.
    chassis_load(s, R"({"experiments": {"pinchPaneZoom": true},
                        "transcript_width_choice": "fit"})");
    CHECK(!s.row_changed("pinch_pane_zoom"));
    CHECK(!s.row_changed("transcript_width"));
    // The reader's own templates aren't a preference one button clears.
    CHECK(!s.reset_row("templates"));
    CHECK(!s.reset_row("no_such_row"));
}

static void test_applying_a_row_clears_thread_overrides_only() {
    std::printf("test_applying_a_row_clears_thread_overrides_only\n");
    isolate_settings();
    auto& s = Settings::get();
    chassis_load(s, R"({
        "theme": "light", "notification_sound": false,
        "auto_settle_idle": true,
        "session_theme": {"t1": "dracula+dark", "t2": "light"},
        "sound_override": {"t1": 1, "t2": 2},
        "thread_settlement": {"t1": {"settled_at": 10, "auto_opt_out": true},
                              "t2": {"auto_opt_out": true}}
    })");
    CHECK(s.row_override_count("palette") == 2);
    CHECK(s.row_override_count("notify_sound") == 2);
    CHECK(s.row_override_count("auto_settle_idle") == 2);
    // Applying keeps the row's value; only the threads' choices go.
    CHECK(s.apply_row_to_all_threads("notify_sound"));
    CHECK(!s.get_notification_sound());
    CHECK(s.row_override_count("notify_sound") == 0);
    CHECK(!s.apply_row_to_all_threads("notify_sound"));
    CHECK(s.apply_row_to_all_threads("auto_settle_idle"));
    CHECK(s.settlement_record("t1").settled_at == 10);
    CHECK(!s.settlement_record("t1").auto_opt_out);
    CHECK(s.settlement_record("t2").empty());
    // Reset all: the default returns and the thread themes go with it.
    CHECK(s.reset_row("palette"));
    CHECK(s.get_theme() == "dark");
    CHECK(s.row_override_count("palette") == 0);
    chassis_load(s, R"({})");
}


int main() {
    std::printf("=== test_settings ===\n");
    test_only_a_fresh_install_has_not_seen_the_welcome();
    test_settings_path_stays_inside_the_sandbox();
    test_wired_controls_change_value();
    test_mock_settings_write();
    test_settings_write_config_gate();
    test_shelf_fold_round_trips();
    test_transcript_width_default_and_choice();
    test_visual_migration_moves_old_defaults_once();
    test_confirm_quit_round_trips();
    test_preview_tabs_round_trips();
    test_row_marks_round_trip_and_the_age_inherits_timestamps();
    test_spotlight_indexing_round_trips();
    test_the_pane_focus_ring_round_trips_and_clamps();
    test_tasks_in_companion_round_trips();
    test_load_earlier_automatically_round_trips();
    test_pin_prompt_at_top_starts_off_and_round_trips();
    test_broadcast_mode_starts_off_and_round_trips();
    test_text_scale_round_trips();
    test_an_unchanged_settings_file_cannot_undo_the_app();
    test_line_spacing_round_trips();
    test_effort_round_trips();
    test_send_key_round_trips();
    test_shortcuts_round_trip_and_reset();
    test_a_switched_off_chord_survives_a_reload();
    test_quiet_hours_window();
    test_quiet_hours_persist();
    test_blocked_acknowledgement_round_trips();
    test_archive_overlay_round_trips();
    test_settlement_round_trips_and_the_rule_starts_off();
    test_mute_round_trips();
    test_per_thread_sound_round_trips();
    test_starred_turns_round_trip();
    test_group_by_node_survives_the_setter_and_the_file();
    test_finished_subagents_round_trips();
    test_subagent_sidebar_toggle_round_trips();
    test_font_preferences_round_trip_and_reject_unknown_values();
    test_appearance_context_and_chip_defaults_round_trip();
    test_tabs_and_pins_round_trip();
    test_tab_layout_round_trips_and_ignores_what_is_not_an_object();
    test_composer_chip_choices_round_trip();
    test_row_defaults_keep_the_readers_own_answers();
    test_transcript_cache_counts_round_trip_and_clamp();
    test_labs_choices_live_in_the_experiments_map();
    test_pane_zoom_switches_and_path_round_trip();
    test_a_burst_of_settings_changes_writes_the_file_once();
    test_message_index_size_round_trips();
    test_one_bad_key_drops_only_itself();
    test_a_row_resets_without_touching_its_neighbours();
    test_applying_a_row_clears_thread_overrides_only();
    // Last: it writes five thousand entries and reloads the file, so anything
    // after it would be asserting against a settings file this test authored.
    test_last_read_is_bounded();
    test_split_round_trips_and_clamps();
    test_legacy_split_focus_inference();

    test_star_and_mute_index_agrees_with_the_stored_list();

    if (g_failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", g_failures);
    return 1;
}
