#pragma once

// ---------------------------------------------------------------------------
// Feeding the one message index, a bounded slice at a time.
//
// Launch order is the reference's: open tabs, then recent activity,
// sub-agents last. The reads are spread over frames for the reason the old
// cross-session corpus learned the hard way -- a full parse a transcript,
// synchronously, on the frame somebody typed, grows with the reader's
// history forever. Eight a frame is about a millisecond, coverage climbs
// while the query is still being typed, and the coverage line says how far
// it has got rather than letting a partial corpus read as an answer.
//
// Sources, best first for one session: a transcript this Mac holds whole,
// then whichever of the backfill digest and a transcript tail reaches
// further, then the catalog preview alone. A preview is a summary of a
// line rather than the line, so it never outranks a real one and a doc
// holding only a preview does not count as content coverage.
//
// Sensitive sessions stay out entirely -- no preview, no held copy, no
// queue entry -- and a session a later catalog refuses is erased, because
// an answer remembered before the refusal must not outlive it. That is the
// Phase 0 rule, kept at the one door every line comes through.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <future>
#include <span>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../api/cold_catalog.h"
#include "../api/disk_cache.h"
#include "../api/types.h"
#include "../search/message_index.h"
#include "../util/prof.h"

namespace ecs::model {

inline std::vector<hanabi::search::IndexLine> index_lines_of(
    const api::Session& s) {
    namespace hs = hanabi::search;
    std::vector<hs::IndexLine> out;
    out.reserve(s.messages.size());
    for (const api::Message& m : s.messages) {
        hs::LineKind kind = hs::LineKind::Status;
        std::string text = m.text;
        if (m.kind == api::EventKind::Thinking ||
            (m.role == api::Role::Assistant && m.subtitle == "thinking"))
            kind = hs::LineKind::Thinking;
        else if (m.role == api::Role::Tool || m.kind == api::EventKind::ToolCall) {
            kind = hs::LineKind::Tool;
            text = m.subtitle;
            if (!m.text.empty()) text += (text.empty() ? "" : " ") + m.text;
            if (!m.tool_result.empty()) text += " " + m.tool_result;
            if (!m.tool_input.empty()) text += " " + m.tool_input;
        } else if (m.kind == api::EventKind::Text && m.role == api::Role::User)
            kind = hs::LineKind::You;
        else if (m.kind == api::EventKind::Text && m.role == api::Role::Assistant)
            kind = hs::LineKind::Agent;
        for (const auto& a : m.attachments)
            if (!a.name.empty()) text += (text.empty() ? "" : " ") + a.name;
        if (!text.empty()) out.push_back({kind, std::move(text), m.id});
    }
    return out;
}

// Whichever disk copy reaches further, in the tagged form the index
// quotes. Indexing reads it once on a worker and keeps only postings; a
// hit that needs ranking or a snippet reads it again through here.
inline std::vector<hanabi::search::IndexLine> disk_index_lines(const std::string& id) {
    std::vector<hanabi::search::IndexLine> lines;
    bool whole = false;
    if (auto disk = api::disk_cache::load_transcript(id)) {
        lines = index_lines_of(*disk);
        whole = !disk->has_more_older;
    }
    if (!whole)
        if (auto digest = api::disk_cache::load_search_digest(id)) {
            auto decoded = hanabi::search::decode_digest(*digest);
            if (decoded.size() > lines.size()) lines = std::move(decoded);
        }
    return lines;
}

struct SearchIndexState {
    explicit SearchIndexState(
        std::size_t byteBudget = hanabi::search::kMaxIndexBytes)
        : index(byteBudget) {}

    // Set on first drive rather than in a constructor: AppComponent is
    // linked into tests that don't carry the disk cache.
    void ensure_provider() {
        if (provider_set_) return;
        provider_set_ = true;
        index.set_line_provider(disk_index_lines);
        // Digests stream; a cached transcript is JSON and doesn't, so a
        // conversation that has one falls back to reading it whole.
        index.set_line_scanner([](const std::string& id,
                                  const std::function<bool(
                                      const hanabi::search::IndexLine&)>& visit) {
            if (api::disk_cache::load_transcript(id)) return false;
            return api::disk_cache::scan_search_digest(
                id, [&](const std::string& raw) {
                    const auto lines = hanabi::search::decode_digest(raw);
                    return lines.empty() || visit(lines.front());
                });
        });
    }
    hanabi::search::MessageIndex index;
    static constexpr std::size_t kReadPerFrame = 8;

