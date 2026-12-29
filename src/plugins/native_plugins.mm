// See native_plugins.h. Compiled under ARC, like the native menu.
#include "native_plugins.h"

#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>
#include <CommonCrypto/CommonDigest.h>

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

// A window a web panel's page opened for itself. A sign-in popup expects
// its opener to still be there when it comes back, so folding it into the
// panel would break exactly the flow the panel exists for.
struct Popup {
    WKWebView* web = nil;
    NSPanel* panel = nil;
    std::string key;  // the mount that opened it
};

struct WidgetView {
    hanabi::chat_widgets::Mount mount;
    NSView* clip = nil;   // bounds are the visible part of the transcript row
    WKWebView* web = nil;
    bool loaded = false;
    std::uint64_t bridge_calls = 0;
    std::uint64_t blocked = 0;
    std::string html_hash;
};

struct PreviewView {
    HtmlPreview mount;
    WKWebView* web = nil;
    bool loaded = false;
    bool find_found = false;
    std::uint64_t blocked = 0;
    std::string find_sent;
    std::uint64_t find_serial_sent = 0;
};

struct Host {
    std::vector<View> views;
    std::vector<Popup> popups;
    std::vector<Action> actions;
    Context context;
    bool context_known = false;
    bool visible = true;
    NSRect pip_frame = NSZeroRect;
    std::vector<WidgetView> widgets;
    WKContentRuleList* widget_rules = nil;
    bool widget_rules_asked = false;
    PreviewView preview;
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

bool web_scheme(NSURL* url) {
    NSString* scheme = url.scheme.lowercaseString;
    return [scheme isEqualToString:@"http"] || [scheme isEqualToString:@"https"];
}

// What the reader's own page may navigate to, popups included.
//
// A service's small apps rarely have an address. The shell fetches one and
// puts the result in a frame as srcdoc, a blob it made from the response, or
// a data document, so cancelling those schemes leaves the rail standing
// around an app that never runs. The loopback proof measured exactly that:
// none of the three frames produced a beacon under the old http-only line.
//
// A blob stays allowed in the main frame too, because the page that made it
// names its origin, an export preview is an ordinary use, and a download is
// still a download. Data is narrower: frames and downloads get it, while a
// top-frame data document doesn't replace the service with an addressless
// page in a pane that deliberately has no address bar. Files and other
// apps' addresses stay refused. Those aren't content a page made for
// itself, and they're the line the docs promise.
bool panel_navigation_allowed(WKNavigationAction* action) {
    NSURL* url = action.request.URL;
    if (url == nil) return false;
    if (web_scheme(url)) return true;
    const std::string absolute = string_of(url.absoluteString);
    if (absolute == "about:blank") return true;
    const bool subframe = action.targetFrame != nil && !action.targetFrame.mainFrame;
    if (absolute == "about:srcdoc") return subframe;
    NSString* scheme = url.scheme.lowercaseString;
    if ([scheme isEqualToString:@"blob"]) return true;
    if ([scheme isEqualToString:@"data"])
        return subframe || action.shouldPerformDownload;
    return false;
}

// Scheme, host and path. A sign-in callback carries its code in the query,
// and nothing that prints a mounted panel -- a proof command, a log line --
// gets to see it.
std::string redacted_url(NSURL* url) {
    if (url == nil || url.host == nil) return {};
    std::string out = string_of(url.scheme) + "://" + string_of(url.host);
    if (url.port != nil) out += ":" + std::to_string(url.port.intValue);
    const std::string path = string_of(url.path);
    return out + (path.empty() ? "/" : path);
}

Popup* popup_for(WKWebView* web) {
    for (Popup& popup : host().popups)
        if (popup.web == web) return &popup;
    return nullptr;
}

void close_popup(WKWebView* web) {
    auto& popups = host().popups;
    for (std::size_t i = 0; i < popups.size(); ++i) {
        if (popups[i].web != web) continue;
        [popups[i].web stopLoading];
        popups[i].web.navigationDelegate = nil;
        popups[i].web.UIDelegate = nil;
        [popups[i].panel orderOut:nil];
        popups[i].panel.delegate = nil;
        popups[i].panel.contentView = nil;
        popups.erase(popups.begin() + static_cast<long>(i));
        return;
    }
}

// Hiding a view doesn't resign first responder. Without this, opening the
// palette while a page holds the keyboard leaves every keystroke going
// into a page nobody can see, and the palette looks deaf.
void hand_keyboard_back(WKWebView* web) {
    NSWindow* window = web.window;
    if (window == nil) return;
    NSResponder* first = window.firstResponder;
    if ([first isKindOfClass:[NSView class]] &&
        ([(NSView*)first isDescendantOf:web] || first == web))
        [window makeFirstResponder:window.contentView];
}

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
    if (view.web == nil || view.mount.web_panel) return;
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


std::string hash_of(const std::string& s) {
    return std::to_string(std::hash<std::string>{}(s)) + "/" + std::to_string(s.size());
}

// Carry a widget's state to the loopback bridge that serves its chat, when
// there is one. Fire and forget on purpose: the local file is already
// written, and a bridge that isn't running shouldn't cost the reader a
// checklist or the frame a wait.
void post_widget_state(const WidgetView& view, const std::string& state_json) {
    const std::string& base = view.mount.base;
    if (base.rfind("http://127.0.0.1", 0) != 0 && base.rfind("http://localhost", 0) != 0)
        return;
    NSString* ident = [ns(view.mount.widget_id)
        stringByAddingPercentEncodingWithAllowedCharacters:
            NSCharacterSet.URLPathAllowedCharacterSet];
    NSURL* url = [NSURL URLWithString:
        [NSString stringWithFormat:@"%s/widgets/%@/state", base.c_str(), ident]];
    if (url == nil) return;
    NSMutableURLRequest* request = [NSMutableURLRequest requestWithURL:url];
    request.HTTPMethod = @"PUT";
    request.timeoutInterval = 5;
    [request setValue:@"application/json" forHTTPHeaderField:@"Content-Type"];
    const json state = json::parse(state_json, nullptr, false);
    const std::string body = json{{"state", state.is_object() ? state : json::object()},
                                  {"key", view.mount.key},
                                  {"base_version", view.mount.version}}.dump();
    request.HTTPBody = [NSData dataWithBytes:body.data() length:body.size()];
    [[[NSURLSession sharedSession] dataTaskWithRequest:request] resume];
}

void retire_widget(WidgetView& view) {
    if (view.web != nil) {
        hand_keyboard_back(view.web);
        [view.web stopLoading];
        view.web.navigationDelegate = nil;
        view.web.UIDelegate = nil;
    }
    [view.clip removeFromSuperview];
    view.clip = nil;
    view.web = nil;
}

}  // namespace
}  // namespace hanabi::plugins::native

