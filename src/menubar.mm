// menubar.mm
// Native macOS menu-bar extra (NSStatusItem) for hanabi. Obj-C++ behind the
// extern "C" seam declared in menubar.h — same pattern as metal_activate_app()
// in sokol_impl.mm (an AppKit function the C++ core calls without knowing any
// Obj-C). This is an ambient affordance: a small glyph in the system menu bar
// whose title reflects "N blocked on you", with a quick-action dropdown.
//
// Threading: install + updates must run on the main thread. The app's frame
// loop runs on the main thread, so the direct calls from app_frame are safe.
//
// Action routing: the menu items are immediate UI on the AppKit side; they set
// file-static atomic flags here, and the C++ frame loop polls + clears them via
// menubar_take_*(). This keeps the immediate-mode C++ core the single owner of
// app state (no cross-thread mutation of ECS components from a menu callback).

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#include <branding.h>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

#include "menubar.h"
#include "ui/faces.h"
#include "ui/face_menubar.h"
#include <vector>
#include "resize_drive.h"
#include "settings.h"
#include "edit_verbs.h"
#include "quit_confirmation.h"
#include "shortcuts.h"
#include "menu_catalog.h"

// ---- action flags: set on the main thread by menu items, drained by C++ ----
static std::atomic<bool> g_want_show{false};
static std::atomic<bool> g_want_new_task{false};
static std::atomic<int> g_command{-1};
static std::atomic<int> g_recording_command{-1};
static std::atomic<int> g_recorded_key{0};
static std::atomic<unsigned char> g_recorded_modifiers{0};
static std::atomic<int> g_rule_key{0};
static std::atomic<unsigned char> g_rule_modifiers{0};
static std::atomic<int> g_quit_hint{0};
static std::atomic<bool> g_model_picker_open{false};

// ---- the status item + its menu rows we mutate on count change -------------
static NSStatusItem* g_status_item = nil;
static NSMenuItem* g_status_row = nil;   // the live "N blocked on you" row
static int g_last_blocked = -1;          // change-guard for menubar_set_blocked
static std::string g_chip;
static bool g_chip_shown = false;
static NSMenu* g_main_menu = nil;
static std::array<NSMenuItem*, hanabi::shortcuts::kDefinitions.size()>
    g_command_items{};
struct StandardMenuBinding {
    NSMenuItem* item = nil;
    std::string key;
    NSEventModifierFlags modifiers = 0;
};
static std::vector<StandardMenuBinding> g_standard_bindings;

// A small firework/spark glyph for the ambient icon. Generic — no branding.
// U+2726 BLACK FOUR POINTED STAR reads as a spark/firework at menu-bar size.
static NSString* const kGlyph = @"\u2726";

// Target object for the menu items. Lives for the process lifetime.
@interface HanabiMenuTarget : NSObject
- (void)onShow:(id)sender;
- (void)onNewTask:(id)sender;
- (void)onQuit:(id)sender;
- (void)onCommand:(id)sender;
@end

@implementation HanabiMenuTarget
- (void)onShow:(id)sender {
    (void)sender;
    g_want_show.store(true);
}
- (void)onNewTask:(id)sender {
    (void)sender;
    g_want_show.store(true);
    g_command.store(static_cast<int>(hanabi::shortcuts::Command::NewTask));
}
- (void)onQuit:(id)sender {
    (void)sender;
    menubar_request_quit();
}
- (BOOL)validateMenuItem:(NSMenuItem*)item {
    if (item.action != @selector(onCommand:)) return YES;
    const int command = static_cast<int>(item.tag);
    if (command == static_cast<int>(hanabi::shortcuts::Command::CloseKeptTab) &&
        !hanabi_native_tab_host_is_key())
        return NO;
    return menubar_command_enabled(command) ? YES : NO;
}

- (void)onCommand:(id)sender {
    NSMenuItem* item = (NSMenuItem*)sender;
    const int command = static_cast<int>(item.tag);
    NSEvent* event = [NSApp currentEvent];
    if (g_recording_command.load() >= 0 && event != nil &&
        event.type == NSEventTypeKeyDown && command >= 0 &&
        command < static_cast<int>(hanabi::shortcuts::Command::Count)) {
        const auto shortcut = Settings::get().get_shortcut(
            static_cast<hanabi::shortcuts::Command>(command));
        g_recorded_key.store(shortcut.key);
        g_recorded_modifiers.store(shortcut.modifiers);
        return;
    }
    if (command == static_cast<int>(hanabi::shortcuts::Command::CloseKeptTab) &&
        !hanabi_native_tab_host_is_key())
        return;
    g_command.store(command);
}
@end

static HanabiMenuTarget* g_target = nil;

static bool bundled_app() {
    NSString* identifier = [[NSBundle mainBundle] bundleIdentifier];
    NSString* expected = [NSString
        stringWithUTF8String:product_branding::kBundleIdentifier];
    return identifier != nil && [identifier isEqualToString:expected];
}

