#import <AppKit/AppKit.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "../../src/a11y_bridge.h"
#include "../../src/shortcuts.h"

// AppKit asks for this accessor and the SDK doesn't declare it; see
// src/a11y_bridge.mm.
@interface NSObject (HanabiHeadingLevel)
- (NSInteger)accessibilityHeadingLevel;
@end

static int failures = 0;

#define CHECK(value)                                                       \
    do {                                                                   \
        if (!(value)) {                                                    \
            std::printf("FAIL: %s line %d\n", #value, __LINE__);           \
            ++failures;                                                    \
        }                                                                  \
    } while (0)

static void check_platform_flags_match_appkit() {
    CHECK(hanabi::shortcuts::PlatformShift ==
          (unsigned long long)NSEventModifierFlagShift);
    CHECK(hanabi::shortcuts::PlatformControl ==
          (unsigned long long)NSEventModifierFlagControl);
    CHECK(hanabi::shortcuts::PlatformOption ==
          (unsigned long long)NSEventModifierFlagOption);
    CHECK(hanabi::shortcuts::PlatformCommand ==
          (unsigned long long)NSEventModifierFlagCommand);
    CHECK(hanabi::shortcuts::PlatformNumericPad ==
          (unsigned long long)NSEventModifierFlagNumericPad);
    CHECK(hanabi::shortcuts::PlatformFunction ==
          (unsigned long long)NSEventModifierFlagFunction);
}

static NSEvent* arrow_event(unsigned short keyCode, unichar ch,
                            NSEventModifierFlags extra) {
    NSString* chars = [NSString stringWithCharacters:&ch length:1];
    return [NSEvent keyEventWithType:NSEventTypeKeyDown
                            location:NSZeroPoint
                       modifierFlags:(NSEventModifierFlagFunction |
                                      NSEventModifierFlagNumericPad | extra)
                           timestamp:[NSProcessInfo processInfo].systemUptime
                        windowNumber:0
                             context:nil
                          characters:chars
         charactersIgnoringModifiers:chars
                           isARepeat:NO
                             keyCode:keyCode];
}

static void check_real_arrow_flags_are_not_a_chord() {
    struct Arrow {
        const char* name;
        unsigned short code;
        unichar ch;
    };
    const Arrow arrows[] = {
        {"up", 126, NSUpArrowFunctionKey},
        {"down", 125, NSDownArrowFunctionKey},
        {"left", 123, NSLeftArrowFunctionKey},
        {"right", 124, NSRightArrowFunctionKey},
    };
    for (const Arrow& a : arrows) {
        NSEvent* e = arrow_event(a.code, a.ch, 0);
        const unsigned long long flags = (unsigned long long)[e modifierFlags];
        CHECK((flags & NSEventModifierFlagFunction) != 0);
        CHECK((flags & NSEventModifierFlagNumericPad) != 0);
        const std::uint8_t mods =
            hanabi::shortcuts::modifiers_from_platform_flags(flags);
        if (mods != 0)
            std::printf("FAIL: real %s arrow read as chord mask %u\n", a.name,
                        mods);
        CHECK(mods == 0);
    }

    NSEvent* shifted =
        arrow_event(126, NSUpArrowFunctionKey, NSEventModifierFlagShift);
    CHECK(hanabi::shortcuts::modifiers_from_platform_flags(
              (unsigned long long)[shifted modifierFlags]) ==
          hanabi::shortcuts::ShiftModifier);

    NSEvent* cmdOpt = arrow_event(
        125, NSDownArrowFunctionKey,
        NSEventModifierFlagCommand | NSEventModifierFlagOption);
    CHECK(hanabi::shortcuts::modifiers_from_platform_flags(
              (unsigned long long)[cmdOpt modifierFlags]) ==
          (hanabi::shortcuts::CommandModifier |
           hanabi::shortcuts::OptionModifier));
}

static NSWindow* make_window() {
    NSWindow* w = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, 1100, 760)
                  styleMask:NSWindowStyleMaskTitled
                    backing:NSBackingStoreBuffered
                      defer:NO];
    [w setContentView:[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 1100, 760)]];
    [w makeKeyAndOrderFront:nil];
    return w;
}

