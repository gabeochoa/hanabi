// sokol_impl.mm
// Objective-C++ file that compiles the Sokol implementations for Metal on macOS.
// This must be compiled as a single translation unit with SOKOL_IMPL defined.

#define SOKOL_IMPL
#define SOKOL_METAL
#define SOKOL_NO_ENTRY

#include <sokol/sokol_app.h>
#include <sokol/sokol_gfx.h>
#include <sokol/sokol_glue.h>
#include <sokol/sokol_time.h>
#include <sokol/sokol_log.h>

// 2D drawing and text rendering
#define SOKOL_GL_IMPL
#include <sokol/sokol_gl.h>

#define FONTSTASH_IMPLEMENTATION
#include <fontstash/stb_truetype.h>
#include <fontstash/fontstash.h>

#define SOKOL_FONTSTASH_IMPL
#include <sokol/sokol_fontstash.h>

// Image decoding (stb_image) rides along with this SOKOL_IMPL TU, and this also
// defines the afterhours sokol-impl sentinel that graphics::run() references.
#include <afterhours/src/backends/sokol/image_decode.h>

// Metal device creation + frame capture (extern "C" symbols called from the
// header-only backend). Must be included from the SOKOL_IMPL .mm after the
// sokol headers.
#include <afterhours/src/backends/sokol/capture_impl.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>

#import <AppKit/AppKit.h>
#import <MetalKit/MetalKit.h>
#import <QuartzCore/QuartzCore.h>

static std::atomic<bool> g_hanabi_window_resize{true};
static std::atomic<bool> g_hanabi_window_exposure{true};
static id g_hanabi_window_activity_observer = nil;

@interface HanabiWindowActivityObserver : NSObject
@end

static std::atomic<bool> g_hanabi_in_frame{false};
static std::atomic<unsigned> g_hanabi_nested_frames_refused{0};
static std::atomic<unsigned> g_hanabi_sync_draws{0};

// The same-step live-resize draw used to live here. The library installs
// its own now (backends/sokol/window_macos.h, gap #595 closed at cc889090),
// and running both drew every resize step twice, so the observer below only
// records activity and metal_sync_draw_count() reports the library's count.

// Panels in the same transaction as the window (docs/perf/RESIZE.md).
//
// Layout was never stale: a real corner drag measured the viewport, the UI
// resolution, the workspace, the root and the panel cards all exact against
// the window on every live frame. What lagged was the drawable. With
// presentsWithTransaction off, AppKit moves the window frame in its own Core
// Animation transaction while Metal presents asynchronously a refresh or
// two later -- 23 ms p50, a whole 10 pt step behind at 10 pt a step, 55 of
// 56 drawables showing a size the window had already left. The person sees
// the window resize and the panels follow, however fast the frame is.
//
// During a live resize only, the layer presents with the transaction and
// the frame runs Apple's sequence whole: begin the transaction before
// taking a drawable, draw, let sokol present and commit its command buffer,
// wait until that buffer is scheduled, then commit the transaction. Every
// part matters. The flag alone, or the sequence without
// waitUntilScheduled, wedges the drag in one-second stalls on sokol's
// in-flight semaphore, because no command buffer completes until a
// transaction nobody commits does. Outside a live resize nothing changes:
// ordinary frames keep asynchronous presentation and its pipelining.
//
// The command buffer is read from sokol's state in this translation unit
// because neither sokol nor afterhours exposes it (afterhours_gaps.md #635).
// That read is the brittle part, and it fails at compile time if upstream
// moves it, which is the right way for it to break.
static bool g_hanabi_resize_tx = false;
static id<MTLCommandBuffer> g_hanabi_resize_cmd = nil;

static NSWindow* hanabi_metal_window() {
    NSWindow* win = [NSApp mainWindow];
    if (win == nil) win = [NSApp keyWindow];
    if (win == nil)
        for (NSWindow* c in [NSApp windows])
            if ([c isVisible]) { win = c; break; }
    return win;
}

extern "C" void metal_live_resize_frame_begin(void) {
    // The planted control for the gate and for A/B runs.
    if (const char* e = getenv("HANABI_RESIZE_NO_TRANSACTION"); e && *e && strcmp(e, "0") != 0) return;
    NSWindow* win = hanabi_metal_window();
    if (win == nil) return;
    CALayer* layer = [[win contentView] layer];
    if (![layer isKindOfClass:[CAMetalLayer class]]) return;
    CAMetalLayer* metal = (CAMetalLayer*)layer;
    if (![win inLiveResize]) {
        if (metal.presentsWithTransaction) metal.presentsWithTransaction = NO;
        return;
    }
    if (!metal.presentsWithTransaction) metal.presentsWithTransaction = YES;
    [CATransaction begin];
    g_hanabi_resize_tx = true;
    g_hanabi_resize_cmd = nil;
}

// Before end_drawing, while sokol still holds the frame's command buffer.
extern "C" void metal_live_resize_frame_capture(void) {
    if (g_hanabi_resize_tx) g_hanabi_resize_cmd = _sg.mtl.cmd_buffer;
}

// After end_drawing: sokol has presented the drawable and committed.
extern "C" void metal_live_resize_frame_end(void) {
    if (!g_hanabi_resize_tx) return;
    g_hanabi_resize_tx = false;
    if (g_hanabi_resize_cmd != nil) [g_hanabi_resize_cmd waitUntilScheduled];
    g_hanabi_resize_cmd = nil;
    [CATransaction commit];
}