static NSEventModifierFlags native_modifiers(std::uint8_t modifiers) {
    NSEventModifierFlags flags = 0;
    if (modifiers & hanabi::shortcuts::CommandModifier)
        flags |= NSEventModifierFlagCommand;
    if (modifiers & hanabi::shortcuts::ShiftModifier)
        flags |= NSEventModifierFlagShift;
    if (modifiers & hanabi::shortcuts::OptionModifier)
        flags |= NSEventModifierFlagOption;
    if (modifiers & hanabi::shortcuts::ControlModifier)
        flags |= NSEventModifierFlagControl;
    return flags;
}

bool menubar_edit_binding(const char* selector, unsigned short* keyCode,
                           unsigned long long* modifiers) {
    if (selector == nullptr || keyCode == nullptr || modifiers == nullptr)
        return false;
    struct Binding {
        const char* selector;
        unsigned short keyCode;
        NSEventModifierFlags modifiers;
    };
    static const Binding bindings[] = {
        {"undo:", kVK_ANSI_Z, NSEventModifierFlagCommand},
        {"redo:", kVK_ANSI_Z,
         NSEventModifierFlagCommand | NSEventModifierFlagShift},
        {"cut:", kVK_ANSI_X, NSEventModifierFlagCommand},
        {"copy:", kVK_ANSI_C, NSEventModifierFlagCommand},
        {"paste:", kVK_ANSI_V, NSEventModifierFlagCommand},
        {"selectAll:", kVK_ANSI_A, NSEventModifierFlagCommand},
    };
    for (const auto& binding : bindings) {
        if (std::strcmp(selector, binding.selector) != 0) continue;
        *keyCode = binding.keyCode;
        *modifiers = static_cast<unsigned long long>(binding.modifiers);
        return true;
    }
    return false;
}

@interface HanabiEditBridge : NSResponder
@end

@implementation HanabiEditBridge
- (void)undo:(id)sender {
    (void)sender;
    menubar_push_edit_verb(static_cast<int>(hanabi::EditVerb::Undo));
}
- (void)redo:(id)sender {
    (void)sender;
    menubar_push_edit_verb(static_cast<int>(hanabi::EditVerb::Redo));
}
- (void)cut:(id)sender {
    (void)sender;
    menubar_push_edit_verb(static_cast<int>(hanabi::EditVerb::Cut));
}
- (void)copy:(id)sender {
    (void)sender;
    menubar_push_edit_verb(static_cast<int>(hanabi::EditVerb::Copy));
}
- (void)paste:(id)sender {
    (void)sender;
    menubar_push_edit_verb(static_cast<int>(hanabi::EditVerb::Paste));
}
- (void)selectAll:(id)sender {
    (void)sender;
    menubar_push_edit_verb(static_cast<int>(hanabi::EditVerb::SelectAll));
}
@end

// The Edit menu eats Cmd+A/C/V/X/Z whether or not anyone answers them, so
// this bridge is the only path those chords have in a real window: sokol
// never sees the keyDown, and the in-app chord readers can't fire. It used
// to splice into [NSApp keyWindow] once, on the first frame, which is
// exactly when the app often isn't active yet -- measured active=0,
// keyWindow=nil, windows=1, with diagnostics still saying "installed"
// because the object existed. Every Edit chord silently did nothing for
// that whole launch. So: every ordinary window gets its own bridge (one
// responder can only sit in one chain), panels and alerts keep theirs, and
// a window becoming key retries, which covers a window created later.
static bool edit_bridge_in_chain(NSWindow* window) {
    for (NSResponder* r = window.contentView; r != nil; r = r.nextResponder)
        if ([r isKindOfClass:[HanabiEditBridge class]]) return true;
    return false;
}

static void ensure_edit_bridges(void) {
    for (NSWindow* window in [NSApp windows]) {
        if ([window isKindOfClass:[NSPanel class]]) continue;
        NSView* content = window.contentView;
        if (content == nil || edit_bridge_in_chain(window)) continue;
        HanabiEditBridge* bridge = [[HanabiEditBridge alloc] init];
        bridge.nextResponder = content.nextResponder;
        content.nextResponder = bridge;
        if (std::getenv("HANABI_DBG_EDIT"))
            std::fprintf(stderr, "[edit] bridge spliced into window %p\n", (void*)window);
    }
}

static NSMenuItem* item(NSString* title, SEL action, NSString* key,
                        id target) {
    NSMenuItem* result = [[[NSMenuItem alloc] initWithTitle:title
                                                    action:action
                                             keyEquivalent:key] autorelease];
    result.target = target;
    return result;
}

static NSMenuItem* command_item(hanabi::shortcuts::Command command) {
    const auto& def = hanabi::shortcuts::definition(command);
    NSString* title = [NSString stringWithUTF8String:
        std::string(def.title).c_str()];
    NSMenuItem* result = item(title, @selector(onCommand:), @"", g_target);
    result.tag = static_cast<NSInteger>(command);
    g_command_items[hanabi::shortcuts::index(command)] = result;
    return result;
}


