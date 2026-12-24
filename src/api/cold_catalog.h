#pragma once

// Catalog records nobody is looking at, parked in a file and read back a
// row at a time.
//
// The live catalog turned out to be mostly archive: about 76,000 of
// 77,000 roots are archived, and the app held every one as a live
// summary with its own string allocations, beside an id index, a sidebar
// carve and a notification snapshot that each copied every id again.
// None of those rows draws until somebody opens Archived, searches, or
// follows a link to one, so they don't need to be summaries. They need
// to be findable.
//
// A replacement catalog is packed (catalog_packed.h) into one file in
// catalog order, with indexes of record offsets sorted by id and by
// parent at the end, and the file is mapped read-only. The parent
// index is what a fold reads: how many archived children a row has,
// and which ones they are when somebody opens it, without the app
// keeping a lean string index of the whole archive in memory to
// answer a question the file already knows. Mapped clean pages aren't
// footprint -- the system can drop them and fault them back -- so a
// scan costs time, not residency, and a lookup faults the page or two
// its record sits on. Changes after the replacement (feed deltas,
// local archive gestures, removals) land in a small in-memory overlay
// that wins over the file; the next whole catalog rewrites the file
// and the overlay empties. Nothing loads the file at launch -- the
// disk cache's catalog is still the launch source -- so the format
// carries no version anyone has to keep readable, and a file that
// can't be written falls back to the same bytes in memory rather than
// losing the archive.
//
// Rows storage refuses never come here. The caller keeps those hot,
// because a title is content and this is a file.

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "catalog_packed.h"

namespace api {

// The journal client's fingerprint for a row, kept beside it so a walk
// can tell an unchanged cold row from a changed one without decoding
// anything. The app leaves it zero.
struct ColdMark {
    std::uint64_t digest = 0;
    std::uint32_t leaves = 0;
    std::optional<std::int64_t> recency;
    std::uint32_t order = 0;    // the catalog order the row arrived in
    std::uint32_t written = 0;  // catalog revision of this copy
    bool child = false;  // a parent link, so a listing can skip the row whole
};

class ColdCatalog {
   public:
    struct Entry {
        SessionSummary row;
        ColdMark mark;
    };

    // Where the file lives. Empty means a private temporary file, which
    // is what the mock and the tests get: fiction doesn't belong in a
    // real backend's cache directory, and an unlinked file can't
    // outlive the process that invented it.
    void set_path(std::string path) { path_ = std::move(path); }

    void replace(std::vector<Entry> entries) {
        overlay_.clear();
        overlayChildDelta_.clear();
        overlayBase_ = 0;
        ++generation_;
        baseGeneration_ = generation_;
        // A row storage refuses never reaches the file, whoever handed
        // it over. It rides in the overlay, in memory, instead.
        std::vector<Entry> admitted;
        admitted.reserve(entries.size());
        for (auto& e : entries) {
            e.mark.child = !e.row.parent_id.empty();
            if (session_modes_refuse_storage(e.row)) {
                adjust_children(e.row.parent_id, 1);
                overlay_[e.row.id] = std::move(e);
            }
            else
                admitted.push_back(std::move(e));
        }
        entries = std::move(admitted);
        auto fresh = std::make_shared<Base>();
        fresh->count = entries.size();
        base_ = fresh;
        State& st = *fresh;
        if (entries.empty()) return;
        // Header, then records, then the id-sorted offset index.
        std::string out;
        out.reserve(entries.size() * 220);
        out.append(kHeader, '\0');
        std::vector<std::uint32_t> offsets;
        offsets.reserve(entries.size());
        for (const Entry& e : entries) {
            offsets.push_back(static_cast<std::uint32_t>(out.size()));
            const std::string packed = catalog_packed::pack(e.row);
            put<std::uint32_t>(out, static_cast<std::uint32_t>(packed.size()));
            put<std::uint32_t>(out, e.mark.leaves);
            put<std::uint64_t>(out, e.mark.digest);
            put<std::int64_t>(out, e.mark.recency.value_or(-1));
            put<std::uint32_t>(out, e.mark.order);
            put<std::uint32_t>(
                out,
                e.mark.written | (!e.row.parent_id.empty() ? 0x80000000u : 0));
            out.append(packed);
        }
        const auto id_at = [&](std::uint32_t off) {
            return catalog_packed::packed_id(std::string_view(out).substr(
                off + kRecord, packed_len(out, off)));
        };
        std::vector<std::uint32_t> index = offsets;
        std::sort(index.begin(), index.end(),
                  [&](std::uint32_t a, std::uint32_t b) {
                      return id_at(a) < id_at(b);
                  });
        const std::uint32_t index_at = static_cast<std::uint32_t>(out.size());
        for (const std::uint32_t off : index) put<std::uint32_t>(out, off);
        // Children by parent, catalog order kept inside a parent by the
        // stable sort. Sorted by the entries still in hand, because a
        // comparator probing packed bytes would parse a row a comparison.
        std::vector<std::uint32_t> by_parent;
        for (std::size_t i = 0; i < entries.size(); ++i)
            if (!entries[i].row.parent_id.empty())
                by_parent.push_back(static_cast<std::uint32_t>(i));
        std::stable_sort(by_parent.begin(), by_parent.end(),
                         [&](std::uint32_t a, std::uint32_t b) {
                             return entries[a].row.parent_id <
                                    entries[b].row.parent_id;
                         });
        const std::uint32_t parent_at = static_cast<std::uint32_t>(out.size());
        for (const std::uint32_t i : by_parent)
            put<std::uint32_t>(out, offsets[i]);
        const std::uint32_t parent_count =
            static_cast<std::uint32_t>(by_parent.size());
        std::memcpy(out.data(), "HNC2", 4);
        const std::uint32_t count = static_cast<std::uint32_t>(entries.size());
        std::memcpy(out.data() + 4, &count, 4);
        std::memcpy(out.data() + 8, &index_at, 4);
        std::memcpy(out.data() + 12, &parent_at, 4);
        std::memcpy(out.data() + 16, &parent_count, 4);
        entries.clear();
        entries.shrink_to_fit();
        if (!write_and_map(st, path_, out)) st.bytes = std::move(out);
    }

