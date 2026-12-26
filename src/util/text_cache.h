#pragma once

// ---------------------------------------------------------------------------
// A bounded LRU keyed by (text, two floats), for memoizing a pure function of
// a string and a width.
//
// WHY THIS EXISTS AS A TYPE. hanabi now has four memos in front of text
// measurement -- the transcript's per-message render cache, its hug memo, the
// sidebar's ellipsis memo and the line-count memo this file was written for --
// and they had four different bounds, of three different kinds: "clear the
// whole thing when it hits 4096", "hold two width slots and evict the older",
// and "keep three threads". Two of those are correct for their shape and one
// (the wholesale clear) throws away the working set to punish the tail.
//
// The three properties that are not obvious and are the reason this is
// shared code rather than a fourth hand-rolled map:
//
//   1. THE BOUND IS AN EVICTION, NOT A CLEAR. A cache that empties itself at
//      the cap pays one cold frame for every entry it was holding, and does
//      it precisely when the working set is largest -- a resize drag, or a
//      fling through a long list. Evicting the least recently used costs one
//      recompute.
//   2. A LOOKUP ALLOCATES NOTHING. The map is heterogeneous: a string_view
//      searches it, so a hit is a hash and a compare. The sidebar's memo
//      carries the note explaining why this matters -- an owning key built
//      per lookup put the function back at 15% of the main thread after the
//      quadratic measurement had already been removed. Replacing measurement
//      with a malloc is a smaller win than it sounds.
//   3. THE KEY VIEWS THE ENTRY'S OWN STRING, and the index is one flat
//      table of small integers. Entries live in slots that never move, so
//      their addresses are stable across insert and erase, and a hit
//      touches the table and the entry instead of a hash node, a list node
//      and the entry. The frame asks these memos thousands of questions;
//      the node-chasing version put the memo itself back on the profile.
//      One copy of the text, not two.
//   4. IT DROPS ITSELF WHEN THE FONT CHANGES. Every value in here is a
//      measurement, and hanabi can swap the face behind a font NAME at
//      runtime with no key moving -- see src/util/text_epoch.h for the whole
//      of that. The check is in the type rather than at the call sites,
//      because a call site can forget.
//
// `size()` never exceeds `capacity()`, and tests/unit/test_text_cache.cpp
// pins that against 200x the capacity in distinct keys, along with what LRU
// order actually means at the boundary.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "text_epoch.h"

namespace hanabi::text {

template <class V>
class TextKeyCache {
  public:
    explicit TextKeyCache(std::size_t capacity)
        : cap_(capacity ? capacity : 1) {}

    // The value for (text, a, b), or nullptr. A hit is promoted to most
    // recently used, which is what makes the bound cost one recompute rather
    // than evicting the thing about to be asked for again.
    const V* find(std::string_view text, float a, float b) {
        drop_if_font_changed();
        if (table_.empty()) return nullptr;
        const int at = locate(text, a, b, hash_of(text, a, b));
        if (at < 0) return nullptr;
        promote(at);
        return &entries_[static_cast<std::size_t>(at)].value;
    }

    const V& put(std::string_view text, float a, float b, V value) {
        drop_if_font_changed();
        ensure();
        const std::uint64_t h = hash_of(text, a, b);
        if (const int at = locate(text, a, b, h); at >= 0) {
            entries_[static_cast<std::size_t>(at)].value = std::move(value);
            promote(at);
            return entries_[static_cast<std::size_t>(at)].value;
        }
        int slot;
        if (size_ >= cap_) {
            slot = lru_;
            erase_from_table(entries_[static_cast<std::size_t>(slot)]);
            unlink(slot);
            --size_;
        } else if (!free_.empty()) {
            slot = free_.back();
            free_.pop_back();
        } else {
            slot = static_cast<int>(entries_.size());
            entries_.emplace_back();
        }
        Entry& e = entries_[static_cast<std::size_t>(slot)];
        e.text.assign(text);
        e.a = a;
        e.b = b;
        e.hash = h;
        e.value = std::move(value);
        e.prev = e.next = -1;
        std::size_t at = h & (table_.size() - 1);
        while (table_[at] != 0) at = (at + 1) & (table_.size() - 1);
        table_[at] = slot + 1;
        link_front(slot);
        ++size_;
        return e.value;
    }

    std::size_t size() const { return size_; }
    std::size_t capacity() const { return cap_; }

