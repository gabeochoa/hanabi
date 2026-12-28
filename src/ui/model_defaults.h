#pragma once

// Which tuning a new conversation starts with, and why.
//
// The layers answer different questions, so the resolver keeps them apart
// instead of collapsing them into one stored model:
//
//  1. The account says what the person chose on the web. Hanabi reads that
//     choice and never writes it back, because the write shape isn't
//     contracted yet.
//  2. This Mac's fallback says what to use when the model somebody meant
//     to start with isn't in the menu the server just sent. It isn't the
//     server's live refusal chain; `model_fallback` on an attach is a
//     separate fact about the model serving a thread right now.
//  3. The last pick made here wins while the server still offers it.
//
// A menu nobody has read proves nothing about a model, so an unknown menu
// leaves the intended model alone and lets the server enforce its own
// menu. Once the menu is known, the resolver only uses descriptors in it:
// each model's effort list and fast flag. It doesn't invent speed tiers
// or context-window choices the wire doesn't carry.

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../api/types.h"

namespace hanabi::model_defaults {

struct Remembered {
    std::string effort;
    bool fast = false;
    bool operator==(const Remembered&) const = default;
};
using Memory = std::map<std::string, Remembered>;

struct Layers {
    std::string account_harness;
    std::string account_model;
    std::string account_effort;
    std::string fallback_model;
    std::string last_model;   // "" or "default" means no local pick
    std::string last_effort;
    Memory remembered;
    // The compose surface's current choices. A harness picked there is
    // more specific than the account's, and Automatic is a real answer
    // that a lower layer must not turn back into a model pin.
    std::string staged_harness;
    std::string selection;
    bool staged_fast = false;
};

enum class Source { Server, Account, Fallback, LastPick, Automatic };

inline const char* source_name(Source source) {
    switch (source) {
        case Source::Account: return "account";
        case Source::Fallback: return "fallback";
        case Source::LastPick: return "last pick";
        case Source::Automatic: return "automatic";
        case Source::Server: return "server default";
    }
    return "server default";
}

struct Resolved {
    std::string harness;       // what create sends; "" leaves it to the server
    std::string menu_harness;  // the row used to check descriptors
    std::string model;         // "" leaves the model to the server
    std::string display_model; // model, or the menu default it will run
    std::string effort;        // "" takes the model's own default
    bool fast = false;
    std::string selection;
    Source source = Source::Server;
    // The model the layers meant before the menu ruled it out. The
    // settings surface needs it to say why the fallback is in charge.
    std::string missing;
    std::string effort_default;
    std::vector<std::string> efforts;
    bool fast_offered = false;
};

inline bool named(std::string_view model) {
    return !model.empty() && model != "default";
}

inline const api::ModelMenuEntry* entry_for(const api::ModelMenuHarness* row,
                                            std::string_view model) {
    if (row == nullptr) return nullptr;
    for (const auto& entry : row->models)
        if (entry.key == model) return &entry;
    return nullptr;
}


inline bool admits(const api::ModelMenuEntry* entry, std::string_view effort) {
    if (effort.empty()) return false;
    if (entry == nullptr || entry->efforts.empty()) return entry == nullptr;
    for (const auto& token : entry->efforts)
        if (token == effort) return true;
    return false;
}

// `menu` is meaningful only when `menu_known`. A known menu with no row
// for the harness is still an answer: the account's harness isn't offered
// to this caller, so its model can't be checked or used through it.
inline Resolved resolve(const Layers& layers, const api::ModelMenu& menu,
                        bool menu_known) {
    Resolved out;
    out.harness = !layers.staged_harness.empty() ? layers.staged_harness
                                                  : layers.account_harness;
    const api::ModelMenuHarness* row = nullptr;
    if (menu_known) {
        row = menu.row_for(out.harness);
        if (!out.harness.empty() && (row == nullptr || !row->offered)) {
            // A staged harness came from this menu, so this is the
            // account naming a runtime this deployment doesn't offer.
            out.harness.clear();
            row = nullptr;
        }
        if (row == nullptr) {
            row = menu.row_for("native");
            if (row == nullptr || !row->offered) {
                row = nullptr;
                for (const auto& candidate : menu.harnesses)
                    if (candidate.offered) { row = &candidate; break; }
            }
            if (row != nullptr) out.menu_harness = row->harness;
        } else {
            out.menu_harness = out.harness;
        }
    } else {
        out.menu_harness = out.harness.empty() ? "native" : out.harness;
    }

    out.selection = layers.selection;
    if (layers.selection == "automatic") {
        out.source = Source::Automatic;
        return out;
    }

    std::string intended;
    Source intended_source = Source::Server;
    if (named(layers.last_model)) {
        intended = layers.last_model;
        intended_source = Source::LastPick;
    } else if (named(layers.account_model)) {
        intended = layers.account_model;
        intended_source = Source::Account;
    }

    const api::ModelMenuEntry* entry = nullptr;
    if (!intended.empty() && menu_known) entry = entry_for(row, intended);
    if (!intended.empty() && menu_known && entry == nullptr) {
        out.missing = intended;
        if (named(layers.fallback_model)) {
            entry = entry_for(row, layers.fallback_model);
            if (entry != nullptr) {
                out.model = layers.fallback_model;
                out.source = Source::Fallback;
            }
        }
    } else if (!intended.empty()) {
        out.model = intended;
        out.source = intended_source;
    }

    out.display_model = out.model;
    if (entry == nullptr && row != nullptr) {
        for (const auto& candidate : row->models)
            if (candidate.is_default) { entry = &candidate; break; }
        if (entry != nullptr) out.display_model = entry->key;
    }
    if (entry != nullptr) {
        out.effort_default = entry->effort_default;
        out.efforts = entry->efforts;
        out.fast_offered = entry->fast;
    }

    const auto remembered = layers.remembered.find(out.model);
    const bool has_memory = !out.model.empty() && remembered != layers.remembered.end();
    if (has_memory && admits(entry, remembered->second.effort)) {
        out.effort = remembered->second.effort;
    } else if (out.source == Source::LastPick && admits(entry, layers.last_effort)) {
        out.effort = layers.last_effort;
    } else if (admits(entry, layers.account_effort) &&
               (out.source == Source::Account || out.source == Source::Fallback)) {
        out.effort = layers.account_effort;
    } else if (intended.empty() && (!menu_known || admits(entry, layers.last_effort))) {
        // No model layer chose anything. Keeping the effort somebody set
        // in Settings is still useful when the server's model admits it,
        // and create omits it when it's "".
        out.effort = layers.last_effort;
    }

    const bool wanted_fast = layers.staged_fast ||
                             (has_memory && remembered->second.fast);
    out.fast = wanted_fast && (!menu_known || out.fast_offered);
    return out;
}

// One chord step through a model's own supported efforts, weakest first.
// An unpinned thread starts from the effort the descriptor says runs by
// default, so the first press moves one real step instead of merely
// pinning what was already happening. Nothing wraps at either end.
inline std::optional<std::string> stepped_effort(
    const std::vector<std::string>& efforts, std::string_view current,
    std::string_view fallback_default, int delta) {
    if (efforts.empty() || delta == 0) return std::nullopt;
    std::string_view at = current.empty() ? fallback_default : current;
    int index = -1;
    for (int i = 0; i < static_cast<int>(efforts.size()); ++i)
        if (efforts[static_cast<std::size_t>(i)] == at) index = i;
    if (index < 0) {
        // A pin the current menu no longer lists has no honest neighbour.
        // The picker can show the whole list; a chord shouldn't guess.
        return std::nullopt;
    }
    const int next = index + (delta > 0 ? 1 : -1);
    if (next < 0 || next >= static_cast<int>(efforts.size())) return std::nullopt;
    return efforts[static_cast<std::size_t>(next)];
}

}  // namespace hanabi::model_defaults
