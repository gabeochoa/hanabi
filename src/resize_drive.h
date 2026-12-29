#pragma once

#include <cstdint>
#include <string>
#include <vector>

// A LIVE window resize, driven from inside the process.
//
// A person resizing the window puts AppKit into its resize tracking loop:
// NSThemeFrame takes the mouse-down at the frame's edge, then pulls
// mouse-dragged events off the application's queue in
// NSEventTrackingRunLoopMode, moving the frame for each one --
// windowWillStartLiveResize, then windowDidResize per step, then
// windowDidEndLiveResize -- while MTKView's display link keeps drawing frames.
// That is the path this app has to be fast on, and no headless scenario
// reaches it: set_window_size is a programmatic setFrame that never enters
// the tracking loop.
//
// osascript / CGEvent could drag the corner from outside, but both need the
// Accessibility grant, which is not a permission to hand a build machine to
// settle a measurement. So the events are made here with +[NSEvent
// mouseEventWithType:...] and posted to the queue AppKit reads
// (-[NSApplication postEvent:atStart:]). AppKit cannot tell them from the
// window server's: the same theme frame, the same tracking loop, the same
// notifications. What this does NOT exercise is the window server's own
// side (the Metal layer's presentation timing against a real cursor), and
// the report says so.
//
// HANABI_RESIZE_DRIVE=<pattern>[,<pattern>...] arms it on the first windowed
// frame; the process quits when the pattern is done. Patterns:
//   grow:<dw>x<dh>:<steps>      drag the bottom-right corner by (dw,dh) over N
//                               mouse-dragged events (negative shrinks)
//   hold:<n>                    n ticks with no event (the settle)
//   e.g. HANABI_RESIZE_DRIVE=grow:400x200:60,grow:-600x-300:60,grow:300x150:30,hold:60
// One tick per HANABI_RESIZE_DRIVE_TICK_MS (default 8, i.e. a 120 Hz mouse).
//
// Output (stdout), one line per frame the app rendered while armed:
//   [resize-drive] frame <n> t=<ms since arm> win=<w>x<h> fb=<w>x<h> cpu=<ms> wall=<ms> live=<0|1> notes=<k>
// and one summary line at the end, in the shape scripts/resize_drive_gate.sh
// reads. `notes` is the number of windowDidResize notifications since the
// previous frame -- a frame that painted while several sizes went by is a
// frame the person saw lag behind their pointer.

namespace hanabi::resize_drive {

// True when HANABI_RESIZE_DRIVE is set (read once).
bool armed();

// Called from the windowed frame loop once the window exists; installs the
// observers and the tick timer on the first call, no-op after.
void install();

// Called at the top of every frame CALLBACK the backend makes (before the
// frame policy decides whether to render), so callbacks and rendered frames
// can be counted apart: a drag whose callbacks stop is a different defect
// from one whose frames are skipped.
void callback();

// Called by the windowed frame loop around the app's frame, so the driver
// can attribute CPU and wall time to the size the frame was drawn at.
void frame_begin();
void frame_end();
// Phase marks inside the frame (0 after begin_drawing, 1 after the
// systems, 2 after end_drawing), and the end of the whole callback,
// so a resize step can be read whole rather than only its frame.
void phase(int n);
void post_end();
// The size layout used this frame, against the window it drew into:
// viewport and UI resolution, the workspace's right and bottom edges,
// the UI root's computed size, and the furthest panel card's computed
// right and bottom. A frame can present fast and still show last step's
// panels; these are the numbers that tell the two apart.
void layout_sample(float view_w, float view_h, float res_w, float res_h,
                   float ws_right, float ws_bottom, float root_w, float root_h,
                   float panel_right, float panel_bottom, float sidebar_w);

// True once the pattern has run out and the summary is printed; the frame
// loop quits on it.
bool finished();

// The presented-drawable probe on its own, for diagnostics that aren't a
// resize. A rendered frame is a hope; the presented handler is what the
// display actually showed, and this is the one swizzle that hears it, so
// other instruments borrow it instead of installing a second one.
void presented_probe_install();
// Milliseconds since the probe went in, one entry per drawable shown.
std::vector<double> presented_ms();

// The last drawable's pixels, for the windowed gate. External capture
// isn't always available on the gate machine, and geometry can't say
// whether a frame actually reached the screen -- Sokol drops the rest
// of an overrun frame while every widget still reports itself painted.
// This blits the real CAMetalDrawable the presented probe last saw into
// shared memory, the same route the live-resize captures take. The
// scripted commands gate it to the offline mock in a real window.
void drawable_pixels_install();
struct DrawablePixels {
    int w = 0, h = 0;
    std::vector<std::uint8_t> rgba;  // w*h*4, top row first
};
// The blit can't run inside a frame: Sokol's pass is open on the same
// queue and waiting on our command buffer deadlocks against it. So a
// script asks, the frame loop services the ask right after it presents,
// and the script reads the answer on a later frame.
void request_drawable_pixels();
void service_drawable_pixels();
bool take_drawable_pixels(DrawablePixels& out, std::string& why);

}  // namespace hanabi::resize_drive

