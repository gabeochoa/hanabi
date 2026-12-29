// native_extras.h
// C API for the remaining native macOS integrations that extend Phase G
// beyond the menu-bar extra (menubar.h). Implemented in native_extras.mm
// (Obj-C++). The C++ app calls these from main.cpp; every AppKit / Carbon /
// UserNotifications type lives entirely behind this extern "C" seam, mirroring
// menubar.h and metal_activate_app() in sokol_impl.mm. No Obj-C type ever
// crosses into the C++ core.
//
// Three features live here:
//
//   1. Focus-gated hotkey. A chord (Cmd+Shift+N) that raises hanabi (and starts
//      a new task) — registered via Carbon RegisterEventHotKey ONLY while
//      hanabi is the frontmost app. Because RegisterEventHotKey consumes a
//      chord system-wide for the process lifetime, and Cmd+Shift+N is also
//      Chrome's "New Incognito Window", a permanent global registration would
//      steal it from every other app. So native_extras.mm observes
//      NSApplication become/resign-active and registers the hotkey on focus,
//      unregisters on blur — the chord works in hanabi and passes through to
//      whatever app is focused otherwise. See the CHOSEN CHORD note below.
//
//   2. Native notification. Posts a macOS notification when the "blocked on
//      you" count newly increases. The bundled app uses
//      UNUserNotificationCenter, requests permission on its first windowed run,
//      and routes a click back to the notification's thread.
//
//   3b. Image attachments (section 6 below). Pasting or dropping an image is
//      an AppKit fact — NSPasteboard holds the pixels, NSDraggingDestination
//      delivers the file — so both arrive through this seam as a PATH the
//      immediate-mode core can hold in app state and draw from.
//
//   3. Spotlight catalog sync. The bundled app indexes the current bounded
//      session catalog by title and date, with a hanabi:// deep link, and
//      never a preview. It updates changed rows and removes identifiers
//      that left the catalog, which is also what retracts what an older
//      build indexed. The bare developer executable stays a safe no-op.
//
// -------------------------------------------------------------------------
// CHOSEN GLOBAL HOTKEY CHORD:  Cmd + Shift + N
//   Cmd(⌘) + Shift(⇧) + N — "N" for "new". Brings hanabi to the front and
//   starts a new task. Chosen over Cmd+Shift+Space (which collides with
//   several launchers/input-source switchers on many setups). Registered ONLY
//   on the windowed run path; the headless --screenshot path never installs
//   it, so no global listener lingers after a capture.
// -------------------------------------------------------------------------
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// ---- 1. Global hotkey ------------------------------------------------------

// Register the system-wide hotkeys (Cmd+Shift+N new task, Cmd+Shift+K
// palette). Idempotent — safe to call
// more than once (only the first call installs). Must run on the main thread
// after NSApp exists. NEVER call from the headless path: it installs a
// process-lifetime Carbon event handler + a global hotkey registration.
void native_hotkey_install(void);

// Ask for a new pair of desktop-global chords. Returns true when every ENABLED
// slot is actually registered with the system; false means at least one chord
// was refused (another app owns it) and the caller should put its previous,
// working binding back. Safe to call while the app is not frontmost: the
// request is stored and applied the next time the chords are registered.
struct GlobalHotkeyRequest {
    int key = 0;
    unsigned char modifiers = 0;
    bool enabled = true;
};
bool native_set_global_hotkeys(GlobalHotkeyRequest new_task,
                               GlobalHotkeyRequest palette);

// One-shot: returns true exactly once per hotkey press, then clears. Polled by
// the C++ frame loop, which then runs the existing activate + new-task path.
bool native_hotkey_take_triggered(void);

// The same, for Cmd+Shift+K: bring hanabi forward and open the command
// palette. Registered and unregistered with the chord above, so an unfocused
// hanabi never swallows a chord another app owns.
bool native_palette_hotkey_take_triggered(void);

// Test seam for the registration shell. Once begun, NO Carbon registration is
// made, so a test never takes a chord off the whole desktop. The mask's bit 0
// is new task, bit 1 is the palette.
void native_hotkey_test_begin(void);
void native_hotkey_test_set_active(bool active);
unsigned native_hotkey_test_registered_mask(void);

