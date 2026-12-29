#pragma once

// ---------------------------------------------------------------------------
// The sidebar list, carved: one pass over the catalog decides which panel a
// thread belongs to, which section of that panel holds it, and in what order
// the section reads. The renderer draws the sections it is handed and makes
// no membership decision of its own, so a panel click, a badge and a row can
// never disagree about where a thread lives.
//
// The shapes, from the reference:
//
//   * A built-in panel CARVES the list under it. Blocked doesn't open a
//     digest somewhere else while the sidebar goes on showing Home.
//   * Home under Status is Pinned, Needs you, Recents, Archived. Needs you
//     lifts unhandled attention rows out of every bucket except Pinned and
//     Archived, and they leave the sections they came from. Archived is a
//     real section that pages fifty at a time; pinned archived rows stay in
//     Pinned and don't count there.
//   * Away from Home, Status means Waiting on you, Working, Finished, with
//     the waiting rows longest-waiting first.
//   * Settled sits between the live list and Archived on Home and in a
//     saved view. It's this Mac's filing for finished work, so a settled
//     thread leaves Needs you, Blocked and Review, and any new activity
//     brings it back. core/thread_settlement.h owns the decision; the
//     carve only asks it once a row and files the answer.
//   * A thread group lifts its live threads out of whatever grouping
//     is in force, under Pinned and above Needs you. That's the whole
//     point of a group: one Space's thread beside another's, without
//     switching the list to a grouping that hides the Spaces. A pin,
//     a snooze, Settled and Archived still say the more specific
//     thing, so none of them gives a row up to a group.
//   * Hidden threads have three layers (explicit metadata, a title pattern,
//     automation birth) and one predicate answers for the list, the rail,
//     the badges and the alerts, so a thread the sidebar hides doesn't
//     chime either.
//   * Ordinary sections aren't capped by count. The window in the renderer
//     bounds what a frame builds; a cap here would hide rows the reader
//     asked for behind a button that costs a row to save rows.
//
// AND THEN IT KEEPS THE ANSWER. With no query the carve is a pure function
// of the catalog revision and the options, and the catalog already
// publishes a revision that every mutation bumps, which is also what makes
// the cached SessionSummary* safe. A query reuses its carve only when
// the hooks publish the content-index, read-state, Space, child-catalog
// and calendar revisions it read; an unversioned test hook still rebuilds.
//
// tests/unit/test_sidebar_buckets.cpp holds the carve section by section.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../core/chat_provider_id.h"
#include "../core/thread_groups.h"
#include "../api/types.h"
#include "../search/message_index.h"
#include "../core/sidebar_query.h"
#include "../util/format.h"
#include "../util/prof.h"
#include "thread_model.h"
#include "thread_settlement.h"

namespace ecs::model {

inline bool is_named_folder(const std::string& folder) {
    return !folder.empty() && folder != "recent";
}

enum class Grouping { Space, Folder, Status, Flat, Origin, Node };

inline Grouping grouping_from(std::string_view s) {
    if (s == "folder") return Grouping::Folder;
    if (s == "status") return Grouping::Status;
    if (s == "flat") return Grouping::Flat;
    if (s == "origin") return Grouping::Origin;
    if (s == "node") return Grouping::Node;
    return Grouping::Space;
}
inline const char* grouping_name(Grouping g) {
    switch (g) {
        case Grouping::Folder: return "folder";
        case Grouping::Status: return "status";
        case Grouping::Flat: return "flat";
        case Grouping::Origin: return "origin";
        case Grouping::Node: return "node";
        case Grouping::Space: break;
    }
    return "space";
}
// Only-ungrouped has something to keep under Folder, Space and Node. A flat
// list groups nothing, every thread has a status, and the origin facet is
// total, so those three keep a disabled menu item that explains itself.
inline bool grouping_has_ungrouped(Grouping g) {
    return g == Grouping::Space || g == Grouping::Folder || g == Grouping::Node;
}

inline bool is_origin_section(const std::string& key) { return key.rfind("origin:", 0) == 0; }
inline bool is_node_section(const std::string& key) { return key.rfind("node:", 0) == 0; }
inline bool is_space_section(const std::string& key) { return key.rfind("space:", 0) == 0; }
inline bool is_web_folder_section(const std::string& key) { return key.rfind("folder:", 0) == 0; }
inline bool is_group_section(const std::string& key) {
    return hanabi::thread_groups::is_group_section(key);
}
// A configured provider's chats. The carve files them; the renderer only
// asks which sections belong in the fixed band instead of the list.
inline bool is_chat_section(const std::string& key) {
    return api::chat_provider::provider_of_section(key).has_value();
}

// How a provider's chats read: its main chat first, then the rest by
// when they last moved.
//
// This isn't the sidebar's sort choice, on purpose. A provider section
// is a small band with its own scroller, and the main chat is the one
// conversation the service itself keeps at its root -- burying it
// under a week's side chats because an import stamped them newer, or
// because the reader sorts backend threads oldest-first, makes the
// band answer a question nobody asked it. Needs-you-first doesn't
// reach in either, for the same reason Needs you has its own order:
// the section says where the main chat is and what moved lately.
//
// The importer writes the main chat as `<provider>-main` (`muse-main`
// for the one setup Hanabi ships), and the id wins where it exists. A
// chat simply titled "Main chat" stands in only when no id claims the
// place, so renaming a side chat can't demote the real one. Exactly
// one row is main either way.
//
// A hand-arranged prefix still orders the rest, because dragging rows
// is the reader saying something the clock doesn't know, but it can't
// move the main chat out of first place: the renderer lifts the main
// chat back after applying the drag order. A search is the one state
// that re-ranks the whole section, because there the reader asked
// what matched, not where things live.
inline const api::SessionSummary* main_chat_of(
    const std::vector<const api::SessionSummary*>& rows) {
    const api::SessionSummary* titled = nullptr;
    for (const auto* row : rows) {
        const auto parsed = api::chat_provider::parse(row->id);
        if (!parsed) continue;
        if (parsed->chat == parsed->provider + "-main" ||
            parsed->chat == "main")
            return row;
        if (row->title == "Main chat" &&
            (titled == nullptr || row->updated_at > titled->updated_at ||
             (row->updated_at == titled->updated_at && row->id < titled->id)))
            titled = row;
    }
    return titled;
}

inline void sort_chat_rows(std::vector<const api::SessionSummary*>& rows) {
    const api::SessionSummary* main = main_chat_of(rows);
    std::sort(rows.begin(), rows.end(),
              [main](const api::SessionSummary* a,
                     const api::SessionSummary* b) {
                  if ((a == main) != (b == main)) return a == main;
                  if (a->updated_at != b->updated_at)
                      return a->updated_at > b->updated_at;
                  return a->id < b->id;
              });
}

// The main chat back to the front, with everything else keeping the
// order it had. The renderer calls this after a drag order, which is
// the only thing that can have moved it.
inline void lift_main_chat(std::vector<const api::SessionSummary*>& rows) {
    const api::SessionSummary* main = main_chat_of(rows);
    if (main == nullptr) return;
    const auto at = std::find(rows.begin(), rows.end(), main);
    if (at != rows.end()) std::rotate(rows.begin(), at, at + 1);
}

// The single section a thread belongs to where the grouping has one. Node
// is deliberately absent: a thread attached to several machines appears
// under each of them, so it has no single answer and the carve below files
// it once per attachment. Space no longer falls back to a workspace folder;
// Personal holds everything unfiled, which is what the reference draws.
inline const std::string& section_of(const api::SessionSummary& s,
                                     Grouping g = Grouping::Space) {
    static const std::string kNone;
    static std::unordered_map<std::string, std::string> origins;
    switch (g) {
        case Grouping::Folder: return s.web_folder;
        case Grouping::Status:
        case Grouping::Flat:
        case Grouping::Node: return kNone;
        case Grouping::Origin: {
            auto it = origins.find(s.origin_application);
            if (it == origins.end())
                it = origins.emplace(
                         s.origin_application,
                         std::string("origin:").append(api::origin::term_of(s.origin_application)))
                         .first;
            return it->second;
        }
        case Grouping::Space: break;
    }
    return s.space_group;
}

// --- The hidden layers ------------------------------------------------------
//
// Explicit hidden metadata first, and a pin doesn't rescue it. Then the
// reader's title pattern, whose default is a prefix rather than a real
// regex walk over every row; an invalid pattern hides nothing, because a
// typo in Settings shouldn't empty the sidebar. Role-hidden workers arrive
// carrying the explicit flag, so they need no layer of their own here.
inline constexpr std::string_view kDefaultHidePattern = "^hide-this-session-";
inline constexpr std::string_view kHideTitlePrefix = "hide-this-session-";

inline bool title_is_hidden(std::string_view title, std::string_view pattern) {
    if (pattern.empty()) return false;
    if (pattern == kDefaultHidePattern)
        return title.substr(0, kHideTitlePrefix.size()) == kHideTitlePrefix;
    // A custom pattern is the catalog's hot predicate: the carve, badges,
    // palette, rail and alerts all ask it about the same titles. libc++
    // recompiled the regex for every question -- 1.64 million allocations
    // in one panel click at 3,606 sessions -- and even a compiled search
    // costs about 3 us a title. Compile the one current pattern once and
    // remember its verdict by title; changing the pattern drops both.
    struct TitleHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view v) const {
            return std::hash<std::string_view>{}(v);
        }
    };
    struct Cache {
        std::string pattern;
        std::optional<std::regex> compiled;
        std::unordered_map<std::string, bool, TitleHash, std::equal_to<>> verdicts;
    };
    thread_local Cache cache;
    if (cache.pattern != pattern) {
        cache.pattern = std::string(pattern);
        cache.compiled.reset();
        cache.verdicts.clear();
        try {
            cache.compiled.emplace(cache.pattern);
        } catch (const std::regex_error&) {
            return false;
        }
    }
    if (!cache.compiled) return false;
    if (const auto it = cache.verdicts.find(title);
        it != cache.verdicts.end())
        return it->second;
    const bool hidden =
        std::regex_search(title.begin(), title.end(), *cache.compiled);
    if (cache.verdicts.size() >= 32768) cache.verdicts.clear();
    cache.verdicts.emplace(std::string(title), hidden);
    return hidden;
}

