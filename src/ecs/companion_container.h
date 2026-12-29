#pragma once

// One Companion per conversation: its tabs, its posture, and where an item
// link goes.
//
// The reference's container is a window, and this app has one window
// (afterhours_gaps.md #620), so the postures here are the ones a single
// window can honestly hold: a side pane beside the conversation, a stage
// under it, Full Focus, and the overlay a reader already knows. What
// doesn't change with the window count is the part that matters daily --
// opening a second thing no longer destroys the first, and coming back to
// a thread brings back what you left open in it.
//
// A tab is a record of strings, never a view. Eight tabs cost what one did
// because only the showing one is built, which in an immediate-mode UI
// isn't a discipline anyone has to keep: it's what drawing means.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"
#include "../api/types.h"

namespace ecs::companion_container {

inline constexpr std::size_t kTabCapacity = 8;
inline constexpr float kSplitWidth = 340.0f;    // the reference's inline pane
inline constexpr float kDockedWidth = 520.0f;   // and its docked Companion
inline constexpr float kPanelMinWidth = 320.0f;
inline constexpr float kPanelMaxWidth = 900.0f;
// The conversation floor the side pane always honoured. Naming it is what
// lets narrow presentation derive from the two floors instead of carrying
// a third window width somebody chose by eye.
inline constexpr float kConversationMinWidth = 260.0f;
inline constexpr float kSheetInset = 12.0f;
inline constexpr float kSheetScrimStrip = 40.0f;
inline constexpr float kStageRail = 25.0f;
inline constexpr float kFocusColumn = 380.0f;

enum class Posture { Split, Stage, Focus, Overlay };

inline const char* posture_name(Posture p) {
    switch (p) {
        case Posture::Split: return "split";
        case Posture::Stage: return "stage";
        case Posture::Focus: return "focus";
        case Posture::Overlay: return "overlay";
    }
    return "split";
}
inline Posture posture_of(const std::string& s) {
    if (s == "stage") return Posture::Stage;
    if (s == "focus") return Posture::Focus;
    if (s == "overlay") return Posture::Overlay;
    return Posture::Split;
}

struct Payload {
    bool artifact = false;
    // An entity.
    char entity_kind = 'D';
    std::string number;
    // An artifact, by the identity its row carries. The version rides in
    // the record, so a reader pinned to one version comes back on it.
    api::ArtifactRef ref;
    std::string title;

    std::string id() const {
        return artifact ? "artifact:" + ref.id + "@" + ref.version + "@" + ref.file
                        : std::string("entity:") +
                              (entity_kind == 'P' ? std::string("PRJ")
                                                  : std::string(1, entity_kind)) +
                              number;
    }
    std::string label() const {
        if (!title.empty()) return title;
        return artifact ? (ref.file.empty() ? ref.id : ref.file)
                        : (entity_kind == 'P' ? std::string("PRJ") : std::string(1, entity_kind)) +
                              number;
    }
    bool operator==(const Payload&) const = default;
};

inline Payload entity_payload(char kind, const std::string& number) {
    Payload p;
    p.entity_kind = kind;
    p.number = number;
    return p;
}
inline Payload artifact_payload(const api::ArtifactRef& ref, const std::string& title) {
    Payload p;
    p.artifact = true;
    p.ref = ref;
    p.ref.local_path.clear();  // a cache path isn't an identity
    p.ref.fetch = api::ArtifactFetch::Idle;
    p.ref.unavailable_reason.clear();
    p.title = title;
    return p;
}

struct Record {
    std::vector<Payload> tabs;
    int active = -1;
    bool open = false;
    Posture posture = Posture::Split;
    // Where maximizing came from. Focus itself never survives a relaunch,
    // so this is the posture the encoder writes while Focus is up.
    Posture before_focus = Posture::Split;
    float width = kSplitWidth;

    void move_to(Posture wanted) {
        if (wanted == Posture::Focus && posture != Posture::Focus)
            before_focus = posture;
        posture = wanted;
        if (posture != Posture::Focus) before_focus = posture;
    }
    void toggle_maximized() {
        if (posture == Posture::Focus) leave_focus();
        else move_to(Posture::Focus);
    }
    void leave_focus() {
        if (posture == Posture::Focus)
            posture = before_focus == Posture::Focus ? Posture::Split : before_focus;
    }
    int stage_detent = 1;  // 0 rail, 1 half, 2 tall

    const Payload* showing() const {
        return active >= 0 && active < static_cast<int>(tabs.size())
                   ? &tabs[static_cast<std::size_t>(active)]
                   : nullptr;
    }