// A frame cannot run inside a frame, whoever asked for the draw.
//
// Only metal_drive_one_frame() below used to read the mark, and it isn't the
// caller that crashed the app. A double-click on the drag band called
// [NSWindow zoom:] from inside the systems, with the swapchain pass open;
// AppKit animates a zoom by pumping a nested run loop, so its display link
// stepped the window, windowDidResize fired, and the library's resize draw
// called [MTKView draw] -- straight back into the frame callback, which
// opened a second pass and tripped Sokol's (!_sg.cur_pass.valid). The
// library's own guard only stops that draw re-entering itself; it doesn't
// know a display-link frame is mid-pass. vendor/afterhours is read-only, so
// the choke point the app owns is the callback: refusing here covers the
// library's draw, an AppKit display, and any later synchronous draw alike.
// Nothing is lost by refusing. The outer frame finishes the pass it opened,
// the resize activity stays recorded for the next callback, and that frame
// draws the size the window actually has.
//
// The count is for the windowed smoke gate and for the next person reading a
// log: a refusal is a real nested draw that would have been a crash, not a
// guess that one might have happened.
extern "C" bool metal_mark_frame_begin(void) {
    if (g_hanabi_in_frame.exchange(true)) {
        g_hanabi_nested_frames_refused.fetch_add(1);
        return false;
    }
    return true;
}
extern "C" void metal_mark_frame_end(void) { g_hanabi_in_frame.store(false); }
extern "C" unsigned metal_nested_frames_refused(void) {
    return g_hanabi_nested_frames_refused.load();
}
extern "C" int metal_live_resize_draw_count(void);
extern "C" unsigned metal_sync_draw_count(void) {
    return g_hanabi_sync_draws.load() +
           static_cast<unsigned>(metal_live_resize_draw_count());
}

// Drive ONE app frame synchronously -- the same `[MTKView draw]` the live
// resize path uses when the display link is starved. Returns 1 when a frame
// ran, 0 when none could (no window / not an MTKView / a frame is already in
// progress). The native context menu's tracking loop (AppKit's
// NSEventTrackingRunLoopMode) does not service the display link, so the
// menu adapter calls this from a run-loop timer in that mode to keep the app
// rendering while a menu is up.
extern "C" int metal_drive_one_frame(void) {
    if (g_hanabi_in_frame.load()) return 0;
    NSWindow* win = [NSApp mainWindow];
    if (win == nil) win = [NSApp keyWindow];
    if (win == nil)
        for (NSWindow* c in [NSApp windows])
            if ([c isVisible]) { win = c; break; }
    if (win == nil) return 0;
    NSView* view = [win contentView];
    if (![view isKindOfClass:[MTKView class]]) return 0;
    g_hanabi_sync_draws.fetch_add(1);
    [(MTKView*)view draw];
    return 1;
}

@implementation HanabiWindowActivityObserver
- (void)resized:(NSNotification*)note {
    (void)note;
    g_hanabi_window_resize.store(true);
}
- (void)exposed:(NSNotification*)note {
    (void)note;
    g_hanabi_window_exposure.store(true);
}
@end

extern "C" void metal_frame_activity_install(void) {
    if (g_hanabi_window_activity_observer != nil) return;
    HanabiWindowActivityObserver* observer =
        [[HanabiWindowActivityObserver alloc] init];
    NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
    [center addObserver:observer selector:@selector(resized:)
                   name:NSWindowDidResizeNotification object:nil];
    for (NSNotificationName name in @[
             NSWindowDidExposeNotification,
             NSWindowDidBecomeKeyNotification,
             NSWindowDidMiniaturizeNotification,
             NSWindowDidDeminiaturizeNotification,
             NSWindowDidChangeBackingPropertiesNotification,
             NSApplicationDidBecomeActiveNotification]) {
        [center addObserver:observer selector:@selector(exposed:)
                       name:name object:nil];
    }
    g_hanabi_window_activity_observer = observer;
}

extern "C" unsigned metal_take_window_activity(void) {
    unsigned activity = 0;
    if (g_hanabi_window_resize.exchange(false)) activity |= 1u;
    if (g_hanabi_window_exposure.exchange(false)) activity |= 2u;
    return activity;
}


// metal_set_window_size is the library's now (window_macos.h, included
// through capture_impl.h above): top-left anchored, layer pinned top-left,
// applied on the main queue. The copy that lived here was the same frame
// maths, applied synchronously.

// Constrain the window to the screen's VISIBLE frame (below the menu bar, above
// the Dock) so its bottom edge — where the composer + status bar live — is
// always on-screen. A user can drag/resize the window taller than the display
// (macOS also restores a too-large frame across launches), which pushes the
// composer BELOW the visible area — it renders, but you can't see or reach it
// ("HOW DO I SEND A MESSAGE" — the input was off the bottom of the screen).
// Idempotent + cheap; safe to call on the first frame and on activate.
extern "C" void metal_constrain_window_to_screen(void) {
    @autoreleasepool {
        NSWindow* window = [NSApp mainWindow];
        if (!window) window = [NSApp keyWindow];
        if (!window) {
            for (NSWindow* w in [NSApp windows]) {
                if ([w isVisible]) { window = w; break; }
            }
        }
        if (!window) return;
        NSScreen* screen = [window screen];
        if (!screen) screen = [NSScreen mainScreen];
        if (!screen) return;
        NSRect vis = [screen visibleFrame];   // excludes menu bar + Dock
        NSRect frame = [window frame];
        NSRect nf = frame;
        // Clamp size to the visible area (leave a small margin so the frame
        // isn't flush to the screen edges).
        CGFloat maxW = vis.size.width;
        CGFloat maxH = vis.size.height;
        if (nf.size.width > maxW) nf.size.width = maxW;
        if (nf.size.height > maxH) nf.size.height = maxH;
        // Reposition so the whole frame is inside vis (fix a bottom/edge that
        // spilled off-screen). macOS origin is bottom-left.
        if (nf.origin.x < vis.origin.x) nf.origin.x = vis.origin.x;
        if (nf.origin.y < vis.origin.y) nf.origin.y = vis.origin.y;
        if (nf.origin.x + nf.size.width > vis.origin.x + vis.size.width)
            nf.origin.x = vis.origin.x + vis.size.width - nf.size.width;
        if (nf.origin.y + nf.size.height > vis.origin.y + vis.size.height)
            nf.origin.y = vis.origin.y + vis.size.height - nf.size.height;
        if (!NSEqualRects(nf, frame))
            [window setFrame:nf display:YES animate:NO];
    }
}

