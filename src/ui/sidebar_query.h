#pragma once

// ---------------------------------------------------------------------------
// One query grammar, shared by sidebar search, saved views, the view editor
// and the search panel tab (the reference's typed grammar plus the legacy
// catalog operators it still answers).
//
//   in: from: before: after: on: during: within: has: is: tag: space:
//   state: harness: attention: origin:/source: label: last_active: with:
//
// Different tokens AND. A comma outside quotes inside one typed token is
// any-of, a leading `-` glued to a known operator negates it, one bad
// alternative rejects the whole token, and duplicate filters dedupe.
// `is:mine,running` is special: mine stands as its own filter instead of
// admitting everything through the any-of. There is no OR, no parentheses
// and no free-text negation. Quotes work inside operator values; they do
// not make a free-text phrase, because exact-phrase behaviour comes from
// ranking the whole unquoted free text verbatim (search/message_index.h).
//
// Three answers for a token this grammar cannot use, and they are not
// interchangeable:
//
//   * An UNKNOWN `key:value` is free text, so `TODO: rewrite` searches words.
//   * A known operator this client cannot answer (`from:` with no people
//     index, `category:`, retired `workspace:`) and a bad closed value are
//     named in `ignored` -- the `Ignored: ...` line under the field -- and
//     otherwise behave as absent. Nothing typed is silently dropped, and a
//     typo does not empty the list behind an empty state that explains
//     nothing.
//   * A bare operator and a trailing partial one (`has:hu`,
//     `attention:rev`, a bare `from:`) are PENDING while the caret is still
//     in them. The reference's live sidebar gets this wrong and its search
//     panel gets it right; this parser follows the panel everywhere, which
//     is also why plain `has:link` and `in:Recents` are answered by the
//     typed rules here rather than handed to a catalog that defaults the
//     facts false.
//
// Dates read the session's last event in the reader's calendar. A row with
// no clock meets no date filter, negated or not. Weeks start on Sunday,
// the reader-calendar convention this client states rather than derives
// from a locale it does not read.
//
// Pure: the clock, the time zone, which fact families this client can
// answer, and the facts themselves all come in as arguments, so the unit
// test decides what "today" is and what a row can say.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../api/session_origin.h"
#include "../util/small_vector.h"

namespace hanabi::sidebar_query {

// Which fact families the caller can actually answer. The parser defaults
// to all of them (a test supplies the facts); the app passes
// `Availability::in_this_client()`, because Hanabi has no people index, no
// conversation tags, no synced inbox labels, no per-row harness and no
// chats, and an operator answered from a fact nobody holds is a lie with
// good spelling. Those operators land in `ignored` instead.
struct Availability {
    bool people = true;    // from:, with:, has:humans
    bool tags = true;      // tag:
    bool labels = true;    // label:
    bool harness = true;   // harness:
    bool chats = true;     // is:chat/mention/thread, in:#room
    bool attachments = true;  // has:images/files
    bool links = true;     // has:link/diff/issue/code, from the message index

    static Availability in_this_client() {
        Availability a;
        a.people = false;
        a.tags = false;
        a.labels = false;
        a.harness = false;
        a.chats = false;
        a.attachments = false;
        return a;
    }
};

inline std::string lowered_str(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

// Folded for comparison: lowered, with every non-alphanumeric removed, so
// "Needs you", "needs-you" and "needsyou" are one label.
inline std::string squashed(std::string_view s) {
    std::string out;
    for (const unsigned char c : s) {
        if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 0x80)
            out.push_back(static_cast<char>(c));
    }
    return out;
}

inline bool is_alnum(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c >= 0x80;
}

struct Span {
    std::int64_t start = 0;  // unix seconds, inclusive
    std::int64_t end = 0;    // exclusive
    bool operator==(const Span&) const = default;
};

struct Query {
    std::string text;  // the free words, unquoted, single-spaced
    // The needle every row is searched for, lowered once. Title
    // admission used to lower it again for every row of the catalog.
    [[nodiscard]] const std::string& lowered_text() const {
        if (lowered_for_ != text) {
            lowered_for_ = text;
            lowered_ = lowered_str(text);
        }
        return lowered_;
    }
    // Content terms: alphanumeric runs of the free text. Interior
    // one-character terms drop (the index stores tokens of at least two
    // characters); a trailing one can still prefix-match while typing.
    std::vector<std::string> terms;
    // The last term is a prefix only when the raw query ends in a letter or
    // digit -- a trailing space says the reader finished the word.
    bool last_term_prefix = false;

    bool hasDay = false;  // a last_active: day is in force (menu tick)
    std::int64_t dayStart = 0;
    std::int64_t dayEnd = 0;

    enum class Kind {
        In, From, Date, Has, Is, Tag, Space,
        State, Harness, Attention, Origin, Label, With,
    };
    enum class Relation { Inside, Before, After };
    struct Filter {
        Kind kind = Kind::Is;
        bool negated = false;
        std::string op;                    // as normalized, e.g. "is"
        std::vector<std::string> values;   // any-of alternatives, lowered
        std::vector<Span> spans;           // Date only, one per alternative
        Relation relation = Relation::Inside;
        bool last_active = false;          // Date from last_active:
        std::string raw;                   // the token as typed, for chips

