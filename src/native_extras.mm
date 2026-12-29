// native_extras.mm
// Native macOS integrations (global hotkey, notifications, Spotlight seam)
// behind the extern "C" seam declared in native_extras.h. Same pattern as
// menubar.mm and metal_activate_app() in sokol_impl.mm: AppKit / Carbon /
// UserNotifications live here; the C++ core only ever calls C functions and
// polls one-shot atomic "take" flags each frame. No Obj-C type crosses over.
//
// Threading: install/notify run on the main thread (the frame loop is on the
// main thread). The Carbon hotkey callback runs on the main run loop too, so
// it only touches a std::atomic flag — no ECS mutation from the callback.

#import <AppKit/AppKit.h>
#import <AVFoundation/AVFoundation.h>
#import <Carbon/Carbon.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import <ApplicationServices/ApplicationServices.h>  // the accessibility tree a capture reads
#include <unistd.h>
#include "ui/screen_capture.h"
#include "ui/font_plan.h"
#include "global_hotkeys.h"   // RegisterEventHotKey, kVK_ANSI_N, event handler
#import <CoreText/CoreText.h>
#import <CoreSpotlight/CoreSpotlight.h>          // CSSearchableIndex/Item (bundled Spotlight)
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>  // UTTypeText
#import <UserNotifications/UserNotifications.h>
#import <Intents/Intents.h>
#import <ServiceManagement/ServiceManagement.h>
#include <branding.h>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <atomic>
#include <cstdint>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include <deque>
#include <utility>

#include "api/attachments.h"
#include "ui/image_markup.h"
#include "native_e2e_guard.h"
#include "native_extras.h"
#include "paste_image.h"
#include "util/notify_events.h"

// Debug-only native logging. The hotkey register/unregister fires on EVERY
// focus change (app activate/resign), which floods the console (the owner: "you can
// turn off this logging, it's working as expected"). Gate the chatty ones
// behind HANABI_NATIVE_LOG=1 so they're SILENT by default; one-shot install /
// real-error logs stay unconditional. Evaluated once (env is process-static).
static bool hanabi_native_log_enabled(void) {
    static const bool on = [] {
        const char* v = getenv("HANABI_NATIVE_LOG");
        return v && *v && strcmp(v, "0") != 0;
    }();
    return on;
}
#define HLOG(...)                                                              \
    do {                                                                       \
        if (hanabi_native_log_enabled()) NSLog(__VA_ARGS__);                   \
    } while (0)

// ===========================================================================
// 1. Global hotkey — Cmd+Shift+N (see the CHOSEN CHORD note in native_extras.h)
// ===========================================================================
//
// Carbon's RegisterEventHotKey is the long-standing way to get a truly global
// hotkey from a normal (non-accessibility, non-bundled) app: it does not need
// the Accessibility permission that an NSEvent global monitor does for key
// events, and it works from a bare executable. It is "legacy" Carbon but not
// deprecated for this use, and there is no modern Cocoa replacement that gives
// a system-wide hotkey without extra entitlements — so it remains the right
// tool here. We install one process-lifetime application event handler that
// flips an atomic the frame loop drains.
//
// FOCUS GATING (bug fix — user reported the chord blocking Chrome):
//   Cmd+Shift+N is Chrome's "New Incognito Window". A Carbon RegisterEventHotKey
//   registration is SYSTEM-WIDE and CONSUMES the chord even when hanabi is not
//   frontmost — so while it was registered for the whole process lifetime, it
//   silently ate Cmd+Shift+N in Chrome (and every other app). Merely ignoring
//   the press inside the handler does NOT help: the event is already swallowed
//   before it reaches the frontmost app.
//
//   The only real fix is to REGISTER the Carbon hotkey ONLY while hanabi is the
//   active (frontmost) app, and UNREGISTER it the moment hanabi resigns active.
//   We do that by observing NSApplication's didBecomeActive / willResignActive
//   notifications (see HotkeyFocusObserver below). Result:
//     - hanabi focused  -> hotkey registered -> Cmd+Shift+N summons/new-task.
//     - hanabi NOT focused -> hotkey unregistered -> Chrome (and everything
//       else) receives Cmd+Shift+N normally.
//   This trades away "summon from any app" for not stealing a common chord
//   system-wide, which is the user's stated intent ("only when focused").

static std::atomic<bool> g_hotkey_triggered{false};
static std::atomic<bool> g_palette_triggered{false};
static EventHotKeyRef g_hotkey_ref = nullptr;   // non-null while registered
static EventHotKeyRef g_palette_ref = nullptr;  // Cmd+Shift+K, same lifetime
static bool g_handler_installed = false;        // Carbon event handler once
static bool g_focus_observed = false;           // NSApp notifications hooked

// Our hotkey's identity, matched in the handler.
static const OSType kHotkeySig = 'hnbi';        // 4-char creator-style tag
static const UInt32 kHotkeyId = 1;
static const UInt32 kPaletteHotkeyId = 2;
static const UInt32 kCaptureHotkeyId = 3;
static std::atomic<bool> g_capture_triggered{false};
static std::mutex g_capture_mu;
static NativeCaptureRequest g_capture_request;
static EventHotKeyRef g_capture_ref = nullptr;
static void capture_note_press(int pid, const char* app) {
    std::lock_guard<std::mutex> lk(g_capture_mu);
    g_capture_request = NativeCaptureRequest{};
    g_capture_request.pid = pid;
    if (app != nullptr) std::strncpy(g_capture_request.app, app, sizeof(g_capture_request.app) - 1);
    g_capture_triggered.store(true);
}

static OSStatus hotkey_handler(EventHandlerCallRef nextHandler,
                               EventRef event, void* userData) {
    (void)nextHandler;
    (void)userData;
    EventHotKeyID hkId;
    OSStatus st = GetEventParameter(event, kEventParamDirectObject,
                                    typeEventHotKeyID, nullptr, sizeof(hkId),
                                    nullptr, &hkId);
    if (st == noErr && hkId.signature == kHotkeySig) {
        // Set the one-shot; the C++ frame loop does the actual activate +
        // new-task (or palette) on the main thread. Keep this callback trivial.
        if (hkId.id == kHotkeyId) g_hotkey_triggered.store(true);
        else if (hkId.id == kPaletteHotkeyId) g_palette_triggered.store(true);
        else if (hkId.id == kCaptureHotkeyId) {
            // The frontmost app NOW, on this first line: the shot is staged by
            // bringing Hanabi forward, and a target read after that is Hanabi.
            NSRunningApplication* front = [[NSWorkspace sharedWorkspace] frontmostApplication];
            capture_note_press(front ? (int)front.processIdentifier : -1,
                               front.localizedName ? front.localizedName.UTF8String : "");
        }
    }
    return noErr;
}

static_assert(hanabi::globals::kVkN == kVK_ANSI_N, "N keycode drifted");
static_assert(hanabi::globals::kVkK == kVK_ANSI_K, "K keycode drifted");
static_assert(hanabi::globals::kVkA == kVK_ANSI_A, "A keycode drifted");
static_assert(hanabi::globals::kVkZ == kVK_ANSI_Z, "Z keycode drifted");
static_assert(hanabi::globals::kVkSpace == kVK_Space, "Space keycode drifted");
static_assert(hanabi::globals::kCarbonCmd == cmdKey, "cmdKey drifted");
static_assert(hanabi::globals::kCarbonShift == shiftKey, "shiftKey drifted");
static_assert(hanabi::globals::kCarbonOption == optionKey, "optionKey drifted");
static_assert(hanabi::globals::kCarbonControl == controlKey,
              "controlKey drifted");

static std::mutex g_globals_mu;
static hanabi::globals::Requests g_globals = hanabi::globals::defaults();

// Whether the chords are MEANT to be live -- i.e. hanabi is frontmost. A slot
// that is switched off holds no registration, so the Carbon refs cannot answer
// this.
static bool g_hotkeys_active = false;

static bool g_hotkey_test_seam = false;

static hanabi::globals::Requests globals_snapshot(void) {
    std::lock_guard<std::mutex> lk(g_globals_mu);
    return g_globals;
}

// Drop every registration this process holds, whatever the requests now say.
static void hotkey_release(void) {
    if (g_hotkey_ref != nullptr) {
        if (!g_hotkey_test_seam) {
            OSStatus st = UnregisterEventHotKey(g_hotkey_ref);
            if (st != noErr) {
                NSLog(@"native_extras: UnregisterEventHotKey failed (%d)",
                      (int)st);
            }
        }
        g_hotkey_ref = nullptr;
    }
    if (g_palette_ref != nullptr) {
        if (!g_hotkey_test_seam) UnregisterEventHotKey(g_palette_ref);
        g_palette_ref = nullptr;
    }
}

// Reapply FROM ZERO: release whatever is held, then register every slot the
// requests have switched on.
static void hotkey_apply(void) {
    hotkey_release();

    const hanabi::globals::Requests wanted = globals_snapshot();

    const auto reg = [](const hanabi::globals::Request& req, UInt32 slotId,
                        EventHotKeyRef* out) {
        *out = nullptr;
        if (!req.enabled) return;
        const auto key = hanabi::globals::carbon_key(req.shortcut.key);
        if (!key.has_value()) return;
        if (g_hotkey_test_seam) {
            *out = reinterpret_cast<EventHotKeyRef>(
                static_cast<std::uintptr_t>(slotId));
            return;
        }
        EventHotKeyID hkId;
        hkId.signature = kHotkeySig;
        hkId.id = slotId;
        const OSStatus st = RegisterEventHotKey(
            static_cast<UInt32>(*key),
            hanabi::globals::carbon_modifiers(req.shortcut.modifiers), hkId,
            GetApplicationEventTarget(), 0, out);
        if (st != noErr) {
            // A collision with another app's global hotkey lands here. Log and
            // carry on — the app is fully usable without the chord.
            NSLog(@"native_extras: RegisterEventHotKey failed (%d) — another "
                  @"app may own this chord",
                  (int)st);
            *out = nullptr;
        }
    };

    reg(wanted[hanabi::globals::index(hanabi::globals::Slot::NewTask)],
        kHotkeyId, &g_hotkey_ref);
    reg(wanted[hanabi::globals::index(hanabi::globals::Slot::Palette)],
        kPaletteHotkeyId, &g_palette_ref);
    HLOG(@"native_extras: global hotkeys applied (%s active)",
         product_branding::kAppName);
}

// Called when hanabi becomes active. Runs on the main thread (notification +
// first-frame path).
static void hotkey_register(void) {
    g_hotkeys_active = true;
    hotkey_apply();
}

// Called when hanabi resigns active, so the chords flow through to whatever
// app is now frontmost.
static void hotkey_unregister(void) {
    if (!g_hotkeys_active) return;
    g_hotkeys_active = false;
    hotkey_release();
    // Clear any press that arrived right at the focus boundary so a stale
    // trigger doesn't fire after we've decided hanabi isn't focused.
    g_hotkey_triggered.store(false);
    g_palette_triggered.store(false);
    HLOG(@"native_extras: global hotkey Cmd+Shift+N unregistered (%s "
         @"resigned active) — passes through to other apps",
         product_branding::kAppName);
}

// ---- Screenshot to composer -------------------------------------------------
static void capture_install_handler(void);

void native_capture_hotkey_set(bool enabled) {
    if (g_capture_ref != nullptr) {
        if (!g_hotkey_test_seam) UnregisterEventHotKey(g_capture_ref);
        g_capture_ref = nullptr;
    }
    if (!enabled || g_hotkey_test_seam) return;
    capture_install_handler();
    EventHotKeyID hkId;
    hkId.signature = kHotkeySig;
    hkId.id = kCaptureHotkeyId;
    const OSStatus st = RegisterEventHotKey(kVK_ANSI_4, controlKey | shiftKey, hkId,
                                            GetApplicationEventTarget(), 0, &g_capture_ref);
    if (st != noErr) {
        NSLog(@"native_extras: the screenshot chord was refused (%d) -- another app may own it", (int)st);
        g_capture_ref = nullptr;
    }
}

bool native_capture_take_triggered(NativeCaptureRequest* out) {
    if (!g_capture_triggered.exchange(false)) return false;
    std::lock_guard<std::mutex> lk(g_capture_mu);
    if (out != nullptr) *out = g_capture_request;
    return true;
}

void native_capture_test_press(int pid, const char* app) { capture_note_press(pid, app); }

static int capture_fail(hanabi::screen_capture::Failure f, char* err, int errcap, NSString* detail) {
    if (err != nullptr && errcap > 0) {
        err[0] = '\0';
        if (detail != nil) std::strncpy(err, detail.UTF8String ? detail.UTF8String : "", (size_t)errcap - 1);
    }
    return 1 + static_cast<int>(f);
}

// A captured CGImage to a PNG at `out`, refusing a flat frame.
static int capture_write(CGImageRef image, const char* out, char* err, int errcap) {
    using hanabi::screen_capture::Failure;
    NSBitmapImageRep* rep = [[[NSBitmapImageRep alloc] initWithCGImage:image] autorelease];
    if (rep == nil || rep.samplesPerPixel != 4 || rep.bitmapData == nullptr)
        return capture_fail(Failure::EncodingFailed, err, errcap, nil);
    const std::size_t size = (std::size_t)rep.bytesPerRow * (std::size_t)rep.pixelsHigh;
    if (hanabi::screen_capture::is_degenerate(rep.bitmapData, size, (int)rep.pixelsWide, (int)rep.pixelsHigh,
                                              (int)rep.bytesPerRow))
        return capture_fail(Failure::DegenerateFrame, err, errcap, nil);
    NSData* png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    if (png == nil || ![png writeToFile:[NSString stringWithUTF8String:out] atomically:YES])
        return capture_fail(Failure::EncodingFailed, err, errcap, nil);
    return 0;
}

int native_capture_window(int pid, const char* out, char* err, int errcap, int* frame) {
    if (frame != nullptr) frame[0] = frame[1] = frame[2] = frame[3] = 0;
    using hanabi::screen_capture::Failure;
    if (out == nullptr) return capture_fail(Failure::EncodingFailed, err, errcap, nil);
    @autoreleasepool {
        // Scripts: the same decisions over a fixture, no window server, no TCC.
        if (const char* t = std::getenv("HANABI_TEST_CAPTURE"); t != nullptr && *t) {
            const std::string mode = t;
            if (mode == "denied") return capture_fail(Failure::PermissionDenied, err, errcap, nil);
            if (mode == "nowindow" || pid < 0) return capture_fail(Failure::NoWindow, err, errcap, nil);
            if (mode == "fail") return capture_fail(Failure::CaptureFailed, err, errcap, @"the stream stopped");
            NSString* src = mode == "blank" ? @"tests/fixtures/attachments/blank.png" : @(t);
            NSImage* img = [[[NSImage alloc] initWithContentsOfFile:src] autorelease];
            CGImageRef cg = img ? [img CGImageForProposedRect:nullptr context:nil hints:nil] : nullptr;
            if (cg == nullptr) return capture_fail(Failure::CaptureFailed, err, errcap, @"no fixture image");
            return capture_write(cg, out, err, errcap);
        }
        // Ask rather than refuse on a preflight: the first press is what puts
        // the app in Privacy & Security > Screen Recording (macOS shows no
        // dialog for this permission).
        if (!CGPreflightScreenCaptureAccess() && !CGRequestScreenCaptureAccess())
            return capture_fail(Failure::PermissionDenied, err, errcap, nil);
        if (pid < 0) return capture_fail(Failure::NoWindow, err, errcap, nil);

        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        __block SCShareableContent* content = nil;
        __block NSString* failure = nil;
        [SCShareableContent getShareableContentExcludingDesktopWindows:YES
                                                   onScreenWindowsOnly:YES
                                                     completionHandler:^(SCShareableContent* c, NSError* e) {
                                                         content = [c retain];
                                                         if (e != nil) failure = [e.localizedDescription copy];
                                                         dispatch_semaphore_signal(done);
                                                     }];
        dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
        if (content == nil) {
            int r = capture_fail(Failure::CaptureFailed, err, errcap, failure ? failure : @"no answer");
            [failure release];
            dispatch_release(done);
            return r;
        }
        std::vector<hanabi::screen_capture::Window> windows;
        for (SCWindow* w in content.windows) {
            hanabi::screen_capture::Window d;
            d.id = w.windowID;
            d.pid = w.owningApplication ? (int)w.owningApplication.processID : -1;
            d.layer = (int)w.windowLayer;
            d.onScreen = w.isOnScreen;
            d.width = (int)w.frame.size.width;
            d.height = (int)w.frame.size.height;
            windows.push_back(d);
        }
        const auto chosen = hanabi::screen_capture::frontmost(windows, pid);
        SCWindow* target = nil;
        if (chosen)
            for (SCWindow* w in content.windows)
                if (w.windowID == chosen->id) target = w;
        if (target == nil) {
            [content release];
            dispatch_release(done);
            return capture_fail(Failure::NoWindow, err, errcap, nil);
        }
        if (frame != nullptr) {
            frame[0] = (int)target.frame.origin.x;
            frame[1] = (int)target.frame.origin.y;
            frame[2] = (int)target.frame.size.width;
            frame[3] = (int)target.frame.size.height;
        }
        SCContentFilter* filter = [[[SCContentFilter alloc] initWithDesktopIndependentWindow:target] autorelease];
        SCStreamConfiguration* config = [[[SCStreamConfiguration alloc] init] autorelease];
        const CGFloat scale = filter.pointPixelScale > 0 ? filter.pointPixelScale : 2.0;
        config.width = (size_t)(chosen->width * scale);
        config.height = (size_t)(chosen->height * scale);
        config.showsCursor = NO;  // a stray arrow in a shot reads as content
        __block CGImageRef shot = nullptr;
        [SCScreenshotManager captureImageWithFilter:filter
                                      configuration:config
                                  completionHandler:^(CGImageRef image, NSError* e) {
                                      if (image != nullptr) shot = CGImageRetain(image);
                                      if (e != nil && failure == nil) failure = [e.localizedDescription copy];
                                      dispatch_semaphore_signal(done);
                                  }];
        dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
        [content release];
        dispatch_release(done);
        if (shot == nullptr) {
            int r = capture_fail(Failure::CaptureFailed, err, errcap, failure ? failure : @"no image");
            [failure release];
            return r;
        }
        [failure release];
        const int r = capture_write(shot, out, err, errcap);
        CGImageRelease(shot);
        return r;
    }
}