void menubar_refresh_shortcuts(void) {
    if (g_main_menu == nil) return;
    const bool recording = g_recording_command.load() >= 0;
    for (const auto& def : hanabi::shortcuts::kDefinitions) {
        NSMenuItem* menuItem =
            g_command_items[hanabi::shortcuts::index(def.command)];
        if (menuItem == nil) continue;
        if (recording || !Settings::get().get_shortcut_enabled(def.command)) {
            menuItem.keyEquivalent = @"";
            continue;
        }
        const auto shortcut = Settings::get().get_shortcut(def.command);
        const std::string equivalent =
            hanabi::shortcuts::shifted_alias(def.command, shortcut)
                ? std::string("+")
                : hanabi::shortcuts::native_key_equivalent(shortcut);
        menuItem.keyEquivalent =
            [NSString stringWithUTF8String:equivalent.c_str()];
        menuItem.keyEquivalentModifierMask =
            native_modifiers(shortcut.modifiers);
    }
}

static void collect_standard_bindings(NSMenu* menu) {
    for (NSMenuItem* menuItem in menu.itemArray) {
        if (menuItem.target != g_target && menuItem.keyEquivalent.length > 0) {
            g_standard_bindings.push_back(
                {menuItem, std::string(menuItem.keyEquivalent.UTF8String),
                 menuItem.keyEquivalentModifierMask});
        }
        if (menuItem.submenu != nil)
            collect_standard_bindings(menuItem.submenu);
    }
}

static void install_main_menu() {
    // NOT gated on the bundle any more. macOS delivers a Cmd chord through
    // -performKeyEquivalent:, and sokol's view answers NO to everything but
    // Tab (sokol_app.h), so a Cmd key never becomes a keyDown and the in-app
    // fallback in command_system.h -- keys::shortcut_pressed -- can never see
    // one. The MAIN MENU is the only thing that answers a key equivalent, and
    // `make run` launches output/hanabi.exe directly (scripts/run_app.sh), an
    // unbundled process: every Cmd shortcut in the app (Cmd+1..9 select tab,
    // Cmd+W close tab, Cmd+T new tab, Cmd+, settings) silently did nothing on
    // the path the app is actually developed and run on. An unbundled process
    // can hold a main menu perfectly well once it is a regular activation
    // policy app, which it is by the time this runs.
    if (g_main_menu != nil) return;

    NSString* appName =
        [NSString stringWithUTF8String:product_branding::kAppName];
    g_main_menu = [[NSMenu alloc] initWithTitle:@""];
    // The menu is built from menu_catalog.h, the same table the palette, the
    // shortcuts pane and the cheat sheet walk. Before this the native menu
    // was hand-built here and every other reader kept its own list, which is
    // how nine workspace commands ended up in no menu at all -- and the menu
    // is the only thing that answers a Cmd key equivalent.
    for (const auto& menu : hanabi::menu_catalog::menus()) {
        const std::string title =
            hanabi::menu_catalog::named(menu.title, product_branding::kAppName);
        NSString* name = [NSString stringWithUTF8String:title.c_str()];
        NSMenuItem* root = item(name, nil, @"", nil);
        NSMenu* ns = [[[NSMenu alloc] initWithTitle:name] autorelease];
        for (const auto& entry : menu.items) {
            using Kind = hanabi::menu_catalog::Item::Kind;
            if (entry.kind == Kind::Separator) {
                [ns addItem:[NSMenuItem separatorItem]];
            } else if (entry.kind == Kind::Services) {
                NSMenuItem* servicesRoot = item(@"Services", nil, @"", nil);
                NSMenu* servicesMenu =
                    [[[NSMenu alloc] initWithTitle:@"Services"] autorelease];
                servicesRoot.submenu = servicesMenu;
                [ns addItem:servicesRoot];
                [NSApp setServicesMenu:servicesMenu];
            } else if (entry.kind == Kind::Command) {
                [ns addItem:command_item(entry.command)];
            } else {
                // About is a command now: it opens the About pane, not the
                // standard panel, which knows nothing about this build.
                const std::string words = hanabi::menu_catalog::title_of(
                    entry, product_branding::kAppName);
                const std::string equivalent =
                    hanabi::shortcuts::native_key_equivalent(entry.chord);
                SEL action = NSSelectorFromString(
                    [NSString stringWithUTF8String:std::string(entry.selector).c_str()]);
                NSMenuItem* row = item([NSString stringWithUTF8String:words.c_str()],
                                       action,
                                       [NSString stringWithUTF8String:equivalent.c_str()],
                                       entry.selector == "onQuit:" ? g_target : nil);
                if (!entry.chord.empty())
                    row.keyEquivalentModifierMask = native_modifiers(entry.chord.modifiers);
                [ns addItem:row];
            }
        }
        root.submenu = ns;
        [g_main_menu addItem:root];
        if (menu.title == "Window") [NSApp setWindowsMenu:ns];
        if (menu.title == "Help") [NSApp setHelpMenu:ns];
    }
    (void)appName;

    [NSApp setMainMenu:g_main_menu];
    g_standard_bindings.clear();
    collect_standard_bindings(g_main_menu);
    ensure_edit_bridges();
    [[NSNotificationCenter defaultCenter]
        addObserverForName:NSWindowDidBecomeKeyNotification
                    object:nil
                     queue:nil
                usingBlock:^(NSNotification*) { ensure_edit_bridges(); }];
    menubar_refresh_shortcuts();
}

// Compose the menu-bar title from the blocked count: glyph + count when there
// is attention, glyph alone when calm.
static NSString* title_for_blocked(int n) {
    if (n > 0) return [NSString stringWithFormat:@"%@ %d", kGlyph, n];
    return kGlyph;
}

