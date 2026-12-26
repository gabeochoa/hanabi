// The AppKit half of file drag-and-drop, against the classes the app really
// runs: sokol's own window and view (looked up by name from src/sokol_impl.mm,
// the same object the app links), hanabi's real install, a real NSPasteboard,
// and the NSDraggingDestination sequence AppKit sends.
//
// HANABI_DROP_TEST cannot prove any of this -- it writes to the queue below
// AppKit, which is exactly how the scripted suite stayed green while drops a
// person actually made did nothing, said nothing, or landed in the pane they
// were not pointing at. What this file cannot do is move a real pointer:
// a system drag needs the window server, a visible window and the person's
// cursor, and a unit gate that grabs the cursor would fight every other lane
// on the machine. So the destination is resolved the way AppKit resolves it
// (hit-test the content view, then walk up to the first view registered for a
// type the pasteboard carries -- measured with real cross-process drags, where
// the registered content view won over sokol's registered window every time),
// and everything from there on is the production code.
//
// Each case runs in its own process: install is a once-per-process fact, and a
// case that poisoned it would otherwise decide every case after it.
//
// This file is not the gate for a person dropping a file any more. It can't
// see AppKit resolve a destination, an inactive window, or a quiet frame
// loop, and it stayed green through exactly those. The windowed smoke drags
// files in from another process with the cursor; what's left here are the
// pasteboard spellings a cursor can't state as clearly.
#import <AppKit/AppKit.h>
#import <MetalKit/MetalKit.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../src/native_extras.h"

extern char** environ;

// This binary links Sokol's real window without the web-view host, so no
// point in it can land in a web view. The app gets the real answer from
// plugins/native_plugins.mm; zero is the whole truth here, and linking the
// host in would drag the plugin store into a pasteboard test for nothing.
extern "C" int hanabi_web_view_at(long, double, double) { return 0; }
extern "C" int hanabi_web_view_press(long, double, double) { return 0; }

