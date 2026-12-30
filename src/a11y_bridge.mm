#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <optional>

#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "a11y_bridge.h"

static std::atomic<unsigned long long> g_pressed{0};

static void hanabi_a11y_queue_press(unsigned long long entity) {
    g_pressed.store(entity, std::memory_order_release);
}

@interface HanabiA11yElement : NSAccessibilityElement
@property(nonatomic, copy) NSString* hanabiName;
@property(nonatomic, copy) NSString* hanabiRole;
@property(nonatomic, assign) BOOL hanabiEnabled;
@property(nonatomic, assign) BOOL hanabiSelected;
@property(nonatomic, assign) BOOL hanabiHasSubmenu;
@property(nonatomic, assign) BOOL hanabiExpanded;
@property(nonatomic, assign) BOOL hanabiPressable;
@property(nonatomic, assign) unsigned long long hanabiEntity;
@end
@interface HanabiA11yPressableElement : HanabiA11yElement
@end

@implementation HanabiA11yElement

- (void)dealloc {
    [_hanabiName release];
    [_hanabiRole release];
    [super dealloc];
}

- (BOOL)isAccessibilityEnabled {
    return self.hanabiEnabled;
}

- (BOOL)isAccessibilitySelected {
    return self.hanabiSelected;
}

- (BOOL)isAccessibilityExpanded {
    return self.hanabiExpanded;
}

- (BOOL)isAccessibilityElement {
    return YES;
}

- (NSString*)accessibilityValueDescription {
    NSMutableString* out = [NSMutableString stringWithString:self.hanabiName];
    if (self.hanabiRole.length > 0)
        [out appendFormat:@", %@", self.hanabiRole];
    if (!self.hanabiEnabled) [out appendString:@", dimmed"];
    if (self.hanabiSelected) [out appendString:@", selected"];
    if (self.hanabiHasSubmenu)
        [out appendString:self.hanabiExpanded ? @", submenu expanded"
                                              : @", submenu"];
    return out;
}

@end

@implementation HanabiA11yPressableElement

// Press is exposed through the NSAccessibility protocol method alone. The
// informal trio (accessibilityActionNames / -ActionDescription: /
// -PerformAction:) has been deprecated since 10.10 and AppKit routes a
// VoiceOver press to accessibilityPerformPress when an element implements
// it, so keeping both was one behaviour spelled twice. It lives on a
// subclass because AppKit reads the method itself as the action on
// offer: with it on the base class, a heading and a date both claimed
// they could be pressed and then refused.
- (BOOL)accessibilityPerformPress {
    if (!self.hanabiPressable || !self.hanabiEnabled) return NO;
    if (self.hanabiEntity == 0) return NO;
    hanabi_a11y_queue_press(self.hanabiEntity);
    return YES;
}

@end

// A document element: text a reader can move through by character,
// line and paragraph, a heading that knows its level, or a link that
// can be pressed. AppKit's navigable-static-text questions are
// answered from the same string the value carries, so a range can
// never describe different words from the ones on offer.
@interface HanabiA11yDocumentElement
    : NSAccessibilityElement <NSAccessibilityCustomRotorItemSearchDelegate>
@property(nonatomic, copy) NSString* hanabiText;
@property(nonatomic, copy) NSString* hanabiURL;
@property(nonatomic, assign) NSInteger hanabiHeadingLevel;
// Headings under this document, in reading order, for its rotor.
@property(nonatomic, retain) NSArray* hanabiHeadings;
@end
// Only text answers the character questions and only a link can be
// pressed. AppKit reads the methods an element implements as the
// attributes and actions it offers, so one class for everything
// would put a press action on every paragraph.
@interface HanabiA11yDocumentTextElement : HanabiA11yDocumentElement
@end
@interface HanabiA11yDocumentLinkElement : HanabiA11yDocumentElement
@end
@interface HanabiA11yDocumentHeadingElement : HanabiA11yDocumentElement
@end

static std::string& queued_link() {
    static std::string link;
    return link;
}

@implementation HanabiA11yDocumentElement

- (void)dealloc {
    [_hanabiText release];
    [_hanabiURL release];
    [_hanabiHeadings release];
    [super dealloc];
}

- (BOOL)isAccessibilityElement {
    return YES;
}

- (id)accessibilityValue {
    return self.hanabiText;
}


// The headings rotor. VoiceOver asks for the next or previous heading
// from where it stands, with an optional filter, and the answer is an
// element in this document rather than a guess at where one might be.
- (NSAccessibilityCustomRotorItemResult*)
    rotor:(NSAccessibilityCustomRotor*)rotor
    resultForSearchParameters:
        (NSAccessibilityCustomRotorSearchParameters*)parameters {
    (void)rotor;
    NSArray* headings = self.hanabiHeadings;
    if (headings.count == 0) return nil;
    const BOOL forward = parameters.searchDirection ==
                         NSAccessibilityCustomRotorSearchDirectionNext;
    id current = parameters.currentItem.targetElement;
    NSInteger at = current == nil
                       ? (forward ? -1 : static_cast<NSInteger>(headings.count))
                       : static_cast<NSInteger>([headings indexOfObject:current]);
    if (at == NSNotFound)
        at = forward ? -1 : static_cast<NSInteger>(headings.count);
    NSString* filter = parameters.filterString;
    for (NSInteger i = at + (forward ? 1 : -1);
         i >= 0 && i < static_cast<NSInteger>(headings.count);
         i += forward ? 1 : -1) {
        NSAccessibilityElement* heading = headings[static_cast<NSUInteger>(i)];
        if (filter.length > 0 &&
            [heading.accessibilityLabel
                rangeOfString:filter
                      options:NSCaseInsensitiveSearch]
                    .location == NSNotFound)
            continue;
        return [[[NSAccessibilityCustomRotorItemResult alloc]
            initWithTargetElement:(id)heading] autorelease];
    }
    return nil;
}


