#pragma once

// ---------------------------------------------------------------------------
// The prompt a reader is in the middle of, kept without walking the thread.
//
// "Pin prompt at top" needs one fact a frame: the last user prompt at or
// above the row under the viewport's top edge. Finding it by scanning
// backwards would make a long reply cost whatever its length is on every
// frame, which is exactly the transcript shape the strip exists for. So a
// pane keeps its prompts once, in row order, and the frame binary-searches
// them beside the ledger's own O(log N) answer for the viewport row.
//
// Keeping them current follows the ledger's discipline rather than a bare
// revision number. A revision alone would rebuild on every streamed token,
// because a token is an update mutation; the mutation log says which rows
// actually changed, so an assistant row growing for minutes visits that one
// row a frame and touches no prompt. A reset, a lost base revision, or a
// prepend mixed with other notes (whose indices describe a list that has
// since shifted) rebuilds, on frames that are already reindexing the thread
// for layout.
//
// The label is made once, when the prompt enters the memo: the first line
// with words on it, secret-redacted like the bubble it came from, capped
// before the redactor sees it so a pasted log doesn't make the memo scan
// what the strip could never show.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../api/types.h"
#include "redact_secrets.h"
#include "transcript_ledger.h"

namespace ecs::model {

struct StickyPrompt {
    std::size_t row = 0;
    std::string id;
    std::string label;
};

inline std::string sticky_prompt_label(const api::Message& m) {
    std::string_view text(m.text);
    std::string line;
    while (!text.empty()) {
        const std::size_t nl = text.find('\n');
        std::string_view candidate =
            nl == std::string_view::npos ? text : text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view()
                                            : text.substr(nl + 1);
        while (!candidate.empty() &&
               (candidate.front() == ' ' || candidate.front() == '\t' ||
                candidate.front() == '\r'))
            candidate.remove_prefix(1);
        while (!candidate.empty() &&
               (candidate.back() == ' ' || candidate.back() == '\t' ||
                candidate.back() == '\r'))
            candidate.remove_suffix(1);
        // A fence names the container, not the ask. The line inside it is
        // the first thing a reader would recognise the prompt by.
        if (candidate.empty() || candidate.starts_with("```") ||
            candidate.starts_with("~~~"))
            continue;
        line = std::string(candidate.substr(0, 1024));
        break;
    }
    if (line.empty()) {
        for (const api::Attachment& a : m.attachments) {
            const std::string& name = !a.name.empty() ? a.name : a.path;
            if (!name.empty()) return "Attachment: " + name;
        }
        return {};
    }
    const std::string redacted = hanabi::redact::redact_secrets(line);
    std::string out;
    bool space = false;
    for (const char c : redacted) {
        if (c == ' ' || c == '\t' || c == '\r') {
            space = !out.empty();
            continue;
        }
        if (space) out.push_back(' ');
        space = false;
        out.push_back(c);
        if (out.size() >= 240) break;
    }
    while (!out.empty() &&
           (static_cast<unsigned char>(out.back()) & 0xc0U) == 0x80U)
        out.pop_back();
    if (!out.empty() &&
        (static_cast<unsigned char>(out.back()) & 0xc0U) == 0xc0U)
        out.pop_back();
    return out;
}

class StickyPromptMemo {
  public:
    struct Stats {
        std::size_t builds = 0;
        std::size_t rows_visited = 0;
        std::size_t hits = 0;
    };

    void sync(const std::string& thread,
              const std::vector<api::Message>& messages,
              const TranscriptMutationLog& log) {
        if (!ready_ || thread != thread_ ||
            broadcast_ != hanabi::redact::broadcast_mode()) {
            rebuild(thread, messages, log);
            return;
        }
        if (log.revision() == revision_) {
            if (messages.size() != messageCount_) {
                rebuild(thread, messages, log);
                return;
            }
            ++stats_.hits;
            return;
        }
        const auto& entries = log.entries();
        std::size_t k = 0;
        while (k < entries.size() && entries[k].base_revision != revision_)
            ++k;
        if (k == entries.size()) {
            rebuild(thread, messages, log);
            return;
        }
        bool prepend = false;
        for (std::size_t i = k; i < entries.size(); ++i) {
            if (entries[i].kind == TranscriptMutationKind::Reset) {
                rebuild(thread, messages, log);
                return;
            }
            prepend = prepend ||
                      entries[i].kind == TranscriptMutationKind::Prepend;
        }
        // A lone prepend is a shift plus the rows it brought. A prepend
        // beside an append or update makes those notes' indices describe
        // the list before the shift, so that frame rebuilds rather than
        // doing index archaeology to save one walk.
        if (prepend && entries.size() - k != 1) {
            rebuild(thread, messages, log);
            return;
        }
        for (; k < entries.size(); ++k) {
            const TranscriptMutation& m = entries[k];
            if (m.base_revision != revision_ ||
                !apply(m, messages)) {
                rebuild(thread, messages, log);
                return;
            }
            revision_ = m.revision;
        }
        messageCount_ = messages.size();
    }