static int failures = 0;
#define CHECK(value)                                                        \
    do {                                                                    \
        if (!(value)) {                                                     \
            std::printf("  FAIL: %s line %d\n", #value, __LINE__);         \
            ++failures;                                                     \
        }                                                                   \
    } while (0)

// One drag, as AppKit describes it.
@interface HanabiTestDrag : NSObject <NSDraggingInfo>
@property(nonatomic, strong) NSPasteboard* board;
@property(nonatomic, assign) NSWindow* window;
@property(nonatomic, assign) NSPoint location;
@property(nonatomic, assign) NSDragOperation lastOperation;
@end

@implementation HanabiTestDrag
- (NSWindow*)draggingDestinationWindow { return self.window; }
- (NSDragOperation)draggingSourceOperationMask { return NSDragOperationCopy; }
- (NSPoint)draggingLocation { return self.location; }
- (NSPoint)draggedImageLocation { return self.location; }
- (NSImage*)draggedImage { return nil; }
- (NSPasteboard*)draggingPasteboard { return self.board; }
- (id)draggingSource { return nil; }
- (NSInteger)draggingSequenceNumber { return 1; }
- (void)slideDraggedImageTo:(NSPoint)point { (void)point; }
- (NSArray<NSString*>*)namesOfPromisedFilesDroppedAtDestination:(NSURL*)url {
    (void)url;
    return @[];
}
- (NSDraggingFormation)draggingFormation { return NSDraggingFormationDefault; }
- (void)setDraggingFormation:(NSDraggingFormation)formation { (void)formation; }
- (BOOL)animatesToDestination { return NO; }
- (void)setAnimatesToDestination:(BOOL)flag { (void)flag; }
- (NSInteger)numberOfValidItemsForDrop { return 1; }
- (void)setNumberOfValidItemsForDrop:(NSInteger)count { (void)count; }
- (void)enumerateDraggingItemsWithOptions:(NSDraggingItemEnumerationOptions)options
                                  forView:(NSView*)view
                                  classes:(NSArray<Class>*)classes
                            searchOptions:(NSDictionary<NSPasteboardReadingOptionKey, id>*)search
                               usingBlock:(void (^)(NSDraggingItem*, NSInteger, BOOL*))block {
    (void)options; (void)view; (void)classes; (void)search; (void)block;
}
- (NSRect)draggingImageBounds { return NSZeroRect; }
- (NSSpringLoadingHighlight)springLoadingHighlight { return NSSpringLoadingHighlightNone; }
- (void)resetSpringLoading {}
// NSView's own draggingUpdated: asks the info for this, which is how a
// destination that never implemented draggingUpdated: still drops. A test
// double without it crashes inside AppKit rather than testing hanabi.
- (NSDragOperation)_lastDragDestinationOperation { return self.lastOperation; }
@end

static std::string fixture(const char* name) {
    return (std::filesystem::current_path() / "tests/fixtures/attachments" / name)
        .string();
}

// sokol's window, built the way sokol builds it: its own subclass (which
// registers ITSELF for file URLs in init), its own MTKView subclass with no
// frame of its own, full-size content. Ordered in, but off every screen, so a
// gate run never flashes a window at whoever is using the machine.
static NSWindow* make_sokol_window() {
    Class windowClass = NSClassFromString(@"_sapp_macos_window");
    Class viewClass = NSClassFromString(@"_sapp_macos_view");
    if (windowClass == Nil || viewClass == Nil) {
        std::printf("  FAIL: sokol's window/view classes are not linked\n");
        ++failures;
        return nil;
    }
    NSWindow* window = [[windowClass alloc]
        initWithContentRect:NSMakeRect(-4000, -4000, 1100, 760)
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    MTKView* view = [[viewClass alloc] init];
    [view updateTrackingAreas];
    view.device = MTLCreateSystemDefaultDevice();
    window.contentView = view;
    [window makeFirstResponder:view];
    window.styleMask |= NSWindowStyleMaskFullSizeContentView;
    window.titlebarAppearsTransparent = YES;
    window.titleVisibility = NSWindowTitleHidden;
    [window orderFrontRegardless];
    return window;
}

static NSPasteboard* board_with_files(const std::vector<std::string>& paths) {
    NSString* name = [NSString stringWithFormat:@"hanabi-drop-bridge-%d", getpid()];
    NSPasteboard* board = [NSPasteboard pasteboardWithName:name];
    [board clearContents];
    NSMutableArray* urls = [NSMutableArray array];
    for (const std::string& path : paths)
        [urls addObject:[NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]]];
    [board writeObjects:urls];
    return board;
}

static NSPasteboard* board_with_png() {
    NSString* name = [NSString stringWithFormat:@"hanabi-drop-bridge-%d", getpid()];
    NSPasteboard* board = [NSPasteboard pasteboardWithName:name];
    [board clearContents];
    NSData* png = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:fixture("sample.png").c_str()]];
    [board declareTypes:@[ NSPasteboardTypePNG ] owner:nil];
    [board setData:png forType:NSPasteboardTypePNG];
    return board;
}

// Whom AppKit would hand this drag to, or nil when nobody in the view tree
// asked for anything the pasteboard carries.
static NSView* destination_for(NSWindow* window, NSPasteboard* board, NSPoint location) {
    NSView* hit = [[window contentView] hitTest:location];
    for (NSView* view = hit; view != nil; view = [view superview])
        for (NSString* type in [view registeredDraggedTypes])
            if ([[board types] containsObject:type]) return view;
    return nil;
}

static NativeDropHover hover_now() {
    NativeDropHover hover;
    native_file_drop_hover(&hover);
    return hover;
}

struct Delivered {
    bool hadDestination = false;
    NSDragOperation entered = NSDragOperationNone;
    NSDragOperation updated = NSDragOperationNone;
    bool performed = false;
    std::vector<std::string> queued;
    std::vector<NativeDropPoint> where;
    NativeDropHover hoverWhileOver;
    NativeDropHover hoverAfter;
};

