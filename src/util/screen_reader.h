#pragma once

// What a screen reader hears as threads work, and what the window calls
// itself while they do.
//
// The interface already names its controls, so a reader can find every
// button. What it couldn't do was say that anything had happened: a run
// finished, a question parked, a reply landed, and the only evidence was
// pixels changing. This file decides which of those changes are worth
// interrupting for, at the three levels Settings offers, and words them.
// The native bridge posts the announcement; nothing here knows about
// AppKit, sessions or messages, because the interesting cases -- a refetch
// inserting a tool row behind a reply, history paging in above everything,
// a Sensitive thread -- are much easier to hold still as plain inputs.
//
// Two rules hold at every level. Reasoning is never announced, because it
// isn't the answer and there's far too much of it. A reply isn't read out
// either: the announcement names the thread and gives the opening words,
// and the reply itself stays in the transcript for the reader to go and
// read at their own pace.

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hanabi::screen_reader {

enum class Level { Off, Status, Messages, Everything };

inline Level level_from(std::string_view name) {
    if (name == "off") return Level::Off;
    if (name == "messages") return Level::Messages;
    if (name == "everything") return Level::Everything;
    return Level::Status;
}

inline const char* level_name(Level level) {
    switch (level) {
        case Level::Off: return "off";
        case Level::Status: return "status";
        case Level::Messages: return "messages";
        case Level::Everything: return "everything";
    }
    return "status";
}

// A thread's condition, reduced to the states someone waiting on it would
// name. Approval stands apart from Waiting because the two ask different
// things of the reader, the same split the notifications make.
enum class Status { Idle, Working, Waiting, Approval, Blocked, Failed, Finished };

inline const char* status_word(Status status) {
    switch (status) {
        case Status::Idle: return "Idle";
        case Status::Working: return "Working";
        case Status::Waiting: return "Waiting on you";
        case Status::Approval: return "Approval waiting";
        case Status::Blocked: return "Blocked";
        case Status::Failed: return "Failed";
        case Status::Finished: return "Finished";
    }
    return "Idle";
}

// The descriptive window title leads with status, because a window list
// truncates from the right and the status is the part that changes. A
// Sensitive thread keeps its name out of the system's window lists, the
// way it already keeps it out of banners.
inline std::string window_title(Status status, std::string_view thread,
                                std::string_view app, bool sensitive = false) {
    std::string out = status_word(status);
    out += " \xe2\x80\x94 ";
    out += sensitive ? "Sensitive thread"
                     : (thread.empty() ? "Untitled thread" : std::string(thread));
    if (!app.empty()) {
        out += " \xe2\x80\x94 ";
        out += app;
    }
    return out;
}

struct ThreadFacts {
    std::string_view title;
    bool open = false;       // on screen in a pane
    bool child = false;
    bool muted = false;
    bool silent = false;     // hidden, archived or snoozed
    bool sensitive = false;
    bool routine_automation = false;
};

// One status change, or nothing. The thread in front of the reader always
// qualifies -- muting a thread silences banners, not the reader's own
// conversation -- while a background thread answers to the same silences
// a banner does. Children join in only at Everything, because on a busy
// afternoon they're most of the traffic and the least of the news.
inline std::optional<std::string> status_announcement(Status before, Status now,
                                                       const ThreadFacts& f,
                                                       Level level) {
    if (level == Level::Off || before == now) return std::nullopt;
    // A run that was live and now sits idle ended just as surely as one
    // carrying a done tag, only without saying so itself.
    if (now == Status::Idle) {
        if (before != Status::Working) return std::nullopt;
        now = Status::Finished;
    }
    if (!f.open) {
        if (f.silent || f.muted) return std::nullopt;
        if (f.child && level != Level::Everything) return std::nullopt;
        if (now == Status::Finished && f.routine_automation) return std::nullopt;
    }
    const char* words = nullptr;
    switch (now) {
        case Status::Working: words = "A run is working"; break;
        case Status::Waiting: words = "A run is waiting on you"; break;
        case Status::Approval: words = "An approval is waiting on you"; break;
        case Status::Blocked: words = "A run is blocked"; break;
        case Status::Failed: words = "A run failed"; break;
        case Status::Finished: words = "A run finished"; break;
        case Status::Idle: return std::nullopt;
    }
    std::string out = words;
    if (!f.sensitive && !f.title.empty()) out += " in " + std::string(f.title);
    out += ".";
    return out;
}

// ---- Transcript rows -------------------------------------------------------

enum class RowKind {
    Ignored,     // reasoning, the reader's own words, boundaries
    Reply,       // a settled assistant message
    Delivery,    // something the platform put into the thread
    Question,    // a question or approval, where it arrived
    Tool,
    SubAgent,
    Node,
    Skill,
    Notice,
    Compaction,
    Artifact,
    OtherWork,   // plans, goals, outcomes: real work, no better name here
};

enum class ToolState { None, Running, Finished, Failed };

// One transcript row as the tracker needs it. Views, not copies: the frame
// builds these over a whole transcript whenever its version moves, which
// during a stream is every frame, and the rows that announce should be
// the only ones that pay for strings.
struct Row {
    std::string_view id;
    RowKind kind = RowKind::Ignored;
    ToolState tool = ToolState::None;
    // Still arriving. A streaming reply isn't a reply yet, so the tracker
    // neither announces it nor remembers it -- the settled row it becomes
    // is the news, once.
    bool in_flight = false;
    std::string_view label;  // tool name, node, skill, child name
    std::string_view text;
};

// The opening words of a reply, as speech rather than Markdown. Headings,
// emphasis, links and fences are layout; read aloud they're noise, so the
// first prose paragraph keeps its words and loses its punctuation. A cut
// lands on a word boundary, which also keeps a credential-shaped token
// from reaching the caller in a truncated shape its redactor wouldn't
// recognise.
inline std::string opening_words(std::string_view text, std::size_t limit = 180) {
    std::string out;
    bool fenced = false;
    bool headed = false;  // a heading is a title, not the opening
    std::size_t i = 0;
    while (i < text.size()) {
        std::size_t end = text.find('\n', i);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(i, end - i);
        i = end + 1;
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t' ||
                                 line.front() == '\r'))
            line.remove_prefix(1);
        if (line.starts_with("```")) {
            fenced = !fenced;
            if (!out.empty()) break;
            continue;
        }
        if (fenced || line.empty()) {
            if (!out.empty() && !headed) break;  // one paragraph is the opening
            headed = false;
            continue;
        }
        if (line.front() == '|' || line.starts_with("---")) {
            if (!out.empty()) break;
            continue;  // a table or a rule doesn't open a reply
        }
        headed = line.front() == '#';
        while (!line.empty() && (line.front() == '#' || line.front() == '>' ||
                                 line.front() == '-' || line.front() == '*' ||
                                 line.front() == ' '))
            line.remove_prefix(1);
        if (!out.empty()) out += " ";
        for (std::size_t k = 0; k < line.size(); ++k) {
            const char c = line[k];
            if (c == '*' || c == '`' || c == '_' || c == '[' || c == '\r') continue;
            if (c == ']' && k + 1 < line.size() && line[k + 1] == '(') {
                const std::size_t close = line.find(')', k);
                if (close != std::string_view::npos) {
                    k = close;
                    continue;
                }
            }
            if (c == ']') continue;
            out += c;
        }
        if (out.size() >= limit) break;
    }
    std::string tidy;
    for (const char c : out) {
        if (c == ' ' && (tidy.empty() || tidy.back() == ' ')) continue;
        tidy += c;
    }
    while (!tidy.empty() && tidy.back() == ' ') tidy.pop_back();
    if (tidy.size() > limit) {
        std::size_t cut = tidy.rfind(' ', limit);
        if (cut == std::string::npos || cut == 0) cut = limit;
        tidy.erase(cut);
        while (!tidy.empty() && (tidy.back() == ' ' || tidy.back() == ','))
            tidy.pop_back();
        tidy += "\xe2\x80\xa6";
    }
    return tidy;
}

