#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <atomic>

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

// Press is exposed through the NSAccessibility protocol method alone. The
// informal trio (accessibilityActionNames / -ActionDescription: /
// -PerformAction:) has been deprecated since 10.10 and AppKit routes a
// VoiceOver press to accessibilityPerformPress when an element implements
// it, so keeping both was one behaviour spelled twice.
- (BOOL)accessibilityPerformPress {
    if (!self.hanabiPressable || !self.hanabiEnabled) return NO;
    if (self.hanabiEntity == 0) return NO;
    hanabi_a11y_queue_press(self.hanabiEntity);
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

namespace {

NSMutableArray<HanabiA11yElement*>* g_all = nil;
NSMutableArray<HanabiA11yElement*>* g_roots = nil;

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
    if (r == "text") return NSAccessibilityStaticTextRole;
    if (r == "list") return NSAccessibilityListRole;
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

NSView* content_view() {
    if (NSApp == nil) return nil;
    NSWindow* window = [NSApp mainWindow];
    if (window == nil) window = [NSApp keyWindow];
    if (window == nil)
        for (NSWindow* w in [NSApp windows])
            if ([w isVisible]) {
                window = w;
                break;
            }
    if (window == nil) return nil;
    NSView* view = [window contentView];
    if (view == nil) return nil;
    if (![view respondsToSelector:@selector(setAccessibilityChildren:)] ||
        ![view respondsToSelector:@selector(accessibilityChildren)])
        return nil;
    return view;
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
            if (r.element == nil) {
                r.element = [[HanabiA11yElement alloc] init];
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
        if (view != nil) [view setAccessibilityChildren:g_roots];
    }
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
        // The protocol method answers NO for a control that cannot be pressed
        // (not pressable, disabled, or unbound), which is the same reading the
        // old action-name list gave.
        return [e accessibilityPerformPress] ? 1 : 0;
    }
    return 0;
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
