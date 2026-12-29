#pragma once

// Thread groups: this Mac's filing for work that belongs together,
// wherever the threads themselves live.
//
// A group isn't a Space and it isn't a folder. Spaces say who a thread
// belongs to and folders are the backend's own filing, so both can only
// hold what that store knows about. A group is the reader saying "these
// go together" across all of that -- a thread from one Space beside a
// thread from another and one that's personal -- which is why the
// sidebar lifts a group's live threads out of whatever grouping is in
// force rather than offering Group as one more grouping to switch to.
//
// The store is plain data here so the carve, the menus and Settings all
// read one shape. Membership is one group per thread, because a thread
// drawn in two sections is a list that can't say where anything is. An
// empty membership is a real answer, not a missing one: a fork joins
// its source's group by derivation (see effective_group), and taking
// that fork back out has to be something the store can remember.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::thread_groups {

inline constexpr std::size_t kNameLimit = 60;
inline constexpr std::string_view kDefaultIcon = "layers";

struct Group {
    std::string id;
    std::string name;
    std::string icon = std::string(kDefaultIcon);
    std::string colour = "blue";
    bool operator==(const Group&) const = default;
};

struct Store {
    std::vector<Group> groups;  // draw order: the order they were made
    // Thread id -> group id. "" means the reader took this thread out,
    // which is what stops a fork from quietly rejoining its source.
    std::map<std::string, std::string> members;
    bool operator==(const Store&) const = default;

    [[nodiscard]] const Group* find(std::string_view id) const {
        for (const Group& g : groups)
            if (g.id == id) return &g;
        return nullptr;
    }
    [[nodiscard]] bool empty() const { return groups.empty(); }
};

// The icons a group can wear. These are names in the app's own icon
// sheet, so a group draws with the same strokes as the rest of the
// chrome and no new asset rides along.
struct IconChoice {
    const char* key;
    const char* label;
};
inline constexpr std::array<IconChoice, 8> kIcons = {{
    {"layers", "Layers"},
    {"star", "Star"},
    {"checklist", "Checklist"},
    {"paintbrush", "Paintbrush"},
    {"atom", "Atom"},
    {"brain", "Brain"},
    {"network", "Network"},
    {"clock", "Clock"},
}};

inline bool known_icon(std::string_view key) {
    return std::any_of(kIcons.begin(), kIcons.end(),
                       [&](const IconChoice& i) { return key == i.key; });
}

// One colour, two readings of it. A hue that carries on a near-black
// sidebar washes out on a light one, so the choice is the key and the
// theme picks the value, the way the accent swatches already work.
struct ColourChoice {
    const char* key;
    const char* label;
    std::array<std::uint8_t, 3> dark;
    std::array<std::uint8_t, 3> light;
};
inline constexpr std::array<ColourChoice, 8> kColours = {{
    {"blue", "Blue", {105, 184, 230}, {16, 96, 160}},
    {"violet", "Violet", {185, 154, 235}, {104, 58, 214}},
    {"green", "Green", {96, 200, 150}, {18, 116, 72}},
    {"orange", "Orange", {252, 140, 70}, {176, 72, 4}},
    {"red", "Red", {241, 110, 115}, {178, 34, 42}},
    {"amber", "Amber", {240, 201, 90}, {150, 100, 6}},
    {"teal", "Teal", {90, 200, 200}, {8, 116, 120}},
    {"pink", "Pink", {230, 150, 190}, {172, 52, 112}},
}};

inline const ColourChoice& colour_of(std::string_view key) {
    for (const ColourChoice& c : kColours)
        if (key == c.key) return c;
    return kColours.front();
}
inline bool known_colour(std::string_view key) {
    return std::any_of(kColours.begin(), kColours.end(),
                       [&](const ColourChoice& c) { return key == c.key; });
}