inline bool at_level(RowKind kind, Level level) {
    if (level == Level::Off || level == Level::Status) return false;
    if (kind == RowKind::Ignored) return false;
    if (level == Level::Everything) return true;
    return kind == RowKind::Reply || kind == RowKind::Delivery ||
           kind == RowKind::Question;
}

// Remembers which rows of one open thread the reader has already been
// told about, so each version of the transcript yields only what's new.
//
// Seen ids rather than a tail anchor, because a refetch doesn't promise
// to grow the transcript at the end: the authoritative copy of a turn
// inserts its tool rows where they ran, behind the reply that streamed
// in front of them. History paging in at the top is the one growth that
// isn't news, and those rows give themselves away -- they all sit before
// the first row the tracker already knows. A transcript with no row in
// common with the last one is a different window on the thread, and it
// becomes the baseline rather than a flood.
class TranscriptTracker {
   public:
    // The rows that arrived since the last call for this thread. The first
    // call for a thread announces nothing: opening a conversation isn't
    // news about it.
    std::vector<std::string> step(std::string_view thread, std::string_view title,
                                  bool sensitive, Level level,
                                  const std::vector<Row>& rows,
                                  bool own_stream = false) {
        std::vector<std::string> out;
        if (thread != thread_) {
            thread_.assign(thread);
            seen_.clear();
            primed_ = false;
        }
        if (!primed_) {
            prime(rows);
            return out;
        }
        std::size_t first_known = rows.size();
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (!rows[i].id.empty() && seen_.find(rows[i].id) != seen_.end()) {
                first_known = i;
                break;
            }
        if (first_known == rows.size() && !seen_.empty()) {
            seen_.clear();
            prime(rows);
            return out;
        }
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const Row& row = rows[i];
            if (row.id.empty() || row.in_flight) continue;
            const auto known = seen_.find(row.id);
            if (known == seen_.end()) {
                seen_.emplace(std::string(row.id), row.tool);
                if (i < first_known) continue;  // older history, not news
                if (!at_level(row.kind, level)) continue;
                // The live bubble already named this turn's tool as it
                // started, so its durable row landing mid-stream doesn't
                // announce the same start again. How it ends still counts.
                if (own_stream && row.kind == RowKind::Tool &&
                    row.tool == ToolState::Running)
                    continue;
                if (auto said = words(row, title, sensitive))
                    out.push_back(std::move(*said));
                continue;
            }
            // A tool row the tracker knows can still finish, and that's the
            // half worth hearing. Everything else about a known row is a
            // refetch restating it.
            if (row.kind == RowKind::Tool && known->second != row.tool) {
                const ToolState was = known->second;
                known->second = row.tool;
                if (was == ToolState::Running && at_level(row.kind, level))
                    if (auto said = words(row, title, sensitive))
                        out.push_back(std::move(*said));
            }
        }
        return out;
    }

    void reset() {
        thread_.clear();
        seen_.clear();
        primed_ = false;
    }

   private:
    struct Hash {
        using is_transparent = void;
        std::size_t operator()(std::string_view v) const {
            return std::hash<std::string_view>{}(v);
        }
    };

    void prime(const std::vector<Row>& rows) {
        for (const Row& row : rows)
            if (!row.id.empty() && !row.in_flight)
                seen_.emplace(std::string(row.id), row.tool);
        primed_ = true;
    }

    static std::string named(std::string_view what, std::string_view title,
                             bool sensitive) {
        std::string out(what);
        if (!sensitive && !title.empty()) out += " in " + std::string(title);
        return out;
    }

    static std::optional<std::string> words(const Row& row, std::string_view title,
                                            bool sensitive) {
        switch (row.kind) {
            case RowKind::Ignored:
                return std::nullopt;
            case RowKind::Reply:
            case RowKind::Delivery:
            case RowKind::Notice: {
                const char* what = row.kind == RowKind::Reply ? "New reply"
                                 : row.kind == RowKind::Delivery ? "New update"
                                                                 : "Notice";
                std::string out = named(what, title, sensitive) + ".";
                if (!sensitive) {
                    const std::string opening = opening_words(row.text);
                    if (!opening.empty()) out += " " + opening;
                }
                return out;
            }
            case RowKind::Question:
                // The question itself sits in a card the reader can reach.
                // What's being approved isn't something to read out loud
                // in a room the app knows nothing about.
                return named("A question is waiting", title, sensitive) + ".";
            case RowKind::Tool: {
                std::string out = row.tool == ToolState::Failed ? "Tool call failed"
                                : row.tool == ToolState::Finished ? "Tool call finished"
                                                                  : "Tool call started";
                if (!sensitive && !row.label.empty()) {
                    out += ": " + std::string(row.label);
                    const std::string what = opening_words(row.text, 100);
                    if (!what.empty() && what != row.label) out += ", " + what;
                }
                return out + ".";
            }
            case RowKind::SubAgent: {
                std::string out = "Sub-agent";
                if (!sensitive && !row.label.empty())
                    out += " " + std::string(row.label);
                out += row.tool == ToolState::Failed ? " failed"
                     : row.tool == ToolState::Finished ? " finished"
                                                       : " started";
                return out + ".";
            }
            case RowKind::Node: {
                std::string out = "Node";
                if (!sensitive && !row.label.empty()) out += " " + std::string(row.label);
                const std::string what =
                    sensitive ? std::string() : opening_words(row.text, 60);
                out += what.empty() ? " changed" : " " + what;
                return out + ".";
            }
            case RowKind::Skill: {
                std::string out = "Skill loaded";
                if (!sensitive && !row.label.empty())
                    out += ": " + std::string(row.label);
                return out + ".";
            }
            case RowKind::Compaction:
                return named("Earlier messages were compacted", title, sensitive) + ".";
            case RowKind::Artifact: {
                std::string out = named("New artifact", title, sensitive);
                if (!sensitive && !row.label.empty())
                    out += ": " + std::string(row.label);
                return out + ".";
            }
            case RowKind::OtherWork: {
                if (sensitive) return std::nullopt;
                const std::string opening = !row.label.empty()
                                                ? std::string(row.label)
                                                : opening_words(row.text, 120);
                if (opening.empty()) return std::nullopt;
                return opening.back() == '.' ? opening : opening + ".";
            }
        }
        return std::nullopt;
    }

    std::string thread_;
    std::unordered_map<std::string, ToolState, Hash, std::equal_to<>> seen_;
    bool primed_ = false;
};

}  // namespace hanabi::screen_reader