        bool operator==(const Filter& o) const {
            return kind == o.kind && negated == o.negated && op == o.op &&
                   values == o.values && spans == o.spans &&
                   relation == o.relation && last_active == o.last_active;
        }
    };
    std::vector<Filter> filters;
    // Known but unanswerable, or a bad closed value: named, then absent.
    std::vector<std::string> ignored;
    // Bare or trailing-partial operators the caret is still inside.
    std::vector<std::string> pending;
    mutable std::string lowered_;
    mutable std::string lowered_for_ = "\x1f";

    [[nodiscard]] bool empty() const {
        return text.empty() && filters.empty();
    }
    // Whether any filter reads the facts only the app can add: unread,
    // Space names, and the message index's link facts. `in:` counts,
    // because a section label can be a Space's name. Everything else
    // is on the row, and enriching the archive for is:needs-me paid a
    // read-state map and an index lookup a row for facts no filter read.
    [[nodiscard]] bool needs_enrichment() const {
        for (const Filter& f : filters) {
            if (f.kind == Kind::Space || f.kind == Kind::In) return true;
            for (const std::string& v : f.values) {
                if (f.kind == Kind::Is && v == "unread") return true;
                if (f.kind == Kind::Has &&
                    (v == "diff" || v == "issue" || v == "link" ||
                     v == "code" || v == "status"))
                    return true;
            }
        }
        return false;
    }
    // A plain child request widens the pool past Include sub-agents.
    [[nodiscard]] bool asks_for_children() const {
        for (const Filter& f : filters)
            if (f.kind == Kind::Is && !f.negated)
                for (const std::string& v : f.values)
                    if (v == "child") return true;
        return false;
    }
    [[nodiscard]] bool asks_for_automation_origin() const {
        for (const Filter& f : filters)
            if (f.kind == Kind::Origin && !f.negated)
                for (const std::string& v : f.values)
                    if (v == "automation") return true;
        return false;
    }
    // The Filter button's count pill: distinct parsed filters, plus one for
    // any last_active: token however many there are.
    [[nodiscard]] int filter_count() const {
        int n = 0;
        bool day = false;
        for (const Filter& f : filters)
            if (f.last_active) day = true;
            else ++n;
        return n + (day ? 1 : 0);
    }
    [[nodiscard]] std::string ignored_line() const {
        if (ignored.empty()) return {};
        std::string out = "Ignored: ";
        for (std::size_t i = 0; i < ignored.size(); ++i) {
            if (i) out += " \xc2\xb7 ";
            out += ignored[i];
        }
        return out;
    }

    // What one row can say to the filters. An optional left disengaged is a
    // fact nobody holds for this row: a positive filter on it fails where
    // the reference says so (from:, with:) and a negated one does not
    // refuse the row on no evidence.
    // Views, not copies: a carve builds facts for thousands of rows
    // and judges each one inside the call that built it, while the row
    // (or the mapped archive behind its probe) outlives the judging.
    struct Facts {
        std::int64_t updatedAt = 0;
        std::string_view spaceGroup;  // "space:<person_id>", "" when unfiled
        std::string_view spaceName;
        bool spaceKnown = true;  // a cold Space walk fails open
        hanabi::SmallVector<std::string_view, 4> sectionLabels;  // Pinned, ...
        bool needsMe = false;
        bool blocked = false;   // blocked or failed
        bool review = false;
        bool unread = false;    // muted rows already read false here
        bool pinned = false;
        bool archived = false;
        bool running = false;
        bool child = false;
        bool done = false;
        bool mine = true;
        bool chat = false;
        std::string_view state;      // working/waiting/blocked/done/failed
        std::string_view harness;
        std::string_view attention;  // concerned/review, "" for neither
        std::string_view originWire;
        bool hasChildren = false;
        bool hasNode = false;
        std::optional<bool> hasStatus;
        std::optional<bool> hasHumans;
        std::optional<bool> hasImages;
        std::optional<bool> hasFiles;
        std::optional<bool> hasDiff;
        std::optional<bool> hasIssue;
        std::optional<bool> hasLink;
        std::optional<bool> hasCode;
        // Folded author terms (ids, handles, first and full names, plus
        // "me" when the viewer wrote here). Disengaged = no people index
        // entry for this row.
        std::optional<std::vector<std::string>> people;
        std::optional<std::vector<std::string>> tags;
        std::optional<std::vector<std::string>> labels;
    };

    [[nodiscard]] bool admits(std::int64_t updatedAt) const {
        for (const Filter& f : filters)
            if (f.kind == Kind::Date && !date_admits(f, updatedAt)) return false;
        return true;
    }

    [[nodiscard]] bool admitsRow(const Facts& facts) const {
        for (const Filter& f : filters) {
            if (f.kind == Kind::Date) {
                if (!date_admits(f, facts.updatedAt)) return false;
                continue;
            }
            const std::optional<bool> held = holds(f, facts);
            if (!held.has_value()) {
                // Unknown: a positive from:/with: fails (the reference's
                // rule), everything else neither admits by fact nor refuses.
                if (!f.negated && (f.kind == Kind::From || f.kind == Kind::With))
                    return false;
                continue;
            }
            if (f.negated ? *held : !*held) return false;
        }
        return true;
    }