    [[nodiscard]] bool reading() const { return cursor_ < queue_.size() || pendingDisk_; }
    [[nodiscard]] std::size_t pending() const {
        return reading() ? queue_.size() - cursor_ : 0;
    }
    [[nodiscard]] std::size_t queued() const { return queue_.size(); }

    // The quiet coverage line, or "" when the index is current and the
    // backfill has nothing to admit (the loader's searchIndexingLine is
    // the caller's to prefer; this covers the disk read itself).
    [[nodiscard]] std::string coverage_line(std::size_t catalog) const {
        if (reading())
            return "Still reading conversations on this Mac \xe2\x80\x94 " +
                   std::to_string(cursor_) + " of " +
                   std::to_string(queue_.size()) + " read";
        if (index.at_ceiling())
            return "Messages searched in " +
                   std::to_string(index.content_docs()) +
                   " conversations, the index ceiling \xe2\x80\x94 others by title";
        if (catalog > 0 && index.content_docs() < catalog)
            return "Messages searched in " +
                   std::to_string(index.content_docs()) + " of " +
                   std::to_string(catalog) +
                   " conversations \xc2\xb7 others by title and preview";
        return {};
    }

    // The reader's ceiling, applied live. Shrinking evicts in the index
    // itself and keeps the feeder's marks, so the evicted digests
    // aren't read straight back just to be refused. Growing has to
    // forget what the feeder learned while the index was full, or the
    // room stays empty. A conversation the ceiling refused was still
    // marked loaded, and one evicted by a shrink kept its mark too,
    // so the queue would never offer either again until its digest
    // moved. Dropping the marks for everything the index doesn't hold
    // as content, then asking for a fresh sync, puts them back in
    // launch order on the bounded worker reads. The same reasoning
    // clears the cold generations: archived previews a shrink evicted
    // won't return from a scan that thinks it already ran.
    void set_byte_budget(std::size_t bytes) {
        if (bytes == index.byte_budget()) return;
        const bool growing = bytes > index.byte_budget();
        index.set_byte_budget(bytes);
        if (!growing) return;
        const auto held_as_content = [&](const std::string& id) {
            const auto* doc = index.doc(id);
            return doc != nullptr && doc->content;
        };
        std::erase_if(loaded_, [&](const auto& e) {
            return !held_as_content(e.first);
        });
        std::erase_if(held_, [&](const auto& e) {
            return !held_as_content(e.first);
        });
        std::erase_if(heldAt_, [&](const auto& e) {
            return !held_as_content(e.first);
        });
        std::erase_if(preview_, [&](const auto& e) {
            return index.doc(e.first) == nullptr;
        });
        queue_.clear();
        cursor_ = 0;
        synced_ = false;
        coldGeneration_ = coldBaseGeneration_ = 0;
        coldChildGeneration_ = coldChildBaseGeneration_ = 0;
    }