static std::string describe(const char* name) {
    char buf[512] = {};
    native_a11y_describe(name, buf, sizeof(buf));
    return std::string(buf);
}

static std::string parent_of(const char* name) {
    char buf[512] = {};
    native_a11y_parent_of(name, buf, sizeof(buf));
    return std::string(buf);
}

static std::string role_of(const char* name) {
    char buf[512] = {};
    native_a11y_role_of(name, buf, sizeof(buf));
    return std::string(buf);
}

static void check_bridge_publishes_semantics() {
    NSWindow* window = make_window();
    (void)window;

    NativeA11yNode nodes[4] = {};
    nodes[0].name = "CONVERSATION";
    nodes[0].role = "menu";
    nodes[0].parent = "";
    nodes[0].x = 120; nodes[0].y = 400; nodes[0].width = 184;
    nodes[0].height = 288;
    nodes[0].enabled = 1;

    nodes[1].name = "Open\u2026";
    nodes[1].role = "menuitem";
    nodes[1].parent = "CONVERSATION";
    nodes[1].x = 124; nodes[1].y = 432; nodes[1].width = 176;
    nodes[1].height = 36;
    nodes[1].enabled = 1;
    nodes[1].selected = 1;
    nodes[1].has_submenu = 1;
    nodes[1].expanded = 1;
    nodes[1].focused = 1;

    nodes[2].name = "Rename\u2026";
    nodes[2].role = "menuitem";
    nodes[2].parent = "CONVERSATION";
    nodes[2].x = 124; nodes[2].y = 468; nodes[2].width = 176;
    nodes[2].height = 36;
    nodes[2].enabled = 0;

    nodes[3].name = "Attach a file";
    nodes[3].role = "tooltip";
    nodes[3].parent = "composer_attach";
    nodes[3].x = 889; nodes[3].y = 696; nodes[3].width = 98;
    nodes[3].height = 24;
    nodes[3].enabled = 1;

    native_a11y_publish(nodes, 4);
    CHECK(native_a11y_published_count() == 4);

    CHECK(describe("CONVERSATION") == "CONVERSATION, menu");
    CHECK(parent_of("Open\u2026") == "CONVERSATION");
    CHECK(parent_of("Rename\u2026") == "CONVERSATION");
    CHECK(parent_of("CONVERSATION").empty());
    CHECK(native_a11y_child_count("CONVERSATION") == 2);
    CHECK(native_a11y_child_count("Rename\u2026") == 0);
    CHECK(role_of("CONVERSATION") == "AXMenu");
    CHECK(role_of("Open\u2026") == "AXMenuItem");
    CHECK(role_of("Attach a file") == "AXStaticText");
    CHECK(describe("Open\u2026") ==
          "Open\u2026, menuitem, selected, submenu expanded");
    CHECK(describe("Rename\u2026") == "Rename\u2026, menuitem, dimmed");
    CHECK(describe("Attach a file") == "Attach a file, tooltip");
    CHECK(describe("no such control").empty());

    NSView* view = nil;
    for (NSWindow* w in [NSApp windows])
        if ([w isVisible]) { view = [w contentView]; break; }
    CHECK(view != nil);
    if (view == nil) return;
    int menuItems = 0;
    bool sawRole = false;
    bool sawDisabled = false;
    bool sawSelected = false;
    bool sawFocused = false;
    bool sawParent = false;
    NSMutableArray* flat = [NSMutableArray array];
    NSMutableArray* queue =
        [NSMutableArray arrayWithArray:[view accessibilityChildren]];
    while ([queue count] > 0) {
        id node = [queue objectAtIndex:0];
        [queue removeObjectAtIndex:0];
        [flat addObject:node];
        NSArray* kids = [node accessibilityChildren];
        if (kids != nil) [queue addObjectsFromArray:kids];
    }
    CHECK([[view accessibilityChildren] count] == 2);

    for (id child in flat) {
        NSString* role = [child accessibilityRole];
        if ([role isEqualToString:NSAccessibilityMenuItemRole]) ++menuItems;
        if ([role isEqualToString:NSAccessibilityMenuRole]) sawRole = true;
        if ([[child accessibilityLabel] isEqualToString:@"Rename\u2026"]) {
            sawDisabled = ![child isAccessibilityEnabled];
            id realParent = [child accessibilityParent];
            sawParent =
                [realParent isKindOfClass:[NSAccessibilityElement class]] &&
                [[realParent accessibilityLabel]
                    isEqualToString:@"CONVERSATION"];
        }
        if ([[child accessibilityLabel] isEqualToString:@"Open\u2026"]) {
            sawSelected = [child isAccessibilitySelected];
            sawFocused = [child isAccessibilityFocused];
            CHECK([child isAccessibilityExpanded]);
        }
    }
    CHECK(menuItems == 2);
    CHECK(sawRole);
    CHECK(sawDisabled);
    CHECK(sawSelected);
    CHECK(sawFocused);
    CHECK(sawParent);

    // The frame is flipped into the view's own space, so a node at the top of
    // the UI is at the top for a screen reader too.
    for (id child in flat) {
        if (![[child accessibilityLabel] isEqualToString:@"CONVERSATION"])
            continue;
        const NSRect f = [child accessibilityFrameInParentSpace];
        CHECK(f.origin.x == 120);
        CHECK(f.origin.y == 760 - 400 - 288);
        CHECK(f.size.width == 184);
        CHECK(f.size.height == 288);
    }

    native_a11y_publish(nullptr, 0);
    CHECK(native_a11y_published_count() == 0);
    CHECK(describe("CONVERSATION").empty());
}