// AppKit's sequence, whole: entered, updated, prepare, perform. A destination
// that answers None to entered is never asked again, which is the whole point
// of several cases below.
static Delivered deliver(NSWindow* window, NSPasteboard* board,
                         NSPoint location = NSMakePoint(700, 110)) {
    Delivered out;
    HanabiTestDrag* drag = [[HanabiTestDrag alloc] init];
    drag.board = board;
    drag.window = window;
    drag.location = location;
    NSView* destination = destination_for(window, board, location);
    out.hadDestination = destination != nil;
    if (destination == nil) return out;
    out.entered = [destination draggingEntered:drag];
    drag.lastOperation = out.entered;
    if (out.entered == NSDragOperationNone) return out;
    out.updated = [destination draggingUpdated:drag];
    if (out.updated == NSDragOperationNone) {
        [destination draggingExited:drag];
        return out;
    }
    out.hoverWhileOver = hover_now();
    if ([destination prepareForDragOperation:drag])
        out.performed = [destination performDragOperation:drag];
    out.hoverAfter = hover_now();
    char path[1024] = {};
    NativeDropPoint where;
    while (native_take_dropped_file(path, sizeof(path), &where)) {
        out.queued.push_back(path);
        out.where.push_back(where);
    }
    return out;
}

static void setup_app() {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
}

// The baseline a person would call "dragging a text file in". This one always
// worked, and saying so matters: the window doesn't swallow the drop, the
// category loads, and the pasteboard read is fine.
static void case_supported_file_reaches_the_queue() {
    setup_app();
    NSWindow* window = make_sokol_window();
    native_filedrop_install();
    CHECK([[[window contentView] registeredDraggedTypes]
        containsObject:NSPasteboardTypeFileURL]);
    Delivered d = deliver(window, board_with_files({fixture("sample.txt")}));
    CHECK(d.hadDestination);
    CHECK(d.entered == NSDragOperationCopy);
    CHECK(d.updated == NSDragOperationCopy);
    CHECK(d.performed);
    CHECK(d.queued.size() == 1);
    if (d.queued.size() == 1) CHECK(d.queued[0] == fixture("sample.txt"));
}

// Install used to take the main window, else the key window, else the first
// visible one -- and if that window's content wasn't Metal, it marked itself
// installed anyway and never looked again. One alert, panel or status window
// in front on the first frame therefore cost the process its drops for good.
static void case_install_finds_the_metal_window() {
    setup_app();
    NSWindow* decoy = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(-4000, -4000, 300, 200)
                  styleMask:NSWindowStyleMaskTitled
                    backing:NSBackingStoreBuffered
                      defer:NO];
    [decoy setContentView:[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 300, 200)]];
    [decoy orderFrontRegardless];
    [decoy makeKeyWindow];
    NSWindow* window = make_sokol_window();
    native_filedrop_install();
    CHECK([[[window contentView] registeredDraggedTypes]
        containsObject:NSPasteboardTypeFileURL]);
    Delivered d = deliver(window, board_with_files({fixture("sample.txt")}));
    CHECK(d.performed);
    CHECK(d.queued.size() == 1);
}

// A zip, a log, a movie: answered None at draggingEntered, so AppKit showed a
// prohibition sign and the app never learned a drop had been attempted. The
// composer already knows how to say why a file can't go; it just never got
// the chance. Accept the drop, queue the path, let intake explain.
static void case_unsupported_file_still_arrives() {
    setup_app();
    NSWindow* window = make_sokol_window();
    native_filedrop_install();
    Delivered d = deliver(window, board_with_files({fixture("sample.zip")}));
    CHECK(d.hadDestination);
    CHECK(d.entered == NSDragOperationCopy);
    CHECK(d.performed);
    CHECK(d.queued.size() == 1);
    if (d.queued.size() == 1) CHECK(d.queued[0] == fixture("sample.zip"));
}