   private:
    static bool date_admits(const Filter& f, std::int64_t at) {
        if (at <= 0) return false;  // no clock meets no date filter
        bool any = false;
        for (const Span& s : f.spans) {
            switch (f.relation) {
                case Relation::Inside: any = any || (at >= s.start && at < s.end); break;
                case Relation::Before: any = any || at < s.start; break;
                case Relation::After: any = any || at >= s.end; break;
            }
        }
        return f.negated ? !any : any;
    }

    static std::optional<bool> is_value(std::string_view v, const Facts& f) {
        if (v == "unread") return f.unread;
        if (v == "pinned" || v == "starred") return f.pinned;
        if (v == "unpinned" || v == "unstarred") return !f.pinned;
        // A pin outranks archive: pinned plus archived is not is:archived
        // and is is:home, the same order the carve draws.
        if (v == "archived") return f.archived && !f.pinned;
        if (v == "unarchived") return !f.archived;
        if (v == "home") return !f.archived || f.pinned;
        if (v == "running") return f.running;
        if (v == "chat" || v == "chat") return f.chat;
        if (v == "session") return !f.chat;
        if (v == "child") return f.child;
        if (v == "root") return !f.child;
        if (v == "blocked") return f.blocked;
        if (v == "review") return f.review;
        if (v == "needs-me") return f.needsMe || f.chat;
        if (v == "mine") return f.mine;
        if (v == "automation")
            return ::api::origin::term_of(f.originWire) == "automation";
        if (v == "done") return f.done;
        if (v == "mention" || v == "thread") return f.chat;
        return std::nullopt;
    }

    static std::optional<bool> has_value(std::string_view v, const Facts& f) {
        if (v == "humans") return f.hasHumans;
        if (v == "images") return f.hasImages;
        if (v == "files") return f.hasFiles;
        if (v == "diff") return f.hasDiff;
        if (v == "issue") return f.hasIssue;
        if (v == "link") return f.hasLink;
        if (v == "code") return f.hasCode;
        if (v == "children") return f.hasChildren;
        if (v == "node") return f.hasNode;
        if (v == "status") return f.hasStatus;
        return std::nullopt;
    }

    static std::optional<bool> holds(const Filter& f, const Facts& facts) {
        // Any-of over the alternatives. An unknown alternative does not
        // poison a known one; the whole filter is unknown only when every
        // alternative is.
        std::optional<bool> out;
        const auto fold = [&](std::optional<bool> one) {
            if (!one.has_value()) return;
            out = out.value_or(false) || *one;
        };
        for (const std::string& v : f.values) {
            switch (f.kind) {
                case Kind::Is: fold(is_value(v, facts)); break;
                case Kind::Has: fold(has_value(v, facts)); break;
                case Kind::State: fold(lowered_str(facts.state) == v); break;
                case Kind::Harness:
                    if (!facts.harness.empty()) fold(lowered_str(facts.harness) == v);
                    break;
                case Kind::Attention: fold(facts.attention == v); break;
                case Kind::Origin:
                    fold(::api::origin::term_of(facts.originWire) == v);
                    break;
                case Kind::In: {
                    bool any = false;
                    const std::string want = squashed(v);
                    for (const std::string_view label : facts.sectionLabels) {
                        const std::string have = squashed(label);
                        if (!want.empty() && !have.empty() &&
                            (have.find(want) != std::string::npos ||
                             want.find(have) != std::string::npos))
                            any = true;
                    }
                    fold(any);
                    break;
                }
                case Kind::Space: {
                    if (!facts.spaceKnown) break;  // cold walk fails open
                    if (facts.chat) { fold(false); break; }
                    const std::string group = lowered_str(facts.spaceGroup);
                    const std::string id =
                        group.rfind("space:", 0) == 0 ? group.substr(6) : group;
                    const std::string name = facts.spaceName.empty() && id.empty()
                                                 ? "personal"
                                                 : squashed(facts.spaceName);
                    const std::string want = squashed(v);
                    fold((!v.empty() && (id == v || group == v)) ||
                         (!want.empty() && !name.empty() &&
                          (name == want || name.find(want) != std::string::npos)));
                    break;
                }
                case Kind::From:
                case Kind::With: {
                    if (!facts.people) break;
                    bool any = false;
                    for (const std::string& p : *facts.people)
                        if (squashed(p) == squashed(v) || lowered_str(p) == v) any = true;
                    fold(any);
                    break;
                }
                case Kind::Tag: {
                    if (!facts.tags) break;
                    bool any = false;
                    for (const std::string& t : *facts.tags)
                        if (squashed(t) == squashed(v)) any = true;
                    fold(any);
                    break;
                }
                case Kind::Label: {
                    if (!facts.labels) break;  // named ignored upstream
                    bool any = false;
                    for (const std::string& t : *facts.labels)
                        if (lowered_str(t) == v) any = true;
                    fold(any);
                    break;
                }
                case Kind::Date: break;
            }
        }
        return out;
    }
};

inline constexpr std::string_view kLastActive = "last_active:";

// --- Calendar --------------------------------------------------------------

inline std::int64_t local_midnight(std::int64_t now, int offsetDays) {
    std::time_t t = static_cast<std::time_t>(now);
    std::tm tm{};
    localtime_r(&t, &tm);
    tm.tm_hour = 0;
    tm.tm_min = 0;
    tm.tm_sec = 0;
    tm.tm_mday += offsetDays;
    tm.tm_isdst = -1;
    return static_cast<std::int64_t>(std::mktime(&tm));
}

inline std::tm local_tm(std::int64_t at) {
    std::time_t t = static_cast<std::time_t>(at);
    std::tm tm{};
    localtime_r(&t, &tm);
    return tm;
}

// One calendar day, or nullopt when the date does not exist (Feb 30).
inline std::optional<Span> day_span(int y, int mo, int d) {
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_isdst = -1;
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || y < 1970 || y > 9999)
        return std::nullopt;
    const std::time_t t = std::mktime(&tm);
    if (t == static_cast<std::time_t>(-1) || tm.tm_mday != d || tm.tm_mon != mo - 1)
        return std::nullopt;
    const auto start = static_cast<std::int64_t>(t);
    return Span{start, local_midnight(start, 1)};
}

