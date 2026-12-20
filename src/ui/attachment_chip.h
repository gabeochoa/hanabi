#pragma once

// What a bubble's attachment is, how wide its chip stands, and where a
// click on it goes.
//
// The chip used to price the name at an unscaled 11 and draw it at the
// face's scaled 11, with a 20pt inset subtracted from both sides, so
// "notes.pdf" didn't fit its own chip and photographed as "notes....".
// The width is one sum here, over the parts that actually draw, and the
// test holds it with a ruler it controls.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <initializer_list>
#include <string>
#include <string_view>

namespace hanabi::attachment_chip {

enum class Kind { Image, Pdf, Text, Audio, Video, Archive, File };

inline const char* name_of(Kind k) {
    switch (k) {
        case Kind::Image: return "image";
        case Kind::Pdf: return "pdf";
        case Kind::Text: return "text";
        case Kind::Audio: return "audio";
        case Kind::Video: return "video";
        case Kind::Archive: return "archive";
        case Kind::File: return "file";
    }
    return "file";
}

namespace detail {
inline std::string lowered(std::string_view raw) {
    std::string v;
    v.reserve(raw.size());
    for (char ch : raw)
        v += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return v;
}
inline std::string extension(std::string_view name) {
    const std::size_t dot = name.rfind('.');
    if (dot == std::string_view::npos || dot + 1 >= name.size()) return {};
    return lowered(name.substr(dot + 1));
}
inline bool one_of(const std::string& v, std::initializer_list<const char*> all) {
    for (const char* a : all)
        if (v == a) return true;
    return false;
}
}  // namespace detail

// The media type decides where the wire sent one; the extension answers
// for a local file that arrived without one. Neither is guessed from the
// other when both speak.
inline Kind kind_of(std::string_view name, std::string_view media_type) {
    const std::string mt = detail::lowered(media_type);
    if (mt.rfind("image/", 0) == 0) return Kind::Image;
    if (mt.rfind("audio/", 0) == 0) return Kind::Audio;
    if (mt.rfind("video/", 0) == 0) return Kind::Video;
    if (mt.find("pdf") != std::string::npos) return Kind::Pdf;
    if (mt.find("zip") != std::string::npos ||
        mt.find("tar") != std::string::npos ||
        mt.find("gzip") != std::string::npos)
        return Kind::Archive;
    if (mt.rfind("text/", 0) == 0 || mt.find("json") != std::string::npos ||
        mt.find("markdown") != std::string::npos)
        return Kind::Text;
    const std::string ext = detail::extension(name);
    if (detail::one_of(ext, {"png", "jpg", "jpeg", "gif", "webp", "heic",
                             "tiff", "bmp", "svg"}))
        return Kind::Image;
    if (ext == "pdf") return Kind::Pdf;
    if (detail::one_of(ext, {"mp3", "m4a", "wav", "aiff", "ogg", "flac"}))
        return Kind::Audio;
    if (detail::one_of(ext, {"mp4", "mov", "webm", "m4v", "mkv"}))
        return Kind::Video;
    if (detail::one_of(ext, {"zip", "tar", "gz", "tgz", "bz2", "xz", "7z",
                             "dmg"}))
        return Kind::Archive;
    if (detail::one_of(ext, {"txt", "md", "json", "csv", "log", "cpp", "h",
                             "py", "ts", "tsx", "js", "swift", "zig", "rs",
                             "sh", "toml", "yaml", "yml", "xml", "html"}))
        return Kind::Text;
    return Kind::File;
}

// The chip's parts, for the files that aren't pictures this Mac has.
// A picture isn't a chip at all in the reference: it stands in the
// bubble at up to 260pt wide with 8pt corners and no filename, because
// a 64pt thumbnail beside "north-field.png" isn't a picture of
// anything a reader can make out.
inline constexpr float kChipH = 21.0f;
inline constexpr float kThumbChipH = 48.0f;  // legacy chip pricing only
inline constexpr float kThumbW = 64.0f;
inline constexpr float kThumbH = 40.0f;
inline constexpr float kPictureMaxW = 260.0f;
inline constexpr float kPictureMaxH = 320.0f;
inline constexpr float kPictureRadius = 8.0f;

struct PictureSize { float w = 0.0f; float h = 0.0f; };
// The picture's drawn size: never wider than 260, the room the bubble
// has, or the file itself, and never taller than a markdown image is
// allowed to stand. A portrait screenshot scales down whole rather
// than cropping, so nothing the sender attached goes missing.
inline PictureSize picture_size(float natural_w, float natural_h,
                                float available) {
    if (natural_w <= 0.0f || natural_h <= 0.0f || available <= 0.0f)
        return {};
    float w = std::min({kPictureMaxW, available, natural_w});
    float h = natural_h * (w / natural_w);
    if (h > kPictureMaxH) {
        h = kPictureMaxH;
        w = natural_w * (h / natural_h);
    }
    return {w, h};
}
// How far a horizontal slice of a rounded picture stands in from its
// edges. The texture has no rounded clip, so the draw lays the picture
// down in slices and this is the chord each slice keeps.
inline float picture_slice_inset(float y, float h, float radius) {
    if (radius <= 0.0f || h <= 0.0f) return 0.0f;
    const float r = std::min(radius, h * 0.5f);
    const float d = y < r ? r - y : (y > h - r ? y - (h - r) : 0.0f);
    if (d <= 0.0f) return 0.0f;
    return r - std::sqrt(std::max(0.0f, r * r - d * d));
}
inline constexpr float kIconW = 14.0f;
inline constexpr float kGap = 6.0f;
inline constexpr float kPadL = 7.0f;
inline constexpr float kPadR = 10.0f;
inline constexpr float kStackGap = 4.0f;

inline float lead_w(bool thumbnail) {
    return kPadL + (thumbnail ? kThumbW : kIconW) + kGap;
}
inline float chip_h(bool thumbnail) { return thumbnail ? kThumbChipH : kChipH; }

// `name_w` is the name measured at the size it draws at, which is the
// whole fix. The chip never asks for more than the bubble can give it,
// and the label ellipsizes inside what's left rather than the chip
// overflowing the bubble it's in.
inline float chip_w(float name_w, float available, bool thumbnail) {
    const float want = lead_w(thumbnail) + std::ceil(std::max(0.0f, name_w)) + kPadR;
    return std::min(std::max(0.0f, available), want);
}
inline float label_w(float chip, bool thumbnail) {
    return std::max(0.0f, chip - lead_w(thumbnail) - kPadR);
}

// A local path as a URL the workspace can open. Spaces and the rest of
// what a filename can hold get percent-encoded, because NSURL quietly
// refuses a string with a space in it and the click did nothing.
inline std::string file_url(std::string_view path) {
    if (path.empty()) return {};
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "file://";
    if (path.front() != '/') out += '/';
    for (const unsigned char c : path) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || c == '/' || c == '-' ||
                           c == '_' || c == '.' || c == '~';
        if (plain) {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

// The first-party route a durable attachment is fetched from. The id is
// built into the route here and checked character by character, because a
// file_id off the wire shouldn't be able to aim the credential at some
// other path on the origin.
inline std::string view_path(std::string_view file_id) {
    if (file_id.empty() || file_id.size() > 128) return {};
    for (const unsigned char c : file_id) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                           c == '.' || c == '~';
        if (!plain) return {};
    }
    return "/api/attachments/view?file_id=" + std::string(file_id);
}

}  // namespace hanabi::attachment_chip
