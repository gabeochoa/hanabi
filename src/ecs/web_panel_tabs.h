#pragma once

// A configured page as an ordinary tab.
//
// The layout document already held everything a page needed: a Browser
// surface with a payload, drawn in a pane, a split or a Multiplex cell,
// persisted and restored with no code of its own. What was missing was the
// one place that turns that payload back into a panel, a link, a title and
// an address, so the sidebar, the tab strip, the pane body, the mount pass
// and the launch doors couldn't disagree about what a tab is.
//
// The rules that matter are all here. The address comes from the local file
// every time, never from the layout. A tab whose panel or link left the
// file stays in the layout and says so, the way a Space that left the list
// does. And another copy is another payload, never a second panel for one
// id, because duplicates are a document-wide setting with conversation
// semantics attached and several bridges still assume one node per id.

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../core/web_panel_payload.h"
#include "components.h"

namespace ecs::model {

// The navigation row under the tab strip. The shell leaves this much room
// when it records a host and the pane draws into it, so the two can't drift.
inline constexpr float kWebPanelNavH = 30.0f;

[[nodiscard]] inline bool is_web_panel_tab(std::string_view id) {
    return surface_of(id) == Surface::Browser;
}

[[nodiscard]] inline std::optional<hanabi::web_panel::Payload> web_payload_of(
    std::string_view id) {
    const auto ref = surface_ref_of(id);
    if (!ref || ref->surface != Surface::Browser) return std::nullopt;
    return hanabi::web_panel::parse_payload(ref->payload);
}

[[nodiscard]] inline std::string web_tab_id(
    const hanabi::web_panel::Payload& payload) {
    const auto encoded = hanabi::web_panel::encode_payload(payload);
    return encoded ? surface_tab_id(Surface::Browser, *encoded) : std::string();
}

// Where a panel's own doors land: its first link when it has links, because
// that's the first sidebar row and a command that opened a tab no row names
// would leave the reader with two copies of the front page.
[[nodiscard]] inline std::string web_entrance_tab_id(const api::WebPanel& panel) {
    hanabi::web_panel::Payload payload;
    payload.panel = panel.id;
    if (!panel.links.empty()) payload.link = panel.links.front().id;
    return web_tab_id(payload);
}

// One native view per tab, keyed by the tab itself. The host's identity is
// the whole mount tuple, so two tabs of one panel keyed by the panel would
// collapse into one view and the second rect would win. `plugin_id` on the
// mount stays the panel, which is what shares the login across them.
[[nodiscard]] inline std::string web_mount_key(std::string_view tabId) {
    return "web:" + std::string(tabId);
}

// A name a script can click. Panel and link ids are already plain; a copied
// path isn't, and two paths that differ only in punctuation shouldn't share
// a button, so that form carries a short hash of the path instead.
[[nodiscard]] inline std::string web_debug_slug(
    const hanabi::web_panel::Payload& payload) {
    std::string out = payload.panel;
    if (!payload.link.empty()) out += "_" + payload.link;
    if (!payload.path.empty()) {
        std::uint32_t hash = 2166136261u;
        for (const unsigned char c : payload.path) {
            hash ^= c;
            hash *= 16777619u;
        }
        static constexpr std::string_view kHex = "0123456789abcdef";
        out += "_page_";
        for (int shift = 28; shift >= 0; shift -= 4)
            out.push_back(kHex[(hash >> shift) & 0xF]);
    }
    if (payload.instance > 1) out += "_" + std::to_string(payload.instance);
    return out;
}

struct WebPanelTab {
    enum class State { Ready, MissingPanel, MissingLink, Unreadable };

    State state = State::Unreadable;
    std::optional<hanabi::web_panel::Payload> payload;
    const api::WebPanel* panel = nullptr;
    const api::WebPanelLink* link = nullptr;
    std::string entryUrl;  // empty unless this tab can mount
    std::string title = "Browser";