inline bool parse_date(std::string_view v, std::int64_t* start) {
    if (v.size() != 10 || v[4] != '-' || v[7] != '-') return false;
    for (std::size_t i : {0u, 1u, 2u, 3u, 5u, 6u, 8u, 9u})
        if (v[i] < '0' || v[i] > '9') return false;
    const auto num = [&](std::size_t at, std::size_t n) {
        int x = 0;
        for (std::size_t i = 0; i < n; ++i) x = x * 10 + (v[at + i] - '0');
        return x;
    };
    const auto span = day_span(num(0, 4), num(5, 2), num(8, 2));
    if (!span) return false;
    *start = span->start;
    return true;
}

inline std::optional<int> whole_number(std::string_view s) {
    if (s.empty() || s.size() > 9) return std::nullopt;
    int x = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') return std::nullopt;
        x = x * 10 + (c - '0');
    }
    return x;
}

// Numeric fields split on one of - / . , where the shape is unambiguous.
inline std::vector<std::string> numeric_fields(std::string_view v) {
    std::vector<std::string> out;
    std::string current;
    for (const char c : v) {
        if (c == '-' || c == '/' || c == '.') {
            out.push_back(std::move(current));
            current.clear();
        } else current.push_back(c);
    }
    out.push_back(std::move(current));
    if (out.size() == 1) return {};
    for (const std::string& f : out)
        if (!whole_number(f)) return {};
    return out;
}

inline std::optional<Span> date_span(std::string_view raw, std::int64_t now) {
    std::string v = lowered_str(raw);
    // "last week", "last-week" and "lastweek" are one value.
    std::string compact;
    for (const char c : v)
        if (c != ' ' && c != '\t' && c != '_' && c != '-') compact.push_back(c);
    const std::tm today = local_tm(now);
    const int year = today.tm_year + 1900;
    const int month = today.tm_mon + 1;

    if (compact == "today") return day_span(year, month, today.tm_mday);
    if (compact == "yesterday") {
        const auto s = local_midnight(now, -1);
        return Span{s, local_midnight(now, 0)};
    }
    if (compact == "tomorrow") {
        const auto s = local_midnight(now, 1);
        return Span{s, local_midnight(now, 2)};
    }
    for (const int back : {0, 1}) {
        const std::string head = back ? "last" : "this";
        if (compact == head + "week") {
            // Sunday start, stated in the header rather than guessed from
            // a locale this client does not read.
            const auto s = local_midnight(now, -today.tm_wday - 7 * back);
            const std::tm first = local_tm(s);
            (void)first;
            return Span{s, local_midnight(s, 7)};
        }
        if (compact == head + "month") {
            int y = year, m = month - back;
            if (m < 1) { m += 12; --y; }
            const auto s = day_span(y, m, 1);
            const auto e = m == 12 ? day_span(y + 1, 1, 1) : day_span(y, m + 1, 1);
            if (s && e) return Span{s->start, e->start};
            return std::nullopt;
        }
        if (compact == head + "year") {
            const auto s = day_span(year - back, 1, 1);
            const auto e = day_span(year - back + 1, 1, 1);
            if (s && e) return Span{s->start, e->start};
            return std::nullopt;
        }
    }
    if (const auto y = whole_number(v); y && v.size() == 4) {
        const auto s = day_span(*y, 1, 1);
        const auto e = day_span(*y + 1, 1, 1);
        if (s && e) return Span{s->start, e->start};
        return std::nullopt;
    }
    if (const auto fields = numeric_fields(v); !fields.empty()) {
        std::vector<int> n;
        for (const std::string& f : fields) n.push_back(*whole_number(f));
        if (fields.size() == 2 && fields[0].size() == 4) {  // YYYY-MM
            const auto s = day_span(n[0], n[1], 1);
            const auto e = n[1] == 12 ? day_span(n[0] + 1, 1, 1)
                                      : day_span(n[0], n[1] + 1, 1);
            if (s && e) return Span{s->start, e->start};
            return std::nullopt;
        }
        if (fields.size() == 3 && fields[0].size() == 4)
            return day_span(n[0], n[1], n[2]);
        if (fields.size() == 3 && fields[2].size() == 4)
            return day_span(n[2], n[0], n[1]);  // M/D/YYYY
        if (fields.size() == 2) {               // M/D, the latest such day
            for (int y = year; y > year - 8; --y) {
                const auto s = day_span(y, n[0], n[1]);
                if (s && s->start < local_midnight(now, 1)) return s;
            }
            return std::nullopt;
        }
        return std::nullopt;
    }
    // Month names or prefixes of 3+ letters, optional day (jan, jan1,
    // "jan 1"), and weekday prefixes as the latest such weekday.
    static constexpr std::string_view kMonths[] = {
        "january", "february", "march", "april", "may", "june",
        "july", "august", "september", "october", "november", "december"};
    static constexpr std::string_view kDays[] = {
        "sunday", "monday", "tuesday", "wednesday", "thursday", "friday",
        "saturday"};
    std::size_t letters = 0;
    while (letters < compact.size() && compact[letters] >= 'a' &&
           compact[letters] <= 'z')
        ++letters;
    if (letters >= 3) {
        const std::string word = compact.substr(0, letters);
        const std::string rest = compact.substr(letters);
        for (int m = 0; m < 12; ++m) {
            if (kMonths[m].substr(0, word.size()) != word ||
                word.size() > kMonths[m].size())
                continue;
            if (rest.empty()) {
                int y = (m + 1) <= month ? year : year - 1;
                const auto s = day_span(y, m + 1, 1);
                const auto e = m == 11 ? day_span(y + 1, 1, 1)
                                       : day_span(y, m + 2, 1);
                if (s && e) return Span{s->start, e->start};
                return std::nullopt;
            }
            const auto d = whole_number(rest);
            if (!d) return std::nullopt;
            for (int y = year; y > year - 8; --y) {
                const auto s = day_span(y, m + 1, *d);
                if (s && s->start < local_midnight(now, 1)) return s;
            }
            return std::nullopt;
        }
        if (rest.empty())
            for (int d = 0; d < 7; ++d) {
                if (kDays[d].substr(0, word.size()) != word ||
                    word.size() > kDays[d].size())
                    continue;
                int back = (today.tm_wday - d + 7) % 7;
                const auto s = local_midnight(now, -back);
                return Span{s, local_midnight(s, 1)};
            }
    }
    return std::nullopt;
}