    // Open one payload, or bring its tab forward where it already sits.
    // Reopening doesn't move a chip: a reader who learned where the diff
    // lives shouldn't have to learn again. At capacity the oldest tab
    // that isn't showing goes.
    void open_payload(Payload payload) {
        open = true;
        for (int i = 0; i < static_cast<int>(tabs.size()); ++i) {
            if (tabs[static_cast<std::size_t>(i)].id() != payload.id()) continue;
            tabs[static_cast<std::size_t>(i)] = std::move(payload);
            active = i;
            return;
        }
        if (tabs.size() >= kTabCapacity) {
            int victim = 0;
            while (victim == active && victim + 1 < static_cast<int>(tabs.size())) ++victim;
            tabs.erase(tabs.begin() + victim);
            if (active > victim) --active;
        }
        tabs.push_back(std::move(payload));
        active = static_cast<int>(tabs.size()) - 1;
    }

    // A bundle opens whole or not at all. Half of a multi-item link is a
    // different thing from the link, and quietly dropping the rest is the
    // kind of loss nobody notices until they go looking.
    bool open_bundle(const std::vector<Payload>& bundle) {
        std::size_t fresh = 0;
        for (const auto& p : bundle)
            if (std::none_of(tabs.begin(), tabs.end(),
                             [&](const Payload& t) { return t.id() == p.id(); }))
                ++fresh;
        if (tabs.size() + fresh > kTabCapacity) return false;
        for (const auto& p : bundle) open_payload(p);
        return true;
    }

