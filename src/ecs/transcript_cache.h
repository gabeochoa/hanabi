#pragma once

// Pure, graphics-free LRU transcript cache (Phase X).
//
// Instant thread switching: keeps the transcript for the last few threads
// the user interacted with, each capped to its most recent messages, so
// re-opening a recently-viewed thread renders SYNCHRONOUSLY from memory with
// no async round-trip and no Loading flash. The reader chooses both counts
// (transcript_cache_limits.h; five by twenty until they do). Least-recently-
// used threads past the cap are evicted, which is the ONLY growth point.
//
// This lives in the APP layer, behind the api::Client abstraction: it caches
// api::Session values whatever backend produced them, so the mock and the
// generic http adapter benefit equally. Nothing here draws or touches a
// window / UIContext / graphics backend, so it is unit/e2e testable headlessly
// (mirrors the thread_model.h / tab_model.h pattern the e2e tests use).
//
// Backend note: for a live backend you would revalidate-in-background and swap
// in fresh data if it changed. The mock is static, so its cache is
// authoritative (no revalidation needed). The seam is `stale()` / a future
// revalidation hook; we don't over-build it here.

#include <algorithm>
#include <cstddef>
#include <list>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "../api/types.h"
#include "../transcript_cache_limits.h"

namespace ecs::model {

// The starting bound, for a cache nobody has sized yet. A live cache answers
// max_threads() and max_messages_per_thread(); these names shouldn't be
// read as the reader's current choice.
inline constexpr std::size_t kCacheMaxThreads =
    static_cast<std::size_t>(hanabi::transcript_cache_limits::kDefaultThreads);
inline constexpr std::size_t kCacheMaxMessagesPerThread =
    static_cast<std::size_t>(hanabi::transcript_cache_limits::kDefaultMessages);

// LRU cache of transcripts. Move-to-front on every access (touch/get/put) so
// the retained set is exactly the last threads you interacted with.
class TranscriptCache {
  public:
    // True if `id` is currently cached (does NOT change recency — for a pure
    // membership probe use this; use get() to fetch + mark most-recent).
    bool contains(const std::string& id) const {
        return map_.find(id) != map_.end();
    }

    // Fetch a cached transcript and mark it most-recently-used. Returns nullopt
    // on a miss (the caller then takes the async fetch path).
    std::optional<api::Session> get(const std::string& id) {
        auto it = map_.find(id);
        if (it == map_.end()) return std::nullopt;
        touch_locked(it);
        return it->second.session;  // copy out, already capped
    }

    // Insert / update a transcript, capping it to the message bound, and
    // mark it most-recently-used. Evicts least-recently-used threads until
    // a new one fits.
    void put(api::Session session) {
        const std::string id = session.summary.id;
        const bool cut = cap_messages(session);

        auto it = map_.find(id);
        if (it != map_.end()) {
            it->second.session = std::move(session);
            it->second.truncated = cut;
            touch_locked(it);
            return;
        }
        // New entry: evict LRU if at capacity.
        while (map_.size() >= max_threads_) evict_lru();
        order_.push_front(id);
        Entry e;
        e.session = std::move(session);
        e.truncated = cut;
        e.pos = order_.begin();
        map_.emplace(id, std::move(e));
    }

    // Was `id`'s copy CUT DOWN on the way in? A reader that treats what it
    // holds as the whole thread needs to know: the cross-session index called
    // a capped tail of a 400-message thread "full text" and said so in the
    // sentence whose whole job is admitting what it could not read
    // (docs/SEARCH.md S2). A size check cannot answer this — a thread with
    // exactly the message bound is complete — so the answer
    // is recorded at the cut.
    // Update ONE cached session in place without replacing its transcript
    // (the attach's slot facts change between refetches; a re-select restores
    // the pane from here and must see them).
    template <typename Fn>
    bool amend(const std::string& id, Fn&& fn) {
        auto it = map_.find(id);
        if (it == map_.end()) return false;
        fn(it->second.session);
        it->second.truncated = cap_messages(it->second.session) || it->second.truncated;
        return true;
    }

    bool truncated(const std::string& id) const {
        auto it = map_.find(id);
        return it != map_.end() && it->second.truncated;
    }

