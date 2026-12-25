// See native_plugins.h. Compiled under ARC, like the native menu.
#include "native_plugins.h"

#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>

#include <algorithm>
#include <cmath>

#include "../../vendor/nlohmann/json.hpp"
#include "plugin_host.h"

namespace hanabi::plugins::native {
namespace {

using json = nlohmann::json;
namespace st = api::store;

struct View {
    Mount mount;
    WKWebView* web = nil;
    NSPanel* panel = nil;  // picture in picture only
    bool loaded = false;
    std::uint64_t bridge_calls = 0;
    std::string error;
    std::string context_sent;
};

struct Host {
    std::vector<View> views;
    std::vector<Action> actions;
    Context context;
    bool context_known = false;
    bool visible = true;
    NSRect pip_frame = NSZeroRect;
};

Host& host() {
    static Host held;
    return held;
}

NSWindow* main_window() {
    if (NSApp == nil) return nil;
    // The Metal window by what it holds, never by focus: the floating plugin
    // panel can be key, and mounting the sidebar inside it would be a bad day.
    for (NSWindow* w in [NSApp windows])
        if ([[w contentView] isKindOfClass:NSClassFromString(@"MTKView")]) return w;
    return nil;
}

std::string string_of(NSString* value) {
    const char* text = value != nil ? [value UTF8String] : nullptr;
    return text != nullptr ? std::string(text) : std::string();
}
NSString* ns(const std::string& value) { return [NSString stringWithUTF8String:value.c_str()]; }

bool granted(const View& view, const char* permission) {
    return std::find(view.mount.permissions.begin(), view.mount.permissions.end(), permission) !=
           view.mount.permissions.end();
}

// What a page may know about the app around it. The placement and its own id
// are always true; the thread and the theme appear only under their grants,
// so a plugin can't learn them by asking for the whole context.
json context_json(const View& view) {
    const Context& c = host().context;
    json out{{"apiVersion", st::kApiVersion},
             {"pluginId", view.mount.plugin_id},
             {"placement", st::placement_id(view.mount.placement)},
             {"thread", nullptr},
             {"theme", nullptr}};
    if (granted(view, "thread.read") && !c.thread_id.empty())
        out["thread"] = {{"id", c.thread_id}, {"title", c.thread_title}};
    if (granted(view, "theme.read")) {
        json colors = json::object();
        for (const auto& [name, value] : c.colors) colors[name] = value;
        out["theme"] = {{"dark", c.dark}, {"colors", std::move(colors)}};
    }
    return out;
}

void send_context(View& view, bool force = false) {
    if (view.web == nil) return;
    const std::string payload = context_json(view).dump();
    if (!force && payload == view.context_sent) return;
    view.context_sent = payload;
    const std::string script =
        "window.dispatchEvent(new CustomEvent('hanabi:context',{detail:" + payload + "}));";
    [view.web evaluateJavaScript:ns(script) completionHandler:nil];
}

// The same plugin in another placement hears about a write. Three mounts of
// Thread Notes showing three different notes would be the bridge's fault, not
// the plugin's, and storage is the one thing they genuinely share.
void send_storage(const View& from, const std::string& key,
                  const std::optional<std::string>& value) {
    const std::string payload =
        json{{"key", key}, {"value", value ? json(*value) : json(nullptr)}}.dump();
    const std::string script =
        "window.dispatchEvent(new CustomEvent('hanabi:storage',{detail:" + payload + "}));";
    for (View& view : host().views)
        if (&view != &from && view.mount.key == from.mount.key && view.web != nil)
            [view.web evaluateJavaScript:ns(script) completionHandler:nil];
}

json failure(const char* code, const std::string& message) {
    return {{"ok", false}, {"error", {{"code", code}, {"message", message}}}};
}
json success(json value = nullptr) { return {{"ok", true}, {"value", std::move(value)}}; }

std::string text_param(const json& params, const char* name, std::size_t cap) {
    if (!params.is_object() || !params.contains(name) || !params[name].is_string()) return {};
    std::string value = params[name].get<std::string>();
    if (value.size() > cap) value.resize(cap);
    return value;
}

// The bridge itself. Every method names the permission it needs in one place,
// and an unknown method is an error rather than a shrug, so a plugin built
// against a newer host learns that here instead of hanging on a promise.
json invoke(View& view, const std::string& method, const json& params) {
    struct Gate {
        const char* method;
        const char* permission;  // "" = always allowed
    };
    static constexpr Gate kGates[] = {
        {"context.get", ""},
        {"storage.get", "storage"},
        {"storage.set", "storage"},
        {"storage.remove", "storage"},
        {"storage.keys", "storage"},
        {"ui.toast", "ui.toast"},
        {"composer.insertText", "composer.insert"},
        {"clipboard.writeText", "clipboard.write"},
        {"links.open", "links.open"},
    };
    const Gate* gate = nullptr;
    for (const Gate& g : kGates)
        if (method == g.method) gate = &g;
    if (gate == nullptr) return failure("unknown_method", "Hanabi doesn't know " + method + ".");
    if (*gate->permission != '\0' && !granted(view, gate->permission))
        return failure("permission_denied",
                       std::string("This plugin wasn't granted ") + gate->permission + ".");

    if (method == "context.get") return success(context_json(view));
    if (method == "storage.get") {
        const auto value = storage_get(view.mount.key, text_param(params, "key", 256));
        return success(value ? json(*value) : json(nullptr));
    }
    if (method == "storage.set") {
        const std::string key = text_param(params, "key", 1024);
        const std::string value = text_param(params, "value", 1u << 20);
        const std::string why = storage_set(view.mount.key, key, value);
        if (why.empty()) send_storage(view, key, value);
        return why.empty() ? success() : failure("storage_refused", why);
    }
    if (method == "storage.remove") {
        const std::string key = text_param(params, "key", 256);
        storage_remove(view.mount.key, key);
        send_storage(view, key, std::nullopt);
        return success();
    }
    if (method == "storage.keys") return success(storage_keys(view.mount.key));
    if (method == "ui.toast") {
        const std::string text = text_param(params, "message", 300);
        if (text.empty()) return failure("bad_params", "ui.toast needs a message.");
        host().actions.push_back({"toast", view.mount.key, text});
        return success();
    }
    if (method == "composer.insertText") {
        const std::string text = text_param(params, "text", 20000);
        if (text.empty()) return failure("bad_params", "composer.insertText needs text.");
        host().actions.push_back({"composer_insert", view.mount.key, text});
        return success();
    }
    if (method == "clipboard.writeText") {
        host().actions.push_back({"clipboard_write", view.mount.key,
                                  text_param(params, "text", 20000)});
        return success();
    }
    if (method == "links.open") {
        const std::string url = text_param(params, "url", 2048);
        // HTTPS only, and through the core's own link opener. A plugin page
        // shouldn't be able to reach a file or a custom scheme through us.
        if (url.rfind("https://", 0) != 0 || st::origin_of(url).empty())
            return failure("bad_url", "links.open takes an https:// URL.");
        host().actions.push_back({"open_external", view.mount.key, url});
        return success();
    }
    return failure("unknown_method", "Hanabi doesn't know " + method + ".");
}

// The page-facing API, injected before the page's own scripts. Promises all
// the way down, with the small conveniences the documentation promises, and
// nothing here holds a credential or a host object a page could walk.
NSString* bridge_script() {
    return @"(() => {"
            "  if (window.hanabi) return;"
            "  const call = async (method, params = {}) => {"
            "    const answer = await window.webkit.messageHandlers.hanabi"
            "      .postMessage({method, params});"
            "    if (!answer || answer.ok !== true) {"
            "      const e = new Error(answer?.error?.message || 'Hanabi refused the call.');"
            "      e.code = answer?.error?.code || 'host_error'; throw e;"
            "    }"
            "    return answer.value;"
            "  };"
            "  window.hanabi = Object.freeze({"
            "    apiVersion: 1,"
            "    invoke: call,"
            "    context: () => call('context.get'),"
            "    on: (event, fn) => {"
            "      const name = 'hanabi:' + event;"
            "      const listener = (e) => fn(e.detail);"
            "      window.addEventListener(name, listener);"
            "      return () => window.removeEventListener(name, listener);"
            "    },"
            "    storage: Object.freeze({"
            "      get: (key) => call('storage.get', {key}),"
            "      set: (key, value) => call('storage.set', {key, value: String(value)}),"
            "      remove: (key) => call('storage.remove', {key}),"
            "      keys: () => call('storage.keys'),"
            "    }),"
            "    toast: (message) => call('ui.toast', {message}),"
            "    composer: Object.freeze({"
            "      insertText: (text) => call('composer.insertText', {text}),"
            "    }),"
            "    clipboard: Object.freeze({"
            "      writeText: (text) => call('clipboard.writeText', {text}),"
            "    }),"
            "    links: Object.freeze({ open: (url) => call('links.open', {url}) }),"
            "  });"
            "})();";
}

}  // namespace
}  // namespace hanabi::plugins::native