// ---------------------------------------------------------------------------
// The NATIVE input bridge for scripts (tests/ui/*.e2e), test-only.
//
// The e2e harness's `click`/`type` inject straight into afterhours' input
// tables, BEFORE the backend and before the letterbox that maps a window
// point onto content (input_system.h letterboxed_mouse_position). A script
// driven that way cannot see a defect in that mapping. These post real
// NSEvents through -[NSApplication postEvent:atStart:], the path a mouse's
// events take from the window server's queue onward: NSEvent -> sokol's view
// -> sapp event -> afterhours backend state -> window_to_content -> hit-test.
// Content-space coordinates in: logical points, origin at the TOP-LEFT of the
// window's contentView -- the same space the app's painted rects (assert_ui)
// live in -- converted to window base coordinates with the CURRENT frame.
// No correction of any kind is applied: if the mapping downstream is wrong,
// the click lands wrong, which is the point.
//
// Not the window server: presentation timing and the server's own delivery
// are not exercised (afterhours_gaps.md #594 has the limit).
extern "C" {
void hanabi_native_mouse_move(float content_x, float content_y);
void hanabi_native_mouse_down(float content_x, float content_y, int right);
void hanabi_native_mouse_up(float content_x, float content_y, int right);
// A drag of the bottom-right resize corner by (dw, dh) in `steps` mouse-dragged
// events, posted at once; AppKit's tracking loop consumes them and the window
// ends resized (a live resize, WillStart/DidEnd fire). Content size afterwards
// is read back by hanabi_native_content_size.
void hanabi_native_drag_resize(int dw, int dh, int steps);
void hanabi_native_content_size(float* w, float* h);
void hanabi_native_window_origin(float* x, float* y);
// A key press (down + up) for one character with modifier flags
// (1 = shift, 2 = control, 4 = option, 8 = command); `key_code` is the
// macOS virtual key code, `chars` the characters the key produces (may be
// empty for a pure modifier or arrow). Goes through the view's keyDown, so the
// responder chain and sokol's key/char events are the real ones.
void hanabi_native_key(unsigned short key_code, const char* chars, unsigned mods);
// Bring the app forward and make its window key. A key equivalent (Cmd+W,
// Cmd+1) is dispatched by NSApplication to the MAIN MENU, and a menu only
// answers for the frontmost app -- so a script that presses a chord has to
// activate first, exactly as a person clicking the window would.
void hanabi_native_activate(void);
// Whether there is a window at all: a script that drives native input in a
// headless run has nothing to drive, and must fail rather than pass quietly.
int hanabi_native_has_window(void);
int hanabi_native_tab_host_is_key(void);
// The modifier part of a chord, held and released on separate FRAMES: a
// polled modifier read (keys.h cmd_down) only sees a modifier that is still
// down when the frame runs, so posting press and release in one batch leaves
// every poll reading false.
void hanabi_native_mods_down(unsigned mods);
void hanabi_native_mods_up(unsigned mods);
// A key press whose modifiers ride ONLY on the key event itself -- no
// flagsChanged before it, no modifier held across frames. That's the
// event an automation client posts (a CGEvent Return with the Shift
// flag set arrives exactly like this, measured), and it's also what a
// fast hand leaves behind when Shift goes back up before the frame
// runs: Return pressed, no modifier key down for a poll to see.
void hanabi_native_key_flags_only(unsigned short key_code, const char* chars,
                                  unsigned mods);

// The pointer itself, through CGEvent at the HID tap.
//
// The NSApp queue above cannot make a drag: AppKit's drag manager follows the
// window server's cursor, not events an application posted to itself, so a
// file drag begun from a posted mouse-down sat where the person's cursor
// happened to be (measured). A tab drag posted the same way also skips the
// window server's choice of window and anything AppKit does before the view
// sees the press. These events take a real mouse's route instead. That means
// the cursor really moves, and posting needs the Accessibility grant the
// windowed smoke machine has; hanabi_native_cg_can_post says so plainly
// rather than letting a script drag nothing and blame the app. Coordinates
// are the same content points as the rest of the bridge. Phase: 0 moved,
// 1 left down, 2 left dragged, 3 left up. The first CG event remembers
// where the cursor was, and restore puts it back.
int hanabi_native_cg_can_post(void);
// Keep the window where the cursor can reach it. A shared box has other
// lanes' windows coming forward, and a real drag onto a covered window
// lands on whoever covered it; the reader's window is visible when they
// drag, so the script's is too. The drag source floats above this level.
void hanabi_native_raise_window(void);
void hanabi_native_cg_mouse(int phase, float content_x, float content_y);
void hanabi_native_cg_restore_cursor(void);

// A file drag from another process, the way the reference receives one from
// the file manager: this binary re-exec'd as a tiny drag source (only the
// scripted-UI build answers that argument), a small window of its own in
// front, and an NSDraggingSession carrying real file URLs once the CGEvent
// press lands on it. AppKit builds the NSDraggingInfo, resolves the
// destination, and reports the operation the destination chose; nothing here
// knows hanabi's queue exists. Paths ride newline-separated.
int hanabi_native_file_source_start(const char* paths, float content_x,
                                    float content_y);
int hanabi_native_file_source_ready(void);
// The source's one-line result ("operation=1 ...") once its session ends,
// or 0 while it is still dragging.
int hanabi_native_file_source_finished(char* out, int cap);
void hanabi_native_file_source_stop(void);
int hanabi_native_drag_source_main(int argc, char* argv[]);

// The other direction: this binary re-exec'd as a tiny drop destination,
// the way the file manager receives a picture dragged out of the
// transcript. It asks AppKit for file URLs, copies what lands into the
// folder it was handed, and knows nothing about Hanabi's dragging session
// beyond what the NSDraggingInfo says. A script then compares the bytes.
int hanabi_native_drop_destination_start(const char* directory, float content_x,
                                         float content_y);
int hanabi_native_drop_destination_ready(void);
void hanabi_native_drop_destination_stop(void);
int hanabi_native_drag_destination_main(int argc, char* argv[]);

// A sheet on a real window, read and pressed as AppKit has it.
//
// Nothing the app draws can say whether Cmd+Q asked anything, and the
// app's own flag for the confirmation couldn't say it either: the defect
// was a focused free-floating alert the reader couldn't see, which every
// in-process flag reported as present. So the state comes from AppKit --
// how many windows carry an attached sheet, whether that sheet is
// visible, and the buttons and text actually in it -- which is also what
// makes the probe fail on the old presentation instead of describing the
// new one. A modal panel is counted separately, so a failure can name
// the thing that was up in the sheet's place.
//
// The heartbeat is what lets a script look at all. A modal session can
// starve MTKView's display link the way a menu's tracking loop does:
// without a timer in the modal mode driving frames, a script facing a
// blocking panel may never run the command that would report it, and
// the run dies as a timeout instead. Armed before the chord,
// it keeps frames coming whichever presentation answers.
void hanabi_native_modal_heartbeat(int on);
// How many windows carry an attached sheet; `out` gets one line naming
// that count, any modal panel, and the first sheet's buttons and text.
int hanabi_native_sheet_state(char* out, int cap);
// Press the sheet button with exactly this title, through AppKit.
int hanabi_native_sheet_press(const char* title);
// Test teardown after a failed modal assertion: a request to quit can't
// escape a modal session, so the process would hang under the very panel
// the assertion just reported.
void hanabi_native_abort_modal(void);
// One log line naming the real window, its content view, who is registered
// for file URLs and who a hit test finds, so a failed drop can be read
// against the destination that was actually installed.
void hanabi_native_drop_destination_report(float content_x, float content_y);
}
