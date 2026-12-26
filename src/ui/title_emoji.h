#pragma once

// Emoji in chrome titles, as the platform's own colour pictures.
//
// The text stack can't draw them (afterhours_gaps.md #627), and it
// still can't: this doesn't teach it colour glyphs, and a transcript
// message keeps its one replacement mark per cluster until the
// library can. A title is a different case. It's one line, nobody
// selects or copies from it, and the library's inline objects already
// price a box inside a label and paint a texture there -- the globe
// before a web link rides exactly that. So a sidebar row, a tab and a
// pane header can show the robot somebody put in a chat's name
// without the app growing a second text renderer.
//
// CoreText shapes each cluster (native_emoji_rgba), because it's the
// only party that knows what a family or a flag looks like this year.
// The picture is cached by cluster at one generous size and the
// renderer samples it down, the way the link globe works, so the same
// robot in a row and its tab is one texture and one shaping.
//
// The cache is the part to be careful with. Pictures are admitted
// while a title is being built, not while it's drawn, for two
// reasons: a cluster the platform won't draw has to stay text rather
// than become a blank box, and a texture a title used this frame must
// not be evicted under the draw that queued it. util/gpu_mem.h counts
// the cap against Sokol's pools. Past the cap, with everything cached
// in use this frame, a new cluster keeps its replacement mark -- the
// honest answer, and one only a sidebar full of distinct emoji meets.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <afterhours/src/plugins/ui/component_config.h>
#include <afterhours/src/plugins/ui/inline_objects.h>

#include "../native_extras.h"
#include "../util/autorelease.h"
#include "../util/gpu_mem.h"
#include "decode_to_fit.h"
#include "emoji_clusters.h"