@end

@implementation HanabiA11yDocumentHeadingElement

// The SDK names NSAccessibilityHeadingLevelAttribute and declares no
// property for it, and the accessor its name suggests isn't one
// AppKit asks for -- probed in a real window both ways. What it does
// ask is the old informal attribute pair, which it merges with the
// protocol's own attributes rather than replacing them, so a heading
// answers that one question there and everything else normally.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
- (NSArray*)accessibilityAttributeNames {
    return @[ NSAccessibilityHeadingLevelAttribute ];
}

- (id)accessibilityAttributeValue:(NSAccessibilityAttributeName)attribute {
    if ([attribute isEqualToString:NSAccessibilityHeadingLevelAttribute])
        return @(self.hanabiHeadingLevel);
    return nil;
}
#pragma clang diagnostic pop

- (NSInteger)accessibilityHeadingLevel {
    return self.hanabiHeadingLevel;
}

@end

@implementation HanabiA11yDocumentTextElement

// Hard lines, because those are the lines the document knows: a code
// block's lines are real, and a paragraph the window wrapped at this
// width would wrap somewhere else at another.
- (NSArray<NSValue*>*)hanabiLines {
    NSMutableArray* lines = [NSMutableArray array];
    NSString* text = self.hanabiText;
    if (text.length == 0) return lines;
    NSUInteger at = 0;
    while (at <= text.length) {
        const NSRange nl =
            [text rangeOfString:@"\n"
                        options:0
                          range:NSMakeRange(at, text.length - at)];
        const NSUInteger end =
            nl.location == NSNotFound ? text.length : nl.location;
        [lines addObject:[NSValue valueWithRange:NSMakeRange(at, end - at)]];
        if (nl.location == NSNotFound) break;
        at = nl.location + 1;
    }
    return lines;
}

- (NSInteger)accessibilityNumberOfCharacters {
    return static_cast<NSInteger>(self.hanabiText.length);
}

- (NSRange)accessibilityVisibleCharacterRange {
    return NSMakeRange(0, self.hanabiText.length);
}

- (NSString*)accessibilityStringForRange:(NSRange)range {
    if (self.hanabiText == nil || NSMaxRange(range) > self.hanabiText.length)
        return nil;
    return [self.hanabiText substringWithRange:range];
}

- (NSAttributedString*)accessibilityAttributedStringForRange:(NSRange)range {
    NSString* text = [self accessibilityStringForRange:range];
    return text == nil
               ? nil
               : [[[NSAttributedString alloc] initWithString:text] autorelease];
}

- (NSInteger)accessibilityLineForIndex:(NSInteger)index {
    NSArray<NSValue*>* lines = [self hanabiLines];
    for (NSUInteger i = 0; i < lines.count; ++i) {
        const NSRange line = lines[i].rangeValue;
        if (index <= static_cast<NSInteger>(NSMaxRange(line)))
            return static_cast<NSInteger>(i);
    }
    return lines.count == 0 ? 0 : static_cast<NSInteger>(lines.count) - 1;
}

- (NSRange)accessibilityRangeForLine:(NSInteger)line {
    NSArray<NSValue*>* lines = [self hanabiLines];
    if (line < 0 || line >= static_cast<NSInteger>(lines.count))
        return NSMakeRange(NSNotFound, 0);
    return lines[static_cast<NSUInteger>(line)].rangeValue;
}

- (NSRange)accessibilityRangeForIndex:(NSInteger)index {
    if (self.hanabiText.length == 0) return NSMakeRange(NSNotFound, 0);
    const NSUInteger at =
        std::min(static_cast<NSUInteger>(std::max<NSInteger>(0, index)),
                 self.hanabiText.length - 1);
    return [self.hanabiText rangeOfComposedCharacterSequenceAtIndex:at];
}

- (NSRange)accessibilityStyleRangeForIndex:(NSInteger)index {
    (void)index;
    return NSMakeRange(0, self.hanabiText.length);
}

- (NSRect)accessibilityFrameForRange:(NSRange)range {
    NSRect frame = [self accessibilityFrame];
    NSArray<NSValue*>* lines = [self hanabiLines];
    if (lines.count <= 1 || range.location == NSNotFound) return frame;
    // Screen coordinates run bottom-up, so the first line is the top
    // slice of the element's frame.
    const NSInteger line =
        [self accessibilityLineForIndex:static_cast<NSInteger>(range.location)];
    const CGFloat h = frame.size.height / static_cast<CGFloat>(lines.count);
    frame.origin.y += frame.size.height - h * static_cast<CGFloat>(line + 1);
    frame.size.height = h;
    return frame;
}

@end

@implementation HanabiA11yDocumentLinkElement

- (BOOL)accessibilityPerformPress {
    if (self.hanabiURL.length == 0) return NO;
    queued_link() = [self.hanabiURL UTF8String];
    return YES;
}