    // Read a cached transcript WITHOUT touching recency. Two readers are not
    // the user — the cross-session index walks every thread, and the sidebar's
    // snippets walk every matching row — and neither may reorder the LRU, or
    // searching once would evict what you were reading.
    const api::Session* peek(const std::string& id) const {
        auto it = map_.find(id);
        return it == map_.end() ? nullptr : &it->second.session;
    }

    // Mark an already-cached thread most-recently-used WITHOUT fetching (e.g.
    // re-focusing an open tab). No-op on a miss. Keeps the retained set
    // accurate on every interaction, not just fresh opens.
    void touch(const std::string& id) {
        auto it = map_.find(id);
        if (it != map_.end()) touch_locked(it);
    }

    std::vector<std::string> live_hot_set(
        const std::set<std::string>& open,
        const std::vector<std::string>& visible) const {
        std::vector<std::string> out;
        out.reserve(max_threads_);
        const auto add = [&](const std::string& id) {
            if (id.empty() || open.count(id) == 0 ||
                std::find(out.begin(), out.end(), id) != out.end() ||
                out.size() >= max_threads_)
                return;
            out.push_back(id);
        };
        for (const auto& id : visible) add(id);
        for (const auto& id : order_) add(id);
        return out;
    }

    // Apply the reader's counts to what the cache already holds. Shrinking
    // the message bound cuts every kept transcript to its newest messages
    // and records the cut; shrinking the thread bound evicts from the
    // least-recently-used end. The loader calls this every frame, so an
    // unchanged pair has to cost a comparison and nothing else.
    void set_limits(int threads, int messages) {
        const std::size_t nextThreads = static_cast<std::size_t>(
            hanabi::transcript_cache_limits::clamp_threads(threads));
        const std::size_t nextMessages = static_cast<std::size_t>(
            hanabi::transcript_cache_limits::clamp_messages(messages));
        if (nextThreads == max_threads_ && nextMessages == max_messages_)
            return;
        max_threads_ = nextThreads;
        max_messages_ = nextMessages;
        for (auto& [id, entry] : map_)
            entry.truncated = cap_messages(entry.session) || entry.truncated;
        while (map_.size() > max_threads_) evict_lru();
    }
    std::size_t max_threads() const { return max_threads_; }
    std::size_t max_messages_per_thread() const { return max_messages_; }

    std::size_t size() const { return map_.size(); }
    bool empty() const { return map_.empty(); }
    void clear() { map_.clear(); order_.clear(); }
    void erase(const std::string& id) {
        if (const auto it = map_.find(id); it != map_.end()) {
            order_.erase(it->second.pos);
            map_.erase(it);
        }
    }

    // Ordered ids, most-recently-used first (for tests / introspection).
    const std::list<std::string>& order() const { return order_; }

  private:
    struct Entry {
        api::Session session;
        bool truncated = false;  // messages were dropped to fit the cap
        std::list<std::string>::iterator pos;  // position in order_
    };

    // Returns whether anything was dropped.
    bool cap_messages(api::Session& s) const {
        auto& m = s.messages;
        if (m.size() <= max_messages_) return false;
        m.erase(m.begin(), m.end() - static_cast<long>(max_messages_));
        // Erasing keeps the capacity, and a Message is about half a
        // kilobyte: three long transcripts capped to sixty messages
        // still held room for all 4,332 of them (docs/perf/RAM.md).
        m.shrink_to_fit();
        return true;
    }

    void touch_locked(std::unordered_map<std::string, Entry>::iterator it) {
        // Move the id to the front of the recency list.
        order_.erase(it->second.pos);
        order_.push_front(it->first);
        it->second.pos = order_.begin();
    }

    void evict_lru() {
        if (order_.empty()) return;
        const std::string& lru = order_.back();
        map_.erase(lru);
        order_.pop_back();
    }

    std::size_t max_threads_ = kCacheMaxThreads;
    std::size_t max_messages_ = kCacheMaxMessagesPerThread;
    std::unordered_map<std::string, Entry> map_;
    std::list<std::string> order_;  // MRU front ... LRU back
};

}  // namespace ecs::model
