#pragma once

// Published release notes, and which of them an update owes the reader.
//
// scripts/release_notes.py drafts an entry from commits; a maintainer
// reviews it and adds the finished entry to resources/release-notes.json by
// hand. This side keeps the other half of that bargain: only an entry whose
// status says "published" is ever parsed into something the app can draw,
// so a draft copied into the manifest by mistake stays invisible rather
// than becoming a release announcement nobody approved.
//
// The update case is the one that matters. Hanabi notices an update because
// an install replaced the bundle on disk (util/update_ready.h), and the new
// bundle's Resources carry its notes, so the running copy can read what the
// restart brings before the reader agrees to it. Somebody two versions
// behind is owed both versions, offered first, which is what owed() says.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"

namespace hanabi::release_notes {

struct Highlight {
    std::string text;
    bool beta = false;  // a Labs switch; the sheet adds "(beta)"
    int pull_request = 0;
};

struct Release {
    std::string version;
    std::array<int, 3> key{};
    std::string date;
    std::vector<Highlight> highlights;
    int fixes = 0;
    std::vector<std::string> contributors;
    std::string compare_url;
};

struct Manifest {
    std::vector<Release> releases;  // published only, newest first
    bool loaded = false;
    std::string error;  // why nothing loaded, for the sheet to say plainly
};

// "0.3.0" and nothing looser: the manifest checker holds the file to this
// too, and a version the app can't order is a version it can't owe.
inline std::optional<std::array<int, 3>> version_key(std::string_view v) {
    std::array<int, 3> out{};
    std::size_t at = 0;
    for (int part = 0; part < 3; ++part) {
        if (at >= v.size() ||
            !std::isdigit(static_cast<unsigned char>(v[at])))
            return std::nullopt;
        long n = 0;
        while (at < v.size() &&
               std::isdigit(static_cast<unsigned char>(v[at]))) {
            n = n * 10 + (v[at++] - '0');
            if (n > 100000) return std::nullopt;
        }
        out[static_cast<std::size_t>(part)] = static_cast<int>(n);
        if (part < 2) {
            if (at >= v.size() || v[at] != '.') return std::nullopt;
            ++at;
        }
    }
    if (at != v.size()) return std::nullopt;
    return out;
}

inline Manifest parse(const std::string& text) {
    Manifest out;
    const nlohmann::json root =
        nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (!root.is_object() || root.value("format", 0) != 1 ||
        !root.contains("releases") || !root["releases"].is_array()) {
        out.error = "The release notes in this build aren't readable.";
        return out;
    }
    out.loaded = true;
    for (const auto& entry : root["releases"]) {
        if (!entry.is_object()) continue;
        // The whole publishing gate, on the reading side: a draft is not a
        // release however it reached the file.
        if (entry.value("status", std::string()) != "published") continue;
        Release r;
        r.version = entry.value("version", std::string());
        const auto key = version_key(r.version);
        if (!key) continue;
        r.key = *key;
        if (std::any_of(out.releases.begin(), out.releases.end(),
                        [&](const Release& seen) { return seen.key == r.key; }))
            continue;
        r.date = entry.value("date", std::string());
        if (entry.contains("highlights") && entry["highlights"].is_array()) {
            for (const auto& h : entry["highlights"]) {
                if (!h.is_object() || r.highlights.size() >= 7) continue;
                Highlight line;
                line.text = h.value("text", std::string());
                if (line.text.empty()) continue;
                line.beta = h.value("beta", false);
                line.pull_request = h.value("pull_request", 0);
                r.highlights.push_back(std::move(line));
            }
        }
        if (r.highlights.empty()) continue;
        r.fixes = std::max(0, entry.value("fixes", 0));
        if (entry.contains("contributors") &&
            entry["contributors"].is_array())
            for (const auto& name : entry["contributors"])
                if (name.is_string() && !name.get<std::string>().empty())
                    r.contributors.push_back(name.get<std::string>());
        if (entry.contains("source") && entry["source"].is_object()) {
            const std::string url =
                entry["source"].value("compare_url", std::string());
            // https only: this becomes a button that opens a browser.
            if (url.starts_with("https://")) r.compare_url = url;
        }
        out.releases.push_back(std::move(r));
    }
    std::sort(out.releases.begin(), out.releases.end(),
              [](const Release& a, const Release& b) { return a.key > b.key; });
    return out;
}

// What a restart brings somebody on `running`: the offered version and
// every published version they skipped, newest first. Empty when the build
// on disk has no published notes past the running one -- a rebuild of the
// same version, or notes nobody has reviewed yet. The sheet says that
// rather than inventing a changelog.
inline std::vector<const Release*> owed(const Manifest& manifest,
                                        std::string_view running) {
    std::vector<const Release*> out;
    const auto key = version_key(running);
    if (!key) return out;
    for (const Release& r : manifest.releases)
        if (r.key > *key) out.push_back(&r);
    return out;
}

inline std::string highlight_text(const Highlight& h) {
    return h.beta ? h.text + " (beta)" : h.text;
}

// "4 fixes; thanks to Gabe Ochoa." Empty when neither fact exists.
inline std::string credit_line(const Release& r) {
    std::string out;
    if (r.fixes > 0)
        out += std::to_string(r.fixes) + (r.fixes == 1 ? " fix" : " fixes");
    if (!r.contributors.empty()) {
        if (!out.empty()) out += "; ";
        out += "thanks to ";
        for (std::size_t i = 0; i < r.contributors.size(); ++i) {
            if (i) out += ", ";
            out += r.contributors[i];
        }
    }
    if (!out.empty()) out += ".";
    return out;
}

// Where the notes sit for an executable: the explicit override scripted
// runs and staged-install proofs use, then the same two places resources
// resolve from anywhere else (beside a bare binary, or a bundle's
// Resources -- which, mid-update, are the NEW build's).
inline std::vector<std::string> candidate_paths(const std::string& exe) {
    if (const char* named = std::getenv("HANABI_RELEASE_NOTES_FILE");
        named != nullptr && *named != '\0')
        return {named};
    std::vector<std::string> out;
    const auto slash = exe.rfind('/');
    if (slash != std::string::npos) {
        const std::string dir = exe.substr(0, slash);
        out.push_back(dir + "/resources/release-notes.json");
        out.push_back(dir + "/../Resources/release-notes.json");
    }
    out.push_back("resources/release-notes.json");
    return out;
}

inline Manifest load(const std::string& exe) {
    for (const std::string& path : candidate_paths(exe)) {
        std::ifstream in(path);
        if (!in) continue;
        std::ostringstream body;
        body << in.rdbuf();
        return parse(body.str());
    }
    Manifest out;
    out.error = "This build carries no release notes.";
    return out;
}

}  // namespace hanabi::release_notes