// ---- The window's own text ---------------------------------------------------
// One AX attribute as a string, or empty. Numbers keep their plain spelling
// ("1" for a checked box, which format_app_text reads); anything that isn't
// text or a number isn't text the file should carry.
static std::string ax_string(AXUIElementRef el, CFStringRef attr) {
    CFTypeRef v = nullptr;
    if (AXUIElementCopyAttributeValue(el, attr, &v) != kAXErrorSuccess || v == nullptr) return {};
    std::string out;
    if (CFGetTypeID(v) == CFStringGetTypeID()) {
        const char* utf = [(__bridge NSString*)v UTF8String];
        out = utf != nullptr ? utf : "";
    } else if (CFGetTypeID(v) == CFNumberGetTypeID()) {
        out = [[(__bridge NSNumber*)v stringValue] UTF8String];
    } else if (CFGetTypeID(v) == CFBooleanGetTypeID()) {
        out = CFBooleanGetValue((CFBooleanRef)v) ? "1" : "0";
    }
    CFRelease(v);
    return out;
}

static bool ax_rect(AXUIElementRef el, int rect[4]) {
    CFTypeRef pos = nullptr, size = nullptr;
    const bool ok = AXUIElementCopyAttributeValue(el, kAXPositionAttribute, &pos) == kAXErrorSuccess &&
                    AXUIElementCopyAttributeValue(el, kAXSizeAttribute, &size) == kAXErrorSuccess;
    CGPoint p = {};
    CGSize z = {};
    if (ok) {
        AXValueGetValue((AXValueRef)pos, kAXValueTypeCGPoint, &p);
        AXValueGetValue((AXValueRef)size, kAXValueTypeCGSize, &z);
        rect[0] = (int)p.x; rect[1] = (int)p.y; rect[2] = (int)z.width; rect[3] = (int)z.height;
    }
    if (pos != nullptr) CFRelease(pos);
    if (size != nullptr) CFRelease(size);
    return ok;
}

int native_capture_app_text(int pid, const char* app, const int* frame,
                            const char* out, char* err, int errcap) {
    if (out == nullptr || pid < 0) return 3;
    const auto fail = [err, errcap](int code, const char* detail) {
        if (err != nullptr && errcap > 0) std::strncpy(err, detail, (size_t)errcap - 1);
        return code;
    };
    @autoreleasepool {
        if (const char* t = std::getenv("HANABI_TEST_CAPTURE_TEXT"); t != nullptr && *t) {
            const std::string mode = t;
            if (mode == "denied") return fail(1, "not trusted for Accessibility");
            if (mode == "none") return fail(2, "no matching window");
            NSString* text = [NSString stringWithContentsOfFile:@(t)
                                                       encoding:NSUTF8StringEncoding
                                                          error:nil];
            if (text == nil) return fail(3, "no fixture text");
            return [text writeToFile:[NSString stringWithUTF8String:out]
                          atomically:YES encoding:NSUTF8StringEncoding error:nil]
                       ? 0 : fail(3, "could not write the text file");
        }
        if (std::getenv("HANABI_TEST_CAPTURE") != nullptr) return fail(2, "no matching window");

        AXUIElementRef application = AXUIElementCreateApplication(pid);
        // A hung app must not hang the capture with it. Half a second a
        // message is generous for a tree read and bounds the worst case
        // beside the node cap below.
        AXUIElementSetMessagingTimeout(application, 0.5f);
        CFTypeRef windowsValue = nullptr;
        const AXError windowsError =
            AXUIElementCopyAttributeValue(application, kAXWindowsAttribute, &windowsValue);
        if (windowsError != kAXErrorSuccess || windowsValue == nullptr) {
            CFRelease(application);
            if (pid != (int)getpid() && !AXIsProcessTrusted())
                return fail(1, "not trusted for Accessibility");
            return fail(2, "the app exposes no windows");
        }
        NSArray* windows = (__bridge NSArray*)windowsValue;
        // The same window the pixels came from: the one at the captured
        // frame, allowing a point or two of disagreement between the window
        // server and the accessibility tree. Without a frame, the largest
        // -- the capture's own rule.
        AXUIElementRef chosen = nullptr;
        long long chosenScore = -1;
        for (id w in windows) {
            AXUIElementRef el = (__bridge AXUIElementRef)w;
            int r[4] = {};
            if (!ax_rect(el, r) || r[2] < hanabi::screen_capture::kMinimumEdge ||
                r[3] < hanabi::screen_capture::kMinimumEdge)
                continue;
            if (frame != nullptr && frame[2] > 0) {
                const long long score = std::llabs(r[0] - frame[0]) + std::llabs(r[1] - frame[1]) +
                                        std::llabs(r[2] - frame[2]) + std::llabs(r[3] - frame[3]);
                if (chosen == nullptr || score < chosenScore) { chosen = el; chosenScore = score; }
            } else {
                const long long area = (long long)r[2] * r[3];
                if (area > chosenScore) { chosen = el; chosenScore = area; }
            }
        }
        if (frame != nullptr && frame[2] > 0 && chosenScore > 16) chosen = nullptr;
        if (chosen == nullptr) {
            CFRelease(windowsValue);
            CFRelease(application);
            return fail(2, "no matching window");
        }

        const std::string title = ax_string(chosen, kAXTitleAttribute);
        // Depth-first, in the tree's own order, with the walk itself capped:
        // a browser window can hold more nodes than a draft should ever see,
        // and the file says when it was cut.
        std::vector<hanabi::screen_capture::AppTextNode> nodes;
        std::vector<std::pair<AXUIElementRef, int>> stack;
        std::vector<CFTypeRef> owned;  // every children array, released at the end
        const auto push_children = [&](AXUIElementRef el, int depth) {
            CFTypeRef kids = nullptr;
            if (AXUIElementCopyAttributeValue(el, kAXChildrenAttribute, &kids) != kAXErrorSuccess ||
                kids == nullptr)
                return;
            owned.push_back(kids);
            NSArray* list = (__bridge NSArray*)kids;
            for (NSInteger i = (NSInteger)list.count - 1; i >= 0; --i)
                stack.emplace_back((__bridge AXUIElementRef)list[(NSUInteger)i], depth);
        };
        push_children(chosen, 0);
        bool capped = false;
        std::size_t visited = 0;
        while (!stack.empty()) {
            const auto [el, depth] = stack.back();
            stack.pop_back();
            if (++visited > 800) { capped = true; break; }
            hanabi::screen_capture::AppTextNode n;
            n.depth = depth;
            n.role = ax_string(el, kAXRoleAttribute);
            // A secure field calls itself a text field and keeps the truth
            // in its subrole; its value is bullets, but even their count is
            // the reader's business.
            if (ax_string(el, kAXSubroleAttribute) == "AXSecureTextField")
                n.role = "AXSecureTextField";
            n.title = ax_string(el, kAXTitleAttribute);
            n.description = ax_string(el, kAXDescriptionAttribute);
            // A secure field's value is never even read, let alone written.
            if (n.role != "AXSecureTextField") n.value = ax_string(el, kAXValueAttribute);
            const std::string enabled = ax_string(el, kAXEnabledAttribute);
            n.enabled = enabled != "0";
            nodes.push_back(std::move(n));
            if (depth < 14) push_children(el, depth + 1);
            else capped = true;
        }
        const std::string text = hanabi::screen_capture::format_app_text(
            app != nullptr ? app : "", title, nodes, capped);
        for (CFTypeRef k : owned) CFRelease(k);
        CFRelease(windowsValue);
        CFRelease(application);
        NSString* body = [NSString stringWithUTF8String:text.c_str()];
        return [body writeToFile:[NSString stringWithUTF8String:out]
                      atomically:YES encoding:NSUTF8StringEncoding error:nil]
                   ? 0 : fail(3, "could not write the text file");
    }
}

static void capture_install_handler(void) {
    if (g_handler_installed) return;
    EventTypeSpec evtSpec;
    evtSpec.eventClass = kEventClassKeyboard;
    evtSpec.eventKind = kEventHotKeyPressed;
    if (InstallApplicationEventHandler(&hotkey_handler, 1, &evtSpec, nullptr, nullptr) == noErr)
        g_handler_installed = true;
}

static void open_privacy_pane(NSString* pane) {
    if (std::getenv("HANABI_TEST_CAPTURE") != nullptr ||
        std::getenv("HANABI_TEST_PERMISSIONS") != nullptr)
        return;  // scripts never open System Settings
    @autoreleasepool {
        NSURL* url = [NSURL URLWithString:
            [@"x-apple.systempreferences:com.apple.preference.security?" stringByAppendingString:pane]];
        if (url != nil) [[NSWorkspace sharedWorkspace] openURL:url];
    }
}

void native_open_screen_recording_settings(void) { open_privacy_pane(@"Privacy_ScreenCapture"); }
void native_open_accessibility_settings(void) { open_privacy_pane(@"Privacy_Accessibility"); }

bool native_set_global_hotkeys(GlobalHotkeyRequest new_task,
                               GlobalHotkeyRequest palette) {
    hanabi::globals::Requests wanted;
    wanted[hanabi::globals::index(hanabi::globals::Slot::NewTask)] =
        hanabi::globals::Request{
            hanabi::shortcuts::Shortcut{new_task.key, new_task.modifiers},
            new_task.enabled};
    wanted[hanabi::globals::index(hanabi::globals::Slot::Palette)] =
        hanabi::globals::Request{
            hanabi::shortcuts::Shortcut{palette.key, palette.modifiers},
            palette.enabled};
    {
        std::lock_guard<std::mutex> lk(g_globals_mu);
        g_globals = wanted;
    }
    // Not frontmost: the request is stored and becomes real on the next
    // didBecomeActive.
    if (!g_hotkeys_active) return true;

    hotkey_apply();
    const bool newTaskOk =
        !wanted[hanabi::globals::index(hanabi::globals::Slot::NewTask)]
             .enabled ||
        g_hotkey_ref != nullptr;
    const bool paletteOk =
        !wanted[hanabi::globals::index(hanabi::globals::Slot::Palette)]
             .enabled ||
        g_palette_ref != nullptr;
    return newTaskOk && paletteOk;
}

void native_hotkey_test_begin(void) {
    g_hotkey_test_seam = true;
    g_hotkeys_active = false;
    g_hotkey_ref = nullptr;
    g_palette_ref = nullptr;
    std::lock_guard<std::mutex> lk(g_globals_mu);
    g_globals = hanabi::globals::defaults();
}

void native_hotkey_test_set_active(bool active) {
    if (active)
        hotkey_register();
    else
        hotkey_unregister();
}

unsigned native_hotkey_test_registered_mask(void) {
    unsigned mask = 0;
    if (g_hotkey_ref != nullptr) mask |= 1u;
    if (g_palette_ref != nullptr) mask |= 2u;
    return mask;
}

// Observer that toggles the Carbon hotkey registration with hanabi's active
// state. Lives for the process lifetime (never released after install).
@interface HotkeyFocusObserver : NSObject
@end

@implementation HotkeyFocusObserver
- (void)appDidBecomeActive:(NSNotification*)note {
    (void)note;
    hotkey_register();
}
- (void)appWillResignActive:(NSNotification*)note {
    (void)note;
    hotkey_unregister();
}
@end

static HotkeyFocusObserver* g_focus_observer = nil;

void native_hotkey_install(void) {
    // NSApp must exist for the event target + notifications to be live; guard
    // defensively so a mis-timed call is a harmless no-op and the caller can
    // retry next frame.
    if (NSApp == nil) return;

    // Install the application-level Carbon handler exactly once (it stays for
    // the process lifetime; registration/unregistration of the hotkey itself
    // is what toggles with focus).
    if (!g_handler_installed) {
        EventTypeSpec evtSpec;
        evtSpec.eventClass = kEventClassKeyboard;
        evtSpec.eventKind = kEventHotKeyPressed;
        OSStatus st = InstallApplicationEventHandler(&hotkey_handler, 1,
                                                     &evtSpec, nullptr, nullptr);
        if (st != noErr) {
            NSLog(@"native_extras: InstallApplicationEventHandler failed (%d)",
                  (int)st);
            return;
        }
        g_handler_installed = true;
    }

    // Hook NSApplication active/resign notifications exactly once so the
    // hotkey is only registered while hanabi is frontmost.
    if (!g_focus_observed) {
        g_focus_observer = [[HotkeyFocusObserver alloc] init];
        NSNotificationCenter* nc = [NSNotificationCenter defaultCenter];
        [nc addObserver:g_focus_observer
               selector:@selector(appDidBecomeActive:)
                   name:NSApplicationDidBecomeActiveNotification
                 object:nil];
        [nc addObserver:g_focus_observer
               selector:@selector(appWillResignActive:)
                   name:NSApplicationWillResignActiveNotification
                 object:nil];
        g_focus_observed = true;
        NSLog(@"native_extras: hotkey focus-gating installed (Cmd+Shift+N "
              @"active only while %s is frontmost)",
              product_branding::kAppName);
    }

    // Seed the initial state from whether hanabi is CURRENTLY active. On the
    // first windowed frame the app is normally frontmost, so this registers
    // immediately; if it isn't, didBecomeActive will register on next focus.
    if ([NSApp isActive]) {
        hotkey_register();
    }
}

bool native_hotkey_take_triggered(void) {
    return g_hotkey_triggered.exchange(false);
}

bool native_palette_hotkey_take_triggered(void) {
    return g_palette_triggered.exchange(false);
}

// ===========================================================================
// 2. Native notification
// ===========================================================================

static void set_pending_open_thread(const std::string& id);
static void queue_pending_open_threads(const std::vector<std::string>& ids);
static void queue_notification_reply(const std::string& id, const std::string& text);

enum class NotificationState {
    NotStarted,
    NonBundled,
    NotDetermined,
    Denied,
    Authorized,
    Provisional,
    Error,
};

static const char* notification_state_text(NotificationState state);

struct NotificationPayload {
    std::string title;
    std::string subtitle;
    std::string body;
    std::string category;
    std::vector<std::string> ids;
    bool sound = true;
};

static std::atomic<NotificationState> g_notification_state{
    NotificationState::NotStarted};
static std::atomic<bool> g_notification_started{false};
static std::mutex g_notification_mu;
// A queue, not a slot. The slot meant banners raised before the reader
// answered the authorization prompt replaced each other, which is the same
// silent loss the batching in util/notify_events.h exists to end.
static std::deque<NotificationPayload> g_pending_notifications;

static bool hanabi_is_bundled(void) {
    NSString* identifier = [[NSBundle mainBundle] bundleIdentifier];
    NSString* expected = [NSString
        stringWithUTF8String:product_branding::kBundleIdentifier];
    return identifier != nil && [identifier isEqualToString:expected];
}

namespace {
int& test_login_item(void) {
    static int state = [] {
        const char* value = std::getenv("HANABI_TEST_LOGIN_ITEM");
        if (value == nullptr) return -1;
        if (std::strcmp(value, "on") == 0) return 2;
        if (std::strcmp(value, "approval") == 0) return 3;
        return 1;
    }();
    return state;
}
}  // namespace

int native_login_item_status(void) {
    if (test_login_item() >= 0) return test_login_item();
    if (!hanabi_is_bundled()) return 0;
    @autoreleasepool {
        switch ([SMAppService mainAppService].status) {
            case SMAppServiceStatusEnabled: return 2;
            case SMAppServiceStatusRequiresApproval: return 3;
            case SMAppServiceStatusNotRegistered:
            case SMAppServiceStatusNotFound: return 1;
        }
    }
    return 1;
}

bool native_login_item_set(bool on) {
    if (test_login_item() >= 0) {
        test_login_item() = on ? 2 : 1;
        return true;
    }
    if (!hanabi_is_bundled()) return false;
    @autoreleasepool {
        NSError* error = nil;
        const bool ok = on ? [[SMAppService mainAppService] registerAndReturnError:&error]
                           : [[SMAppService mainAppService] unregisterAndReturnError:&error];
        if (!ok)
            NSLog(@"hanabi: login item %s refused: %@", on ? "on" : "off", error);
        return ok;
    }
}

void native_open_login_items_settings(void) {
    if (test_login_item() >= 0) return;  // scripts never open System Settings
    @autoreleasepool { [SMAppService openSystemSettingsLoginItems]; }
}

static bool notification_allowed(NotificationState state) {
    return state == NotificationState::Authorized ||
           state == NotificationState::Provisional;
}

static NotificationState notification_state(UNAuthorizationStatus status) {
    switch (status) {
        case UNAuthorizationStatusNotDetermined:
            return NotificationState::NotDetermined;
        case UNAuthorizationStatusDenied:
            return NotificationState::Denied;
        case UNAuthorizationStatusAuthorized:
            return NotificationState::Authorized;
        case UNAuthorizationStatusProvisional:
            return NotificationState::Provisional;
    }
    return NotificationState::Error;
}

static NSString* category_identifier(const std::string& category) {
    return [NSString stringWithUTF8String:
        (std::string(product_branding::kNotificationPrefix) + category).c_str()];
}

static void deliver_notification(const NotificationPayload& payload) {
    UNMutableNotificationContent* content =
        [[[UNMutableNotificationContent alloc] init] autorelease];
    content.title = [NSString stringWithUTF8String:payload.title.c_str()];
    if (!payload.subtitle.empty())
        content.subtitle = [NSString stringWithUTF8String:payload.subtitle.c_str()];
    if (!payload.body.empty())
        content.body = [NSString stringWithUTF8String:payload.body.c_str()];
    if (!payload.category.empty())
        content.categoryIdentifier = category_identifier(payload.category);
    if (!payload.ids.empty()) {
        NSMutableArray<NSString*>* ids = [NSMutableArray array];
        for (const auto& id : payload.ids)
            [ids addObject:[NSString stringWithUTF8String:id.c_str()]];
        // The first thread also threads the banner in Notification Centre.
        content.threadIdentifier = ids.firstObject;
        content.userInfo = @{@"thread_ids" : ids, @"thread_id" : ids.firstObject};
    }
    if (payload.sound) content.sound = [UNNotificationSound defaultSound];
    NSString* prefix = [NSString
        stringWithUTF8String:product_branding::kNotificationPrefix];
    NSString* identifier = [prefix stringByAppendingString:
        [[NSUUID UUID] UUIDString]];
    UNNotificationRequest* request =
        [UNNotificationRequest requestWithIdentifier:identifier
                                             content:content
                                             trigger:nil];
    [[UNUserNotificationCenter currentNotificationCenter]
        addNotificationRequest:request
          withCompletionHandler:^(NSError* error) {
              if (error != nil) {
                  g_notification_state.store(NotificationState::Error);
                  NSLog(@"native_extras: notification delivery failed: %@",
                        error.localizedDescription);
              } else {
                  HLOG(@"native_extras: notification request accepted");
              }
          }];
}