// A hidden thread that's shown anyway doesn't wear the machinery in its
// title.
inline std::string_view display_title_without_hide_prefix(std::string_view title) {
    if (title.substr(0, kHideTitlePrefix.size()) == kHideTitlePrefix)
        return title.substr(kHideTitlePrefix.size());
    return title;
}

struct VisibilityRules {
    bool showHidden = false;
    std::string hidePattern = std::string(kDefaultHidePattern);
    bool showAutomation = false;
};

template <typename Row>
inline bool is_hidden_session(const Row& s,
                              const VisibilityRules& rules) {
    if (rules.showHidden) return false;
    return s.hidden || title_is_hidden(s.title, rules.hidePattern);
}

// Searching for the machinery by name lifts the automation layer. The
// query arrives lowercased, so these are spelled the way it reads.
inline bool query_asks_for_automations(std::string_view q) {
    const std::string low = hanabi::sidebar_query::lowered_str(q);
    return low.find("machine_run_") != std::string::npos ||
           low.find("automation run") != std::string::npos;
}
inline bool query_asks_for_automations(const hanabi::sidebar_query::Query& q) {
    if (q.asks_for_automation_origin()) return true;
    const std::string low = hanabi::sidebar_query::lowered_str(q.text);
    return low.rfind("machine_run_", 0) == 0 ||
           low.rfind("automation run", 0) == 0;
}

// The shared predicate. The list asks it per row, the rail asks it for its
// dots, and the alert path asks it about a thread's root before posting,
// chiming or badging anything. Archived and snoozed aren't hidden in this
// sense — they have panels of their own — so callers that care say so.
template <typename Row>
inline bool sidebar_visible(const Row& s,
                            const VisibilityRules& rules,
                            bool queryLiftsAutomations = false) {
    if (is_hidden_session(s, rules)) return false;
    if (!s.starred && !rules.showAutomation && !queryLiftsAutomations &&
        api::origin::is_automation_born(s.origin_application, s.title,
                                                 s.title_is_human))
        return false;
    return true;
}

inline bool title_matches(const std::string& title, const std::string& q) {
    return q.empty() || fmtutil::contains_lower(title, q);
}

// --- The carve's inputs and outputs -----------------------------------------

struct ListOptions {
    // home, blocked, review, pinned, archived, snoozed, automations,
    // spaces, or custom (a saved view's keep function decides membership).
    std::string shelf = "home";
    Grouping grouping = Grouping::Space;
    bool onlyUngrouped = false;
    VisibilityRules visibility;
    std::string sortOrder = "activity";
    bool needsYouFirst = false;
    // Threads parked by a snooze that hasn't woken. Membership lives here
    // rather than in the summary because the inbox store owns it.
    std::set<std::string> snoozed;
    // The settlement rules, the reader's per-thread records, and the
    // rounded clock they read. The automatic half is derived here
    // rather than stored, so this is the whole input and the equality
    // below is what rebuilds the list when a thread crosses the line.
    hanabi::settlement::Inputs settlement;
    // Every visible Space and web folder, in the order their lists already
    // carry, so an empty Space still gets its section and a folder the
    // reader made doesn't vanish for being empty.
    std::vector<std::string> spaceKeys;
    std::vector<std::string> folderKeys;
    // The reader's thread groups, empty while the setting is off --
    // the carve shouldn't have to know a switch exists to draw an
    // ordinary list.
    hanabi::thread_groups::Store threadGroups;
    // The configured chat providers, in the file's order, as section key
    // and display name. Their chats are ordinary catalog rows, and the
    // carve is what keeps them out of Personal: a chat with a model
    // server somebody configured isn't a thread on the backend, and
    // filing it as one would be the sidebar claiming otherwise.
    std::vector<std::pair<std::string, std::string>> chatSections;
    // Search scope, from the Filter menu. Content on, sub-agents and
    // settings off, archived on for an existing install.
    bool searchContent = true;
    bool includeSubagents = false;
    bool includeArchived = true;

    bool operator==(const ListOptions& o) const {
        return shelf == o.shelf && grouping == o.grouping &&
               onlyUngrouped == o.onlyUngrouped &&
               visibility.showHidden == o.visibility.showHidden &&
               visibility.hidePattern == o.visibility.hidePattern &&
               visibility.showAutomation == o.visibility.showAutomation &&
               sortOrder == o.sortOrder && needsYouFirst == o.needsYouFirst &&
               snoozed == o.snoozed && settlement == o.settlement &&
               spaceKeys == o.spaceKeys &&
               folderKeys == o.folderKeys && threadGroups == o.threadGroups &&
               chatSections == o.chatSections &&
               searchContent == o.searchContent &&
               includeSubagents == o.includeSubagents &&
               includeArchived == o.includeArchived;
    }
};

