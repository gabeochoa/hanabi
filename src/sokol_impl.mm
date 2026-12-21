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
