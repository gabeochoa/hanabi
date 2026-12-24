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

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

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
};

struct Context {
    std::string thread_id;
    std::string thread_title;
    bool dark = true;
    std::vector<std::pair<std::string, std::string>> colors;  // CSS name to #rrggbb
    bool operator==(const Context&) const = default;
};

// Something a plugin asked the app itself to do. The frame loop drains these,
// because the composer, the toast and the clipboard belong to the core.
struct Action {
    std::string kind;  // toast, composer_insert, clipboard_write, open_external, hide_pip
    std::string key;
    std::string text;
};

struct Mounted {
    std::string key;
    std::string placement;
    std::string url;
    std::string error;
    bool loaded = false;
    bool visible = false;
    std::uint64_t bridge_calls = 0;
    long window_number = 0;
    double x = 0, y = 0, w = 0, h = 0;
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
bool evaluate(const std::string& placement, const std::string& script);

}  // namespace hanabi::plugins::native