@end


namespace {

NSMutableArray<HanabiA11yElement*>* g_all = nil;
NSMutableArray* g_roots = nil;

NSAccessibilityRole role_for(const char* role) {
    if (role == nullptr) return NSAccessibilityUnknownRole;
    const std::string_view r(role);
    if (r == "button") return NSAccessibilityButtonRole;
    if (r == "menuitem") return NSAccessibilityMenuItemRole;
    if (r == "menu") return NSAccessibilityMenuRole;
    if (r == "tooltip") return NSAccessibilityStaticTextRole;
    if (r == "tab") return NSAccessibilityRadioButtonRole;
    if (r == "row") return NSAccessibilityRowRole;
    if (r == "field") return NSAccessibilityTextFieldRole;
    if (r == "checkbox") return NSAccessibilityCheckBoxRole;
    if (r == "heading") return NSAccessibilityHeadingRole;
    if (r == "list") return NSAccessibilityListRole;
    if (r == "text") return NSAccessibilityStaticTextRole;
    return NSAccessibilityUnknownRole;
}

NSString* action_for(const char* role) {
    if (role == nullptr) return nil;
    const std::string_view r(role);
    if (r == "button" || r == "menuitem" || r == "tab" || r == "row" ||
        r == "checkbox")
        return NSAccessibilityPressAction;
    return nil;
}

NSWindow* shell_window() {
    if (NSApp == nil) return nil;
    NSWindow* window = [NSApp mainWindow];
    if (window == nil) window = [NSApp keyWindow];
    if (window == nil)
        for (NSWindow* w in [NSApp windows])
            if ([w isVisible]) {
                window = w;
                break;
            }
    return window;
}

NSView* content_view() {
    NSWindow* window = shell_window();
    if (window == nil) return nil;
    NSView* view = [window contentView];
    if (view == nil) return nil;
    if (![view respondsToSelector:@selector(setAccessibilityChildren:)] ||
        ![view respondsToSelector:@selector(accessibilityChildren)])
        return nil;
    return view;
}

// The Thread activity element, and the announcements it holds. An
// announcement notification is speech and nothing else -- once VoiceOver
// has said it, it's gone -- so the same words also land here, where a
// reader who was mid-sentence when a run finished can go and hear them
// again. Twelve is a busy afternoon's last few minutes; the transcript
// is where the whole story lives.
std::vector<std::string>& announcement_history() {
    static std::vector<std::string> history;
    return history;
}
inline constexpr std::size_t kAnnouncementsKept = 12;
NSAccessibilityElement* g_activity = nil;

NSAccessibilityElement* activity_element() {
    if (g_activity == nil) {
        g_activity = [[NSAccessibilityElement alloc] init];
        [g_activity setAccessibilityRole:NSAccessibilityGroupRole];
        [g_activity setAccessibilityLabel:@"Thread activity"];
        // Bottom-left, small, and real: VoiceOver skips a zero-size
        // element, and a large invented frame would put stale news in
        // front of the controls a reader is actually aiming at.
        [g_activity setAccessibilityFrameInParentSpace:NSMakeRect(0, 0, 2, 2)];
    }
    return g_activity;
}

void refresh_activity() {
    NSAccessibilityElement* activity = activity_element();
    NSMutableArray* rows = [NSMutableArray array];
    for (const std::string& text : announcement_history()) {
        NSAccessibilityElement* row = [[[NSAccessibilityElement alloc] init] autorelease];
        [row setAccessibilityRole:NSAccessibilityStaticTextRole];
        [row setAccessibilityValue:[NSString stringWithUTF8String:text.c_str()]];
        [row setAccessibilityParent:activity];
        [row setAccessibilityFrameInParentSpace:NSMakeRect(0, 0, 2, 2)];
        [rows addObject:row];
    }
    [activity setAccessibilityChildren:rows];
    if (announcement_history().empty())
        [activity setAccessibilityValue:nil];
    else
        [activity setAccessibilityValue:
                      [NSString stringWithUTF8String:announcement_history().back().c_str()]];
}

// The title the app wants, the one the window came with, and where the
// wanted one was last applied. A descriptive title is a loan: switching
// it off has to hand back the build's own title exactly, not a guess at it.
std::optional<std::string>& wanted_title() {
    static std::optional<std::string> title;
    return title;
}
std::optional<std::string>& own_title() {
    static std::optional<std::string> title;
    return title;
}
bool& title_borrowed() {
    static bool borrowed = false;
    return borrowed;
}
void apply_window_title() {
    NSWindow* window = shell_window();
    if (window == nil) return;
    // Nothing to do until a descriptive title is asked for, and nothing
    // again once it's been handed back. Capturing the window's own title
    // any earlier would let a publish reset a title the app set itself.
    if (!wanted_title() && !title_borrowed()) return;
    if (!own_title()) {
        const char* utf = [[window title] UTF8String];
        own_title() = utf != nullptr ? utf : "";
    }
    const std::string& want = wanted_title() ? *wanted_title() : *own_title();
    title_borrowed() = wanted_title().has_value();
    if (![[window title] isEqualToString:[NSString stringWithUTF8String:want.c_str()]])
        [window setTitle:[NSString stringWithUTF8String:want.c_str()]];
}

// The documents, retained by key the way the controls are retained by
// entity. A streamed token rewrites a paragraph and a scroll changes
// which rows are in the window; neither should replace the elements a
// reader is standing on, because VoiceOver tracks elements, not words.
struct RetainedDocument {
    HanabiA11yDocumentElement* element = nil;  // owned
    std::string role, label, text, url;
    int heading_level = -1;
    NSRect frame = NSMakeRect(-1, -1, -1, -1);
    unsigned long long seen = 0;
};
std::unordered_map<std::string, RetainedDocument>& retained_documents() {
    static std::unordered_map<std::string, RetainedDocument> all;
    return all;
}
unsigned long long& document_generation() {
    static unsigned long long n = 0;
    return n;
}
NSMutableArray*& document_roots() {
    static NSMutableArray* roots = nil;
    if (roots == nil) roots = [[NSMutableArray alloc] init];
    return roots;
}
std::string& document_record() {
    static std::string record;
    return record;
}

NSAccessibilityRole document_role(const char* role) {
    const std::string_view r(role != nullptr ? role : "");
    if (r == "document") return NSAccessibilityWebAreaRole;
    if (r == "scrollarea") return NSAccessibilityScrollAreaRole;
    if (r == "heading") return NSAccessibilityHeadingRole;
    if (r == "list") return NSAccessibilityListRole;
    if (r == "table") return NSAccessibilityTableRole;
    if (r == "row") return NSAccessibilityRowRole;
    if (r == "cell") return NSAccessibilityCellRole;
    if (r == "link") return NSAccessibilityLinkRole;
    if (r == "image") return NSAccessibilityImageRole;
    if (r == "group") return NSAccessibilityGroupRole;
    return NSAccessibilityStaticTextRole;
}

// Put the roots the window should hold back on its view, in order:
// controls, documents, then Thread activity. Either publish can be
// the one that changed something, and neither may drop the other's.
void file_roots() {
    NSView* view = content_view();
    if (view == nil || g_roots == nil) return;
    // Kept rather than made: this runs on frames whose controls moved,
    // and a fresh array a frame is an allocation a frame.
    static NSMutableArray* all = nil;
    if (all == nil) all = [[NSMutableArray alloc] init];
    [all removeAllObjects];
    [all addObjectsFromArray:g_roots];
    for (id root in document_roots()) {
        [root setAccessibilityParent:view];
        [all addObject:root];
    }
    if (g_activity != nil && ![all containsObject:g_activity]) {
        [g_activity setAccessibilityParent:view];
        [all addObject:g_activity];
    }
    [view setAccessibilityChildren:all];
}

}  // namespace