// Mixed drops were the quietest failure of all: the good files staged, the
// rest vanished, and nothing anywhere said a file had been left behind.
static void case_mixed_drop_keeps_every_file() {
    setup_app();
    NSWindow* window = make_sokol_window();
    native_filedrop_install();
    Delivered d = deliver(window, board_with_files({fixture("sample.txt"),
                                                    fixture("sample.zip"),
                                                    fixture("sample.md")}));
    CHECK(d.performed);
    CHECK(d.queued.size() == 3);
}

// Dragging a picture out of a browser gives pixels, not a file URL. The view
// registered for file URLs alone, so that drag had no destination in hanabi
// at all -- while pasting the same picture worked.
static void case_image_data_becomes_a_file() {
    setup_app();
    NSWindow* window = make_sokol_window();
    native_filedrop_install();
    Delivered d = deliver(window, board_with_png());
    CHECK(d.hadDestination);
    CHECK(d.entered == NSDragOperationCopy);
    CHECK(d.performed);
    CHECK(d.queued.size() == 1);
    if (d.queued.size() == 1) {
        CHECK(std::filesystem::is_regular_file(d.queued[0]));
        CHECK(d.queued[0].size() > 4 &&
              d.queued[0].substr(d.queued[0].size() - 4) == ".png");
    }
}

static void case_multi_file_order_survives() {
    setup_app();
    NSWindow* window = make_sokol_window();
    native_filedrop_install();
    const std::vector<std::string> files = {fixture("sample.png"), fixture("sample.md"),
                                            fixture("sample.txt"), fixture("sample.pdf")};
    Delivered d = deliver(window, board_with_files(files));
    CHECK(d.performed);
    CHECK(d.queued == files);
}


// The point the person let go at, in the UI's own space. The window is 760
// tall and the drag sits 110 from its bottom, so the composer side of the
// window is y=650 -- get the flip wrong and every drop routes to a tab strip.
static void case_drop_carries_its_point_and_hover() {
    setup_app();
    NSWindow* window = make_sokol_window();
    native_filedrop_install();
    CHECK(!hover_now().active);
    Delivered d = deliver(window, board_with_files({fixture("sample.txt"),
                                                    fixture("sample.md")}),
                          NSMakePoint(700, 110));
    CHECK(d.hoverWhileOver.active);
    CHECK(d.hoverWhileOver.supported);
    CHECK(d.hoverWhileOver.count == 2);
    CHECK(d.hoverWhileOver.x == 700.0f && d.hoverWhileOver.y == 650.0f);
    CHECK(!d.hoverAfter.active);
    CHECK(d.where.size() == 2);
    for (const NativeDropPoint& where : d.where) {
        CHECK(where.has_location);
        CHECK(where.x == 700.0f && where.y == 650.0f);
    }
    // One wake for the whole gesture's changes, then quiet again: an idle
    // frame loop must not spin because a drag once passed over the window.
    CHECK(native_file_drop_activity());
    CHECK(!native_file_drop_activity());
}

// Leaving without letting go clears the highlight, and a drag nothing can
// stage says so in the hover rather than pretending.
static void case_hover_clears_when_the_drag_leaves() {
    setup_app();
    NSWindow* window = make_sokol_window();
    native_filedrop_install();
    NSPasteboard* board = board_with_files({fixture("sample.zip")});
    NSView* destination = destination_for(window, board, NSMakePoint(200, 400));
    CHECK(destination != nil);
    HanabiTestDrag* drag = [[HanabiTestDrag alloc] init];
    drag.board = board;
    drag.window = window;
    drag.location = NSMakePoint(200, 400);
    CHECK([destination draggingEntered:drag] == NSDragOperationCopy);
    CHECK(hover_now().active);
    CHECK(!hover_now().supported);
    [destination draggingExited:drag];
    CHECK(!hover_now().active);
    CHECK(!native_dropped_image_pending());
}