// A `within:` / `last_active:Nd` value as a day count: `7d`, `30 days`,
// `30-days`, `30_days`; 1..3650. -1 when it names no window.
inline int within_days(std::string_view value) {
    const std::string phrase = lowered_str(value);
    std::string compact;
    for (const char c : phrase)
        if (c != ' ' && c != '\t' && c != '_') compact.push_back(c);
    std::size_t digits = 0;
    while (digits < compact.size() && compact[digits] >= '0' &&
           compact[digits] <= '9')
        ++digits;
    if (digits == 0) return -1;
    int days = 0;
    for (std::size_t i = 0; i < digits; ++i) {
        days = days * 10 + (compact[i] - '0');
        if (days > 3650) return -1;
    }
    std::string unit = compact.substr(digits);
    if (unit.rfind("-", 0) == 0) unit = unit.substr(1);
    if (days < 1 || (unit != "d" && unit != "day" && unit != "days")) return -1;
    return days;
}

// --- Lexing ----------------------------------------------------------------

// A value with its surrounding quotes and escapes removed.
inline std::string unquote(std::string_view raw) {
    if (raw.size() < 2 || raw.front() != '"') return std::string(raw);
    std::string out;
    bool escaping = false;
    for (std::size_t i = 1; i < raw.size(); ++i) {
        const char c = raw[i];
        if (escaping) {
            out.push_back(c);
            escaping = false;
        } else if (c == '\\') escaping = true;
        else if (c == '"') break;
        else out.push_back(c);
    }
    return out;
}

// Split on commas outside quotes; each part unquoted, empties dropped.
inline std::vector<std::string> split_alternatives(std::string_view raw) {
    std::vector<std::string> parts;
    std::string current;
    bool quoted = false, escaping = false;
    for (const char c : raw) {
        if (quoted) {
            current.push_back(c);
            if (escaping) escaping = false;
            else if (c == '\\') escaping = true;
            else if (c == '"') quoted = false;
        } else if (c == ',') {
            parts.push_back(std::move(current));
            current.clear();
        } else {
            current.push_back(c);
            if (c == '"') quoted = true;
        }
    }
    parts.push_back(std::move(current));
    std::vector<std::string> out;
    for (const std::string& p : parts) {
        std::string v = unquote(p);
        if (!v.empty()) out.push_back(std::move(v));
    }
    return out;
}

// Whitespace-separated words; a `"` opens a run whitespace does not split.
inline std::vector<std::string> lex_words(std::string_view q) {
    std::vector<std::string> words;
    std::size_t i = 0;
    while (i < q.size()) {
        while (i < q.size() && (q[i] == ' ' || q[i] == '\t')) ++i;
        if (i >= q.size()) break;
        const std::size_t start = i;
        bool quoted = false;
        while (i < q.size()) {
            const char c = q[i];
            if (quoted) {
                if (c == '\\' && i + 1 < q.size()) { i += 2; continue; }
                if (c == '"') quoted = false;
            } else {
                if (c == ' ' || c == '\t') break;
                if (c == '"') quoted = true;
            }
            ++i;
        }
        words.emplace_back(q.substr(start, i - start));
    }
    return words;
}