    [[nodiscard]] bool ready() const { return state == State::Ready; }
};

[[nodiscard]] inline WebPanelTab resolve_web_panel_tab(
    const api::BackendSettings& settings, std::string_view tabId) {
    WebPanelTab out;
    out.payload = web_payload_of(tabId);
    if (!out.payload) return out;
    out.panel = settings.web_panel(out.payload->panel);
    if (out.panel == nullptr) {
        out.state = WebPanelTab::State::MissingPanel;
        return out;
    }
    if (!out.payload->link.empty()) {
        out.link = out.panel->link(out.payload->link);
        if (out.link == nullptr) out.state = WebPanelTab::State::MissingLink;
    }
    // The chip names the service and then the page the reader picked. A
    // copied page has no configured name, and its path isn't one, so it
    // takes the panel's name and its number.
    out.title = out.panel->name;
    if (out.link != nullptr) out.title += " " + out.link->name;
    if (out.payload->instance > 1)
        out.title += " (" + std::to_string(out.payload->instance) + ")";
    if (out.state == WebPanelTab::State::MissingLink) return out;
    if (!out.payload->path.empty())
        out.entryUrl =
            hanabi::web_panel::entry_url(out.panel->url, out.payload->path).value_or("");
    else if (out.link != nullptr)
        out.entryUrl =
            hanabi::web_panel::entry_url(out.panel->url, out.link->path).value_or("");
    else
        out.entryUrl = out.panel->url;
    // The parser kept the panel's address honest and the payload kept the
    // path same-origin, so an empty entry here means one of them changed
    // under us. Say the panel isn't readable rather than mounting nothing.
    if (out.entryUrl.empty()) {
        out.state = WebPanelTab::State::Unreadable;
        return out;
    }
    out.state = WebPanelTab::State::Ready;
    return out;
}

// --- The document's Browser tabs ------------------------------------------
// Every window, in reading order, each id once. Closed entries aren't here:
// a closed page's processes go away, and reopening it reloads it. An
// imported document that allows duplicate items may put one Browser tab in
// two panes; one native view can't be in both, so the first visible host
// takes it and the other pane keeps its placeholder.

[[nodiscard]] inline std::vector<std::string> browser_tab_ids(
    const LayoutDocument& doc) {
    std::vector<std::string> out;
    for (const LayoutWindow& window : doc.windows)
        for (const LayoutNode* node :
             layout_nodes_of(window.root, LayoutNode::Kind::Panel))
            if (is_web_panel_tab(node->item) &&
                std::find(out.begin(), out.end(), node->item) == out.end())
                out.push_back(node->item);
    return out;
}

[[nodiscard]] inline std::vector<hanabi::web_panel::Payload> open_web_payloads(
    const LayoutDocument& doc) {
    std::vector<hanabi::web_panel::Payload> out;
    for (const std::string& id : browser_tab_ids(doc))
        if (const auto payload = web_payload_of(id)) out.push_back(*payload);
    return out;
}

// Another copy of a page, as a tab id nobody is holding.
[[nodiscard]] inline std::string fresh_web_tab_id(
    const LayoutDocument& doc, const hanabi::web_panel::Payload& base) {
    const auto fresh =
        hanabi::web_panel::fresh_instance(base, open_web_payloads(doc));
    return fresh ? web_tab_id(*fresh) : std::string();
}

// The page a copy should open. Still on the page its tab opened, it copies
// that tab, name and all. Somewhere else on the panel's own origin -- a
// thread the reader followed a link to -- it copies that path. On another
// origin, or with no view to ask because nothing has loaded yet, it falls
// back to the configured page rather than following a sign-in somewhere.
[[nodiscard]] inline hanabi::web_panel::Payload web_copy_base(
    const WebPanelTab& tab, std::string_view currentUrl) {
    hanabi::web_panel::Payload base = tab.payload.value_or(hanabi::web_panel::Payload{});
    base.instance = 1;
    if (tab.panel == nullptr || currentUrl.empty()) return base;
    const auto current = hanabi::web_panel::same_origin_path(tab.panel->url, currentUrl);
    if (!current) return base;
    const std::string opened = !base.path.empty() ? base.path
                               : tab.link != nullptr ? tab.link->path
                                                     : hanabi::web_panel::path_of(tab.panel->url);
    if (*current == opened) return base;
    hanabi::web_panel::Payload copied;
    copied.panel = base.panel;
    copied.path = *current;
    return copied;
}

// --- The doors -------------------------------------------------------------
// A board's manners, because a page is a board with a login: the tab opens
// or takes the focus where it already lives, and the sidebar selection
// stays exactly where it was.

inline void request_open_web_tab(AppComponent& app, const std::string& tabId) {
    if (tabId.empty()) return;
    app.requestOpenTab = tabId;
    app.requestOpenTabKeep = true;
    app.view = SmartView::Chat;
}

// Another copy, in a pane of its own beside the focused one. The split door
// refuses an id that's already in the document, which is why the copy is a
// fresh payload and not the tab the reader is looking at.
inline bool request_web_copy_in_split(AppComponent& app,
                                      const hanabi::web_panel::Payload& base) {
    const std::string tabId = fresh_web_tab_id(app.layoutDocument, base);
    if (tabId.empty()) return false;
    app.requestSplitOpen = tabId;
    app.requestSplitOpenKeepsFocus = false;
    app.view = SmartView::Chat;
    return true;
}

}  // namespace ecs::model