struct ListSection {
    ListSection() = default;
    ListSection(std::string k, std::string t) : key(std::move(k)), title(std::move(t)) {}
    std::string key;
    // Empty when the renderer resolves the name (a Space, a folder, a node).
    std::string title;
    std::vector<const api::SessionSummary*> members;
    bool archived = false;
    bool headerless = false;
    // Zero draws the whole section through the renderer's window. A
    // positive page is the reference's own paging, and Archived's fifty is
    // the only one an ordinary list has.
    int page = 0;
    // The sentence this section shows when it's open and empty. Empty means
    // the section simply doesn't draw while it holds nothing.
    std::string emptyNote;
    // While searching: how many rows this section held before the query,
    // so its header can read matched N of M. -1 when not searching.
    int totalBeforeQuery = -1;
    // The section's true size when `members` is only the page somebody
    // asked to see (Archived hydrates its prefix from disk). -1 means
    // the members are the whole section.
    int total = -1;
    [[nodiscard]] int size() const {
        return total >= 0 ? total : static_cast<int>(members.size());
    }
};

// The archived catalog on disk, as the carve needs it: a generation to
// cache by, a scan that unpacks a row at a time, and how many rows the
// reader has actually asked to see. Archived rows only ever land in
// one section, so the carve keeps that section's answer apart from the
// hot catalog's -- a feed delta about a live thread shouldn't rescan
// history, and the cache key says exactly what would change it.
struct ColdRows {
    std::uint64_t generation = 0;
    std::size_t limit = 0;            // 0: every admitted row (a search)
    std::vector<std::string> pinned;  // hand-arranged ids, always kept
    std::function<void(const std::function<void(const api::SessionSummary&)>&)>
        scan;
    // Archived children, read only by a search that asked for children.
    // An ordinary list never listed them -- they live under their
    // parents -- so it doesn't pay to scan them either.
    std::uint64_t childGeneration = 0;
    std::function<void(const std::function<void(const api::SessionSummary&)>&)>
        childScan;
    // The same archive as probes, when the caller can offer it: views
    // into the mapped file, with the app's own overlays (Space filing,
    // a learned creation time) already on them. A carve without a saved
    // view selects on these and hydrates only the rows it kept, because
    // unpacking 76,000 summaries to show fifty -- or to reject nearly
    // all of them on a keystroke -- was the archive's whole cost.
    // `hydrate` answers one kept id, dressed the way the scan would
    // have dressed it.
    std::function<void(
        const std::function<void(const api::catalog_packed::Probe&)>&)>
        scanProbes;
    std::function<void(
        const std::function<void(const api::catalog_packed::Probe&)>&)>
        childScanProbes;
    std::function<std::optional<api::SessionSummary>(std::string_view, bool)>
        hydrate;
};

// What the carve asks the message index and the app. One set of hooks, so
// a test can drive the buckets with a real index and the sidebar passes
// the shared one; nothing here opens a file.
struct SearchHooks {
    std::function<bool(std::string_view, const hanabi::sidebar_query::Query&)>
        content;
    std::function<int(const std::string&, const std::string&,
                      const hanabi::sidebar_query::Query&)>
        tier;
    // The facts only the app knows: Space name, unread, index link facts.
    std::function<void(const api::SessionSummary&,
                       hanabi::sidebar_query::Query::Facts&)>
        enrich;
    // The same facts for a packed probe, so an operator query doesn't
    // have to unpack a row to learn whether it's unread.
    std::function<void(const api::catalog_packed::Probe&,
                       hanabi::sidebar_query::Query::Facts&)>
        enrichProbe;
    // What content, enrichment and children were read from. Empty means
    // the caller publishes no revision, so a query cannot reuse a carve.
    std::string revision;
};

inline constexpr int kArchivedPage = 50;

class SidebarBuckets {
   public:
    using KeepFn = std::function<bool(const api::SessionSummary&,
                                      const hanabi::sidebar_query::Query::Facts&)>;
    using KeepProbeFn = std::function<bool(
        const api::catalog_packed::Probe&,
        const hanabi::sidebar_query::Query::Facts&)>;