static void deliver_pending_notification(void) {
    std::deque<NotificationPayload> queued;
    {
        std::lock_guard<std::mutex> lock(g_notification_mu);
        queued.swap(g_pending_notifications);
    }
    for (const auto& payload : queued) deliver_notification(payload);
}

// Every kind under its own category, twice over for children, and a Reply
// field on each. The reply action carries no foreground option, so answering
// from a banner never pulls the reader out of whatever they were doing.
static void register_notification_categories(UNUserNotificationCenter* center) {
    UNTextInputNotificationAction* reply = [UNTextInputNotificationAction
        actionWithIdentifier:category_identifier("reply")
                       title:@"Reply"
                     options:UNNotificationActionOptionNone
        textInputButtonTitle:@"Send"
        textInputPlaceholder:@"Reply"];
    NSMutableSet<UNNotificationCategory*>* categories = [NSMutableSet set];
    using Kind = hanabi::notify::Event::Kind;
    for (const Kind kind : {Kind::Blocked, Kind::Waiting, Kind::Approval, Kind::Finished})
        for (const bool child : {false, true})
            [categories addObject:[UNNotificationCategory
                categoryWithIdentifier:category_identifier(
                                           hanabi::notify::category_of(kind, child))
                               actions:@[ reply ]
                     intentIdentifiers:@[]
                               options:UNNotificationCategoryOptionNone]];
    [categories addObject:[UNNotificationCategory
        categoryWithIdentifier:category_identifier("update")
                       actions:@[]
             intentIdentifiers:@[]
                       options:UNNotificationCategoryOptionNone]];
    [center setNotificationCategories:categories];
}

@interface HanabiNotifDelegate : NSObject <UNUserNotificationCenterDelegate>
@end
@implementation HanabiNotifDelegate
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
       willPresentNotification:(UNNotification*)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))completionHandler {
    (void)center;
    UNNotificationPresentationOptions options =
        UNNotificationPresentationOptionBanner |
        UNNotificationPresentationOptionList;
    if (notification.request.content.sound != nil)
        options |= UNNotificationPresentationOptionSound;
    completionHandler(options);
}
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
 didReceiveNotificationResponse:(UNNotificationResponse*)response
         withCompletionHandler:(void (^)(void))completionHandler {
    (void)center;
    NSDictionary* info = response.notification.request.content.userInfo;
    std::vector<std::string> ids;
    if ([info[@"thread_ids"] isKindOfClass:[NSArray class]]) {
        for (id value in (NSArray*)info[@"thread_ids"])
            if ([value isKindOfClass:[NSString class]] && [value length] > 0)
                ids.emplace_back([value UTF8String]);
    } else if ([info[@"thread_id"] isKindOfClass:[NSString class]] &&
               [info[@"thread_id"] length] > 0) {
        ids.emplace_back([info[@"thread_id"] UTF8String]);
    }
    if ([response isKindOfClass:[UNTextInputNotificationResponse class]]) {
        NSString* text = ((UNTextInputNotificationResponse*)response).userText;
        const std::string target = hanabi::notify::reply_target(ids);
        if (!target.empty() && text != nil && [text length] > 0)
            queue_notification_reply(target, [text UTF8String]);
        // No activation. Answering from the banner is the whole feature, and
        // bringing the app forward over the reader's work would undo it.
    } else if ([response.actionIdentifier
                   isEqualToString:UNNotificationDefaultActionIdentifier] &&
               !ids.empty()) {
        const auto route = hanabi::notify::route_tap(ids);
        std::vector<std::string> opening = route.behind;
        if (!route.focus.empty()) opening.push_back(route.focus);
        queue_pending_open_threads(opening);
        dispatch_async(dispatch_get_main_queue(), ^{
            [NSApp activateIgnoringOtherApps:YES];
        });
    }
    completionHandler();
}
@end

static HanabiNotifDelegate* g_notif_delegate = nil;

static void request_notification_authorization(void) {
    UNUserNotificationCenter* center =
        [UNUserNotificationCenter currentNotificationCenter];
    [center requestAuthorizationWithOptions:(UNAuthorizationOptionAlert |
                                             UNAuthorizationOptionSound)
                          completionHandler:^(BOOL granted, NSError* error) {
        if (error != nil) {
            g_notification_state.store(NotificationState::Error);
            NSLog(@"native_extras: notification authorization failed: %@",
                  error.localizedDescription);
            return;
        }
        g_notification_state.store(granted ? NotificationState::Authorized
                                            : NotificationState::Denied);
        HLOG(@"native_extras: notification authorization result=%s",
             granted ? "authorized" : "denied");
        if (granted) deliver_pending_notification();
    }];
}

void native_notifications_start(void) {
    if (!hanabi_is_bundled()) {
        g_notification_state.store(NotificationState::NonBundled);
        return;
    }
    if (g_notification_started.exchange(true)) return;
    UNUserNotificationCenter* center =
        [UNUserNotificationCenter currentNotificationCenter];
    g_notif_delegate = [[HanabiNotifDelegate alloc] init];
    center.delegate = g_notif_delegate;
    register_notification_categories(center);
    [center getNotificationSettingsWithCompletionHandler:^(
        UNNotificationSettings* settings) {
        const NotificationState state =
            notification_state(settings.authorizationStatus);
        g_notification_state.store(state);
        HLOG(@"native_extras: notification authorization status=%s",
             notification_state_text(state));
        if (state == NotificationState::NotDetermined) {
            request_notification_authorization();
        } else if (notification_allowed(state)) {
            deliver_pending_notification();
        }
    }];
}

static AVAudioEngine* g_tone_engine = nil;
static AVAudioPlayerNode* g_tone_node = nil;

void native_play_tone(const char* name, const double* hz, const double* seconds, int count) {
    if (const char* log = std::getenv("HANABI_CHIME_LOG");
        log != nullptr && *log != 0) {
        if (FILE* f = std::fopen(log, "a")) {
            std::fprintf(f, "chime %s\n", name != nullptr ? name : "");
            std::fclose(f);
        }
        return;
    }
    if (hz == nullptr || seconds == nullptr || count <= 0) return;
    const double rate = 44100.0;
    double total = 0.0;
    for (int i = 0; i < count; ++i) total += seconds[i] > 0.0 ? seconds[i] : 0.0;
    const AVAudioFrameCount frames = static_cast<AVAudioFrameCount>(total * rate) + 1;
    AVAudioFormat* format = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:rate channels:1];
    AVAudioPCMBuffer* buffer = [[AVAudioPCMBuffer alloc] initWithPCMFormat:format frameCapacity:frames];
    if (buffer == nil) return;
    buffer.frameLength = frames;
    float* out = buffer.floatChannelData[0];
    AVAudioFrameCount at = 0;
    for (int i = 0; i < count; ++i) {
        const AVAudioFrameCount n = static_cast<AVAudioFrameCount>(seconds[i] * rate);
        const AVAudioFrameCount ramp = std::min<AVAudioFrameCount>(n / 8, 441);
        for (AVAudioFrameCount k = 0; k < n && at < frames; ++k, ++at) {
            double env = 1.0;
            if (k < ramp) env = static_cast<double>(k) / static_cast<double>(ramp);
            else if (n - k < ramp) env = static_cast<double>(n - k) / static_cast<double>(ramp);
            out[at] = static_cast<float>(0.28 * env * std::sin(2.0 * M_PI * hz[i] * (static_cast<double>(k) / rate)));
        }
    }
    while (at < frames) out[at++] = 0.0f;
    if (g_tone_engine == nil) {
        g_tone_engine = [[AVAudioEngine alloc] init];
        g_tone_node = [[AVAudioPlayerNode alloc] init];
        [g_tone_engine attachNode:g_tone_node];
        // connect:to:format:error: and playAndReturnError: are macOS 27-only
        // (API_AVAILABLE(macos(27.0)) in the 27 SDK, absent from the 26.5 SDK),
        // while LSMinimumSystemVersion is 12.0 and build.zig sets no higher
        // deployment target. Guard on both SDK and OS so this compiles against
        // the 26.5 SDK and still runs pre-27; on 27 a failure returns silently,
        // matching startAndReturnError below.
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 270000
        if (@available(macOS 27.0, *)) {
            NSError* connect_err = nil;
            if (![g_tone_engine connect:g_tone_node
                                     to:g_tone_engine.mainMixerNode
                                 format:format
                                  error:&connect_err])
                return;
        } else {
            // Pre-27 fallback: the old selector is the only one present there,
            // so its deprecation in the 27 SDK does not apply to this branch.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            [g_tone_engine connect:g_tone_node to:g_tone_engine.mainMixerNode format:format];
#pragma clang diagnostic pop
        }
#else
        [g_tone_engine connect:g_tone_node to:g_tone_engine.mainMixerNode format:format];
#endif
    }
    NSError* err = nil;
    if (!g_tone_engine.isRunning && ![g_tone_engine startAndReturnError:&err]) return;
    [g_tone_node scheduleBuffer:buffer completionHandler:nil];
    if (!g_tone_node.isPlaying) {
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 270000
        if (@available(macOS 27.0, *)) {
            NSError* play_err = nil;
            if (![g_tone_node playAndReturnError:&play_err]) return;
        } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            [g_tone_node play];
#pragma clang diagnostic pop
        }
#else
        [g_tone_node play];
#endif
    }
}

void native_play_chime(void) {
    const double hz[2] = {880.0, 1174.66};
    const double secs[2] = {0.11, 0.16};
    native_play_tone("two-tone", hz, secs, 2);
}

static bool log_banner(const NotificationPayload& payload) {
    const char* log = std::getenv("HANABI_NOTIFY_LOG");
    if (log == nullptr || *log == 0) return false;
    if (FILE* f = std::fopen(log, "a")) {
        std::fprintf(f, "banner category=%s title=%s subtitle=%s sound=%d ids=",
                     payload.category.c_str(), payload.title.c_str(),
                     payload.subtitle.c_str(), payload.sound ? 1 : 0);
        for (std::size_t i = 0; i < payload.ids.size(); ++i)
            std::fprintf(f, "%s%s", i ? "," : "", payload.ids[i].c_str());
        std::fprintf(f, "\n");
        std::fclose(f);
    }
    return true;
}

static void post_notification(NotificationPayload payload) {
    if (payload.title.empty() || log_banner(payload)) return;
    if (!hanabi_is_bundled()) {
        g_notification_state.store(NotificationState::NonBundled);
        return;
    }
    const NotificationState state = g_notification_state.load();
    if (notification_allowed(state)) {
        deliver_notification(payload);
        return;
    }
    if (state == NotificationState::Denied || state == NotificationState::Error)
        return;
    {
        std::lock_guard<std::mutex> lock(g_notification_mu);
        g_pending_notifications.push_back(std::move(payload));
    }
    native_notifications_start();
}

void native_notify_banner(const NativeBanner* banner) {
    if (banner == nullptr || banner->title == nullptr) return;
    NotificationPayload payload;
    payload.title = banner->title;
    if (banner->subtitle != nullptr) payload.subtitle = banner->subtitle;
    if (banner->category != nullptr) payload.category = banner->category;
    for (int i = 0; i < banner->id_count; ++i)
        if (banner->ids != nullptr && banner->ids[i] != nullptr && *banner->ids[i])
            payload.ids.emplace_back(banner->ids[i]);
    payload.sound = banner->sound;
    post_notification(std::move(payload));
}

void native_notify(const char* title, const char* body, const char* thread_id,
                   bool sound) {
    if (title == nullptr) return;
    NotificationPayload payload;
    payload.title = title;
    if (body != nullptr) payload.body = body;
    payload.category = thread_id != nullptr && *thread_id ? "session.blocked" : "update";
    if (thread_id != nullptr && *thread_id) payload.ids.emplace_back(thread_id);
    payload.sound = sound;
    post_notification(std::move(payload));
}

// ---- Spoken alerts, Focus, the Dock badge and run music -------------------

void native_speak_alert(const char* text) {
    if (text == nullptr || *text == 0) return;
    if (const char* log = std::getenv("HANABI_SPEECH_LOG"); log != nullptr && *log) {
        if (FILE* f = std::fopen(log, "a")) {
            std::fprintf(f, "speak %s\n", text);
            std::fclose(f);
        }
        return;
    }
    static AVSpeechSynthesizer* voice = nil;
    if (voice == nil) voice = [[AVSpeechSynthesizer alloc] init];
    AVSpeechUtterance* utterance = [AVSpeechUtterance
        speechUtteranceWithString:[NSString stringWithUTF8String:text]];
    // The Mac's own voice at its own rate. Settings has no speech pane yet,
    // and inventing a rate here would be a choice nobody can undo.
    [voice speakUtterance:utterance];
}

int native_focus_state(void) {
    if (const char* t = std::getenv("HANABI_TEST_FOCUS"); t != nullptr) {
        if (std::string(t) == "on") return 1;
        if (std::string(t) == "off") return 0;
        return 2;
    }
    if (!hanabi_is_bundled()) return 2;
    INFocusStatusCenter* center = [INFocusStatusCenter defaultCenter];
    if (center.authorizationStatus != INFocusStatusAuthorizationStatusAuthorized)
        return 2;  // unknowable, which is not off
    NSNumber* focused = center.focusStatus.isFocused;
    if (focused == nil) return 2;
    return focused.boolValue ? 1 : 0;
}

void native_request_focus_permission(void) {
    if (std::getenv("HANABI_TEST_FOCUS") != nullptr || !hanabi_is_bundled()) return;
    [[INFocusStatusCenter defaultCenter]
        requestAuthorizationWithCompletionHandler:^(INFocusStatusAuthorizationStatus){}];
}

void native_set_dock_badge(int count) {
    static int shown = -2;
    if (count == shown) return;
    shown = count;
    if (const char* log = std::getenv("HANABI_BADGE_LOG"); log != nullptr && *log) {
        if (FILE* f = std::fopen(log, "a")) {
            std::fprintf(f, "badge %d\n", count);
            std::fclose(f);
        }
        return;
    }
    if (NSApp == nil) return;
    [NSApp dockTile].badgeLabel =
        count > 0 ? [NSString stringWithFormat:@"%d", count] : nil;
}

// A quiet synthesised loop, made here rather than shipped as a file: a slow
// arpeggio over a held root, low enough to sit under work. One buffer looped
// by the player node, so starting and stopping never allocates per frame.
void native_set_run_music(bool on) {
    static AVAudioEngine* engine = nil;
    static AVAudioPlayerNode* node = nil;
    static bool playing = false;
    if (on == playing) return;
    if (const char* log = std::getenv("HANABI_MUSIC_LOG"); log != nullptr && *log) {
        playing = on;
        if (FILE* f = std::fopen(log, "a")) {
            std::fprintf(f, "music %s\n", on ? "on" : "off");
            std::fclose(f);
        }
        return;
    }
    if (!on) {
        playing = false;
        [node stop];
        [engine stop];
        return;
    }
    const double rate = 44100.0;
    const double seconds = 8.0;
    AVAudioFormat* format = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:rate channels:1];
    if (engine == nil) {
        engine = [[AVAudioEngine alloc] init];
        node = [[AVAudioPlayerNode alloc] init];
        [engine attachNode:node];
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 270000
        if (@available(macOS 27.0, *)) {
            NSError* e = nil;
            if (![engine connect:node to:engine.mainMixerNode format:format error:&e]) return;
        } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            [engine connect:node to:engine.mainMixerNode format:format];
#pragma clang diagnostic pop
        }
#else
        [engine connect:node to:engine.mainMixerNode format:format];
#endif
    }
    const AVAudioFrameCount frames = static_cast<AVAudioFrameCount>(seconds * rate);
    AVAudioPCMBuffer* buffer = [[AVAudioPCMBuffer alloc] initWithPCMFormat:format frameCapacity:frames];
    if (buffer == nil) return;
    buffer.frameLength = frames;
    float* out = buffer.floatChannelData[0];
    static constexpr double kNotes[] = {220.0, 261.63, 329.63, 392.0,
                                        329.63, 261.63, 246.94, 196.0};
    for (AVAudioFrameCount i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / rate;
        const int step = static_cast<int>(t) % 8;
        const double in_step = t - std::floor(t);
        const double env = std::sin(M_PI * in_step);  // no click at a seam
        out[i] = static_cast<float>(
            0.045 * env * std::sin(2.0 * M_PI * kNotes[step] * t) +
            0.018 * std::sin(2.0 * M_PI * 110.0 * t));
    }
    NSError* err = nil;
    if (!engine.isRunning && ![engine startAndReturnError:&err]) return;
    [node scheduleBuffer:buffer
                  atTime:nil
                 options:AVAudioPlayerNodeBufferLoops
       completionHandler:nil];
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 270000
    if (@available(macOS 27.0, *)) {
        NSError* e = nil;
        if (![node playAndReturnError:&e]) return;
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [node play];
#pragma clang diagnostic pop
    }
#else
    [node play];
#endif
    playing = true;
}

// ===========================================================================
// 3. Spotlight / CoreSpotlight
// ===========================================================================

enum class SpotlightState {
    Idle,
    NonBundled,
    Indexing,
    Ready,
    Error,
    PersistentError,
};

static std::atomic<SpotlightState> g_spotlight_state{SpotlightState::Idle};

// Spotlight's own "never" answers: a malformed item, a wrong client state,
// a spent quota, or no index on this account. Anything else may pass, so the
// retry gate only stops for good on these.
static bool spotlight_refusal_is_persistent(NSError* error) {
    if (![error.domain isEqualToString:CSIndexErrorDomain]) return false;
    return error.code == CSIndexErrorCodeInvalidItemError ||
           error.code == CSIndexErrorCodeInvalidClientStateError ||
           error.code == CSIndexErrorCodeQuotaExceeded ||
           error.code == CSIndexErrorCodeIndexingUnsupported;
}