@interface HanabiPluginDelegate : NSObject <WKNavigationDelegate, WKUIDelegate, WKDownloadDelegate,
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
    if ((view != nullptr && view->mount.web_panel) || popup_for(web) != nullptr) {
        // The reader's own page goes where its sign-in sends it, which the
        // proof measured at four other origins before the login form would
        // even render. The navigation helper holds the scheme line.
        if (panel_navigation_allowed(action)) {
            decisionHandler(action.shouldPerformDownload
                                ? WKNavigationActionPolicyDownload
                                : WKNavigationActionPolicyAllow);
        } else {
            decisionHandler(WKNavigationActionPolicyCancel);
        }
        return;
    }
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
    using namespace hanabi::plugins::native;
    View* view = [self viewFor:web];
    const bool panel = (view != nullptr && view->mount.web_panel) ||
                       popup_for(web) != nullptr;
    if (!panel) {
        (void)configuration;
        (void)features;
        const std::string url = string_of(action.request.URL.absoluteString);
        if (view != nullptr && granted(*view, "links.open") && url.rfind("https://", 0) == 0)
            host().actions.push_back({"open_external", view->mount.key, url});
        return nil;  // a plugin doesn't get to open windows of its own
    }
    if (!panel_navigation_allowed(action)) return nil;
    // The configuration WebKit hands over carries the opener and the same
    // data store, so it's used as it is. Building a fresh one here is how a
    // sign-in popup loses the session it just made.
    const CGFloat w = features.width != nil ? std::clamp(features.width.doubleValue, 360.0, 1100.0) : 720;
    const CGFloat h = features.height != nil ? std::clamp(features.height.doubleValue, 300.0, 900.0) : 640;
    WKWebView* child = [[WKWebView alloc] initWithFrame:NSMakeRect(0, 0, w, h)
                                          configuration:configuration];
    child.navigationDelegate = self;
    child.UIDelegate = self;
    child.allowsBackForwardNavigationGestures = YES;
    NSPanel* window = [[NSPanel alloc]
        initWithContentRect:NSMakeRect(0, 0, w, h)
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                            NSWindowStyleMaskResizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    window.title = view != nullptr ? ns(view->mount.name) : @"";
    window.delegate = self;
    window.releasedWhenClosed = NO;
    window.contentView = child;
    [window center];
    host().popups.push_back(
        {child, window, view != nullptr ? view->mount.key : popup_for(web)->key});
    [window makeKeyAndOrderFront:nil];
    return child;
}

- (void)webViewDidClose:(WKWebView*)web {
    hanabi::plugins::native::close_popup(web);
}

// A page that can't ask a question or take a file isn't a browser window,
// it's a picture of one. These are the ordinary sheets, and only a web
// panel or a popup it opened can raise one.
- (BOOL)mayPresent:(WKWebView*)web {
    using namespace hanabi::plugins::native;
    View* view = [self viewFor:web];
    return (view != nullptr && view->mount.web_panel) || popup_for(web) != nullptr;
}