// Content terms for the message index, from free text.
inline std::vector<std::string> content_terms(std::string_view text,
                                              bool last_prefix) {
    std::vector<std::string> runs;
    std::string current;
    for (const unsigned char c : text) {
        if (is_alnum(c)) {
            current.push_back(c >= 'A' && c <= 'Z'
                                  ? static_cast<char>(c - 'A' + 'a')
                                  : static_cast<char>(c));
        } else if (!current.empty()) {
            runs.push_back(std::move(current));
            current.clear();
        }
    }
    if (!current.empty()) runs.push_back(std::move(current));
    std::vector<std::string> out;
    for (std::size_t i = 0; i < runs.size(); ++i) {
        const bool last = i + 1 == runs.size();
        // A one-character ASCII term: interior ones drop, a trailing one
        // survives only while it can still prefix-match.
        if (runs[i].size() == 1 && !(last && last_prefix)) continue;
        out.push_back(runs[i]);
    }
    return out;
}

// --- The operator tables ---------------------------------------------------

inline const std::vector<std::string>& known_operators() {
    static const std::vector<std::string> ops = {
        "in", "from", "before", "after", "on", "during", "within", "has",
        "is", "tag", "space", "state", "harness", "attention", "origin",
        "source", "label", "last_active", "with", "category", "project",
        "workspace"};
    return ops;
}
inline bool known_operator(std::string_view op) {
    const auto& ops = known_operators();
    return std::find(ops.begin(), ops.end(), op) != ops.end();
}

// Closed vocabularies, normalized spelling first. Singular and plural both
// read for has:; a rejected typed value can still be valid legacy, which
// is how is:done and has:node work in one table here.
inline std::string normalized_is(std::string_view v) {
    if (v == "subagent" || v == "sub-agent") return "child";
    if (v == "parent") return "root";
    if (v == "mentions") return "mention";
    if (v == "threads") return "thread";
    if (v == "finished") return "done";
    if (v == "needs_me" || v == "needsme") return "needs-me";
    static constexpr std::string_view kOk[] = {
        "unread", "pinned", "archived", "running", "chat", "session",
        "child", "root", "mention", "thread", "blocked", "review",
        "needs-me", "mine", "automation", "home", "done", "unarchived",
        "starred", "unpinned", "unstarred", "chat"};
    for (const std::string_view ok : kOk)
        if (ok == v) return std::string(v);
    return {};
}
inline std::string normalized_has(std::string_view v) {
    if (v == "human") return "humans";
    if (v == "image") return "images";
    if (v == "file") return "files";
    if (v == "diffs") return "diff";
    if (v == "issues") return "issue";
    if (v == "links") return "link";
    if (v == "subagents" || v == "sub-agents" || v == "child") return "children";
    if (v == "nodes") return "node";
    static constexpr std::string_view kOk[] = {
        "humans", "images", "files", "diff", "issue", "link", "code",
        "children", "node", "status"};
    for (const std::string_view ok : kOk)
        if (ok == v) return std::string(v);
    return {};
}

// Whether a trailing value is visibly on its way to a closed word.
inline bool partial_closed(std::string_view op, std::string_view v) {
    if (v.empty()) return true;
    std::vector<std::string_view> words;
    if (op == "is")
        words = {"unread", "pinned", "archived", "running", "chat",
                 "session", "child", "subagent", "root", "parent",
                 "mentions", "threads", "blocked", "review", "needs-me",
                 "mine", "automation", "home", "done", "finished",
                 "unarchived", "starred", "unpinned", "chat"};
    else if (op == "has")
        words = {"humans", "images", "files", "diff", "issue", "link",
                 "code", "children", "subagents", "node", "status"};
    else if (op == "attention") words = {"concerned", "review"};
    else if (op == "state")
        words = {"working", "waiting", "blocked", "done", "failed"};
    else if (op == "before" || op == "after" || op == "on" ||
             op == "during" || op == "last_active")
        words = {"today", "yesterday", "tomorrow", "this", "last",
                 "january", "february", "march", "april", "may", "june",
                 "july", "august", "september", "october", "november",
                 "december", "sunday", "monday", "tuesday", "wednesday",
                 "thursday", "friday", "saturday"};
    for (const std::string_view w : words)
        if (w.size() > v.size() && w.substr(0, v.size()) == v) return true;
    return false;
}

