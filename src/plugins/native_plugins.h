#pragma once

// The native half of the plugin host: one web view per mounted placement,
// and the bridge a plugin page talks through.
//
// The core decides what should exist and where; this seam makes AppKit match
// it. Sidebar and panel views are subviews of the main window in exactly the
// rects the layout carved, and picture in picture is a small floating panel
// because that is the only honest meaning the words have on a desktop. No
// plugin code runs in this process, no plugin sees another's storage, and a
// page can ask for nothing its consent page didn't name.
//
// A web panel rides the same host and shares none of that contract. It's a
// page the reader named in their own local file, so it keeps its login
// between launches, follows redirects wherever they lead, and opens the
// popups a sign-in expects. What it never gets is the bridge: no injected
// script, no message handler, no context, and nothing in this program
// evaluates a script in it. The two kinds differ in exactly the places a
// consented plugin and somebody's own browser window should differ, and
// `web_panel` on the mount is how every one of those places tells.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../api/chat_widgets.h"
#include "../api/store_wire.h"

namespace hanabi::plugins::native {

struct Mount {
    std::string key;
    std::string plugin_id;
    std::string name;
    std::string version;
    std::string entry_url;
    api::store::Placement placement = api::store::Placement::Panel;
    std::vector<std::string> permissions;  // the consented grant, not the manifest's ask
    float x = 0, y = 0, w = 0, h = 0;     // content points; picture in picture ignores them
    bool web_panel = false;                // the reader's page, not a plugin
};

struct Context {
    std::string thread_id;
    std::string thread_title;
    bool dark = true;
    std::vector<std::pair<std::string, std::string>> colors;  // CSS name to #rrggbb
    bool operator==(const Context&) const = default;
};

// Something a page asked the app itself to do. The frame loop drains these,
// because the composer, the toast and the clipboard belong to the core. A
// configured page has no bridge to ask through, so the one action it can
// produce is the host's own note that a press landed in it, by mount key
// and with nothing about the page attached.
struct Action {
    std::string kind;  // toast, composer_insert, clipboard_write, open_external,
                       // hide_pip, web_panel_press
    std::string key;
    std::string text;
};

struct Mounted {
    std::string key;
    // The plugin, or the configured panel whose data store a page shares.
    // A proof that counts a panel's pages needs it, since the key names a
    // tab and several tabs belong to one panel.
    std::string plugin_id;
    std::string placement;
    std::string url;
    std::string error;
    bool loaded = false;
    bool visible = false;
    std::uint64_t bridge_calls = 0;
    long window_number = 0;
    double x = 0, y = 0, w = 0, h = 0;
    bool web_panel = false;
    bool can_back = false;
    bool can_forward = false;
};

// Make the native views match `mounts`. Cheap when nothing moved: identities
// and rects are compared before AppKit is touched, and a context reaches a
// page only when it changed. `visible` is false while a modal surface owns
// the window, since a subview would otherwise sit over the app's own palette.
void sync(const std::vector<Mount>& mounts, float viewport_w, float viewport_h,
          const Context& context, bool visible);
std::vector<Action> take_actions();
std::vector<Mounted> mounted();
// Run a script in one placement's page. The scripted windowed proof uses it
// to press the sample plugin's own Save button; nothing in the app does.
// Plugins only, by construction: a web panel is somebody's signed-in page,
// and a proof command that could run a script in it would be a worse bug
// than the one it was proving.
bool evaluate(const std::string& placement, const std::string& script);
// The web panel header's buttons: "back", "forward", "reload" or "home",
// addressed by mount key. A plugin mount ignores them, because a plugin's
// navigation belongs to its consent page.
void command(const std::string& key, const std::string& what);

// Inline HTML widgets from the transcript, in the rects the transcript
// carved for them. These are not plugins and share none of their contract:
// a widget is content an assistant wrote, so it gets no network, no cookies,
// no files and no bridge beyond its own state and its own height. One web
// view per widget per chat, kept while its row is anywhere near the window
// and retired when the transcript stops asking for it, so scrolling a long
// chat can't accumulate processes.
struct WidgetMounted {
    std::string key;
    std::string widget_id;
    bool loaded = false;
    bool visible = false;
    std::uint64_t bridge_calls = 0;
    std::uint64_t blocked = 0;  // navigations and forms the sandbox refused
    double x = 0, y = 0, w = 0, h = 0;
};
void sync_widgets(const std::vector<hanabi::chat_widgets::Mount>& mounts,
                  float viewport_w, float viewport_h, bool visible);
std::vector<WidgetMounted> widgets_mounted();
// The scripted windowed proof pokes a widget's own buttons through this;
// nothing in the app does.
bool widget_evaluate(const std::string& widget_id, const std::string& script);

// One HTML or SVG file, previewed. This is stricter than a widget on
// purpose: a widget's script is the feature, and a file an assistant wrote
// has no such claim. The page view runs no script at all, carries no bridge
// or message handler, keeps no storage, loads nothing over any network or
// file scheme, and can't navigate, submit a form or open a window. What
// draws is the markup and the styles inside it, with pictures only where
// the file embedded them itself. Find highlights through WebKit's own
// finder, so counting a match never needs the page's cooperation.
struct HtmlPreview {
    std::string key;
    std::string title;
    // Shared, because the viewer syncs every frame and a page may be
    // four megabytes. Copying it sixty times a second isn't a preview.
    std::shared_ptr<const std::string> html;
    std::string find;
    std::uint64_t find_serial = 0;  // moves once per Previous or Next
    bool find_backwards = false;
    float x = 0, y = 0, w = 0, h = 0;
};
struct HtmlPreviewState {
    bool mounted = false;
    bool loaded = false;
    bool visible = false;
    bool find_found = false;
    std::uint64_t blocked = 0;
    double x = 0, y = 0, w = 0, h = 0;
};
void sync_html_preview(const std::optional<HtmlPreview>& preview, float viewport_w,
                       float viewport_h);
HtmlPreviewState html_preview_state();

}  // namespace hanabi::plugins::native
