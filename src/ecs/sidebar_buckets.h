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
// the cached SessionSummary* safe. A query always rebuilds, because the
// disk cache behind content matches publishes no revision of its own.
//
// tests/unit/test_sidebar_buckets.cpp holds the carve section by section.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../api/types.h"
#include "../ui/sidebar_query.h"
#include "../util/format.h"
#include "../util/prof.h"
#include "thread_model.h"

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
                         "origin:" + api::origin::term_of(s.origin_application))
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
    try {
        return std::regex_search(std::string(title),
                                 std::regex(std::string(pattern)));
    } catch (const std::regex_error&) {
        return false;
    }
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

inline bool is_hidden_session(const api::SessionSummary& s,
                              const VisibilityRules& rules) {
    if (rules.showHidden) return false;
    return s.hidden || title_is_hidden(s.title, rules.hidePattern);
}

// Searching for the machinery by name lifts the automation layer. The
// query arrives lowercased, so these are spelled the way it reads.
inline bool query_asks_for_automations(std::string_view q) {
    return q.find("origin:metamate") != std::string_view::npos ||
           q.find("medi_mission_") != std::string_view::npos ||
           q.find("automation taskattempt") != std::string_view::npos;
}

// The shared predicate. The list asks it per row, the rail asks it for its
// dots, and the alert path asks it about a thread's root before posting,
// chiming or badging anything. Archived and snoozed aren't hidden in this
// sense — they have panels of their own — so callers that care say so.
inline bool sidebar_visible(const api::SessionSummary& s,
                            const VisibilityRules& rules,
                            bool queryLiftsAutomations = false) {
    if (is_hidden_session(s, rules)) return false;
    if (!s.starred && !rules.showAutomation && !queryLiftsAutomations &&
        api::is_automation_born(s))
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
    // Every visible Space and web folder, in the order their lists already
    // carry, so an empty Space still gets its section and a folder the
    // reader made doesn't vanish for being empty.
    std::vector<std::string> spaceKeys;
    std::vector<std::string> folderKeys;

    bool operator==(const ListOptions& o) const {
        return shelf == o.shelf && grouping == o.grouping &&
               onlyUngrouped == o.onlyUngrouped &&
               visibility.showHidden == o.visibility.showHidden &&
               visibility.hidePattern == o.visibility.hidePattern &&
               visibility.showAutomation == o.visibility.showAutomation &&
               sortOrder == o.sortOrder && needsYouFirst == o.needsYouFirst &&
               snoozed == o.snoozed && spaceKeys == o.spaceKeys &&
               folderKeys == o.folderKeys;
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
};

inline constexpr int kArchivedPage = 50;

class SidebarBuckets {
   public:
    using KeepFn = std::function<bool(const api::SessionSummary&)>;

    template <class ContentMatch>
    bool rebuild(std::uint64_t catalogRevision,
                 const std::vector<api::SessionSummary>& sessions,
                 const std::string& q, const ListOptions& options,
                 ContentMatch&& contentMatch, const KeepFn& keep = {},
                 const std::string& keepKey = {}) {
        if (valid_ && q.empty() && query_.empty() &&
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
        valid_ = true;
        sections_.clear();
        automationCount_ = 0;
        hiddenCount_ = 0;

        const hanabi::sidebar_query::Query parsed = hanabi::sidebar_query::parse(
            q, static_cast<std::int64_t>(std::time(nullptr)));
        std::string words = parsed.hasDay ? parsed.text : q;
        // origin:metamate is a filter, not words to find in a title. The
        // full grammar is a later lane; this one token has to work here
        // because it's how a reader asks for the automation layer back.
        const bool originMetamate = words.find("origin:metamate") != std::string::npos;
        if (originMetamate) {
            const std::size_t at = words.find("origin:metamate");
            words.erase(at, std::string("origin:metamate").size());
            while (!words.empty() && words.front() == ' ') words.erase(words.begin());
            while (!words.empty() && words.back() == ' ') words.pop_back();
        }
        const bool lifts = query_asks_for_automations(q);
        const std::string& shelf = options.shelf;

        std::vector<const api::SessionSummary*> rows;
        rows.reserve(sessions.size());
        for (const api::SessionSummary& s : sessions) {
            // The automation count is what the switch governs, counted
            // before any panel narrows the list, so the menu can say it
            // honestly from wherever the reader stands.
            const bool automation = api::is_automation_born(s);
            if (automation && !s.starred && !is_archived(s) &&
                !is_hidden_session(s, options.visibility))
                ++automationCount_;
            if (is_hidden_session(s, options.visibility)) {
                ++hiddenCount_;
                continue;
            }
            const bool archived = is_archived(s);
            const bool snoozed = options.snoozed.count(s.id) > 0;
            if (shelf == "snoozed") {
                if (!snoozed || archived) continue;
            } else if (snoozed && !archived) {
                // Snoozed threads park out of every live list, including
                // while they're working. The Snoozed panel is where they live.
                continue;
            }
            if (shelf == "automations") {
                if (!automation || archived) continue;
            } else if (!sidebar_visible(s, options.visibility, lifts)) {
                continue;
            }
            if (shelf == "blocked" && (archived || !in_blocked_view(s))) continue;
            if (shelf == "review" && (archived || !in_review_view(s))) continue;
            if (shelf == "pinned" && !s.starred) continue;
            // The Archived panel excludes pinned rows: they're in Pinned.
            if (shelf == "archived" && (!archived || s.starred)) continue;
            if (originMetamate && api::origin::term_of(s.origin_application) != "metamate" &&
                !api::is_automation_born(s))
                continue;
            if (keep && !keep(s)) continue;
            if (!parsed.admits(s.updated_at)) continue;
            {
                hanabi::sidebar_query::Query::Facts facts;
                facts.updatedAt = s.updated_at;
                facts.spaceGroup = s.space_group;
                facts.needsMe = needs_you(s);
                if (!parsed.admitsRow(facts)) continue;
            }
            if (!(title_matches(s.title, words) ||
                  (!words.empty() && contentMatch(s.id, words))))
                continue;
            rows.push_back(&s);
        }

        carve(rows, options, q.empty());
        hanabi::prof::gauge("sidebar.folders", sections_.size());
        ++rebuilds_;
        return true;
    }

    const std::vector<ListSection>& sections() const { return sections_; }
    int automation_count() const { return automationCount_; }
    int hidden_count() const { return hiddenCount_; }
    std::size_t rebuilds() const { return rebuilds_; }
    const ListOptions& options() const { return options_; }

    std::size_t total_rows() const {
        std::size_t n = 0;
        for (const auto& s : sections_) n += s.members.size();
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
        std::sort(rows.begin(), rows.end(), sidebar_before);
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
                    for (const auto& key : o.folderKeys) bucket(key);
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
            }
            finish(s, o);
            return;
        }

        std::vector<const api::SessionSummary*> live, archivedRows, pinned;
        for (const auto* s : rows) {
            if (home && s->starred) {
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

        if (!archivedRows.empty() && (home || shelf == "custom")) {
            ListSection& s = add("archived", "Archived");
            s.members = archivedRows;
            s.archived = true;
            s.page = kArchivedPage;
            finish(s, o);
        }
        // Home with nothing in it still has something to say.
        if (sections_.empty() && shelf == "home" && noQuery) {
            ListSection& s = add("recent", "Recents");
            s.emptyNote = "No conversations yet. Start one with New Conversation "
                          "(\xe2\x8c\x98"
                          "N).";
        }
    }

    std::vector<ListSection> sections_;
    ListOptions options_;
    std::string query_;
    std::uint64_t revision_ = 0;
    std::size_t rebuilds_ = 0;
    int automationCount_ = 0;
    int hiddenCount_ = 0;
    std::string keepKey_;
    bool valid_ = false;
};

// Badge counts from the same rules the carve uses. Only catalog-scope
// panels badge: Home counts blocked, failed and review over live rows,
// Blocked counts its own two, and zero draws nothing in the renderer.
struct PanelCounts {
    int home = 0;
    int blocked = 0;
    int review = 0;
};

inline PanelCounts panel_counts(const std::vector<api::SessionSummary>& sessions,
                                const VisibilityRules& rules,
                                const std::set<std::string>& snoozed) {
    PanelCounts c;
    for (const auto& s : sessions) {
        if (is_archived(s) || snoozed.count(s.id) > 0) continue;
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