    bool rebuild(std::uint64_t catalogRevision,
                 const std::vector<api::SessionSummary>& sessions,
                 const std::string& q, const ListOptions& options,
                 const SearchHooks& hooks, const KeepFn& keep = {},
                 const std::string& keepKey = {},
                 const std::vector<api::SessionSummary>* children = nullptr,
                 const ColdRows* cold = nullptr,
                 const KeepProbeFn& keepProbe = {}) {
        const std::string coldIdentity =
            cold == nullptr
                ? std::string()
                : std::to_string(cold->generation) + ":" +
                      (q.empty() ? std::string()
                                 : std::to_string(cold->childGeneration)) +
                      ":" +
                      std::to_string(cold->limit) + ":" +
                      std::to_string(cold->pinned.size()) +
                      (cold->pinned.empty()
                           ? ""
                           : cold->pinned.front() + cold->pinned.back());
        if (valid_ && q == query_ && coldIdentity == coldIdentity_ &&
            ((q.empty() && keepKey.empty()) ||
             (!hooks.revision.empty() &&
                           hooks.revision == hooksRevision_)) &&
            revision_ == catalogRevision && options == options_ &&
            keepKey_ == keepKey) {
            hanabi::prof::tick("sidebar.scan_reuse");
            return false;
        }
        hanabi::prof::Scope _pcollect("sidebar.collect");
        hanabi::prof::tick("sidebar.scan_rebuild");
        hanabi::prof::tick("sidebar.scan_visits", sessions.size());
        if (!q.empty()) hanabi::prof::tick("sidebar.query_visits", sessions.size());
        hanabi::prof::gauge("sidebar.catalog", sessions.size());
        revision_ = catalogRevision;
        query_ = q;
        options_ = options;
        keepKey_ = keepKey;
        coldIdentity_ = coldIdentity;
        hooksRevision_ = hooks.revision;
        valid_ = true;
        sections_.clear();
        settledIds_.clear();
        automationCount_ = 0;
        hiddenCount_ = 0;

        // The one grammar, parsed once. The free text ALWAYS comes from
        // the parse: taking it only when a day operator landed was the bug
        // that made every other operator return zero rows, because the
        // title then had to literally contain "is:needs-me".
        parsed_ = hanabi::sidebar_query::parse(
            q, static_cast<std::int64_t>(std::time(nullptr)),
            hanabi::sidebar_query::Availability::in_this_client());
        const hanabi::sidebar_query::Query& parsed = parsed_;
        const bool searching = !q.empty();
        const bool lifts = query_asks_for_automations(parsed);
        const std::string& shelf = options.shelf;
        const bool wantChildren =
            searching && children != nullptr &&
            (options.includeSubagents || parsed.asks_for_children());

        const bool enrich = static_cast<bool>(keep) ||
                            parsed.needs_enrichment();
        const auto facts_of = [&](const auto& row) {
            auto facts = search_facts(row);
            if (!enrich) return facts;
            if constexpr (std::is_same_v<std::decay_t<decltype(row)>,
                                         api::catalog_packed::Probe>) {
                if (hooks.enrichProbe) hooks.enrichProbe(row, facts);
            } else if (hooks.enrich) {
                hooks.enrich(row, facts);
            }
            if (!facts.spaceName.empty())
                facts.sectionLabels.push_back(facts.spaceName);
            else if (facts.spaceGroup.empty())
                facts.sectionLabels.push_back("Personal");
            return facts;
        };
        std::unordered_set<std::string_view> snoozedIds;
        snoozedIds.reserve(options.snoozed.size());
        for (const auto& id : options.snoozed) snoozedIds.insert(id);
        const auto shelf_admits = [&](const auto& row, bool child,
                                      bool hidden) {
            const bool automation = api::origin::is_automation_born(
                row.origin_application, row.title, row.title_is_human);
            if (hidden) return false;
            const bool archived = is_archived(row);
            const bool snoozed = !snoozedIds.empty() && snoozedIds.count(row.id) > 0;
            // A packed probe is an archived row by construction, and
            // archive wins the section, so only a whole summary can be
            // settled. Children live under their parents and don't get
            // filed on their own.
            bool settled = false;
            if constexpr (std::is_same_v<std::decay_t<decltype(row)>,
                                         api::SessionSummary>) {
                settled = !child && settlement_of(row, snoozed,
                                                   options.settlement)
                                        .settled;
                if (settled) settledIds_.insert(row.id);
            }
            if (shelf == "snoozed") {
                if (!snoozed || archived || settled) return false;
            } else if (snoozed && !archived && !child && !settled) {
                return false;
            }
            // Settled work doesn't want the reader, whatever its last
            // testimony said, so it leaves the attention panels and the
            // automation list. Home and a saved view keep it in its own
            // section, and Pinned still lists a pin the reader made.
            if (settled && (shelf == "blocked" || shelf == "review" ||
                            shelf == "automations"))
                return false;
            if (shelf == "automations") {
                if (!automation || archived) return false;
            } else if (!row.starred && !options.visibility.showAutomation &&
                       !lifts && automation) {
                return false;  // sidebar_visible, with hidden already answered
            }
            if (shelf == "blocked" && (archived || !in_blocked_view(row))) return false;
            if (shelf == "review" && (archived || !in_review_view(row))) return false;
            if (shelf == "pinned" && !row.starred) return false;
            if (shelf == "archived" && (!archived || row.starred)) return false;
            // Include archived off drops archived hits unless the shelf
            // is Archived; a pin is Home, so it stays.
            if (searching && !options.includeArchived && archived &&
                !row.starred && shelf != "archived")
                return false;
            return true;
        };

        std::vector<const api::SessionSummary*> pool;
        pool.reserve(sessions.size());
        for (const api::SessionSummary& row : sessions) {
            const bool hidden = is_hidden_session(row, options.visibility);
            if (api::is_automation_born(row) && !row.starred &&
                !is_archived(row) && !hidden)
                ++automationCount_;
            if (hidden) ++hiddenCount_;
            if (shelf_admits(row, false, hidden)) pool.push_back(&row);
        }
        if (wantChildren)
            for (const api::SessionSummary& row : *children)
                if (shelf_admits(row, true,
                                 is_hidden_session(row, options.visibility)))
                    pool.push_back(&row);

        // Facts only for a row something will actually judge by them. A
        // saved view judges the whole pool; a search judges only the
        // rows its text already kept, and a plain-text search -- most
        // keystrokes -- judges none, because admitsRow over no filters
        // is true however the facts read. Enriching the pool first was
        // most of a keystroke at catalog scale.
        std::vector<hanabi::sidebar_query::Query::Facts> poolFacts;
        if (keep) {
            poolFacts.reserve(pool.size());
            for (const api::SessionSummary* row : pool)
                poolFacts.push_back(facts_of(*row));
            hanabi::prof::tick("sidebar.query_facts", poolFacts.size());
        }

        // Section totals before the query, so a header can read N of M
        // and a titled section with zero hits stays a header.
        std::vector<ListSection> before;
        if (searching) {
            std::vector<const api::SessionSummary*> unqueried;
            unqueried.reserve(pool.size());
            // A saved view narrows the shelf itself, query or not.
            for (std::size_t i = 0; i < pool.size(); ++i)
                if (!keep || keep(*pool[i], poolFacts[i]))
                    unqueried.push_back(pool[i]);
            carve(unqueried, options, false);  // the search-shaped buckets
            before = std::move(sections_);
            sections_.clear();
        }

        std::vector<const api::SessionSummary*> rows;
        if (!searching && !keep) rows = pool;
        for (std::size_t i = 0; i < pool.size() && (searching || keep); ++i) {
            const api::SessionSummary* row = pool[i];
            if (keep && !keep(*row, poolFacts[i])) continue;
            if (!searching) {
                rows.push_back(row);
                continue;
            }
            // Content admission is a title hit or an index hit. Titles-only
            // mode never asks the index. Text first, so the facts below
            // are built for hits rather than for the catalog.
            const bool title =
                hanabi::search::title_admits(row->title, parsed, is_archived(*row));
            if (!parsed.text.empty() && !title &&
                !(options.searchContent && hooks.content &&
                  hooks.content(row->id, parsed)))
                continue;
            if (!parsed.filters.empty()) {
                const auto facts =
                    keep ? poolFacts[i] : facts_of(*row);
                if (!keep) hanabi::prof::tick("sidebar.query_facts");
                if (!parsed.admitsRow(facts)) continue;
            }
            rows.push_back(row);
        }

        carve(rows, options, !searching);
        if (searching) {
            // Restore titled sections the query emptied, in their old
            // places, and stamp every section with what it held.
            std::vector<ListSection> merged;
            for (auto& old : before) {
                auto it = std::find_if(sections_.begin(), sections_.end(),
                                       [&](const ListSection& x) {
                                           return x.key == old.key;
                                       });
                if (it != sections_.end()) {
                    it->totalBeforeQuery = static_cast<int>(old.members.size());
                    merged.push_back(std::move(*it));
                    sections_.erase(it);
                } else if (!old.headerless && !old.members.empty()) {
                    old.totalBeforeQuery = static_cast<int>(old.members.size());
                    old.members.clear();
                    old.emptyNote.clear();
                    merged.push_back(std::move(old));
                }
            }
            for (auto& extra : sections_) {
                extra.totalBeforeQuery = static_cast<int>(extra.members.size());
                merged.push_back(std::move(extra));
            }
            sections_ = std::move(merged);
            // Hits re-sort inside each bucket by global rank: the four
            // content tiers, recency inside a tier. An operator-only query
            // has no phrase to rank, so the carve's own order stands.
            if (!parsed.text.empty() && options.searchContent && hooks.tier) {
                // Tiers once a hit, never inside the comparator: a tier
                // reads message lines, and a sort asks its comparator
                // n log n times.
                // Beside the rows, not in a map keyed by a copied id: the
                // tier is wanted once per section and nowhere else.
                for (auto& section : sections_) {
                    std::vector<std::pair<const api::SessionSummary*, int>> ranked;
                    ranked.reserve(section.members.size());
                    for (const auto* row : section.members)
                        ranked.emplace_back(
                            row, hooks.tier(row->id, row->title, parsed));
                    std::stable_sort(
                        ranked.begin(), ranked.end(),
                        [](const auto& x, const auto& y) {
                            const auto* a = x.first;
                            const auto* b = y.first;
                            if (x.second != y.second) return x.second < y.second;
                            if (a->updated_at != b->updated_at)
                                return a->updated_at > b->updated_at;
                            if (a->last_seq != b->last_seq) return a->last_seq > b->last_seq;
                            return a->id < b->id;
                        });
                    for (std::size_t i = 0; i < ranked.size(); ++i)
                        section.members[i] = ranked[i].first;
                }
            }
        }
        if (cold != nullptr && (cold->scan || cold->scanProbes))
            merge_cold(*cold, options, parsed, searching, hooks, keep, keepKey,
                       facts_of, shelf_admits, wantChildren, keepProbe);
        // Folders are the keys the reader's list carries, and buckets are
        // the folder sections this carve retained. The gauge used to print
        // sections_.size() under the folders name -- four status sections
        // read as four folders on an arm with none -- while buckets had no
        // gauge at all, so the scan gate compared 0 against 4 and its
        // fixture check passed on two identical runs.
        hanabi::prof::gauge("sidebar.folders", options.folderKeys.size());
        hanabi::prof::gauge(
            "sidebar.buckets",
            static_cast<std::size_t>(std::count_if(
                sections_.begin(), sections_.end(), [](const ListSection& x) {
                    return is_web_folder_section(x.key);
                })));
        ++rebuilds_;
        return true;
    }

