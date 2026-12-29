#include <branding.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include <unistd.h>

#import <AppKit/AppKit.h>
#include "../../src/native_extras.h"
#include "../../src/capture_shortcut.h"
#include "../../src/global_hotkeys.h"

static int failures = 0;
#define CHECK(value)                                                        \
    do {                                                                    \
        if (!(value)) {                                                     \
            std::printf("FAIL: %s line %d\n", #value, __LINE__);           \
            ++failures;                                                     \
        }                                                                   \
    } while (0)

static GlobalHotkeyRequest chord_for(hanabi::globals::Slot slot, bool on) {
    const auto shortcut = hanabi::globals::definition(slot).shortcut;
    return GlobalHotkeyRequest{shortcut.key, shortcut.modifiers, on};
}

static constexpr unsigned kNewTaskBit = 1u;
static constexpr unsigned kPaletteBit = 2u;

static void test_re_enabling_one_chord_after_both_were_off_registers_it() {
    native_hotkey_test_begin();
    native_hotkey_test_set_active(true);
    CHECK(native_hotkey_test_registered_mask() == (kNewTaskBit | kPaletteBit));

    const auto newTaskOff = chord_for(hanabi::globals::Slot::NewTask, false);
    const auto paletteOff = chord_for(hanabi::globals::Slot::Palette, false);
    CHECK(native_set_global_hotkeys(newTaskOff, paletteOff));
    CHECK(native_hotkey_test_registered_mask() == 0u);

    const auto newTaskOn = chord_for(hanabi::globals::Slot::NewTask, true);
    CHECK(native_set_global_hotkeys(newTaskOn, paletteOff));
    CHECK(native_hotkey_test_registered_mask() == kNewTaskBit);

    const auto paletteOn = chord_for(hanabi::globals::Slot::Palette, true);
    CHECK(native_set_global_hotkeys(newTaskOn, paletteOn));
    CHECK(native_hotkey_test_registered_mask() == (kNewTaskBit | kPaletteBit));
}

static void test_a_reset_after_a_disable_brings_both_chords_back() {
    native_hotkey_test_begin();
    native_hotkey_test_set_active(true);
    CHECK(native_set_global_hotkeys(
        chord_for(hanabi::globals::Slot::NewTask, false),
        chord_for(hanabi::globals::Slot::Palette, false)));
    CHECK(native_hotkey_test_registered_mask() == 0u);

    const auto restored = hanabi::globals::defaults();
    const auto& nt =
        restored[hanabi::globals::index(hanabi::globals::Slot::NewTask)];
    const auto& pl =
        restored[hanabi::globals::index(hanabi::globals::Slot::Palette)];
    CHECK(nt.enabled);
    CHECK(pl.enabled);
    CHECK(native_set_global_hotkeys(
        GlobalHotkeyRequest{nt.shortcut.key, nt.shortcut.modifiers,
                            nt.enabled},
        GlobalHotkeyRequest{pl.shortcut.key, pl.shortcut.modifiers,
                            pl.enabled}));
    CHECK(native_hotkey_test_registered_mask() == (kNewTaskBit | kPaletteBit));
}

static void test_a_switched_off_slot_keeps_its_chord_and_stays_unregistered() {
    native_hotkey_test_begin();
    native_hotkey_test_set_active(true);
    const auto off = chord_for(hanabi::globals::Slot::NewTask, false);
    CHECK(off.key == hanabi::globals::definition(hanabi::globals::Slot::NewTask)
                         .shortcut.key);
    CHECK(off.modifiers != 0);
    CHECK(native_set_global_hotkeys(
        off, chord_for(hanabi::globals::Slot::Palette, true)));
    CHECK(native_hotkey_test_registered_mask() == kPaletteBit);
}

static void test_a_background_app_registers_nothing_and_catches_up_on_focus() {
    native_hotkey_test_begin();
    CHECK(native_hotkey_test_registered_mask() == 0u);
    CHECK(native_set_global_hotkeys(
        chord_for(hanabi::globals::Slot::NewTask, true),
        chord_for(hanabi::globals::Slot::Palette, true)));
    CHECK(native_hotkey_test_registered_mask() == 0u);

    native_hotkey_test_set_active(true);
    CHECK(native_hotkey_test_registered_mask() == (kNewTaskBit | kPaletteBit));
    native_hotkey_test_set_active(false);
    CHECK(native_hotkey_test_registered_mask() == 0u);
}

// The markup flatten (Issues iss-xxxx): the marks are burned in at full pixel
// resolution, red ink where the stroke runs, the picture untouched elsewhere.
static void test_markup_is_burned_into_the_pixels() {
    const char* src = "tests/fixtures/attachments/sample.png";
    const char* out = "/tmp/hanabi_test_markup_flatten.png";
    std::filesystem::remove(out);
    const float box[5] = {1.0f, 8.0f, 8.0f, 56.0f, 56.0f};
    CHECK(!native_flatten_markup(src, box, 0, out));
    CHECK(!native_flatten_markup("/tmp/does-not-exist.png", box, 1, out));
    CHECK(native_flatten_markup(src, box, 1, out));
    @autoreleasepool {
        NSBitmapImageRep* before = [NSBitmapImageRep imageRepWithData:[NSData dataWithContentsOfFile:@(src)]];
        NSBitmapImageRep* after = [NSBitmapImageRep imageRepWithData:[NSData dataWithContentsOfFile:@(out)]];
        CHECK(after != nil && after.pixelsWide == 64 && after.pixelsHigh == 64);
        if (after == nil || before == nil) return;
        NSColor* edge = [[after colorAtX:8 y:32] colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
        CHECK(edge.redComponent > 0.75 && edge.greenComponent < 0.35 && edge.blueComponent < 0.35);
        NSColor* mid0 = [[before colorAtX:32 y:32] colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
        NSColor* mid1 = [[after colorAtX:32 y:32] colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
        CHECK(std::abs(mid0.redComponent - mid1.redComponent) < 0.02 &&
              std::abs(mid0.greenComponent - mid1.greenComponent) < 0.02);
        // Top-left origin: the box's TOP edge is near row 8 counted from the top.
        NSColor* top = [[after colorAtX:32 y:8] colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
        CHECK(top.redComponent > 0.75 && top.greenComponent < 0.35);
    }
}

// A redaction is a solid black block at full resolution (the pixels under it
// are gone, not covered), and a crop keeps only its region (iss-xxxx).
static void test_redact_and_crop_are_burned_in() {
    const char* src = "tests/fixtures/attachments/sample.png";
    const char* out = "/tmp/hanabi_test_markup_redact.png";
    std::filesystem::remove(out);
    const float redact[5] = {2.0f, 16.0f, 16.0f, 48.0f, 48.0f};
    const float crop[4] = {8.0f, 12.0f, 40.0f, 30.0f};
    CHECK(!native_flatten_markup_cropped(src, nullptr, 0, nullptr, out));
    CHECK(native_flatten_markup_cropped(src, redact, 1, nullptr, out));
    @autoreleasepool {
        NSBitmapImageRep* after = [NSBitmapImageRep imageRepWithData:[NSData dataWithContentsOfFile:@(out)]];
        CHECK(after != nil && after.pixelsWide == 64);
        if (after == nil) return;
        NSColor* in = [[after colorAtX:32 y:32] colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
        CHECK(in.redComponent < 0.02 && in.greenComponent < 0.02 && in.blueComponent < 0.02 && in.alphaComponent > 0.99);
        NSColor* outside = [[after colorAtX:4 y:4] colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
        CHECK(outside.redComponent + outside.greenComponent + outside.blueComponent > 0.05);
    }
    std::filesystem::remove(out);
    CHECK(native_flatten_markup_cropped(src, redact, 1, crop, out));
    @autoreleasepool {
        NSBitmapImageRep* cut = [NSBitmapImageRep imageRepWithData:[NSData dataWithContentsOfFile:@(out)]];
        CHECK(cut != nil && cut.pixelsWide == 40 && cut.pixelsHigh == 30);
        if (cut == nil) return;
        // The redaction's top-left corner (16,16) lands at (8,4) in the crop.
        NSColor* black = [[cut colorAtX:20 y:15] colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
        CHECK(black.redComponent < 0.02 && black.greenComponent < 0.02);
        NSColor* before = [[cut colorAtX:2 y:1] colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
        CHECK(before.redComponent + before.greenComponent + before.blueComponent > 0.05);
    }
    // A crop alone is a change and writes.
    std::filesystem::remove(out);
    CHECK(native_flatten_markup_cropped(src, nullptr, 0, crop, out));
    CHECK(std::filesystem::exists(out));
}

// The audio player reads a clip's length without playing it (iss-xxxx); a
// file that is not audio reads 0. Nothing here makes a sound.
static void test_an_audio_clip_probes_its_duration() {
    const double d = native_audio_probe("tests/fixtures/artifacts/clip.wav");
    CHECK(d > 1.4 && d < 1.6);
    CHECK(native_audio_probe("tests/fixtures/attachments/sample.txt") == 0.0);
    CHECK(native_audio_probe("/tmp/does-not-exist.wav") == 0.0);
    NativeAudioState st{};
    native_audio_state(&st);
    CHECK(!st.playing && st.path[0] == '\0');
}

// The real accessibility walk, against a real window this process owns --
// the one tree macOS lets an ungranted process read, and the same code path
// a granted capture runs on another app. The window is invented down to its
// secure field, whose value must not appear in the file.
static void test_app_text_walks_a_real_window() {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    [NSApp finishLaunching];
    NSWindow* w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 480, 260)
                                              styleMask:NSWindowStyleMaskTitled
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    w.title = @"Spring planting list";
    NSTextField* label = [NSTextField labelWithString:@"Three beds and a greenhouse."];
    label.frame = NSMakeRect(24, 200, 320, 22);
    [w.contentView addSubview:label];
    NSTextField* field = [NSTextField textFieldWithString:@"Tomatoes and basil"];
    field.frame = NSMakeRect(24, 160, 300, 28);
    field.accessibilityLabel = @"First bed";
    [w.contentView addSubview:field];
    NSButton* check = [NSButton checkboxWithTitle:@"Watered this morning" target:nil action:nil];
    check.frame = NSMakeRect(24, 120, 240, 24);
    check.state = NSControlStateValueOn;
    [w.contentView addSubview:check];
    NSButton* save = [NSButton buttonWithTitle:@"Save list" target:nil action:nil];
    save.frame = NSMakeRect(24, 70, 120, 32);
    [w.contentView addSubview:save];
    NSSecureTextField* secret = [[NSSecureTextField alloc] initWithFrame:NSMakeRect(24, 24, 200, 24)];
    secret.stringValue = @"not-a-real-secret";
    secret.accessibilityLabel = @"Garden code";
    [w.contentView addSubview:secret];
    [w orderFront:nil];

    const char* out = "/tmp/hanabi_test_app_text.txt";
    std::filesystem::remove(out);
    char err[256] = {};
    const int frame[4] = {0, 0, 0, 0};
    CHECK(native_capture_app_text((int)getpid(), "Field Notes", frame, out, err, sizeof(err)) == 0);
    std::ifstream in(out, std::ios::binary);
    std::ostringstream body;
    body << in.rdbuf();
    const std::string text = body.str();
    if (text.find("Save list") == std::string::npos)
        std::printf("app text was:\n%s\n", text.c_str());
    CHECK(text.find("App: Field Notes") != std::string::npos);
    CHECK(text.find("Window: Spring planting list") != std::string::npos);
    CHECK(text.find("Three beds and a greenhouse.") != std::string::npos);
    CHECK(text.find("Tomatoes and basil") != std::string::npos);
    CHECK(text.find("Watered this morning") != std::string::npos);
    CHECK(text.find("Button \"Save list\"") != std::string::npos);
    CHECK(text.find("not-a-real-secret") == std::string::npos);
    CHECK(text.find("Secure text field") != std::string::npos);
    CHECK(text.find("\xef\x9e\x9a") == std::string::npos);  // no bullets, no length
    // A frame the window isn't at is not this window, however close the
    // pixels were to something else.
    const int elsewhere[4] = {4000, 4000, 480, 260};
    CHECK(native_capture_app_text((int)getpid(), "Field Notes", elsewhere, out, err, sizeof(err)) == 2);
    [w close];
}

// Both Shifts through the real local monitor: a flagsChanged event with
// the device bits AppKit sends, one capture however long it's held, and
// nothing once the shortcut comes down. The global half is the same
// tracker behind a monitor macOS won't feed without a grant, so this
// process can't prove that half and doesn't claim to.
static void test_both_shifts_fire_through_the_real_monitor() {
    [NSApplication sharedApplication];
    const auto send_flags = [](unsigned long long flags) {
        NSEvent* e = [NSEvent keyEventWithType:NSEventTypeFlagsChanged
                                      location:NSMakePoint(0, 0)
                                 modifierFlags:(NSEventModifierFlags)flags
                                     timestamp:0
                                  windowNumber:0
                                       context:nil
                                    characters:@""
                   charactersIgnoringModifiers:@""
                                     isARepeat:NO
                                       keyCode:56];
        [NSApp sendEvent:e];
    };
    namespace cs = hanabi::capture_shortcut;
    NativeCaptureRequest press;
    (void)native_capture_take_triggered(&press);
    CHECK(native_capture_hotkey_set(true, hanabi::shortcuts::ShiftModifier, 0, 0));
    send_flags(cs::kLeftShift | (1ULL << 17));
    CHECK(!native_capture_take_triggered(&press));
    send_flags(cs::kLeftShift | cs::kRightShift | (1ULL << 17));
    CHECK(native_capture_take_triggered(&press));
    CHECK(press.pid > 0);
    // Held, then Command tapped over it: still the one press.
    send_flags(cs::kLeftShift | cs::kRightShift | cs::kLeftCommand);
    send_flags(cs::kLeftShift | cs::kRightShift | (1ULL << 17));
    CHECK(!native_capture_take_triggered(&press));
    send_flags(cs::kRightShift);
    send_flags(cs::kLeftShift | cs::kRightShift | (1ULL << 17));
    CHECK(native_capture_take_triggered(&press));
    CHECK(native_capture_hotkey_set(false, 0, 0, 0));
    send_flags(0);
    send_flags(cs::kLeftShift | cs::kRightShift | (1ULL << 17));
    CHECK(!native_capture_take_triggered(&press));
    // A chord macOS can't register is refused rather than stored.
    CHECK(!native_capture_hotkey_set(true, 0, afterhours::keys::TAB,
                                     hanabi::shortcuts::ControlModifier));
}

// The flash is a real panel over the photographed rectangle, taking no
// clicks. No frame, no flash.
static void test_the_flash_lands_on_the_captured_window() {
    [NSApplication sharedApplication];
    const int none[4] = {0, 0, 0, 0};
    CHECK(!native_capture_flash(none));
    CHECK(!native_capture_flash(nullptr));
    const int frame[4] = {40, 60, 240, 140};
    CHECK(native_capture_flash(frame));
    NSPanel* found = nil;
    for (NSWindow* w in [NSApp windows])
        if ([w isKindOfClass:[NSPanel class]] && w.ignoresMouseEvents &&
            w.frame.size.width == 240 && w.frame.size.height == 140)
            found = (NSPanel*)w;
    CHECK(found != nil);
    if (found != nil) {
        CHECK(found.frame.origin.x == 40);
        CHECK(!found.canBecomeKeyWindow || (found.styleMask & NSWindowStyleMaskNonactivatingPanel));
        [found close];
    }
    // The sounds write their decision where a test can read it, instead
    // of clicking on whatever Mac runs the suite.
    setenv("HANABI_CAPTURE_FEEDBACK_LOG", "/tmp/hanabi_test_capture_feedback.log", 1);
    std::filesystem::remove("/tmp/hanabi_test_capture_feedback.log");
    native_capture_sound("whoosh");
    native_capture_sound("click");
    unsetenv("HANABI_CAPTURE_FEEDBACK_LOG");
    std::ifstream in("/tmp/hanabi_test_capture_feedback.log");
    std::ostringstream body;
    body << in.rdbuf();
    CHECK(body.str() == "sound whoosh\nsound click\n");
}

int main() {
    test_app_text_walks_a_real_window();
    test_both_shifts_fire_through_the_real_monitor();
    test_the_flash_lands_on_the_captured_window();
    test_an_audio_clip_probes_its_duration();
    test_markup_is_burned_into_the_pixels();
    test_redact_and_crop_are_burned_in();
    char thread[128] = {};
    CHECK(!native_take_open_thread(thread, sizeof(thread)));
    native_simulate_notification_click("thread/from-notification");
    CHECK(native_take_open_thread(thread, sizeof(thread)));
    CHECK(std::strcmp(thread, "thread/from-notification") == 0);
    CHECK(!native_take_open_thread(thread, sizeof(thread)));
    const std::string url = std::string(product_branding::kUrlScheme) +
                            "://thread/space%2Fid%20one?source=spotlight";
    native_simulate_open_url(url.c_str());
    CHECK(native_take_open_thread(thread, sizeof(thread)));
    CHECK(std::strcmp(thread, "space/id one") == 0);
    native_simulate_open_url("https://example.invalid/thread/nope");
    CHECK(!native_take_open_thread(thread, sizeof(thread)));
    // A batched tap queues three behind the first, in opening order, and the
    // fifth chat isn't a tab. A banner reply keeps its own queue and order.
    const char* batch[] = {"a", "b", "c", "d", "e"};
    native_simulate_notification_tap(batch, 5);
    for (const char* want : {"b", "c", "d", "a"}) {
        CHECK(native_take_open_thread(thread, sizeof(thread)));
        CHECK(std::strcmp(thread, want) == 0);
    }
    CHECK(!native_take_open_thread(thread, sizeof(thread)));
    char reply_id[64] = {}, reply_text[128] = {};
    CHECK(!native_take_notification_reply(reply_id, sizeof(reply_id), reply_text,
                                          sizeof(reply_text)));
    native_simulate_notification_reply("a", "on it");
    native_simulate_notification_reply("b", "second");
    CHECK(native_take_notification_reply(reply_id, sizeof(reply_id), reply_text,
                                         sizeof(reply_text)));
    CHECK(std::strcmp(reply_id, "a") == 0 && std::strcmp(reply_text, "on it") == 0);
    CHECK(native_take_notification_reply(reply_id, sizeof(reply_id), reply_text,
                                         sizeof(reply_text)));
    CHECK(std::strcmp(reply_id, "b") == 0);

    char dropped[256] = {};
    CHECK(!native_dropped_image_pending());
    native_simulate_file_drop("/tmp/idle-wake.png");
    CHECK(native_dropped_image_pending());
    CHECK(native_take_dropped_image(dropped, sizeof(dropped)));
    CHECK(std::strcmp(dropped, "/tmp/idle-wake.png") == 0);
    CHECK(!native_dropped_image_pending());

    char status[512] = {};
    native_integration_status(status, sizeof(status));
    CHECK(std::strstr(status, "bundle=") != nullptr);
    CHECK(std::strstr(status, "notifications=") != nullptr);
    CHECK(std::strstr(status, "spotlight=") != nullptr);

    native_notify("headless", "must not post", "thread", true);
    native_spotlight_sync(nullptr, 0);
    native_integration_status(status, sizeof(status));
    CHECK(std::strstr(status, "notifications=non-bundled") != nullptr);
    CHECK(std::strstr(status, "spotlight=non-bundled") != nullptr);

    const int face_count = native_font_faces(nullptr, 0);
    CHECK(face_count > 0);
    std::vector<NativeFontFace> faces(static_cast<std::size_t>(face_count));
    CHECK(native_font_faces(faces.data(), face_count) == face_count);
    std::set<std::string> keys;
    bool system_regular = false;
    bool system_bold = false;
    for (const auto& face : faces) {
        CHECK(face.family[0] != '\0');
        CHECK(face.weight[0] != '\0');
        // A collection member or variable face may have no path that
        // opens it alone; those faces come back as standalone bytes.
        CHECK(face.from_data || face.path[0] == '/');
        CHECK(face.point_scale > 1.0f && face.point_scale < 2.0f);
        CHECK(face.path[0] == '\0' || std::filesystem::is_regular_file(face.path));
        if (face.from_data) {
            unsigned char* data = nullptr;
            int bytes = 0;
            CHECK(native_font_data(face.family, face.weight, &data, &bytes));
            CHECK(bytes > 0 && data != nullptr);
            native_font_data_free(data);
        }
        CHECK(keys.insert(std::string(face.family) + "/" + face.weight).second);
        if (std::strcmp(face.family, "system") == 0 &&
            std::strcmp(face.weight, "regular") == 0)
            system_regular = true;
        if (std::strcmp(face.family, "system") == 0 &&
            std::strcmp(face.weight, "bold") == 0)
            system_bold = true;
    }
    CHECK(system_regular);
    CHECK(system_bold);

    test_re_enabling_one_chord_after_both_were_off_registers_it();
    test_a_reset_after_a_disable_brings_both_chords_back();
    test_a_switched_off_slot_keeps_its_chord_and_stays_unregistered();
    test_a_background_app_registers_nothing_and_catches_up_on_focus();

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
