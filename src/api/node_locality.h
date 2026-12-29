#pragma once

// Whether a worker node id names the Mac this window is running on.
//
// The wire doesn't say. A roster row carries an id, an OS and a host
// class, and a thread carries the ids it's attached to, so "this Mac"
// is a fact only this process can supply: macOS knows the names this
// machine answers to and its serial, and node ids in the wild are
// built from exactly those ("orchard", "orchard.local",
// "orchard-C02XXXXXX", sometimes behind a short prefix like "cli:").
//
// The match fails closed, because the one caller decides whether a
// folder path from this disk means anything to a thread. An id this
// can't recognise is a remote machine, however familiar it looks --
// a shared prefix, a substring, or another Mac that happens to carry
// the same first word never counts. The serial is only ever compared
// here; nothing logs it and nothing sends it anywhere.
//
// Pure, so the rules are testable without a machine: the native seam
// (native_extras.mm) gathers this Mac's names and hands them in.

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace api::node_locality {

struct ThisMac {
    std::vector<std::string> names;  // computer, local host, hostname
    std::string serial;
};

inline std::string lowered(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

// One name in the spellings a node id might use it in: as macOS gave
// it, without a trailing ".local", and with the spaces a computer
// name may carry turned into the dashes a host name would have.
inline std::vector<std::string> spellings(std::string_view raw) {
    std::string name = lowered(raw);
    while (!name.empty() && name.back() == '.') name.pop_back();
    if (name.empty()) return {};
    std::vector<std::string> out{name};
    constexpr std::string_view kLocal = ".local";
    if (name.size() > kLocal.size() &&
        name.compare(name.size() - kLocal.size(), kLocal.size(), kLocal) == 0)
        out.push_back(name.substr(0, name.size() - kLocal.size()));
    for (std::size_t i = 0, n = out.size(); i < n; ++i) {
        std::string dashed = out[i];
        std::replace(dashed.begin(), dashed.end(), ' ', '-');
        if (dashed != out[i]) out.push_back(dashed);
    }
    return out;
}

inline bool is_this_mac(std::string_view node_id, const ThisMac& mac) {
    std::string id = lowered(node_id);
    if (id.empty()) return false;
    // A short transport prefix ("cli:orchard") says how the node
    // joined, not which machine it is.
    if (const std::size_t colon = id.find(':');
        colon != std::string::npos && colon <= 8 && colon + 1 < id.size())
        id = id.substr(colon + 1);
    const std::string serial = lowered(mac.serial);
    for (const std::string& raw : mac.names) {
        for (const std::string& name : spellings(raw)) {
            if (id == name || id == name + ".local") return true;
            if (!serial.empty() &&
                (id == name + "-" + serial || id == name + ".local-" + serial))
                return true;
        }
    }
    return false;
}

}  // namespace api::node_locality