@interface HanabiPluginDelegate : NSObject <WKNavigationDelegate, WKUIDelegate,
                                            WKScriptMessageHandlerWithReply, NSWindowDelegate>
@end

@implementation HanabiPluginDelegate {
    // Nothing of its own: the host's views are the state, found by web view
    // or by panel, so a delegate can't outlive the mount it described.
}

- (hanabi::plugins::native::View*)viewFor:(WKWebView*)web {
    for (auto& view : hanabi::plugins::native::host().views)
        if (view.web == web) return &view;
    return nullptr;
}

- (void)userContentController:(WKUserContentController*)controller
      didReceiveScriptMessage:(WKScriptMessage*)message
                 replyHandler:(void (^)(id, NSString*))replyHandler {
    (void)controller;
    using namespace hanabi::plugins::native;
    View* view = [self viewFor:message.webView];
    // The bridge belongs to the plugin's own page. A frame it embeds gets no
    // injected API and no answer here either.
    if (view == nullptr || !message.frameInfo.mainFrame ||
        ![message.body isKindOfClass:[NSDictionary class]]) {
        replyHandler(nil, @"not a plugin page");
        return;
    }
    ++view->bridge_calls;
    NSDictionary* body = message.body;
    const std::string method = string_of(body[@"method"]);
    json params = json::object();
    if ([body[@"params"] isKindOfClass:[NSDictionary class]]) {
        NSData* data = [NSJSONSerialization dataWithJSONObject:body[@"params"]
                                                        options:0
                                                          error:nil];
        if (data != nil) {
            const json parsed = json::parse(
                std::string(static_cast<const char*>(data.bytes), data.length), nullptr, false);
            if (parsed.is_object()) params = parsed;
        }
    }
    const std::string answer = invoke(*view, method, params).dump();
    NSData* encoded = [NSData dataWithBytes:answer.data() length:answer.size()];
    replyHandler([NSJSONSerialization JSONObjectWithData:encoded options:0 error:nil], nil);
}

