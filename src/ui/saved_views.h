#pragma once
// ---------------------------------------------------------------------------
// Saved views: the shelves the sidebar's Views header lists, and the store
// that keeps them.
//
// The reference's sidebar has a `+` on its Views header and a "Save Current
// Filter As…" item in the shelf menu; both keep the state the reader is
// looking at -- the view, the workspace, the attention matcher and the search
// query -- as a shelf of its own, select it, and clear the search field (the
// query is IN the shelf now). "Restore Default Views" is offered only while a
// built-in is missing, and brings the missing ones back at their definition
// rank. Rename is withheld on a built-in (it is re-adopted from its definition
// at every launch, so a new name would revert overnight); Delete is offered on
// a built-in, and Restore is the way back.
//
// This is the MODEL half: pure, no UI, no file I/O. The sidebar renders
// `Store::shelves()`; Settings persists `Store::all()` and
// `Store::removed_built_ins()` through saved_views_codec.h. Both halves are
// held by tests/unit/test_saved_views.cpp without a window.
//
// Names are hanabi's. Behaviour follows the pinned reference; no code was
// copied from it.
// ---------------------------------------------------------------------------
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <cstdio>
#include <utility>
#include <vector>

#include "../util/small_vector.h"
#include "../api/types.h"
#include "../core/surface_tabs.h"
#include "../ecs/thread_model.h"
#include "../util/format.h"

namespace hanabi::views {

// Which list a shelf reads from -- or, for a board, no list at all. A Pane
// shelf names a reserved surface id (core/surface_tabs.h) and opening it opens
// that pane and leaves the sidebar selection alone, which is the whole
// difference between a board row and a view row. The rows themselves arrive
// with the sidebar lane; the scope exists now so their ids are written once.
enum class Scope { Catalog, Pinned, Archived, Snoozed, Automations, Spaces, Settings, Pane };

// Which threads' attention a shelf keeps. The reference matches on a set of
// attention kinds; the three sets it ever builds are these.
enum class Attention { Any, Blocked, Review };

struct SavedView {
    std::string id;
    std::string name;
    std::string glyph;  // an icon name in hanabi's atlas vocabulary
    Scope scope = Scope::Catalog;
    Attention attention = Attention::Any;
    std::string workspace;  // "" = any; matched against SessionSummary::folder
    std::string query;      // "" = no text filter
    bool builtIn = false;
    std::string surface;  // Pane scope only: the reserved id this row opens
    // A built-in a fresh install shows. Settings, Review and Pinned exist
    // in the registry and start hidden, which is what the "N hidden" line
    // counts; a stored record for one of them is never taken away.
    bool defaultPanel = false;
    // The full record (the reference's SavedFilter). Arrangement fields
    // are optional on purpose: nil follows the sidebar, and the editor can
    // return a field to nil. Schema 1 is an older record whose query was
    // a title substring; new views write tokens.
    int schema = 2;
    std::string unsupported;
    bool edited = false;
    std::optional<std::string> sort;
    std::optional<bool> needsYouFirst;
    std::optional<std::string> grouping;
    std::optional<bool> showOnlyUngrouped;
    std::string groupOrder;
    std::optional<int> hideIdleDays;
    std::optional<bool> hideEmptySections;
    std::string badge = "off";          // off|unread|total
    std::string placement = "views";    // views|section|both
    bool alsoFiltersSidebar = true;
    bool hidden = false;

    bool operator==(const SavedView&) const = default;