// The elements AppKit already holds, by entity. A scroll, a resize drag
// or a streaming token moves frames every frame, and the publish used to
// answer that by allocating a fresh NSAccessibilityElement, two
// NSStrings and two hash maps per widget per frame -- about 0.4 ms of a
// 4 ms scroll frame, all of it describing the same controls in new
// places. An element now lives as long as its entity stays on screen;
// a publish updates the fields that moved and rebuilds the parent tree
// only when the structure itself did.
struct Retained {
    HanabiA11yElement* element = nil;  // owned
    std::string name, role, parent;
    NSRect frame = NSZeroRect;
    int flags = -1;
    unsigned long long seen = 0;
};
std::unordered_map<unsigned long long, Retained>& retained() {
    static std::unordered_map<unsigned long long, Retained> all;
    return all;
}
unsigned long long& publish_generation() {
    static unsigned long long n = 0;
    return n;
}
std::vector<std::pair<unsigned long long, std::string>>& last_structure() {
    static std::vector<std::pair<unsigned long long, std::string>> s;
    return s;
}
NSView*& last_view() {
    static NSView* v = nil;
    return v;
}

void native_a11y_publish(const NativeA11yNode* nodes, size_t count) {
    @autoreleasepool {
        if (g_all == nil) g_all = [[NSMutableArray alloc] init];
        if (g_roots == nil) g_roots = [[NSMutableArray alloc] init];
        apply_window_title();
        NSView* view = content_view();
        const CGFloat viewH = view != nil ? view.bounds.size.height : 0.0;
        const unsigned long long generation = ++publish_generation();
        auto& keep = retained();
        std::vector<std::pair<unsigned long long, std::string>> structure;
        structure.reserve(count);
        std::vector<HanabiA11yElement*> order;
        order.reserve(count);

        for (size_t i = 0; i < count; ++i) {
            const NativeA11yNode& n = nodes[i];
            if (n.name == nullptr || *n.name == '\0') continue;
            // A node with no entity (a test, a synthetic row) keeps the
            // slot it was published in.
            const unsigned long long entity =
                n.entity != 0 ? n.entity
                              : (1ULL << 62) + static_cast<unsigned long long>(i) + 1;
            const char* role = n.role != nullptr ? n.role : "";
            const char* parent = n.parent != nullptr ? n.parent : "";
            Retained& r = keep[entity];
            r.seen = generation;
            const Class wanted = action_for(role) != nil
                ? [HanabiA11yPressableElement class]
                : [HanabiA11yElement class];
            if (r.element != nil && [r.element class] != wanted) {
                [r.element release];
                r.element = nil;
                r.name.clear(); r.role.clear();
            }
            if (r.element == nil) {
                r.element = [[wanted alloc] init];
                r.flags = -1;
                r.frame = NSMakeRect(-1, -1, -1, -1);
            }
            HanabiA11yElement* e = r.element;
            if (r.name != n.name) {
                r.name = n.name;
                e.hanabiName = [NSString stringWithUTF8String:n.name];
                [e setAccessibilityLabel:e.hanabiName];
            }
            if (r.role != role) {
                r.role = role;
                e.hanabiRole = [NSString stringWithUTF8String:role];
                [e setAccessibilityRole:role_for(role)];
                e.hanabiPressable = action_for(role) != nil;
            }
            r.parent = parent;
            e.hanabiEntity = entity;
            const int flags = (n.enabled ? 1 : 0) | (n.selected ? 2 : 0) |
                              (n.has_submenu ? 4 : 0) | (n.expanded ? 8 : 0) |
                              (n.focused ? 16 : 0);
            if (r.flags != flags) {
                r.flags = flags;
                e.hanabiEnabled = n.enabled != 0;
                e.hanabiSelected = n.selected != 0;
                e.hanabiHasSubmenu = n.has_submenu != 0;
                e.hanabiExpanded = n.expanded != 0;
                [e setAccessibilityFocused:(n.focused != 0)];
            }
            const NSRect frame =
                NSMakeRect(n.x, viewH - n.y - n.height, n.width, n.height);
            if (!NSEqualRects(r.frame, frame)) {
                r.frame = frame;
                [e setAccessibilityFrameInParentSpace:frame];
            }
            structure.emplace_back(entity, parent);
            order.push_back(e);
        }
        // What left the screen leaves the table, so a recycled entity id
        // can never inherit a stranger's element a frame later than the
        // publish that dropped it.
        for (auto it = keep.begin(); it != keep.end();)
            if (it->second.seen != generation) {
                [it->second.element release];
                it = keep.erase(it);
            } else
                ++it;

        if (structure == last_structure() && view == last_view()) return;
        last_structure() = structure;
        last_view() = view;
        [g_all removeAllObjects];
        [g_roots removeAllObjects];
        // Views into the retained names and this publish's structure,
        // both of which outlive the maps: copying every name into a
        // hash key was the publish's largest allocation, a scroll
        // frame at a time.
        std::unordered_map<std::string_view, HanabiA11yElement*> byName;
        byName.reserve(order.size() * 2);
        for (size_t i = 0; i < order.size(); ++i) {
            [g_all addObject:order[i]];
            [order[i] setAccessibilityChildren:nil];
            byName[keep[structure[i].first].name] = order[i];
        }
        std::unordered_map<std::string_view, NSMutableArray*> kids;
        for (size_t i = 0; i < order.size(); ++i) {
            HanabiA11yElement* e = order[i];
            const std::string& parent = structure[i].second;
            auto found = parent.empty() ? byName.end() : byName.find(parent);
            if (found == byName.end()) {
                if (view != nil) [e setAccessibilityParent:view];
                [g_roots addObject:e];
                continue;
            }
            [e setAccessibilityParent:found->second];
            NSMutableArray*& list = kids[parent];
            if (list == nil) list = [NSMutableArray array];
            [list addObject:e];
        }
        for (auto& [name, list] : kids) {
            auto found = byName.find(name);
            if (found != byName.end())
                [found->second setAccessibilityChildren:list];
        }
        file_roots();
    }
}

