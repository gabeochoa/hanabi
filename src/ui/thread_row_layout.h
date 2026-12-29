#pragma once

// Which facts a sidebar thread row carries, on which of its two lines, and
// in what order -- plus the facts this Mac has learned about a thread by
// opening it.
//
// The split matters because the catalog row and an attach don't know the
// same things. A list row carries the title, the status, the age, the
// sub-agent counts, the attached machines, the folder and a preview. The
// model arrives only with an attach, and the files a conversation changed
// are folded from a transcript this client holds, so both are learned
// locally and kept here rather than asked of a list that can't answer.
// A fact nobody has learned stays absent: the row draws nothing for it,
// and the hover card leaves the line out instead of printing a guess.
//
// There's no branch item, and no linked-change item either. No backend
// reports a thread's checkout or the change it belongs to, so Settings
// admits to both as gaps; inventing a chip that could only ever be empty
// -- or worse, filling it from a reference somebody mentioned in passing
// -- would teach the reader the row lies.
//
// The title and the glyphs aren't items. The title is the row, the leading
// slot doubles as a parent's fold and a bulk radio, and pins, bells and
// unread dots already have their own switches. What a reader arranges here
// is the text a row can add, which is the part that crowded the title.

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "../core/model_menu.h"

namespace hanabi::thread_rows {

enum class Item {
    Changes,
    Model,
    Machines,
    Folder,
    Status,
    Preview,
    Subagents,
    Age,
};

inline constexpr std::array<Item, 8> kAll = {
    Item::Changes, Item::Model,  Item::Machines, Item::Folder,
    Item::Status,  Item::Preview, Item::Subagents, Item::Age};

inline std::string_view key(Item item) {
    switch (item) {
        case Item::Changes: return "changes";
        case Item::Model: return "model";
        case Item::Machines: return "machines";
        case Item::Folder: return "folder";
        case Item::Status: return "status";
        case Item::Preview: return "preview";
        case Item::Subagents: return "subagents";
        case Item::Age: return "age";
    }
    return "";
}

// What the editor calls each item. "File changes" rather than "Changes",
// because the count is files this conversation edited, not the state of a
// change somebody is reviewing.
inline std::string_view label(Item item) {
    switch (item) {
        case Item::Changes: return "File changes";
        case Item::Model: return "Model";
        case Item::Machines: return "Machines";
        case Item::Folder: return "Folder";
        case Item::Status: return "Status";
        case Item::Preview: return "Preview";
        case Item::Subagents: return "Sub-agents";
        case Item::Age: return "Last updated";
    }
    return "";
}

enum class Lane { First, Second, Hidden };

struct Layout {
    std::vector<Item> first;
    std::vector<Item> second;
    std::vector<Item> hidden;