    const hanabi::sidebar_query::Query& parsed_query() const { return parsed_; }
    const std::vector<ListSection>& sections() const { return sections_; }
    int automation_count() const { return automationCount_; }
    int hidden_count() const { return hiddenCount_; }
    std::size_t rebuilds() const { return rebuilds_; }
    const ListOptions& options() const { return options_; }

    std::size_t total_rows() const {
        std::size_t n = 0;
        for (const auto& s : sections_) n += static_cast<std::size_t>(s.size());
        return n;
    }

   private:
    static void sort_rows(std::vector<const api::SessionSummary*>& rows,
                          const ListOptions& o, bool longestWaiting = false) {
        if (o.sortOrder == "oldest" || o.sortOrder == "newest") {
            std::sort(rows.begin(), rows.end(), sidebar_order_for(o.sortOrder));
            return;
        }
        if (longestWaiting) {
            std::sort(rows.begin(), rows.end(),
                      [](const api::SessionSummary* a, const api::SessionSummary* b) {
                          if (a->updated_at != b->updated_at)
                              return a->updated_at < b->updated_at;
                          return a->id < b->id;
                      });
            return;
        }
        std::sort(rows.begin(), rows.end(), sidebar_before<>);
    }

    // "Needs you first" isn't the Needs you section: inside each bucket,
    // after the pinned head, attention rows move before the rest and keep
    // their relative order.
    static void lift_attention(std::vector<const api::SessionSummary*>& rows,
                               const ListOptions& o) {
        if (!o.needsYouFirst) return;
        auto head = std::find_if(rows.begin(), rows.end(),
                                 [](const api::SessionSummary* s) { return !s->starred; });
        std::stable_partition(head, rows.end(),
                              [](const api::SessionSummary* s) { return needs_you(*s); });
    }

    ListSection& add(std::string key, std::string title = {}) {
        sections_.push_back(ListSection{std::move(key), std::move(title)});
        return sections_.back();
    }

    void finish(ListSection& s, const ListOptions& o, bool longestWaiting = false) {
        sort_rows(s.members, o, longestWaiting);
        lift_attention(s.members, o);
    }

    // The grouped buckets for a set of live rows, in the order the grouping
    // reads. Returns sections that may still be empty where the reference
    // keeps an empty one (Spaces, folders the reader made).
    std::vector<ListSection> grouped(
        const std::vector<const api::SessionSummary*>& rows,
        const ListOptions& o, Grouping g, bool noQuery, bool home) {
        std::vector<ListSection> out;
        const auto bucket = [&](const std::string& key, const std::string& title = {}) -> ListSection& {
            for (auto& s : out)
                if (s.key == key) return s;
            out.push_back(ListSection{key, title});
            return out.back();
        };
        switch (g) {
            case Grouping::Flat: {
                ListSection s{"threads", "Threads"};
                s.headerless = home;
                s.members = rows;
                out.push_back(std::move(s));
                break;
            }
            case Grouping::Status: {
                // Home's Status has already lifted Pinned and Needs you, so
                // what's left is one Recents run. Away from Home the three
                // bands are real sections.
                if (home) {
                    ListSection s{"recent", "Recents"};
                    s.members = rows;
                    out.push_back(std::move(s));
                    break;
                }
                ListSection waiting{"status:waiting", "Waiting on you"};
                ListSection working{"status:working", "Working"};
                ListSection finished{"status:finished", "Finished"};
                for (const auto* s : rows) {
                    if (needs_you(*s))
                        waiting.members.push_back(s);
                    else if (s->state == api::ThreadState::Running ||
                             s->state == api::ThreadState::Working)
                        working.members.push_back(s);
                    else
                        finished.members.push_back(s);
                }
                sort_rows(waiting.members, o, /*longestWaiting=*/true);
                out.push_back(std::move(waiting));
                out.push_back(std::move(working));
                out.push_back(std::move(finished));
                // The sort below would undo the waiting order, so the
                // caller skips sections it has already ordered. Marking
                // that with the page field would be a lie; instead this
                // arm sorts all three itself and returns early.
                sort_rows(out[1].members, o);
                sort_rows(out[2].members, o);
                for (auto& s : out) lift_attention(s.members, o);
                return out;
            }
            case Grouping::Space: {
                ListSection personal{"personal", "Personal"};
                personal.emptyNote = "No chats here yet";
                out.push_back(std::move(personal));
                if (noQuery && !o.onlyUngrouped)
                    for (const auto& key : o.spaceKeys) {
                        ListSection& s = bucket(key);
                        s.emptyNote = "No chats in this Space yet";
                    }
                for (const auto* s : rows) {
                    const std::string& key = section_of(*s, g);
                    if (o.onlyUngrouped && is_named_folder(key)) continue;
                    if (is_named_folder(key))
                        bucket(key).members.push_back(s);
                    else
                        out.front().members.push_back(s);
                }
                break;
            }
            case Grouping::Folder: {
                if (noQuery && !o.onlyUngrouped)
                    for (const auto& key : o.folderKeys)
                        bucket(key).emptyNote =
                            "Nothing in this folder yet. Drag a thread here or file it "
                            "from its right-click menu.";
                ListSection ungrouped{"ungrouped", "Ungrouped"};
                for (const auto* s : rows) {
                    const std::string& key = section_of(*s, g);
                    if (o.onlyUngrouped && is_named_folder(key)) continue;
                    if (is_named_folder(key))
                        bucket(key).members.push_back(s);
                    else
                        ungrouped.members.push_back(s);
                }
                // Folders the reader didn't order keep discovery order
                // behind the ordered ones; Ungrouped reads last either way.
                out.push_back(std::move(ungrouped));
                break;
            }
            case Grouping::Origin: {
                std::map<std::string, std::vector<const api::SessionSummary*>> by;
                for (const auto* s : rows) by[section_of(*s, g)].push_back(s);
                for (auto& [key, members] : by) {
                    ListSection s{key, ""};
                    s.members = std::move(members);
                    out.push_back(std::move(s));
                }
                break;
            }
            case Grouping::Node: {
                std::map<std::string, std::vector<const api::SessionSummary*>,
                         std::less<>>
                    by;
                std::vector<const api::SessionSummary*> none;
                for (const auto* s : rows) {
                    if (s->attached_nodes.empty()) {
                        none.push_back(s);
                        continue;
                    }
                    if (o.onlyUngrouped) continue;
                    // Total over attachments: each machine lists the thread.
                    std::set<std::string> seen;
                    for (const auto& node : s->attached_nodes)
                        if (seen.insert(node).second) by[node].push_back(s);
                }
                for (auto& [node, members] : by) {
                    ListSection s{"node:" + node, ""};
                    s.members = std::move(members);
                    out.push_back(std::move(s));
                }
                ListSection noNode{"node:", "No node"};
                noNode.members = std::move(none);
                out.push_back(std::move(noNode));
                break;
            }
        }
        for (auto& s : out) {
            sort_rows(s.members, o);
            lift_attention(s.members, o);
        }
        return out;
    }