static int g_faces_state_forward = -1;
static void refresh_status_title() {
    if (g_status_item == nil) return;
    const int n = g_last_blocked < 0 ? 0 : g_last_blocked;
    if (g_chip_shown) {
        // The chip replaces the bare blocked count rather than standing
        // beside it: two numbers for overlapping sets is a puzzle.
        NSString* chip = [NSString stringWithUTF8String:g_chip.c_str()];
        g_status_item.button.title =
            g_faces_state_forward == 1
                ? ([chip length] ? [NSString stringWithFormat:@" %@", chip] : @"")
                : ([chip length] ? [NSString stringWithFormat:@"%@ %@", kGlyph, chip]
                                 : kGlyph);
        return;
    }
    g_status_item.button.title =
        g_faces_state_forward == 1
            ? (n > 0 ? [NSString stringWithFormat:@" %d", n] : @"")
            : title_for_blocked(n);
}
void menubar_set_chip(const char* text) {
    const bool shown = text != nullptr;
    const std::string next = shown ? text : "";
    if (shown == g_chip_shown && next == g_chip) return;
    g_chip_shown = shown;
    g_chip = next;
    @autoreleasepool { refresh_status_title(); }
}

// Compose the live status-row label.
static NSString* status_for_blocked(int n) {
    if (n > 0) return [NSString stringWithFormat:@"%d blocked on you", n];
    return @"All caught up";
}

// ---- the chord monitor -----------------------------------------------------
//
// A Cmd chord never becomes a keyDown the app can poll: AppKit answers
// it through the main menu, or nobody answers it at all. That was fine
// while every bindable command had a menu row, and it stops being fine
// the moment a reader's rule gives Cmd+W a second meaning or binds a
// command no menu lists. So a local monitor looks at Cmd chords first
// -- but only takes one the reader's rules actually claim, plus Cmd+Q
// while a hold or double-press mode guards it. Everything else
// returns untouched and keeps the exact path it always had, menu,
// Edit bridge and all, which is what makes this safe to add under a
// working keyboard.
//
// The monitor decides nothing about context. It hands the chord to
// the command system, the one place that knows where the keyboard is.
static NSTimer* g_quit_hold_timer = nil;
static double g_quit_first_press = 0.0;

static void cancel_quit_hold(void) {
    [g_quit_hold_timer invalidate];
    g_quit_hold_timer = nil;
}

static void install_chord_monitor(void) {
    static bool installed = false;
    if (installed) return;
    installed = true;
    [NSEvent addLocalMonitorForEventsMatchingMask:(NSEventMaskKeyDown |
                                                   NSEventMaskKeyUp |
                                                   NSEventMaskFlagsChanged)
                                          handler:^NSEvent*(NSEvent* event) {
        namespace qc = hanabi::quit_confirmation;
        const NSEventModifierFlags flags = event.modifierFlags;
        const bool command = (flags & NSEventModifierFlagCommand) != 0;
        if (event.type != NSEventTypeKeyDown) {
            // Letting go of Q, or of Command, ends a hold. The events
            // themselves travel on: nothing else was waiting on them,
            // and swallowing a keyUp would leave sokol holding a key.
            if (!command) cancel_quit_hold();
            if (event.type == NSEventTypeKeyUp &&
                [event.charactersIgnoringModifiers isEqualToString:@"q"])
                cancel_quit_hold();
            return event;
        }
        if (!command || g_recording_command.load() >= 0) return event;
        NSString* chars = event.charactersIgnoringModifiers != nil ? event.charactersIgnoringModifiers : @"";
        const qc::Mode mode = Settings::get().get_quit_mode();
        const bool quitChord =
            [chars isEqualToString:@"q"] &&
            (flags & (NSEventModifierFlagShift | NSEventModifierFlagOption |
                      NSEventModifierFlagControl)) == 0;
        if (quitChord && (mode == qc::Mode::Hold || mode == qc::Mode::DoublePress)) {
            if (event.isARepeat) return nil;  // repeats don't count, or restart
            const double now = [[NSProcessInfo processInfo] systemUptime];
            if (mode == qc::Mode::Hold) {
                cancel_quit_hold();
                g_quit_hint.store(1);
                g_quit_hold_timer = [NSTimer
                    scheduledTimerWithTimeInterval:qc::kHoldSeconds
                                           repeats:NO
                                             block:^(NSTimer*) {
                                                 g_quit_hold_timer = nil;
                                                 [NSApp terminate:nil];
                                             }];
            } else if (qc::double_press_completes(g_quit_first_press, now)) {
                g_quit_first_press = 0.0;
                [NSApp terminate:nil];
            } else {
                g_quit_first_press = now;
                g_quit_hint.store(2);
            }
            return nil;
        }
        std::uint8_t modifiers = hanabi::shortcuts::CommandModifier;
        if (flags & NSEventModifierFlagShift) modifiers |= hanabi::shortcuts::ShiftModifier;
        if (flags & NSEventModifierFlagOption) modifiers |= hanabi::shortcuts::OptionModifier;
        if (flags & NSEventModifierFlagControl) modifiers |= hanabi::shortcuts::ControlModifier;
        const auto chord =
            hanabi::keybindings::chord_from_native(chars.UTF8String, modifiers);
        if (!chord) return event;
        bool claimed = false;
        for (const auto& rule : Settings::get().keybinding_rules())
            claimed = claimed || rule.chord == *chord;
        // The picker's own chords, only while it's up: Cmd+1..9 belong
        // to the workspace menu the rest of the time, and taking them
        // here unconditionally would break that menu to serve a panel
        // nobody had opened. The registry still resolves the chord, so
        // a reader's rule over one of these keys wins as usual.
        if (!claimed && g_model_picker_open.load())
            for (const auto& [picker, command] :
                 hanabi::keybindings::model_picker_chords()) {
                (void)command;
                claimed = claimed || picker == *chord;
            }
        if (!claimed) return event;
        g_rule_modifiers.store(chord->modifiers);
        g_rule_key.store(chord->key);
        return nil;
    }];
}