// ---- 1b. Screenshot to composer (Issues iss-xxxx; ui/screen_capture.h) -------
// Ctrl+Shift+4, held ONLY while switched on -- and, unlike the chords above,
// held while Hanabi is in the background too: photographing the window in
// front of you is the point. Off by default. The press records the app that
// was frontmost AT THAT INSTANT (before anything activates) and sets a
// one-shot the frame loop drains.
void native_capture_hotkey_set(bool enabled);
struct NativeCaptureRequest {
    int pid = -1;
    char app[128] = {};
};
bool native_capture_take_triggered(NativeCaptureRequest* out);
// Test seam: a press as the chord would make it.
void native_capture_test_press(int pid, const char* app);
// Photograph the largest on-screen ordinary window of `pid` into a PNG at
// `out`. Blocking (ScreenCaptureKit's callbacks are waited for): call it off
// the main thread. Returns 0 on success, else 1 + the screen_capture::Failure
// (detail in `err`). Asks macOS for Screen Recording when it is not granted
// (which registers the app in the pane; it cannot prompt). Refuses a frame of
// one colour. On success `frame` (when given) holds the photographed
// window's screen rect, which is how the app-text walk finds the same
// window rather than whichever one is focused by then.
// HANABI_TEST_CAPTURE=<png>|denied|nowindow|blank|fail replaces the
// capture in scripts (never touches the window server or TCC).
int native_capture_window(int pid, const char* out, char* err, int errcap,
                          int* frame);
// The photographed window's own text (ui/screen_capture.h): walk the
// accessibility tree of the window of `pid` that sits at `frame` (x, y, w, h
// in screen points, as native_capture_window reported it; zeros pick the
// largest, the capture's own rule), and write the formatted file to `out`.
// Blocking, like the capture: call it off the main thread, and before
// anything activates Hanabi. Returns 0 on success, 1 when this process isn't
// trusted for Accessibility, 2 when the app exposes no matching window, 3
// for anything else (detail in `err`). A process may always read its own
// tree, which is how the tests exercise the real walk on a Mac that hasn't
// granted anything. HANABI_TEST_CAPTURE_TEXT=<txt>|denied|none replaces the
// walk in scripts, beside HANABI_TEST_CAPTURE.
int native_capture_app_text(int pid, const char* app, const int* frame,
                            const char* out, char* err, int errcap);
// Open System Settings at the exact pane -- Privacy & Security > Screen
// Recording, or > Accessibility -- not at its front door (a real press only;
// never from a script).
void native_open_screen_recording_settings(void);
void native_open_accessibility_settings(void);

// ---- 2. Native notification ------------------------------------------------

// Installs the UNUserNotificationCenter delegate and requests alert/sound
// authorization once for a windowed bundled launch. A bare developer executable
// remains a no-op. The headless paths never call this function.
void native_notifications_start(void);

// What macOS has allowed, for Settings > Permissions. Neither probe asks:
// a pane that raises a system prompt merely by being opened would spend
// the one prompt macOS offers on a reader who only came to look. Granting
// is the button beside the row. 0 unknown, 1 allowed, 2 not allowed,
// 3 not asked yet, 4 this copy cannot hold a grant (unbundled).
int native_permission_notifications(void);
int native_permission_screen_recording(void);
int native_permission_accessibility(void);
void native_open_notifications_settings(void);

// The login item, read from macOS rather than from a stored switch:
// 0 this copy can't hold one (unbundled), 1 off, 2 on, 3 macOS wants
// the reader's approval in Login Items. Setting it registers or
// unregisters the main app and answers whether macOS took the change,
// so the switch never claims a state the system refused.
// HANABI_TEST_LOGIN_ITEM=off|on|approval replaces the system in scripts,
// which must never register a test process to open at login.
int native_login_item_status(void);
bool native_login_item_set(bool on);
void native_open_login_items_settings(void);

// Queues one banner, already batched by util/notify_events.h. Banners that
// arrive before the authorization answer wait in a queue, in order, instead
// of the last one replacing the rest. `category` is the kind's own category
// (children apart), every session category carries a Reply text field that
// does not bring the app forward, and a tap queues the first thread plus up
// to three behind it through native_take_open_thread(). HANABI_NOTIFY_LOG
// names a file banners append to instead, which is how a probe proves the
// decision with no notification centre.
// A sound with no banner: the run-finished cue. Separate from native_notify's
// `sound` flag because that one rides a notification, and this one exists
// precisely for the reader who has banners switched off.
//
// HANABI_CHIME_LOG names a file the cue appends to instead of playing, which
// is how a headless test proves the cue/no-cue decision without a speaker.
void native_play_chime(void);
void native_play_tone(const char* name, const double* hz, const double* seconds, int count);