- (void)webView:(WKWebView*)web
    decidePolicyForNavigationAction:(WKNavigationAction*)action
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
    using namespace hanabi::plugins::native;
    View* view = [self viewFor:web];
    const std::string url = string_of(action.request.URL.absoluteString);
    if (view == nullptr || url.empty() || url == "about:blank") {
        decisionHandler(WKNavigationActionPolicyAllow);
        return;
    }
    // The main frame stays on the origin somebody consented to. A plugin that
    // wants to send a reader elsewhere asks through links.open, where the
    // grant and the scheme are both checked.
    if (action.targetFrame.mainFrame &&
        api::store::origin_of(url) != api::store::origin_of(view->mount.entry_url)) {
        decisionHandler(WKNavigationActionPolicyCancel);
        return;
    }
    decisionHandler(WKNavigationActionPolicyAllow);
}

- (WKWebView*)webView:(WKWebView*)web
    createWebViewWithConfiguration:(WKWebViewConfiguration*)configuration
               forNavigationAction:(WKNavigationAction*)action
                    windowFeatures:(WKWindowFeatures*)features {
    (void)configuration;
    (void)features;
    using namespace hanabi::plugins::native;
    View* view = [self viewFor:web];
    const std::string url = string_of(action.request.URL.absoluteString);
    if (view != nullptr && granted(*view, "links.open") && url.rfind("https://", 0) == 0)
        host().actions.push_back({"open_external", view->mount.key, url});
    return nil;  // a plugin doesn't get to open windows of its own
}