void menubar_install(void) {
    @autoreleasepool {
        // Idempotent: only ever create one status item.
        if (g_status_item != nil) return;
        // NSApp must exist (the windowed run creates it). Guard defensively so
        // a mis-timed call is a no-op rather than a crash; the caller retries
        // next frame.
        if (NSApp == nil) return;

        g_target = [[HanabiMenuTarget alloc] init];
        install_main_menu();
        install_chord_monitor();

        g_status_item = [[NSStatusBar systemStatusBar]
            statusItemWithLength:NSVariableStatusItemLength];
        // Retain across autorelease pool — status items are otherwise released.
        [g_status_item retain];

        g_status_item.button.title = title_for_blocked(0);

        NSMenu* menu = [[NSMenu alloc] init];
        menu.autoenablesItems = NO;  // we control enabled state explicitly

        // Disabled header row.
        NSString* app_name =
            [NSString stringWithUTF8String:product_branding::kAppName];
        NSMenuItem* header = [[NSMenuItem alloc] initWithTitle:app_name
                                                        action:nil
                                                 keyEquivalent:@""];
        [header setEnabled:NO];
        [menu addItem:header];

        // Live status row (disabled — it's a label, not an action).
        g_status_row = [[NSMenuItem alloc] initWithTitle:status_for_blocked(0)
                                                  action:nil
                                           keyEquivalent:@""];
        [g_status_row setEnabled:NO];
        [menu addItem:g_status_row];
        [g_status_row retain];

        [menu addItem:[NSMenuItem separatorItem]];

        NSString* show_title = [NSString stringWithFormat:@"Show %@", app_name];
        NSMenuItem* show = [[NSMenuItem alloc] initWithTitle:show_title
                                                      action:@selector(onShow:)
                                               keyEquivalent:@""];
        [show setTarget:g_target];
        [menu addItem:show];

        NSMenuItem* newTask = [[NSMenuItem alloc]
            initWithTitle:@"New task\u2026"
                   action:@selector(onNewTask:)
            keyEquivalent:@""];
        [newTask setTarget:g_target];
        [menu addItem:newTask];

        [menu addItem:[NSMenuItem separatorItem]];

        NSString* quit_title = [NSString stringWithFormat:@"Quit %@", app_name];
        NSMenuItem* quit = [[NSMenuItem alloc] initWithTitle:quit_title
                                                      action:@selector(onQuit:)
                                               keyEquivalent:@""];
        [quit setTarget:g_target];
        [menu addItem:quit];

        g_status_item.menu = menu;

        g_last_blocked = 0;
        NSLog(@"menubar: installed, title=%@", g_status_item.button.title);
    }
}

static std::array<std::atomic<int>, hanabi::shortcuts::kDefinitions.size()> g_command_enabled{};

static hanabi::EditVerbQueue g_edit_verbs;

void menubar_push_edit_verb(int verb) {
    if (std::getenv("HANABI_DBG_EDIT")) std::fprintf(stderr, "[edit] bridge verb %d\n", verb);
    g_edit_verbs.push(verb);
}

bool menubar_take_edit_verb(int* verb) { return g_edit_verbs.take(verb); }

// The confirmation, while it's up. Retained here because the sheet
// outlives the call that presented it, and its presence is also the
// guard: a second Cmd+Q while the reader is already being asked doesn't
// stack a second question behind the first.
static NSAlert* g_quit_alert = nil;

// The window a sheet can attach to. Panels and sheets keep theirs, the
// way the edit bridges do; a visible ordinary window beats a hidden one,
// and the key window beats both, because that's the one the chord was
// pressed in. Nil only when the process has no ordinary window at all.
static NSWindow* quit_host_window(void) {
    const auto usable = [](NSWindow* w) {
        return w != nil && ![w isKindOfClass:[NSPanel class]] && w.sheetParent == nil;
    };
    if (usable([NSApp keyWindow])) return [NSApp keyWindow];
    if (usable([NSApp mainWindow])) return [NSApp mainWindow];
    NSWindow* hidden = nil;
    for (NSWindow* w in [NSApp windows]) {
        if (!usable(w)) continue;
        if ([w isVisible]) return w;
        if (hidden == nil) hidden = w;
    }
    return hidden;
}