    bool operator==(const Layout&) const = default;
    [[nodiscard]] bool two_line() const { return !second.empty(); }
    [[nodiscard]] const std::vector<Item>& lane(Lane which) const {
        return which == Lane::First ? first
               : which == Lane::Second ? second
                                       : hidden;
    }
    [[nodiscard]] std::vector<Item>& lane(Lane which) {
        return which == Lane::First ? first
               : which == Lane::Second ? second
                                       : hidden;
    }
};

// The row as it has always read: the sub-agent count and the age trailing
// the title, nothing underneath. A reader who never opens the editor keeps
// the list they had, one line and all.
inline Layout default_layout() {
    Layout out;
    out.first = {Item::Subagents, Item::Age};
    for (Item item : kAll)
        if (item != Item::Subagents && item != Item::Age)
            out.hidden.push_back(item);
    return out;
}

// Every item exactly once, whatever a stored file says. An item a newer
// build knew and this one doesn't is dropped, a duplicate keeps its first
// place, and an item the file never mentioned arrives hidden -- a row
// shouldn't grow a line because the app updated.
inline Layout normalized(Layout in) {
    Layout out;
    std::array<bool, 8> seen{};
    for (Lane which : {Lane::First, Lane::Second, Lane::Hidden})
        for (Item item : in.lane(which)) {
            const auto at = static_cast<std::size_t>(item);
            if (at >= seen.size() || seen[at]) continue;
            seen[at] = true;
            out.lane(which).push_back(item);
        }
    for (Item item : kAll)
        if (!seen[static_cast<std::size_t>(item)]) out.hidden.push_back(item);
    return out;
}

// One string in settings.json, in the order the editor shows the lanes:
// "first:subagents,age;second:changes,model;hidden:machines,...". Plain
// enough to read in a file somebody is debugging, and a lane the string
// leaves out simply starts empty.
inline std::string encode(const Layout& layout) {
    const Layout whole = normalized(layout);
    std::string out;
    const struct {
        const char* name;
        Lane lane;
    } lanes[] = {{"first", Lane::First},
                 {"second", Lane::Second},
                 {"hidden", Lane::Hidden}};
    for (const auto& one : lanes) {
        if (!out.empty()) out += ';';
        out += one.name;
        out += ':';
        bool first = true;
        for (Item item : whole.lane(one.lane)) {
            if (!first) out += ',';
            first = false;
            out += key(item);
        }
    }
    return out;
}

inline Layout decode(std::string_view text) {
    if (text.empty()) return default_layout();
    Layout out;
    bool any = false;
    while (!text.empty()) {
        const std::size_t semi = text.find(';');
        std::string_view part = text.substr(0, semi);
        text = semi == std::string_view::npos ? std::string_view{}
                                              : text.substr(semi + 1);
        const std::size_t colon = part.find(':');
        if (colon == std::string_view::npos) continue;
        const std::string_view name = part.substr(0, colon);
        Lane which;
        if (name == "first") which = Lane::First;
        else if (name == "second") which = Lane::Second;
        else if (name == "hidden") which = Lane::Hidden;
        else continue;
        std::string_view rest = part.substr(colon + 1);
        while (!rest.empty()) {
            const std::size_t comma = rest.find(',');
            const std::string_view one = rest.substr(0, comma);
            rest = comma == std::string_view::npos ? std::string_view{}
                                                   : rest.substr(comma + 1);
            for (Item item : kAll)
                if (key(item) == one) {
                    out.lane(which).push_back(item);
                    any = true;
                }
        }
    }
    // A string that named nothing this build knows isn't a layout with
    // everything hidden; it's a file somebody mangled, and the default
    // row is the safer answer than a list of bare titles.
    return any ? normalized(out) : default_layout();
}

// Move one item to a place in a lane, which is the whole of what a drop in
// the editor does. The index is the place among the chips that stay, so
// dropping an item back where it was leaves the layout untouched, and an
// index past the end puts it last.
inline Layout move(Layout layout, Item item, Lane to, std::size_t index) {
    layout = normalized(layout);
    for (Lane which : {Lane::First, Lane::Second, Lane::Hidden}) {
        auto& chips = layout.lane(which);
        chips.erase(std::remove(chips.begin(), chips.end(), item),
                    chips.end());
    }
    auto& chips = layout.lane(to);
    chips.insert(chips.begin() +
                     static_cast<std::ptrdiff_t>(std::min(index, chips.size())),
                 item);
    return layout;
}

inline Lane lane_of(const Layout& layout, Item item) {
    for (Lane which : {Lane::First, Lane::Second, Lane::Hidden}) {
        const auto& chips = layout.lane(which);
        if (std::find(chips.begin(), chips.end(), item) != chips.end())
            return which;
    }
    return Lane::Hidden;
}

// ---- What opening a thread teaches this Mac ------------------------------
//
// `files` is -1 until a transcript has actually been folded, because "no
// file changes" and "nobody has looked" are different answers and only
// one of them belongs on a row. The counts are the conversation's own
// applied edits, the same fold the composer chip reads, so the row and the
// chip can't disagree about a thread that's open.
//
// Nothing here is content: a model name, an effort and three counts. Even
// so, a thread whose modes refuse storage doesn't get a record -- the
// refusal is about keeping things, and carving out an exception for small
// things is how a rule stops being one.
struct Learned {
    std::string model;
    std::string effort;
    int files = -1;
    int additions = 0;
    int deletions = 0;
    std::int64_t learned_at = 0;