- (void)webView:(WKWebView*)web
    runJavaScriptAlertPanelWithMessage:(NSString*)message
                      initiatedByFrame:(WKFrameInfo*)frame
                     completionHandler:(void (^)(void))completionHandler {
    (void)frame;
    if (![self mayPresent:web] || web.window == nil) { completionHandler(); return; }
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = message;
    [alert addButtonWithTitle:@"OK"];
    [alert beginSheetModalForWindow:web.window
                  completionHandler:^(NSModalResponse) { completionHandler(); }];
}

- (void)webView:(WKWebView*)web
    runJavaScriptConfirmPanelWithMessage:(NSString*)message
                        initiatedByFrame:(WKFrameInfo*)frame
                       completionHandler:(void (^)(BOOL))completionHandler {
    (void)frame;
    if (![self mayPresent:web] || web.window == nil) { completionHandler(NO); return; }
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = message;
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    [alert beginSheetModalForWindow:web.window
                  completionHandler:^(NSModalResponse answer) {
                    completionHandler(answer == NSAlertFirstButtonReturn);
                  }];
}

- (void)webView:(WKWebView*)web
    runOpenPanelWithParameters:(WKOpenPanelParameters*)parameters
              initiatedByFrame:(WKFrameInfo*)frame
             completionHandler:(void (^)(NSArray<NSURL*>*))completionHandler {
    (void)frame;
    if (![self mayPresent:web] || web.window == nil) { completionHandler(nil); return; }
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = parameters.allowsDirectories;
    panel.allowsMultipleSelection = parameters.allowsMultipleSelection;
    [panel beginSheetModalForWindow:web.window
                  completionHandler:^(NSModalResponse answer) {
                    completionHandler(answer == NSModalResponseOK ? panel.URLs : nil);
                  }];
}

- (void)webView:(WKWebView*)web
    decidePolicyForNavigationResponse:(WKNavigationResponse*)response
                      decisionHandler:(void (^)(WKNavigationResponsePolicy))decisionHandler {
    decisionHandler([self mayPresent:web] && !response.canShowMIMEType
                        ? WKNavigationResponsePolicyDownload
                        : WKNavigationResponsePolicyAllow);
}

- (void)webView:(WKWebView*)web navigationAction:(WKNavigationAction*)action
    didBecomeDownload:(WKDownload*)download {
    (void)web; (void)action;
    download.delegate = self;
}

- (void)webView:(WKWebView*)web navigationResponse:(WKNavigationResponse*)response
    didBecomeDownload:(WKDownload*)download {
    (void)web; (void)response;
    download.delegate = self;
}

- (void)download:(WKDownload*)download
    decideDestinationUsingResponse:(NSURLResponse*)response
                 suggestedFilename:(NSString*)filename
                 completionHandler:(void (^)(NSURL*))completionHandler {
    (void)download; (void)response;
    NSURL* downloads = [[NSFileManager defaultManager]
        URLsForDirectory:NSDownloadsDirectory inDomains:NSUserDomainMask].firstObject;
    if (downloads == nil || filename.length == 0) { completionHandler(nil); return; }
    // The page names the file, so it doesn't get to name a path.
    NSString* bare = filename.lastPathComponent;
    NSURL* destination = [downloads URLByAppendingPathComponent:bare];
    for (int n = 2; [[NSFileManager defaultManager] fileExistsAtPath:destination.path]; ++n) {
        NSString* stem = bare.stringByDeletingPathExtension;
        NSString* ext = bare.pathExtension;
        NSString* name = ext.length ? [NSString stringWithFormat:@"%@ %d.%@", stem, n, ext]
                                     : [NSString stringWithFormat:@"%@ %d", stem, n];
        destination = [downloads URLByAppendingPathComponent:name];
    }
    completionHandler(destination);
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
    for (auto& popup : host().popups)
        if (popup.panel == window) {
            close_popup(popup.web);
            return NO;  // already ordered out, and its delegates are gone
        }
    for (auto& view : host().views)
        if (view.panel == window) {
            host().pip_frame = window.frame;
            host().actions.push_back({"hide_pip", view.mount.key, {}});
        }
    return NO;  // the core owns the placement; its next frame removes the panel
}

@end

// A widget's scroll wheel belongs to the transcript. The card is exactly as
// tall as its content, so there's nothing to scroll inside it, and a web
// view that kept the gesture would trap the reader mid-chat.
@interface HanabiWidgetWebView : WKWebView
@end
@implementation HanabiWidgetWebView
- (void)scrollWheel:(NSEvent*)event {
    NSView* content = self.window.contentView;
    if (content != nil && content != self) [content scrollWheel:event];
    else [super scrollWheel:event];
}
@end

@interface HanabiWidgetDelegate : NSObject <WKNavigationDelegate, WKUIDelegate,
                                            WKScriptMessageHandlerWithReply>