// One ending for both presentations. The guard clears first, so the next
// Cmd+Q can ask again; "Don't ask again" and termination both belong to
// Quit alone, and an aborted modal reads as Cancel through
// answer_for_button rather than quitting on a response nobody chose.
static void settle_quit_confirmation(NSModalResponse response) {
    namespace qc = hanabi::quit_confirmation;
    NSAlert* alert = g_quit_alert;
    g_quit_alert = nil;
    if (alert == nil) return;
    const qc::Answer answer =
        qc::answer_for_button(static_cast<int>(response - NSAlertFirstButtonReturn));
    if (qc::should_disable(answer, alert.suppressionButton.state == NSControlStateValueOn))
        Settings::get().set_confirm_quit(false);
    [alert release];
    if (answer == qc::Answer::Quit) [NSApp terminate:nil];
}

void menubar_request_quit(void) {
    namespace qc = hanabi::quit_confirmation;
    if (g_quit_alert != nil) return;
    NSEvent* event = [NSApp currentEvent];
    const bool keyDown = event != nil && event.type == NSEventTypeKeyDown;
    const bool commandDown = event != nil && (event.modifierFlags & NSEventModifierFlagCommand) != 0;
    std::string chars;
    if (keyDown && event.charactersIgnoringModifiers != nil)
        chars = event.charactersIgnoringModifiers.UTF8String;
    const qc::Invocation invocation = qc::invocation(keyDown, commandDown, chars);
    if (Settings::get().get_quit_mode() != qc::Mode::Ask ||
        !qc::should_ask(Settings::get().get_confirm_quit(), invocation)) {
        [NSApp terminate:nil];
        return;
    }
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = [NSString stringWithUTF8String:qc::title(product_branding::kAppName).c_str()];
    alert.informativeText = [NSString stringWithUTF8String:qc::body(product_branding::kAppName).c_str()];
    [alert addButtonWithTitle:[NSString stringWithUTF8String:std::string(qc::kQuitButton).c_str()]];
    [alert addButtonWithTitle:[NSString stringWithUTF8String:std::string(qc::kCancelButton).c_str()]];
    alert.showsSuppressionButton = YES;
    alert.suppressionButton.title = [NSString stringWithUTF8String:std::string(qc::kSuppressionTitle).c_str()];
    g_quit_alert = alert;
    // A sheet on the window, not a panel of its own. Centering a free
    // alert on the key window still left AppKit free to put it behind
    // another window or on a display nobody was looking at -- measured
    // as a focused alert the reader couldn't see, so Cmd+Q read as doing
    // nothing while a modal session beeped at every click after it. A
    // sheet can't be anywhere but on its window. Activating first is what
    // the pickers in native_extras.mm do, for the same reason: a bare
    // executable isn't a foreground app until it says so.
    [NSApp activateIgnoringOtherApps:YES];
    NSWindow* host = quit_host_window();
    if (host == nil) {
        // Genuinely no window to attach to, so the panel is all there is.
        settle_quit_confirmation([alert runModal]);
        return;
    }
    if ([host isMiniaturized]) [host deminiaturize:nil];
    [host makeKeyAndOrderFront:nil];
    [alert beginSheetModalForWindow:host
                  completionHandler:^(NSModalResponse response) {
                      settle_quit_confirmation(response);
                  }];
}

void menubar_set_command_enabled(int command, bool enabled) {
    if (command < 0 || command >= static_cast<int>(g_command_enabled.size())) return;
    g_command_enabled[static_cast<std::size_t>(command)].store(enabled ? 1 : 2);
}

bool menubar_command_enabled(int command) {
    if (command < 0 || command >= static_cast<int>(g_command_enabled.size())) return false;
    return g_command_enabled[static_cast<std::size_t>(command)].load() != 2;
}