    // A shelf that shows conversations, as opposed to the Settings surface.
    [[nodiscard]] bool shows_threads() const { return scope != Scope::Settings && scope != Scope::Pane; }
    [[nodiscard]] bool shows_attention_badge() const { return scope == Scope::Catalog && (id=="home"||id=="blocked"||id=="review"); }
};

// ── Built-ins ─────────────────────────────────────────────────────────────
// Ids are the literal words; a stored record naming one always comes back as
// the app's definition, so a built-in's name and glyph cannot drift on disk.

inline constexpr std::string_view kHomeId = "home";
inline constexpr std::string_view kSettingsId = "settings";
inline constexpr std::string_view kBlockedId = "blocked";
inline constexpr std::string_view kReviewId = "review";
inline constexpr std::string_view kPinnedId = "pinned";
inline constexpr std::string_view kArchivedId = "archived";
inline constexpr std::string_view kSnoozedId = "snoozed";
inline constexpr std::string_view kAutomationsId = "automations";
inline constexpr std::string_view kArtifactsId = "artifacts";
inline constexpr std::string_view kSpacesId = "spaces";

// The panel registry, in the reference's declaration order, limited to the
// surfaces this client actually has. Calendar, Task board and chat aren't
// rows here: there's no pane behind them yet, and a row that opens a
// placeholder lies about what the app can do. Artifacts opens its library
// and Spaces its board, which draws only while the Spaces list holds one;
// Automations still
// carves the catalog's automation-born roots, because that board's wire
// isn't something this client can read yet.
inline const std::vector<SavedView>& built_ins() {
    const auto make = [](std::string_view id, const char* name,
                         const char* glyph, Scope scope, Attention attention,
                         bool panel) {
        SavedView v;
        v.id = id; v.name = name; v.glyph = glyph; v.scope = scope;
        v.attention = attention; v.builtIn = true; v.defaultPanel = panel;
        return v;
    };
    static const std::vector<SavedView> defs = [&] {
        std::vector<SavedView> defs = {
        make(kHomeId, "Home", "house", Scope::Catalog, Attention::Any, true),
        make(kSettingsId, "Settings", "settings", Scope::Settings, Attention::Any, false),
        make(kBlockedId, "Blocked", "hand", Scope::Catalog, Attention::Blocked, true),
        make(kReviewId, "Review", "check_circle", Scope::Catalog, Attention::Review, false),
        make(kPinnedId, "Pinned", "pin", Scope::Pinned, Attention::Any, false),
        make(kArchivedId, "Archived", "archive", Scope::Archived, Attention::Any, true),
        make(kSnoozedId, "Snoozed", "moon", Scope::Snoozed, Attention::Any, true),
        make(kAutomationsId, "Automations", "gears", Scope::Automations, Attention::Any, true),
        make(kArtifactsId, "Artifacts", "doc", Scope::Pane, Attention::Any, true),
        make(kSpacesId, "Spaces", "people", Scope::Spaces, Attention::Any, true),
    };
    // A Pane shelf names the reserved surface it opens, written once here
    // so the row and its pane can't disagree about the id.
        for (SavedView& v : defs)
            if (v.id == kArtifactsId) v.surface = ecs::model::surface_tab_id(ecs::model::Surface::Artifacts);
        return defs;
    }();
    return defs;
}

[[nodiscard]] inline const SavedView* built_in(std::string_view id) {
    for (const auto& v : built_ins())
        if (v.id == id) return &v;
    return nullptr;
}

[[nodiscard]] inline int built_in_rank(std::string_view id) {
    const auto& defs = built_ins();
    for (std::size_t i = 0; i < defs.size(); ++i)
        if (defs[i].id == id) return static_cast<int>(i);
    return -1;
}

// ── Matching ──────────────────────────────────────────────────────────────

template <typename Row>
[[nodiscard]] inline bool attention_keeps(Attention a, const Row& s) {
    switch (a) {
        case Attention::Any: return true;
        case Attention::Blocked: return ecs::model::in_blocked_view(s);
        case Attention::Review: return ecs::model::in_review_view(s);
    }
    return true;
}

[[nodiscard]] inline std::string_view trimmed(std::string_view s) {
    const auto ws = " \t\r\n";
    const auto b = s.find_first_not_of(ws);
    if (b == std::string_view::npos) return {};
    const auto e = s.find_last_not_of(ws);
    return s.substr(b, e - b + 1);
}

[[nodiscard]] inline bool contains_ci(std::string_view hay, std::string_view needle) {
    if (needle.empty()) return true;
    if (needle.size() > hay.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < needle.size() && ok; ++j)
            ok = fmtutil::lower_ch(hay[i + j]) == fmtutil::lower_ch(needle[j]);
        if (ok) return true;
    }
    return false;
}