#import <objc/runtime.h>

static id _e2e_activity_token = nil;

extern "C" void metal_activate_app(void) {
    @autoreleasepool {
        [NSApp activateIgnoringOtherApps:YES];
        NSWindow* window = [NSApp mainWindow];
        if (!window) {
            NSArray<NSWindow*>* windows = [NSApp windows];
            for (NSWindow* w in windows) {
                if ([w isVisible]) { window = w; break; }
            }
        }
        if (window) {
            [window makeKeyAndOrderFront:nil];
        }

        if (!_e2e_activity_token) {
            _e2e_activity_token = [[NSProcessInfo processInfo]
                beginActivityWithOptions:(NSActivityUserInitiatedAllowingIdleSystemSleep |
                                         NSActivityLatencyCritical)
                reason:@"E2E Testing"];
        }
    }
}

#include <spawn.h>
#include <sys/wait.h>

extern char **environ;

extern "C" void metal_take_screenshot(const char* filename) {
    @autoreleasepool {
        NSWindow* window = [NSApp mainWindow];
        if (!window) {
            window = [NSApp keyWindow];
        }
        if (!window) {
            NSArray<NSWindow*>* windows = [NSApp windows];
            for (NSWindow* w in windows) {
                if ([w isVisible]) {
                    window = w;
                    break;
                }
            }
        }
        if (!window) {
            NSLog(@"take_screenshot: no window available");
            return;
        }

        CGWindowID windowID = (CGWindowID)[window windowNumber];
        char wid_str[32];
        snprintf(wid_str, sizeof(wid_str), "%u", windowID);

        char* argv[] = {
            (char*)"/usr/sbin/screencapture",
            (char*)"-x", (char*)"-o",
            (char*)"-l", wid_str,
            (char*)filename,
            nullptr
        };

        pid_t pid;
        int ret = posix_spawn(&pid, "/usr/sbin/screencapture",
                              nullptr, nullptr, argv, environ);
        if (ret == 0) {
            int status;
            waitpid(pid, &status, 0);
        } else {
            NSLog(@"take_screenshot: posix_spawn failed with %d", ret);
        }
    }
}

extern "C" void metal_wait_all_screenshots(void) {
    // no-op: screenshots are taken synchronously
}

static bool _headless_mode = false;

extern "C" void metal_hide_window(void) {
    @autoreleasepool {
        _headless_mode = true;

        NSWindow* window = [NSApp mainWindow];
        if (!window) {
            NSArray<NSWindow*>* windows = [NSApp windows];
            for (NSWindow* w in windows) {
                if ([w isVisible]) { window = w; break; }
            }
        }
        if (window) {
            // Move off-screen rather than orderOut: so the Metal display
            // link keeps firing at full speed and screencapture -l still
            // works (captures the window's backing store by window ID).
            NSRect frame = [window frame];
            [window setFrame:NSMakeRect(-20000, -20000, frame.size.width, frame.size.height)
                     display:YES animate:NO];
        }

        // Suppress idle sleep throttling even though the window is off-screen
        if (!_e2e_activity_token) {
            _e2e_activity_token = [[NSProcessInfo processInfo]
                beginActivityWithOptions:(NSActivityUserInitiatedAllowingIdleSystemSleep |
                                         NSActivityLatencyCritical)
                reason:@"E2E Headless Testing"];
        }
    }
}

extern "C" bool metal_is_headless(void) {
    return _headless_mode;
}

// Read the macOS "natural scrolling" system preference. This is the global
// default `com.apple.swipescrolldirection` in NSGlobalDomain: true (1) means
// natural scrolling is ON (content follows the fingers), false/absent means
// it's OFF (classic/inverted). This is the value flipped by
// System Settings -> Trackpad/Mouse -> "Natural scrolling".
//
// We read it at startup to decide whether the UI's scroll wheel handling
// should invert its offset sign so the app tracks the OS setting instead of
// hard-coding one direction. Reading the persisted default (rather than
// NSEvent.isDirectionInvertedFromDevice, which needs a live event) is correct
// at launch and needs no event pump.
extern "C" bool macos_natural_scroll(void) {
    @autoreleasepool {
        return [[NSUserDefaults standardUserDefaults]
                   boolForKey:@"com.apple.swipescrolldirection"];
    }
}

// True when the OS is in Dark appearance. Lets the "System" theme choice track
// the real macOS setting instead of falling back to Dark (was gap #16). Uses
// AppleInterfaceStyle == "Dark" (the standard, dependency-free probe); absent
// key = Light. Read on demand (theme apply), cheap.
extern "C" bool macos_is_dark_mode(void) {
    @autoreleasepool {
        NSString* style = [[NSUserDefaults standardUserDefaults]
                              stringForKey:@"AppleInterfaceStyle"];
        return style != nil &&
               [style caseInsensitiveCompare:@"Dark"] == NSOrderedSame;
    }
}

extern "C" bool macos_app_active(void) {
    if (NSApp == nil) return true;
    return [NSApp isActive];
}

// Whether the reader has touched anything lately, by the HID clock. Every
// input a reader can be doing counts: a pointer dragged with a button held
// posts drag events and no move events, and a click that never moves the
// pointer posts neither, so key + move + scroll alone would read somebody
// selecting text as idle and start speculative reads under their hands.
extern "C" bool macos_reader_idle(double seconds) {
    static const CGEventType types[] = {
        kCGEventKeyDown, kCGEventMouseMoved, kCGEventScrollWheel,
        kCGEventLeftMouseDown, kCGEventRightMouseDown, kCGEventOtherMouseDown,
        kCGEventLeftMouseDragged, kCGEventRightMouseDragged,
        kCGEventOtherMouseDragged};
    for (CGEventType type : types)
        if (CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState,
                                                   type) < seconds)
            return false;
    return true;
}

extern "C" bool macos_low_power(void) {
    @autoreleasepool {
        return [NSProcessInfo processInfo].isLowPowerModeEnabled;
    }
}