// ---- The Faces face, moving (ui/face_menubar.h; the reference's FaceMenuBar) ----
// One NSTimer at most, and only while a frame or a play is due; none at rest,
// under Reduce Motion, while the screens sleep or the session is switched
// away, or under the Normal set. A generation number stops a stale timer from
// drawing over a newer state. A frame whose pixels at the screen's scale match
// the one showing is not handed to the status item.
static int g_faces_state = -1;
namespace {
namespace mb = hanabi::faces::menubar;
struct FaceMenuBar {
    bool active = false;
    mb::Mood mood = mb::Mood::Idle;
    bool screensAwake = true, sessionActive = true, appActive = true;
    NSTimer* timer = nil;
    unsigned generation = 0;
    std::vector<std::uint64_t> shownKey;
    std::string shownName;
    unsigned long swaps = 0, timersArmed = 0;
    NSMutableDictionary<NSString*, NSImage*>* images = nil;
};
FaceMenuBar g_faces;

bool native_log() {
    const char* v = getenv("HANABI_NATIVE_LOG");
    return v && v[0] && v[0] != '0';
}

NSImage* faces_image(const hanabi::faces::Cell* cells, std::size_t n, hanabi::faces::Box b, NSString* name) {
    if (g_faces.images == nil) g_faces.images = [[NSMutableDictionary alloc] init];
    if (NSImage* hit = g_faces.images[name]) return hit;
    const CGFloat side = mb::kSide;
    const CGFloat scale = (side * 0.8) / b.h;
    const NSSize size = NSMakeSize(mb::image_width(), side);
    std::vector<hanabi::faces::Cell> copy(cells, cells + n);
    NSImage* image = [NSImage imageWithSize:size
                                    flipped:YES
                             drawingHandler:^BOOL(NSRect) {
                                 [[NSColor blackColor] setFill];
                                 const CGFloat dy = side * 0.1;
                                 for (const auto& k : copy)
                                     NSRectFill(NSMakeRect((k.x - b.x) * scale, dy + (k.y - b.y) * scale,
                                                           k.w * scale, k.h * scale));
                                 return YES;
                             }];
    [image setTemplate:YES];
    g_faces.images[name] = image;
    return image;
}

void faces_show(const hanabi::faces::Cell* cells, std::size_t n, hanabi::faces::Box b, const std::string& name) {
    if (name == g_faces.shownName || g_status_item == nil) return;
    g_faces.shownName = name;
    const double scale = NSScreen.mainScreen != nil ? NSScreen.mainScreen.backingScaleFactor : 2.0;
    auto key = mb::pixel_key(cells, n, b, scale);
    if (key == g_faces.shownKey) return;  // the same pixels: no status-bar redraw
    g_faces.shownKey = std::move(key);
    ++g_faces.swaps;
    g_status_item.button.image = faces_image(cells, n, b, [NSString stringWithUTF8String:name.c_str()]);
    if (native_log()) NSLog(@"menubar: faces frame %s (swap %lu)", name.c_str(), g_faces.swaps);
}

void faces_show_rest() {
    const auto face = mb::plan_for(g_faces.mood).rest;
    const auto cells = hanabi::faces::cells(face);
    faces_show(cells.data, cells.size, hanabi::faces::box_of(face), "rest-" + std::to_string(static_cast<int>(face)));
}

void faces_play(std::size_t step);

void faces_schedule(double seconds, std::size_t step) {
    const unsigned gen = g_faces.generation;
    [g_faces.timer invalidate];
    ++g_faces.timersArmed;
    g_faces.timer = [NSTimer scheduledTimerWithTimeInterval:std::max(0.01, seconds)
                                                  repeats:NO
                                                    block:^(NSTimer*) {
                                                        g_faces.timer = nil;
                                                        if (!g_faces.active || g_faces.generation != gen) return;
                                                        faces_play(step);
                                                    }];
}

double faces_every(const mb::Plan& p) {
    return p.everyLo + (p.everyHi - p.everyLo) * (static_cast<double>(arc4random_uniform(1000)) / 1000.0);
}

void faces_play(std::size_t step) {
    const mb::Plan plan = mb::plan_for(g_faces.mood);
    const hanabi::faces::Anim a = hanabi::faces::anim(plan.animation);
    const mb::Step s = mb::step_at(a, step);
    if (s.done) {
        faces_show_rest();
        if (plan.repeats()) faces_schedule(faces_every(plan), 0);  // the next play
        return;
    }
    const auto cells = hanabi::faces::frame_cells(a, s.frame);
    faces_show(cells.data, cells.size, mb::frame_box(),
             "anim-" + std::to_string(static_cast<int>(plan.animation)) + "-" + std::to_string(s.frame));
    faces_schedule(s.seconds, s.last + 1);
}

void faces_restart() {
    [g_faces.timer invalidate];
    g_faces.timer = nil;
    ++g_faces.generation;
    g_faces.shownName.clear();
    g_faces.shownKey.clear();
    if (!g_faces.active) return;
    faces_show_rest();
    const bool reduce = [NSWorkspace sharedWorkspace].accessibilityDisplayShouldReduceMotion;
    if (!mb::moves(g_faces.mood, g_faces.screensAwake && g_faces.sessionActive, reduce, g_faces.appActive)) return;
    const mb::Plan plan = mb::plan_for(g_faces.mood);
    // HANABI_TEST_Faces_MENUBAR_SOON: the first play starts at once (a smoke run).
    const bool soon = getenv("HANABI_TEST_Faces_MENUBAR_SOON") != nullptr;
    faces_schedule(soon || !plan.repeats() ? 0.2 : faces_every(plan), 0);
}

void faces_observe_once() {
    static bool done = false;
    if (done) return;
    done = true;
    NSNotificationCenter* ws = [NSWorkspace sharedWorkspace].notificationCenter;
    NSNotificationCenter* nc = [NSNotificationCenter defaultCenter];
    const auto on = [](NSNotificationCenter* c, NSNotificationName name, void (^body)(void)) {
        [c addObserverForName:name object:nil queue:[NSOperationQueue mainQueue]
                   usingBlock:^(NSNotification*) { body(); }];
    };
    on(ws, NSWorkspaceScreensDidSleepNotification, ^{ g_faces.screensAwake = false; faces_restart(); });
    on(ws, NSWorkspaceScreensDidWakeNotification, ^{ g_faces.screensAwake = true; faces_restart(); });
    on(ws, NSWorkspaceSessionDidResignActiveNotification, ^{ g_faces.sessionActive = false; faces_restart(); });
    on(ws, NSWorkspaceSessionDidBecomeActiveNotification, ^{ g_faces.sessionActive = true; faces_restart(); });
    on(ws, NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification, ^{ faces_restart(); });
    on(nc, NSApplicationDidBecomeActiveNotification, ^{ g_faces.appActive = true; faces_restart(); });
    on(nc, NSApplicationDidResignActiveNotification, ^{ g_faces.appActive = false; faces_restart(); });
}
}  // namespace