static NSString* spotlight_manifest_key(void) {
    return [NSString stringWithUTF8String:product_branding::kSpotlightManifestKey];
}

static NSString* spotlight_domain(void) {
    return [NSString stringWithUTF8String:product_branding::kSpotlightDomain];
}

static NSString* searchable_identifier(NSString* thread_id) {
    NSString* prefix = [NSString
        stringWithUTF8String:product_branding::kSpotlightIdentifierPrefix];
    return [prefix stringByAppendingString:thread_id];
}

void native_spotlight_sync(const NativeSpotlightItem* items, int count) {
    if (!hanabi_is_bundled()) {
        g_spotlight_state.store(SpotlightState::NonBundled);
        return;
    }
    if (count < 0 || (count > 0 && items == nullptr)) return;
    @autoreleasepool {
        NSMutableArray<CSSearchableItem*>* searchable =
            [NSMutableArray arrayWithCapacity:static_cast<NSUInteger>(count)];
        NSMutableArray<NSString*>* current =
            [NSMutableArray arrayWithCapacity:static_cast<NSUInteger>(count)];
        for (int i = 0; i < count; ++i) {
            if (items[i].id == nullptr || items[i].id[0] == '\0') continue;
            NSString* thread = [NSString stringWithUTF8String:items[i].id];
            NSString* unique = searchable_identifier(thread);
            NSString* title = items[i].title == nullptr
                ? @"Untitled thread"
                : [NSString stringWithUTF8String:items[i].title];
            NSString* url = items[i].url == nullptr
                ? @""
                : [NSString stringWithUTF8String:items[i].url];
            CSSearchableItemAttributeSet* attributes =
                [[[CSSearchableItemAttributeSet alloc]
                    initWithContentType:UTTypeContent] autorelease];
            attributes.title = title;
            attributes.displayName = title;
            // A date, never a preview: this is what tells two similarly named
            // threads apart without putting conversation content in a
            // system-wide index.
            if (items[i].updated_at > 0) {
                NSDateFormatter* formatter = [[[NSDateFormatter alloc] init] autorelease];
                formatter.dateStyle = NSDateFormatterMediumStyle;
                formatter.timeStyle = NSDateFormatterShortStyle;
                attributes.contentDescription = [formatter
                    stringFromDate:[NSDate dateWithTimeIntervalSince1970:
                                               static_cast<NSTimeInterval>(items[i].updated_at)]];
            }
            if (url.length > 0) attributes.contentURL = [NSURL URLWithString:url];
            CSSearchableItem* item = [[[CSSearchableItem alloc]
                initWithUniqueIdentifier:unique
                        domainIdentifier:spotlight_domain()
                            attributeSet:attributes] autorelease];
            [searchable addObject:item];
            [current addObject:unique];
        }

        // The standing result that starts a conversation. It is an action,
        // so its title says what Return does and its content type is not the
        // one conversations use. The identifier is reserved in a shape no
        // session id takes, and it rides every sync so the manifest sweep
        // cannot retract it.
        {
            NSString* unique = [spotlight_domain() stringByAppendingString:@".new-conversation"];
            CSSearchableItemAttributeSet* attributes =
                [[[CSSearchableItemAttributeSet alloc]
                    initWithContentType:UTTypeItem] autorelease];
            NSString* app = [NSString stringWithUTF8String:product_branding::kAppName];
            attributes.title = [NSString stringWithFormat:@"New %@ Conversation", app];
            attributes.displayName = attributes.title;
            attributes.contentDescription =
                [NSString stringWithFormat:@"Start a new conversation in %@", app];
            attributes.keywords = @[ [app lowercaseString], @"agent", @"chat", @"new conversation" ];
            attributes.contentURL = [NSURL URLWithString:
                [NSString stringWithFormat:@"%s://new", product_branding::kUrlScheme]];
            [searchable addObject:[[[CSSearchableItem alloc]
                                       initWithUniqueIdentifier:unique
                                               domainIdentifier:spotlight_domain()
                                                   attributeSet:attributes] autorelease]];
            [current addObject:unique];
        }

        NSArray<NSString*>* previous =
            [[NSUserDefaults standardUserDefaults] arrayForKey:spotlight_manifest_key()];
        if (previous == nil) previous = @[];
        NSSet<NSString*>* current_set = [NSSet setWithArray:current];
        NSMutableArray<NSString*>* removed = [NSMutableArray array];
        for (NSString* identifier in previous)
            if (![current_set containsObject:identifier]) [removed addObject:identifier];

        g_spotlight_state.store(SpotlightState::Indexing);
        CSSearchableIndex* index = [CSSearchableIndex defaultSearchableIndex];
        dispatch_group_t group = dispatch_group_create();
        auto failed = std::make_shared<std::atomic<bool>>(false);
        auto persistent = std::make_shared<std::atomic<bool>>(false);
        if (removed.count > 0) {
            dispatch_group_enter(group);
            [index deleteSearchableItemsWithIdentifiers:removed
                                      completionHandler:^(NSError* error) {
                if (error != nil) {
                    failed->store(true);
                    if (spotlight_refusal_is_persistent(error)) persistent->store(true);
                    NSLog(@"native_extras: Spotlight delete failed: %@",
                          error.localizedDescription);
                }
                dispatch_group_leave(group);
            }];
        }
        for (NSUInteger begin = 0; begin < searchable.count; begin += 500) {
            const NSUInteger length = MIN((NSUInteger)500, searchable.count - begin);
            NSArray<CSSearchableItem*>* batch =
                [searchable subarrayWithRange:NSMakeRange(begin, length)];
            dispatch_group_enter(group);
            [index indexSearchableItems:batch completionHandler:^(NSError* error) {
                if (error != nil) {
                    failed->store(true);
                    if (spotlight_refusal_is_persistent(error)) persistent->store(true);
                    NSLog(@"native_extras: Spotlight index failed: %@",
                          error.localizedDescription);
                }
                dispatch_group_leave(group);
            }];
        }
        dispatch_group_notify(group, dispatch_get_main_queue(), ^{
            if (failed->load()) {
                // The manifest stays where it was, so a refused retraction is
                // still owed on the retry rather than forgotten.
                g_spotlight_state.store(persistent->load() ? SpotlightState::PersistentError
                                                           : SpotlightState::Error);
                return;
            }
            [[NSUserDefaults standardUserDefaults]
                setObject:current forKey:spotlight_manifest_key()];
            g_spotlight_state.store(SpotlightState::Ready);
            HLOG(@"native_extras: Spotlight catalog synced (%lu indexed, %lu removed)",
                 (unsigned long)current.count, (unsigned long)removed.count);
        });
#if !OS_OBJECT_USE_OBJC
        dispatch_release(group);
#endif
    }
}

int native_spotlight_state(void) {
    return static_cast<int>(g_spotlight_state.load());
}

void native_spotlight_clear(void) {
    if (!hanabi_is_bundled()) return;
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:spotlight_manifest_key()];
    g_spotlight_state.store(SpotlightState::Indexing);
    [[CSSearchableIndex defaultSearchableIndex]
        deleteSearchableItemsWithDomainIdentifiers:@[ spotlight_domain() ]
                                 completionHandler:^(NSError* error) {
        g_spotlight_state.store(error == nil ? SpotlightState::Ready
                                             : (spotlight_refusal_is_persistent(error)
                                                    ? SpotlightState::PersistentError
                                                    : SpotlightState::Error));
        if (error != nil)
            NSLog(@"native_extras: Spotlight clear failed: %@", error.localizedDescription);
    }];
}

static const char* notification_state_text(NotificationState state) {
    switch (state) {
        case NotificationState::NotStarted: return "not-started";
        case NotificationState::NonBundled: return "non-bundled";
        case NotificationState::NotDetermined: return "not-determined";
        case NotificationState::Denied: return "denied";
        case NotificationState::Authorized: return "authorized";
        case NotificationState::Provisional: return "provisional";
        case NotificationState::Error: return "error";
    }
}

static const char* spotlight_state_text(SpotlightState state) {
    switch (state) {
        case SpotlightState::Idle: return "idle";
        case SpotlightState::NonBundled: return "non-bundled";
        case SpotlightState::Indexing: return "indexing";
        case SpotlightState::Ready: return "ready";
        case SpotlightState::Error: return "error";
        case SpotlightState::PersistentError: return "refused";
    }
}

static int test_permission(void) {
    const char* t = std::getenv("HANABI_TEST_PERMISSIONS");
    if (t == nullptr) return -1;
    if (std::string(t) == "allowed") return 1;
    if (std::string(t) == "denied") return 2;
    if (std::string(t) == "not-asked") return 3;
    return 0;
}

int native_permission_notifications(void) {
    if (const int t = test_permission(); t >= 0) return t;
    if (!hanabi_is_bundled()) return 4;
    // Re-ask the system at most every couple of seconds: Settings draws
    // this every frame, and a reader who just flipped the switch in System
    // Settings should see it change without relaunching.
    static std::atomic<long long> last{0};
    const long long now = (long long)std::time(nullptr);
    long long held = last.load();
    if (now - held >= 2 && last.compare_exchange_strong(held, now)) {
        [[UNUserNotificationCenter currentNotificationCenter]
            getNotificationSettingsWithCompletionHandler:^(
                UNNotificationSettings* settings) {
                g_notification_state.store(
                    notification_state(settings.authorizationStatus));
            }];
    }
    switch (g_notification_state.load()) {
        case NotificationState::Authorized:
        case NotificationState::Provisional: return 1;
        case NotificationState::Denied: return 2;
        case NotificationState::NotDetermined: return 3;
        case NotificationState::NonBundled: return 4;
        case NotificationState::NotStarted:
        case NotificationState::Error: return 0;
    }
    return 0;
}

int native_permission_screen_recording(void) {
    if (const int t = test_permission(); t >= 0) return t;
    // Preflight only. CGRequestScreenCaptureAccess is what puts the app in
    // the pane, and the first screenshot press already makes that call.
    return CGPreflightScreenCaptureAccess() ? 1 : 2;
}

int native_permission_accessibility(void) {
    if (const int t = test_permission(); t >= 0) return t;
    // No prompt option: asking here would spend a system dialog on a reader
    // who only opened the helper to look. The helper's button is the move.
    return AXIsProcessTrusted() ? 1 : 2;
}

void native_open_notifications_settings(void) {
    if (std::getenv("HANABI_TEST_PERMISSIONS") != nullptr) return;
    @autoreleasepool {
        NSURL* url = [NSURL URLWithString:
            @"x-apple.systempreferences:com.apple.Notifications-Settings.extension"];
        if (url != nil) [[NSWorkspace sharedWorkspace] openURL:url];
    }
}

void native_integration_status(char* out, int cap) {
    if (out == nullptr || cap <= 0) return;
    NSString* identifier = [[NSBundle mainBundle] bundleIdentifier];
    const char* bundle = identifier == nil ? "none" : [identifier UTF8String];
    std::snprintf(
        out, static_cast<size_t>(cap),
        "bundle=%s notifications=%s spotlight=%s scheme=%s "
        "notification-prefix=%s spotlight-domain=%s",
        bundle, notification_state_text(g_notification_state.load()),
        spotlight_state_text(g_spotlight_state.load()),
        product_branding::kUrlScheme, product_branding::kNotificationPrefix,
        product_branding::kSpotlightDomain);
    out[cap - 1] = '\0';
}

void native_simulate_notification_click(const char* thread_id) {
    if (thread_id == nullptr) return;
    set_pending_open_thread(std::string(thread_id));
}

// ===========================================================================
// 4. Spotlight deep-link — open a thread from a hanabi://thread/<id> URL
// ===========================================================================
//
// Tapping a CoreSpotlight result (or any hanabi://thread/<id> open) is
// delivered to a non-App-Store app via the classic Apple-event route:
// kInternetEventClass / kAEGetURL. We register a handler on the shared
// NSAppleEventManager, parse the thread id out of the URL, and stash it behind
// a mutex-guarded pending slot. The C++ frame loop drains it via
// native_take_open_thread() and sets AppComponent::requestOpenTab.
//
// This is the read/handle half; the app must also DECLARE the scheme in its
// Info.plist (CFBundleURLTypes -> hanabi) so LaunchServices routes the URL
// here — done in the `bundle` target. Works from the bundle; harmless (just
// never fires) for the bare dev binary since nothing registers the scheme.

static std::mutex g_open_thread_mu;
static std::deque<std::string> g_pending_open_threads;
static std::deque<std::pair<std::string, std::string>> g_pending_replies;

// A queue, because a batched banner opens several tabs and the frame loop
// takes one a frame. The old single slot kept the last intent, which was
// right for a URL and would have thrown a tap's other chats away.
static void queue_pending_open_threads(const std::vector<std::string>& ids) {
    std::lock_guard<std::mutex> lk(g_open_thread_mu);
    for (const auto& id : ids)
        if (!id.empty()) g_pending_open_threads.push_back(id);
}
static void set_pending_open_thread(const std::string& id) {
    queue_pending_open_threads({id});
}
static void queue_notification_reply(const std::string& id, const std::string& text) {
    if (id.empty() || text.empty()) return;
    std::lock_guard<std::mutex> lk(g_open_thread_mu);
    g_pending_replies.emplace_back(id, text);
}
bool native_take_notification_reply(char* id, int id_cap, char* text, int text_cap) {
    if (id == nullptr || text == nullptr || id_cap <= 0 || text_cap <= 0) return false;
    std::pair<std::string, std::string> reply;
    {
        std::lock_guard<std::mutex> lk(g_open_thread_mu);
        if (g_pending_replies.empty()) return false;
        reply = std::move(g_pending_replies.front());
        g_pending_replies.pop_front();
    }
    std::strncpy(id, reply.first.c_str(), static_cast<size_t>(id_cap - 1));
    id[id_cap - 1] = '\0';
    std::strncpy(text, reply.second.c_str(), static_cast<size_t>(text_cap - 1));
    text[text_cap - 1] = '\0';
    return true;
}
void native_simulate_notification_tap(const char* const* ids, int count) {
    std::vector<std::string> all;
    for (int i = 0; i < count; ++i)
        if (ids != nullptr && ids[i] != nullptr) all.emplace_back(ids[i]);
    const auto route = hanabi::notify::route_tap(all);
    std::vector<std::string> opening = route.behind;
    if (!route.focus.empty()) opening.push_back(route.focus);
    queue_pending_open_threads(opening);
}
void native_simulate_notification_reply(const char* thread_id, const char* text) {
    if (thread_id != nullptr && text != nullptr)
        queue_notification_reply(thread_id, text);
}

// Parse the thread id from hanabi://thread/<id> (also tolerates
// hanabi:thread/<id> and a trailing slash/query). Returns "" if not a match.
static std::string parse_scheme_url(NSString* url, const char* host) {
    if (url == nil) return std::string();
    std::string s([url UTF8String] ? [url UTF8String] : "");
    const std::string pfx1 =
        std::string(product_branding::kUrlScheme) + "://" + host + "/";
    const std::string pfx2 =
        std::string(product_branding::kUrlScheme) + ":" + host + "/";
    std::string id;
    if (s.rfind(pfx1, 0) == 0)
        id = s.substr(pfx1.size());
    else if (s.rfind(pfx2, 0) == 0)
        id = s.substr(pfx2.size());
    else
        return std::string();
    // Trim a trailing '/' and anything after a '?' or '#'.
    auto cut = id.find_first_of("?#");
    if (cut != std::string::npos) id = id.substr(0, cut);
    while (!id.empty() && id.back() == '/') id.pop_back();
    NSString* encoded = [NSString stringWithUTF8String:id.c_str()];
    NSString* decoded = [encoded stringByRemovingPercentEncoding];
    const char* value = decoded == nil ? nullptr : [decoded UTF8String];
    return value == nullptr ? std::string() : std::string(value);
}

static std::atomic<bool> g_pending_open_new{false};

bool native_take_open_new(void) { return g_pending_open_new.exchange(false); }

static bool parse_new_url(NSString* url) {
    if (url == nil) return false;
    const std::string s([url UTF8String] ? [url UTF8String] : "");
    const std::string scheme = product_branding::kUrlScheme;
    return s == scheme + "://new" || s == scheme + "://new/" || s == scheme + ":new";
}

static std::mutex g_open_settings_mu;
static std::string g_pending_open_settings;

static void set_pending_open_settings(const std::string& pane) {
    if (pane.empty()) return;
    std::lock_guard<std::mutex> lk(g_open_settings_mu);
    g_pending_open_settings = pane;
}

bool native_take_open_settings(char* out, int cap) {
    if (out == nullptr || cap <= 0) return false;
    std::string pane;
    {
        std::lock_guard<std::mutex> lk(g_open_settings_mu);
        if (g_pending_open_settings.empty()) return false;
        pane.swap(g_pending_open_settings);
    }
    std::strncpy(out, pane.c_str(), static_cast<size_t>(cap - 1));
    out[cap - 1] = '\0';
    return true;
}

@interface HanabiURLHandler : NSObject
- (void)handleGetURLEvent:(NSAppleEventDescriptor*)event
           withReplyEvent:(NSAppleEventDescriptor*)reply;
@end

@implementation HanabiURLHandler
- (void)handleGetURLEvent:(NSAppleEventDescriptor*)event
           withReplyEvent:(NSAppleEventDescriptor*)reply {
    (void)reply;
    NSString* urlStr =
        [[event paramDescriptorForKeyword:keyDirectObject] stringValue];
    if (parse_new_url(urlStr)) {
        g_pending_open_new.store(true);
        [NSApp activateIgnoringOtherApps:YES];
        return;
    }
    if (std::string pane = parse_scheme_url(urlStr, "settings");
        !pane.empty()) {
        set_pending_open_settings(pane);
        NSLog(@"native_extras: %s://settings open -> pane=%s",
              product_branding::kUrlScheme, pane.c_str());
        [NSApp activateIgnoringOtherApps:YES];
        return;
    }
    std::string id = parse_scheme_url(urlStr, "thread");
    if (id.empty()) return;
    set_pending_open_thread(id);
    NSLog(@"native_extras: %s://thread open -> id=%s",
          product_branding::kUrlScheme, id.c_str());
    // Bring hanabi forward so the opened thread is visible.
    [NSApp activateIgnoringOtherApps:YES];
}
@end