extern "C" bool macos_window_visible(void) {
    if (NSApp == nil) return true;
    if (CGDisplayIsAsleep(CGMainDisplayID())) return false;
    return ([NSApp occlusionState] & NSApplicationOcclusionStateVisible) != 0;
}

extern "C" bool macos_reduce_motion(void) {
    @autoreleasepool {
        return [NSWorkspace sharedWorkspace].accessibilityDisplayShouldReduceMotion;
    }
}

extern "C" void macos_set_app_appearance(bool dark) {
    if (NSApp == nil) return;
    @autoreleasepool {
        NSApp.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
    }
}

// The shell's window: a transparent titlebar, a hidden title, full-size
// content and no native window tabbing, with the traffic lights moved as
// one run to x 14 and their centre 24 from the top. The cards ignore the
// top safe area because there isn't one any more. Re-applied when the size
// changes, since AppKit lays the buttons out again on a resize.
static NSSize g_hanabi_shell_size = {0, 0};
extern "C" void metal_configure_shell_window(void) {
    @autoreleasepool {
        NSWindow* window = [NSApp mainWindow];
        if (!window) window = [NSApp keyWindow];
        if (!window) {
            for (NSWindow* w in [NSApp windows])
                if ([w isVisible]) { window = w; break; }
        }
        if (!window) return;
        if (NSEqualSizes(window.frame.size, g_hanabi_shell_size) &&
            (window.styleMask & NSWindowStyleMaskFullSizeContentView))
            return;
        g_hanabi_shell_size = window.frame.size;
        window.styleMask |= NSWindowStyleMaskFullSizeContentView;
        window.titlebarAppearsTransparent = YES;
        window.titleVisibility = NSWindowTitleHidden;
        window.tabbingMode = NSWindowTabbingModeDisallowed;
        const CGFloat height = window.frame.size.height;
        const NSWindowButton buttons[3] = {NSWindowCloseButton,
                                           NSWindowMiniaturizeButton,
                                           NSWindowZoomButton};
        for (int i = 0; i < 3; ++i) {
            NSButton* button = [window standardWindowButton:buttons[i]];
            if (!button || !button.superview) continue;
            // Where the button is, in window coordinates, against where the
            // run belongs. Moving by the difference keeps this honest
            // whatever AppKit did to the titlebar container.
            const NSRect inWindow =
                [button.superview convertRect:button.frame toView:nil];
            const CGFloat wantX = 14.0 + 23.0 * i;
            const CGFloat wantCenterY = height - 24.0;  // bottom-left origin
            NSRect frame = button.frame;
            frame.origin.x += wantX - inWindow.origin.x;
            const CGFloat dy =
                wantCenterY - (inWindow.origin.y + inWindow.size.height / 2.0);
            frame.origin.y += button.superview.isFlipped ? -dy : dy;
            button.frame = frame;
        }
    }
}

static NSPoint g_hanabi_drag_offset = {0, 0};
static bool g_hanabi_dragging_window = false;
extern "C" void metal_window_drag(int phase) {
    @autoreleasepool {
        NSWindow* window = [NSApp mainWindow];
        if (!window) window = [NSApp keyWindow];
        if (!window) return;
        const NSPoint mouse = [NSEvent mouseLocation];
        if (phase == 0) {
            g_hanabi_drag_offset =
                NSMakePoint(mouse.x - window.frame.origin.x,
                            mouse.y - window.frame.origin.y);
            g_hanabi_dragging_window = true;
        } else if (phase == 1 && g_hanabi_dragging_window) {
            [window setFrameOrigin:NSMakePoint(mouse.x - g_hanabi_drag_offset.x,
                                               mouse.y - g_hanabi_drag_offset.y)];
        } else {
            g_hanabi_dragging_window = false;
        }
    }
}

// Queue a zoom; never run one here.
//
// The only caller is a tab-strip system, which runs inside the systems with
// the swapchain pass open, and [NSWindow zoom:] animates by pumping a nested
// run loop (see metal_mark_frame_begin above for the crash that proved it).
// The frame guard keeps that from aborting, but it would still leave the
// outer frame presenting a drawable and half a layout from before the zoom.
// The main queue runs after the current draw has returned, so the pass is
// closed, the nested animation's resize draws are ordinary top-level frames,
// and each animated size gets painted the way a live drag's sizes do.
extern "C" void metal_window_zoom(void) {
    dispatch_async(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            NSWindow* window = [NSApp mainWindow];
            if (!window) window = [NSApp keyWindow];
            if (window) [window zoom:nil];
        }
    });
}