inline Query parse(std::string_view q, std::int64_t now,
                   Availability have = {}) {
    Query out;
    std::string rest;
    const std::vector<std::string> words = lex_words(q);
    const bool ends_open = !q.empty() && q.back() != ' ' && q.back() != '\t';
    out.last_term_prefix =
        ends_open && is_alnum(static_cast<unsigned char>(q.back()));

    for (std::size_t wi = 0; wi < words.size(); ++wi) {
        std::string word = words[wi];
        const bool negated = word.size() > 1 && word[0] == '-';
        const std::string body = negated ? word.substr(1) : word;
        const std::size_t colon = body.find(':');
        std::string op;
        std::string raw_value;
        if (colon != std::string::npos && colon > 0) {
            const std::string head = lowered_str(std::string_view(body).substr(0, colon));
            const bool shaped = std::all_of(head.begin(), head.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || c == '_';
            });
            if (shaped && known_operator(head)) {
                op = head;
                raw_value = body.substr(colon + 1);
            }
        }
        if (op.empty()) {
            if (!rest.empty()) rest += ' ';
            rest += unquote(word);
            continue;
        }
        // Unquoted two-word values: `during:last week`, `within:30 days`.
        // The next word is consumed only when it completes the value.
        if (wi + 1 < words.size() && raw_value.find('"') == std::string::npos) {
            const std::string low = lowered_str(raw_value);
            const std::string next = lowered_str(words[wi + 1]);
            const bool date_op = op == "during" || op == "before" ||
                                 op == "after" || op == "on";
            if ((date_op && (low == "last" || low == "this") &&
                 (next == "week" || next == "month" || next == "year")) ||
                (op == "within" && whole_number(low) &&
                 (next == "day" || next == "days"))) {
                raw_value += " " + words[wi + 1];
                word += " " + words[wi + 1];
                ++wi;
            }
        }
        const bool trailing = ends_open && wi + 1 == words.size();
        if (raw_value.empty()) {
            out.pending.push_back(word);  // a bare operator is pending
            continue;
        }
        // Retired and never-answerable operators parse so they can be named.
        if (op == "category" || op == "project" || op == "workspace") {
            out.ignored.push_back(word);
            continue;
        }

        Query::Filter f;
        f.negated = negated;
        f.op = op == "source" ? "origin" : op;
        f.raw = word;
        bool ok = true;
        bool unanswerable = false;
        // label: keeps its comma (open values); every other typed and
        // legacy any-of splits outside quotes.
        const std::vector<std::string> alts =
            op == "label" ? std::vector<std::string>{unquote(raw_value)}
                          : split_alternatives(raw_value);
        if (alts.empty()) ok = false;

        const auto date_filter = [&](Query::Relation rel, bool last_active) {
            f.kind = Query::Kind::Date;
            f.relation = rel;
            f.last_active = last_active;
            for (const std::string& a : alts) {
                std::optional<Span> span;
                if (op == "within" || (last_active && within_days(a) > 0)) {
                    const int days = within_days(a);
                    if (days > 0)
                        span = Span{local_midnight(now, -(days - 1)),
                                    local_midnight(now, 1)};
                } else if (last_active) {
                    const std::string low = lowered_str(a);
                    std::int64_t start = 0;
                    if (low == "today" || low == "yesterday")
                        span = date_span(low, now);
                    else if (parse_date(low, &start))
                        span = Span{start, local_midnight(start, 1)};
                } else span = date_span(a, now);
                if (!span) { ok = false; break; }
                f.spans.push_back(*span);
                f.values.push_back(lowered_str(a));
            }
        };

        if (op == "before") date_filter(Query::Relation::Before, false);
        else if (op == "after") date_filter(Query::Relation::After, false);
        else if (op == "on" || op == "during" || op == "within")
            date_filter(Query::Relation::Inside, false);
        else if (op == "last_active") date_filter(Query::Relation::Inside, true);
        else if (op == "is") {
            f.kind = Query::Kind::Is;
            bool mine = false;
            for (const std::string& a : alts) {
                const std::string v = normalized_is(lowered_str(a));
                if (v.empty()) { ok = false; break; }
                if (!have.chats && (v == "chat" || v == "mention" ||
                                    v == "thread" || v == "chat"))
                    unanswerable = true;
                if (v == "mine") mine = true;
                else f.values.push_back(v);
            }
            if (ok && mine) {
                if (f.values.empty()) f.values.push_back("mine");
                else {
                    // mine stands as its own filter, never as an any-of
                    // alternative that admits every owned row.
                    Query::Filter own;
                    own.kind = Query::Kind::Is;
                    own.negated = negated;
                    own.op = "is";
                    own.raw = word;
                    own.values = {"mine"};
                    if (std::find(out.filters.begin(), out.filters.end(), own) ==
                        out.filters.end())
                        out.filters.push_back(own);
                }
            }
        } else if (op == "has") {
            f.kind = Query::Kind::Has;
            for (const std::string& a : alts) {
                const std::string v = normalized_has(lowered_str(a));
                if (v.empty()) { ok = false; break; }
                if ((!have.people && v == "humans") ||
                    (!have.attachments && (v == "images" || v == "files")) ||
                    (!have.links && (v == "link" || v == "diff" ||
                                     v == "issue" || v == "code")))
                    unanswerable = true;
                f.values.push_back(v);
            }
        } else if (op == "attention") {
            f.kind = Query::Kind::Attention;
            for (const std::string& a : alts) {
                const std::string v = lowered_str(a);
                if (v != "concerned" && v != "review") { ok = false; break; }
                f.values.push_back(v);
            }
        } else if (op == "state" || op == "harness") {
            f.kind = op == "state" ? Query::Kind::State : Query::Kind::Harness;
            if (op == "harness" && !have.harness) unanswerable = true;
            for (const std::string& a : alts) f.values.push_back(lowered_str(a));
            // Open vocabulary, but a trailing proper prefix of a known
            // state is still the caret mid-word.
            if (trailing && op == "state" && alts.size() == 1 &&
                partial_closed(op, lowered_str(alts[0])))
                ok = false;
        } else if (op == "origin" || op == "source") {
            f.kind = Query::Kind::Origin;
            for (const std::string& a : alts)
                f.values.emplace_back(::api::origin::term_of(lowered_str(a)));
        } else if (op == "in") {
            f.kind = Query::Kind::In;
            for (const std::string& a : alts) {
                if (!a.empty() && a[0] == '#' && !have.chats) unanswerable = true;
                f.values.push_back(lowered_str(a));
            }
        } else if (op == "space") {
            f.kind = Query::Kind::Space;
            for (const std::string& a : alts) f.values.push_back(lowered_str(a));
        } else if (op == "from") {
            f.kind = Query::Kind::From;
            if (!have.people) unanswerable = true;
            for (const std::string& a : alts) {
                std::string v = lowered_str(a);
                if (!v.empty() && v[0] == '@') v = v.substr(1);
                if (v == "you") v = "me";
                f.values.push_back(v);
            }
        } else if (op == "with") {
            f.kind = Query::Kind::With;
            if (!have.people) unanswerable = true;
            for (const std::string& a : alts) {
                // Repeats AND because each token is its own filter; a
                // comma list here still has to be ids.
                if (a.empty() || a.size() > 20 ||
                    !std::all_of(a.begin(), a.end(),
                                 [](char c) { return c >= '0' && c <= '9'; }))
                    unanswerable = true;
                f.values.push_back(a);
            }
        } else if (op == "tag") {
            f.kind = Query::Kind::Tag;
            if (!have.tags) unanswerable = true;
            for (const std::string& a : alts) f.values.push_back(lowered_str(a));
        } else if (op == "label") {
            f.kind = Query::Kind::Label;
            if (!have.labels) unanswerable = true;
            f.values.push_back(lowered_str(alts[0]));
        }

        if (!ok) {
            // A trailing partial operator is held back; a settled bad
            // value is named ignored and behaves as absent.
            const std::string first = alts.empty() ? "" : lowered_str(alts.back());
            if (trailing && (partial_closed(op, first) || op == "within" ||
                             op == "before" || op == "after" || op == "on" ||
                             op == "during" || op == "last_active" ||
                             op == "state"))
                out.pending.push_back(word);
            else
                out.ignored.push_back(word);
            continue;
        }
        if (unanswerable) {
            out.ignored.push_back(word);
            continue;
        }
        if (f.last_active && !f.spans.empty()) {
            out.hasDay = true;
            out.dayStart = f.spans.front().start;
            out.dayEnd = f.spans.front().end;
        }
        if (std::find(out.filters.begin(), out.filters.end(), f) ==
            out.filters.end())
            out.filters.push_back(std::move(f));
    }
    out.text = std::move(rest);
    out.terms = content_terms(out.text, out.last_term_prefix);
    return out;
}