static HanabiURLHandler* g_url_handler = nil;

void native_simulate_open_url(const char* url) {
    if (url == nullptr) return;
    NSString* value = [NSString stringWithUTF8String:url];
    if (parse_new_url(value)) g_pending_open_new.store(true);
    set_pending_open_settings(parse_scheme_url(value, "settings"));
    set_pending_open_thread(parse_scheme_url(value, "thread"));
}

void native_openurl_install(void) {
    if (g_url_handler != nil) return;   // already installed
    if (NSApp == nil) return;           // needs the app object
    g_url_handler = [[HanabiURLHandler alloc] init];
    [[NSAppleEventManager sharedAppleEventManager]
        setEventHandler:g_url_handler
            andSelector:@selector(handleGetURLEvent:withReplyEvent:)
          forEventClass:kInternetEventClass
             andEventID:kAEGetURL];
    NSLog(@"native_extras: %s:// URL handler installed",
          product_branding::kUrlScheme);
}

bool native_take_open_thread(char* out, int cap) {
    if (out == nullptr || cap <= 0) return false;
    std::string id;
    {
        std::lock_guard<std::mutex> lk(g_open_thread_mu);
        if (g_pending_open_threads.empty()) return false;
        id = std::move(g_pending_open_threads.front());
        g_pending_open_threads.pop_front();
    }
    std::strncpy(out, id.c_str(), static_cast<size_t>(cap - 1));
    out[cap - 1] = '\0';
    return true;
}

// ====================================================================
// 6. Image attachments — clipboard paste + file drop
// ====================================================================
//
// Both halves answer with a PATH (see the contract in native_extras.h). The
// C++ core never sees an NSImage, an NSPasteboard or an NSDraggingInfo.
//
// WHY A CATEGORY ON MTKView, and not the library's own file drop, a window
// delegate or an overlay view. afterhours can turn sokol's drop on now
// (RunConfig::enable_file_drop), and that queue was measured before this was
// kept: sokol registers the WINDOW, hands back bare paths, and has no
// draggingEntered of ours to run -- so there's no pointer location to route
// a drop to the pane under it, no hover to highlight with, and no image data
// for a picture dragged out of a browser. Of the ways to get all of that
// into a window we don't own:
//   * replacing the window's delegate would take sokol's resize/close
//     callbacks away from it;
//   * an overlay NSView registered for dragged types has to be hit-testable
//     to be found as a drag destination, and a hit-testable view over the
//     content view eats every mouse event the UI needs;
//   * a category adding the NSDraggingDestination methods to the content
//     view's class costs nothing else: this process has exactly one MTKView,
//     sokol's, and the registration below turns the behaviour on.
//
// WHAT WAS ACTUALLY BROKEN, measured with real cross-process drags onto the
// running app rather than guessed from the vendor source. Sokol's registered
// window does NOT swallow the drop -- AppKit hit-tests first, and the
// registered content view won every drag, including ones it then refused.
// A plain supported file worked all along. The failures were ours:
//   * draggingEntered answered None to any file the message route doesn't
//     take, so AppKit showed a prohibition sign and never delivered it. A
//     zip, a log or a movie did nothing and said nothing, and a mixed drop
//     staged the good files while the rest vanished without a word;
//   * the view asked for file URLs alone, so pixels dragged out of a browser
//     had no destination in hanabi at all, though pasting them worked;
//   * install took whichever window was main, key, or first visible, and if
//     that one wasn't Metal it marked itself done anyway;
//   * the queue carried no location, so every drop went to the focused pane
//     however clearly the person had aimed at the other one, and nothing
//     highlighted while a drag hovered.
// Accepting the drop and explaining it in the composer fixes the first two
// where the explanation already lives.
//
// That measurement still wasn't a gate, and the reader kept hitting drops
// that did nothing. The bridge test hands a pasteboard it built to the view
// classes and calls the destination methods itself, so it can't see AppKit
// resolve a destination, a source that writes its files lazily, an inactive
// window, or a frame loop that has gone quiet. The windowed smoke now drags
// real files in from another process with the cursor itself, at the real
// frame cadence, and sends what landed; the bridge test keeps the cases a
// cursor can't spell as clearly. Hanabi also leaves sokol's dragndrop flag
// off, which doesn't stop sokol registering its window in init, so install
// unregisters that window and the content view stays the one destination a
// drop can find.

#import <MetalKit/MetalKit.h>

#include <dlfcn.h>

// The file types the journal server's message route accepts today. Only the
// hover and the pasteboard paste ask any more -- a drop arrives whatever it
// is, so intake can name what it refused.
static bool hanabi_is_attachment_path(NSString* path) {
    if (path == nil) return false;
    const char* value = [path fileSystemRepresentation];
    return value != nullptr &&
           !api::attachments::media_type_for_path(value).empty();
}

static std::string write_temp_png(NSData* png, std::string_view ext);

// ---- the pending-drop queue (AppKit writes, the frame loop drains) ---------
struct HanabiPendingDrop {
    std::string path;
    NativeDropPoint where;
};
static std::mutex g_drop_mu;
static std::vector<HanabiPendingDrop> g_pending_drops;  // guarded by g_drop_mu
static NativeDropHover g_drop_hover;                    // guarded by g_drop_mu
static bool g_drop_activity = false;                    // guarded by g_drop_mu

static void push_dropped_path(const std::string& path,
                              NativeDropPoint where = {}) {
    if (path.empty()) return;
    std::lock_guard<std::mutex> lk(g_drop_mu);
    // A drop the frame loop has not drained yet is not thrown away, but a user
    // who drags a folder of a hundred images should not be able to make this
    // grow without bound: the composer caps what it will hold anyway, and the
    // count cap's notice still fires well before this one bites.
    if (g_pending_drops.size() >= 16) return;
    g_pending_drops.push_back({path, where});
    g_drop_activity = true;
}

static void set_drop_hover(NativeDropHover hover) {
    std::lock_guard<std::mutex> lk(g_drop_mu);
    g_drop_hover = hover;
    g_drop_activity = true;
}

static NSArray<NSURL*>* hanabi_dragged_files(id<NSDraggingInfo> sender) {
    NSPasteboard* board = [sender draggingPasteboard];
    NSArray<NSURL*>* urls = [board
        readObjectsForClasses:@[ [NSURL class] ]
                      options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    if ([urls count] > 0) return urls;
    // Sources differ in what they actually write behind a file-URL type:
    // some carry the old filenames list, some only the URL string on each
    // item. Reading one spelling and calling the rest empty is how a drop
    // AppKit delivered still staged nothing.
    NSMutableArray<NSURL*>* out = [NSMutableArray array];
    id names = [board propertyListForType:@"NSFilenamesPboardType"];
    if ([names isKindOfClass:[NSArray class]])
        for (id name in names)
            if ([name isKindOfClass:[NSString class]] && [name length] > 0)
                [out addObject:[NSURL fileURLWithPath:name]];
    if ([out count] > 0) return out;
    for (NSPasteboardItem* item in [board pasteboardItems]) {
        NSString* text = [item stringForType:NSPasteboardTypeFileURL];
        NSURL* url = [text length] > 0 ? [NSURL URLWithString:text] : nil;
        if (url != nil && [url isFileURL]) [out addObject:url];
    }
    return out;
}

static bool hanabi_pasteboard_has_files(NSPasteboard* board) {
    return [[board types] containsObject:NSPasteboardTypeFileURL] ||
           [[board types] containsObject:@"NSFilenamesPboardType"];
}

static bool hanabi_pasteboard_has_image(NSPasteboard* board) {
    for (const hanabi::paste_image::Kind& k : hanabi::paste_image::kPreferred)
        if ([[board types] containsObject:
                [NSString stringWithUTF8String:std::string(k.uti).c_str()]])
            return true;
    return [[board types] containsObject:NSPasteboardTypeTIFF];
}

// Pixels with no file behind them get one, in their own format where the
// pasteboard offers it. Size is intake's call, not this one's: an oversize
// picture should earn the composer's sentence, not vanish here.
static std::string hanabi_image_file_from_pasteboard(NSPasteboard* board) {
    for (const hanabi::paste_image::Kind& k : hanabi::paste_image::kPreferred) {
        NSData* data = [board dataForType:[NSString stringWithUTF8String:std::string(k.uti).c_str()]];
        if (data != nil && [data length] > 0) return write_temp_png(data, k.extension);
    }
    NSImage* img = [[NSImage alloc] initWithPasteboard:board];
    if (img == nil) return std::string();
    NSData* tiff = [img TIFFRepresentation];
    if (tiff == nil) return std::string();
    NSBitmapImageRep* rep = [NSBitmapImageRep imageRepWithData:tiff];
    if (rep == nil) return std::string();
    return write_temp_png([rep representationUsingType:NSBitmapImageFileTypePNG
                                            properties:@{}],
                          hanabi::paste_image::kFallbackExtension);
}

@interface MTKView (HanabiFileDrop) <NSDraggingDestination>
@end

@implementation MTKView (HanabiFileDrop)

// The drag's point in the space the UI lays out in: content points, top-left
// origin. draggingLocation is window base, bottom-left, and converting
// through the view keeps that honest if the shell ever insets the content.
- (NativeDropPoint)hanabiDropPoint:(id<NSDraggingInfo>)sender {
    const NSPoint point = [self convertPoint:[sender draggingLocation] fromView:nil];
    NativeDropPoint where;
    where.x = static_cast<float>(point.x);
    where.y = static_cast<float>([self bounds].size.height - point.y);
    where.has_location = true;
    return where;
}

// The canvas takes the first press too. Sokol's view doesn't say so, and
// AppKit's default is to spend a press on an inactive window on activation
// alone -- so a reader who came back from another app and went straight for
// a tab dragged nothing, however carefully they aimed.
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    (void)event;
    return YES;
}

// Say yes to anything we can either stage or explain. Answering None is what
// made an unsupported file look like hanabi didn't take drops at all.
//
// The types decide, not the data behind them. This used to read the files
// out of the pasteboard here and answer None when that read came back empty,
// which is a promise a lazy or promised source hasn't filled in yet -- and
// None at entered is final, because AppKit doesn't ask a destination that
// refused. Registration already narrowed what can arrive; perform is where
// the data has to be real.
- (NSDragOperation)hanabiDragOperation:(id<NSDraggingInfo>)sender {
    NSPasteboard* board = [sender draggingPasteboard];
    const bool files = hanabi_pasteboard_has_files(board);
    NSArray<NSURL*>* urls = files ? hanabi_dragged_files(sender) : @[];
    const bool image = !files && hanabi_pasteboard_has_image(board);
    if (!files && !image) {
        set_drop_hover(NativeDropHover{});
        return NSDragOperationNone;
    }
    const NativeDropPoint where = [self hanabiDropPoint:sender];
    NativeDropHover hover;
    hover.active = true;
    hover.x = where.x;
    hover.y = where.y;
    hover.count = image ? 1
                  : [urls count] > 0 ? static_cast<int>([urls count])
                                     : std::max(1, static_cast<int>([[board pasteboardItems] count]));
    // Unknown until perform reads it, and unknown isn't unsupported.
    hover.supported = image || [urls count] == 0;
    for (NSURL* u in urls)
        if (hanabi_is_attachment_path([u path])) hover.supported = true;
    set_drop_hover(hover);
    return NSDragOperationCopy;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    const NSDragOperation op = [self hanabiDragOperation:sender];
    if (getenv("HANABI_DRAG_LOG"))
        NSLog(@"[drag] entered view=%@ op=%lu loc=%@ types=%@ files=%lu source=%@ mask=%lu",
              [self className], (unsigned long)op,
              NSStringFromPoint([sender draggingLocation]),
              [[sender draggingPasteboard] types],
              (unsigned long)[hanabi_dragged_files(sender) count],
              [sender draggingSource],
              (unsigned long)[sender draggingSourceOperationMask]);
    return op;
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
    return [self hanabiDragOperation:sender];
}

- (BOOL)wantsPeriodicDraggingUpdates { return YES; }

- (void)draggingExited:(id<NSDraggingInfo>)sender {
    (void)sender;
    set_drop_hover(NativeDropHover{});
}

- (void)draggingEnded:(id<NSDraggingInfo>)sender {
    (void)sender;
    set_drop_hover(NativeDropHover{});
}

- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)sender {
    (void)sender;
    return YES;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    const NativeDropPoint where = [self hanabiDropPoint:sender];
    set_drop_hover(NativeDropHover{});
    int taken = 0;
    for (NSURL* u in hanabi_dragged_files(sender)) {
        const char* p = [[u path] fileSystemRepresentation];
        if (p == nullptr) continue;
        push_dropped_path(std::string(p), where);
        ++taken;
    }
    if (taken == 0) {
        const std::string image =
            hanabi_image_file_from_pasteboard([sender draggingPasteboard]);
        if (!image.empty()) {
            push_dropped_path(image, where);
            ++taken;
        }
    }
    if (getenv("HANABI_DRAG_LOG"))
        NSLog(@"[drag] perform view=%@ taken=%d where=%.0f,%.0f", [self className],
              taken, where.x, where.y);
    if (taken > 0) {
        NSLog(@"native_extras: file drop -> %d file(s)", taken);
        // The drop doesn't wait on the display link. An inactive or partly
        // covered window can have its frames paused, and intake runs in a
        // frame, so a file let go over one sat in the queue until something
        // else happened to draw. One synchronous frame on the next run-loop
        // turn stages it now; the guard inside refuses a nested one.
        dispatch_async(dispatch_get_main_queue(), ^{
            // By lookup, because the native-extras unit test links this
            // file without sokol: there, no frame exists to drive.
            using Drive = int (*)(void);
            if (const Drive drive =
                    reinterpret_cast<Drive>(dlsym(RTLD_DEFAULT, "metal_drive_one_frame")))
                drive();
        });
    }
    return taken > 0;
}

@end

// The Metal window, found by what it IS rather than by where it stood in
// the window order on the first frame. Main and key come first only to keep
// a second Metal window, if one ever exists, from winning by list order.
static NSWindow* hanabi_metal_window(void) {
    NSMutableArray<NSWindow*>* candidates = [NSMutableArray array];
    if ([NSApp mainWindow] != nil) [candidates addObject:[NSApp mainWindow]];
    if ([NSApp keyWindow] != nil) [candidates addObject:[NSApp keyWindow]];
    [candidates addObjectsFromArray:[NSApp windows]];
    for (NSWindow* candidate in candidates)
        if ([[candidate contentView] isKindOfClass:[MTKView class]])
            return candidate;
    return nil;
}

// The press a drag out can begin from. AppKit wants the event that started
// the gesture, and the UI only decides a press has become a drag a frame
// or two later, by which time the event is gone unless somebody kept it.
// A local monitor is that somebody: it holds the last press or drag on the
// Metal window and changes nothing about how the event is delivered.
static NSEvent* g_press_event = nil;
static void hanabi_keep_press_events(void) {
    static id monitor = nil;
    if (monitor != nil) return;
    monitor = [[NSEvent
        addLocalMonitorForEventsMatchingMask:(NSEventMaskLeftMouseDown |
                                              NSEventMaskLeftMouseDragged)
                                     handler:^NSEvent*(NSEvent* event) {
                                         if ([[[event window] contentView]
                                                 isKindOfClass:[MTKView class]]) {
                                             [g_press_event release];
                                             g_press_event = [event retain];
                                         }
                                         return event;
                                     }] retain];
}

void native_filedrop_install(void) {
    static bool installed = false;
    if (installed) return;
    @autoreleasepool {
        NSWindow* window = hanabi_metal_window();
        if (window == nil) {
            HLOG(@"native_extras: filedrop install deferred (no Metal window yet)");
            return;  // not installed -- the caller retries next frame
        }
        // One destination. Sokol registered the window in its init and would
        // collect a drop that missed the content view into a buffer nobody
        // enabled, which is a drop that looked accepted and went nowhere.
        [window unregisterDraggedTypes];
        NSMutableArray<NSString*>* types = [NSMutableArray
            arrayWithObjects:NSPasteboardTypeFileURL, @"NSFilenamesPboardType", nil];
        for (const hanabi::paste_image::Kind& k : hanabi::paste_image::kPreferred)
            [types addObject:[NSString stringWithUTF8String:std::string(k.uti).c_str()]];
        [types addObject:NSPasteboardTypeTIFF];
        [[window contentView] registerForDraggedTypes:types];
        hanabi_keep_press_events();
        installed = true;
        NSLog(@"native_extras: file-drop destination installed (attachments)");
    }
}

bool native_dropped_image_pending(void) {
    std::lock_guard<std::mutex> lk(g_drop_mu);
    return !g_pending_drops.empty();
}

bool native_take_dropped_file(char* out, int cap, NativeDropPoint* where) {
    if (out == nullptr || cap <= 0) return false;
    HanabiPendingDrop drop;
    {
        std::lock_guard<std::mutex> lk(g_drop_mu);
        if (g_pending_drops.empty()) return false;
        drop = g_pending_drops.front();
        g_pending_drops.erase(g_pending_drops.begin());
    }
    std::strncpy(out, drop.path.c_str(), static_cast<size_t>(cap - 1));
    out[cap - 1] = '\0';
    if (where != nullptr) *where = drop.where;
    return true;
}

bool native_take_dropped_image(char* out, int cap) {
    return native_take_dropped_file(out, cap, nullptr);
}

void native_file_drop_hover(NativeDropHover* out) {
    if (out == nullptr) return;
    std::lock_guard<std::mutex> lk(g_drop_mu);
    *out = g_drop_hover;
}

bool native_file_drop_activity(void) {
    std::lock_guard<std::mutex> lk(g_drop_mu);
    const bool activity = g_drop_activity || !g_pending_drops.empty();
    g_drop_activity = false;
    return activity;
}

void native_simulate_file_drop(const char* path) {
    if (path == nullptr || path[0] == '\0') return;
    push_dropped_path(std::string(path));
}

void native_simulate_file_drop_at(const char* path, float x, float y) {
    if (path == nullptr || path[0] == '\0') return;
    NativeDropPoint where;
    where.x = x;
    where.y = y;
    where.has_location = true;
    push_dropped_path(std::string(path), where);
}