// Every real button edge, at the point it happened.
//
// Sokol records that a button went down and where the pointer is NOW, and by
// the time a slow frame lets the app read those two facts they no longer
// describe the same moment: a tab drag begun during that frame presented its
// press hundreds of points from the tab, so nothing recorded a candidate and
// the gesture dragged air. The events themselves still carry their own
// locations when AppKit finally dispatches them, in order, so a local monitor
// reads them there. This translation unit is where sokol's own mapping lives,
// which keeps the points in exactly the framebuffer space its mouse_x/mouse_y
// already speak -- no second transform to drift.
//
// Only presses inside the content count, less the resize edges and the
// traffic lights. Those belong to AppKit, and latching their presses would
// hand the UI a click sokol never saw; the drag band over the tabs is
// content even though the titlebar container hit-tests it, which is why this
// reads the frame rather than the hit view. A release follows its
// press wherever it lands, at the press point when it lands in another
// window, because its own coordinates would be that window's.
namespace {
struct PointerEdge { int button; bool down; float x, y; };
std::mutex g_edge_mu;
std::deque<PointerEdge> g_edges;
bool g_edge_held[3] = {};
float g_edge_down_x[3] = {}, g_edge_down_y[3] = {};
id g_edge_monitor = nil;
}
extern "C" void metal_pointer_edges_install(void) {
    if (g_edge_monitor != nil) return;
    const NSEventMask mask = NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp |
                             NSEventMaskRightMouseDown | NSEventMaskRightMouseUp |
                             NSEventMaskOtherMouseDown | NSEventMaskOtherMouseUp;
    g_edge_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask
                                                            handler:^NSEvent*(NSEvent* e) {
        NSWindow* win = hanabi_metal_window();
        if (win == nil || ![[win contentView] isKindOfClass:[MTKView class]]) return e;
        int button = -1;
        bool down = false;
        switch (e.type) {
            case NSEventTypeLeftMouseDown: button = 0; down = true; break;
            case NSEventTypeLeftMouseUp: button = 0; break;
            case NSEventTypeRightMouseDown: button = 1; down = true; break;
            case NSEventTypeRightMouseUp: button = 1; break;
            case NSEventTypeOtherMouseDown: button = e.buttonNumber == 2 ? 2 : -1; down = true; break;
            case NSEventTypeOtherMouseUp: button = e.buttonNumber == 2 ? 2 : -1; break;
            default: break;
        }
        if (button < 0) return e;
        std::lock_guard<std::mutex> lk(g_edge_mu);
        float x = 0.0f, y = 0.0f;
        if (e.window == win) {
            // Sokol's mapping, verbatim (_sapp_macos_mouse_update_from_nspoint).
            x = e.locationInWindow.x * _sapp.dpi_scale;
            y = _sapp.framebuffer_height - e.locationInWindow.y * _sapp.dpi_scale - 1;
        }
        if (down) {
            if (e.window != win) return e;
            const NSRect content = [win contentView].frame;
            const NSPoint at = e.locationInWindow;
            constexpr CGFloat kResizeEdge = 4.0;
            if (at.x < NSMinX(content) + kResizeEdge || at.x > NSMaxX(content) - kResizeEdge ||
                at.y < NSMinY(content) + kResizeEdge || at.y > NSMaxY(content) - kResizeEdge)
                return e;
            for (NSWindowButton button : {NSWindowCloseButton, NSWindowMiniaturizeButton,
                                          NSWindowZoomButton}) {
                NSButton* light = [win standardWindowButton:button];
                if (light != nil && light.superview != nil &&
                    NSPointInRect(at, [light.superview convertRect:light.frame toView:nil]))
                    return e;
            }
            g_edge_held[button] = true;
            g_edge_down_x[button] = x;
            g_edge_down_y[button] = y;
        } else {
            if (!g_edge_held[button]) return e;
            g_edge_held[button] = false;
            if (e.window != win) { x = g_edge_down_x[button]; y = g_edge_down_y[button]; }
        }
        if (g_edges.size() < 64) g_edges.push_back({button, down, x, y});
        return e;
    }];
}
extern "C" int metal_pointer_edges_installed(void) { return g_edge_monitor != nil; }
extern "C" int metal_take_pointer_edge(int* button, int* down, float* x, float* y) {
    std::lock_guard<std::mutex> lk(g_edge_mu);
    if (g_edges.empty()) return 0;
    const PointerEdge e = g_edges.front();
    g_edges.pop_front();
    *button = e.button; *down = e.down; *x = e.x; *y = e.y;
    return 1;
}

// The lava lamp's own pass. src/lava_gpu.h carries the reasoning -- why
// this lives in the translation unit Hanabi owns, and why the draw
// callback isn't a place a shader can go. The fragment body below is
// fields::lava (src/ui/background_fields.h) term for term, with the
// blobs prepared on the CPU exactly as they are for the CPU field. That
// last part matters more than it looks: the lamp's hash is a sine of a
// large argument multiplied by 43758, so a GPU that re-derived the
// blobs would land them somewhere else entirely and the screenshot
// baselines would be comparing two lamps.
#include "lava_gpu.h"

