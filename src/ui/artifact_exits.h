#pragma once

// The names an artifact leaves under.
//
// A file name comes from a server, so it isn't a path this app gets to
// trust: "../../.ssh/config" is one component called "config" or it is a
// write somewhere nobody asked for. Downloads never overwrite either -- a
// second report.md becomes "report 2.md", the way the Finder names it --
// because the file already there might be the one the reader edited.

#include <filesystem>
#include <string>
#include <string_view>

namespace hanabi::artifact_exits {

inline std::string one_component(std::string_view name) {
    const std::size_t slash = name.find_last_of("/\\");
    if (slash != std::string_view::npos) name = name.substr(slash + 1);
    std::string out;
    for (char c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F || c == ':' || c == '/') continue;
        out.push_back(c);
    }
    while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.empty()) return "artifact";
    if (out.size() > 180) {
        const std::size_t dot = out.find_last_of('.');
        const std::string ext = dot != std::string::npos && out.size() - dot <= 12
                                    ? out.substr(dot)
                                    : std::string();
        out = out.substr(0, 180 - ext.size());
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80)
            out.pop_back();
        if (!out.empty() && static_cast<unsigned char>(out.back()) >= 0xC0) out.pop_back();
        out += ext;
    }
    return out;
}

// A name with the right extension on it. Save Image As for a picture the
// server called "chart" should still offer chart.png, because the reader
// picking a folder isn't also being asked to remember the format.
inline std::string named_for(std::string_view name, std::string_view media_type) {
    std::string out = one_component(name);
    const std::size_t dot = out.find_last_of('.');
    if (dot != std::string::npos && dot + 1 < out.size() && out.size() - dot <= 12) return out;
    const char* ext = media_type == "image/png"     ? ".png"
                      : media_type == "image/jpeg"  ? ".jpg"
                      : media_type == "image/gif"   ? ".gif"
                      : media_type == "image/webp"  ? ".webp"
                      : media_type == "image/bmp"   ? ".bmp"
                      : media_type == "application/pdf" ? ".pdf"
                      : media_type == "video/mp4"   ? ".mp4"
                      : media_type == "video/webm"  ? ".webm"
                      : media_type == "video/quicktime" ? ".mov"
                      : media_type == "audio/wav"   ? ".wav"
                      : media_type == "audio/mpeg"  ? ".mp3"
                      : media_type == "text/plain"  ? ".txt"
                                                    : "";
    return out + ext;
}

inline std::string unique_in(const std::string& dir, const std::string& name) {
    const std::filesystem::path folder(dir);
    if (!std::filesystem::exists(folder / name)) return (folder / name).string();
    const std::size_t dot = name.find_last_of('.');
    const bool has_ext = dot != std::string::npos && dot > 0 && dot + 1 < name.size();
    const std::string stem = has_ext ? name.substr(0, dot) : name;
    const std::string ext = has_ext ? name.substr(dot) : std::string();
    for (int n = 2; n < 10000; ++n) {
        const std::string candidate = stem + " " + std::to_string(n) + ext;
        if (!std::filesystem::exists(folder / candidate)) return (folder / candidate).string();
    }
    return (folder / (stem + " copy" + ext)).string();
}

}