    // Closing the showing tab takes the one to its right, the way every
    // tab strip in the app already behaves.
    void close_tab(int index) {
        if (index < 0 || index >= static_cast<int>(tabs.size())) return;
        tabs.erase(tabs.begin() + index);
        if (tabs.empty()) {
            active = -1;
            open = false;
            return;
        }
        if (index < active) --active;
        active = std::clamp(active, 0, static_cast<int>(tabs.size()) - 1);
    }
};

using Records = std::map<std::string, Record>;

// Where an item link goes. Split is the default a reader who never opened
// Settings gets, diffs included -- gating those sent every default
// reader's diff to the web, which is why the reference exempted them. A
// stored "Open diffs in Hanabi" off still wins, because somebody chose it,
// tasks carry the same exception, and Cmd+click always means the browser.
//
// Neither exception overrules "open items in: browser". On says a kind may
// open here, not that it must, and a destination that only some kinds obey
// isn't the destination the reader picked.
enum class Destination { Split, Overlay, Browser };

inline Destination destination_of(const std::string& setting) {
    if (setting == "overlay") return Destination::Overlay;
    if (setting == "browser") return Destination::Browser;
    return Destination::Split;
}

inline Destination route(char kind, const std::string& setting,
                         std::optional<bool> native_diffs,
                         bool tasks_in_companion, bool modified) {
    if (modified) return Destination::Browser;
    const Destination wanted = destination_of(setting);
    if (wanted == Destination::Browser) return Destination::Browser;
    if (kind == 'D' && native_diffs.has_value() && !*native_diffs) return Destination::Browser;
    if (kind == 'T' && !tasks_in_companion) return Destination::Browser;
    return wanted;
}

// The stage's three detents. No free drag: a continuous one re-places the
// transcript on every frame, and the reference settled this the same way.
inline float stage_height(int detent, float available, float chrome) {
    if (detent <= 0) return kStageRail + chrome;
    if (detent == 1) return std::max(kStageRail + chrome, available * 0.5f);
    // Tall clamps the transcript rather than taking a share of it, so the
    // conversation keeps a readable amount of itself on any window.
    return std::max(kStageRail + chrome, available - 330.0f);
}

// ---- width and narrow presentation ---------------------------------------
//
// A shared width is a second stored number, never a rewrite of every
// conversation's record. Turning sharing off therefore gives each thread
// back the width it had, rather than the last one somebody dragged.

inline float clamp_panel_width(float width) {
    return std::isfinite(width) ? std::clamp(width, kPanelMinWidth, kPanelMaxWidth)
                                : kSplitWidth;
}

inline float preferred_width(const Record& record, bool shared, float shared_width) {
    return clamp_panel_width(shared ? shared_width : record.width);
}

// The side pane can honour both floors exactly when the card holds them.
// Below that the old clamp quietly broke the panel's minimum -- at a 476pt
// card a 340pt panel drew 216pt wide, with its close control off-screen --
// so a side posture presents as a sheet instead. This is presentation, not
// a stored posture: widening the card docks the same panel again. A stage
// already takes height instead of width, and an overlay was the reader's
// own choice, so neither is overridden here.
inline bool presents_as_sheet(Posture posture, float card_width) {
    return (posture == Posture::Split || posture == Posture::Focus) &&
           card_width > 0.0f &&
           card_width < kPanelMinWidth + kConversationMinWidth;
}

inline float side_width(float card_width, Posture posture, float preferred) {
    const float wanted = posture == Posture::Focus
                             ? std::max(kPanelMinWidth, card_width - kFocusColumn)
                             : clamp_panel_width(preferred);
    const float cap = std::max(0.0f, card_width - kConversationMinWidth);
    return std::clamp(wanted, std::min(kPanelMinWidth, cap), cap);
}

// A sheet keeps the preferred width where the window can hold it and always
// leaves a strip of scrim to dismiss it by. Maximized takes the inset
// window, which is the one visible difference Focus can still make when
// there is no room for its conversation column.
inline float sheet_width(float window_width, Posture posture, float preferred) {
    const float available = std::max(0.0f, window_width - 2.0f * kSheetInset);
    if (posture == Posture::Focus) return available;
    return std::min(clamp_panel_width(preferred),
                    std::max(0.0f, available - kSheetScrimStrip));
}

// ---- persistence -----------------------------------------------------------
// Records as JSON in Settings, bounded on the way in and on the way out: a
// hand-edited file shouldn't be able to hand the app a thousand tabs or a
// panel wider than the window it lives in.

inline std::string encode(const Records& records) {
    nlohmann::json out = nlohmann::json::object();
    for (const auto& [session, record] : records) {
        if (record.tabs.empty()) continue;
        nlohmann::json tabs = nlohmann::json::array();
        for (const auto& p : record.tabs) {
            if (p.artifact) {
                tabs.push_back({{"artifact", true},
                                {"title", p.title},
                                {"id", p.ref.id},
                                {"version", p.ref.version},
                                {"file", p.ref.file},
                                {"media_type", p.ref.media_type},
                                {"size_bytes", p.ref.size_bytes},
                                {"truncated", p.ref.truncated}});
            } else {
                tabs.push_back({{"artifact", false},
                                {"kind", std::string(1, p.entity_kind)},
                                {"number", p.number},
                                {"title", p.title}});
            }
        }
        out[session] = {{"tabs", std::move(tabs)},
                        {"active", record.active},
                        {"open", record.open},
                        // Full Focus is never persisted. A relaunch that comes
                        // back inside it has lost the sidebar for no reason
                        // the reader can see; the posture it came from is the
                        // honest place to land instead.
                        {"posture", posture_name(record.posture == Posture::Focus
                                                     ? (record.before_focus == Posture::Focus
                                                            ? Posture::Split
                                                            : record.before_focus)
                                                     : record.posture)},
                        {"width", record.width},
                        {"stage", record.stage_detent}};
    }
    return out.dump();
}

inline Records decode(const std::string& text) {
    Records out;
    const auto parsed = nlohmann::json::parse(text, nullptr, false);
    if (!parsed.is_object()) return out;
    for (const auto& [session, value] : parsed.items()) {
        if (out.size() >= 200 || !value.is_object() || !value.contains("tabs") ||
            !value["tabs"].is_array())
            continue;
        Record record;
        for (const auto& t : value["tabs"]) {
            if (record.tabs.size() >= kTabCapacity || !t.is_object()) break;
            Payload p;
            p.artifact = t.value("artifact", false);
            p.title = t.value("title", std::string());
            if (p.artifact) {
                p.ref.id = t.value("id", std::string());
                p.ref.version = t.value("version", std::string());
                p.ref.file = t.value("file", std::string());
                p.ref.media_type = t.value("media_type", std::string());
                p.ref.size_bytes = t.value("size_bytes", std::uint64_t{0});
                p.ref.truncated = t.value("truncated", false);
                if (p.ref.id.empty()) continue;
            } else {
                const std::string kind = t.value("kind", std::string("D"));
                p.entity_kind = kind.empty() ? 'D' : kind[0];
                p.number = t.value("number", std::string());
                if (p.number.empty()) continue;
            }
            if (std::any_of(record.tabs.begin(), record.tabs.end(),
                            [&](const Payload& held) { return held.id() == p.id(); }))
                continue;
            record.tabs.push_back(std::move(p));
        }
        if (record.tabs.empty()) continue;
        record.active = std::clamp(value.value("active", 0), 0,
                                   static_cast<int>(record.tabs.size()) - 1);
        record.open = value.value("open", false);
        record.posture = posture_of(value.value("posture", std::string("split")));
        if (record.posture == Posture::Focus) record.posture = Posture::Split;
        record.width = clamp_panel_width(value.value("width", kSplitWidth));
        record.stage_detent = std::clamp(value.value("stage", 1), 0, 2);
        out[session] = std::move(record);
    }
    return out;
}

}  // namespace ecs::companion_container
