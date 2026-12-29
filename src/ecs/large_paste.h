#pragma once

// A paste big enough to bury the composer becomes a named text file
// instead of tens of thousands of characters in the field. The floor
// is 32 KiB, measured in bytes on the clipboard's text, and
// Cmd+Shift+V is the way past it for a reader who really wants the
// words inline. Everything that decides what the file is called and
// what it may carry lives here, pure, so a unit test can hold it
// without a clipboard.
//
// The secret guard runs before the name is taken and before any bytes
// reach a file. A large paste is exactly where a key hides best --
// one line of a build log nobody scrolls to -- so turning the paste
// into an attachment must not become a way around the guard that
// reads the draft. The labels come back for the same chip the draft
// guard raises, and the send holds until the reader removes it.
// Ordinary files the reader picks or drops still aren't scanned;
// this file's contents are words the composer itself made, which is
// a different promise.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "redact_secrets.h"

namespace hanabi::large_paste {

inline constexpr std::size_t kThresholdBytes = 32 * 1024;

struct Prepared {
    std::string name;                 // "deploy log · 40 KiB.txt"
    std::string text;                 // cleaned, ready to write
    std::vector<std::string> labels;  // secrets kept out, by label only
};

// The size a chip can say in passing. Whole KiB, rounded, because
// the reader is deciding whether this is the log they meant, not
// auditing it; the file itself carries the exact count.
inline std::string size_label(std::size_t bytes) {
    if (bytes < 1024 * 1024)
        return std::to_string((bytes + 512) / 1024) + " KiB";
    const std::size_t tenths = (bytes * 10 + 512 * 1024) / (1024 * 1024);
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) +
           " MiB";
}

// What the paste is called: its first line that says anything,
// flattened and cut on a word where it can be. Path separators and
// control characters can't ride into a filename, and a line of pure
// punctuation isn't a name, so it falls back to saying what this is.
inline std::string title_of(std::string_view text) {
    std::string_view rest = text;
    while (!rest.empty()) {
        const std::size_t end = rest.find('\n');
        std::string_view line =
            end == std::string_view::npos ? rest : rest.substr(0, end);
        rest = end == std::string_view::npos ? std::string_view{}
                                             : rest.substr(end + 1);
        std::string flat;
        bool space = true;  // leading runs collapse to nothing
        for (const char c : line) {
            const auto u = static_cast<unsigned char>(c);
            if (u < 0x20 || u == 0x7f || c == '/' || c == '\\' || c == ':') {
                if (!space) flat.push_back(' ');
                space = true;
                continue;
            }
            if (c == ' ' || c == '\t') {
                if (!space) flat.push_back(' ');
                space = true;
                continue;
            }
            flat.push_back(c);
            space = false;
        }
        while (!flat.empty() && flat.back() == ' ') flat.pop_back();
        bool letter = false;
        for (const char c : flat)
            letter = letter || (c >= 'a' && c <= 'z') ||
                     (c >= 'A' && c <= 'Z') ||
                     static_cast<unsigned char>(c) >= 0x80;
        if (!letter) continue;
        constexpr std::size_t kTitleBytes = 36;
        if (flat.size() > kTitleBytes) {
            std::size_t cut = kTitleBytes;
            while (cut > 0 &&
                   (static_cast<unsigned char>(flat[cut]) & 0xC0) == 0x80)
                --cut;  // never inside a UTF-8 sequence
            const std::size_t word = flat.rfind(' ', cut);
            if (word != std::string::npos && word >= 16) cut = word;
            flat.resize(cut);
            while (!flat.empty() &&
                   (flat.back() == ' ' || flat.back() == '.' ||
                    flat.back() == '-'))
                flat.pop_back();
        }
        if (!flat.empty()) return flat;
    }
    return "Pasted text";
}

// Nothing when the paste belongs in the field. The name prices the
// cleaned text, because that's the file the reader is sending.
inline std::optional<Prepared> prepare(const std::string& text) {
    if (text.size() < kThresholdBytes) return std::nullopt;
    auto held = redact::quarantine_secrets(text);
    Prepared out;
    out.name = title_of(held.text) + " \xc2\xb7 " + size_label(held.text.size()) +
               ".txt";
    out.text = std::move(held.text);
    out.labels = std::move(held.labels);
    return out;
}

}  // namespace hanabi::large_paste