    void carve(std::vector<const api::SessionSummary*>& rows,
               const ListOptions& o, bool noQuery) {
        const std::string& shelf = o.shelf;
        const bool home = shelf == "home" || shelf == "spaces";
        const Grouping g = shelf == "spaces" ? Grouping::Space : o.grouping;

        // The special panels are one list each. Archived pages; the others
        // are whole, and an empty one says its own sentence rather than
        // leaving blank space where an answer belongs.
        if (shelf == "archived" || shelf == "snoozed" ||
            shelf == "automations" || shelf == "pinned") {
            ListSection& s = add(shelf,
                                 shelf == "archived"    ? "Archived"
                                 : shelf == "snoozed"   ? "Snoozed"
                                 : shelf == "pinned"    ? "Pinned"
                                                        : "Automations");
            s.members = rows;
            s.headerless = shelf == "archived" && rows.empty();
            s.archived = shelf == "archived";
            if (shelf == "archived") {
                s.page = kArchivedPage;
                s.emptyNote = "Nothing archived. Archive a thread from its right-click menu.";
            } else if (shelf == "snoozed") {
                s.emptyNote =
                    "Nothing snoozed. Snooze a thread from its right-click menu to hide it "
                    "while it keeps working.";
            } else if (shelf == "automations") {
                s.emptyNote = "No threads an automation started.";
            } else if (shelf == "pinned") {
                s.emptyNote =
                    "Nothing pinned yet. Pin a thread from its tab or its "
                    "right-click menu and it will stay here.";
            }
            finish(s, o);
            return;
        }

        std::vector<const api::SessionSummary*> live, archivedRows, pinned,
            settledRows;
        for (const auto* s : rows) {
            if ((home || shelf == "custom") && settledIds_.count(s->id) > 0 &&
                !is_archived(*s)) {
                // Settled outranks the pin on Home. The reader settled
                // this thread -- by hand, since the rules won't touch a
                // pin -- and a section that kept it at the top anyway
                // would make the act look like it hadn't happened.
                settledRows.push_back(s);
            } else if (home && s->starred) {
                // Pinned lifts above the whole Home carve, archived pins
                // included, so a pin never leaves a thread in two places.
                pinned.push_back(s);
            } else if (is_archived(*s)) {
                archivedRows.push_back(s);
            } else {
                live.push_back(s);
            }
        }

        if (!pinned.empty()) {
            ListSection& s = add("pinned", "Pinned");
            s.members = pinned;
            finish(s, o);
        }

        // Thread groups leave the live rows first, in the order the
        // groups were made. Before Needs you, because a group whose
        // one waiting thread had been lifted out of it would report a
        // count for work the reader can't see there; the waiting rows
        // keep their marks inside the group. Only-ungrouped turns
        // this off entirely -- that filter asks about Spaces, folders
        // or nodes, and a group section full of Space threads would
        // be the filter lying.
        if (!o.threadGroups.empty() && !o.onlyUngrouped) {
            std::unordered_map<std::string, const api::SessionSummary*> byId;
            byId.reserve(rows.size());
            for (const auto* s : rows) byId.emplace(s->id, s);
            const auto source_of = [&byId](const std::string& id) {
                const auto it = byId.find(id);
                return it == byId.end() ? std::string()
                                        : api::fork_source_of(*it->second);
            };
            std::map<std::string, std::vector<const api::SessionSummary*>>
                groupedRows;
            std::vector<const api::SessionSummary*> rest;
            for (const auto* s : live) {
                const std::string group =
                    hanabi::thread_groups::effective_group(o.threadGroups,
                                                           s->id, source_of);
                if (group.empty())
                    rest.push_back(s);
                else
                    groupedRows[group].push_back(s);
            }
            live = std::move(rest);
            for (const auto& group : o.threadGroups.groups) {
                const auto it = groupedRows.find(group.id);
                const bool held = it != groupedRows.end() && !it->second.empty();
                // An empty group keeps its section on Home, the way an
                // empty folder does: the header is where its menu
                // lives, and a group emptied by pins or Settled isn't
                // a group the reader deleted.
                if (!held && !(home && noQuery)) continue;
                ListSection& s = add(
                    hanabi::thread_groups::section_key(group.id), group.name);
                if (held) s.members = std::move(it->second);
                if (!held)
                    s.emptyNote =
                        "Nothing live here. Add threads from a row's "
                        "right-click menu, or select several and add them "
                        "together.";
                finish(s, o);
            }
        }

        // Provider chats leave the live rows here, whatever the grouping
        // says. Pinned already lifted above this and Archived still
        // holds its own below, because those are the reader's filing and
        // they outrank where a chat came from. A chat whose provider
        // isn't configured any more keeps a section under the id it
        // carries, so its rows don't quietly become backend threads.
        std::vector<std::pair<std::string, std::string>> chatOrder =
            o.chatSections;
        std::map<std::string, std::vector<const api::SessionSummary*>>
            chatRows;
        {
            std::vector<const api::SessionSummary*> rest;
            for (const auto* s : live) {
                const auto parsed = api::chat_provider::parse(s->id);
                if (!parsed) {
                    rest.push_back(s);
                    continue;
                }
                const std::string key =
                    api::chat_provider::section_key(parsed->provider);
                if (std::none_of(chatOrder.begin(), chatOrder.end(),
                                 [&key](const auto& held) {
                                     return held.first == key;
                                 }))
                    chatOrder.push_back({key, parsed->provider});
                chatRows[key].push_back(s);
            }
            live = std::move(rest);
        }

        // Needs you draws only on Home with Space or Status grouping, no
        // search, and only-ungrouped off. Its rows leave their buckets.
        const bool liftNeeds = home && noQuery && !o.onlyUngrouped &&
                               (g == Grouping::Space || g == Grouping::Status);
        if (liftNeeds) {
            std::vector<const api::SessionSummary*> needs, rest;
            for (const auto* s : live)
                (needs_you(*s) ? needs : rest).push_back(s);
            if (!needs.empty()) {
                ListSection& s = add("needs_you", "Needs you");
                s.members = needs;
                // Last event descending, missing as zero, id ascending on
                // ties — and not the sidebar's sort choice, because this
                // section answers "what moved most recently into my lap".
                std::sort(s.members.begin(), s.members.end(),
                          [](const api::SessionSummary* a, const api::SessionSummary* b) {
                              if (a->updated_at != b->updated_at)
                                  return a->updated_at > b->updated_at;
                              return a->id < b->id;
                          });
            }
            live = std::move(rest);
        }

        for (auto& s : grouped(live, o, g, noQuery, home)) {
            // Empty non-Space sections vanish; a Space the reader can see
            // keeps its section, and so does Personal when Spaces stand
            // beside it. A lone empty Personal is just blank space.
            const bool keepEmpty =
                noQuery && ((g == Grouping::Space && !s.emptyNote.empty() &&
                             (is_space_section(s.key) || !o.spaceKeys.empty())) ||
                            (g == Grouping::Folder && is_web_folder_section(s.key)));
            if (s.members.empty() && !keepEmpty) continue;
            sections_.push_back(std::move(s));
        }

        for (const auto& [key, title] : chatOrder) {
            const auto it = chatRows.find(key);
            const bool empty = it == chatRows.end() || it->second.empty();
            // An empty provider keeps its section on Home, because the
            // + in its header is how the first chat starts. A search or
            // another shelf doesn't need a heading for nothing.
            if (empty && !(home && noQuery && shelf == "home")) continue;
            ListSection& s = add(key, title);
            if (!empty) s.members = it->second;
            if (empty)
                s.emptyNote = "No chats here yet. The + above starts one.";
            // Not finish(): a provider section reads main chat first,
            // then newest, whatever the sidebar's own sort says.
            sort_chat_rows(s.members);
        }
        if (!settledRows.empty()) {
            ListSection& s = add("settled", "Settled");
            s.members = settledRows;
            finish(s, o);
        }
        if (!archivedRows.empty() && (home || shelf == "custom") &&
            (o.includeArchived || shelf == "custom")) {
            ListSection& s = add("archived", "Archived");
            s.members = archivedRows;
            s.archived = true;
            s.page = kArchivedPage;
            finish(s, o);
        }
        // Home with nothing in it still has something to say.
        if (sections_.empty() && shelf == "custom" && noQuery) {
            ListSection& s = add("custom", "");
            s.headerless = true;
            s.emptyNote =
                "Nothing in this view yet. Threads that match its filters "
                "will appear here.";
        }
        if (sections_.empty() && shelf == "home" && noQuery) {
            ListSection& s = add("recent", "Recents");
            s.emptyNote = "No conversations yet. Start one with New Conversation "
                          "(\xe2\x8c\x98"
                          "N).";
        }
    }