    void replace_rows(std::vector<SessionSummary> rows) {
        std::vector<Entry> entries;
        entries.reserve(rows.size());
        std::uint32_t order = 0;
        for (auto& row : rows) {
            Entry e;
            e.row = std::move(row);
            e.mark.order = order++;
            entries.push_back(std::move(e));
        }
        replace(std::move(entries));
    }

    void clear() { replace({}); }
    [[nodiscard]] std::size_t size() const {
        std::size_t live = base_->count - overlayBase_;
        for (const auto& [id, e] : overlay_)
            if (e) ++live;
        return live;
    }
    [[nodiscard]] bool empty() const { return size() == 0; }
    [[nodiscard]] std::uint64_t generation() const { return generation_; }
    [[nodiscard]] std::uint64_t base_generation() const {
        return baseGeneration_;
    }
    [[nodiscard]] std::size_t file_bytes() const { return data().size(); }
    [[nodiscard]] bool mapped() const { return base_->map != nullptr; }

    [[nodiscard]] std::optional<Entry> find_entry(std::string_view id) const {
        if (const auto it = overlay_.find(id);
            it != overlay_.end())
            return it->second;
        const std::uint32_t off = base_offset(id);
        if (off == 0) return std::nullopt;
        return entry_at(data(), off);
    }
    [[nodiscard]] std::optional<SessionSummary> find(
        std::string_view id) const {
        auto e = find_entry(id);
        if (!e) return std::nullopt;
        return std::move(e->row);
    }
    [[nodiscard]] bool contains(std::string_view id) const {
        if (const auto it = overlay_.find(id);
            it != overlay_.end())
            return it->second.has_value();
        return base_offset(id) != 0;
    }
    // The fingerprint alone, for a walk asking whether a page moved.
    [[nodiscard]] std::optional<ColdMark> mark_of(std::string_view id) const {
        if (const auto it = overlay_.find(id);
            it != overlay_.end()) {
            if (!it->second) return std::nullopt;
            return it->second->mark;
        }
        const std::uint32_t off = base_offset(id);
        if (off == 0) return std::nullopt;
        return mark_at(data(), off);
    }

    void upsert(Entry e) {
        if (e.row.id.empty()) return;
        if (const auto before = find_entry(e.row.id))
            adjust_children(before->row.parent_id, -1);
        adjust_children(e.row.parent_id, 1);
        note_overlay(e.row.id);
        e.mark.child = !e.row.parent_id.empty();
        overlay_[e.row.id] = std::move(e);
        ++generation_;
    }
    void upsert(SessionSummary row) {
        Entry e;
        e.row = std::move(row);
        upsert(std::move(e));
    }
    void erase(const std::string& id) {
        const auto before = find_entry(id);
        if (!before) return;
        adjust_children(before->row.parent_id, -1);
        note_overlay(id);
        overlay_[id] = std::nullopt;
        ++generation_;
    }