namespace hanabi::lava_gpu {
namespace {

struct Pipeline {
    sg_shader shader{};
    sg_pipeline pip{};
    bool ready = false;
    bool failed = false;
    Stats stats;
};
Pipeline& pipeline() {
    static Pipeline p;
    return p;
}

constexpr const char* kVertex = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct VsOut { float4 pos [[position]]; float2 uv; };
vertex VsOut _main(uint vid [[vertex_id]]) {
  float2 q = float2(float((vid << 1) & 2), float(vid & 2)) * 0.5f;
  VsOut o;
  o.uv = q;
  o.pos = float4(q.x * 2.0f - 1.0f, 1.0f - q.y * 2.0f, 0.0f, 1.0f);
  return o;
}
)MSL";
bool build_pipeline_for(Pipeline& p, const char* fragment,
                        std::size_t uniform_size, const char* shader_label,
                        const char* pipeline_label, const char* tag,
                        const char* what) {
    sg_shader_desc sd{};
    sd.vertex_func.source = kVertex;
    sd.fragment_func.source = fragment;
    sd.uniform_blocks[0].stage = SG_SHADERSTAGE_FRAGMENT;
    sd.uniform_blocks[0].size = uniform_size;
    sd.uniform_blocks[0].msl_buffer_n = 0;
    sd.label = shader_label;
    p.shader = sg_make_shader(&sd);
    if (sg_query_shader_state(p.shader) != SG_RESOURCESTATE_VALID) {
        p.failed = true;
        std::fprintf(stderr, "[%s] %s shader wouldn't compile; "
                             "the CPU field keeps the backdrop\n", tag, what);
        return false;
    }
    sg_pipeline_desc pd{};
    pd.shader = p.shader;
    pd.primitive_type = SG_PRIMITIVETYPE_TRIANGLE_STRIP;
    pd.colors[0].pixel_format = SG_PIXELFORMAT_RGBA8;
    pd.depth.pixel_format = SG_PIXELFORMAT_NONE;
    pd.sample_count = 1;
    pd.label = pipeline_label;
    p.pip = sg_make_pipeline(&pd);
    if (sg_query_pipeline_state(p.pip) != SG_RESOURCESTATE_VALID) {
        p.failed = true;
        std::fprintf(stderr, "[%s] %s pipeline wouldn't build; "
                             "the CPU field keeps the backdrop\n", tag, what);
        return false;
    }
    p.ready = true;
    p.stats.compiled = true;
    return true;
}

bool build_pipeline() {
    Pipeline& p = pipeline();
    if (p.ready) return true;
    if (p.failed || !sg_isvalid()) return false;
    // One backing pixel of the lamp. The constants are the reference's
    // own, by way of fields::lava: 420x640 cells, the 0.40 everyday
    // ceiling on the lit colour, and the composited pixel capped so
    // body text keeps 4.6:1 on it. The dither at the end is the one
    // term the CPU field doesn't have. A dark gradient in eight bits
    // bands however finely it's evaluated -- the field went from blocky
    // bands to smooth ones without it -- and half a least-significant
    // bit of interleaved-gradient noise is what breaks a band up
    // without moving the colour anyone measures.
    static constexpr const char* kFragment = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct FsIn { float4 pos [[position]]; float2 uv; };
struct Blob { float4 cell_pos; float4 shape; float4 lamp; };
struct Params {
  float4 window;
  float4 background;
  float4 counts;
  Blob blobs[288];
};
static float clamp01(float v) { return clamp(v, 0.0f, 1.0f); }
static float smooth01(float a, float b, float v) {
  float t = clamp01((v - a) / (b - a));
  return t * t * (3.0f - 2.0f * t);
}
static float linear1(float c) {
  return c <= 0.04045f ? c / 12.92f : pow((c + 0.055f) / 1.055f, 2.4f);
}
static float srgb1(float c) {
  return c <= 0.0031308f ? c * 12.92f
                         : 1.055f * pow(max(c, 0.0f), 1.0f / 2.4f) - 0.055f;
}
static float3 linear3(float3 c) {
  return float3(linear1(c.r), linear1(c.g), linear1(c.b));
}
static float3 srgb3(float3 c) {
  return float3(srgb1(c.r), srgb1(c.g), srgb1(c.b));
}
fragment float4 _main(FsIn in [[stage_in]], constant Params &p [[buffer(0)]]) {
  float x = in.uv.x * p.window.x;
  float y = in.uv.y * p.window.y;
  float homeX = floor(x / 420.0f);
  float homeY = floor(y / 640.0f);
  float bodySum = 0.0f;
  float heatSum = 0.0f;
  float3 tintSum = float3(0.0f);
  int count = int(p.counts.x);
  for (int i = 0; i < count; ++i) {
    Blob blob = p.blobs[i];
    if (abs(blob.cell_pos.x - homeX) > 1.0f ||
        abs(blob.cell_pos.y - homeY) > 1.0f)
      continue;
    float dx = x - blob.cell_pos.z;
    float dy = (y - blob.cell_pos.w) / blob.shape.x;
    float q = dx * dx + dy * dy;
    float kk = max(0.0f, 1.0f - q / (blob.shape.y * blob.shape.y));
    float weight = kk * kk * kk * 2.5f;
    float heatK = max(0.0f, 1.0f - q / (440.0f * 440.0f));
    float heatW = heatK * heatK;
    bodySum += weight;
    heatSum += heatW;
    float w = weight + heatW * 0.05f;
    tintSum += float3(blob.shape.z, blob.shape.w, blob.lamp.x) * w;
  }
  float3 bg = p.background.xyz;
  float denom = max(bodySum + heatSum * 0.05f, 1e-4f);
  float3 tint = tintSum / denom;
  float body = smooth01(1.0f - 0.22f, 1.0f + 0.22f, bodySum);
  float rim = body * exp(-max(bodySum - 1.0f, 0.0f) * 0.6f);
  float halo = 0.55f * (1.0f - exp(-bodySum * 1.2f));
  float heat = 0.16f * (1.0f - exp(-heatSum));
  float glow = 0.25f * halo * (1.0f - body);
  float coverage = clamp01(max(body, halo + heat));
  float intensity = clamp(p.window.z, 0.01f, 1.0f);
  float3 lit = tint * ((0.7f + 0.45f * rim + glow) * intensity);
  lit = max(lit, float3(0.0f));
  float peak = max(lit.r, max(lit.g, lit.b));
  if (peak > 0.4f) lit *= 0.4f / peak;
  lit = lit / intensity;
  float3 col = mix(bg, lit, coverage);
  float3 effective = col * intensity + bg * (1.0f - intensity);
  float fgLum = p.window.w;
  float3 lin = linear3(effective);
  float effLum = 0.2126f * lin.r + 0.7152f * lin.g + 0.0722f * lin.b;
  if (fgLum <= 0.18f) {
    float need = 4.6f * (fgLum + 0.05f) - 0.05f;
    if (effLum < need) {
      float t = clamp01((need - effLum) / max(1.0f - effLum, 1e-4f));
      effective = srgb3(mix(lin, float3(1.0f), t));
    }
  } else {
    float need = (fgLum + 0.05f) / 4.6f - 0.05f;
    if (effLum > need && effLum > 1e-4f)
      effective = srgb3(lin * clamp01(need / effLum));
  }
  effective = clamp(effective, 0.0f, 1.0f);
  float noise = fract(52.9829189f * fract(dot(in.pos.xy,
                                               float2(0.06711056f, 0.00583715f))));
  effective += (noise - 0.5f) / 255.0f;
  return float4(clamp(effective, 0.0f, 1.0f), 1.0f);
}
)MSL";
    return build_pipeline_for(p, kFragment, sizeof(Params),
                              "hanabi-lava-shader", "hanabi-lava-pipeline",
                              "lava-gpu", "the lamp's");
}

// The smoke's pipeline, beside the lamp's. The fragment body is
// smoke::field (src/ui/smoke.h) term for term in floats, where the CPU
// evaluator uses doubles; the lights, cells and bounds are the same
// constants, and the turn arrives in the uniform block because that's
// the one term a float clock would have ruined.
Pipeline& smoke_pipeline() {
    static Pipeline p;
    return p;
}