@end

@implementation HanabiWidgetDelegate
- (hanabi::plugins::native::WidgetView*)viewFor:(WKWebView*)web {
    for (auto& view : hanabi::plugins::native::host().widgets)
        if (view.web == web) return &view;
    return nullptr;
}
- (void)userContentController:(WKUserContentController*)controller
      didReceiveScriptMessage:(WKScriptMessage*)message
                 replyHandler:(void (^)(id, NSString*))replyHandler {
    (void)controller;
    using namespace hanabi::plugins::native;
    WidgetView* view = [self viewFor:message.webView];
    if (view == nullptr || !message.frameInfo.mainFrame ||
        ![message.body isKindOfClass:[NSDictionary class]]) {
        replyHandler(nil, @"not a widget");
        return;
    }
    ++view->bridge_calls;
    NSDictionary* body = message.body;
    const std::string kind = string_of(body[@"kind"]);
    if (kind == "height") {
        hanabi::chat_widgets::report_height(
            view->mount.key, static_cast<float>([body[@"height"] doubleValue]));
    } else if (kind == "state" &&
               [body[@"state"] isKindOfClass:[NSDictionary class]]) {
        NSData* data = [NSJSONSerialization dataWithJSONObject:body[@"state"]
                                                        options:0 error:nil];
        if (data != nil) {
            const std::string state(static_cast<const char*>(data.bytes), data.length);
            if (hanabi::chat_widgets::save_state(view->mount.key,
                                                 view->mount.widget_id, state,
                                                 view->mount.version))
                post_widget_state(*view, state);
        }
    }
    replyHandler(@YES, nil);
}
- (void)webView:(WKWebView*)web
    decidePolicyForNavigationAction:(WKNavigationAction*)action
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
    using namespace hanabi::plugins::native;
    const std::string url = string_of(action.request.URL.absoluteString);
    const bool form = action.navigationType == WKNavigationTypeFormSubmitted ||
                      action.navigationType == WKNavigationTypeFormResubmitted;
    if (hanabi::chat_widgets::navigation_allowed(url, form)) {
        decisionHandler(WKNavigationActionPolicyAllow);
        return;
    }
    if (WidgetView* view = [self viewFor:web]) ++view->blocked;
    else if (host().preview.web == web) ++host().preview.blocked;
    decisionHandler(WKNavigationActionPolicyCancel);
}
- (WKWebView*)webView:(WKWebView*)web
    createWebViewWithConfiguration:(WKWebViewConfiguration*)configuration
               forNavigationAction:(WKNavigationAction*)action
                    windowFeatures:(WKWindowFeatures*)features {
    (void)configuration; (void)action; (void)features;
    using namespace hanabi::plugins::native;
    if (WidgetView* view = [self viewFor:web]) ++view->blocked;
    else if (host().preview.web == web) ++host().preview.blocked;
    return nil;  // a widget doesn't get windows
}
- (void)webView:(WKWebView*)web didFinishNavigation:(WKNavigation*)navigation {
    (void)navigation;
    if (hanabi::plugins::native::WidgetView* view = [self viewFor:web])
        view->loaded = true;
    else if (hanabi::plugins::native::host().preview.web == web)
        hanabi::plugins::native::host().preview.loaded = true;
}
@end