static void check_press_action_dispatch() {
    NativeA11yNode nodes[3] = {};
    nodes[0].name = "Archive";
    nodes[0].role = "menuitem";
    nodes[0].parent = "";
    nodes[0].entity = 4242;
    nodes[0].width = 176; nodes[0].height = 36;
    nodes[0].enabled = 1;

    nodes[1].name = "Rename\u2026";
    nodes[1].role = "menuitem";
    nodes[1].parent = "";
    nodes[1].entity = 777;
    nodes[1].width = 176; nodes[1].height = 36;
    nodes[1].enabled = 0;

    nodes[2].name = "CONVERSATION";
    nodes[2].role = "menu";
    nodes[2].parent = "";
    nodes[2].entity = 99;
    nodes[2].width = 184; nodes[2].height = 288;
    nodes[2].enabled = 1;

    native_a11y_publish(nodes, 3);
    CHECK(native_a11y_take_pressed() == 0);

    CHECK(native_a11y_perform_press("Archive") == 1);
    CHECK(native_a11y_take_pressed() == 4242);
    CHECK(native_a11y_take_pressed() == 0);

    CHECK(native_a11y_perform_press("Rename\u2026") == 0);
    CHECK(native_a11y_take_pressed() == 0);

    CHECK(native_a11y_perform_press("CONVERSATION") == 0);
    CHECK(native_a11y_take_pressed() == 0);

    CHECK(native_a11y_perform_press("no such control") == 0);
    CHECK(native_a11y_take_pressed() == 0);

    for (id child in [[[NSApp windows] firstObject] contentView]
             .accessibilityChildren) {
        if (![[child accessibilityLabel] isEqualToString:@"Archive"]) continue;
        // The protocol method is the one AppKit calls for a VoiceOver press;
        // it answers YES and queues the entity.
        CHECK([child respondsToSelector:@selector(accessibilityPerformPress)]);
        CHECK([child accessibilityPerformPress]);
        CHECK(native_a11y_take_pressed() == 4242);
        CHECK([child accessibilityPerformPress]);
        CHECK(native_a11y_take_pressed() == 4242);
    }
    for (id child in [[[NSApp windows] firstObject] contentView]
             .accessibilityChildren) {
        if (![[child accessibilityLabel] isEqualToString:@"Rename\u2026"])
            continue;
        CHECK(![child accessibilityPerformPress]);
        CHECK(native_a11y_take_pressed() == 0);
    }
}

