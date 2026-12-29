#pragma once

// How a picture, a file or a link in the transcript leaves Hanabi.
//
// The transcript could draw all three and let go of none of them: a picture
// opened in the viewer, a file chip opened somewhere else, and a link got
// Open and Copy. This is the one model behind the richer menus and the
// drag out, so the rows a reader sees always match the bytes the app
// actually holds. A cached picture doesn't offer Reveal in Finder, because
// the cache isn't where the reader keeps anything; a truncated artifact
// preview doesn't offer Copy File or a drag, because a prefix under the
// file's real name is the one outcome nobody asked for. Download still
// works for both, because it goes back to the source for the whole file.

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "../api/types.h"
#include "artifact_exits.h"

namespace hanabi::media_exit {

// What a plain open means for this target. The menu doesn't guess: a
// markdown picture belongs in the app's viewer, an artifact in its
// companion, a local file with the system, and everything else in the
// browser.
enum class Open { None, Viewer, Artifact, Path, Url };

struct Target {
    bool image = false;
    std::string name;        // the name the reader knows it by
    std::string media_type;
    std::string bytes_path;  // complete bytes on this Mac, or empty
    std::string reveal_path; // the reader's own file, never a cache entry
    std::string url;         // where it lives on the web, if it does
    // A first-party attachment route, fetched with the backend's own
    // credential. Kept apart from `url` so an unauthenticated download
    // can never be aimed at it by accident.
    std::string web_path;
    std::string session;          // for an artifact download
    api::ArtifactRef artifact;    // the whole-file source, when there is one
    Open open = Open::None;
    // False where the address names a page about the file rather than
    // the file itself, as a code browser's does.
    bool can_download = true;

    [[nodiscard]] bool present() const {
        return !bytes_path.empty() || !url.empty() || !web_path.empty() ||
               !artifact.empty();
    }
    [[nodiscard]] bool downloadable() const { return present() && can_download; }
};

inline bool is_http(std::string_view url) {
    return url.starts_with("http://") || url.starts_with("https://");
}

namespace detail {
inline int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
inline std::string percent_decoded(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hex(s[i + 1]) >= 0 &&
            hex(s[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hex(s[i + 1]) * 16 + hex(s[i + 2])));
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}
}  // namespace detail

// The name a linked file lands under: the last path component, decoded
// and then held to one component, so a URL can't smuggle a path into
// Downloads. A bare host or a trailing directory is just "download".
inline std::string url_file_name(std::string_view url) {
    if (const std::size_t at = url.find_first_of("?#");
        at != std::string_view::npos)
        url = url.substr(0, at);
    const std::size_t scheme = url.find("://");
    if (scheme != std::string_view::npos) {
        const std::size_t slash = url.find('/', scheme + 3);
        if (slash == std::string_view::npos) return "download";
        url = url.substr(slash);
    }
    while (!url.empty() && url.back() == '/') url.remove_suffix(1);
    const std::size_t slash = url.find_last_of('/');
    if (slash != std::string_view::npos) url = url.substr(slash + 1);
    const std::string name =
        artifact_exits::one_component(detail::percent_decoded(url));
    return name == "artifact" && url.empty() ? "download" : name;
}

inline std::string file_name(const Target& t) {
    if (!t.name.empty())
        return artifact_exits::named_for(t.name, t.media_type);
    if (!t.url.empty()) return url_file_name(t.url);
    if (!t.bytes_path.empty())
        return artifact_exits::one_component(
            std::filesystem::path(t.bytes_path).filename().string());
    return artifact_exits::named_for(t.image ? "picture" : "file", t.media_type);
}

struct Row {
    std::string action;
    std::string label;
    std::string debug_name;
};

// The rows for one picture or file, in the order a reader meets them in
// other Mac apps: open it, copy it, keep it, then the addresses.
inline std::vector<Row> rows(const Target& t) {
    std::vector<Row> out;
    if (!t.present()) return out;
    const std::string noun = t.image ? "Image" : "File";
    if (t.open != Open::None)
        out.push_back({"media_open", "Open " + noun, "message_menu_media_open"});
    if (t.image && !t.bytes_path.empty())
        out.push_back({"media_copy_image", "Copy Image",
                       "message_menu_media_copy_image"});
    if (!t.bytes_path.empty())
        out.push_back({"media_copy_file", "Copy File",
                       "message_menu_media_copy_file"});
    if (t.downloadable()) {
        out.push_back({"media_download", "Download " + noun,
                       "message_menu_media_download"});
        out.push_back({"media_save", "Save " + noun + " As\xe2\x80\xa6",
                       "message_menu_media_save"});
    }
    if (!t.reveal_path.empty()) {
        out.push_back({"media_copy_path", "Copy Path",
                       "message_menu_media_copy_path"});
        out.push_back({"media_reveal", "Reveal in Finder",
                       "message_menu_media_reveal"});
    }
    if (!t.url.empty())
        out.push_back({"media_copy_url",
                       t.image ? "Copy Image URL" : "Copy File URL",
                       "message_menu_media_copy_url"});
    return out;
}

// The rows for a link. Only a real web address can be downloaded: a
// tracker id or a thread reference names a page this client reads through
// its backend, and saving whatever an unauthenticated GET returns under
// that id would be a lie with a filename.
inline std::vector<Row> link_rows(std::string_view id, std::string_view url) {
    std::vector<Row> out;
    if (url.empty()) return out;
    out.push_back({"open_link", "Open Link", "message_menu_open_link"});
    out.push_back({"copy_link", "Copy Link", "message_menu_copy_link"});
    if (is_http(id) && is_http(url)) {
        out.push_back({"download_link", "Download Linked File",
                       "message_menu_download_link"});
        out.push_back({"save_link", "Save Linked File As\xe2\x80\xa6",
                       "message_menu_save_link"});
    }
    return out;
}

// The file a drag or Copy File hands over, under the reader's name for it.
// Cached bytes are usually called something like picture.png, and a drag
// that landed in Finder under the cache's name would lose the one thing
// the reader recognised. A hard link keeps it cheap where the filesystem
// allows one; a copy covers the rest. The original is never renamed.
inline std::string staged_path(const Target& t) {
    if (t.bytes_path.empty()) return {};
    const std::filesystem::path source(t.bytes_path);
    const std::string name = file_name(t);
    if (source.filename().string() == name) return t.bytes_path;
    std::error_code ec;
    const auto size = std::filesystem::file_size(source, ec);
    if (ec) return t.bytes_path;
    const std::size_t key = std::hash<std::string>{}(
        t.bytes_path + "\n" + std::to_string(size));
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path(ec) /
        ("hanabi-media-" + std::to_string(key));
    if (ec) return t.bytes_path;
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path dest = dir / name;
    if (std::filesystem::file_size(dest, ec) == size && !ec)
        return dest.string();
    ec.clear();
    std::filesystem::remove(dest, ec);
    ec.clear();
    std::filesystem::create_hard_link(source, dest, ec);
    if (ec) {
        ec.clear();
        std::filesystem::copy_file(
            source, dest, std::filesystem::copy_options::overwrite_existing, ec);
    }
    return ec ? t.bytes_path : dest.string();
}

}  // namespace hanabi::media_exit