// Whether a shelf shows this thread. Scope decides the list (pinned and
// archived read the catalog through their own predicate; the catalog shelves
// exclude archived threads, as the sidebar already does); then attention,
// then workspace, then the query against the displayed title.
template <typename Row>
[[nodiscard]] inline bool keeps(
    const SavedView& v, const Row& s,
    const sidebar_query::Query::Facts& facts, std::int64_t now = 0) {
    switch (v.scope) {
        case Scope::Settings:
        case Scope::Pane: return false;
        case Scope::Pinned:
            if (!ecs::model::in_starred_view(s)) return false;
            break;
        case Scope::Archived:
            if (!ecs::model::in_archived_view(s)) return false;
            break;
        case Scope::Snoozed:
            // Snooze membership lives in the inbox store, not on the row;
            // the carve partitions it and this predicate only refuses the
            // archived rows the panel never shows.
            if (ecs::model::is_archived(s)) return false;
            break;
        case Scope::Automations:
            if (ecs::model::is_archived(s) ||
                !api::origin::is_automation_born(s.origin_application, s.title,
                                                 s.title_is_human))
                return false;
            break;
        case Scope::Spaces:
        case Scope::Catalog:
            if (v.scope == Scope::Catalog && ecs::model::is_archived(s)) return false;
            break;
    }
    if (!attention_keeps(v.attention, s)) return false;
    if (!v.workspace.empty() && s.folder != v.workspace) return false;
    if (trimmed(v.query).empty()) return true;
    // The one grammar, with two view rules: free text is title-only in a
    // carve even though the live query can search content, and in: is
    // unanswered because a carve has no sections yet. Operators a reader
    // saved are real filters now, not words a title had to contain.
    if (v.schema < 2)
        return contains_ci(fmtutil::display_title_view(s.title), trimmed(v.query));
    const std::int64_t at = now > 0 ? now : facts.updatedAt;
    // Parsed once a query a day, not once a row: a carve asks this about
    // every session in the catalog. The day and the parsed query both stay
    // cached by reference; localtime/mktime, a Query copy and an in:-filter
    // erase per row were most of a Saved views opening.
    struct Day { std::int64_t start = 0, end = 0; };
    thread_local Day day;
    if (at < day.start || at >= day.end) {
        day.start = sidebar_query::local_midnight(at, 0);
        day.end = sidebar_query::local_midnight(day.start, 1);
    }
    // Keyed by the query and the day as themselves: spelling them
    // into one string allocated a key for every row of every view,
    // which is exactly the walk the cache exists to make cheap.
    struct Cached {
        std::string query;
        std::int64_t day = 0;
        sidebar_query::Query parsed;
    };
    static std::vector<Cached> cache;
    auto hit = std::find_if(cache.begin(), cache.end(), [&](const Cached& e) {
        return e.day == day.start && e.query == v.query;
    });
    if (hit == cache.end()) {
        auto q = sidebar_query::parse(
            v.query, at, sidebar_query::Availability::in_this_client());
        std::erase_if(q.filters, [](const sidebar_query::Query::Filter& f) {
            return f.kind == sidebar_query::Query::Kind::In;
        });
        if (cache.size() > 64) cache.clear();
        cache.push_back(Cached{v.query, day.start, std::move(q)});
        hit = std::prev(cache.end());
    }
    const sidebar_query::Query& q = hit->parsed;
    if (!q.admitsRow(facts)) return false;
    return q.text.empty() ||
           contains_ci(fmtutil::display_title_view(s.title), q.text);
}

[[nodiscard]] inline bool keeps(const SavedView& v, const api::SessionSummary& s) {
    return keeps(v, s, ecs::model::search_facts(s));
}

struct AttentionCounts {
    int home = 0;     // blocked + review
    int blocked = 0;
    int review = 0;
};

[[nodiscard]] inline AttentionCounts attention_counts(
    const std::vector<api::SessionSummary>& sessions) {
    AttentionCounts c;
    for (const auto& s : sessions) {
        if (ecs::model::is_archived(s)) continue;
        if (ecs::model::in_blocked_view(s)) ++c.blocked;
        else if (ecs::model::in_review_view(s)) ++c.review;
    }
    c.home = c.blocked + c.review;
    return c;
}

// ── Drafting a new shelf from what is on screen ───────────────────────────

inline constexpr std::string_view kDraftGlyph = "filter";
inline constexpr std::string_view kNameSeparator = " \xc2\xb7 ";  // " · "