    bool operator==(const Learned&) const = default;
    [[nodiscard]] bool anything() const {
        return !model.empty() || files >= 0;
    }
};

// How many threads' facts this Mac keeps. A catalog runs to thousands and
// the reader opens a fraction of it; past this the oldest records go,
// since a thread nobody has opened in that long isn't one whose row the
// reader is scanning.
inline constexpr std::size_t kLearnedCap = 600;

// "3 files +41 -7", or nothing. Zero files draws nothing on the row -- a
// column of zeroes says less than an absent one -- while the hover card
// can still say the conversation changed no files, because there the
// reader asked.
inline std::string changes_label(const Learned& facts, bool row) {
    if (facts.files < 0) return {};
    if (facts.files == 0) return row ? std::string() : "No files changed";
    std::string out = std::to_string(facts.files);
    out += facts.files == 1 ? " file" : " files";
    if (facts.additions != 0 || facts.deletions != 0)
        out += " +" + std::to_string(facts.additions) + " \xe2\x88\x92" +
               std::to_string(facts.deletions);
    return out;
}

inline std::string model_label(const Learned& facts) {
    if (facts.model.empty()) return {};
    const std::string name = hanabi::models::display_name(facts.model);
    return facts.effort.empty() ? name : name + " \xc2\xb7 " + facts.effort;
}

// A machine as a person names it. The wire qualifies some ids with the
// kind of node they are ("cli:orchard"), and the kind isn't the name.
inline std::string machine_name(std::string_view id) {
    const std::size_t colon = id.find(':');
    if (colon != std::string_view::npos && colon + 1 < id.size() &&
        id.find('/') == std::string_view::npos)
        id = id.substr(colon + 1);
    return std::string(id);
}

// Every machine, in the order the row carries them. The row truncates to
// the room it has; the card is where the whole list fits.
inline std::string machines_label(const std::vector<std::string>& nodes) {
    std::string out;
    for (const std::string& node : nodes) {
        const std::string name = machine_name(node);
        if (name.empty()) continue;
        if (!out.empty()) out += ", ";
        out += name;
    }
    return out;
}

// A folder is a path on some backends and a name on others. A row wants
// the last component; the card keeps the whole thing, since two checkouts
// can share a last component and that's exactly when somebody hovers.
inline std::string folder_name(std::string_view folder) {
    while (folder.size() > 1 && folder.back() == '/') folder.remove_suffix(1);
    const std::size_t slash = folder.rfind('/');
    if (slash == std::string_view::npos || slash + 1 >= folder.size())
        return std::string(folder);
    return std::string(folder.substr(slash + 1));
}

// The room each fact on a line actually gets. The reader put these in an
// order, so earlier facts win and later ones go rather than every fact
// truncating into nonsense together. A flexible fact -- the preview, the
// only one that's prose -- gives up room first, down to a floor worth
// reading, because half a sentence still says something and half a model
// name doesn't.
inline std::vector<float> fit_widths(const std::vector<float>& wanted,
                                     float available, float gap,
                                     int flexible = -1) {
    std::vector<float> out(wanted.size(), 0.0f);
    if (available <= 0.0f) return out;
    const auto room = [&](std::size_t skip) {
        float used = 0.0f;
        std::size_t n = 0;
        for (std::size_t i = 0; i < wanted.size(); ++i) {
            if (i == skip || wanted[i] <= 0.0f) continue;
            used += wanted[i];
            ++n;
        }
        return n == 0 ? available
                      : available - used - gap * static_cast<float>(n);
    };
    std::vector<float> ask = wanted;
    if (flexible >= 0 && static_cast<std::size_t>(flexible) < ask.size()) {
        const float left = room(static_cast<std::size_t>(flexible));
        if (ask[static_cast<std::size_t>(flexible)] > left)
            ask[static_cast<std::size_t>(flexible)] =
                left >= 56.0f ? left : 0.0f;
    }
    float used = 0.0f;
    for (std::size_t i = 0; i < ask.size(); ++i) {
        if (ask[i] <= 0.0f) continue;
        const float need = ask[i] + (used > 0.0f ? gap : 0.0f);
        if (used + need > available) continue;
        out[i] = ask[i];
        used += need;
    }
    return out;
}

}  // namespace hanabi::thread_rows