    void drive(
        const std::vector<api::SessionSummary>& sessions,
        const std::vector<api::SessionSummary>& children,
        std::uint64_t revision, std::uint64_t child_revision,
        std::span<const std::string_view> open,
        std::span<const api::Session* const> held,
        const api::ColdCatalog* cold = nullptr,
        const std::function<const api::SessionSummary*(const std::string&)>&
            lookup = {},
        const api::ColdCatalog* coldChildren = nullptr) {
        ensure_provider();
        const std::uint64_t generation = api::disk_cache::content_generation();
        if (!synced_ || revision != revision_ ||
            child_revision != child_revision_ ||
            (!reading() && generation != generation_)) {
            hanabi::prof::Scope _p("search_index.sync");
            sync(sessions, children, revision, child_revision, open, generation, cold, lookup, coldChildren);
        }
        // Indexing runs on a worker, one job at a time, and the frame only
        // admits what it finished. Both halves used to run here: a live row
        // landing on a long thread re-tokenised the whole loaded transcript
        // in the frame that showed it, and the disk queue read and parsed
        // eight transcripts a frame until it drained. Either one is a scroll
        // that stops for as long as the work takes, and with three live panes
        // refetching a second apart they took turns doing it.
        if (pending_.valid() &&
            pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            for (auto& doc : pending_.get())
                if (!refused_.count(doc.id)) index.put_prepared(std::move(doc));
            pendingDisk_ = false;
        }
        if (pending_.valid()) return;

        // Held transcripts are the freshest lines there are; five cached
        // threads and the open panes are cheap to check every frame, and
        // a signature keeps the check from becoming a reindex. One changed
        // transcript a job, so a busy worker never queues a backlog of
        // snapshots that are stale before they run -- the signature stays
        // unrecorded and the next quiet frame takes the newest copy.
        //
        // A thread that just reindexed waits out a short window before
        // it may again. Streaming was the pathological case: every token
        // moved the signature, so the frame copied every message of a
        // 3,800-message thread into index lines and a worker
        // re-tokenised the lot, a few times a second, for a search
        // nobody was running. The first change still lands at once --
        // opening a thread, a live row arriving -- and a burst then
        // costs one reindex per window instead of one a token, with the
        // newest copy taken when the window closes. The idle pulse
        // draws twice a second, so a deferred copy can't wait for
        // input that never comes.
        {
            hanabi::prof::Scope _pheld("search_index.held");
            for (const api::Session* s : held) {
                if (s == nullptr || s->summary.id.empty()) continue;
                if (refused_.count(s->summary.id) ||
                    api::session_modes_refuse_storage(s->summary)) {
                    index.erase(s->summary.id);
                    continue;
                }
                std::uint64_t sig = s->messages.size() * 1315423911u;
                if (!s->messages.empty()) {
                    const api::Message& last = s->messages.back();
                    sig ^= std::hash<std::string>{}(last.id) +
                           std::hash<std::string>{}(last.text) * 1099511628211u;
                }
                if (held_[s->summary.id] == sig && sig != 0) continue;
                const auto now = std::chrono::steady_clock::now();
                if (const auto at = heldAt_.find(s->summary.id);
                    at != heldAt_.end() &&
                    now - at->second < kHeldReindexWindow)
                    continue;
                held_[s->summary.id] = sig;
                heldAt_[s->summary.id] = now;
                hanabi::prof::tick("search_index.held_reindex");
                hanabi::prof::tick("search_index.held_messages", s->messages.size());
                auto lines = index_lines_of(*s);
                const auto* doc = index.doc(s->summary.id);
                // A tail never replaces a fuller digest.
                if (doc != nullptr && doc->content && s->has_more_older &&
                    doc->line_count > lines.size())
                    continue;
                if (lines.empty()) continue;
                const std::string id = s->summary.id;
                pending_ = std::async(std::launch::async, [id, lines = std::move(lines)]() mutable {
                    std::vector<hanabi::search::MessageIndex::Prepared> out;
                    out.push_back(hanabi::search::MessageIndex::prepare(id, std::move(lines)));
                    return out;
                });
                return;
            }
        }
        hanabi::prof::Scope _preads("search_index.reads");
        std::vector<std::string> batch;
        for (std::size_t n = 0; n < kReadPerFrame && cursor_ < queue_.size(); ++n) {
            hanabi::prof::tick("search_index.disk_reads");
            loaded_[queue_[cursor_].first] = queue_[cursor_].second;
            if (!refused_.count(queue_[cursor_].first)) batch.push_back(queue_[cursor_].first);
            ++cursor_;
        }
        if (batch.empty()) return;
        pendingDisk_ = true;
        pending_ = std::async(std::launch::async, [batch = std::move(batch)] {
            std::vector<hanabi::search::MessageIndex::Prepared> out;
            for (const std::string& id : batch) {
                auto lines = disk_index_lines(id);
                if (!lines.empty())
                    out.push_back(hanabi::search::MessageIndex::prepare(
                        id, std::move(lines), /*spilled=*/true));
            }
            return out;
        });
    }