[[nodiscard]] inline bool usable_name(std::string_view name) {
    return !trimmed(name).empty();
}

// "<workspace leaf> · <view name> · <query>", each part only when present;
// "Filter" when none is.
[[nodiscard]] inline std::string derived_name(const SavedView& current,
                                              std::string_view workspace,
                                              std::string_view query) {
    std::vector<std::string> parts;
    if (!workspace.empty()) {
        const auto slash = workspace.find_last_of('/');
        std::string_view leaf =
            slash == std::string_view::npos ? workspace : workspace.substr(slash + 1);
        parts.emplace_back(leaf.empty() ? workspace : leaf);
    }
    if (!current.name.empty()) parts.push_back(current.name);
    if (const std::string q(trimmed(query)); !q.empty()) parts.push_back(q);
    if (parts.empty()) return "Filter";
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) out += kNameSeparator;
        out += parts[i];
    }
    return out;
}

// A fresh id: not a built-in word, unique per process. Callers may replace
// `salt` with a real random source; the store refuses a duplicate id anyway.
[[nodiscard]] inline std::string fresh_id(std::uint64_t salt = 0) {
    static std::uint64_t counter = 0;
    const auto now = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    char buf[40];
    std::snprintf(buf, sizeof buf, "v-%016llx-%04llx",
                  static_cast<unsigned long long>(now ^ salt),
                  static_cast<unsigned long long>(++counter & 0xffff));
    return buf;
}

[[nodiscard]] inline SavedView make_from(const SavedView& current,
                                         std::string_view workspace,
                                         std::string_view query,
                                         std::string_view name,
                                         std::string id = fresh_id()) {
    SavedView v;
    v.id = std::move(id);
    v.name = trimmed(name);
    v.glyph = std::string(kDraftGlyph);
    v.scope = current.scope;
    v.attention = current.attention;
    v.workspace = std::string(workspace);
    // The shelf query leads, then the typed one: saving from a view keeps
    // what that view already meant.
    v.query = trimmed(current.query);
    if (const std::string typed(trimmed(query)); !typed.empty())
        v.query += (v.query.empty() ? "" : " ") + typed;
    v.builtIn = false;
    v.schema = 2;
    if (v.query.find("is:unread") != std::string::npos ||
        v.query.find("is:mention") != std::string::npos)
        v.badge = "unread";
    return v;
}

// Auto-naming joins filter phrases with " · ", quotes free text, and
// falls back to "New view". The editor shows a muted "auto" while the
// name still comes from here.
[[nodiscard]] inline std::string auto_name(std::string_view query,
                                           std::int64_t now = 0) {
    const auto q = sidebar_query::parse(
        query, now, sidebar_query::Availability::in_this_client());
    std::vector<std::string> parts;
    for (const auto& f : q.filters) {
        std::string phrase;
        const std::string values = [&] {
            std::string out;
            for (std::size_t i = 0; i < f.values.size(); ++i) {
                if (i) out += " or ";
                out += f.values[i];
            }
            return out;
        }();
        if (f.op == "in") phrase = "In " + values;
        else if (f.op == "from") phrase = "From " + values;
        else if (f.op == "tag") phrase = "Tagged " + values;
        else if (f.op == "space") phrase = "In Space " + values;
        else if (f.op == "has") phrase = "With " + values;
        else if (f.op == "is" && values == "needs-me") phrase = "Needs me";
        else if (f.op == "is") phrase = values;
        else phrase = f.raw;
        if (f.negated) phrase = "Not " + phrase;
        if (!phrase.empty()) parts.push_back(phrase);
    }
    if (!q.text.empty()) parts.push_back("\xe2\x80\x9c" + q.text + "\xe2\x80\x9d");
    if (parts.empty()) return "New view";
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) out += kNameSeparator;
        out += parts[i];
    }
    return out;
}

// ── The store ─────────────────────────────────────────────────────────────

class Store {
   public:
    Store() : Store({}, {}) {}