bool build_smoke_pipeline() {
    Pipeline& p = smoke_pipeline();
    if (p.ready) return true;
    if (p.failed || !sg_isvalid()) return false;
    static constexpr const char* kFragment = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct FsIn { float4 pos [[position]]; float2 uv; };
struct Params {
  float4 window;
  float4 canvas;
  float4 accent;
  float4 foreground;
  float4 muted;
};
static float smooth01(float a, float b, float v) {
  float t = clamp((v - a) / (b - a), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}
static float hash2(float2 p) {
  float qx = fract(p.x * 0.1031f), qy = fract(p.y * 0.1030f);
  float qz = fract(p.x * 0.0973f);
  float d = qx * (qy + 33.33f) + qy * (qz + 33.33f) + qz * (qx + 33.33f);
  qx += d; qy += d; qz += d;
  return fract((qx + qy) * qz);
}
static float noise2(float2 p) {
  float2 i = floor(p);
  float2 f = fract(p);
  float2 w = f * f * (3.0f - 2.0f * f);
  float a = hash2(i), b = hash2(i + float2(1.0f, 0.0f));
  float c = hash2(i + float2(0.0f, 1.0f)), d = hash2(i + float2(1.0f, 1.0f));
  return mix(mix(a, b, w.x), mix(c, d, w.x), w.y);
}
static float fbm(float2 p, int octaves) {
  float sum = 0.0f, amplitude = 0.5f;
  for (int o = 0; o < octaves; ++o) {
    sum += amplitude * noise2(p);
    p = float2(p.x * 2.07f + 13.0f, p.y * 2.07f + 7.0f);
    amplitude *= 0.5f;
  }
  return sum;
}
static float2 warp2(float2 p) {
  return float2(fbm(p, 4) - 0.5f, fbm(p + float2(5.2f, 1.3f), 4) - 0.5f);
}
static float density(float2 g, float turn) {
  float2 drift = float2(1700.0f * sin(turn), -660.0f * cos(turn));
  float2 moved = g + drift;
  float2 p = float2(moved.x / 340.0f / 1.4f, moved.y / 340.0f);
  float2 breath = float2(sin(turn * 2.0f + 1.0f), cos(turn * 2.0f));
  float2 q = warp2(p + breath * 0.7f);
  float2 r = warp2(p + q * 2.4f + float2(1.7f, 9.2f) +
                   float2(breath.y, breath.x) * 0.4f);
  return smooth01(0.30f, 0.80f, fbm(p + r * 2.4f, 5));
}
constant float2 kCell[3] = {float2(760.0f, 520.0f), float2(640.0f, 700.0f),
                            float2(900.0f, 600.0f)};
constant float2 kRoam[3] = {float2(220.0f, 140.0f), float2(180.0f, 220.0f),
                            float2(260.0f, 160.0f)};
constant float2 kCycles[3] = {float2(25.0f, 19.0f), float2(20.0f, 29.0f),
                              float2(16.0f, 23.0f)};
struct Light { float2 wander; float2 velocity; };
static Light lightAt(int l, float turn) {
  float seed = float(l) * 2.1f;
  float2 cycles = kCycles[l];
  float2 phase = float2(turn * cycles.x + seed, turn * cycles.y + seed * 1.7f);
  float2 roam = kRoam[l];
  float kTurnPerS = 2.0f * 6.2832f / 1200.0f;
  Light out;
  out.wander = float2(roam.x * sin(phase.x), roam.y * cos(phase.y));
  out.velocity = float2(roam.x * cycles.x * cos(phase.x) * kTurnPerS,
                        roam.y * cycles.y * -sin(phase.y) * kTurnPerS);
  return out;
}
static float2 nearestCell(float2 g, int l, Light s) {
  float2 cell = kCell[l];
  return float2(floor((g.x - s.wander.x) / cell.x - 0.5f) + 0.5f,
                floor((g.y - s.wander.y) / cell.y - 0.5f) + 0.5f);
}
static float glow(float2 g, int l, Light s) {
  float2 cell = kCell[l];
  float2 near = nearestCell(g, l, s);
  float out = 0.0f;
  for (int j = 0; j < 2; ++j)
    for (int i = 0; i < 2; ++i) {
      float2 local = g - (float2(near.x + float(i), near.y + float(j)) * cell +
                          s.wander);
      out += exp(-(local.x * local.x + local.y * local.y) /
                 (360.0f * 360.0f) * 1.65f);
    }
  return out;
}
static float2 flow(float2 g, int l, float turn) {
  Light s = lightAt(l, turn);
  float2 cell = kCell[l];
  float2 near = nearestCell(g, l, s);
  float2 out = float2(0.0f);
  float speed = length(s.velocity);
  for (int j = 0; j < 2; ++j)
    for (int i = 0; i < 2; ++i) {
      float2 r = g - (float2(near.x + float(i), near.y + float(j)) * cell +
                      s.wander);
      float w = exp(-(r.x * r.x + r.y * r.y) / (240.0f * 240.0f));
      float2 spin = float2(-r.y / 240.0f * speed * 1.4f,
                           r.x / 240.0f * speed * 1.4f);
      out += (s.velocity * 2.0f + spin) * w;
    }
  return out;
}
static float3 bounded(float3 ground, float3 inkIn) {
  float kCeiling = 0.40f, kTint = 0.75f;
  float3 g = clamp(ground, 0.0f, 1.0f);
  float3 i = max(inkIn, float3(0.0f));
  float peak = max(i.r, max(i.g, i.b));
  if (peak > kCeiling) { i *= kCeiling / peak; peak = kCeiling; }
  float3 hue = peak > 1e-5f ? i / peak : g;
  float luma = 0.2126f * g.r + 0.7152f * g.g + 0.0722f * g.b;
  float light = smooth01(0.35f, 0.65f, luma);
  float k = peak * (1.0f + (kTint - 1.0f) * light);
  float3 away = (hue - g) * k;
  float top = max(g.r, max(g.g, g.b));
  float cap = max(kCeiling, top * (1.0f + kCeiling));
  float fit = min(1.0f, min((cap - g.r) / max(away.r, 1e-5f),
                        min((cap - g.g) / max(away.g, 1e-5f),
                            (cap - g.b) / max(away.b, 1e-5f))));
  return g + away * fit;
}
fragment float4 _main(FsIn in [[stage_in]], constant Params &p [[buffer(0)]]) {
  // The target is the CPU field's own grid, so a texel centre here is
  // the point the worker evaluated: uv * window, then backing pixels.
  float2 g = float2(in.uv.x * p.window.x, in.uv.y * p.window.y) * p.window.z;
  float turn = p.window.w;
  float2 carried = float2(0.0f);
  for (int l = 0; l < 3; ++l) carried += flow(g, l, turn * 2.0f);
  float2 boundedFlow = carried / (1.0f + length(carried) / 140.0f);
  float smoke = density(g - boundedFlow, turn);
  float3 inks[3] = {p.accent.xyz, mix(p.accent.xyz, p.foreground.xyz, 0.35f),
                    mix(p.accent.xyz, p.muted.xyz, 0.5f)};
  float3 ink = mix(p.foreground.xyz, p.accent.xyz, 0.4f) * (smoke * 0.12f);
  for (int l = 0; l < 3; ++l) {
    float k = glow(g, l, lightAt(l, turn * 2.0f)) * 0.85f *
              (0.22f + 0.78f * smoke);
    ink += inks[l] * k;
  }
  return float4(clamp(bounded(p.canvas.xyz, ink), 0.0f, 1.0f), 1.0f);
}
)MSL";
    return build_pipeline_for(p, kFragment, sizeof(SmokeParams),
                              "hanabi-smoke-shader", "hanabi-smoke-pipeline",
                              "smoke-gpu", "the smoke's");
}

}  // namespace