void native_a11y_publish_documents(const NativeA11yDocumentNode* nodes,
                                   size_t count) {
    @autoreleasepool {
        if (g_roots == nil) g_roots = [[NSMutableArray alloc] init];
        NSView* view = content_view();
        const CGFloat viewH = view != nil ? view.bounds.size.height : 0.0;
        const unsigned long long generation = ++document_generation();
        auto& keep = retained_documents();
        std::vector<HanabiA11yDocumentElement*> order;
        order.reserve(count);
        std::string record;

        for (size_t i = 0; i < count; ++i) {
            const NativeA11yDocumentNode& n = nodes[i];
            const char* key = n.key != nullptr ? n.key : "";
            const char* role = n.role != nullptr ? n.role : "text";
            const char* label = n.label != nullptr ? n.label : "";
            const char* text = n.text != nullptr ? n.text : "";
            const char* url = n.url != nullptr ? n.url : "";
            RetainedDocument& r = keep[key];
            r.seen = generation;
            const Class wanted =
                std::string_view(role) == "link"
                    ? [HanabiA11yDocumentLinkElement class]
                : std::string_view(role) == "heading"
                    ? [HanabiA11yDocumentHeadingElement class]
                : (std::string_view(role) == "text" ||
                   std::string_view(role) == "cell")
                    ? [HanabiA11yDocumentTextElement class]
                    : [HanabiA11yDocumentElement class];
            if (r.element != nil && [r.element class] != wanted) {
                [r.element release];
                r.element = nil;
                r.role.clear(); r.label.clear(); r.text.clear(); r.url.clear();
                r.heading_level = -1;
                r.frame = NSMakeRect(-1, -1, -1, -1);
            }
            if (r.element == nil) r.element = [[wanted alloc] init];
            HanabiA11yDocumentElement* e = r.element;
            if (r.role != role) {
                r.role = role;
                [e setAccessibilityRole:document_role(role)];
            }
            if (r.label != label) {
                r.label = label;
                [e setAccessibilityLabel:*label != '\0'
                        ? [NSString stringWithUTF8String:label] : nil];
            }
            if (r.text != text) {
                r.text = text;
                e.hanabiText = *text != '\0'
                    ? [NSString stringWithUTF8String:text] : nil;
            }
            if (r.url != url) {
                r.url = url;
                e.hanabiURL = *url != '\0'
                    ? [NSString stringWithUTF8String:url] : nil;
                [e setAccessibilityURL:*url != '\0'
                        ? [NSURL URLWithString:e.hanabiURL] : nil];
            }
            if (r.heading_level != n.heading_level) {
                r.heading_level = n.heading_level;
                e.hanabiHeadingLevel = n.heading_level;
            }
            // Top-left in, AppKit's bottom-up parent space out. A root's
            // parent is the view; everything else is placed by the
            // height of the node it sits in, which is what lets a
            // scroll move the document alone.
            const CGFloat parentH =
                n.parent >= 0 && static_cast<size_t>(n.parent) < count
                    ? nodes[n.parent].height
                    : viewH;
            const NSRect frame =
                NSMakeRect(n.x, parentH - n.y - n.height, n.width, n.height);
            if (!NSEqualRects(r.frame, frame)) {
                r.frame = frame;
                [e setAccessibilityFrameInParentSpace:frame];
            }
            order.push_back(e);
            if (!record.empty()) record += "\n";
            record += role;
            if (n.heading_level > 0)
                record += " " + std::to_string(n.heading_level);
            if (*label != '\0') {
                record += " ";
                record += label;
            }
            if (*text != '\0') {
                record += " | ";
                for (const char* c = text; *c != '\0'; ++c)
                    record += *c == '\n' ? ' ' : *c;
            }
            if (*url != '\0') {
                record += " <";
                record += url;
                record += ">";
            }
        }
        for (auto it = keep.begin(); it != keep.end();)
            if (it->second.seen != generation) {
                [it->second.element release];
                it = keep.erase(it);
            } else
                ++it;
        const bool changed = document_record() != record;
        document_record() = std::move(record);

        // The tree itself, in the order the nodes arrived. Reading
        // order is the caller's to state; sorting by frame here would
        // put a table's cells back into columns.
        [document_roots() removeAllObjects];
        std::vector<NSMutableArray*> kids(count, nil);
        for (size_t i = 0; i < count; ++i) {
            [order[i] setAccessibilityChildren:nil];
            order[i].hanabiHeadings = nil;
            const int parent = nodes[i].parent;
            if (parent < 0 || static_cast<size_t>(parent) >= count) {
                [document_roots() addObject:order[i]];
                continue;
            }
            [order[i] setAccessibilityParent:order[static_cast<size_t>(parent)]];
            if (kids[static_cast<size_t>(parent)] == nil)
                kids[static_cast<size_t>(parent)] = [NSMutableArray array];
            [kids[static_cast<size_t>(parent)] addObject:order[i]];
        }
        for (size_t i = 0; i < count; ++i)
            if (kids[i] != nil) [order[i] setAccessibilityChildren:kids[i]];

        // A headings rotor a document, over its own headings.
        for (size_t i = 0; i < count; ++i) {
            if (std::string_view(nodes[i].role ? nodes[i].role : "") != "document")
                continue;
            NSMutableArray* headings = [NSMutableArray array];
            for (size_t j = 0; j < count; ++j) {
                if (std::string_view(nodes[j].role ? nodes[j].role : "") != "heading")
                    continue;
                int at = nodes[j].parent;
                while (at >= 0 && static_cast<size_t>(at) != i)
                    at = nodes[static_cast<size_t>(at)].parent;
                if (at >= 0) [headings addObject:order[j]];
            }
            order[i].hanabiHeadings = headings;
            if (headings.count == 0) {
                [order[i] setAccessibilityCustomRotors:@[]];
                continue;
            }
            NSAccessibilityCustomRotor* rotor =
                [[[NSAccessibilityCustomRotor alloc]
                    initWithRotorType:NSAccessibilityCustomRotorTypeHeading
                   itemSearchDelegate:order[i]] autorelease];
            [order[i] setAccessibilityCustomRotors:@[ rotor ]];
        }
        file_roots();
        // VoiceOver caches a tree. A document that changed under it --
        // a scroll into new rows, a reply settling -- has to say so.
        if (changed && NSApp != nil)
            NSAccessibilityPostNotification(
                NSApp, NSAccessibilityLayoutChangedNotification);
    }
}