// The `last_active:` value in a query as typed, lower-cased; "" when there
// is none. The Filter menu reads it to tick the row that is in force.
inline std::string last_active_value(std::string_view q) {
    for (const std::string& word : lex_words(q)) {
        const std::string low = lowered_str(word);
        if (low.size() > kLastActive.size() &&
            std::string_view(low).substr(0, kLastActive.size()) == kLastActive)
            return low.substr(kLastActive.size());
    }
    return {};
}

// The query with every `last_active:` token removed and, when `value` is
// not empty, one `last_active:<value>` appended -- what the menu's rows
// write, so the menu and a typed token are the same filter.
inline std::string with_last_active(std::string_view q, std::string_view value) {
    std::string out;
    for (const std::string& word : lex_words(q)) {
        const std::string head = lowered_str(
            std::string_view(word).substr(0, std::min(word.size(), kLastActive.size())));
        if (word.size() > kLastActive.size() && head == kLastActive) continue;
        if (!out.empty()) out += ' ';
        out += word;
    }
    if (!value.empty()) {
        if (!out.empty()) out += ' ';
        out += std::string(kLastActive) + std::string(value);
    }
    return out;
}

// Toggle one plain token in the search text, which is how the Filter
// menu's Show only rows work: choosing one and typing it are the same act,
// it lights the count pill, and it can be saved as a view.
inline std::string toggled_token(std::string_view q, std::string_view token) {
    std::string out;
    bool found = false;
    for (const std::string& word : lex_words(q)) {
        if (lowered_str(word) == lowered_str(token)) { found = true; continue; }
        if (!out.empty()) out += ' ';
        out += word;
    }
    if (!found) {
        if (!out.empty()) out += ' ';
        out += token;
    }
    return out;
}
inline bool has_token(std::string_view q, std::string_view token) {
    for (const std::string& word : lex_words(q))
        if (lowered_str(word) == lowered_str(token)) return true;
    return false;
}

}  // namespace hanabi::sidebar_query