- (void)webView:(WKWebView*)web didFinishNavigation:(WKNavigation*)navigation {
    (void)navigation;
    using namespace hanabi::plugins::native;
    if (View* view = [self viewFor:web]) {
        view->loaded = true;
        view->error.clear();
        send_context(*view, true);
    }
}

- (void)webView:(WKWebView*)web
    didFailNavigation:(WKNavigation*)navigation
            withError:(NSError*)error {
    (void)navigation;
    using namespace hanabi::plugins::native;
    if (View* view = [self viewFor:web]) view->error = string_of(error.localizedDescription);
}

- (void)webView:(WKWebView*)web
    didFailProvisionalNavigation:(WKNavigation*)navigation
                        withError:(NSError*)error {
    (void)navigation;
    using namespace hanabi::plugins::native;
    // A cancelled cross-origin navigation reports here too; that was us.
    if (error.code == NSURLErrorCancelled) return;
    if (View* view = [self viewFor:web]) view->error = string_of(error.localizedDescription);
}

- (BOOL)windowShouldClose:(NSWindow*)window {
    using namespace hanabi::plugins::native;
    for (auto& view : host().views)
        if (view.panel == window) {
            host().pip_frame = window.frame;
            host().actions.push_back({"hide_pip", view.mount.key, {}});
        }
    return NO;  // the core owns the placement; its next frame removes the panel
}

@end