void native_a11y_documents(char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    strncpy(out, document_record().c_str(), cap - 1);
    out[cap - 1] = '\0';
}

void native_a11y_take_link(char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    out[0] = '\0';
    if (queued_link().empty()) return;
    strncpy(out, queued_link().c_str(), cap - 1);
    out[cap - 1] = '\0';
    queued_link().clear();
}

size_t native_a11y_published_count(void) {
    return g_all == nil ? 0 : static_cast<size_t>([g_all count]);
}

void native_a11y_describe(const char* name, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    out[0] = '\0';
    if (name == nullptr || g_all == nil) return;
    NSString* want = [NSString stringWithUTF8String:name];
    for (HanabiA11yElement* e in g_all) {
        if (![[e accessibilityLabel] isEqualToString:want]) continue;
        const char* utf = [[e accessibilityValueDescription] UTF8String];
        if (utf == nullptr) return;
        strncpy(out, utf, cap - 1);
        out[cap - 1] = '\0';
        return;
    }
}

size_t native_a11y_child_count(const char* name) {
    if (name == nullptr || g_all == nil) return 0;
    NSString* want = [NSString stringWithUTF8String:name];
    for (HanabiA11yElement* e in g_all) {
        if (![[e accessibilityLabel] isEqualToString:want]) continue;
        NSArray* kids = [e accessibilityChildren];
        return kids == nil ? 0 : static_cast<size_t>([kids count]);
    }
    return 0;
}