static void check_a_moving_frame_keeps_its_element() {
    NativeA11yNode nodes[2] = {};
    nodes[0].name = "Archive";
    nodes[0].role = "button";
    nodes[0].parent = "";
    nodes[0].entity = 5150;
    nodes[0].x = 10; nodes[0].y = 20; nodes[0].width = 80;
    nodes[0].height = 24; nodes[0].enabled = 1;
    nodes[1] = nodes[0];
    nodes[1].name = "Rename";
    nodes[1].entity = 5151;
    nodes[1].y = 50;
    native_a11y_publish(nodes, 2);
    NSView* view = [[[NSApp windows] firstObject] contentView];
    id before = nil;
    for (id child in [view accessibilityChildren])
        if ([[child accessibilityLabel] isEqualToString:@"Archive"])
            before = child;
    CHECK(before != nil);
    // A scroll: the same controls, new places, one renamed and dimmed.
    nodes[0].y = 120;
    nodes[0].name = "Archive thread";
    nodes[0].enabled = 0;
    nodes[1].y = 150;
    native_a11y_publish(nodes, 2);
    id after = nil;
    for (id child in [view accessibilityChildren])
        if ([[child accessibilityLabel] isEqualToString:@"Archive thread"])
            after = child;
    CHECK(after == before);
    CHECK(after != nil && ![after isAccessibilityEnabled]);
    if (after != nil) {
        const NSRect f = [after accessibilityFrameInParentSpace];
        CHECK(f.origin.y == [view bounds].size.height - 120 - 24);
    }
    // Leaving the screen drops the element rather than lending it to a
    // recycled entity id later.
    native_a11y_publish(nodes + 1, 1);
    CHECK(native_a11y_published_count() == 1);
    CHECK(describe("Archive thread").empty());
}

// An announcement is speech and then it's gone, so the same words land
// in a Thread activity element a reader can go back to. The title is a
// loan: putting the descriptive one away hands back the window's own.
static void check_announcements_and_the_window_title() {
    NSWindow* window = [[NSApp windows] firstObject];
    [window setTitle:@"Hanabi  \u00b7  build test"];
    NSView* view = [window contentView];
    native_a11y_publish(nullptr, 0);

    native_a11y_announce("A run is working in Ledger check.");
    native_a11y_announce("New reply in Ledger check. The total matches.");
    char said[4096] = {};
    native_a11y_announcements(said, sizeof(said));
    CHECK(std::string(said) ==
          "A run is working in Ledger check.\n"
          "New reply in Ledger check. The total matches.");

    id activity = nil;
    for (id child in [view accessibilityChildren])
        if ([[child accessibilityLabel] isEqualToString:@"Thread activity"])
            activity = child;
    CHECK(activity != nil);
    if (activity != nil) {
        CHECK([[activity accessibilityRole] isEqualToString:NSAccessibilityGroupRole]);
        CHECK([[activity accessibilityChildren] count] == 2);
        id last = [[activity accessibilityChildren] lastObject];
        CHECK([[last accessibilityRole]
            isEqualToString:NSAccessibilityStaticTextRole]);
        CHECK([[last accessibilityValue]
            isEqualToString:@"New reply in Ledger check. The total matches."]);
        CHECK([activity accessibilityFrameInParentSpace].size.width > 0);
    }
    // A publish that moves the controls doesn't drop the activity.
    NativeA11yNode node = {};
    node.name = "Archive";
    node.role = "button";
    node.parent = "";
    node.entity = 6060;
    node.width = 80; node.height = 24; node.enabled = 1;
    native_a11y_publish(&node, 1);
    bool kept = false;
    for (id child in [view accessibilityChildren])
        if ([[child accessibilityLabel] isEqualToString:@"Thread activity"])
            kept = true;
    CHECK(kept);
    CHECK(native_a11y_published_count() == 1);  // controls, not the activity

    // The history is bounded, and the newest words are the ones kept.
    for (int i = 0; i < 20; ++i) {
        const std::string text = "Announcement " + std::to_string(i) + ".";
        native_a11y_announce(text.c_str());
    }
    native_a11y_announcements(said, sizeof(said));
    CHECK(std::string(said).find("Announcement 19.") != std::string::npos);
    CHECK(std::string(said).find("Announcement 0.") == std::string::npos);
    CHECK(std::string(said).find("Ledger check") == std::string::npos);

    native_a11y_set_window_title("Working \u2014 Ledger check \u2014 Hanabi");
    char title[512] = {};
    native_a11y_window_title(title, sizeof(title));
    CHECK(std::string(title) == "Working \u2014 Ledger check \u2014 Hanabi");
    CHECK([[window title]
        isEqualToString:@"Working \u2014 Ledger check \u2014 Hanabi"]);
    native_a11y_set_window_title(nullptr);
    native_a11y_window_title(title, sizeof(title));
    CHECK(std::string(title) == "Hanabi  \u00b7  build test");
}