    template<typename FactsOf, typename ShelfAdmits>
    void merge_cold(const ColdRows& cold, const ListOptions& options,
                    const hanabi::sidebar_query::Query& parsed, bool searching,
                    const SearchHooks& hooks, const KeepFn& keep,
                    const std::string& keepKey, FactsOf&& facts_of,
                    ShelfAdmits&& shelf_admits, bool wantChildren = false,
                    const KeepProbeFn& keepProbe = {}) {
        const std::string& shelf = options.shelf;
        if (shelf != "home" && shelf != "spaces" && shelf != "custom" &&
            shelf != "archived")
            return;
        if (shelf != "archived" && shelf != "custom" &&
            !options.includeArchived)
            return;
        std::string key =
            std::to_string(cold.generation) + "\x1f" + shelf + "\x1f" + query_ +
            "\x1f" + keepKey + "\x1f" +
            ((searching || keep) ? hooks.revision : std::string()) + "\x1f" +
            options.sortOrder + "\x1f" + options.visibility.hidePattern +
            "\x1f" + std::to_string(options.visibility.showHidden) +
            std::to_string(options.visibility.showAutomation) +
            std::to_string(options.includeArchived) +
            std::to_string(options.searchContent) +
            std::to_string(options.needsYouFirst) +
            std::to_string(wantChildren) + "\x1f" +
            (wantChildren ? std::to_string(cold.childGeneration)
                          : std::string()) +
            "\x1f" + std::to_string(cold.limit);
        for (const auto& id : options.snoozed) key += "\x1e" + id;
        for (const auto& id : cold.pinned) key += "\x1d" + id;
        if (key != coldKey_) {
            hanabi::prof::Scope _pcold("sidebar.cold_scan");
            coldKey_ = std::move(key);
            coldRows_.clear();
            coldTotal_ = 0;
            coldBefore_ = 0;
            coldHidden_ = 0;
            std::unordered_set<std::string_view> pinned;
            pinned.reserve(cold.pinned.size());
            for (const auto& id : cold.pinned) pinned.insert(id);
            std::size_t coldVisits = 0, coldFacts = 0;
            // The probe path: select on views into the mapped file and
            // hydrate only what the section will hold. A caller with a
            // keep function and no probe form of it still takes the
            // summary path below.
            if ((!keep || keepProbe) && cold.scanProbes && cold.hydrate) {
                struct Candidate {
                    std::string id;
                    std::int64_t updated_at = 0;
                    std::int64_t created_at = 0;
                    bool starred = false;
                    bool child = false;
                };
                const auto order =
                    options.sortOrder == "oldest"
                        ? sidebar_oldest_before<Candidate>
                        : options.sortOrder == "newest"
                              ? sidebar_newest_created_before<Candidate>
                              : sidebar_before<Candidate>;
                std::vector<Candidate> kept, pinnedRows;
                const auto trim = [&](bool final) {
                    if (cold.limit != 0 && kept.size() > cold.limit) {
                        std::nth_element(
                            kept.begin(),
                            kept.begin() +
                                static_cast<std::ptrdiff_t>(cold.limit),
                            kept.end(),
                            [&](const Candidate& a, const Candidate& b) {
                                return order(&a, &b);
                            });
                        kept.resize(cold.limit);
                    }
                    if (final)
                        std::sort(kept.begin(), kept.end(),
                                  [&](const Candidate& a,
                                      const Candidate& b) {
                                      return order(&a, &b);
                                  });
                };
                const auto take = [&](const api::catalog_packed::Probe& row,
                                      bool child) {
                    ++coldVisits;
                    const bool hidden =
                        is_hidden_session(row, options.visibility);
                    if (hidden && !child) ++coldHidden_;
                    if (!shelf_admits(row, child, hidden)) return;
                    std::optional<hanabi::sidebar_query::Query::Facts> facts;
                    if (keepProbe) { facts = facts_of(row); ++coldFacts; }
                    if (keepProbe && !keepProbe(row, *facts)) return;
                    ++coldBefore_;
                    if (searching) {
                        if (!parsed.text.empty() &&
                            !hanabi::search::title_admits(
                                row.title, parsed, is_archived(row)) &&
                            !(options.searchContent && hooks.content &&
                              hooks.content(row.id, parsed)))
                            return;
                        if (!parsed.filters.empty()) {
                            if (!facts) { facts = facts_of(row); ++coldFacts; }
                            if (!parsed.admitsRow(*facts)) return;
                        }
                    }
                    ++coldTotal_;
                    Candidate c{std::string(row.id), row.updated_at,
                                row.created_at, row.starred, child};
                    if (pinned.count(row.id) != 0 && !searching)
                        pinnedRows.push_back(std::move(c));
                    else {
                        kept.push_back(std::move(c));
                        if (cold.limit != 0 &&
                            kept.size() > cold.limit + 1024)
                            trim(false);
                    }
                };
                cold.scanProbes([&](const api::catalog_packed::Probe& row) {
                    take(row, false);
                });
                if (wantChildren && cold.childScanProbes)
                    cold.childScanProbes(
                        [&](const api::catalog_packed::Probe& row) {
                            take(row, true);
                        });
                trim(true);
                hanabi::prof::tick("sidebar.cold_visits", coldVisits);
                hanabi::prof::tick("sidebar.query_facts", coldFacts);
                hanabi::prof::tick("sidebar.cold_hydrated",
                                   kept.size() + pinnedRows.size());
                for (const auto& c : kept)
                    if (auto row = cold.hydrate(c.id, c.child))
                        coldRows_.push_back(std::move(*row));
                for (const auto& c : pinnedRows)
                    if (auto row = cold.hydrate(c.id, c.child))
                        coldRows_.push_back(std::move(*row));
            } else {
            std::vector<api::SessionSummary> kept, pinnedRows;
            const auto order = sidebar_order_for(options.sortOrder);
            const auto trim = [&] {
                std::sort(kept.begin(), kept.end(),
                          [&](const auto& a, const auto& b) {
                              return order(&a, &b);
                          });
                if (cold.limit != 0 && kept.size() > cold.limit)
                    kept.resize(cold.limit);
            };
            const auto take = [&](const api::SessionSummary& row, bool child) {
                ++coldVisits;
                const bool hidden = is_hidden_session(row, options.visibility);
                // The hidden count is the root catalog's, as it was when
                // children rode in the pool.
                if (hidden && !child) ++coldHidden_;
                if (!shelf_admits(row, child, hidden)) return;
                std::optional<hanabi::sidebar_query::Query::Facts> facts;
                if (keep) { facts = facts_of(row); ++coldFacts; }
                if (keep && !keep(row, *facts)) return;
                ++coldBefore_;
                if (searching) {
                    if (!parsed.text.empty() &&
                        !hanabi::search::title_admits(row.title, parsed,
                                                      is_archived(row)) &&
                        !(options.searchContent && hooks.content &&
                          hooks.content(row.id, parsed)))
                        return;
                    if (!parsed.filters.empty()) {
                        if (!facts) { facts = facts_of(row); ++coldFacts; }
                        if (!parsed.admitsRow(*facts)) return;
                    }
                }
                ++coldTotal_;
                if (pinned.count(row.id) != 0 && !searching)
                    pinnedRows.push_back(row);
                else {
                    kept.push_back(row);
                    // A page, not the archive: trim as the scan goes so a
                    // rebuild never holds every archived summary at once.
                    if (cold.limit != 0 && kept.size() > cold.limit + 1024)
                        trim();
                }
            };
            cold.scan([&](const api::SessionSummary& row) { take(row, false); });
            // An archived child a search admits lands in Archived, the
            // one section this merge owns, with its true count beside it.
            if (wantChildren && cold.childScan)
                cold.childScan(
                    [&](const api::SessionSummary& row) { take(row, true); });
            trim();
            hanabi::prof::tick("sidebar.cold_visits", coldVisits);
            hanabi::prof::tick("sidebar.query_facts", coldFacts);
            for (auto& row : kept) coldRows_.push_back(std::move(row));
            for (auto& row : pinnedRows) coldRows_.push_back(std::move(row));
            }
        }
        hiddenCount_ += coldHidden_;
        if (coldTotal_ == 0 && !(searching && coldBefore_ > 0)) return;
        ListSection* section = nullptr;
        for (auto& candidate : sections_)
            if (candidate.key == "archived") section = &candidate;
        if (section == nullptr) {
            // A home with only an archive isn't empty.
            std::erase_if(sections_, [](const ListSection& x) {
                return x.key == "recent" && x.members.empty();
            });
            ListSection& made = add("archived", "Archived");
            made.archived = true;
            made.page = kArchivedPage;
            if (shelf == "archived")
                made.emptyNote =
                    "Nothing archived. Archive a thread from its right-click "
                    "menu.";
            section = &made;
        }
        const int hotTotal = section->size();
        for (const auto& row : coldRows_) section->members.push_back(&row);
        section->total = hotTotal + coldTotal_;
        if (section->total > 0) section->headerless = false;
        if (searching)
            section->totalBeforeQuery =
                std::max(0, section->totalBeforeQuery) + coldBefore_;
        if (searching && !parsed.text.empty() && options.searchContent &&
            hooks.tier) {
            // Beside the rows, the way the hot sections already do it:
            // a map copied every id and the comparator hashed two of
            // them n log n times.
            std::vector<std::pair<const api::SessionSummary*, int>> ranked;
            ranked.reserve(section->members.size());
            for (const auto* row : section->members)
                ranked.emplace_back(row,
                                    hooks.tier(row->id, row->title, parsed));
            std::stable_sort(ranked.begin(), ranked.end(),
                             [](const auto& x, const auto& y) {
                                 const auto* a = x.first;
                                 const auto* b = y.first;
                                 if (x.second != y.second)
                                     return x.second < y.second;
                                 if (a->updated_at != b->updated_at)
                                     return a->updated_at > b->updated_at;
                                 if (a->last_seq != b->last_seq)
                                     return a->last_seq > b->last_seq;
                                 return a->id < b->id;
                             });
            for (std::size_t i = 0; i < ranked.size(); ++i)
                section->members[i] = ranked[i].first;
        } else {
            finish(*section, options);
        }
    }