// A lazy source declares the file type before it writes the files behind
// it. The destination used to read the data at entered and answer None when
// that came back empty, and None is final: AppKit never asks again, however
// real the files are by the time the reader lets go.
static void case_a_lazy_source_is_not_refused_at_entered() {
    setup_app();
    NSWindow* window = make_sokol_window();
    native_filedrop_install();
    NSString* name = [NSString stringWithFormat:@"hanabi-drop-bridge-%d", getpid()];
    NSPasteboard* board = [NSPasteboard pasteboardWithName:name];
    [board clearContents];
    [board declareTypes:@[ NSPasteboardTypeFileURL ] owner:nil];
    NSView* destination = destination_for(window, board, NSMakePoint(700, 110));
    CHECK(destination != nil);
    if (destination == nil) return;
    HanabiTestDrag* drag = [[HanabiTestDrag alloc] init];
    drag.board = board;
    drag.window = window;
    drag.location = NSMakePoint(700, 110);
    CHECK([destination draggingEntered:drag] == NSDragOperationCopy);
    CHECK(hover_now().active);
    [destination draggingExited:drag];
}

// The files behind a filenames list, with no file URLs written at all.
static void case_a_filenames_list_still_stages() {
    setup_app();
    NSWindow* window = make_sokol_window();
    native_filedrop_install();
    NSString* name = [NSString stringWithFormat:@"hanabi-drop-bridge-%d", getpid()];
    NSPasteboard* board = [NSPasteboard pasteboardWithName:name];
    [board clearContents];
    [board declareTypes:@[ @"NSFilenamesPboardType" ] owner:nil];
    [board setPropertyList:@[ [NSString stringWithUTF8String:fixture("sample.txt").c_str()] ]
                   forType:@"NSFilenamesPboardType"];
    Delivered d = deliver(window, board);
    CHECK(d.hadDestination);
    CHECK(d.entered == NSDragOperationCopy);
    CHECK(d.performed);
    CHECK(d.queued.size() == 1);
    if (d.queued.size() == 1) CHECK(d.queued[0] == fixture("sample.txt"));
}

struct Case {
    const char* name;
    void (*run)();
};
static const Case kCases[] = {
    {"supported_file_reaches_the_queue", case_supported_file_reaches_the_queue},
    {"install_finds_the_metal_window", case_install_finds_the_metal_window},
    {"unsupported_file_still_arrives", case_unsupported_file_still_arrives},
    {"mixed_drop_keeps_every_file", case_mixed_drop_keeps_every_file},
    {"image_data_becomes_a_file", case_image_data_becomes_a_file},
    {"multi_file_order_survives", case_multi_file_order_survives},
    {"drop_carries_its_point_and_hover", case_drop_carries_its_point_and_hover},
    {"hover_clears_when_the_drag_leaves", case_hover_clears_when_the_drag_leaves},
    {"a_lazy_source_is_not_refused_at_entered", case_a_lazy_source_is_not_refused_at_entered},
    {"a_filenames_list_still_stages", case_a_filenames_list_still_stages},
};

int main(int argc, char** argv) {
    @autoreleasepool {
        if (argc > 1) {
            for (const Case& c : kCases)
                if (std::strcmp(argv[1], c.name) == 0) {
                    c.run();
                    return failures == 0 ? 0 : 1;
                }
            std::printf("unknown case %s\n", argv[1]);
            return 2;
        }
        char self[4096] = {};
        uint32_t size = sizeof(self);
        if (_NSGetExecutablePath(self, &size) != 0) return 2;
        int failed = 0;
        for (const Case& c : kCases) {
            std::printf("%s\n", c.name);
            std::fflush(stdout);
            pid_t pid = 0;
            char* args[] = {self, const_cast<char*>(c.name), nullptr};
            if (posix_spawn(&pid, self, nullptr, nullptr, args, environ) != 0) {
                std::printf("  FAIL: couldn't start the case\n");
                ++failed;
                continue;
            }
            int status = 0;
            waitpid(pid, &status, 0);
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) ++failed;
        }
        if (failed == 0) {
            std::printf("OK\n");
            return 0;
        }
        std::printf("%d case(s) failed\n", failed);
        return 1;
    }
}