    // Every live row, catalog order first and overlay changes after,
    // unpacked one at a time. The visitor keeps only what it came for.
    template<typename Fn>
    void scan(Fn&& fn) const {
        const std::string_view d = data();
        if (d.size() >= kHeader) {
            const std::uint32_t index_at = get<std::uint32_t>(d, 8);
            std::size_t off = kHeader;
            while (off + kRecord <= index_at) {
                const std::uint32_t len = packed_len(d, off);
                const std::string_view id =
                    catalog_packed::packed_id(d.substr(off + kRecord, len));
                if (overlay_.empty() ||
                    overlay_.find(id) == overlay_.end())
                    fn(entry_at(d, static_cast<std::uint32_t>(off)));
                off += kRecord + len;
            }
        }
        for (const auto& [id, e] : overlay_)
            if (e) fn(*e);
    }
    [[nodiscard]] bool in_overlay(std::string_view id) const {
        return overlay_.count(id) != 0;
    }
    // The file alone, in catalog order, skipping what the overlay shadows.
    template<typename Fn>
    void scan_base(Fn&& fn) const {
        scan_base(fn, [](const ColdMark&) { return true; });
    }
    template<typename Fn, typename Keep>
    void scan_base(Fn&& fn, Keep&& keep) const {
        const std::string_view d = data();
        if (d.size() < kHeader) return;
        const std::uint32_t index_at = get<std::uint32_t>(d, 8);
        std::size_t off = kHeader;
        while (off + kRecord <= index_at) {
            const std::uint32_t len = packed_len(d, off);
            const std::string_view id =
                catalog_packed::packed_id(d.substr(off + kRecord, len));
            if (keep(mark_at(d, static_cast<std::uint32_t>(off))) &&
                (overlay_.empty() ||
                 overlay_.find(id) == overlay_.end()))
                fn(entry_at(d, static_cast<std::uint32_t>(off)));
            off += kRecord + len;
        }
    }
    // The file alone as packed bytes, for a base walk that wants a
    // probe rather than a summary a row.
    template<typename Fn>
    void scan_base_packed(Fn&& fn) const {
        const std::string_view d = data();
        if (d.size() < kHeader) return;
        const std::uint32_t index_at = get<std::uint32_t>(d, 8);
        std::size_t off = kHeader;
        while (off + kRecord <= index_at) {
            const std::uint32_t len = packed_len(d, off);
            const std::string_view packed = d.substr(off + kRecord, len);
            if (overlay_.empty() ||
                overlay_.find(catalog_packed::packed_id(packed)) ==
                    overlay_.end())
                fn(packed);
            off += kRecord + len;
        }
    }
    template<typename Fn>
    void scan_overlay(Fn&& fn) const {
        for (const auto& [id, e] : overlay_)
            if (e) fn(*e);
    }
    template<typename Fn>
    void scan_rows(Fn&& fn) const {
        scan([&](const Entry& e) { fn(e.row); });
    }