    void clear() {
        for (auto& e : entries_) {
            e.text.clear();
            e.value = V{};
            e.prev = e.next = -1;
        }
        free_.clear();
        for (std::size_t i = entries_.size(); i-- > 0;)
            free_.push_back(static_cast<int>(i));
        std::fill(table_.begin(), table_.end(), 0);
        mru_ = lru_ = -1;
        size_ = 0;
    }

  private:
    // A memoized measurement is only valid for the glyphs it was taken with,
    // and hanabi can swap the face behind a font NAME at runtime without any
    // key changing (src/util/text_epoch.h). Checked HERE rather than at the
    // call sites, because a call site can forget and a type cannot.
    void drop_if_font_changed() {
        const unsigned now = font_epoch();
        if (now == epoch_) return;
        epoch_ = now;
        clear();
    }

    struct Entry {
        std::string text;
        float a = 0.0f;
        float b = 0.0f;
        std::uint64_t hash = 0;
        int prev = -1;  // toward MRU
        int next = -1;  // toward LRU
        V value{};
    };

    void ensure() {
        if (!table_.empty()) return;
        std::size_t n = 16;
        while (n < cap_ * 2) n <<= 1;
        table_.assign(n, 0);
        entries_.reserve(cap_);
    }

    // Hash the float BITS, not the value: two widths that differ by a hair
    // are different keys and must hash apart.
    static std::uint64_t hash_of(std::string_view text, float a, float b) {
        std::uint64_t h = std::hash<std::string_view>{}(text);
        const auto mix = [&h](float f) {
            h ^= static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(f)) +
                 0x9e3779b97f4a7c15ULL;
            h *= 0xbf58476d1ce4e5b9ULL;
            h ^= h >> 27;
        };
        mix(a);
        mix(b);
        return h;
    }

    int locate(std::string_view text, float a, float b,
               std::uint64_t h) const {
        std::size_t at = h & (table_.size() - 1);
        while (const int held = table_[at]) {
            const Entry& e = entries_[static_cast<std::size_t>(held - 1)];
            if (e.hash == h &&
                std::bit_cast<std::uint32_t>(e.a) ==
                    std::bit_cast<std::uint32_t>(a) &&
                std::bit_cast<std::uint32_t>(e.b) ==
                    std::bit_cast<std::uint32_t>(b) &&
                e.text == text)
                return held - 1;
            at = (at + 1) & (table_.size() - 1);
        }
        return -1;
    }

    // Backward-shift deletion, so the table never grows tombstones.
    void erase_from_table(const Entry& gone) {
        const std::size_t mask = table_.size() - 1;
        std::size_t at = gone.hash & mask;
        while (table_[at] == 0 ||
               &entries_[static_cast<std::size_t>(table_[at] - 1)] != &gone)
            at = (at + 1) & mask;
        for (;;) {
            table_[at] = 0;
            std::size_t probe = at;
            for (;;) {
                probe = (probe + 1) & mask;
                if (table_[probe] == 0) return;
                const std::size_t home =
                    entries_[static_cast<std::size_t>(table_[probe] - 1)]
                        .hash &
                    mask;
                // The probed entry may move into the hole only when its
                // home isn't cyclically between the hole and its slot.
                const bool between =
                    at < probe ? (home > at && home <= probe)
                               : (home > at || home <= probe);
                if (!between) break;
            }
            table_[at] = table_[probe];
            at = probe;
        }
    }

    void unlink(int slot) {
        Entry& e = entries_[static_cast<std::size_t>(slot)];
        if (e.prev >= 0)
            entries_[static_cast<std::size_t>(e.prev)].next = e.next;
        else
            mru_ = e.next;
        if (e.next >= 0)
            entries_[static_cast<std::size_t>(e.next)].prev = e.prev;
        else
            lru_ = e.prev;
        e.prev = e.next = -1;
    }
    void link_front(int slot) {
        Entry& e = entries_[static_cast<std::size_t>(slot)];
        e.prev = -1;
        e.next = mru_;
        if (mru_ >= 0) entries_[static_cast<std::size_t>(mru_)].prev = slot;
        mru_ = slot;
        if (lru_ < 0) lru_ = slot;
    }
    void promote(int slot) {
        if (slot == mru_) return;
        unlink(slot);
        link_front(slot);
    }

    std::size_t cap_;
    std::size_t size_ = 0;
    unsigned epoch_ = font_epoch();
    std::vector<Entry> entries_;  // slots; they never move (reserved)
    std::vector<int> table_;      // slot + 1, power of two, load <= 1/2
    std::vector<int> free_;
    int mru_ = -1;
    int lru_ = -1;
};

}  // namespace hanabi::text
