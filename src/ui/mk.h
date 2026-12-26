#pragma once

// A widget's identity, without re-hashing its address every frame.
//
// The library's mk() hashes the parent id, the index, the instance
// stack, and then the call site's FILE NAME and FUNCTION NAME as
// strings, a byte at a time through FNV-1a. The strings are the right
// choice for identity -- the same inline call site compiled into two
// units has two literal addresses and must still hash alike -- but
// they never change, and the frame asks the question once per widget:
// a transcript screen re-hashed something like two hundred kilobytes
// of its own source paths and signatures every frame to learn answers
// that were settled at compile time. This is the same stand-in shape
// as div.h beside it: the registry, the retirement records and the
// child links are all still the library's, and only the key is ours.
//
// A call site's string hash is computed once and kept in a flat table
// keyed by the literal addresses plus the line and column -- the
// addresses identify the cache slot, the strings decide the value, so
// two units that disagree about where a literal lives still agree
// about the widget. The frame's own facts (parent, index, instance
// stack) then mix into that one word.

#include <array>
#include <cstddef>
#include <cstdint>
#include <source_location>

#include <afterhours/src/plugins/ui/entity_management.h>

namespace hanabi::ui {

namespace mkdetail {

inline std::uint64_t stir(std::uint64_t h, std::uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ULL;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27;
    h *= 0x94d049bb133111ebULL;
    return h ^ (h >> 31);
}

inline std::uint64_t site_hash(const std::source_location& loc) {
    std::uint64_t h = 1469598103934665603ULL;
    const auto mix_str = [&h](const char* s) {
        if (s == nullptr) return;
        while (*s) {
            h ^= static_cast<unsigned char>(*s++);
            h *= 1099511628211ULL;
        }
        h ^= 0xff;
        h *= 1099511628211ULL;
    };
    mix_str(loc.file_name());
    mix_str(loc.function_name());
    h = stir(h, (static_cast<std::uint64_t>(loc.line()) << 32) |
                    loc.column());
    return h;
}

struct Site {
    const char* file = nullptr;
    const char* function = nullptr;
    std::uint64_t line_column = 0;
    std::uint64_t hash = 0;
};

inline std::uint64_t cached_site(const std::source_location& loc) {
    // Direct-mapped with a short probe: a few thousand call sites in
    // the whole app, each asked about every frame they're on screen.
    static std::array<Site, 8192> table;
    const std::uint64_t line_column =
        (static_cast<std::uint64_t>(loc.line()) << 32) | loc.column();
    std::size_t at =
        ((reinterpret_cast<std::uintptr_t>(loc.file_name()) >> 4) ^
         (reinterpret_cast<std::uintptr_t>(loc.function_name()) >> 7) ^
         line_column * 0x9e3779b97f4a7c15ULL) &
        (table.size() - 1);
    for (int probe = 0; probe < 64; ++probe) {
        Site& s = table[(at + static_cast<std::size_t>(probe)) &
                        (table.size() - 1)];
        if (s.file == loc.file_name() && s.function == loc.function_name() &&
            s.line_column == line_column)
            return s.hash;
        if (s.file == nullptr) {
            s = Site{loc.file_name(), loc.function_name(), line_column,
                     site_hash(loc)};
            return s.hash;
        }
    }
    return site_hash(loc);  // a pathological cluster; correctness first
}

}  // namespace mkdetail

inline afterhours::ui::imm::EntityParent mk(
    afterhours::Entity& parent, afterhours::EntityID otherID = -1,
    const std::source_location location = std::source_location::current()) {
    namespace imm = afterhours::ui::imm;
    std::uint64_t h = mkdetail::cached_site(location);
    h = mkdetail::stir(h, static_cast<std::uint64_t>(
                              static_cast<std::int64_t>(parent.id)));
    h = mkdetail::stir(h, static_cast<std::uint64_t>(
                              static_cast<std::int64_t>(otherID)));
    h = mkdetail::stir(h, imm::imm_instance_stack.size());
    for (const afterhours::EntityID k : imm::imm_instance_stack)
        h = mkdetail::stir(h, static_cast<std::uint64_t>(
                                  static_cast<std::int64_t>(k)));
    const imm::UI_UUID hash = static_cast<imm::UI_UUID>(h);

    // From here this is the library's mk_impl with no key: reuse a live
    // record and stamp it built, drop a record whose widget died
    // outside retirement, or create and link a fresh one.
    if (auto found = imm::existing_ui_elements.find(hash);
        found != imm::existing_ui_elements.end()) {
        auto& record = found->second;
        if (afterhours::EntityType sp =
                imm::live_ui_entity(record.entity, record.id)) {
            record.last_built_frame = imm::ui_build_frame;
            return {*sp, parent};
        }
        imm::ui_element_keys.erase(record.id);
        imm::existing_ui_elements.erase(found);
    }
    afterhours::Entity& entity =
        afterhours::ui::UICollectionHolder::get().collection.createEntity();
    imm::existing_ui_elements[hash] = {
        entity.id, imm::ui_build_frame, 0, parent.id,
        afterhours::ui::UICollectionHolder::get().collection.shared_ptr_for(
            entity)};
    imm::link_ui_child(parent.id, entity.id);
    return {entity, parent};
}

}  // namespace hanabi::ui