void native_notify(const char* title, const char* body, const char* thread_id,
                   bool sound);
struct NativeBanner {
    const char* title = nullptr;
    const char* subtitle = nullptr;
    const char* category = nullptr;
    const char* const* ids = nullptr;
    int id_count = 0;
    bool sound = false;
};
void native_notify_banner(const NativeBanner* banner);
// A reply typed into a banner, in the order readers sent them. The frame
// loop sends it through the ordinary send path; nothing here activates the
// app, which is the point of answering from the banner.
bool native_take_notification_reply(char* id, int id_cap, char* text, int text_cap);

// Spoken alerts through the Mac's own voice, and the Focus answer behind
// them: 0 off, 1 a Focus is on, 2 unknowable (never asked, refused, or a
// copy that cannot hold the grant). Turning speech on is what asks.
// HANABI_SPEECH_LOG captures utterances instead of speaking them.
void native_speak_alert(const char* text);
int native_focus_state(void);
void native_request_focus_permission(void);
// The Dock badge, repainted whenever the caller says so rather than at the
// next poll: a count, or 0 and below for no badge.
void native_set_dock_badge(int count);
// A synthesised loop while a run works. Idempotent both ways; the caller
// decides foreground and focused, this only makes the sound.
void native_set_run_music(bool on);

// ---- 3. Spotlight ----------------------------------------------------------

typedef struct NativeSpotlightItem {
    const char* id;
    const char* title;
    long long updated_at;  // unix seconds; drawn as the result's date
    const char* url;
} NativeSpotlightItem;

// Reconciles the app's complete bounded catalog, plus the standing
// new-conversation result. Existing identifiers update in place, missing
// identifiers are deleted, and no network is touched. A bare developer
// executable remains a no-op.
void native_spotlight_sync(const NativeSpotlightItem* items, int count);

// Where the last sync stands: 0 idle, 1 not bundled, 2 indexing, 3 ready,
// 4 refused, 5 refused for good (Spotlight's own "never" answers). The
// frame loop's retry gate reads this, because a retraction that was refused
// is still owed.
int native_spotlight_state(void);

// Retract everything this app indexed, standing result included.
void native_spotlight_clear(void);

// Copies a one-line bundle / notification / Spotlight status into `out`.
void native_integration_status(char* out, int cap);

// Test-only process-local seam for the notification click route. It performs no
// AppKit, notification, network, or filesystem work.
void native_simulate_notification_click(const char* thread_id);
void native_simulate_notification_tap(const char* const* ids, int count);
void native_simulate_notification_reply(const char* thread_id, const char* text);
void native_simulate_open_url(const char* url);

// ---- 4. Spotlight deep-link (open a thread from a tapped result) -----------

// Install the URL / Apple-event handler so a `hanabi://thread/<id>` open —
// e.g. from tapping a CoreSpotlight result whose contentURL uses that scheme —
// is captured. Idempotent; main-thread + NSApp required; windowed path only.
void native_openurl_install(void);

// One-shot: if a `hanabi://thread/<id>` open arrived since the last call,
// writes the thread id into `out` (UTF-8, NUL-terminated, up to cap-1 bytes)
// and returns true, then clears. Returns false (leaving out untouched) when
// nothing is pending. Polled by the C++ frame loop, which then sets
// AppComponent::requestOpenTab to open + navigate to the thread.
bool native_take_open_thread(char* out, int cap);

// The settings half of the same scheme: <scheme>://settings/<pane-slug>.
// A slug this build does not know still opens Settings, on the pane the
// reader was last on, rather than doing nothing.
bool native_take_open_settings(char* out, int cap);

// The standing Spotlight result's half: <scheme>://new starts a conversation.
bool native_take_open_new(void);