    // The last prompt at or above `row`, or nothing when the viewport is
    // still above the first thing the reader asked.
    [[nodiscard]] const StickyPrompt* governing(std::size_t row) const {
        const auto after = std::upper_bound(
            prompts_.begin(), prompts_.end(), row,
            [](std::size_t value, const StickyPrompt& p) {
                return value < p.row;
            });
        if (after == prompts_.begin()) return nullptr;
        return &*(after - 1);
    }

    [[nodiscard]] const std::vector<StickyPrompt>& prompts() const {
        return prompts_;
    }
    [[nodiscard]] const Stats& stats() const { return stats_; }

  private:
    static std::optional<StickyPrompt> prompt_at(
        const std::vector<api::Message>& messages, std::size_t row) {
        const api::Message& m = messages[row];
        if (m.role != api::Role::User || m.kind != api::EventKind::Text)
            return std::nullopt;
        std::string label = sticky_prompt_label(m);
        if (label.empty()) return std::nullopt;
        return StickyPrompt{row, m.id.empty() ? m.local_id : m.id,
                            std::move(label)};
    }

    void rebuild(const std::string& thread,
                 const std::vector<api::Message>& messages,
                 const TranscriptMutationLog& log) {
        thread_ = thread;
        broadcast_ = hanabi::redact::broadcast_mode();
        ready_ = true;
        prompts_.clear();
        for (std::size_t i = 0; i < messages.size(); ++i) {
            ++stats_.rows_visited;
            if (auto p = prompt_at(messages, i))
                prompts_.push_back(std::move(*p));
        }
        revision_ = log.revision();
        messageCount_ = messages.size();
        ++stats_.builds;
    }

    bool apply(const TranscriptMutation& m,
               const std::vector<api::Message>& messages) {
        switch (m.kind) {
            case TranscriptMutationKind::Reset:
                return false;
            case TranscriptMutationKind::Prepend: {
                // A prepend planned against another count isn't a shift
                // of this list (transcript_ledger.h says how one happens).
                if (messageCount_ > messages.size() ||
                    m.count != messages.size() - messageCount_)
                    return false;
                for (StickyPrompt& p : prompts_) p.row += m.count;
                std::vector<StickyPrompt> head;
                for (std::size_t i = 0; i < m.count; ++i) {
                    ++stats_.rows_visited;
                    if (auto p = prompt_at(messages, i))
                        head.push_back(std::move(*p));
                }
                prompts_.insert(prompts_.begin(),
                                std::make_move_iterator(head.begin()),
                                std::make_move_iterator(head.end()));
                return true;
            }
            case TranscriptMutationKind::Append: {
                if (m.first > messages.size() ||
                    (!prompts_.empty() && prompts_.back().row >= m.first))
                    return false;
                const std::size_t end =
                    std::min(messages.size(), m.first + m.count);
                for (std::size_t i = m.first; i < end; ++i) {
                    ++stats_.rows_visited;
                    if (auto p = prompt_at(messages, i))
                        prompts_.push_back(std::move(*p));
                }
                return true;
            }
            case TranscriptMutationKind::Update: {
                const std::size_t end =
                    std::min(messages.size(), m.first + m.count);
                for (std::size_t i = m.first; i < end; ++i) {
                    ++stats_.rows_visited;
                    const auto at = std::lower_bound(
                        prompts_.begin(), prompts_.end(), i,
                        [](const StickyPrompt& p, std::size_t row) {
                            return p.row < row;
                        });
                    const bool held =
                        at != prompts_.end() && at->row == i;
                    auto fresh = prompt_at(messages, i);
                    if (held && fresh) {
                        *at = std::move(*fresh);
                    } else if (held) {
                        prompts_.erase(at);
                    } else if (fresh) {
                        prompts_.insert(at, std::move(*fresh));
                    }
                }
                return m.first <= messages.size();
            }
        }
        return false;
    }

    std::string thread_;
    bool ready_ = false;
    bool broadcast_ = false;
    std::uint64_t revision_ = 0;
    std::size_t messageCount_ = 0;
    std::vector<StickyPrompt> prompts_;
    Stats stats_;
};

}  // namespace ecs::model
