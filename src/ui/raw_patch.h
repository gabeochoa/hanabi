#pragma once

// The patch itself, for when the drawn diff can't carry it.
//
// The native views earn their keep by being clever: they pair the old
// side with the new one, fold whitespace, wrap both sides to a shared
// height, and build a widget per row. All of that has a size where it
// stops being a kindness. A generated file with twelve thousand lines
// would build twelve thousand rows in the transcript, and the panels
// that cap their rows would still re-diff the whole file every frame to
// draw two dozen of them, then tell the reader the rest exists somewhere
// else. A patch the parser can't read has the same problem from the
// other side: the text is right there, and the view has nothing to say.
//
// So this keeps the patch as one string and an index of where its lines
// start. Preparing it is one linear scan -- no line diff, no pairing,
// no per-line allocation -- and drawing it touches only the window the
// reader is on. Every line stays reachable by paging, Copy gets the
// whole text exactly as prepared, and a line too long for any window is
// clipped for display alone, with the count of what was clipped said
// out loud rather than implied by an ellipsis.
//
// Patch text built here from two sides says only what the sides say:
// every old line removed, then every new line added, under the section
// header the caller knows. It doesn't reconstruct context or claim a
// pairing nobody computed.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::raw_patch {

// Where the drawn diff hands over. Lines are the budget the transcript
// feels (a widget each), bytes catch a file of few enormous lines, and
// the longest line catches the one minified row that would make text
// measurement do the hanging instead.
inline constexpr std::size_t kNativeLines = 1000;
inline constexpr std::size_t kNativeBytes = 256 * 1024;
inline constexpr std::size_t kNativeLineBytes = 4096;
// How much of one line a window draws. Wider than any pane shows, so
// ordinary long lines keep the renderer's own ellipsis; this bound only
// bites on lines that shouldn't reach a text measurer whole.
inline constexpr std::size_t kDisplayLineBytes = 512;

struct Shape {
    std::size_t lines = 0;
    std::size_t bytes = 0;
    std::size_t longest = 0;
    bool too_big() const {
        return lines > kNativeLines || bytes > kNativeBytes ||
               longest > kNativeLineBytes;
    }
};

// One scan, no allocation. A trailing newline ends the last line rather
// than starting an empty one, the way split_lines reads text elsewhere.
inline Shape shape_of(std::string_view text) {
    Shape s;
    s.bytes = text.size();
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t nl = text.find('\n', at);
        const std::size_t end = nl == std::string_view::npos ? text.size() : nl;
        ++s.lines;
        s.longest = std::max(s.longest, end - at);
        if (nl == std::string_view::npos) break;
        at = nl + 1;
    }
    return s;
}

// The shape of several texts together, for a file whose edits or hunks
// arrive in pieces. Lines and bytes add; the longest line is whichever
// piece holds it.
inline void add_shape(Shape& into, std::string_view text) {
    const Shape s = shape_of(text);
    into.lines += s.lines;
    into.bytes += s.bytes;
    into.longest = std::max(into.longest, s.longest);
}

struct Patch {
    std::string text;
    std::vector<std::size_t> starts;  // one offset per line, into text

    std::size_t lines() const { return starts.size(); }
    std::string_view line(std::size_t i) const {
        if (i >= starts.size()) return {};
        const std::size_t at = starts[i];
        std::size_t end = i + 1 < starts.size() ? starts[i + 1] : text.size();
        if (end > at && text[end - 1] == '\n') --end;
        if (end > at && text[end - 1] == '\r') --end;
        return std::string_view(text).substr(at, end - at);
    }
};

inline Patch prepare(std::string text) {
    Patch p;
    p.text = std::move(text);
    std::size_t at = 0;
    while (at < p.text.size()) {
        p.starts.push_back(at);
        const std::size_t nl = p.text.find('\n', at);
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    return p;
}

// One section of a built patch: the header the caller knows (a hunk
// range, which edit this was) and the two sides under it.
struct Section {
    std::string header;
    std::string_view old_text;
    std::string_view new_text;
};

namespace detail {

inline void append_side(std::string& out, char sign, std::string_view text) {
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t nl = text.find('\n', at);
        const std::size_t end = nl == std::string_view::npos ? text.size() : nl;
        out.push_back(sign);
        out.append(text.substr(at, end - at));
        out.push_back('\n');
        if (nl == std::string_view::npos) {
            out += "\\ No newline at end of file\n";
            break;
        }
        at = nl + 1;
    }
}

}  // namespace detail