// ---- 6. Attachments: clipboard paste + file drop ---------------------------
//
// Both answer with a filesystem path. Image paths feed the thumbnail cache;
// every supported path feeds the production attachment encoder. Raw clipboard
// pixels are written to a PNG before crossing this seam.
//
// The two halves poll differently, and deliberately:
//   * A PASTE is a pull. The chord (Cmd+V) is a C++ key read, and the
//     pasteboard can be asked what it holds at that instant, so there is
//     nothing to latch — native_take_clipboard_image() answers the question
//     the keystroke asked.
//   * A DROP is a push. AppKit delivers it whenever the user lets go of the
//     mouse, so the .mm latches the path and the frame loop drains it, exactly
//     as the hotkey and the deep-link do.

// True when the clipboard holds an image RIGHT NOW: writes a path to it into
// `out` (UTF-8, NUL-terminated, up to cap-1 bytes) and returns true, else
// returns false leaving `out` untouched. Copied-in-Finder image FILES answer
// with their own path; raw image data (a screenshot, an image copied from a
// browser) is written to a temp PNG that outlives the call. Safe to call every
// frame, but the caller should only ask on the paste chord — reading the
// pasteboard allocates.
bool native_take_clipboard_image(char* out, int cap);
const char* native_take_clipboard_image_refusal(void);

// Register the app's Metal content view as the one drag destination: file
// URLs of every kind, plus raw image data. Idempotent; main thread, so the
// frame loop installs it on the first windowed frame alongside the hotkey.
// NEVER call from the headless path. A no-op until the Metal window exists --
// call again next frame, because install searches every window rather than
// giving up on whichever one happened to be main first.
void native_filedrop_install(void);

// Where a drop let go, in content-view points with a top-left origin -- the
// space the UI lays out in. `has_location` is false for the picker and the
// test seam's bare form, which have no pointer to report.
struct NativeDropPoint {
    float x = 0.0f;
    float y = 0.0f;
    bool has_location = false;
};

// One-shot: if a file was dropped on the window since the last call, writes
// its path into `out` (UTF-8, NUL-terminated, up to cap-1 bytes), fills
// `where` when the caller wants it, and returns true. Returns false when
// nothing is pending. Every dropped file arrives, supported or not: saying
// why a file can't go is the composer's job, and it can only do that for a
// file AppKit was allowed to deliver. Drops arrive one path per call -- a
// multi-file drop queues them in order, so a caller that keeps asking until
// it answers false drains the whole drop.
bool native_dropped_image_pending(void);
bool native_take_dropped_image(char* out, int cap);
bool native_take_dropped_file(char* out, int cap, NativeDropPoint* where);

// A drag currently over the window, for the highlight the pane under it draws.
// `supported` says whether anything in it could stage; the highlight can be
// honest about a drag that will only earn a refusal notice.
struct NativeDropHover {
    bool active = false;
    float x = 0.0f;
    float y = 0.0f;
    bool supported = false;
    int count = 0;
};
void native_file_drop_hover(NativeDropHover* out);
// True once after the hover or the queue changes, so an idle frame loop wakes
// for a drag entering, moving, leaving or landing -- and for nothing else.
bool native_file_drop_activity(void);

// TEST SEAMS. Push into the same queue and hover a real AppKit drop feeds, so
// the frame-loop drain and everything downstream can be exercised without a
// hand on a mouse. They do NOT simulate AppKit's delivery; that half is
// tests/unit/test_file_drop_bridge.mm, against sokol's real classes.
void native_simulate_file_drop(const char* path);
void native_simulate_file_drop_at(const char* path, float x, float y);
void native_simulate_file_drop_hover(float x, float y, bool active);
int native_pick_attachments(void);
// ---- 6. Native file picker (NSOpenPanel) -----------------------------------
//
// One modal ask: "which folder?". Blocks until the user answers — the frame
// loop stops for as long as the panel is up, which is what a modal panel means
// and what every native app does with one. Main thread only; NEVER call from
// the headless path (nothing would be there to dismiss it).
//
// Directories here, for where the owned Markdown export writes. The FILE half
// (native_pick_file, below) answers an agent's file question: the bytes ride
// the resolve inline under a client-minted id (api/ask_file.h).
//
// `prompt` is the panel's action-button text ("Choose"), or null for the
// system default. Returns true and writes the chosen absolute path into `out`
// (UTF-8, NUL-terminated, up to cap-1 bytes); returns false when the user
// cancels, leaving `out` untouched.
bool native_pick_directory(const char* prompt, char* out, int cap);
// One FILE, for an agent's file question (api/ask_file.h): the same modal
// contract as native_pick_directory. Never from the headless path.
bool native_pick_file(const char* prompt, char* out, int cap);
// Where a file should go (NSSavePanel), with the name already filled in.
// The same modal contract as the pickers above. The panel owns the
// overwrite question, which is why a caller must not ask it again.
bool native_save_file(const char* suggested_name, char* out, int cap);
// Burn markup strokes (ui/image_markup.h) into the picture at `src` and write
// the result as a PNG at `out` (Issues iss-xxxx). `strokes` is 5 floats per
// stroke -- tool (0 arrow, 1 box), start x, y, end x, y -- in the image's own
// pixels, origin top-left. At full pixel resolution. False when the picture
// cannot be read or the PNG cannot be written.
bool native_flatten_markup(const char* src, const float* strokes, int count, const char* out);
// The same, with redactions (tool 2, a solid black block) and an optional crop
// (crop[4] = x, y, w, h in image pixels, top-left origin; null for none): the
// marks are burned in at full resolution, then only the crop is kept. With a
// crop and no strokes it still writes (a crop alone is a change).
bool native_flatten_markup_cropped(const char* src, const float* strokes, int count,
                                   const float* crop, const char* out);