// A document beside the controls: headings with levels, text with
// ranges a reader can move through, a link that presses, and a rotor
// that answers with the next heading rather than a guess.
static void check_a_document_reads_in_order() {
    NSWindow* window = [[NSApp windows] firstObject];
    NSView* view = [window contentView];
    const auto node = [](const char* key, const char* role, int parent,
                         float y, float h, const char* label = "",
                         const char* text = "", int level = 0,
                         const char* url = "") {
        NativeA11yDocumentNode n{};
        n.key = key; n.role = role; n.parent = parent;
        n.x = 0; n.y = y; n.width = 600; n.height = h;
        n.label = label; n.text = text; n.heading_level = level; n.url = url;
        return n;
    };
    NativeA11yDocumentNode nodes[] = {
        node("p0:scroll", "scrollarea", -1, 40, 500, "Transcript"),
        node("p0:document", "document", 0, -100, 900, "Ledger check"),
        node("p0:a", "heading", 1, 100, 22, "Assistant", "", 2),
        node("p0:h", "heading", 1, 122, 26, "The total", "", 4),
        node("p0:t", "text", 1, 148, 40, "",
             "The settlement matches.\nNothing else needs you."),
        node("p0:l", "link", 1, 148, 20, "the full report", "", 0,
             "https://example.com/ledger"),
        node("p0:again", "text", 1, 188, 20, "", "The settlement matches."),
    };
    native_a11y_publish_documents(nodes, 7);

    id scroll = nil;
    for (id child in [view accessibilityChildren])
        if ([[child accessibilityLabel] isEqualToString:@"Transcript"])
            scroll = child;
    CHECK(scroll != nil);
    if (scroll == nil) return;
    CHECK([[scroll accessibilityRole]
        isEqualToString:NSAccessibilityScrollAreaRole]);
    id document = [[scroll accessibilityChildren] firstObject];
    CHECK([[document accessibilityRole]
        isEqualToString:NSAccessibilityWebAreaRole]);
    NSArray* kids = [document accessibilityChildren];
    CHECK(kids.count == 5);
    CHECK([[kids[0] accessibilityRole]
        isEqualToString:NSAccessibilityHeadingRole]);
    CHECK([kids[0] accessibilityHeadingLevel] == 2);
    CHECK([kids[1] accessibilityHeadingLevel] == 4);
    // Duplicate words are two elements, because prose repeats itself.
    CHECK(kids[2] != kids[4]);

    id text = kids[2];
    CHECK([[text accessibilityRole]
        isEqualToString:NSAccessibilityStaticTextRole]);
    CHECK([text accessibilityNumberOfCharacters] ==
          (NSInteger)[[text accessibilityValue] length]);
    CHECK(NSEqualRanges([text accessibilityVisibleCharacterRange],
                        NSMakeRange(0, [[text accessibilityValue] length])));
    CHECK([[text accessibilityStringForRange:NSMakeRange(0, 3)]
        isEqualToString:@"The"]);
    CHECK([text accessibilityLineForIndex:30] == 1);
    CHECK([[text accessibilityStringForRange:[text accessibilityRangeForLine:1]]
        isEqualToString:@"Nothing else needs you."]);
    CHECK([text accessibilityRangeForLine:9].location == NSNotFound);

    // The rotor walks the headings and stops at the end.
    NSArray* rotors = [document accessibilityCustomRotors];
    CHECK(rotors.count == 1);
    if (rotors.count == 1) {
        id delegate = [rotors[0] itemSearchDelegate];
        NSAccessibilityCustomRotorSearchParameters* params =
            [[[NSAccessibilityCustomRotorSearchParameters alloc] init] autorelease];
        params.searchDirection = NSAccessibilityCustomRotorSearchDirectionNext;
        auto* first = [delegate rotor:rotors[0] resultForSearchParameters:params];
        CHECK(first.targetElement == kids[0]);
        params.currentItem = first;
        auto* second = [delegate rotor:rotors[0] resultForSearchParameters:params];
        CHECK(second.targetElement == kids[1]);
        params.currentItem = second;
        CHECK([delegate rotor:rotors[0] resultForSearchParameters:params] == nil);
    }

    // A link presses into the app's hands, once.
    CHECK([[kids[3] accessibilityRole] isEqualToString:NSAccessibilityLinkRole]);
    CHECK([kids[3] accessibilityPerformPress]);
    char link[512] = {};
    native_a11y_take_link(link, sizeof(link));
    CHECK(std::string(link) == "https://example.com/ledger");
    native_a11y_take_link(link, sizeof(link));
    CHECK(link[0] == '\0');

    // A scroll moves the document and keeps every element under it,
    // and a controls publish doesn't drop the document.
    nodes[1].y = -260;
    nodes[4].text = "The settlement matches every row.\nNothing else needs you.";
    native_a11y_publish_documents(nodes, 7);
    NativeA11yNode control = {};
    control.name = "Archive"; control.role = "button"; control.parent = "";
    control.entity = 7070; control.width = 80; control.height = 24;
    control.enabled = 1;
    native_a11y_publish(&control, 1);
    id again = nil;
    for (id child in [view accessibilityChildren])
        if ([[child accessibilityLabel] isEqualToString:@"Transcript"])
            again = child;
    CHECK(again == scroll);
    if (again != nil) {
        id moved = [[again accessibilityChildren] firstObject];
        CHECK(moved == document);
        CHECK([[moved accessibilityChildren] objectAtIndex:2] == text);
        CHECK([[[[moved accessibilityChildren] objectAtIndex:2] accessibilityValue]
            hasPrefix:@"The settlement matches every row."]);
        // Parent space: the document sits 260 above the scroller's top.
        const NSRect f = [moved accessibilityFrameInParentSpace];
        CHECK(f.origin.y == 500 - (-260) - 900);
    }
    char record[4096] = {};
    native_a11y_documents(record, sizeof(record));
    CHECK(std::string(record).find("heading 4 The total") != std::string::npos);

    native_a11y_publish_documents(nullptr, 0);
    bool gone = true;
    for (id child in [view accessibilityChildren])
        if ([[child accessibilityLabel] isEqualToString:@"Transcript"])
            gone = false;
    CHECK(gone);
}

int main() {
    @autoreleasepool {
        [NSApplication sharedApplication];
        check_platform_flags_match_appkit();
        check_real_arrow_flags_are_not_a_chord();
        check_bridge_publishes_semantics();
        check_press_action_dispatch();
        check_a_moving_frame_keeps_its_element();
        check_announcements_and_the_window_title();
        check_a_document_reads_in_order();
    }
    if (failures != 0) {
        std::printf("a11y bridge: %d FAILURES\n", failures);
        return 1;
    }
    std::printf("a11y bridge: ok\n");
    return 0;
}