// A file's patch from its sections, in order. An empty old side across
// every section is a new file and says so in the header.
inline std::string build(std::string_view path,
                         const std::vector<Section>& sections) {
    bool anyOld = false;
    std::size_t bytes = path.size() * 2 + 16;
    for (const Section& s : sections) {
        anyOld = anyOld || !s.old_text.empty();
        // A sign and a newline per line, near enough: the reserve only
        // has to keep a huge patch from reallocating its way here.
        bytes += s.header.size() + s.old_text.size() + s.new_text.size() +
                 (s.old_text.size() + s.new_text.size()) / 16 + 64;
    }
    std::string out;
    out.reserve(bytes);
    out += anyOld ? "--- a/" : "--- ";
    out += anyOld ? path : std::string_view("/dev/null");
    out += "\n+++ b/";
    out += path;
    out.push_back('\n');
    for (const Section& s : sections) {
        if (!s.header.empty()) {
            out += s.header;
            out.push_back('\n');
        }
        detail::append_side(out, '-', s.old_text);
        detail::append_side(out, '+', s.new_text);
    }
    return out;
}

// The window on the patch: lines [first, past), with the offset clamped
// so a stale offset (the file changed under it) lands on the last full
// page instead of past the end.
struct Window {
    std::size_t first = 0;
    std::size_t past = 0;   // one past the last line drawn
    std::size_t total = 0;
    std::size_t page = 1;
    std::size_t count() const { return past - first; }
    bool at_start() const { return first == 0; }
    bool at_end() const { return past >= total; }
    std::size_t earlier() const { return first >= page ? first - page : 0; }
    std::size_t later() const { return at_end() ? first : first + page; }
    std::size_t last() const {
        return total <= page ? 0 : (total - 1) / page * page;
    }
};

inline Window window(std::size_t total, std::size_t offset, std::size_t page) {
    Window w;
    w.total = total;
    w.page = std::max<std::size_t>(page, 1);
    if (total == 0) return w;
    // Pages stay aligned, so Earlier and Later revisit the same lines
    // however the reader arrived.
    offset = offset / w.page * w.page;
    if (offset >= total) offset = (total - 1) / w.page * w.page;
    w.first = offset;
    w.past = std::min(total, offset + w.page);
    return w;
}

inline std::string grouped(std::size_t n) {
    const std::string digits = std::to_string(n);
    std::string out;
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out.push_back(',');
        out.push_back(digits[i]);
    }
    return out;
}

// "Lines 1-40 of 12,003", or the one line's own sentence. The dash is an
// en dash, the way ranges read elsewhere in the app.
inline std::string window_label(const Window& w) {
    if (w.total == 0) return "No lines";
    if (w.total == 1) return "Line 1 of 1";
    return "Lines " + grouped(w.first + 1) + "\xe2\x80\x93" + grouped(w.past) +
           " of " + grouped(w.total);
}

inline std::string line_count_label(std::size_t n) {
    return grouped(n) + (n == 1 ? " line" : " lines");
}

// One line as a window draws it: tabs as the two spaces the code views
// use, control bytes as the replacement glyph (a generated file can
// carry them, and a text measurer shouldn't have to), and a line past
// the display bound clipped on a UTF-8 boundary with its remainder
// counted. Copy never reads this; it reads Patch::text whole.
inline std::string display_line(std::string_view line) {
    std::string out;
    std::size_t take = line.size();
    if (take > kDisplayLineBytes) {
        take = kDisplayLineBytes;
        while (take > 0 &&
               (static_cast<unsigned char>(line[take]) & 0xC0) == 0x80)
            --take;
    }
    out.reserve(take + 40);
    for (std::size_t i = 0; i < take; ++i) {
        const unsigned char c = static_cast<unsigned char>(line[i]);
        if (c == '\t') out += "  ";
        else if (c < 0x20 || c == 0x7F) out += "\xef\xbf\xbd";
        else out.push_back(line[i]);
    }
    if (take < line.size())
        out += " \xe2\x80\xa6 (" + grouped(line.size() - take) +
               " more bytes on this line)";
    return out;
}

// A patch's identity for a cache or a paging offset: its size and an
// FNV-1a hash, so a megabyte of generated lines doesn't become a map key
// copied on every frame that draws its window.
inline std::string fingerprint(std::string_view text) {
    std::uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : text) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return std::to_string(text.size()) + "/" + std::to_string(h);
}

}  // namespace hanabi::raw_patch