    // The reference's seeding: stored records in their stored order, a
    // built-in id always replaced by the app's definition, a stored record
    // CLAIMING to be built-in under an unknown id dropped, then every
    // built-in not present and not remembered as removed appended in
    // definition order.
    Store(std::vector<SavedView> stored, std::vector<std::string> removedBuiltIns)
        : removed_(std::move(removedBuiltIns)) {
        std::sort(removed_.begin(), removed_.end());
        removed_.erase(std::unique(removed_.begin(), removed_.end()), removed_.end());
        for (auto& entry : stored) {
            if (const SavedView* def = built_in(entry.id)) {
                if (find(def->id) == nullptr) views_.push_back(*def);
            } else if (!entry.builtIn && !entry.id.empty() && find(entry.id) == nullptr) {
                views_.push_back(std::move(entry));
            }
        }
        for (const auto& def : built_ins())
            if (def.defaultPanel && find(def.id) == nullptr && !is_removed(def.id))
                views_.push_back(def);
    }

    [[nodiscard]] const std::vector<SavedView>& shelves() const { return views_; }
    [[nodiscard]] const std::vector<SavedView>& all() const { return views_; }
    [[nodiscard]] const std::vector<std::string>& removed_built_ins() const { return removed_; }

    [[nodiscard]] const SavedView* find(std::string_view id) const {
        for (const auto& v : views_)
            if (v.id == id) return &v;
        return nullptr;
    }

    // The shelf to show for a selection that may name nothing (or nothing
    // that still exists): Home when present, else the first shelf, else the
    // Home definition itself.
    [[nodiscard]] const SavedView& resolve(std::optional<std::string_view> id) const {
        if (id)
            if (const SavedView* v = find(*id)) return *v;
        if (const SavedView* home = find(kHomeId)) return *home;
        if (!views_.empty()) return views_.front();
        return built_ins().front();
    }

    // False for a duplicate id, an empty id, or a name usable_name() refuses:
    // the UI shows its prompt again rather than dropping the save silently.
    bool add(SavedView v) {
        if (v.id.empty() || find(v.id) != nullptr) return false;
        if (!usable_name(v.name)) return false;
        v.name = trimmed(v.name);
        views_.push_back(std::move(v));
        return true;
    }

    // User views only: a built-in is its definition and cannot be edited.
    bool update(const SavedView& v) {
        if (v.builtIn || built_in(v.id) != nullptr) return false;
        // An edit owes a usable name the same as an add does, or the
        // editor stores a blank dropdown row and closes over it.
        if (!usable_name(v.name)) return false;
        for (auto& existing : views_)
            if (existing.id == v.id) {
                existing = v;
                return true;
            }
        return false;
    }

    // Allowed on a built-in; the removal is remembered so seeding does not
    // bring it straight back. restore_built_in / restore_defaults undo it.
    bool remove(std::string_view id) {
        const auto it = std::find_if(views_.begin(), views_.end(),
                                     [&](const SavedView& v) { return v.id == id; });
        if (it == views_.end()) return false;
        if (it->builtIn && !is_removed(it->id)) {
            removed_.push_back(it->id);
            std::sort(removed_.begin(), removed_.end());
        }
        views_.erase(it);
        return true;
    }

    // Re-inserted before the first shelf whose built-in rank is higher, so
    // the defaults keep their order among themselves wherever the reader's
    // own shelves sit.
    bool restore_built_in(std::string_view id) {
        const SavedView* def = built_in(id);
        if (def == nullptr || find(id) != nullptr) return false;
        const int rank = built_in_rank(id);
        auto at = views_.end();
        for (auto it = views_.begin(); it != views_.end(); ++it) {
            const int r = built_in_rank(it->id);
            if (r > rank) {
                at = it;
                break;
            }
        }
        views_.insert(at, *def);
        removed_.erase(std::remove(removed_.begin(), removed_.end(), std::string(id)),
                       removed_.end());
        return true;
    }

    // User views only; trimmed; a no-op rename says false.
    bool rename(std::string_view id, std::string_view name) {
        const std::string wanted(trimmed(name));
        if (wanted.empty()) return false;
        for (auto& v : views_)
            if (v.id == id) {
                if (v.builtIn || built_in(v.id) != nullptr || v.name == wanted) return false;
                v.name = wanted;
                return true;
            }
        return false;
    }