// A name the sidebar can draw, or "" when there isn't one. Trimming
// here rather than at each prompt keeps the row menu, the bulk bar and
// a hand-edited settings file answering the same way.
inline std::string clean_name(std::string_view raw) {
    std::size_t a = 0, b = raw.size();
    while (a < b && std::isspace(static_cast<unsigned char>(raw[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(raw[b - 1]))) --b;
    std::string out(raw.substr(a, b - a));
    if (out.size() > kNameLimit) {
        out.resize(kNameLimit);
        // Not through a character: the cut backs up over any
        // continuation bytes and the lead byte they belonged to.
        while (!out.empty() &&
               (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80)
            out.pop_back();
        if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80) != 0)
            out.pop_back();
    }
    while (!out.empty() &&
           std::isspace(static_cast<unsigned char>(out.back())))
        out.pop_back();
    return out;
}

// What a settings file is allowed to mean. Unknown icons and colours
// fall back rather than vanishing, because a newer build's choice
// shouldn't cost this one the group; membership naming a group that
// isn't there is dropped, since no section could draw it.
inline Store sanitized(Store in) {
    Store out;
    std::set<std::string> seen;
    for (Group& g : in.groups) {
        g.name = clean_name(g.name);
        if (g.id.empty() || g.name.empty() || !seen.insert(g.id).second)
            continue;
        if (!known_icon(g.icon)) g.icon = std::string(kDefaultIcon);
        if (!known_colour(g.colour)) g.colour = kColours.front().key;
        out.groups.push_back(std::move(g));
    }
    for (const auto& [thread, group] : in.members) {
        if (thread.empty()) continue;
        if (group.empty() || out.find(group) != nullptr)
            out.members[thread] = group;
    }
    return out;
}

inline std::string section_key(std::string_view groupId) {
    return "group:" + std::string(groupId);
}
inline bool is_group_section(std::string_view key) {
    return key.substr(0, 6) == "group:";
}
inline std::string_view group_id_of_section(std::string_view key) {
    return is_group_section(key) ? key.substr(6) : std::string_view();
}

// The group a thread is in, following a fork back to its source when
// the reader hasn't said otherwise. `source_of` answers a thread's
// fork source, or "" -- the caller owns the catalog, so the chain can
// run through threads that aren't in the list being drawn. A cycle or
// a self-fork simply ends the walk: provenance nobody can act on
// shouldn't hang a carve.
//
// Children need none of this. A sub-agent already draws under its
// parent, so it's in the parent's group by where it stands.
template <typename SourceOf>
std::string effective_group(const Store& store, std::string_view thread,
                            SourceOf&& source_of) {
    std::set<std::string> seen;
    std::string at(thread);
    while (!at.empty() && seen.insert(at).second) {
        if (const auto it = store.members.find(at); it != store.members.end())
            return store.find(it->second) != nullptr ? it->second
                                                     : std::string();
        at = source_of(at);
    }
    return {};
}

// --- The reader's acts -----------------------------------------------------
// Each one answers whether anything moved, so Settings only writes the
// file when it did.

inline bool assign(Store& store, const std::vector<std::string>& threads,
                   std::string_view groupId) {
    if (!groupId.empty() && store.find(groupId) == nullptr) return false;
    bool moved = false;
    for (const std::string& id : threads) {
        if (id.empty()) continue;
        const auto it = store.members.find(id);
        if (it != store.members.end() && it->second == groupId) continue;
        store.members[id] = std::string(groupId);
        moved = true;
    }
    return moved;
}

// A new group holding these threads, or "" when the name won't do. The
// id is the smallest free number rather than a clock reading, so the
// same acts make the same file and a deleted group's id can come back
// without inheriting anything -- deleting took its memberships too.
// The colour walks the palette, because two groups made in a row in
// the same blue is the one thing the tint was meant to tell apart.
inline std::string create(Store& store, std::string_view rawName,
                          const std::vector<std::string>& threads) {
    const std::string name = clean_name(rawName);
    if (name.empty()) return {};
    int n = 1;
    while (store.find("g" + std::to_string(n)) != nullptr) ++n;
    Group g;
    g.id = "g" + std::to_string(n);
    g.name = name;
    g.colour = kColours[store.groups.size() % kColours.size()].key;
    const std::string id = g.id;
    store.groups.push_back(std::move(g));
    assign(store, threads, id);
    return id;
}

inline bool rename(Store& store, std::string_view id,
                   std::string_view rawName) {
    const std::string name = clean_name(rawName);
    if (name.empty()) return false;
    for (Group& g : store.groups) {
        if (g.id != id) continue;
        if (g.name == name) return false;
        g.name = name;
        return true;
    }
    return false;
}

inline bool set_icon(Store& store, std::string_view id, std::string_view icon) {
    if (!known_icon(icon)) return false;
    for (Group& g : store.groups) {
        if (g.id != id) continue;
        if (g.icon == icon) return false;
        g.icon = std::string(icon);
        return true;
    }
    return false;
}

inline bool set_colour(Store& store, std::string_view id,
                       std::string_view colour) {
    if (!known_colour(colour)) return false;
    for (Group& g : store.groups) {
        if (g.id != id) continue;
        if (g.colour == colour) return false;
        g.colour = std::string(colour);
        return true;
    }
    return false;
}

// The group goes and the threads stay. Their memberships go with it
// outright rather than becoming explicit empty answers: the reader
// deleted a group, they didn't opt each thread out of its source's.
inline bool remove(Store& store, std::string_view id) {
    const auto at = std::find_if(store.groups.begin(), store.groups.end(),
                                 [&](const Group& g) { return g.id == id; });
    if (at == store.groups.end()) return false;
    store.groups.erase(at);
    std::erase_if(store.members,
                  [&](const auto& held) { return held.second == id; });
    return true;
}

}  // namespace hanabi::thread_groups