void native_a11y_parent_of(const char* name, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    out[0] = '\0';
    if (name == nullptr || g_all == nil) return;
    NSString* want = [NSString stringWithUTF8String:name];
    for (HanabiA11yElement* e in g_all) {
        if (![[e accessibilityLabel] isEqualToString:want]) continue;
        id parent = [e accessibilityParent];
        if (![parent isKindOfClass:[HanabiA11yElement class]]) return;
        const char* utf = [[parent accessibilityLabel] UTF8String];
        if (utf == nullptr) return;
        strncpy(out, utf, cap - 1);
        out[cap - 1] = '\0';
        return;
    }
}

void native_a11y_role_of(const char* name, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    out[0] = '\0';
    if (name == nullptr || g_all == nil) return;
    NSString* want = [NSString stringWithUTF8String:name];
    for (HanabiA11yElement* e in g_all) {
        if (![[e accessibilityLabel] isEqualToString:want]) continue;
        const char* utf = [[e accessibilityRole] UTF8String];
        if (utf == nullptr) return;
        strncpy(out, utf, cap - 1);
        out[cap - 1] = '\0';
        return;
    }
}

unsigned long long native_a11y_take_pressed(void) {
    return g_pressed.exchange(0, std::memory_order_acq_rel);
}

int native_a11y_perform_press(const char* name) {
    if (name == nullptr || g_all == nil) return 0;
    NSString* want = [NSString stringWithUTF8String:name];
    for (HanabiA11yElement* e in g_all) {
        if (![[e accessibilityLabel] isEqualToString:want]) continue;
        // Only a pressable element implements the protocol method, and
        // AppKit's own answer on anything else is an exception rather
        // than a refusal. A disabled or unbound pressable still
        // answers NO for itself.
        if (!e.hanabiPressable) return 0;
        return [e accessibilityPerformPress] ? 1 : 0;
    }
    return 0;
}

void native_a11y_announce(const char* text) {
    if (text == nullptr || *text == '\0') return;
    @autoreleasepool {
        auto& history = announcement_history();
        history.emplace_back(text);
        while (history.size() > kAnnouncementsKept) history.erase(history.begin());
        refresh_activity();
        // The publish that follows will file the element with the rest,
        // but a frame whose controls didn't move publishes nothing, and
        // the announcement shouldn't have to wait for a scroll.
        if (g_roots == nil) g_roots = [[NSMutableArray alloc] init];
        file_roots();
        if (NSApp == nil) return;
        // Medium priority is the polite ask: VoiceOver finishes what it's
        // saying first. High would cut across the reader, and nothing a
        // background thread does is worth that.
        NSAccessibilityPostNotificationWithUserInfo(
            NSApp, NSAccessibilityAnnouncementRequestedNotification,
            @{NSAccessibilityAnnouncementKey : [NSString stringWithUTF8String:text],
              NSAccessibilityPriorityKey : @(NSAccessibilityPriorityMedium)});
    }
}

void native_a11y_announcements(char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    out[0] = '\0';
    std::string all;
    for (const std::string& text : announcement_history()) {
        if (!all.empty()) all += "\n";
        all += text;
    }
    strncpy(out, all.c_str(), cap - 1);
    out[cap - 1] = '\0';
}

void native_a11y_set_window_title(const char* title) {
    @autoreleasepool {
        wanted_title() =
            title != nullptr ? std::optional<std::string>(title) : std::nullopt;
        apply_window_title();
    }
}

void native_a11y_window_title(char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    out[0] = '\0';
    @autoreleasepool {
        std::string title;
        if (NSWindow* window = shell_window(); window != nil) {
            const char* utf = [[window title] UTF8String];
            title = utf != nullptr ? utf : "";
        } else if (wanted_title()) {
            title = *wanted_title();
        } else if (own_title()) {
            title = *own_title();
        }
        strncpy(out, title.c_str(), cap - 1);
        out[cap - 1] = '\0';
    }
}

namespace {

std::string ax_text(AXUIElementRef element, CFStringRef attribute) {
    CFTypeRef value = nullptr;
    if (AXUIElementCopyAttributeValue(element, attribute, &value) != kAXErrorSuccess ||
        value == nullptr)
        return {};
    std::string out;
    if (CFGetTypeID(value) == CFStringGetTypeID()) {
        const char* utf = [(__bridge NSString*)value UTF8String];
        out = utf != nullptr ? utf : "";
    }
    CFRelease(value);
    for (char& c : out)
        if (c == '\n') c = ' ';
    return out;
}

long ax_number(AXUIElementRef element, CFStringRef attribute) {
    CFTypeRef value = nullptr;
    if (AXUIElementCopyAttributeValue(element, attribute, &value) !=
            kAXErrorSuccess ||
        value == nullptr)
        return -1;
    long out = -1;
    if (CFGetTypeID(value) == CFNumberGetTypeID())
        CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberLongType, &out);
    CFRelease(value);
    return out;
}