namespace hanabi::title_emoji {

namespace detail {

// Sixty-four pixels for a picture that draws near fourteen points: a
// Retina window still has more than it needs, and the mip chain does
// the antialiasing on the way down.
inline constexpr int kSide = 64;

struct Entry {
    TextureType tex{};
    std::uint32_t frame = 0;
    std::uint64_t stamp = 0;
    bool loaded = false;
};

struct Cache {
    std::unordered_map<std::string, Entry> entries;
    std::uint64_t clock = 0;
};

inline Cache& cache() {
    static Cache held;
    return held;
}

inline std::string key_of(std::string_view cluster) {
    return "hanabi:title-emoji:" + std::string(cluster);
}

inline std::uint32_t frame() {
    return afterhours::graphics::metal_detail::g_frame_index;
}

// Make room for one more cluster, or say there isn't any. Only a
// cluster no title used this frame may go, oldest first, because the
// rest have draws queued against their textures.
inline bool make_room(Cache& held) {
    if (held.entries.size() < gpu::kMaxTitleEmojiTextures) return true;
    auto victim = held.entries.end();
    for (auto it = held.entries.begin(); it != held.entries.end(); ++it) {
        if (it->second.frame == frame()) continue;
        if (victim == held.entries.end() ||
            it->second.stamp < victim->second.stamp)
            victim = it;
    }
    if (victim == held.entries.end()) return false;
    if (victim->second.loaded) {
        const AutoreleaseFrame pool;
        gpu::note_unload(gpu::texture_bytes(kSide, kSide));
        afterhours::unload_texture(victim->second.tex);
        afterhours::ui::inline_object_registry().erase(key_of(victim->first));
    }
    held.entries.erase(victim);
    return true;
}

// Whether this cluster has a picture a title may use, shaping and
// uploading it on first sight. Failures are cached beside successes:
// an unassigned pictograph shouldn't ask CoreText again every frame.
inline bool ensure(const std::string& cluster) {
    Cache& held = cache();
    if (const auto found = held.entries.find(cluster);
        found != held.entries.end()) {
        found->second.frame = frame();
        found->second.stamp = ++held.clock;
        return found->second.loaded;
    }
    if (!make_room(held)) return false;
    Entry entry;
    entry.frame = frame();
    entry.stamp = ++held.clock;
    std::vector<unsigned char> pixels(
        static_cast<std::size_t>(kSide) * kSide * 4u, 0);
    if (native_emoji_rgba(cluster.c_str(), kSide, pixels.data()) != 0) {
        const AutoreleaseFrame pool;
        entry.tex = afterhours::metal_texture_detail::load_texture_from_pixels(
            pixels.data(), kSide, kSide);
        decode_to_fit::detail::reject_if_unsamplable(entry.tex);
        entry.loaded = entry.tex.width > 0.0f && entry.tex.height > 0.0f;
        if (entry.loaded) gpu::note_load(gpu::texture_bytes(kSide, kSide));
    }
    const bool loaded = entry.loaded;
    held.entries.emplace(cluster, entry);
    if (!loaded) return false;
    afterhours::ui::InlineObjectEntry object;
    object.width_em = emoji::kWidthEm;
    object.alt = cluster;
    object.texture = [cluster]() -> std::optional<afterhours::ui::InlineTexture> {
        const auto found = cache().entries.find(cluster);
        if (found == cache().entries.end() || !found->second.loaded)
            return std::nullopt;
        return afterhours::ui::InlineTexture{
            found->second.tex,
            {0.0f, 0.0f, found->second.tex.width, found->second.tex.height}};
    };
    afterhours::ui::register_inline_object(key_of(cluster), std::move(object));
    return true;
}

}  // namespace detail

// Whether a cluster's picture is resident, for the e2e probe. A
// script can read a label's words and never its pixels, and the words
// read the same whether the robot drew or a diamond did.
inline bool loaded(std::string_view cluster) {
    const auto found = detail::cache().entries.find(std::string(cluster));
    return found != detail::cache().entries.end() && found->second.loaded;
}

// Give a title label its emoji as inline pictures, where the platform
// has them. Returns whether anything changed; a title without emoji,
// or without any the platform will draw, keeps the plain label the
// caller already set, byte for byte and cost for cost.
//
// Colour and weight ride every text run rather than trusting the
// renderer to inherit them, because its two paths don't agree about
// whether a regular span means regular or whatever the component
// asked for. The picture's own run is white: the renderer tints an
// inline texture with its run's colour, and a title's ink over a
// colour emoji would be a filter nobody chose.
//
// The cluster itself is the picture's alt text, so a dump, a screen
// reader and an e2e script all still read the title somebody wrote.
inline bool apply(afterhours::ui::imm::ComponentConfig& config,
                  std::string_view text, afterhours::Color color,
                  afterhours::colors::FontWeight weight =
                      afterhours::colors::FontWeight::Regular) {
    const std::vector<emoji::Cluster> found = emoji::clusters(text);
    if (found.empty()) return false;
    std::vector<bool> usable;
    usable.reserve(found.size());
    bool any = false;
    for (const emoji::Cluster cluster : found) {
        usable.push_back(detail::ensure(
            std::string(text.substr(cluster.begin, cluster.end - cluster.begin))));
        any = any || usable.back();
    }
    if (!any) return false;

    std::vector<afterhours::ui::TextSpan> spans;
    const auto plain = [&](std::string_view part) {
        if (part.empty()) return;
        if (!spans.empty() && !spans.back().object)
            spans.back().text.append(part);
        else {
            afterhours::ui::TextSpan span{.text = std::string(part),
                                          .color = color};
            span.weight = weight;
            spans.push_back(std::move(span));
        }
    };
    std::size_t at = 0;
    for (std::size_t i = 0; i < found.size(); ++i) {
        const emoji::Cluster cluster = found[i];
        if (!usable[i]) continue;
        plain(text.substr(at, cluster.begin - at));
        const std::string held(
            text.substr(cluster.begin, cluster.end - cluster.begin));
        afterhours::ui::TextSpan span{
            .text = afterhours::ui::kInlineObjectText,
            .color = afterhours::Color{255, 255, 255, 255}};
        span.object = afterhours::ui::InlineObject{
            detail::key_of(held), emoji::kWidthEm, held};
        spans.push_back(std::move(span));
        at = cluster.end;
    }
    plain(text.substr(at));
    config.with_styled_label(std::move(spans));
    return true;
}

}  // namespace hanabi::title_emoji