void native_simulate_file_drop_hover(float x, float y, bool active) {
    NativeDropHover hover;
    hover.active = active;
    hover.x = x;
    hover.y = y;
    hover.supported = true;
    hover.count = active ? 1 : 0;
    set_drop_hover(hover);
}

int native_pick_attachments(void) {
    if (const char* test = std::getenv("HANABI_PICK_FILE_TEST");
        test != nullptr && test[0] != '\0') {
        const std::string paths(test);
        int accepted = 0;
        std::size_t start = 0;
        while (start <= paths.size()) {
            const std::size_t end = paths.find(';', start);
            const std::string path = paths.substr(
                start, end == std::string::npos ? std::string::npos
                                                : end - start);
            if (!path.empty()) {
                push_dropped_path(path);
                ++accepted;
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
        return accepted;
    }
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.canChooseDirectories = NO;
        panel.canChooseFiles = YES;
        panel.allowsMultipleSelection = YES;
        panel.prompt = @"Attach";
        [NSApp activateIgnoringOtherApps:YES];
        if ([panel runModal] != NSModalResponseOK) return 0;
        int accepted = 0;
        // Whatever was picked, like a drop: intake stages what it can and
        // says why about the rest, instead of the panel closing on nothing.
        for (NSURL* url in [panel URLs]) {
            const char* path = [[url path] fileSystemRepresentation];
            if (path == nullptr) continue;
            push_dropped_path(path);
            ++accepted;
        }
        return accepted;
    }
}

// ---- clipboard ------------------------------------------------------------

// Where a paste is read from. The general pasteboard in every real run; a
// NAMED one when HANABI_PASTEBOARD_NAME is set, which is how this path gets
// exercised by hand without writing over whatever the user has copied (the
// scripted harness cannot press a Cmd chord — afterhours_gaps.md #49 — so a
// paste test is a manual one, and a manual test must not cost the user their
// clipboard).
static NSPasteboard* hanabi_paste_source(void) {
    const char* name = getenv("HANABI_PASTEBOARD_NAME");
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
    // The test binary never touches the user's general pasteboard, in any
    // input mode: the runner names a private board per script, and a run
    // without one -- or one naming the general board -- is refused, never
    // fallen back from.
    if (name == nullptr ||
        !hanabi::native_e2e::is_private_pasteboard_name(std::string_view(name))) {
        std::fprintf(stderr,
                     "[e2e] refusing to read a pasteboard: HANABI_PASTEBOARD_NAME must be in the "
                     "runner's private namespace (hanabi-e2e-...) in a test build (got '%s')\n",
                     name == nullptr ? "" : name);
        std::abort();
    }
    return [NSPasteboard pasteboardWithName:[NSString stringWithUTF8String:name]];
#else
    if (name != nullptr && name[0] != '\0')
        return [NSPasteboard pasteboardWithName:[NSString
                                                    stringWithUTF8String:name]];
    return [NSPasteboard generalPasteboard];
#endif
}

// Raw pasted pixels have no file behind them, so give them one: a PNG under
// the temp dir, named uniquely so two pastes never collide. Returns "" if the
// data cannot be turned into a PNG or cannot be written.
static std::string write_temp_png(NSData* png,
                                  std::string_view ext = hanabi::paste_image::kFallbackExtension) {
    if (png == nil || [png length] == 0) return std::string();
    NSString* dir = NSTemporaryDirectory();
    NSString* prefix = [NSString
        stringWithUTF8String:product_branding::kStorageName];
    NSString* name = [NSString stringWithFormat:@"%@-paste-%@%s", prefix,
        [[NSUUID UUID] UUIDString], std::string(ext).c_str()];
    NSString* path = [dir stringByAppendingPathComponent:name];
    NSError* err = nil;
    if (![png writeToFile:path options:NSDataWritingAtomic error:&err]) {
        NSLog(@"native_extras: could not write pasted image: %@", err);
        return std::string();
    }
    const char* p = [path UTF8String];
    return p != nullptr ? std::string(p) : std::string();
}

static std::string g_paste_refusal;

const char* native_take_clipboard_image_refusal(void) {
    static std::string handed;
    if (const char* test = std::getenv("HANABI_PASTE_IMAGE_REFUSE_TEST");
        test != nullptr && test[0] != '\0' && g_paste_refusal.empty())
        g_paste_refusal = std::string(hanabi::paste_image::kRefusalSentence);
    handed = g_paste_refusal;
    g_paste_refusal.clear();
    return handed.c_str();
}

bool native_take_clipboard_image(char* out, int cap) {
    if (out == nullptr || cap <= 0) return false;
    g_paste_refusal.clear();
    if (const char* test = std::getenv("HANABI_PASTE_IMAGE_REFUSE_TEST");
        test != nullptr && test[0] != '\0')
        return false;
    // TEST HOOK, the same shape as HANABI_PICK_FILE_TEST and HANABI_DROP_TEST:
    // a scripted paste. Deliberately NOT one-shot -- the whole point of the
    // focus gate is that the same clipboard is asked twice and only one of the
    // two asks stages, so a hook that answered once would make the gated arm
    // pass for the wrong reason.
    if (const char* test = std::getenv("HANABI_PASTE_IMAGE_TEST");
        test != nullptr && test[0] != '\0') {
        std::strncpy(out, test, static_cast<size_t>(cap - 1));
        out[cap - 1] = '\0';
        return true;
    }
    @autoreleasepool {
        NSPasteboard* pb = hanabi_paste_source();
        if (pb == nil) return false;

        // 1. An image FILE copied in Finder. It already lives somewhere; a
        // temp copy would only be a second name for the same pixels.
        NSArray<NSURL*>* urls = [pb
            readObjectsForClasses:@[ [NSURL class] ]
                          options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
        for (NSURL* u in urls) {
            if (!hanabi_is_attachment_path([u path])) continue;
            const char* p = [[u path] UTF8String];
            if (p == nullptr) continue;
            std::strncpy(out, p, static_cast<size_t>(cap - 1));
            out[cap - 1] = '\0';
            return true;
        }

        // 2. Raw image data — a screenshot (Cmd+Ctrl+Shift+4), an image copied
        // from a browser. PNG if the pasteboard has it; otherwise anything
        // NSImage can read is re-encoded, because the chip and every future
        // send path want ONE format rather than whatever the source felt like.
        NSData* png = nil;
        std::string_view ext = hanabi::paste_image::kFallbackExtension;
        for (const hanabi::paste_image::Kind& k : hanabi::paste_image::kPreferred) {
            NSData* data = [pb dataForType:[NSString stringWithUTF8String:std::string(k.uti).c_str()]];
            if (data == nil || [data length] == 0) continue;
            switch (hanabi::paste_image::decide(k.uti, [data length],
                                                api::attachments::kMaxFileBytes)) {
                case hanabi::paste_image::Decision::KeepOriginal:
                    png = data;
                    ext = k.extension;
                    break;
                case hanabi::paste_image::Decision::Refuse:
                    NSLog(@"native_extras: pasted %s is %lu bytes, over the attachment cap; not flattened",
                          std::string(k.uti).c_str(), (unsigned long)[data length]);
                    g_paste_refusal = std::string(hanabi::paste_image::kRefusalSentence);
                    return false;
                case hanabi::paste_image::Decision::Reencode:
                    break;
            }
            break;
        }
        if (png == nil) {
            NSImage* img = [[NSImage alloc] initWithPasteboard:pb];
            if (img == nil) return false;
            NSData* tiff = [img TIFFRepresentation];
            if (tiff == nil) return false;
            NSBitmapImageRep* rep = [NSBitmapImageRep imageRepWithData:tiff];
            if (rep == nil) return false;
            png = [rep representationUsingType:NSBitmapImageFileTypePNG
                                    properties:@{}];
        }
        const std::string path = write_temp_png(png, ext);
        if (path.empty()) return false;
        std::strncpy(out, path.c_str(), static_cast<size_t>(cap - 1));
        out[cap - 1] = '\0';
        NSLog(@"native_extras: pasted image -> %s", path.c_str());
        return true;
    }
}

// ===========================================================================
// 7. Native file picker (NSOpenPanel)
// ===========================================================================
//
// Unlike everything above it, this one is not a latch the frame loop drains:
// a picker is a QUESTION, asked at the moment of a click and answered before
// the click is finished. runModal blocks the caller — the UI freezes behind
// the panel, which is exactly what a modal sheet looks like everywhere else on
// this OS — and the answer is returned, so no app state is touched from here.
// The single-owner rule is kept: the caller writes what it learns.

bool native_pick_directory(const char* prompt, char* out, int cap) {
    if (out == nullptr || cap <= 0) return false;
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.canChooseDirectories = YES;
        panel.canChooseFiles = NO;
        panel.allowsMultipleSelection = NO;
        // A destination the user is allowed to invent: exporting into a folder
        // that does not exist yet is a reasonable thing to want.
        panel.canCreateDirectories = YES;
        if (prompt != nullptr && prompt[0] != '\0')
            panel.prompt = [NSString stringWithUTF8String:prompt];

        // A bare executable is not a foreground app until it says so; without
        // this the panel can open behind the window it belongs to.
        [NSApp activateIgnoringOtherApps:YES];

        if ([panel runModal] != NSModalResponseOK) return false;
        NSURL* url = [[panel URLs] firstObject];
        if (url == nil) return false;
        const char* path = [[url path] UTF8String];
        if (path == nullptr || path[0] == '\0') return false;
        std::strncpy(out, path, static_cast<size_t>(cap - 1));
        out[cap - 1] = '\0';
        NSLog(@"native_extras: export destination chosen -> %s", out);
        return true;
    }
}

bool native_pick_file(const char* prompt, char* out, int cap) {
    if (out == nullptr || cap <= 0) return false;
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.canChooseDirectories = NO;
        panel.canChooseFiles = YES;
        panel.allowsMultipleSelection = NO;
        if (prompt != nullptr && prompt[0] != '\0')
            panel.prompt = [NSString stringWithUTF8String:prompt];
        [NSApp activateIgnoringOtherApps:YES];
        if ([panel runModal] != NSModalResponseOK) return false;
        NSURL* url = [[panel URLs] firstObject];
        if (url == nil) return false;
        const char* path = [[url path] UTF8String];
        if (path == nullptr || path[0] == '\0') return false;
        std::strncpy(out, path, static_cast<size_t>(cap - 1));
        out[cap - 1] = '\0';
        return true;
    }
}

bool native_save_file(const char* suggested_name, char* out, int cap) {
    if (out == nullptr || cap <= 0) return false;
    @autoreleasepool {
        NSSavePanel* panel = [NSSavePanel savePanel];
        panel.canCreateDirectories = YES;
        if (suggested_name != nullptr && suggested_name[0] != '\0')
            panel.nameFieldStringValue = [NSString stringWithUTF8String:suggested_name];
        [NSApp activateIgnoringOtherApps:YES];
        if ([panel runModal] != NSModalResponseOK) return false;
        const char* path = [[[panel URL] path] UTF8String];
        if (path == nullptr || path[0] == '\0') return false;
        std::strncpy(out, path, static_cast<size_t>(cap - 1));
        out[cap - 1] = '\0';
        // The name isn't logged. A failed write toasts without it too: a
        // file name a person chose is theirs, not the log's.
        return true;
    }
}

static void markup_paint(CGContextRef cg, int tool, CGPoint s, CGPoint e, float width,
                         const float rgba[4]) {
    CGContextSetRGBStrokeColor(cg, rgba[0], rgba[1], rgba[2], rgba[3]);
    CGContextSetRGBFillColor(cg, rgba[0], rgba[1], rgba[2], rgba[3]);
    CGContextSetLineWidth(cg, width);
    if (tool == 2) {
        // A redaction: a solid block, opaque, whatever colour was asked for
        // the casing pass (the caller paints it once, black).
        const auto r = hanabi::markup::box({(float)s.x, (float)s.y}, {(float)e.x, (float)e.y});
        CGContextSetRGBFillColor(cg, 0, 0, 0, 1);
        CGContextFillRect(cg, CGRectMake(r.x, r.y, r.w, r.h));
        return;
    }
    if (tool == 1) {
        const auto r = hanabi::markup::box({(float)s.x, (float)s.y}, {(float)e.x, (float)e.y});
        CGContextSetLineJoin(cg, kCGLineJoinRound);
        CGContextStrokeRect(cg, CGRectMake(r.x, r.y, r.w, r.h));
        return;
    }
    const auto head = hanabi::markup::arrow_head({(float)s.x, (float)s.y}, {(float)e.x, (float)e.y}, width);
    CGContextSetLineCap(cg, kCGLineCapRound);
    CGContextMoveToPoint(cg, s.x, s.y);
    // The shaft stops inside the head, so a round cap never pokes out of the tip.
    if (head.size() == 3)
        CGContextAddLineToPoint(cg, (head[1].x + head[2].x) / 2, (head[1].y + head[2].y) / 2);
    else
        CGContextAddLineToPoint(cg, e.x, e.y);
    CGContextStrokePath(cg);
    if (head.size() != 3) return;
    CGContextMoveToPoint(cg, head[0].x, head[0].y);
    CGContextAddLineToPoint(cg, head[1].x, head[1].y);
    CGContextAddLineToPoint(cg, head[2].x, head[2].y);
    CGContextClosePath(cg);
    CGContextFillPath(cg);
}

bool native_flatten_markup(const char* src, const float* strokes, int count, const char* out) {
    if (strokes == nullptr || count <= 0) return false;
    return native_flatten_markup_cropped(src, strokes, count, nullptr, out);
}

bool native_flatten_markup_cropped(const char* src, const float* strokes, int count,
                                   const float* crop, const char* out) {
    if (src == nullptr || out == nullptr) return false;
    if ((strokes == nullptr || count <= 0) && crop == nullptr) return false;
    if (strokes == nullptr) count = 0;
    @autoreleasepool {
        NSImage* image = [[NSImage alloc] initWithContentsOfFile:[NSString stringWithUTF8String:src]];
        if (image == nil) return false;
        // Real pixels, not points: a 2x screenshot's NSImage reports half.
        NSInteger w = 0, h = 0;
        for (NSImageRep* r in image.representations)
            if (r.pixelsWide * r.pixelsHigh > w * h) {
                w = r.pixelsWide;
                h = r.pixelsHigh;
            }
        if (w <= 0 || h <= 0) {
            w = (NSInteger)image.size.width;
            h = (NSInteger)image.size.height;
        }
        if (w <= 0 || h <= 0) return false;
        NSBitmapImageRep* rep = [[NSBitmapImageRep alloc]
            initWithBitmapDataPlanes:nullptr pixelsWide:w pixelsHigh:h bitsPerSample:8
                     samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
                         bytesPerRow:0 bitsPerPixel:0];
        NSGraphicsContext* ctx = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
        if (rep == nil || ctx == nil) return false;
        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext:ctx];
        [image drawInRect:NSMakeRect(0, 0, w, h)];
        CGContextRef cg = ctx.CGContext;
        CGContextSaveGState(cg);
        CGContextTranslateCTM(cg, 0, h);  // strokes are top-left origin
        CGContextScaleCTM(cg, 1, -1);
        const float width = hanabi::markup::stroke_width((float)w, (float)h);
        for (int i = 0; i < count; ++i) {
            const float* k = strokes + i * 5;
            const CGPoint s = CGPointMake(k[1], k[2]), e = CGPointMake(k[3], k[4]);
            if ((int)k[0] == 2) {  // a redaction: one opaque pass, no casing
                markup_paint(cg, 2, s, e, width, hanabi::markup::kRedact);
                continue;
            }
            markup_paint(cg, (int)k[0], s, e, width * hanabi::markup::kCasingRatio,
                         hanabi::markup::kCasing);
            markup_paint(cg, (int)k[0], s, e, width, hanabi::markup::kInk);
        }
        CGContextRestoreGState(cg);
        [NSGraphicsContext restoreGraphicsState];
        NSBitmapImageRep* final = rep;
        if (crop != nullptr) {
            // Only the crop survives: a new bitmap of that size, the marked
            // picture drawn into it at the crop's offset (top-left origin in,
            // bottom-left in the bitmap's context).
            const NSInteger cx = std::clamp<NSInteger>((NSInteger)crop[0], 0, w - 1);
            const NSInteger cy = std::clamp<NSInteger>((NSInteger)crop[1], 0, h - 1);
            const NSInteger cw = std::clamp<NSInteger>((NSInteger)crop[2], 1, w - cx);
            const NSInteger ch = std::clamp<NSInteger>((NSInteger)crop[3], 1, h - cy);
            NSBitmapImageRep* cut = [[NSBitmapImageRep alloc]
                initWithBitmapDataPlanes:nullptr pixelsWide:cw pixelsHigh:ch bitsPerSample:8
                         samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
                             bytesPerRow:0 bitsPerPixel:0];
            NSGraphicsContext* cctx = cut ? [NSGraphicsContext graphicsContextWithBitmapImageRep:cut] : nil;
            if (cut == nil || cctx == nil) return false;
            [NSGraphicsContext saveGraphicsState];
            [NSGraphicsContext setCurrentContext:cctx];
            [rep drawInRect:NSMakeRect(-cx, -(h - cy - ch), w, h)];
            [NSGraphicsContext restoreGraphicsState];
            final = cut;
        }
        NSData* png = [final representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        if (png == nil) return false;
        return [png writeToFile:[NSString stringWithUTF8String:out] atomically:YES];
    }
}

static AVAudioPlayer* g_audio = nil;
static std::string g_audio_path;

bool native_audio_play(const char* path) {
    if (path == nullptr || path[0] == '\0') return false;
    @autoreleasepool {
        if (g_audio == nil || g_audio_path != path) {
            if (g_audio != nil) {
                [g_audio stop];
                [g_audio release];
                g_audio = nil;
            }
            NSError* err = nil;
            NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
            AVAudioPlayer* p = [[AVAudioPlayer alloc] initWithContentsOfURL:url error:&err];
            if (p == nil) {
                g_audio_path.clear();
                return false;
            }
            g_audio = p;
            g_audio_path = path;
            [g_audio prepareToPlay];
        }
        // A clip that ran to the end plays again from the start.
        if (!g_audio.playing && g_audio.currentTime >= g_audio.duration - 0.01)
            g_audio.currentTime = 0;
        return [g_audio play];
    }
}