// One audio clip at a time through AVAudioPlayer (ui/audio_player.h; Issues
// iss-xxxx). play resumes a paused clip at its place, or loads a different one
// from the start (stopping the first). native_audio_probe reads a file's
// duration without playing it (0 when AVFoundation cannot read it).
struct NativeAudioState {
    char path[1024];
    bool playing;
    double position;
    double duration;
};
bool native_audio_play(const char* path);
void native_audio_pause(void);
void native_audio_stop(void);
void native_audio_state(NativeAudioState* out);
double native_audio_probe(const char* path);
// ---- 4b. Open a URL in the user's browser ----------------------------------

// Hand `url` (UTF-8, http/https) to the system's default handler. Used by the
// transcript when a work-tracker id is clicked. No-op on a null/empty string
// or a scheme this does not recognise. NEVER call it from the headless
// capture or the scripted-UI harness — a render with nobody in front of it has
// no browser to give (hanabi::links::headless() gates that call site).
void native_open_url(const char* url);

// ---- 4c. Media exits: open, reveal, copy, download, drag out ---------------
//
// The transcript's pictures and files leave through AppKit, because Finder
// and the pasteboard are AppKit facts. Paths here are always ones the app
// itself resolved (a local attachment, a cache entry, a markdown picture
// on this Mac); a path that arrived as message text never reaches these
// calls as anything but a picture the client already drew.
//
// The copies go to the same pasteboard a paste reads, which the scripted
// runner names privately per script, so a script can read back exactly
// what a reader would paste without taking their clipboard away.

// Hand a local file to the system, or show it selected in Finder.
bool native_open_path(const char* path);
bool native_reveal_path(const char* path);
// Copy File pastes the file itself; Copy Image pastes the pixels, with the
// file riding along for destinations that would rather have it.
bool native_copy_file(const char* path);
bool native_copy_image(const char* path);
// What the pasteboard the copies used now holds, for scripts: the file
// path it carries (empty when it carries none) and whether it holds image
// data. Never reads the reader's clipboard unless the copies would have
// written there, which in a script they don't.
bool native_pasteboard_probe(char* out, int cap, bool* has_image);
// One http(s) download, streamed to `dest` by the system. Ephemeral and
// credential-free: this is the reader asking for a public address a
// message named, and the backend's cookie doesn't belong on it. A failure
// leaves no partial file. Blocks; run it off the frame. Returns the byte
// count, or -1 with `err` filled.
long long native_download_url(const char* url, const char* dest, char* err,
                              int errcap);
// Begin a real dragging session carrying one file, from the press the
// reader is still holding. The rectangle is in content points with a
// top-left origin, the space the UI lays out in. False when there's no
// Metal window, no live press to drag from, or no file -- a headless run
// simply doesn't drag. Main thread only.
bool native_begin_file_drag(const char* path, bool image, float x, float y,
                            float w, float h);
// How the last dragging session ended: the operation the destination took
// (1 is copy, 0 is nobody took it), or -1 while one is still in flight or
// none has run. Scripts read this rather than trusting that a session
// merely began.
int native_file_drag_operation(void);

// ---- 5. OS appearance (for the "System" theme choice) ----------------------