    // Duplicate inserts "<name> copy" after the original.
    std::string duplicate(std::string_view id) {
        for (std::size_t i = 0; i < views_.size(); ++i) {
            if (views_[i].id != id || views_[i].builtIn) continue;
            SavedView copy = views_[i];
            copy.id = fresh_id();
            copy.name += " copy";
            views_.insert(views_.begin() + static_cast<std::ptrdiff_t>(i + 1), copy);
            return copy.id;
        }
        return {};
    }
    bool set_hidden(std::string_view id, bool hidden) {
        for (auto& v : views_)
            if (v.id == id && !v.builtIn) { v.hidden = hidden; return true; }
        return false;
    }

    bool move(std::size_t from, std::size_t to) {
        if (from >= views_.size() || to >= views_.size() || from == to) return false;
        SavedView moved = std::move(views_[from]);
        views_.erase(views_.begin() + static_cast<std::ptrdiff_t>(from));
        views_.insert(views_.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
        return true;
    }

    // How many came back. Defaults only: restoring them doesn't bring
    // back Settings or Review, which a fresh install never showed.
    int restore_defaults() {
        int restored = 0;
        for (const auto& def : built_ins())
            if (def.defaultPanel && find(def.id) == nullptr && restore_built_in(def.id))
                ++restored;
        return restored;
    }

    [[nodiscard]] bool has_deleted_built_ins() const {
        for (const auto& def : built_ins())
            if (def.defaultPanel && find(def.id) == nullptr) return true;
        return false;
    }

    // The panels not on screen, in registry order: what the "N hidden"
    // line counts and what its Manage menu can bring back.
    [[nodiscard]] hanabi::SmallVector<const SavedView*, 12> hidden_panels() const {
        hanabi::SmallVector<const SavedView*, 12> out;
        for (const auto& def : built_ins())
            if (find(def.id) == nullptr) out.push_back(&def);
        return out;
    }

    // The panel a stored name may carve the list with, or Home. A name the
    // store no longer has is the usual case -- the panel was hidden while it
    // was lit, and hiding removes its record -- and a saved view's id isn't
    // a panel either, since views stand on panels rather than replacing
    // them. Spaces is a board and Settings is a pane, so neither carves the
    // list whatever an older build stored. Anything else would open the app
    // on a filtered list with no row lit to explain it.
    [[nodiscard]] std::string restored_panel(std::string_view id) const {
        const SavedView* v = find(id);
        return v != nullptr && v->builtIn && v->scope != Scope::Pane &&
                       id != kSpacesId && id != kSettingsId
                   ? std::string(id)
                   : std::string(kHomeId);
    }

    // Show a hidden panel again, at its registry rank among the built-ins.
    bool show_panel(std::string_view id) { return restore_built_in(id); }

    // Hide a panel. The record goes and the id joins the removed list, so
    // seeding doesn't bring a default straight back.
    bool hide_panel(std::string_view id) { return remove(id); }

    // Reorder built-in panels among themselves. Custom views keep their
    // stored slots, because they aren't panels and don't draw here.
    bool move_panel(std::string_view id, int delta) {
        std::vector<std::size_t> slots;
        for (std::size_t i = 0; i < views_.size(); ++i)
            if (views_[i].builtIn) slots.push_back(i);
        std::size_t at = slots.size();
        for (std::size_t i = 0; i < slots.size(); ++i)
            if (views_[slots[i]].id == id) at = i;
        if (at == slots.size()) return false;
        const long to = static_cast<long>(at) + delta;
        if (to < 0 || to >= static_cast<long>(slots.size())) return false;
        std::vector<SavedView> panels;
        for (std::size_t i : slots) panels.push_back(views_[i]);
        SavedView moved = std::move(panels[at]);
        panels.erase(panels.begin() + static_cast<std::ptrdiff_t>(at));
        panels.insert(panels.begin() + to, std::move(moved));
        for (std::size_t i = 0; i < slots.size(); ++i) views_[slots[i]] = std::move(panels[i]);
        return true;
    }

   private:
    [[nodiscard]] bool is_removed(std::string_view id) const {
        return std::find(removed_.begin(), removed_.end(), std::string(id)) != removed_.end();
    }

    std::vector<SavedView> views_;
    std::vector<std::string> removed_;
};

}  // namespace hanabi::views