bool enabled() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_LAVA_GPU");
        return v == nullptr || *v == '\0' || std::strcmp(v, "0") != 0;
    }();
    return on && !pipeline().failed;
}

void destroy(Target& t) {
    if (!sg_isvalid()) {
        t = {};
        return;
    }
    if (t.texture_view) sg_destroy_view({t.texture_view});
    if (t.color_view) sg_destroy_view({t.color_view});
    if (t.sampler) sg_destroy_sampler({t.sampler});
    if (t.image) sg_destroy_image({t.image});
    t = {};
}

namespace {
bool render_with(Pipeline& p, bool built, Target& t, int width, int height,
                 const void* uniforms, std::size_t uniform_size) {
    if (width <= 0 || height <= 0 || !built) {
        ++p.stats.failures;
        return false;
    }
    if (t.image == 0 || t.width != width || t.height != height) {
        destroy(t);
        sg_image_desc id{};
        id.usage.color_attachment = true;
        id.usage.immutable = true;
        id.width = width;
        id.height = height;
        id.pixel_format = SG_PIXELFORMAT_RGBA8;
        id.sample_count = 1;
        id.label = "hanabi-backdrop-field";
        const sg_image image = sg_make_image(&id);
        sg_view_desc cvd{};
        cvd.color_attachment.image = image;
        cvd.label = "hanabi-backdrop-color";
        const sg_view color = sg_make_view(&cvd);
        sg_view_desc tvd{};
        tvd.texture.image = image;
        tvd.label = "hanabi-backdrop-texture";
        const sg_view texture = sg_make_view(&tvd);
        // Linear: the lamp's texture is the window's own backing size,
        // so the UI samples it 1:1, while the smoke keeps the CPU
        // field's texel grid and the filter is what upscales it, the
        // same way it always did.
        sg_sampler_desc sd{};
        sd.min_filter = SG_FILTER_LINEAR;
        sd.mag_filter = SG_FILTER_LINEAR;
        sd.wrap_u = SG_WRAP_CLAMP_TO_EDGE;
        sd.wrap_v = SG_WRAP_CLAMP_TO_EDGE;
        sd.label = "hanabi-backdrop-sampler";
        const sg_sampler sampler = sg_make_sampler(&sd);
        if (sg_query_image_state(image) != SG_RESOURCESTATE_VALID ||
            sg_query_view_state(color) != SG_RESOURCESTATE_VALID ||
            sg_query_view_state(texture) != SG_RESOURCESTATE_VALID ||
            sampler.id == 0) {
            t = {image.id, color.id, texture.id, sampler.id, 0, 0};
            destroy(t);
            ++p.stats.failures;
            return false;
        }
        t = {image.id, color.id, texture.id, sampler.id, width, height};
    }
    sg_pass pass{};
    pass.action.colors[0].load_action = SG_LOADACTION_CLEAR;
    pass.action.colors[0].clear_value = {0.0f, 0.0f, 0.0f, 1.0f};
    pass.attachments.colors[0] = {t.color_view};
    sg_begin_pass(&pass);
    sg_apply_pipeline(p.pip);
    sg_apply_uniforms(0, {uniforms, uniform_size});
    sg_draw(0, 4, 1);
    sg_end_pass();
    ++p.stats.renders;
    p.stats.last_width = width;
    p.stats.last_height = height;
    return true;
}

}  // namespace

bool render(Target& t, int width, int height, const Params& params) {
    return render_with(pipeline(), build_pipeline(), t, width, height,
                       &params, sizeof(params));
}

bool smoke_enabled() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_SMOKE_GPU");
        return v == nullptr || *v == '\0' || std::strcmp(v, "0") != 0;
    }();
    return on && !smoke_pipeline().failed;
}

bool render_smoke(Target& t, int width, int height,
                  const SmokeParams& params) {
    return render_with(smoke_pipeline(), build_smoke_pipeline(), t, width,
                       height, &params, sizeof(params));
}

Stats smoke_stats() { return smoke_pipeline().stats; }

Stats stats() { return pipeline().stats; }

}  // namespace hanabi::lava_gpu