std::string ax_range(AXUIElementRef element) {
    CFTypeRef value = nullptr;
    if (AXUIElementCopyAttributeValue(element, kAXVisibleCharacterRangeAttribute,
                                      &value) != kAXErrorSuccess ||
        value == nullptr)
        return {};
    std::string out;
    if (CFGetTypeID(value) == AXValueGetTypeID()) {
        CFRange range{};
        if (AXValueGetValue(static_cast<AXValueRef>(value), kAXValueTypeCFRange,
                            &range))
            out = std::to_string(range.location) + "+" +
                  std::to_string(range.length);
    }
    CFRelease(value);
    return out;
}

std::string ax_url(AXUIElementRef element) {
    CFTypeRef value = nullptr;
    if (AXUIElementCopyAttributeValue(element, kAXURLAttribute, &value) !=
            kAXErrorSuccess ||
        value == nullptr)
        return {};
    std::string out;
    if (CFGetTypeID(value) == CFURLGetTypeID()) {
        const char* utf = [[(__bridge NSURL*)value absoluteString] UTF8String];
        out = utf != nullptr ? utf : "";
    } else if (CFGetTypeID(value) == CFStringGetTypeID()) {
        const char* utf = [(__bridge NSString*)value UTF8String];
        out = utf != nullptr ? utf : "";
    }
    CFRelease(value);
    return out;
}

void ax_dump_element(FILE* file, AXUIElementRef element, int depth, int& count) {
    if (depth > 12 || count >= 4000) return;
    ++count;
    const std::string role = ax_text(element, kAXRoleAttribute);
    const std::string title = ax_text(element, kAXTitleAttribute);
    const std::string label = ax_text(element, kAXDescriptionAttribute);
    const std::string value = ax_text(element, kAXValueAttribute);
    std::fprintf(file, "%*s%s", depth * 2, "", role.empty() ? "?" : role.c_str());
    if (!title.empty()) std::fprintf(file, " title=\"%s\"", title.c_str());
    if (!label.empty()) std::fprintf(file, " label=\"%s\"", label.c_str());
    if (!value.empty()) std::fprintf(file, " value=\"%s\"", value.c_str());
    // What makes a document a document, asked of the server rather
    // than restated from here: a heading's level, the character range
    // a reader can move through, a link's address and what can be done
    // to the element at all.
    if (const long level = ax_number(
            element, (__bridge CFStringRef)NSAccessibilityHeadingLevelAttribute);
        level > 0)
        std::fprintf(file, " level=%ld", level);
    if (const long chars =
            ax_number(element, kAXNumberOfCharactersAttribute);
        chars > 0)
        std::fprintf(file, " chars=%ld", chars);
    if (const std::string range = ax_range(element);
        !range.empty() && range != "0+0")
        std::fprintf(file, " range=%s", range.c_str());
    if (const std::string url = ax_url(element); !url.empty())
        std::fprintf(file, " url=%s", url.c_str());
    CFArrayRef actions = nullptr;
    if (AXUIElementCopyActionNames(element, &actions) == kAXErrorSuccess &&
        actions != nullptr) {
        if (CFArrayGetCount(actions) > 0) {
            std::fprintf(file, " actions=");
            for (CFIndex i = 0; i < CFArrayGetCount(actions); ++i)
                std::fprintf(file, "%s%s", i == 0 ? "" : ",",
                             [(__bridge NSString*)CFArrayGetValueAtIndex(actions, i)
                                 UTF8String]);
        }
        CFRelease(actions);
    }
    std::fprintf(file, "\n");
    CFTypeRef children = nullptr;
    if (AXUIElementCopyAttributeValue(element, kAXChildrenAttribute, &children) !=
            kAXErrorSuccess ||
        children == nullptr)
        return;
    const CFIndex n = CFArrayGetCount(static_cast<CFArrayRef>(children));
    for (CFIndex i = 0; i < n; ++i)
        ax_dump_element(file,
                        static_cast<AXUIElementRef>(const_cast<void*>(
                            CFArrayGetValueAtIndex(static_cast<CFArrayRef>(children), i))),
                        depth + 1, count);
    CFRelease(children);
}

}  // namespace

int native_a11y_ax_dump(const char* path) {
    if (path == nullptr || *path == '\0') return static_cast<int>(kAXErrorIllegalArgument);
    @autoreleasepool {
        AXUIElementRef app = AXUIElementCreateApplication(getpid());
        if (app == nullptr) return static_cast<int>(kAXErrorFailure);
        CFTypeRef windows = nullptr;
        const AXError error =
            AXUIElementCopyAttributeValue(app, kAXWindowsAttribute, &windows);
        if (error != kAXErrorSuccess || windows == nullptr) {
            CFRelease(app);
            return static_cast<int>(error);
        }
        FILE* file = std::fopen(path, "w");
        if (file == nullptr) {
            CFRelease(windows);
            CFRelease(app);
            return static_cast<int>(kAXErrorFailure);
        }
        int count = 0;
        const CFIndex n = CFArrayGetCount(static_cast<CFArrayRef>(windows));
        for (CFIndex i = 0; i < n; ++i)
            ax_dump_element(file,
                            static_cast<AXUIElementRef>(const_cast<void*>(
                                CFArrayGetValueAtIndex(static_cast<CFArrayRef>(windows), i))),
                            0, count);
        std::fclose(file);
        CFRelease(windows);
        CFRelease(app);
        return count;
    }
}