namespace hanabi::plugins::native {
namespace {

HanabiPluginDelegate* delegate() {
    static HanabiPluginDelegate* held = [[HanabiPluginDelegate alloc] init];
    return held;
}

WKWebView* make_web_view(const Mount& mount) {
    WKWebViewConfiguration* config = [[WKWebViewConfiguration alloc] init];
    // Nothing a plugin page stores in the web view survives it. Persistence
    // is the bridge's storage, which the reader can clear by uninstalling.
    config.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
    config.preferences.javaScriptCanOpenWindowsAutomatically = NO;
    WKUserContentController* content = [[WKUserContentController alloc] init];
    [content addUserScript:[[WKUserScript alloc]
                               initWithSource:bridge_script()
                                injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                             forMainFrameOnly:YES]];
    [content addScriptMessageHandlerWithReply:delegate()
                                  contentWorld:WKContentWorld.pageWorld
                                          name:@"hanabi"];
    config.userContentController = content;
    WKWebView* web = [[WKWebView alloc] initWithFrame:NSZeroRect configuration:config];
    web.navigationDelegate = delegate();
    web.UIDelegate = delegate();
    web.allowsBackForwardNavigationGestures = NO;
    [web setAccessibilityLabel:ns(mount.name)];
    NSURL* url = [NSURL URLWithString:ns(mount.entry_url)];
    if (url != nil) [web loadRequest:[NSURLRequest requestWithURL:url]];
    return web;
}

void retire(View& view) {
    [view.web stopLoading];
    [view.web removeFromSuperview];
    view.web.navigationDelegate = nil;
    view.web.UIDelegate = nil;
    if (view.panel != nil) {
        host().pip_frame = view.panel.frame;
        [view.panel orderOut:nil];
        view.panel.delegate = nil;
        view.panel.contentView = nil;
    }
    view.web = nil;
    view.panel = nil;
}

NSPanel* make_panel(NSWindow* main, const Mount& mount) {
    NSRect frame = host().pip_frame;
    if (NSIsEmptyRect(frame)) {
        const NSRect screen = main != nil ? main.screen.visibleFrame
                                          : NSScreen.mainScreen.visibleFrame;
        frame = NSMakeRect(NSMaxX(screen) - 384, NSMinY(screen) + 24, 360, 282);
    }
    NSPanel* panel = [[NSPanel alloc]
        initWithContentRect:frame
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                            NSWindowStyleMaskResizable | NSWindowStyleMaskUtilityWindow
                    backing:NSBackingStoreBuffered
                      defer:NO];
    panel.title = ns(mount.name);
    panel.delegate = delegate();
    panel.level = NSFloatingWindowLevel;
    panel.hidesOnDeactivate = NO;
    panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                               NSWindowCollectionBehaviorFullScreenAuxiliary;
    panel.minSize = NSMakeSize(240, 180);
    panel.releasedWhenClosed = NO;
    return panel;
}

bool same_identity(const Mount& a, const Mount& b) {
    return a.key == b.key && a.version == b.version && a.entry_url == b.entry_url &&
           a.placement == b.placement && a.permissions == b.permissions;
}

}  // namespace

void sync(const std::vector<Mount>& mounts, float viewport_w, float viewport_h,
          const Context& context, bool visible) {
    Host& h = host();
    if (mounts.empty() && h.views.empty()) return;
    const bool context_changed = !h.context_known || !(h.context == context);
    h.context = context;
    h.context_known = true;
    NSWindow* main = main_window();
    if (main == nil) {
        for (View& view : h.views) retire(view);
        h.views.clear();
        return;
    }
    // Placements somebody switched off, and identities an update replaced.
    for (View& view : h.views)
        if (std::none_of(mounts.begin(), mounts.end(),
                         [&](const Mount& m) { return same_identity(m, view.mount); }))
            retire(view);
    std::erase_if(h.views, [](const View& v) { return v.web == nil; });

    const NSRect bounds = [[main contentView] bounds];
    const double scale_x = viewport_w > 0 ? bounds.size.width / viewport_w : 1.0;
    const double scale_y = viewport_h > 0 ? bounds.size.height / viewport_h : 1.0;
    for (const Mount& mount : mounts) {
        View* view = nullptr;
        for (View& held : h.views)
            if (same_identity(held.mount, mount)) view = &held;
        if (view == nullptr) {
            h.views.push_back({});
            view = &h.views.back();
            view->mount = mount;
            view->web = make_web_view(mount);
            if (mount.placement == st::Placement::PictureInPicture) {
                view->panel = make_panel(main, mount);
                view->panel.contentView = view->web;
            } else {
                [[main contentView] addSubview:view->web];
            }
        }
        view->mount = mount;
        if (view->panel != nil) {
            view->panel.title = ns(mount.name);
            if (visible && !view->panel.visible) [view->panel orderFrontRegardless];
            if (!visible && view->panel.visible) [view->panel orderOut:nil];
        } else {
            // Content points are top-left; AppKit's are bottom-left.
            const NSRect frame = NSMakeRect(mount.x * scale_x,
                                            bounds.size.height - (mount.y + mount.h) * scale_y,
                                            mount.w * scale_x, mount.h * scale_y);
            if (!NSEqualRects(frame, view->web.frame)) view->web.frame = frame;
            view->web.hidden = !visible || mount.w <= 0 || mount.h <= 0;
            if (view->web.superview != [main contentView])
                [[main contentView] addSubview:view->web];
        }
        if (context_changed && view->loaded) send_context(*view);
    }
    h.visible = visible;
}

std::vector<Action> take_actions() {
    std::vector<Action> out;
    out.swap(host().actions);
    return out;
}

std::vector<Mounted> mounted() {
    std::vector<Mounted> out;
    for (const View& view : host().views) {
        Mounted m;
        m.key = view.mount.key;
        m.placement = st::placement_id(view.mount.placement);
        m.url = string_of(view.web.URL.absoluteString);
        if (m.url.empty()) m.url = view.mount.entry_url;
        m.error = view.error;
        m.loaded = view.loaded;
        m.visible = view.panel != nil ? view.panel.visible : !view.web.hidden;
        m.bridge_calls = view.bridge_calls;
        NSWindow* window = view.panel != nil ? view.panel : view.web.window;
        m.window_number = window != nil ? static_cast<long>(window.windowNumber) : 0;
        const NSRect frame = view.panel != nil ? view.panel.frame : view.web.frame;
        m.x = frame.origin.x;
        m.y = frame.origin.y;
        m.w = frame.size.width;
        m.h = frame.size.height;
        out.push_back(std::move(m));
    }
    return out;
}

bool evaluate(const std::string& placement, const std::string& script) {
    for (View& view : host().views)
        if (placement == st::placement_id(view.mount.placement)) {
            [view.web evaluateJavaScript:ns(script) completionHandler:nil];
            return true;
        }
    return false;
}

}  // namespace hanabi::plugins::native