// True when the OS is in Dark appearance (macOS: AppleInterfaceStyle == Dark).
// Defined in sokol_impl.mm (macOS-only link). Lets the "System" theme resolve
// to the real OS setting instead of always falling back to Dark (gap #16).
bool macos_is_dark_mode(void);
bool macos_reduce_motion(void);
// Whether this app is the active one, and whether any of its windows can be
// seen (not hidden, minimized or fully covered; the screens awake).
bool macos_app_active(void);
bool macos_window_visible(void);
bool macos_reader_idle(double seconds);
bool macos_low_power(void);

void macos_set_app_appearance(bool dark);

// One face this Mac really has. `weight` is hanabi's name for it ("light",
// "regular", ..., "italic", "bold_italic"), `path` is the file CoreText
// named where it named one, and `point_scale` is the face's own
// (ascender - descender) / point size -- without leading, because the
// rasteriser's pixel height doesn't include it and Monaco would otherwise
// draw about seven percent large.
//
// `from_data` marks a face no path can open on its own: a member of a .ttc
// collection, a variable face whose file holds a different instance than
// the one named, or a system design CoreText won't give a URL for. Those
// come back from native_font_data as a standalone sfnt instead.
typedef struct NativeFontFace {
    char family[32];
    char label[64];
    char weight[16];
    char path[1024];
    char postscript[64];
    float point_scale;
    int from_data;
} NativeFontFace;

// Every face in the catalog hanabi knows how to offer, discovered once:
// the chrome and platform families by PostScript name, the code families
// from the members the font manager actually lists, and the system
// designs (serif, rounded, monospaced) from CoreText. A family the
// machine doesn't have contributes nothing, and so does a weight CoreText
// answers with another weight's face.
int native_font_faces(NativeFontFace* out, int cap);

// A `from_data` face as standalone sfnt bytes, built on each call (the
// caller caches the loaded face, so this runs once per face a reader
// uses). Returns 1 and hands back a malloc'd buffer to free with
// native_font_data_free, or 0 when the face isn't one this can build.
//
// The script fallbacks answer here too, by the keys in ui/font_plan.h
// ("script_zh", "script_ja", "script_ko", "script_he", "script_ar", all at
// "regular"), and native_font_faces doesn't list them because nobody picks
// one. They always come back as bytes: CJK ships in .ttc collections, SF
// Hebrew and SF Arabic are variable, and their pixel height is normalised
// on the way through either way.
int native_font_data(const char* family, const char* weight,
                     unsigned char** out, int* length);
void native_font_data_free(unsigned char* data);

// One emoji cluster as colour pixels, because the text stack can't
// load the face that holds them. CoreText shapes the cluster itself,
// so a family, a flag and a skin tone come back as the single picture
// the platform means rather than as parts this code assembled. The
// caller owns `out`, which takes side*side*4 bytes of straight-alpha
// RGBA with the top row first; the glyph keeps its own size inside
// the square instead of being stretched to fill it. Returns 0 when
// the platform has no glyph for the cluster or paints nothing, and
// the caller leaves the title's text alone in that case rather than
// trading a replacement mark for blank space.
int native_emoji_rgba(const char* cluster, int side, unsigned char* out);

#ifdef __cplusplus
}

namespace hanabi {
// Cross-platform wrapper: is the OS in dark mode? macOS uses the real setting;
// other platforms default to dark (no OS seam wired). Header-only so any UI
// code can call it without linking a new TU.
inline bool os_is_dark_mode() {
#if defined(__APPLE__)
    return macos_is_dark_mode();
#else
    return true;
#endif
}
inline bool os_reduce_motion() {
#if defined(__APPLE__)
    return macos_reduce_motion();
#else
    return false;
#endif
}
inline bool os_app_active() {
#if defined(__APPLE__)
    return macos_app_active();
#else
    return true;
#endif
}
inline bool os_reader_idle(double seconds) {
#if defined(__APPLE__)
    return macos_reader_idle(seconds);
#else
    (void)seconds;
    return false;
#endif
}
inline bool os_low_power() {
#if defined(__APPLE__)
    return macos_low_power();
#else
    return false;
#endif
}
inline bool os_window_visible() {
#if defined(__APPLE__)
    return macos_window_visible();
#else
    return true;
#endif
}
}  // namespace hanabi
#endif