void native_audio_pause(void) {
    if (g_audio != nil) [g_audio pause];
}

void native_audio_stop(void) {
    if (g_audio == nil) return;
    [g_audio stop];
    [g_audio release];
    g_audio = nil;
    g_audio_path.clear();
}

void native_audio_state(NativeAudioState* out) {
    if (out == nullptr) return;
    std::memset(out, 0, sizeof(*out));
    if (g_audio == nil) return;
    std::strncpy(out->path, g_audio_path.c_str(), sizeof(out->path) - 1);
    out->playing = g_audio.playing;
    out->duration = g_audio.duration;
    // AVAudioPlayer resets currentTime to 0 when a clip finishes; show it as
    // played through.
    out->position = g_audio.currentTime;
}

double native_audio_probe(const char* path) {
    if (path == nullptr || path[0] == '\0') return 0.0;
    @autoreleasepool {
        NSError* err = nil;
        NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
        AVAudioPlayer* p = [[AVAudioPlayer alloc] initWithContentsOfURL:url error:&err];
        if (p == nil) return 0.0;
        const double d = p.duration;
        [p release];
        return d;
    }
}

// ===========================================================================
// 8. Opening a link
// ===========================================================================
// Open a URL in whatever the user has set as their browser. Only http/https
// are passed on: a message can say anything, and "file:///" or a custom
// scheme reaching NSWorkspace from message text is a way to make the app do
// something on behalf of whoever wrote the message.
void native_open_url(const char* url) {
    if (url == nullptr || *url == '\0') return;
    NSString* s = [NSString stringWithUTF8String:url];
    if (s == nil) return;
    if (![s hasPrefix:@"http://"] && ![s hasPrefix:@"https://"]) {
        NSLog(@"native_extras: refusing to open non-http URL");
        return;
    }
    NSURL* u = [NSURL URLWithString:s];
    if (u == nil) return;
    [[NSWorkspace sharedWorkspace] openURL:u];
}

// ===========================================================================
// Media exits (see native_extras.h): a file the transcript already holds,
// handed to Finder, the pasteboard, or a dragging session.
// ===========================================================================

static NSURL* hanabi_file_url(const char* path) {
    if (path == nullptr || *path == '\0') return nil;
    NSString* s = [NSString stringWithUTF8String:path];
    if (s == nil || ![[NSFileManager defaultManager] fileExistsAtPath:s])
        return nil;
    return [NSURL fileURLWithPath:s];
}


bool native_open_path(const char* path) {
    @autoreleasepool {
        NSURL* url = hanabi_file_url(path);
        return url != nil && [[NSWorkspace sharedWorkspace] openURL:url];
    }
}

bool native_reveal_path(const char* path) {
    @autoreleasepool {
        NSURL* url = hanabi_file_url(path);
        if (url == nil) return false;
        [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ url ]];
        return true;
    }
}

bool native_copy_file(const char* path) {
    @autoreleasepool {
        NSURL* url = hanabi_file_url(path);
        if (url == nil) return false;
        NSPasteboard* board = hanabi_paste_source();
        [board clearContents];
        return [board writeObjects:@[ url ]];
    }
}

bool native_copy_image(const char* path) {
    @autoreleasepool {
        NSURL* url = hanabi_file_url(path);
        if (url == nil) return false;
        NSImage* image = [[[NSImage alloc] initWithContentsOfURL:url] autorelease];
        if (image == nil) return false;
        NSPasteboard* board = hanabi_paste_source();
        [board clearContents];
        // Pixels first, the file behind them: a chat box takes the picture,
        // Finder still finds a file to paste.
        return [board writeObjects:@[ image, url ]];
    }
}

bool native_pasteboard_probe(char* out, int cap, bool* has_image) {
    @autoreleasepool {
        NSPasteboard* board = hanabi_paste_source();
        if (has_image != nullptr)
            *has_image = [board dataForType:NSPasteboardTypeTIFF] != nil ||
                         [board dataForType:NSPasteboardTypePNG] != nil;
        NSArray<NSURL*>* urls = [board
            readObjectsForClasses:@[ [NSURL class] ]
                          options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
        const char* path = [urls count] > 0 ? [[[urls firstObject] path] UTF8String]
                                            : nullptr;
        if (out != nullptr && cap > 0) {
            std::strncpy(out, path != nullptr ? path : "",
                         static_cast<size_t>(cap - 1));
            out[cap - 1] = '\0';
        }
        return path != nullptr;
    }
}

long long native_download_url(const char* url, const char* dest, char* err,
                              int errcap) {
    const auto fail = [&](const char* why) -> long long {
        if (err != nullptr && errcap > 0) {
            std::strncpy(err, why, static_cast<size_t>(errcap - 1));
            err[errcap - 1] = '\0';
        }
        return -1;
    };
    if (url == nullptr || dest == nullptr || *dest == '\0')
        return fail("That download has no address.");
    NSString* text = [NSString stringWithUTF8String:url];
    if (text == nil || (![text hasPrefix:@"http://"] && ![text hasPrefix:@"https://"]))
        return fail("That download has no address Hanabi can fetch.");
    NSURL* address = [NSURL URLWithString:text];
    if (address == nil) return fail("That download has no address Hanabi can fetch.");
    __block long long written = -1;
    __block NSString* why = nil;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    NSURLSessionConfiguration* config =
        [NSURLSessionConfiguration ephemeralSessionConfiguration];
    config.HTTPCookieStorage = nil;
    config.URLCredentialStorage = nil;
    config.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
    config.timeoutIntervalForRequest = 30;
    NSURLSession* session = [NSURLSession sessionWithConfiguration:config];
    NSString* destination = [NSString stringWithUTF8String:dest];
    NSURLSessionDownloadTask* task = [session
        downloadTaskWithURL:address
          completionHandler:^(NSURL* landed, NSURLResponse* response, NSError* error) {
              NSFileManager* files = [NSFileManager defaultManager];
              const NSInteger status =
                  [response isKindOfClass:[NSHTTPURLResponse class]]
                      ? [(NSHTTPURLResponse*)response statusCode]
                      : 0;
              if (error != nil || landed == nil) {
                  why = [@"That download couldn't be reached." retain];
              } else if (status < 200 || status >= 300) {
                  why = [[NSString stringWithFormat:@"The server answered %ld.",
                                                     (long)status] retain];
              } else {
                  [files removeItemAtPath:destination error:nil];
                  NSError* moved = nil;
                  if (![files moveItemAtPath:[landed path]
                                      toPath:destination
                                       error:&moved]) {
                      why = [@"That folder couldn't be written to." retain];
                  } else {
                      NSDictionary* attrs =
                          [files attributesOfItemAtPath:destination error:nil];
                      written = attrs != nil
                                    ? static_cast<long long>([attrs fileSize])
                                    : 0;
                  }
              }
              dispatch_semaphore_signal(done);
          }];
    [task resume];
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    [session finishTasksAndInvalidate];
    if (written < 0)
        return fail(why != nil ? [why UTF8String]
                               : "That download couldn't be reached.");
    return written;
}

// One dragging session at a time, and how it ended kept where a script can
// ask. The source offers Copy and nothing else: Hanabi is showing the file,
// not moving it out from under the thread that named it.
static std::atomic<int> g_drag_operation{-1};

@interface HanabiFileDragSource : NSObject <NSDraggingSource>
@end
@implementation HanabiFileDragSource
- (NSDragOperation)draggingSession:(NSDraggingSession*)session
    sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
    (void)session; (void)context;
    return NSDragOperationCopy;
}
- (void)draggingSession:(NSDraggingSession*)session
           endedAtPoint:(NSPoint)point
              operation:(NSDragOperation)operation {
    (void)session; (void)point;
    g_drag_operation = static_cast<int>(operation);
    if (getenv("HANABI_DRAG_LOG"))
        NSLog(@"[drag] out ended operation=%lu", (unsigned long)operation);
}
@end

bool native_begin_file_drag(const char* path, bool image, float x, float y,
                            float w, float h) {
    if (![NSThread isMainThread]) return false;
    @autoreleasepool {
        NSURL* url = hanabi_file_url(path);
        NSWindow* window = hanabi_metal_window();
        // No press, no drag. The button has to still be down and the kept
        // event has to belong to this window, or the session would be
        // inventing a gesture the reader never made.
        if (url == nil || window == nil || g_press_event == nil ||
            [g_press_event window] != window ||
            ([NSEvent pressedMouseButtons] & 1) == 0)
            return false;
        NSView* view = [window contentView];
        const CGFloat height = [view bounds].size.height;
        // The picture itself when there is one, at the size it stands in
        // the transcript; a file carries its system icon instead.
        id contents = nil;
        NSRect frame = NSMakeRect(x, height - y - h, w, h);
        if (image) contents = [[[NSImage alloc] initWithContentsOfURL:url] autorelease];
        if (contents == nil) {
            contents = [[NSWorkspace sharedWorkspace] iconForFile:[url path]];
            const CGFloat side = 48;
            frame = NSMakeRect(x + w / 2 - side / 2,
                               height - y - h / 2 - side / 2, side, side);
        }
        NSDraggingItem* item =
            [[[NSDraggingItem alloc] initWithPasteboardWriter:url] autorelease];
        [item setDraggingFrame:frame contents:contents];
        static HanabiFileDragSource* source = [[HanabiFileDragSource alloc] init];
        g_drag_operation = -1;
        NSDraggingSession* session = [view beginDraggingSessionWithItems:@[ item ]
                                                                    event:g_press_event
                                                                   source:source];
        if (session == nil) return false;
        session.animatesToStartingPositionsOnCancelOrFail = YES;
        if (getenv("HANABI_DRAG_LOG"))
            NSLog(@"[drag] out began file=%@ frame=%@", [url lastPathComponent],
                  NSStringFromRect(frame));
        return true;
    }
}

int native_file_drag_operation(void) { return g_drag_operation.load(); }

// ===========================================================================
// 9. The faces this Mac has
// ===========================================================================
// CoreText is asked, rather than the filesystem guessed at, because a face
// it can't name is a face a reader doesn't have. Three kinds of ask cover
// the catalog. The chrome and platform families go by PostScript name, the
// way the reference names its weights. The code families come from the
// font manager's own member list, because their style names differ in
// spelling between vendors and a guessed name that misses reads as a
// family nobody installed. The system designs come from descriptors, since
// the serif, rounded and monospaced faces have no public names at all.
//
// Every face is asked for at 13pt. That isn't arbitrary for the variable
// ones: CoreText resolves optical size and tracking against the size it
// was given, and 13 is the prose size those faces mostly draw. The
// rasteriser holds one set of outlines per face, so it holds the ones the
// common case wears rather than a display cut.

namespace {

struct NativeFontEntry {
    NativeFontFace face{};
    NSFont* font = nil;  // retained for the process; the registry is static
    int weight_class = 0;
    // A script fallback rather than a face anyone chooses, which is what
    // earns it a normalised pixel height when it's built.
    bool script = false;
};

int native_font_weight_class(const char* weight) {
    const std::string_view w(weight);
    if (w.starts_with("light")) return 300;
    if (w.starts_with("medium")) return 500;
    if (w.starts_with("semibold")) return 600;
    if (w.starts_with("bold")) return 700;
    return 400;
}

bool native_font_has_table(NSFont* font, std::uint32_t tag) {
    CFDataRef data = CTFontCopyTable((__bridge CTFontRef)font, tag,
                                     kCTFontTableOptionNoOptions);
    if (data == nullptr) return false;
    CFRelease(data);
    return true;
}

std::uint32_t native_font_tag(const char* tag) {
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i)
        value = (value << 8) | static_cast<unsigned char>(tag[i]);
    return value;
}

// Add one face, unless the family already carries that weight or CoreText
// answered with a face the family already has under another weight. The
// second check is what keeps the serif honest: it has no light, and asking
// for one returns its regular, which would otherwise register as a real
// light face that draws regular.
void native_font_add_font(std::vector<NativeFontEntry>& out, const char* family,
                          const char* label, const char* weight, NSFont* font) {
    if (font == nil) return;
    CTFontRef ct = (__bridge CTFontRef)font;
    if (CTFontGetGlyphCount(ct) <= 0) return;
    NSString* postscript = font.fontName;
    for (const NativeFontEntry& entry : out) {
        if (std::strcmp(entry.face.family, family) != 0) continue;
        if (std::strcmp(entry.face.weight, weight) == 0) return;
        if (postscript.length > 0 &&
            std::strcmp(entry.face.postscript, postscript.UTF8String) == 0)
            return;
    }
    NSString* path = nil;
    if (CFURLRef value = (CFURLRef)CTFontCopyAttribute(ct, kCTFontURLAttribute)) {
        NSString* named = [(__bridge NSURL*)value path];
        if (named.length > 0 &&
            [[NSFileManager defaultManager] isReadableFileAtPath:named])
            path = [named copy];
        CFRelease(value);
    }
    const bool variable = native_font_has_table(font, native_font_tag("fvar"));
    // A variable CFF face outlines in cubics, which the glyf table built
    // below can't hold. Nothing in the catalog is one today; if a machine
    // has one, it isn't offered rather than offered broken.
    if (variable && (native_font_has_table(font, native_font_tag("CFF ")) ||
                     native_font_has_table(font, native_font_tag("CFF2")))) {
        [path release];
        return;
    }
    // A collection is the case a Mac actually ships, but any container the
    // rasteriser can't open at offset zero belongs on the same path.
    NSString* lower = path.lowercaseString;
    const bool standalone =
        path != nil && path.length < 1024 &&
        ([lower hasSuffix:@".ttf"] || [lower hasSuffix:@".otf"]);
    NativeFontEntry entry;
    std::snprintf(entry.face.family, sizeof(entry.face.family), "%s", family);
    std::snprintf(entry.face.label, sizeof(entry.face.label), "%s", label);
    std::snprintf(entry.face.weight, sizeof(entry.face.weight), "%s", weight);
    if (path != nil)
        std::snprintf(entry.face.path, sizeof(entry.face.path), "%s", path.UTF8String);
    if (postscript != nil)
        std::snprintf(entry.face.postscript, sizeof(entry.face.postscript), "%s",
                      postscript.UTF8String);
    // Leading stays out. Fontstash sizes by the hhea ascender and
    // descender, so counting Monaco's leading here would draw it larger
    // than the size anyone asked for.
    entry.face.point_scale =
        static_cast<float>((font.ascender - font.descender) / font.pointSize);
    entry.face.from_data = (!standalone || variable) ? 1 : 0;
    entry.font = [font retain];
    entry.weight_class = native_font_weight_class(weight);
    out.push_back(entry);
    [path release];
}

void native_font_add(std::vector<NativeFontEntry>& out, const char* family,
                     const char* label, const char* weight,
                     NSString* postscript_name) {
    native_font_add_font(out, family, label, weight,
                         [NSFont fontWithName:postscript_name size:13.0]);
}

// The weight hanabi calls a style, or nullptr for a style it doesn't offer
// (thin, black, condensed cuts, ligature-only oddities). Spelling varies
// -- "SemiBold", "Semibold", "Bold Italic" -- so the comparison drops
// case and punctuation instead of listing every vendor's habits.
const char* native_font_weight_for_style(NSString* style, NSFontTraitMask traits) {
    if (style == nil) return nullptr;
    if ((traits & (NSFontCondensedTrait | NSFontExpandedTrait)) != 0) return nullptr;
    std::string squashed;
    for (unsigned char c : std::string(style.UTF8String ? style.UTF8String : ""))
        if (std::isalnum(c)) squashed.push_back(static_cast<char>(std::tolower(c)));
    static constexpr std::pair<std::string_view, const char*> kStyles[] = {
        {"light", "light"},           {"regular", "regular"},
        {"normal", "regular"},        {"book", "regular"},
        {"medium", "medium"},         {"semibold", "semibold"},
        {"demibold", "semibold"},     {"bold", "bold"},
        {"lightitalic", "light_italic"}, {"lightoblique", "light_italic"},
        {"italic", "italic"},         {"oblique", "italic"},
        {"regularitalic", "italic"},  {"mediumitalic", "medium_italic"},
        {"semibolditalic", "semibold_italic"},
        {"demibolditalic", "semibold_italic"},
        {"bolditalic", "bold_italic"}, {"boldoblique", "bold_italic"},
    };
    for (const auto& [name, weight] : kStyles)
        if (squashed == name) return weight;
    return nullptr;
}

void native_font_add_family(std::vector<NativeFontEntry>& out, const char* family,
                            const char* label, NSString* installed_name) {
    NSArray* members =
        [[NSFontManager sharedFontManager] availableMembersOfFontFamily:installed_name];
    for (NSArray* member in members) {
        if (member.count < 4) continue;
        const char* weight = native_font_weight_for_style(
            member[1], static_cast<NSFontTraitMask>([member[3] unsignedIntegerValue]));
        if (weight == nullptr) continue;
        native_font_add(out, family, label, weight, member[0]);
    }
}

// A system design across the weights. Regular goes first so a weight
// CoreText answers with the regular face loses to it, and the italic ask
// only counts where the answer really leans: the rounded design has no
// italic and returns its upright face.
void native_font_add_design(std::vector<NativeFontEntry>& out, const char* family,
                            const char* label, NSString* design) {
    struct Ask {
        const char* weight;
        const char* italic;
        NSFontWeight value;
    };
    static const Ask kAsks[] = {
        {"regular", "italic", NSFontWeightRegular},
        {"light", "light_italic", NSFontWeightLight},
        {"medium", "medium_italic", NSFontWeightMedium},
        {"semibold", "semibold_italic", NSFontWeightSemibold},
        {"bold", "bold_italic", NSFontWeightBold},
    };
    for (const Ask& ask : kAsks) {
        NSFontDescriptor* descriptor =
            [[NSFont systemFontOfSize:13.0 weight:ask.value].fontDescriptor
                fontDescriptorWithDesign:design];
        native_font_add_font(out, family, label, ask.weight,
                             [NSFont fontWithDescriptor:descriptor size:13.0]);
        NSFont* italic = [NSFont
            fontWithDescriptor:[descriptor
                                   fontDescriptorWithSymbolicTraits:NSFontItalicTrait]
                          size:13.0];
        if (italic != nil &&
            (italic.fontDescriptor.symbolicTraits & NSFontItalicTrait) != 0)
            native_font_add_font(out, family, label, ask.italic, italic);
    }
}