void menubar_set_faces(bool on) {
    if ((on ? 1 : 0) == g_faces_state) return;
    @autoreleasepool {
        if (g_status_item == nil) return;
        g_faces_state = on ? 1 : 0;
        g_faces_state_forward = g_faces_state;
        g_faces.active = on;
        if (!on) {
            faces_restart();  // stops the timer
            g_status_item.button.image = nil;
            refresh_status_title();
            return;
        }
        faces_observe_once();
        g_faces.appActive = [NSApp isActive];
        g_status_item.button.imagePosition = NSImageLeft;
        refresh_status_title();
        faces_restart();
        if (native_log())
            NSLog(@"menubar: faces face %.1fx%.1f template=%d", g_status_item.button.image.size.width,
                  g_status_item.button.image.size.height, (int)g_status_item.button.image.isTemplate);
    }
}

void menubar_set_faces_mood(int needsYou, int working, bool offline) {
    const mb::Mood m = mb::mood_of(needsYou, working, offline);
    if (m == g_faces.mood) return;
    g_faces.mood = m;
    if (native_log()) NSLog(@"menubar: faces mood %d", static_cast<int>(m));
    if (g_faces.active) faces_restart();
}

void menubar_set_blocked(int n) {
    // Change-guard: skip all AppKit work when the count is unchanged. Called
    // every frame, so this is the common path.
    if (n == g_last_blocked) return;
    @autoreleasepool {
        if (g_status_item == nil) return;
        g_last_blocked = n;
        refresh_status_title();
        if (g_status_row != nil) g_status_row.title = status_for_blocked(n);
        // Chatty (fires on every blocked-count change) — silent unless
        // HANABI_NATIVE_LOG=1 (the owner: turn off the working-as-expected logging).
        if (const char* v = getenv("HANABI_NATIVE_LOG"); v && v[0] && v[0] != '0')
            NSLog(@"menubar: blocked=%d title=%@", n, g_status_item.button.title);
    }
}

bool menubar_take_show(void) {
    return g_want_show.exchange(false);
}

bool menubar_take_new_task(void) {
    return g_want_new_task.exchange(false);
}

void menubar_set_shortcut_recording(int command) {
    const int previous = g_recording_command.exchange(command);
    if (previous == command || g_main_menu == nil) return;
    if (command >= 0) {
        for (const auto& binding : g_standard_bindings)
            binding.item.keyEquivalent = @"";
        menubar_refresh_shortcuts();
        return;
    }
    for (const auto& binding : g_standard_bindings) {
        binding.item.keyEquivalent =
            [NSString stringWithUTF8String:binding.key.c_str()];
        binding.item.keyEquivalentModifierMask = binding.modifiers;
    }
    menubar_refresh_shortcuts();
}

bool menubar_command_pending(void) {
    return g_command.load() >= 0;
}

bool menubar_take_command(int* command) {
    const int value = g_command.exchange(-1);
    if (value < 0 || command == nullptr) return false;
    *command = value;
    return true;
}

void menubar_simulate_command(int command) {
    if (command < 0 ||
        command >= static_cast<int>(hanabi::shortcuts::Command::Count))
        return;
    g_command.store(command);
}

bool menubar_recorded_shortcut_pending(void) {
    return g_recorded_key.load() != 0;
}

void menubar_set_model_picker_open(bool open) {
    g_model_picker_open.store(open);
}

bool menubar_take_rule_chord(int* key, unsigned char* modifiers) {
    const int value = g_rule_key.exchange(0);
    if (value == 0 || key == nullptr || modifiers == nullptr) return false;
    *key = value;
    *modifiers = g_rule_modifiers.exchange(0);
    return true;
}

int menubar_take_quit_hint(void) { return g_quit_hint.exchange(0); }

bool menubar_take_recorded_shortcut(int* key, unsigned char* modifiers) {
    const int value = g_recorded_key.exchange(0);
    if (value == 0 || key == nullptr || modifiers == nullptr) return false;
    *key = value;
    *modifiers = g_recorded_modifiers.exchange(0);
    return true;
}

void menubar_diagnostics(char* out, int cap) {
    if (out == nullptr || cap <= 0) return;
    std::snprintf(out, static_cast<std::size_t>(cap),
                  "bundled=%s main_menu=%s command_items=%zu edit_bridge=%s recording=%d key_equivalents=%s",
                  bundled_app() ? "true" : "false",
                  g_main_menu != nil ? "installed" : "absent",
                  hanabi::shortcuts::kDefinitions.size(),
                  ([] {
                      for (NSWindow* w in [NSApp windows])
                          if (![w isKindOfClass:[NSPanel class]] && edit_bridge_in_chain(w))
                              return "installed";
                      return "absent";
                  })(),
                  g_recording_command.load(),
                  g_recording_command.load() >= 0 ? "suspended" : "active");
    out[cap - 1] = '\0';
}