   private:
    void sync(
        const std::vector<api::SessionSummary>& sessions,
        const std::vector<api::SessionSummary>& children,
        std::uint64_t revision, std::uint64_t child_revision,
        std::span<const std::string_view> open, std::uint64_t generation,
        const api::ColdCatalog* cold,
        const std::function<const api::SessionSummary*(const std::string&)>&
            lookup,
        const api::ColdCatalog* coldChildren = nullptr) {
        const bool rootsMoved = revision != revision_ || !synced_;
        const bool childrenMoved =
            child_revision != child_revision_ || !synced_;
        revision_ = revision;
        child_revision_ = child_revision;
        generation_ = generation;
        synced_ = true;
        refused_ = api::disk_cache::known_sensitive_ids();
        const auto consider_preview = [&](std::string_view id,
                                          std::string_view preview,
                                          bool refuses) {
            if (refuses) refused_.emplace(id);
            if (!refused_.empty() && refused_.count(std::string(id))) {
                index.erase(std::string(id));
                return;
            }
            if (preview.empty()) return;
            const auto* doc = index.doc(id);
            const std::uint64_t sig = std::hash<std::string_view>{}(preview);
            const std::string key(id);
            if (doc != nullptr && (doc->content || preview_[key] == sig)) return;
            preview_[key] = sig;
            index.put(key, {{hanabi::search::LineKind::Preview,
                             std::string(preview), ""}});
        };
        const auto consider = [&](const api::SessionSummary& s) {
            consider_preview(s.id, s.preview,
                             api::session_modes_refuse_storage(s));
        };
        {
            hanabi::prof::Scope _p("search_index.sync_previews");
            if (rootsMoved || childrenMoved) {
                preview_.reserve(preview_.size() + sessions.size() +
                                 children.size() + (cold ? cold->size() : 0));
                index.reserve(index.size() + sessions.size() + children.size() +
                              (cold ? cold->size() : 0) +
                              (coldChildren ? coldChildren->size() : 0));
            }
            // A digest landing moves the corpus, not a preview, and a
            // root delta doesn't move twenty thousand children.
            if (rootsMoved)
                for (const auto& s : sessions) consider(s);
            if (childrenMoved)
                for (const auto& s : children) consider(s);
            // Archived previews change only when the archive does. A live
            // delta or a backfill digest used to rehash every one.
            const auto cold_previews = [&](const api::ColdCatalog* store,
                                           std::uint64_t& generation,
                                           std::uint64_t& base) {
                if (store == nullptr || store->generation() == generation)
                    return;
                generation = store->generation();
                if (store->base_generation() != base) {
                    base = store->base_generation();
                    // A preview and a refusal are all this walk came
                    // for, and both are on the probe; unpacking the
                    // archive to read them was a launch frame's whole
                    // search-index bill.
                    store->scan_base_packed([&](std::string_view packed) {
                        const auto row = api::catalog_packed::probe(packed);
                        consider_preview(row.id, row.preview,
                                         row.refuses_storage);
                    });
                }
                store->scan_overlay(
                    [&](const api::ColdCatalog::Entry& e) { consider(e.row); });
            };
            cold_previews(cold, coldGeneration_, coldBaseGeneration_);
            cold_previews(coldChildren, coldChildGeneration_,
                          coldChildBaseGeneration_);
        }
        const auto marks = [&] {
            hanabi::prof::Scope _p("search_index.sync_marks");
            return api::disk_cache::search_digest_marks();
        }();
        if (!transcripts_ || transcripts_generation_ != generation) {
            hanabi::prof::Scope _p("search_index.sync_transcripts");
            transcripts_ = api::disk_cache::transcript_ids();
            transcripts_generation_ = generation;
        }
        const auto& transcripts = *transcripts_;
        struct Candidate {
            std::string id;
            std::int64_t at = 0;
            int band = 1;  // 0 open, 1 roots, 2 children
            std::int64_t head = 0;
        };
        std::vector<Candidate> candidates;
        {
            hanabi::prof::Scope _p("search_index.sync_queue");
            // What's on disk is the small side: a hundred digests and
            // transcripts against a six-figure catalog. Start there and
            // look each one up, rather than asking every row whether a
            // file exists for it.
            std::unordered_set<std::string> wanted;
            for (const auto& [id, mark] : marks) wanted.insert(id);
            for (const auto& id : transcripts) wanted.insert(id);
            // An id a filename can't spell sits under its safe spelling;
            // only a transcript nobody can look up pays for that scan.
            std::unordered_map<std::string, const api::SessionSummary*> odd;
            if (!transcripts.empty()) {
                bool missing = false;
                for (const auto& id : transcripts)
                    if (!lookup || lookup(id) == nullptr) missing = true;
                if (missing) {
                    const auto take = [&](const api::SessionSummary& row) {
                        const bool safe =
                            row.id.size() <= 120 &&
                            std::all_of(row.id.begin(), row.id.end(),
                                        [](char c) {
                                            return (c >= 'a' && c <= 'z') ||
                                                   (c >= 'A' && c <= 'Z') ||
                                                   (c >= '0' && c <= '9') ||
                                                   c == '-' || c == '_';
                                        });
                        if (safe) return;
                        std::string name = row.id.substr(0, 120);
                        for (char& c : name)
                            if (!((c >= 'a' && c <= 'z') ||
                                  (c >= 'A' && c <= 'Z') ||
                                  (c >= '0' && c <= '9') || c == '-' ||
                                  c == '_'))
                                c = '_';
                        if (transcripts.count(name)) {
                            wanted.insert(row.id);
                            odd[row.id] = &row;
                        }
                    };
                    for (const auto& row : sessions) take(row);
                    for (const auto& row : children) take(row);
                }
            }
            for (const std::string& id : wanted) {
                if (refused_.count(id)) continue;
                const auto mark = marks.find(id);
                const bool digest = mark != marks.end();
                const std::int64_t head = digest ? mark->second.head_seq : 0;
                const auto done = loaded_.find(id);
                if (done != loaded_.end() && done->second >= head &&
                    (digest || done->second >= 0))
                    continue;
                const api::SessionSummary* row =
                    odd.count(id) ? odd[id] : (lookup ? lookup(id) : nullptr);
                std::optional<api::SessionSummary> coldRow;
                if (row == nullptr && cold != nullptr) {
                    coldRow = cold->find(id);
                    if (!coldRow && coldChildren != nullptr)
                        coldRow = coldChildren->find(id);
                    if (coldRow) row = &*coldRow;
                }
                if (row == nullptr || api::session_modes_refuse_storage(*row))
                    continue;  // a digest for a thread that's gone or refused
                const std::int64_t at = row->updated_at;
                const bool child = !row->parent_id.empty();
                candidates.push_back(
                    {id, at, std::find(open.begin(), open.end(), id) != open.end() ? 0 : (child ? 2 : 1), head});
            }
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const Candidate& a, const Candidate& b) {
                      if (a.band != b.band) return a.band < b.band;
                      if (a.at != b.at) return a.at > b.at;
                      return a.id < b.id;
                  });
        // Unread queue entries from the last sync stay ahead of nothing:
        // the new queue is the unread set, in launch order.
        queue_.clear();
        cursor_ = 0;
        for (Candidate& c : candidates) queue_.emplace_back(std::move(c.id), c.head);
    }

    std::future<std::vector<hanabi::search::MessageIndex::Prepared>> pending_;
    bool pendingDisk_ = false;
    std::vector<std::pair<std::string, std::int64_t>> queue_;
    std::size_t cursor_ = 0;
    std::uint64_t revision_ = 0;
    std::uint64_t child_revision_ = 0;
    std::uint64_t generation_ = 0;
    bool synced_ = false;
    bool provider_set_ = false;
    std::unordered_set<std::string> refused_;
    std::unordered_map<std::string, std::int64_t> loaded_;
    std::unordered_map<std::string, std::uint64_t> preview_;
    std::unordered_map<std::string, std::uint64_t> held_;
    std::unordered_map<std::string, std::chrono::steady_clock::time_point>
        heldAt_;
    static constexpr auto kHeldReindexWindow =
        std::chrono::milliseconds(750);
    std::optional<std::unordered_set<std::string>> transcripts_;
    std::uint64_t transcripts_generation_ = 0;
    std::uint64_t coldGeneration_ = 0;
    std::uint64_t coldBaseGeneration_ = 0;
    std::uint64_t coldChildGeneration_ = 0;
    std::uint64_t coldChildBaseGeneration_ = 0;
};

}  // namespace ecs::model