namespace hanabi::plugins::native {
namespace {

HanabiPluginDelegate* delegate() {
    static HanabiPluginDelegate* held = [[HanabiPluginDelegate alloc] init];
    return held;
}

// One cookie jar per panel id, derived rather than stored, so nothing has
// to remember an identifier anywhere and a panel keeps its login across
// launches. Keyed on the id and not the address: repointing a panel at
// another page shouldn't hand that page the first one's cookies, and the
// reader who edits a link hasn't asked to sign in again either. Changing
// the salt signs everybody out.
WKWebsiteDataStore* panel_data_store(const std::string& id) {
    if (@available(macOS 14.0, *)) {
        const std::string seed = "hanabi-web-panel:" + id;
        unsigned char digest[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256(seed.data(), static_cast<CC_LONG>(seed.size()), digest);
        digest[6] = static_cast<unsigned char>((digest[6] & 0x0f) | 0x50);
        digest[8] = static_cast<unsigned char>((digest[8] & 0x3f) | 0x80);
        NSUUID* identifier = [[NSUUID alloc] initWithUUIDBytes:digest];
        return [WKWebsiteDataStore dataStoreForIdentifier:identifier];
    }
    // Before macOS 14 there is one persistent store or none. A login that
    // shares a jar still beats a login that doesn't survive the afternoon.
    return [WKWebsiteDataStore defaultDataStore];
}

WKWebView* make_web_view(const Mount& mount) {
    WKWebViewConfiguration* config = [[WKWebViewConfiguration alloc] init];
    if (mount.web_panel) {
        config.websiteDataStore = panel_data_store(mount.plugin_id);
        config.preferences.javaScriptCanOpenWindowsAutomatically = YES;
        // No user content controller of ours. The page sees a stock WebKit
        // and nothing else, which is the entire security story here.
        WKWebView* web = [[WKWebView alloc] initWithFrame:NSZeroRect configuration:config];
        web.navigationDelegate = delegate();
        web.UIDelegate = delegate();
        web.allowsBackForwardNavigationGestures = YES;
        [web setAccessibilityLabel:ns(mount.name)];
        NSURL* url = [NSURL URLWithString:ns(mount.entry_url)];
        if (url != nil) [web loadRequest:[NSURLRequest requestWithURL:url]];
        return web;
    }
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
    // A popup whose panel just closed has no opener left to come back to.
    for (std::size_t i = host().popups.size(); i > 0; --i)
        if (host().popups[i - 1].key == view.mount.key)
            close_popup(host().popups[i - 1].web);
    hand_keyboard_back(view.web);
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
           a.placement == b.placement && a.permissions == b.permissions &&
           a.web_panel == b.web_panel && a.plugin_id == b.plugin_id;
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
            const bool hidden = !visible || mount.w <= 0 || mount.h <= 0;
            if (hidden && !view->web.hidden) hand_keyboard_back(view->web);
            view->web.hidden = hidden;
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
        m.plugin_id = view.mount.plugin_id;
        m.placement = st::placement_id(view.mount.placement);
        m.url = view.mount.web_panel ? redacted_url(view.web.URL)
                                     : string_of(view.web.URL.absoluteString);
        if (m.url.empty() && !view.mount.web_panel) m.url = view.mount.entry_url;
        if (m.url.empty()) m.url = redacted_url([NSURL URLWithString:ns(view.mount.entry_url)]);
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
        m.web_panel = view.mount.web_panel;
        m.can_back = view.web.canGoBack;
        m.can_forward = view.web.canGoForward;
        out.push_back(std::move(m));
    }
    return out;
}

bool evaluate(const std::string& placement, const std::string& script) {
    for (View& view : host().views)
        if (!view.mount.web_panel &&
            placement == st::placement_id(view.mount.placement)) {
            [view.web evaluateJavaScript:ns(script) completionHandler:nil];
            return true;
        }
    return false;
}

void command(const std::string& key, const std::string& what) {
    for (View& view : host().views) {
        if (view.mount.key != key || !view.mount.web_panel || view.web == nil) continue;
        if (what == "back") {
            if (view.web.canGoBack) [view.web goBack];
        } else if (what == "forward") {
            if (view.web.canGoForward) [view.web goForward];
        } else if (what == "reload") {
            [view.web reload];
        } else if (what == "home") {
            // The address the reader configured. A sign-in that stranded
            // them somewhere odd shouldn't cost them an edit to a file.
            NSURL* url = [NSURL URLWithString:ns(view.mount.entry_url)];
            if (url != nil) [view.web loadRequest:[NSURLRequest requestWithURL:url]];
        }
        return;
    }
}


namespace {
HanabiWidgetDelegate* widget_delegate() {
    static HanabiWidgetDelegate* held = [[HanabiWidgetDelegate alloc] init];
    return held;
}

WKWebView* make_widget_view(const hanabi::chat_widgets::Mount& mount) {
    WKWebViewConfiguration* config = [[WKWebViewConfiguration alloc] init];
    // Non-persistent, per widget: no cookies, no cache, no local storage
    // that outlives the view or reaches another widget. What persists is
    // the state the bridge saves by name, and nothing else.
    config.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
    config.preferences.javaScriptCanOpenWindowsAutomatically = NO;
    if (@available(macOS 11.0, *))
        config.defaultWebpagePreferences.allowsContentJavaScript = YES;
    WKUserContentController* content = [[WKUserContentController alloc] init];
    if (host().widget_rules != nil) [content addContentRuleList:host().widget_rules];
    [content addUserScript:[[WKUserScript alloc]
        initWithSource:ns(hanabi::chat_widgets::bridge_script(mount.state_json))
         injectionTime:WKUserScriptInjectionTimeAtDocumentStart
      forMainFrameOnly:YES]];
    [content addScriptMessageHandlerWithReply:widget_delegate()
                                 contentWorld:WKContentWorld.pageWorld
                                         name:@"hanabiWidget"];
    config.userContentController = content;
    WKWebView* web = [[HanabiWidgetWebView alloc] initWithFrame:NSZeroRect
                                                   configuration:config];
    web.navigationDelegate = widget_delegate();
    web.UIDelegate = widget_delegate();
    web.allowsBackForwardNavigationGestures = NO;
    [web setAccessibilityLabel:ns(mount.title)];
    // The card under it is the surface, so a widget that paints no
    // background of its own shouldn't bring a white rectangle to a dark chat.
    @try { [web setValue:@NO forKey:@"drawsBackground"]; } @catch (NSException*) {}
    std::string html = mount.html;
    const std::string lower = hanabi::chat_widgets::lowered(html.substr(0, 512));
    if (lower.find("<html") == std::string::npos &&
        lower.find("<!doctype") == std::string::npos)
        html = "<!doctype html><html><head><meta charset=utf-8>"
               "<meta name=viewport content='width=device-width,initial-scale=1'>"
               "<style>html{color-scheme:dark light}body{margin:0;"
               "font:13px -apple-system,system-ui,sans-serif;color:inherit;"
               "background:transparent}</style></head><body>" + html +
               "</body></html>";
    [web loadHTMLString:ns(html) baseURL:[NSURL URLWithString:@"about:blank"]];
    return web;
}
}  // namespace

namespace {
// The rule list compiles once, off the frame. Until it lands neither a
// widget nor a preview is created at all, because a view created without
// it would have had the network for its first moments, which is when it
// matters.
bool rules_ready() {
    Host& h = host();
    if (h.widget_rules != nil) return true;
    if (!h.widget_rules_asked) {
        h.widget_rules_asked = true;
        [[WKContentRuleListStore defaultStore]
            compileContentRuleListForIdentifier:@"hanabi-chat-widgets"
                            encodedContentRuleList:
                                ns(hanabi::chat_widgets::content_rules())
                               completionHandler:^(WKContentRuleList* list,
                                                   NSError* error) {
                                 (void)error;
                                 host().widget_rules = list;
                                 hanabi::chat_widgets::heights_dirty() = true;
                               }];
    }
    return false;
}

void retire_preview() {
    PreviewView& view = host().preview;
    if (view.web != nil) {
        hand_keyboard_back(view.web);
        [view.web stopLoading];
        view.web.navigationDelegate = nil;
        view.web.UIDelegate = nil;
        [view.web removeFromSuperview];
    }
    view = PreviewView{};
}

WKWebView* make_preview_view(const HtmlPreview& mount) {
    WKWebViewConfiguration* config = [[WKWebViewConfiguration alloc] init];
    config.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
    config.preferences.javaScriptCanOpenWindowsAutomatically = NO;
    // No script, and no bridge to miss it through: there is no user script
    // and no message handler in this configuration at all.
    if (@available(macOS 11.0, *))
        config.defaultWebpagePreferences.allowsContentJavaScript = NO;
    WKUserContentController* content = [[WKUserContentController alloc] init];
    if (host().widget_rules != nil) [content addContentRuleList:host().widget_rules];
    config.userContentController = content;
    WKWebView* web = [[WKWebView alloc] initWithFrame:NSZeroRect configuration:config];
    web.navigationDelegate = widget_delegate();
    web.UIDelegate = widget_delegate();
    web.allowsBackForwardNavigationGestures = NO;
    [web setAccessibilityLabel:ns(mount.title)];
    // A bare SVG or a fragment still needs a document around it, and a
    // page that never named a background expects the usual one.
    std::string html = mount.html ? *mount.html : std::string();
    const std::string lower = hanabi::chat_widgets::lowered(html.substr(0, 512));
    if (lower.find("<html") == std::string::npos &&
        lower.find("<!doctype") == std::string::npos)
        html = "<!doctype html><html><head><meta charset=utf-8>"
               "<meta name=viewport content='width=device-width,initial-scale=1'>"
               "<style>body{margin:16px;font:14px -apple-system,system-ui,sans-serif;"
               "background:#fff;color:#111}svg{max-width:100%;height:auto}</style>"
               "</head><body>" + html + "</body></html>";
    [web loadHTMLString:ns(html) baseURL:[NSURL URLWithString:@"about:blank"]];
    return web;
}
}  // namespace

void sync_html_preview(const std::optional<HtmlPreview>& preview, float viewport_w,
                       float viewport_h) {
    Host& h = host();
    if (!preview || preview->w <= 0 || preview->h <= 0) {
        if (h.preview.web != nil) retire_preview();
        return;
    }
    NSWindow* main = main_window();
    if (main == nil) {
        if (h.preview.web != nil) retire_preview();
        return;
    }
    if (!rules_ready()) return;
    PreviewView& view = h.preview;
    if (view.web != nil && (view.mount.key != preview->key ||
                            view.mount.html != preview->html))
        retire_preview();
    if (view.web == nil) {
        view.mount = *preview;
        view.web = make_preview_view(*preview);
        [[main contentView] addSubview:view.web];
    }
    view.mount = *preview;
    const NSRect bounds = [[main contentView] bounds];
    const double sx = viewport_w > 0 ? bounds.size.width / viewport_w : 1.0;
    const double sy = viewport_h > 0 ? bounds.size.height / viewport_h : 1.0;
    const NSRect frame = NSMakeRect(preview->x * sx,
                                    bounds.size.height - (preview->y + preview->h) * sy,
                                    preview->w * sx, preview->h * sy);
    if (!NSEqualRects(frame, view.web.frame)) view.web.frame = frame;
    view.web.hidden = NO;
    if (view.web.superview != [main contentView])
        [[main contentView] addSubview:view.web];
    // Bring it over the transcript's own pages. A preview is the surface
    // the reader opened; a widget behind its card shouldn't paint through.
    [[main contentView] addSubview:view.web positioned:NSWindowAbove relativeTo:nil];
    // Find, once per query and once per step. WebKit highlights and scrolls
    // itself, which is the whole reason the page doesn't need a script.
    if (@available(macOS 11.0, *)) {
        if (view.loaded) {
        if (preview->find != view.find_sent ||
            preview->find_serial != view.find_serial_sent) {
            const bool stepped = preview->find == view.find_sent;
            view.find_sent = preview->find;
            view.find_serial_sent = preview->find_serial;
            view.find_found = false;
            if (!preview->find.empty()) {
                WKFindConfiguration* find = [[WKFindConfiguration alloc] init];
                find.caseSensitive = NO;
                find.wraps = YES;
                find.backwards = stepped && preview->find_backwards;
                WKWebView* web = view.web;
                [web findString:ns(preview->find)
                    withConfiguration:find
                    completionHandler:^(WKFindResult* result) {
                      if (host().preview.web == web)
                          host().preview.find_found = result.matchFound;
                    }];
            }
        }
        }
    }
}

HtmlPreviewState html_preview_state() {
    HtmlPreviewState out;
    const PreviewView& view = host().preview;
    out.mounted = view.web != nil;
    out.loaded = view.loaded;
    out.visible = view.web != nil && !view.web.hidden;
    out.find_found = view.find_found;
    out.blocked = view.blocked;
    const NSRect f = view.web != nil ? view.web.frame : NSZeroRect;
    out.x = f.origin.x; out.y = f.origin.y; out.w = f.size.width; out.h = f.size.height;
    return out;
}

void sync_widgets(const std::vector<hanabi::chat_widgets::Mount>& mounts,
                  float viewport_w, float viewport_h, bool visible) {
    Host& h = host();
    if (mounts.empty() && h.widgets.empty()) return;
    NSWindow* main = main_window();
    if (main == nil) {
        for (WidgetView& view : h.widgets) retire_widget(view);
        h.widgets.clear();
        return;
    }
    if (!mounts.empty() && !rules_ready()) return;
    // Rows the transcript stopped asking for -- scrolled far away, another
    // chat, another tab -- give their processes back. State is already on
    // disk, so coming back repaints the widget as the reader left it.
    for (WidgetView& view : h.widgets)
        if (std::none_of(mounts.begin(), mounts.end(), [&](const auto& m) {
                return m.key == view.mount.key && hash_of(m.html) == view.html_hash;
            }))
            retire_widget(view);
    std::erase_if(h.widgets, [](const WidgetView& v) { return v.web == nil; });

    const NSRect bounds = [[main contentView] bounds];
    const double sx = viewport_w > 0 ? bounds.size.width / viewport_w : 1.0;
    const double sy = viewport_h > 0 ? bounds.size.height / viewport_h : 1.0;
    for (const auto& mount : mounts) {
        WidgetView* view = nullptr;
        for (WidgetView& held : h.widgets)
            if (held.mount.key == mount.key) view = &held;
        if (view == nullptr) {
            h.widgets.push_back({});
            view = &h.widgets.back();
            view->mount = mount;
            view->html_hash = hash_of(mount.html);
            view->clip = [[NSView alloc] initWithFrame:NSZeroRect];
            view->clip.wantsLayer = YES;
            view->clip.layer.masksToBounds = YES;
            view->web = make_widget_view(mount);
            [view->clip addSubview:view->web];
            [[main contentView] addSubview:view->clip];
        }
        const std::string state = view->mount.state_json;
        view->mount = mount;
        view->mount.state_json = state;  // the page owns it now
        // Content points are top-left; AppKit's are bottom-left. The clip
        // view is the part of the row the transcript actually shows, and
        // the web view sits inside it at the row's own offset, so a card
        // half under the composer is half a card rather than a card drawn
        // over the composer. Scrolling only ever moves these two frames.
        const float x0 = std::max(mount.x, mount.clip_x);
        const float y0 = std::max(mount.y, mount.clip_y);
        const float x1 = std::min(mount.x + mount.w, mount.clip_x + mount.clip_w);
        const float y1 = std::min(mount.y + mount.h, mount.clip_y + mount.clip_h);
        const bool shown = visible && x1 > x0 && y1 > y0 && mount.w > 0 && mount.h > 0;
        if (!shown) {
            if (!view->clip.hidden) hand_keyboard_back(view->web);
            view->clip.hidden = YES;
            continue;
        }
        view->clip.hidden = NO;
        const NSRect clip = NSMakeRect(x0 * sx, bounds.size.height - y1 * sy,
                                       (x1 - x0) * sx, (y1 - y0) * sy);
        if (!NSEqualRects(clip, view->clip.frame)) view->clip.frame = clip;
        // Inside the clip, bottom-left again: the web view's top is the
        // row's top, which may stand above the clip's top.
        const NSRect frame = NSMakeRect((mount.x - x0) * sx,
                                        (y1 - (mount.y + mount.h)) * sy,
                                        mount.w * sx, mount.h * sy);
        if (!NSEqualRects(frame, view->web.frame)) view->web.frame = frame;
        if (view->clip.superview != [main contentView])
            [[main contentView] addSubview:view->clip];
    }
}

std::vector<WidgetMounted> widgets_mounted() {
    std::vector<WidgetMounted> out;
    for (const WidgetView& view : host().widgets) {
        WidgetMounted m;
        m.key = view.mount.key;
        m.widget_id = view.mount.widget_id;
        m.loaded = view.loaded;
        m.visible = view.clip != nil && !view.clip.hidden;
        m.bridge_calls = view.bridge_calls;
        m.blocked = view.blocked;
        const NSRect f = view.clip != nil ? view.clip.frame : NSZeroRect;
        m.x = f.origin.x; m.y = f.origin.y; m.w = f.size.width; m.h = f.size.height;
        out.push_back(m);
    }
    return out;
}

bool widget_evaluate(const std::string& widget_id, const std::string& script) {
    for (WidgetView& view : host().widgets)
        if (view.web != nil && (view.mount.widget_id == widget_id || widget_id == "any")) {
            [view.web evaluateJavaScript:ns(script) completionHandler:nil];
            return true;
        }
    return false;
}

}  // namespace hanabi::plugins::native

// The pointer-edge monitor in sokol_impl.mm and the pinch bridge ask this
// before they latch anything. An extern "C" seam keeps the store contract
// and its JSON out of the file that compiles Sokol. Coordinates are window
// base points, the spelling an NSEvent already carries.
//
// Only a view standing in the main window can answer. A background tab is
// hidden at zero size, so no point is inside it. A popup isn't in this list
// at all, and a picture in picture panel has a window number of its own.
namespace {
hanabi::plugins::native::View* web_view_at(long window_number, double x,
                                            double y) {
    using namespace hanabi::plugins::native;
    // Last mount first: pages mount after plugin placements, so the view a
    // stale frame during a divider drag left under another one shouldn't
    // claim a press the reader aimed at the page on top.
    for (auto it = host().views.rbegin(); it != host().views.rend(); ++it) {
        View& view = *it;
        if (view.web == nil || view.web.hidden || view.web.window == nil) continue;
        if (static_cast<long>(view.web.window.windowNumber) != window_number) continue;
        const NSRect frame = [view.web.superview convertRect:view.web.frame toView:nil];
        if (NSPointInRect(NSMakePoint(x, y), frame)) return &view;
    }
    return nullptr;
}
}  // namespace

namespace {
bool widget_at(long window_number, double x, double y) {
    using namespace hanabi::plugins::native;
    if (host().preview.web != nil && !host().preview.web.hidden &&
        host().preview.web.window != nil &&
        static_cast<long>(host().preview.web.window.windowNumber) == window_number) {
        const NSRect frame = [host().preview.web.superview
            convertRect:host().preview.web.frame toView:nil];
        if (NSPointInRect(NSMakePoint(x, y), frame)) return true;
    }
    for (auto& view : host().widgets) {
        if (view.clip == nil || view.clip.hidden || view.clip.window == nil) continue;
        if (static_cast<long>(view.clip.window.windowNumber) != window_number) continue;
        const NSRect frame = [view.clip.superview convertRect:view.clip.frame toView:nil];
        if (NSPointInRect(NSMakePoint(x, y), frame)) return true;
    }
    return false;
}
}  // namespace

extern "C" int hanabi_web_view_at(long window_number, double x, double y) {
    return web_view_at(window_number, x, y) != nullptr ||
                   widget_at(window_number, x, y)
               ? 1 : 0;
}

// A press, rather than a question. The monitor still hands the event to
// AppKit untouched -- the page takes the click and keeps the keyboard --
// and this only queues which mount it landed in, so the core can move pane
// focus to the pane that hosts it. A plugin placement isn't a pane, so it
// claims the press without queueing anything.
extern "C" int hanabi_web_view_press(long window_number, double x, double y) {
    using namespace hanabi::plugins::native;
    View* view = web_view_at(window_number, x, y);
    if (view == nullptr) return widget_at(window_number, x, y) ? 1 : 0;
    if (view->mount.web_panel && view->panel == nil)
        host().actions.push_back({"web_panel_press", view->mount.key, ""});
    return 1;
}