const std::vector<NativeFontEntry>& native_font_entries() {
    static const std::vector<NativeFontEntry> entries = [] {
        std::vector<NativeFontEntry> value;
        native_font_add(value, "system", "System", "light", @"SFProText-Light");
        native_font_add(value, "system", "System", "regular", @"SFProText-Regular");
        native_font_add(value, "system", "System", "medium", @"SFProText-Medium");
        native_font_add(value, "system", "System", "semibold", @"SFProText-Semibold");
        native_font_add(value, "system", "System", "bold", @"SFProText-Bold");
        native_font_add(value, "system", "System", "light_italic", @"SFProText-LightItalic");
        native_font_add(value, "system", "System", "italic", @"SFProText-Italic");
        native_font_add(value, "system", "System", "semibold_italic", @"SFProText-SemiboldItalic");
        native_font_add(value, "system", "System", "bold_italic", @"SFProText-BoldItalic");
        native_font_add(value, "default", "Standard", "light", @"Roboto-Light");
        native_font_add(value, "default", "Standard", "medium", @"Roboto-Medium");
        native_font_add(value, "default", "Standard", "bold", @"Roboto-Bold");
        native_font_add(value, "hyperlegible", "Hyperlegible", "bold",
                        @"AtkinsonHyperlegible-Bold");
        // The designs a side can wear. The monospaced design doubles as the
        // code list's Mac monospace, so it carries that key and the side
        // row names it for what it is there.
        native_font_add_design(value, "serif", "Serif", NSFontDescriptorSystemDesignSerif);
        native_font_add_design(value, "rounded", "Rounded",
                               NSFontDescriptorSystemDesignRounded);
        native_font_add_design(value, "mac_mono", "Mac monospace",
                               NSFontDescriptorSystemDesignMonospaced);
        // Code, in the reference's order. Hanabi bundles JetBrains Mono's
        // regular and adds it in the loader; an installed copy found here
        // wins, weights and all. Source Code Pro isn't bundled, so a
        // machine without it simply doesn't list it.
        native_font_add_family(value, "source_code_pro", "Source Code Pro",
                               @"Source Code Pro");
        native_font_add_family(value, "fira_code", "Fira Code", @"Fira Code");
        native_font_add_family(value, "jetbrains_mono", "JetBrains Mono",
                               @"JetBrains Mono");
        native_font_add_family(value, "menlo", "Menlo", @"Menlo");
        native_font_add_family(value, "monaco", "Monaco", @"Monaco");
        return value;
    }();
    return entries;
}

// The script fallbacks (ui/font_plan.h kScriptFallbacks), kept out of the
// catalog above because nobody picks them: native_font_faces doesn't list
// them, and native_font_data answers for them by key. Every one ships in a
// container the rasteriser can't open at offset zero -- a .ttc for CJK, a
// variable file for SF Hebrew and SF Arabic -- so all five come back through
// the same rebuild Menlo uses, CFF outlines included. The rasteriser reads
// CFF Type 2, CID-keyed or not; the collection was the whole obstacle, and
// tests/unit/test_script_fallback_fonts.cpp is what holds that claim.
//
// CJK goes by PostScript name rather than through the system cascade, because
// the cascade answers PingFang UI, whose glyphs CoreText won't hand over as
// a table at all (no glyf, no CFF) and whose 47,000 outlines would have to
// be rebuilt one CGPath at a time at boot. Hiragino and SD Gothic are the
// faces macOS drew CJK in before PingFang, they still ship, and their CFF
// copies across in one table. Hebrew and Arabic go the other way: SF Hebrew
// and SF Arabic have no public names, so CoreText is asked which face draws
// a sample, which is the supported way to reach them. Each script names a
// second face for a machine that hasn't got the first, and a script with
// neither simply doesn't register.
bool native_font_has_script(const std::vector<NativeFontEntry>& out,
                            const char* key) {
    for (const NativeFontEntry& entry : out)
        if (std::strcmp(entry.face.family, key) == 0) return true;
    return false;
}

void native_font_add_script(std::vector<NativeFontEntry>& out, const char* key,
                            const char* label, NSFont* font) {
    if (native_font_has_script(out, key)) return;
    const std::size_t before = out.size();
    native_font_add_font(out, key, label, "regular", font);
    if (out.size() > before) out.back().script = true;
}

void native_font_add_script_sample(std::vector<NativeFontEntry>& out,
                                   const char* key, const char* label,
                                   NSString* sample) {
    NSFont* base = [NSFont systemFontOfSize:13.0];
    CTFontRef matched = CTFontCreateForString((__bridge CTFontRef)base,
                                              (__bridge CFStringRef)sample,
                                              CFRangeMake(0, sample.length));
    if (matched == nullptr) return;
    // The cascade hands back the base face when it has nothing better, and
    // registering that as a Hebrew fallback would only spend a fallback
    // slot. A glyph for the sample's first letter is the real test.
    UniChar first = [sample characterAtIndex:0];
    CGGlyph glyph = 0;
    if (CTFontGetGlyphsForCharacters(matched, &first, &glyph, 1) && glyph != 0)
        native_font_add_script(out, key, label, (__bridge NSFont*)matched);
    CFRelease(matched);
}

const std::vector<NativeFontEntry>& native_font_script_entries() {
    static const std::vector<NativeFontEntry> entries = [] {
        std::vector<NativeFontEntry> value;
        const auto named = [&](const char* key, const char* label,
                               std::initializer_list<NSString*> names) {
            for (NSString* name : names)
                native_font_add_script(value, key, label,
                                       [NSFont fontWithName:name size:13.0]);
        };
        named("script_zh", "Chinese",
              {@"HiraginoSansGB-W3", @"STHeitiSC-Light"});
        named("script_ja", "Japanese",
              {@"HiraginoSans-W3", @"HiraKakuProN-W3"});
        named("script_ko", "Korean",
              {@"AppleSDGothicNeo-Regular", @"AppleGothic"});
        native_font_add_script_sample(value, "script_he", "Hebrew",
                                      @"\u05E2\u05D1\u05E8\u05D9\u05EA");
        named("script_he", "Hebrew", {@"ArialHebrew"});
        native_font_add_script_sample(value, "script_ar", "Arabic",
                                      @"\u0627\u0644\u0639\u0631\u0628\u064A\u0629");
        named("script_ar", "Arabic", {@"GeezaPro"});
        return value;
    }();
    return entries;
}

std::vector<hanabi::fonts::sfnt::Table> native_font_tables(NSFont* font) {
    using hanabi::fonts::sfnt::Bytes;
    using hanabi::fonts::sfnt::Table;
    std::vector<Table> out;
    CTFontRef ct = (__bridge CTFontRef)font;
    CFArrayRef tags = CTFontCopyAvailableTables(ct, kCTFontTableOptionNoOptions);
    if (tags == nullptr) return out;
    for (CFIndex i = 0; i < CFArrayGetCount(tags); ++i) {
        const std::uint32_t tag =
            static_cast<std::uint32_t>(reinterpret_cast<uintptr_t>(
                CFArrayGetValueAtIndex(tags, i)));
        CFDataRef data = CTFontCopyTable(ct, tag, kCTFontTableOptionNoOptions);
        if (data == nullptr) continue;
        std::string name;
        for (int shift = 24; shift >= 0; shift -= 8)
            name.push_back(static_cast<char>(tag >> shift));
        const unsigned char* bytes = CFDataGetBytePtr(data);
        out.push_back(Table{name, Bytes(bytes, bytes + CFDataGetLength(data))});
        CFRelease(data);
    }
    CFRelease(tags);
    return out;
}

struct NativeFontOutline {
    std::vector<hanabi::fonts::sfnt::Contour> contours;
    hanabi::fonts::sfnt::Contour current;
    double scale = 1.0;
    bool ok = true;
};

void native_font_outline_element(void* context, const CGPathElement* element) {
    auto* outline = static_cast<NativeFontOutline*>(context);
    const auto point = [&](CGPoint at, bool on_curve) {
        return hanabi::fonts::sfnt::Point{
            static_cast<int>(std::lround(at.x * outline->scale)),
            static_cast<int>(std::lround(at.y * outline->scale)), on_curve};
    };
    switch (element->type) {
        case kCGPathElementMoveToPoint:
            if (!outline->current.empty()) {
                outline->contours.push_back(std::move(outline->current));
                outline->current.clear();
            }
            outline->current.push_back(point(element->points[0], true));
            break;
        case kCGPathElementAddLineToPoint:
            outline->current.push_back(point(element->points[0], true));
            break;
        case kCGPathElementAddQuadCurveToPoint:
            outline->current.push_back(point(element->points[0], false));
            outline->current.push_back(point(element->points[1], true));
            break;
        case kCGPathElementCloseSubpath:
            if (!outline->current.empty()) {
                outline->contours.push_back(std::move(outline->current));
                outline->current.clear();
            }
            break;
        case kCGPathElementAddCurveToPoint:
            // A cubic can't live in a glyf table, and approximating one
            // would draw a face nobody designed.
            outline->ok = false;
            break;
    }
}

hanabi::fonts::sfnt::Bytes native_font_build(const NativeFontEntry& entry) {
    namespace sfnt = hanabi::fonts::sfnt;
    std::vector<sfnt::Table> tables = native_font_tables(entry.font);
    const bool variable = std::any_of(tables.begin(), tables.end(), [](const sfnt::Table& t) {
        return t.tag == "fvar";
    });
    if (variable) {
        CTFontRef ct = (__bridge CTFontRef)entry.font;
        const double scale =
            static_cast<double>(CTFontGetUnitsPerEm(ct)) / entry.font.pointSize;
        const CFIndex count = CTFontGetGlyphCount(ct);
        if (count <= 0) return {};
        std::vector<CGGlyph> ids(static_cast<std::size_t>(count));
        std::vector<CGSize> advances(static_cast<std::size_t>(count));
        for (CFIndex i = 0; i < count; ++i) ids[static_cast<std::size_t>(i)] = (CGGlyph)i;
        CTFontGetAdvancesForGlyphs(ct, kCTFontOrientationDefault, ids.data(),
                                   advances.data(), count);
        std::vector<sfnt::Glyph> glyphs(static_cast<std::size_t>(count));
        for (CFIndex i = 0; i < count; ++i) {
            sfnt::Glyph& glyph = glyphs[static_cast<std::size_t>(i)];
            glyph.advance = static_cast<int>(
                std::lround(advances[static_cast<std::size_t>(i)].width * scale));
            CGPathRef path = CTFontCreatePathForGlyph(ct, (CGGlyph)i, nullptr);
            if (path == nullptr) continue;
            NativeFontOutline outline;
            outline.scale = scale;
            CGPathApply(path, &outline, native_font_outline_element);
            CGPathRelease(path);
            if (!outline.ok) return {};
            if (!outline.current.empty())
                outline.contours.push_back(std::move(outline.current));
            glyph.contours = std::move(outline.contours);
        }
        if (!sfnt::instantiate(tables, glyphs, entry.weight_class)) return {};
    }
    if (entry.script &&
        !sfnt::normalize_pixel_height(tables, hanabi::fonts::kScriptPixelHeight))
        return {};
    return sfnt::assemble(std::move(tables));
}

}  // namespace

int native_font_faces(NativeFontFace* out, int cap) {
    @autoreleasepool {
        const std::vector<NativeFontEntry>& entries = native_font_entries();
        if (out != nullptr && cap > 0) {
            const int n = std::min(cap, static_cast<int>(entries.size()));
            for (int i = 0; i < n; ++i)
                out[i] = entries[static_cast<std::size_t>(i)].face;
        }
        return static_cast<int>(entries.size());
    }
}

int native_font_data(const char* family, const char* weight,
                     unsigned char** out, int* length) {
    if (family == nullptr || weight == nullptr || out == nullptr || length == nullptr)
        return 0;
    *out = nullptr;
    *length = 0;
    @autoreleasepool {
        // Script fallbacks always come back as bytes, whatever container
        // this machine keeps them in: their pixel height is normalised on
        // the way through, and a file read straight off disk wouldn't be.
        std::vector<const NativeFontEntry*> all;
        for (const NativeFontEntry& entry : native_font_entries())
            all.push_back(&entry);
        for (const NativeFontEntry& entry : native_font_script_entries())
            all.push_back(&entry);
        for (const NativeFontEntry* found : all) {
            const NativeFontEntry& entry = *found;
            if (std::strcmp(entry.face.family, family) != 0 ||
                std::strcmp(entry.face.weight, weight) != 0 ||
                (entry.face.from_data == 0 && !entry.script))
                continue;
            const hanabi::fonts::sfnt::Bytes bytes = native_font_build(entry);
            if (bytes.empty()) return 0;
            auto* copy =
                static_cast<unsigned char*>(std::malloc(bytes.size()));
            if (copy == nullptr) return 0;
            std::memcpy(copy, bytes.data(), bytes.size());
            *out = copy;
            *length = static_cast<int>(bytes.size());
            return 1;
        }
        return 0;
    }
}

void native_font_data_free(unsigned char* data) { std::free(data); }

int native_emoji_rgba(const char* cluster, int side, unsigned char* out) {
    if (cluster == nullptr || *cluster == '\0' || side <= 0 || out == nullptr)
        return 0;
    const std::size_t bytes = static_cast<std::size_t>(side) *
                              static_cast<std::size_t>(side) * 4u;
    std::memset(out, 0, bytes);
    @autoreleasepool {
        NSString* text = [NSString stringWithUTF8String:cluster];
        if (text == nil) return 0;
        CTFontRef font = CTFontCreateWithName(CFSTR("AppleColorEmoji"),
                                              static_cast<CGFloat>(side),
                                              nullptr);
        if (font == nullptr) return 0;
        const void* keys[] = {kCTFontAttributeName};
        const void* values[] = {font};
        CFDictionaryRef attrs = CFDictionaryCreate(
            nullptr, keys, values, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFAttributedStringRef shaped =
            attrs != nullptr ? CFAttributedStringCreate(
                                   nullptr, (__bridge CFStringRef)text, attrs)
                             : nullptr;
        CTLineRef line = shaped != nullptr
                             ? CTLineCreateWithAttributedString(shaped)
                             : nullptr;
        const auto release_line = [&] {
            if (line != nullptr) CFRelease(line);
            if (shaped != nullptr) CFRelease(shaped);
            if (attrs != nullptr) CFRelease(attrs);
            CFRelease(font);
        };
        if (line == nullptr) {
            release_line();
            return 0;
        }
        // Only the colour face itself counts. CoreText answers an
        // unassigned pictograph with LastResort, whose box is a more
        // elaborate replacement mark rather than the reader's emoji,
        // and a text fallback would paint black ink that vanishes on
        // a dark sidebar. Either one leaves the title as text.
        CFArrayRef runs = CTLineGetGlyphRuns(line);
        bool colour = runs != nullptr && CFArrayGetCount(runs) > 0;
        for (CFIndex i = 0; colour && i < CFArrayGetCount(runs); ++i) {
            CTRunRef run = static_cast<CTRunRef>(
                const_cast<void*>(CFArrayGetValueAtIndex(runs, i)));
            CFDictionaryRef held = CTRunGetAttributes(run);
            const void* named = held != nullptr
                                    ? CFDictionaryGetValue(
                                          held, kCTFontAttributeName)
                                    : nullptr;
            CFStringRef name = named != nullptr
                                   ? CTFontCopyPostScriptName(
                                         static_cast<CTFontRef>(
                                             const_cast<void*>(named)))
                                   : nullptr;
            colour = name != nullptr &&
                     CFStringCompare(name, CFSTR("AppleColorEmoji"), 0) ==
                         kCFCompareEqualTo;
            if (name != nullptr) CFRelease(name);
            std::vector<CGGlyph> glyphs(
                static_cast<std::size_t>(CTRunGetGlyphCount(run)), 0);
            if (glyphs.empty())
                colour = false;
            else
                CTRunGetGlyphs(run, CFRangeMake(0, 0), glyphs.data());
            for (const CGGlyph glyph : glyphs)
                if (glyph == 0) colour = false;
        }
        const CGRect image = CTLineGetImageBounds(line, nullptr);
        if (!colour || image.size.width <= 0 || image.size.height <= 0) {
            release_line();
            return 0;
        }
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        CGContextRef context = space != nullptr
                                   ? CGBitmapContextCreate(
                                         out, side, side, 8, side * 4, space,
                                         kCGImageAlphaPremultipliedLast)
                                   : nullptr;
        if (space != nullptr) CGColorSpaceRelease(space);
        if (context == nullptr) {
            release_line();
            return 0;
        }
        // Centre the ink the platform shaped. A standard cluster
        // already fills the square and doesn't move; a female sign
        // keeps its narrower shape, and a joined pair the platform
        // doesn't know as one glyph shrinks whole instead of losing
        // its second half to the canvas edge.
        const CGFloat scale = std::min(
            CGFloat(1), std::min(side / image.size.width,
                                 side / image.size.height));
        CGContextTranslateCTM(
            context,
            (side - image.size.width * scale) / 2 - image.origin.x * scale,
            (side - image.size.height * scale) / 2 - image.origin.y * scale);
        CGContextScaleCTM(context, scale, scale);
        CGContextSetTextPosition(context, 0, 0);
        CTLineDraw(line, context);
        CGContextRelease(context);
        release_line();
    }
    // Quartz premultiplies, and the texture upload expects the
    // straight alpha a PNG decoder hands it. Passing the buffer
    // through as it stands would darken every antialiased edge
    // twice, once here and once in the blend.
    bool ink = false;
    for (std::size_t at = 0; at < bytes; at += 4) {
        const unsigned int alpha = out[at + 3];
        if (alpha == 0) {
            out[at] = out[at + 1] = out[at + 2] = 0;
            continue;
        }
        ink = true;
        for (int channel = 0; channel < 3; ++channel)
            out[at + channel] = static_cast<unsigned char>(std::min(
                255u, (out[at + channel] * 255u + alpha / 2) / alpha));
    }
    return ink ? 1 : 0;
}
