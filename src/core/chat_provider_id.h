#pragma once

// The identity of a chat that lives with a configured chat provider.
//
// Provider chats join the normal session catalog, so their ids have to be
// three things at once: unmistakably not a backend session id, safe in a
// filename and a layout document, and readable back into the provider and
// the chat without guessing where one ends. The provider id may itself
// hold dots, dashes and underscores, so a separator alone can't say where
// it ends. The length does: `cp<len>_<provider>_<chat>`, as in
// `cp4_muse_c1`.
//
// This header stays dependency-light on purpose. The sidebar carve
// includes it, and the carve compiles alone in its unit test.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace api::chat_provider {

struct Id {
    std::string provider;
    std::string chat;
    bool operator==(const Id&) const = default;
};

// The same alphabet the settings parser allows a provider id, checked
// again here because a layout document or a store file can name an id
// the parser never saw.
inline bool valid_part(std::string_view s, std::size_t most) {
    if (s.empty() || s.size() > most || s == "." || s == "..") return false;
    for (const unsigned char c : s) {
        const bool word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9');
        if (!word && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

inline std::string make_id(std::string_view provider, std::string_view chat) {
    return "cp" + std::to_string(provider.size()) + "_" +
           std::string(provider) + "_" + std::string(chat);
}

inline std::optional<Id> parse(std::string_view id) {
    if (id.size() < 6 || id.substr(0, 2) != "cp") return std::nullopt;
    std::size_t at = 2;
    std::size_t length = 0;
    while (at < id.size() && id[at] >= '0' && id[at] <= '9') {
        length = length * 10 + static_cast<std::size_t>(id[at] - '0');
        ++at;
        if (length > 64) return std::nullopt;
    }
    // No digits, a zero, or a leading zero are spellings make_id never
    // writes, and accepting them would give one chat several ids.
    if (at == 2 || length == 0 || id[2] == '0') return std::nullopt;
    if (at >= id.size() || id[at] != '_') return std::nullopt;
    ++at;
    if (at + length >= id.size() || id[at + length] != '_')
        return std::nullopt;
    const std::string_view provider = id.substr(at, length);
    const std::string_view chat = id.substr(at + length + 1);
    if (!valid_part(provider, 64) || !valid_part(chat, 128))
        return std::nullopt;
    return Id{std::string(provider), std::string(chat)};
}

inline bool is_id(std::string_view id) { return parse(id).has_value(); }

// The sidebar section a provider's chats stand in. The key is what the
// fold state remembers, so it doesn't carry the display name.
inline std::string section_key(std::string_view provider) {
    return "chat:" + std::string(provider);
}

inline std::optional<std::string> provider_of_section(std::string_view key) {
    if (key.substr(0, 5) != "chat:") return std::nullopt;
    const std::string_view provider = key.substr(5);
    if (!valid_part(provider, 64)) return std::nullopt;
    return std::string(provider);
}

}  // namespace api::chat_provider
