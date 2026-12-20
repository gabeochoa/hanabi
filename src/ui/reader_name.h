#pragma once

// Who the reader is, for the disc beside their own messages.
//
// The transcript only names an author when somebody else wrote the row,
// so an ordinary thread gave the avatar no name at all and it fell back
// to a generic blue person on every message the reader had sent. The
// backend's display name wins where it sends one; otherwise this Mac
// already knows its owner's full name, which is the same fact the
// reference's photo-or-initials disc stands on. Nothing is invented:
// with no name from either place the person glyph stays.

#include <pwd.h>
#include <unistd.h>

#include <string>
#include <string_view>

namespace hanabi::reader {

inline std::string clean_gecos(std::string_view gecos) {
    const std::string_view name = gecos.substr(0, gecos.find(','));
    const std::size_t first = name.find_first_not_of(" \t");
    if (first == std::string_view::npos) return {};
    const std::size_t last = name.find_last_not_of(" \t");
    return std::string(name.substr(first, last - first + 1));
}

// The name a user row's disc should carry: the author the wire named,
// else the reader the backend named, else the owner of this Mac.
inline std::string choose(std::string_view author, std::string_view display,
                          std::string_view local) {
    if (!author.empty()) return std::string(author);
    if (!display.empty()) return std::string(display);
    return std::string(local);
}

inline const std::string& local_name() {
    static const std::string name = [] {
        if (const passwd* pw = getpwuid(getuid()); pw != nullptr) {
            if (pw->pw_gecos != nullptr)
                if (std::string full = clean_gecos(pw->pw_gecos); !full.empty())
                    return full;
            if (pw->pw_name != nullptr) return std::string(pw->pw_name);
        }
        return std::string();
    }();
    return name;
}

}  // namespace hanabi::reader