    std::vector<ListSection> sections_;
    // What this rebuild found settled, by id. The shelf test asks the
    // rules once a row and the carve reads the answer, so a search's
    // two carves don't pay for the decision twice.
    std::unordered_set<std::string> settledIds_;
    std::deque<api::SessionSummary> coldRows_;
    std::string coldKey_;
    std::string coldIdentity_;
    int coldTotal_ = 0;
    int coldBefore_ = 0;
    int coldHidden_ = 0;
    hanabi::sidebar_query::Query parsed_;
    ListOptions options_;
    std::string query_;
    std::uint64_t revision_ = 0;
    std::size_t rebuilds_ = 0;
    int automationCount_ = 0;
    int hiddenCount_ = 0;
    std::string keepKey_;
    std::string hooksRevision_;
    bool valid_ = false;
};

// The search panel's hits, from one carve. The panel used to carve Home
// and then Archived and dedupe first-wins, on the theory that Archived
// might hold rows Home hadn't shown. With archived included and no cold
// page limit it can't: Home already admits every row the Archived shelf
// admits -- hot and cold, children included -- and files every archived
// one in Pinned or Archived, while Archived only ever takes the archived
// unpinned subset of that same pool. The second carve therefore re-enriched
// and re-scanned the whole archive to add nothing, which at the sweep's
// scale was half of typing into the panel. This forces the two options
// the argument needs rather than trusting a caller to remember them.
//
// `lookup` turns a hit's id back into a row that outlives the carve,
// because the cold rows in these sections die with it. An id the lookup
// doesn't know is dropped and stays seen, the way the panel always did it.
template <typename Lookup>
inline std::vector<const api::SessionSummary*> search_hits(
    std::uint64_t catalogRevision,
    const std::vector<api::SessionSummary>& sessions, const std::string& q,
    ListOptions options, const SearchHooks& hooks,
    const std::vector<api::SessionSummary>* children, const ColdRows* cold,
    Lookup&& lookup) {
    options.shelf = "home";
    options.includeArchived = true;
    std::optional<ColdRows> whole;
    if (cold != nullptr) {
        whole = *cold;
        whole->limit = 0;  // a search owes its count every match
        whole->pinned.clear();
    }
    SidebarBuckets buckets;
    buckets.rebuild(catalogRevision, sessions, q, options, hooks, {}, {},
                    children, whole ? &*whole : nullptr);
    std::vector<const api::SessionSummary*> hits;
    std::set<std::string> seen;
    for (const auto& section : buckets.sections())
        for (const auto* row : section.members)
            if (seen.insert(row->id).second)
                if (const auto* held = lookup(row->id)) hits.push_back(held);
    return hits;
}

// Badge counts from the same rules the carve uses. Only catalog-scope
// panels badge: Home counts blocked, failed and review over live rows,
// Blocked counts its own two, and zero draws nothing in the renderer.
struct PanelCounts {
    int home = 0;
    int blocked = 0;
    int review = 0;
};

inline PanelCounts panel_counts(
    const std::vector<api::SessionSummary>& sessions,
    const VisibilityRules& rules, const std::set<std::string>& snoozed,
    const hanabi::settlement::Inputs& settlement = {}) {
    PanelCounts c;
    for (const auto& s : sessions) {
        if (is_archived(s) || snoozed.count(s.id) > 0) continue;
        if (settlement_of(s, false, settlement).settled) continue;
        if (!sidebar_visible(s, rules)) continue;
        switch (attention_kind(s)) {
            case AttentionKind::Blocked:
            case AttentionKind::Failed: ++c.blocked; break;
            case AttentionKind::Review: ++c.review; break;
            case AttentionKind::None: break;
        }
    }
    c.home = c.blocked + c.review;
    return c;
}

}  // namespace ecs::model
