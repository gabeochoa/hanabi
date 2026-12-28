#pragma once

// What Open in Web can and can't do, said before somebody clicks it.
//
// Hanabi has no web client and this isn't the start of one. A configured
// web address buys links to the backend's own pages, and that's the whole
// bargain: the window, the local chats, the providers and the keys stay
// here whatever the address says. The rows derive from the two facts the
// app actually knows -- whether this endpoint has a web address, and
// whether it's the offline mock -- so the list can't promise a page the
// menu would then refuse to open.
//
// No address appears in a row. Settings is where screenshots come from.

#include <array>
#include <string>

namespace hanabi::web_capabilities {

struct Input {
    bool web_base = false;  // this endpoint's own, never borrowed
    bool mock = false;
};

inline bool has_web_address(const std::string& configured) {
    return (configured.rfind("https://", 0) == 0 && configured.size() > 8) ||
           (configured.rfind("http://", 0) == 0 && configured.size() > 7);
}

struct Row {
    const char* what;
    std::string where;   // "Hanabi and web", "Web only", "Hanabi only"
    std::string detail;
};

inline std::array<Row, 6> rows(Input in) {
    const bool web = in.web_base && !in.mock;
    return {{
        {"Threads on this backend",
         web ? "Hanabi and web" : "Hanabi only",
         web ? "Open in Web and copied weblinks land on the backend's page."
             : in.mock ? (in.web_base ? "A web address is configured, but sample threads don't exist there."
                                    : "Sample data has no page anywhere.")
                       : "This endpoint has no web address, so its links stay off."},
        {"Artifacts",
         web ? "Hanabi and web" : "Hanabi only",
         web ? "The web shows one beside its thread, at the version the row names."
             : "They open here, including the ones Hanabi can only download."},
        {"Experiments the web owns",
         web ? "Web only, read here" : "Not offered",
         web ? "Hanabi reads the switches and never writes them; the web runs the setup."
             : "Without a web address there's nowhere to change them."},
        {"Local chats and providers", "Hanabi only",
         "They live in Butterfly and on this disk. A provider chat has no web page."},
        {"Machines, keys and tokens", "Hanabi only",
         "Butterfly holds them. The web never sees an address or a key from here."},
        {"Tabs, layout and notifications", "Hanabi only",
         "The window is this Mac's. Opening a page doesn't carry it across."},
    }};
}

}  // namespace hanabi::web_capabilities