    // How many archived children a parent has. The file answers by
    // binary search and the overlay by a running adjustment, because a
    // sidebar row asks this on every frame it draws and neither a scan
    // nor hydrating the children belongs there.
    [[nodiscard]] std::size_t child_count(std::string_view parent) const {
        if (parent.empty()) return 0;
        const auto [lo, hi] = parent_range(parent);
        long n = static_cast<long>(hi - lo);
        if (const auto it = overlayChildDelta_.find(parent);
            it != overlayChildDelta_.end())
            n += it->second;
        return n > 0 ? static_cast<std::size_t>(n) : 0;
    }
    // One parent's archived children, unpacked. A fold somebody opened
    // and a roster walking a subtree are the callers; both named the
    // parent, so both pay for that parent alone.
    [[nodiscard]] std::vector<SessionSummary> children_of(
        std::string_view parent) const {
        std::vector<SessionSummary> out;
        if (parent.empty()) return out;
        const std::string_view d = data();
        const auto [lo, hi] = parent_range(parent);
        const std::uint32_t parent_at =
            d.size() >= kHeader ? get<std::uint32_t>(d, 12) : 0;
        for (std::uint32_t i = lo; i < hi; ++i) {
            const std::uint32_t off = get<std::uint32_t>(d, parent_at + i * 4u);
            const std::string_view id = catalog_packed::packed_id(
                d.substr(off + kRecord, packed_len(d, off)));
            if (!overlay_.empty() && overlay_.count(id)) continue;
            out.push_back(entry_at(d, off).row);
        }
        for (const auto& [id, e] : overlay_)
            if (e && e->row.parent_id == parent) out.push_back(e->row);
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
            return a.catalog_order < b.catalog_order;
        });
        return out;
    }
    // Every live row as packed bytes, for a scan that wants a probe
    // (catalog_packed::probe) rather than a summary. The visitor may
    // unpack the bytes it's handed; it may not keep views of them,
    // because an overlay row is packed on the spot.
    template<typename Fn>
    void scan_packed(Fn&& fn) const {
        const std::string_view d = data();
        if (d.size() >= kHeader) {
            const std::uint32_t index_at = get<std::uint32_t>(d, 8);
            std::size_t off = kHeader;
            while (off + kRecord <= index_at) {
                const std::uint32_t len = packed_len(d, off);
                const std::string_view packed = d.substr(off + kRecord, len);
                if (overlay_.empty() ||
                    overlay_.find(catalog_packed::packed_id(packed)) ==
                        overlay_.end())
                    fn(packed);
                off += kRecord + len;
            }
        }
        for (const auto& [id, e] : overlay_)
            if (e) {
                const std::string packed = catalog_packed::pack(e->row);
                fn(std::string_view(packed));
            }
    }

   private:
    static constexpr std::size_t kHeader = 24;
    static constexpr std::size_t kRecord = 32;

    // The mapped file is shared and immutable, so a copy of the catalog
    // is a snapshot a writer thread can scan while deltas land here.
    struct Base {
        std::string bytes;  // only when the file couldn't be written
        void* map = nullptr;
        std::size_t mapSize = 0;
        int fd = -1;
        std::size_t count = 0;
        ~Base() {
            if (map != nullptr) ::munmap(map, mapSize);
            if (fd >= 0) ::close(fd);
        }
    };
    using State = Base;
    std::shared_ptr<Base> base_ = std::make_shared<Base>();
    std::string path_;
    std::size_t overlayBase_ = 0;  // base rows the overlay shadows
    std::uint64_t generation_ = 1;
    std::uint64_t baseGeneration_ = 0;
    // Transparent, because every scan asks the overlay about each
    // packed id and an id string a row is the allocation the packed
    // scan exists to avoid.
    struct TextHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view s) const {
            return std::hash<std::string_view>{}(s);
        }
    };
    std::unordered_map<std::string, std::optional<Entry>, TextHash,
                       std::equal_to<>>
        overlay_;
    // What the overlay did to each parent's child count since the file
    // was written. Small by construction: one entry a parent a delta
    // actually touched, and the next whole catalog empties it.
    std::unordered_map<std::string, int, TextHash, std::equal_to<>>
        overlayChildDelta_;

    void adjust_children(const std::string& parent, int by) {
        if (!parent.empty()) overlayChildDelta_[parent] += by;
    }
    // The parent index's run for one parent, as index positions.
    [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> parent_range(
        std::string_view parent) const {
        const std::string_view d = data();
        if (d.size() < kHeader) return {0, 0};
        const std::uint32_t parent_at = get<std::uint32_t>(d, 12);
        const std::uint32_t count = get<std::uint32_t>(d, 16);
        const auto at = [&](std::uint32_t i) {
            const std::uint32_t off = get<std::uint32_t>(d, parent_at + i * 4u);
            return catalog_packed::packed_parent(
                d.substr(off + kRecord, packed_len(d, off)));
        };
        std::uint32_t lo = 0, hi = count;
        while (lo < hi) {
            const std::uint32_t mid = lo + (hi - lo) / 2;
            if (at(mid) < parent) lo = mid + 1; else hi = mid;
        }
        const std::uint32_t first = lo;
        hi = count;
        while (lo < hi) {
            const std::uint32_t mid = lo + (hi - lo) / 2;
            if (parent < at(mid)) hi = mid; else lo = mid + 1;
        }
        return {first, lo};
    }

    void note_overlay(const std::string& id) {
        if (overlay_.count(id) == 0 && base_offset(id) != 0) ++overlayBase_;
    }
    [[nodiscard]] std::string_view data() const {
        if (base_->map != nullptr)
            return {static_cast<const char*>(base_->map), base_->mapSize};
        return base_->bytes;
    }
    template<typename T>
    static void put(std::string& out, T v) {
        out.append(reinterpret_cast<const char*>(&v), sizeof(v));
    }
    template<typename T>
    static T get(std::string_view d, std::size_t off) {
        T v{};
        if (off + sizeof(v) <= d.size())
            std::memcpy(&v, d.data() + off, sizeof(v));
        return v;
    }
    static std::uint32_t packed_len(std::string_view d, std::size_t off) {
        return get<std::uint32_t>(d, off);
    }
    static ColdMark mark_at(std::string_view d, std::uint32_t off) {
        ColdMark m;
        m.leaves = get<std::uint32_t>(d, off + 4);
        m.digest = get<std::uint64_t>(d, off + 8);
        const std::int64_t recency = get<std::int64_t>(d, off + 16);
        if (recency >= 0) m.recency = recency;
        m.order = get<std::uint32_t>(d, off + 24);
        const std::uint32_t written = get<std::uint32_t>(d, off + 28);
        m.written = written & 0x7fffffffu;
        m.child = (written & 0x80000000u) != 0;
        return m;
    }
    static Entry entry_at(std::string_view d, std::uint32_t off) {
        Entry e;
        e.mark = mark_at(d, off);
        e.row =
            catalog_packed::unpack(d.substr(off + kRecord, packed_len(d, off)));
        return e;
    }
    [[nodiscard]] std::uint32_t base_offset(std::string_view id) const {
        const std::string_view d = data();
        if (d.size() < kHeader || id.empty()) return 0;
        const std::uint32_t count = get<std::uint32_t>(d, 4);
        const std::uint32_t index_at = get<std::uint32_t>(d, 8);
        std::uint32_t lo = 0, hi = count;
        while (lo < hi) {
            const std::uint32_t mid = lo + (hi - lo) / 2;
            const std::uint32_t off =
                get<std::uint32_t>(d, index_at + mid * 4u);
            const std::string_view at = catalog_packed::packed_id(
                d.substr(off + kRecord, packed_len(d, off)));
            if (at < id)
                lo = mid + 1;
            else if (id < at)
                hi = mid;
            else
                return off;
        }
        return 0;
    }
    static void unmap(State& st) {
        if (st.map != nullptr) ::munmap(st.map, st.mapSize);
        if (st.fd >= 0) ::close(st.fd);
        st.map = nullptr;
        st.mapSize = 0;
        st.fd = -1;
    }
    static bool write_and_map(State& st, const std::string& path,
                              const std::string& out) {
        std::string target = path;
        int fd = -1;
        bool temporary = target.empty();
        if (temporary) {
            const char* tmp = std::getenv("TMPDIR");
            target = std::string(tmp != nullptr && *tmp ? tmp : "/tmp") +
                     "/hanabi-cold-XXXXXX";
            std::vector<char> name(target.begin(), target.end());
            name.push_back('\0');
            fd = ::mkstemp(name.data());
            if (fd < 0) return false;
            ::unlink(name.data());  // the fd is the only name it needs
        } else {
            const std::string staging =
                target + ".tmp." +
                std::to_string(static_cast<long long>(::getpid()));
            fd = ::open(staging.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
            if (fd < 0) return false;
            // Renamed before mapping, so a reader never sees half a file
            // and the mapping keeps the inode whatever replaces it next.
            target = staging;
        }
        std::size_t done = 0;
        while (done < out.size()) {
            const ssize_t n = ::write(fd, out.data() + done, out.size() - done);
            if (n <= 0) {
                ::close(fd);
                if (!temporary) ::unlink(target.c_str());
                return false;
            }
            done += static_cast<std::size_t>(n);
        }
        if (!temporary) {
            if (::rename(target.c_str(), path.c_str()) != 0) {
                ::close(fd);
                ::unlink(target.c_str());
                return false;
            }
        }
        void* map = ::mmap(nullptr, out.size(), PROT_READ, MAP_PRIVATE, fd, 0);
        if (map == MAP_FAILED) {
            ::close(fd);
            return false;
        }
        st.fd = fd;
        st.map = map;
        st.mapSize = out.size();
        return true;
    }
};

}  // namespace api
