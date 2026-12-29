#pragma once

// What an artifact's bytes actually are, and the bounded model a renderer
// draws from them.
//
// The bytes decide, not the header. Production coerces active types to
// application/octet-stream, serves Markdown as text/plain, and has no video
// or archive variant at all, so a client that trusts the declared type shows
// "unsupported type" for the commonest thing an agent writes: a Markdown
// report. The reference reads its kinds off the bytes for the same reason;
// the file name breaks the ties bytes cannot (a .py and a .txt are both
// text, a .csv is text with commas in it), and the declared type is the
// last word, not the first.
//
// Everything here is bounded before a renderer sees it. Text and Markdown
// split into pages cut at line boundaries with code fences kept whole, a
// JSON tree stops at a row cap, a notebook stops at a cell cap, and binary
// keeps a kilobyte of hex rather than the file. A capped model says so in
// `note`, because a preview that silently ends reads as a file that ends.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"
#include "file_preview.h"

namespace hanabi::artifact_document {

enum class Kind {
    Image,
    Audio,
    Markdown,
    Text,
    Code,
    Json,
    Notebook,
    Decision,
    Csv,
    Archive,
    Diagram,
    Font,
    Web,    // HTML, XHTML and SVG, drawn in the sandboxed page view
    Pdf,
    Video,
    Binary,
};

// The reference's page size. One page of a report is several screens, which
// is the point: the renderer builds the pages on screen and leaves the rest
// as arithmetic, so a 32 MB report opens in a frame.
inline constexpr std::size_t kPageBytes = 30u * 1024u;
// A fence kept whole can still be a whole file. Past this the page cuts
// anyway, at a line boundary, rather than handing one frame a megabyte of
// code to lay out.
inline constexpr std::size_t kPageHardBytes = 256u * 1024u;
inline constexpr std::size_t kJsonRowCap = 20000;
inline constexpr int kJsonDepthCap = 64;
inline constexpr std::size_t kNotebookCellCap = 1000;
inline constexpr std::size_t kHexBytes = 1024;
inline constexpr std::size_t kFindCap = 10000;

struct Page {
    std::size_t begin = 0;
    std::size_t end = 0;      // exclusive, always just past a newline or at the end
    int first_line = 1;       // 1-based, for the code renderer's gutter
    int lines = 0;
    friend bool operator==(const Page&, const Page&) = default;
};

struct JsonRow {
    int depth = 0;
    int parent = -1;
    std::string key;          // a property name, or "[3]" in an array
    std::string value;        // "2 properties", a quoted string, a number, …
    bool container = false;
    bool string_value = false;
    friend bool operator==(const JsonRow&, const JsonRow&) = default;
};

struct NotebookOutput {
    std::string kind;  // "text", "error", or what isn't drawn: "HTML …", "image/png …"
    std::string text;  // empty for an output that is named rather than drawn
    friend bool operator==(const NotebookOutput&, const NotebookOutput&) = default;
};

struct NotebookCell {
    std::string type;  // markdown, code, raw
    std::string source;
    std::optional<int> execution_count;
    std::vector<NotebookOutput> outputs;
    friend bool operator==(const NotebookCell&, const NotebookCell&) = default;
};

struct DecisionOption {
    std::string label;
    std::string detail;
    bool recommended = false;
    friend bool operator==(const DecisionOption&, const DecisionOption&) = default;
};

struct Decision {
    std::string title;
    std::string question;
    std::string recommendation;
    std::string rationale;
    std::string status;
    std::vector<DecisionOption> options;
    friend bool operator==(const Decision&, const Decision&) = default;
};

struct Document {
    Kind kind = Kind::Binary;
    std::string what;          // what the bytes look like, in words
    std::string language;      // code and notebooks: "Python", "C++", …
    std::string language_tag;  // upper-case, for the syntax scanner
    std::string text;          // the decoded text, for the kinds that have one
    std::vector<Page> pages;
    std::vector<JsonRow> json;
    std::string json_root;     // "3 properties" when the root is a container
    std::vector<NotebookCell> cells;
    std::optional<Decision> decision;
    std::vector<std::string> hex;
    std::optional<file_preview::Diagram> diagram;
    std::optional<file_preview::FontInfo> font;
    std::string web_text;      // the page's visible words, kept for Find
    bool web_too_big = false;  // past the page view's cap: exits, not a hang
    std::string note;          // a cap that bit, said plainly; empty when none did

    bool paged() const {
        return kind == Kind::Markdown || kind == Kind::Text || kind == Kind::Code;
    }
    // A card with exits rather than a rendering: no PDF reader and no video
    // player, and it doesn't draw a fake. A page past the sandbox's cap
    // joins them, because handing WebKit a 32 MB document to prove a point
    // about previews would be its own bug.
    bool exit_card() const {
        return kind == Kind::Binary || kind == Kind::Pdf || kind == Kind::Video ||
               kind == Kind::Audio || (kind == Kind::Web && web_too_big);
    }
};

namespace detail {

inline std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

inline std::string extension(std::string_view file) {
    const std::size_t slash = file.find_last_of('/');
    const std::string_view name = slash == std::string_view::npos ? file : file.substr(slash + 1);
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string_view::npos || dot + 1 >= name.size() || dot == 0) return {};
    return lower(name.substr(dot + 1));
}

inline bool starts(std::string_view b, std::string_view sig, std::size_t at = 0) {
    return b.size() >= at + sig.size() && b.substr(at, sig.size()) == sig;
}

// UTF-16 to UTF-8, both orders. Half the world's log exporters still write
// it, and refusing it as binary would be a lie about a text file.
inline std::string from_utf16(std::string_view b, bool big_endian) {
    std::string out;
    out.reserve(b.size());
    const auto unit = [&](std::size_t i) -> std::uint32_t {
        const auto a = static_cast<std::uint8_t>(b[i]);
        const auto c = static_cast<std::uint8_t>(b[i + 1]);
        return big_endian ? (std::uint32_t{a} << 8) | c : (std::uint32_t{c} << 8) | a;
    };
    for (std::size_t i = 0; i + 1 < b.size(); i += 2) {
        std::uint32_t cp = unit(i);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 3 < b.size()) {
            const std::uint32_t lo = unit(i + 2);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
        if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

// The text in these bytes, or nothing when they aren't text. Validity is
// read over the whole read rather than a sample: a binary file with a text
// header is exactly the case a sample gets wrong, and scanning 32 MB once
// on open costs a few milliseconds. A few stray bytes don't make a log
// binary, so invalid sequences and controls are counted rather than fatal,
// and the ones kept are dropped from the result.
inline std::optional<std::string> decode(std::string_view bytes) {
    std::string utf16;
    std::string_view b = bytes;
    if (starts(b, "\xFF\xFE")) {
        utf16 = from_utf16(b.substr(2), false);
        b = utf16;
    } else if (starts(b, "\xFE\xFF")) {
        utf16 = from_utf16(b.substr(2), true);
        b = utf16;
    } else if (starts(b, "\xEF\xBB\xBF")) {
        b.remove_prefix(3);
    }
    if (b.empty()) return std::string();
    std::string out;
    out.reserve(b.size());
    std::size_t bad = 0;
    for (std::size_t i = 0; i < b.size();) {
        const auto c = static_cast<std::uint8_t>(b[i]);
        if (c == '\r') {  // CRLF and a lone CR both become one newline
            out.push_back('\n');
            i += (i + 1 < b.size() && b[i + 1] == '\n') ? 2 : 1;
            continue;
        }
        if (c < 0x80) {
            if (c == '\n' || c == '\t' || (c >= 0x20 && c != 0x7F))
                out.push_back(static_cast<char>(c));
            else
                ++bad;  // NULs and escapes: dropped, and counted against it
            ++i;
            continue;
        }
        const int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        bool ok = len > 0 && i + static_cast<std::size_t>(len) <= b.size() && c >= 0xC2;
        for (int k = 1; ok && k < len; ++k)
            ok = (static_cast<std::uint8_t>(b[i + static_cast<std::size_t>(k)]) & 0xC0) == 0x80;
        if (!ok) {
            ++bad;
            ++i;
            continue;
        }
        out.append(b.substr(i, static_cast<std::size_t>(len)));
        i += static_cast<std::size_t>(len);
    }
    // One bad byte in a hundred is a log with a stray escape in it. More
    // than that is a binary file that happened to be mostly printable.
    if (bad * 100 > b.size() + 100) return std::nullopt;
    return out;
}

inline std::string strip_ansi(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size();) {
        if (s[i] == '\x1B' && i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && !(s[i] >= '@' && s[i] <= '~')) ++i;
            if (i < s.size()) ++i;
            continue;
        }
        out.push_back(s[i++]);
    }
    return out;
}

struct Language {
    const char* name;
    const char* tag;
};

inline std::optional<Language> language_for(std::string_view ext, std::string_view file) {
    const std::size_t slash = file.find_last_of('/');
    const std::string name = lower(slash == std::string_view::npos ? file : file.substr(slash + 1));
    if (name == "makefile") return Language{"Makefile", "SH"};
    if (name == "dockerfile" || name == "rakefile" || name == "gemfile")
        return Language{"script", "SH"};
    struct Row {
        const char* ext;
        const char* name;
        const char* tag;
    };
    static constexpr Row kRows[] = {
        {"py", "Python", "PY"}, {"pyi", "Python", "PY"}, {"rb", "Ruby", "PY"},
        {"pl", "Perl", "PY"}, {"php", "PHP", "C"}, {"js", "JavaScript", "JS"},
        {"mjs", "JavaScript", "JS"}, {"cjs", "JavaScript", "JS"}, {"jsx", "JSX", "JSX"},
        {"ts", "TypeScript", "TS"}, {"tsx", "TSX", "TSX"}, {"mts", "TypeScript", "TS"},
        {"c", "C", "C"}, {"h", "C header", "H"}, {"cpp", "C++", "CPP"},
        {"cc", "C++", "CC"}, {"cxx", "C++", "CPP"}, {"hpp", "C++ header", "HPP"},
        {"hh", "C++ header", "HPP"}, {"m", "Objective-C", "C"}, {"mm", "Objective-C++", "CPP"},
        {"cs", "C#", "CS"}, {"java", "Java", "JAVA"}, {"kt", "Kotlin", "KT"},
        {"kts", "Kotlin", "KT"}, {"scala", "Scala", "C"}, {"go", "Go", "GO"},
        {"rs", "Rust", "RS"}, {"swift", "Swift", "SWIFT"}, {"zig", "Zig", "C"},
        {"sh", "shell", "SH"}, {"bash", "shell", "BASH"}, {"zsh", "shell", "ZSH"},
        {"fish", "shell", "SH"}, {"sql", "SQL", "SQL"}, {"yaml", "YAML", "YAML"},
        {"yml", "YAML", "YML"}, {"toml", "TOML", "YAML"}, {"ini", "config", "YAML"},
        {"cfg", "config", "YAML"}, {"conf", "config", "YAML"}, {"css", "CSS", "C"},
        {"scss", "SCSS", "C"}, {"less", "Less", "C"}, {"lua", "Lua", "PY"},
        {"r", "R", "PY"}, {"jl", "Julia", "PY"}, {"ex", "Elixir", "PY"},
        {"erl", "Erlang", "PY"}, {"hs", "Haskell", "SQL"}, {"ml", "OCaml", "C"},
        {"clj", "Clojure", ""}, {"diff", "diff", ""}, {"patch", "patch", ""},
        {"xml", "XML", ""}, {"gradle", "Gradle", "C"}, {"s", "assembly", ""},
        {"asm", "assembly", ""}, {"proto", "protobuf", "C"}, {"thrift", "Thrift", "C"},
        {"graphql", "GraphQL", ""}, {"gql", "GraphQL", ""}, {"tf", "Terraform", "YAML"},
        {"nix", "Nix", ""}, {"bzl", "Starlark", "PY"}, {"star", "Starlark", "PY"},
        {"cuh", "CUDA", "CPP"}, {"cu", "CUDA", "CPP"}, {"metal", "Metal", "CPP"},
        {"glsl", "GLSL", "C"}, {"hack", "Hack", "C"}, {"vue", "Vue", ""},
        {"svelte", "Svelte", ""},
    };
    for (const Row& r : kRows)
        if (ext == r.ext) return Language{r.name, r.tag};
    return std::nullopt;
}

// What a signature says these bytes are, for the exit card and for the
// kinds a header can't be trusted on. Empty when nothing matches.
struct Signature {
    Kind kind;
    const char* what;
};

inline std::optional<Signature> signature(std::string_view b) {
    if (starts(b, "\x89PNG\r\n\x1a\n")) return Signature{Kind::Image, "a PNG picture"};
    if (starts(b, "\xFF\xD8\xFF")) return Signature{Kind::Image, "a JPEG picture"};
    if (starts(b, "GIF87a") || starts(b, "GIF89a")) return Signature{Kind::Image, "a GIF picture"};
    if (starts(b, "RIFF") && starts(b, "WEBP", 8)) return Signature{Kind::Image, "a WebP picture"};
    if (starts(b, "BM") && b.size() > 14) return Signature{Kind::Image, "a BMP picture"};
    if (starts(b, "%PDF-")) return Signature{Kind::Pdf, "a PDF document"};
    if (starts(b, "PK\x03\x04") || starts(b, "PK\x05\x06") || starts(b, "PK\x07\x08"))
        return Signature{Kind::Archive, "a zip archive"};
    if (starts(b, "\x1F\x8B")) return Signature{Kind::Archive, "a gzip file"};
    if (starts(b, "ustar", 257)) return Signature{Kind::Archive, "a tar archive"};
    if (starts(b, "7z\xBC\xAF\x27\x1C")) return Signature{Kind::Binary, "a 7-zip archive"};
    if (starts(b, "\x28\xB5\x2F\xFD")) return Signature{Kind::Binary, "a zstd file"};
    if (starts(b, "BZh")) return Signature{Kind::Binary, "a bzip2 file"};
    if (starts(b, std::string_view("\xFD""7zXZ\x00", 6))) return Signature{Kind::Binary, "an xz file"};
    if (starts(b, "RIFF") && starts(b, "WAVE", 8)) return Signature{Kind::Audio, "a WAV clip"};
    if (starts(b, "RIFF") && starts(b, "AVI ", 8)) return Signature{Kind::Video, "an AVI video"};
    if (starts(b, "ID3") || starts(b, "\xFF\xFB") || starts(b, "\xFF\xF3") || starts(b, "\xFF\xF2"))
        return Signature{Kind::Audio, "an MP3 clip"};
    if (starts(b, "fLaC")) return Signature{Kind::Audio, "a FLAC clip"};
    if (starts(b, "FORM") && (starts(b, "AIFF", 8) || starts(b, "AIFC", 8)))
        return Signature{Kind::Audio, "an AIFF clip"};
    if (starts(b, "\x1A\x45\xDF\xA3")) return Signature{Kind::Video, "a WebM or Matroska video"};
    if (starts(b, "OggS")) return Signature{Kind::Binary, "an Ogg stream"};
    if (starts(b, "ftyp", 4) && b.size() >= 12) {
        const std::string_view brand = b.substr(8, 4);
        if (brand == "M4A " || brand == "M4B " || brand == "mp4a")
            return Signature{Kind::Audio, "an AAC clip"};
        if (brand == "heic" || brand == "heix" || brand == "mif1" || brand == "avif")
            return Signature{Kind::Binary, "a HEIF picture this app can't decode"};
        return Signature{Kind::Video, brand == "qt  " ? "a QuickTime video" : "an MP4 video"};
    }
    if (starts(b, "\x7F""ELF")) return Signature{Kind::Binary, "an ELF executable"};
    if (starts(b, "\xCF\xFA\xED\xFE") || starts(b, "\xCE\xFA\xED\xFE") ||
        starts(b, "\xCA\xFE\xBA\xBE"))
        return Signature{Kind::Binary, "a Mach-O binary"};
    if (starts(b, "MZ") && b.size() > 64) return Signature{Kind::Binary, "a Windows executable"};
    if (starts(b, std::string_view("\x00\x61\x73\x6D", 4))) return Signature{Kind::Binary, "a WebAssembly module"};
    if (starts(b, "SQLite format 3")) return Signature{Kind::Binary, "a SQLite database"};
    if (starts(b, "PAR1")) return Signature{Kind::Binary, "a Parquet file"};
    if (starts(b, "wOFF") || starts(b, "wOF2"))
        return Signature{Kind::Binary, "a web font this app can't unpack"};
    return std::nullopt;
}

inline std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\n'))
        s.remove_suffix(1);
    return s;
}

// A page is a page when the markup says so at the top. An SVG carries its
// root a little way in, past an XML declaration and comments, so that one
// is looked for rather than assumed.
inline bool looks_like_web(std::string_view text, std::string_view ext) {
    const std::string head = lower(trimmed(text).substr(0, 4096));
    if (head.rfind("<!doctype html", 0) == 0 || head.rfind("<html", 0) == 0) return true;
    if (ext == "html" || ext == "htm" || ext == "xhtml")
        return head.find('<') != std::string::npos;
    if (ext == "svg" || head.rfind("<?xml", 0) == 0 || head.rfind("<svg", 0) == 0)
        return head.find("<svg") != std::string::npos;
    return false;
}

// Markdown with no name to go on. Deliberately hard to satisfy: a log that
// happens to start a line with a hash is still a log, so a heading alone
// doesn't do it and neither does a list alone.
inline bool looks_like_markdown(std::string_view text) {
    int headings = 0, lists = 0, fences = 0, links = 0, tables = 0, quotes = 0;
    std::size_t at = 0;
    const std::string_view s = text.substr(0, std::min<std::size_t>(text.size(), 64 * 1024));
    while (at < s.size()) {
        std::size_t end = s.find('\n', at);
        if (end == std::string_view::npos) end = s.size();
        const std::string_view line = trimmed(s.substr(at, end - at));
        at = end + 1;
        if (line.empty()) continue;
        const std::size_t hashes = line.find_first_not_of('#');
        if (line.front() == '#' && hashes != std::string_view::npos && hashes <= 6 &&
            line[hashes] == ' ')
            ++headings;
        else if (line.rfind("- ", 0) == 0 || line.rfind("* ", 0) == 0)
            ++lists;
        else if (line.rfind("```", 0) == 0 || line.rfind("~~~", 0) == 0)
            ++fences;
        else if (line.front() == '|' && line.find('|', 1) != std::string_view::npos)
            ++tables;
        else if (line.front() == '>')
            ++quotes;
        if (line.find("](") != std::string_view::npos) ++links;
    }
    const int kinds = (lists > 0) + (fences > 0) + (links > 0) + (tables > 0) + (quotes > 0);
    return headings >= 2 || (headings >= 1 && kinds >= 1) || (fences >= 2 && kinds >= 2);
}

inline bool fence_line(std::string_view line, char& marker) {
    std::size_t indent = 0;
    while (indent < line.size() && indent < 4 && line[indent] == ' ') ++indent;
    if (indent > 3) return false;
    const std::string_view s = line.substr(indent);
    if (s.size() < 3 || (s[0] != '`' && s[0] != '~') || s[1] != s[0] || s[2] != s[0])
        return false;
    marker = s[0];
    return true;
}

inline std::string count_label(std::size_t n, const char* one, const char* many) {
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

inline std::string json_string(const nlohmann::ordered_json& v, const char* key) {
    if (!v.is_object() || !v.contains(key) || !v[key].is_string()) return {};
    return v[key].get<std::string>();
}

// A notebook's source and outputs arrive as a string or as a list of lines
// that already carry their newlines. Both mean the same text.
inline std::string joined(const nlohmann::ordered_json& v) {
    if (v.is_string()) return v.get<std::string>();
    std::string out;
    if (v.is_array())
        for (const auto& item : v)
            if (item.is_string()) out += item.get<std::string>();
    return out;
}

inline std::string clipped(std::string s, std::size_t cap) {
    if (s.size() <= cap) return s;
    s.resize(cap);
    while (!s.empty() && (static_cast<std::uint8_t>(s.back()) & 0xC0) == 0x80) s.pop_back();
    if (!s.empty() && static_cast<std::uint8_t>(s.back()) >= 0xC0) s.pop_back();
    return s + "\xe2\x80\xa6";
}

}  // namespace detail

// Pages of `text`, cut at line boundaries once a page has grown past the
// target, and never inside a code fence unless the fence itself is larger
// than the hard cap. Cutting a fence would draw its second half as prose
// and its closing marker as an opening one, which is worse than a long page.
inline std::vector<Page> paginate(std::string_view text, bool markdown,
                                  std::size_t target = kPageBytes) {
    std::vector<Page> pages;
    std::size_t page_begin = 0;
    int page_line = 1, line = 1, lines_in_page = 0;
    char fence = 0;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        end = end == std::string_view::npos ? text.size() : end + 1;
        if (markdown) {
            char marker = 0;
            if (detail::fence_line(text.substr(at, end - at), marker)) {
                if (fence == 0) fence = marker;
                else if (fence == marker) fence = 0;
            }
        }
        ++lines_in_page;
        ++line;
        const std::size_t size = end - page_begin;
        if (end < text.size() && size >= target && (fence == 0 || size >= kPageHardBytes)) {
            pages.push_back(Page{page_begin, end, page_line, lines_in_page});
            page_begin = end;
            page_line = line;
            lines_in_page = 0;
            fence = 0;  // a hard cut inside a fence starts the next page fresh
        }
        at = end;
    }
    if (page_begin < text.size() || pages.empty())
        pages.push_back(Page{page_begin, text.size(), page_line, lines_in_page});
    return pages;
}

inline std::vector<std::string> hex_lines(std::string_view b) {
    std::vector<std::string> out;
    const std::size_t n = std::min(b.size(), kHexBytes);
    for (std::size_t at = 0; at < n; at += 16) {
        char head[16];
        std::snprintf(head, sizeof head, "%08zx  ", at);
        std::string line(head);
        std::string ascii;
        for (std::size_t i = 0; i < 16; ++i) {
            if (i == 8) line += ' ';
            if (at + i < n) {
                const auto c = static_cast<std::uint8_t>(b[at + i]);
                char cell[4];
                std::snprintf(cell, sizeof cell, "%02x ", c);
                line += cell;
                ascii.push_back(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '.');
            } else {
                line += "   ";
            }
        }
        out.push_back(line + " |" + ascii + "|");
    }
    return out;
}

// Literal find, ASCII case folded, non-overlapping. Offsets into `text`,
// which is what lets a renderer reveal the page a match sits on without
// searching again.
inline std::vector<std::size_t> find_literal(std::string_view text, std::string_view query,
                                             bool* capped = nullptr) {
    std::vector<std::size_t> out;
    if (capped) *capped = false;
    if (query.empty() || query.size() > text.size()) return out;
    const auto fold = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; };
    std::string wanted(query);
    for (char& c : wanted) c = fold(c);
    for (std::size_t i = 0; i + wanted.size() <= text.size();) {
        bool same = fold(text[i]) == wanted[0];
        for (std::size_t k = 1; same && k < wanted.size(); ++k)
            same = fold(text[i + k]) == wanted[k];
        if (!same) {
            ++i;
            continue;
        }
        if (out.size() >= kFindCap) {
            if (capped) *capped = true;
            break;
        }
        out.push_back(i);
        i += wanted.size();
    }
    return out;
}

inline int page_of(const std::vector<Page>& pages, std::size_t offset) {
    for (std::size_t i = 0; i < pages.size(); ++i)
        if (offset < pages[i].end || i + 1 == pages.size()) return static_cast<int>(i);
    return 0;
}

// The JSON rows a reader can see, given which containers are folded. Row
// indices are the identity, so a fold survives a redraw and find can name
// a row that isn't on screen.
inline std::vector<int> visible_json(const std::vector<JsonRow>& rows,
                                     const std::set<int>& folded) {
    std::vector<int> out;
    int hide_deeper_than = -1;
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const JsonRow& r = rows[static_cast<std::size_t>(i)];
        if (hide_deeper_than >= 0) {
            if (r.depth > hide_deeper_than) continue;
            hide_deeper_than = -1;
        }
        out.push_back(i);
        if (r.container && folded.count(i)) hide_deeper_than = r.depth;
    }
    return out;
}

namespace detail {

inline void flatten_json(const nlohmann::ordered_json& v, const std::string& key, int depth,
                         int parent, Document& doc) {
    if (doc.json.size() >= kJsonRowCap) {
        doc.note = "Showing the first " + std::to_string(kJsonRowCap) + " rows.";
        return;
    }
    JsonRow row;
    row.depth = depth;
    row.parent = parent;
    row.key = key;
    const int mine = static_cast<int>(doc.json.size());
    if (v.is_object() || v.is_array()) {
        row.container = true;
        row.value = v.is_object() ? count_label(v.size(), "property", "properties")
                                  : count_label(v.size(), "item", "items");
        if (depth >= kJsonDepthCap) row.value += ", deeper than this app unfolds";
        doc.json.push_back(std::move(row));
        if (depth >= kJsonDepthCap) return;
        if (v.is_object()) {
            for (const auto& [k, child] : v.items()) flatten_json(child, k, depth + 1, mine, doc);
        } else {
            for (std::size_t i = 0; i < v.size(); ++i)
                flatten_json(v[i], "[" + std::to_string(i) + "]", depth + 1, mine, doc);
        }
        return;
    }
    if (v.is_string()) {
        row.string_value = true;
        std::string s = v.get<std::string>();
        for (char& c : s)
            if (c == '\n' || c == '\t' || c == '\r') c = ' ';
        row.value = "\"" + clipped(s, 300) + "\"";
    } else if (v.is_null()) {
        row.value = "null";
    } else {
        row.value = v.dump();
    }
    doc.json.push_back(std::move(row));
}

inline bool is_notebook(const nlohmann::ordered_json& v) {
    return v.is_object() && v.contains("cells") && v["cells"].is_array() &&
           (v.contains("nbformat") || v.contains("metadata"));
}

inline void read_notebook(const nlohmann::ordered_json& v, Document& doc) {
    doc.kind = Kind::Notebook;
    doc.what = "a notebook";
    std::string language;
    if (v.contains("metadata") && v["metadata"].is_object()) {
        const auto& m = v["metadata"];
        if (m.contains("language_info")) language = json_string(m["language_info"], "name");
        if (language.empty() && m.contains("kernelspec"))
            language = json_string(m["kernelspec"], "language");
    }
    if (language.empty()) language = "python";
    doc.language = language == "python" ? "Python" : language;
    doc.language_tag = language == "python" ? "PY" : "";
    const auto& cells = v["cells"];
    if (cells.size() > kNotebookCellCap)
        doc.note = "Showing the first " + std::to_string(kNotebookCellCap) + " of " +
                   std::to_string(cells.size()) + " cells.";
    for (std::size_t i = 0; i < cells.size() && i < kNotebookCellCap; ++i) {
        const auto& c = cells[i];
        if (!c.is_object()) continue;
        NotebookCell cell;
        cell.type = json_string(c, "cell_type");
        if (cell.type.empty()) cell.type = "raw";
        cell.source = clipped(c.contains("source") ? joined(c["source"]) : std::string(), 128 * 1024);
        if (c.contains("execution_count") && c["execution_count"].is_number_integer())
            cell.execution_count = c["execution_count"].get<int>();
        // Outputs are what the notebook already holds. Nothing here runs,
        // and an output this app can't draw is named where it sits, which
        // is the reference's rule too: a missing chart that says "image/png"
        // is honest, and a gap isn't.
        if (c.contains("outputs") && c["outputs"].is_array()) {
            for (const auto& o : c["outputs"]) {
                if (!o.is_object() || cell.outputs.size() >= 32) continue;
                const std::string type = json_string(o, "output_type");
                if (type == "stream") {
                    cell.outputs.push_back(NotebookOutput{
                        "text", clipped(strip_ansi(joined(o.contains("text") ? o["text"]
                                                                              : nlohmann::ordered_json())),
                                        64 * 1024)});
                } else if (type == "error") {
                    std::string text = json_string(o, "ename");
                    const std::string value = json_string(o, "evalue");
                    if (!value.empty()) text += (text.empty() ? "" : ": ") + value;
                    if (o.contains("traceback")) {
                        const std::string trace = strip_ansi(joined(o["traceback"]));
                        if (!trace.empty()) text += "\n" + trace;
                    }
                    cell.outputs.push_back(NotebookOutput{"error", clipped(text, 64 * 1024)});
                } else if (o.contains("data") && o["data"].is_object()) {
                    for (const auto& [mime, payload] : o["data"].items()) {
                        if (mime == "text/plain" || mime == "text/markdown")
                            cell.outputs.push_back(
                                NotebookOutput{"text", clipped(strip_ansi(joined(payload)), 64 * 1024)});
                        else if (mime == "text/html")
                            cell.outputs.push_back(NotebookOutput{"HTML output, not drawn here", ""});
                        else
                            cell.outputs.push_back(NotebookOutput{mime + " output, not drawn here", ""});
                    }
                }
            }
        }
        doc.cells.push_back(std::move(cell));
    }
}

// A decision is a JSON object that says it is one, or one carrying a
// question with options or a recommendation. Ordinary JSON with a "title"
// stays JSON; guessing wider would turn config files into cards.
inline std::optional<Decision> read_decision(const nlohmann::ordered_json& v) {
    if (!v.is_object()) return std::nullopt;
    const std::string declared = lower(json_string(v, "type") + json_string(v, "kind"));
    const bool says_so = declared.find("decision") != std::string::npos;
    Decision d;
    d.title = json_string(v, "title");
    d.question = json_string(v, "question");
    if (d.question.empty()) d.question = json_string(v, "decision");
    if (d.question.empty() && says_so) d.question = json_string(v, "summary");
    d.recommendation = json_string(v, "recommendation");
    d.rationale = json_string(v, "rationale");
    if (d.rationale.empty()) d.rationale = json_string(v, "why");
    if (d.rationale.empty()) d.rationale = json_string(v, "context");
    d.status = json_string(v, "status");
    const char* list = v.contains("options") && v["options"].is_array()   ? "options"
                       : v.contains("choices") && v["choices"].is_array() ? "choices"
                                                                           : nullptr;
    if (list) {
        for (const auto& o : v[list]) {
            if (d.options.size() >= 32) break;
            if (o.is_string()) {
                d.options.push_back(DecisionOption{o.get<std::string>(), "", false});
                continue;
            }
            if (!o.is_object()) continue;
            DecisionOption option;
            option.label = json_string(o, "label");
            if (option.label.empty()) option.label = json_string(o, "title");
            if (option.label.empty()) option.label = json_string(o, "name");
            if (option.label.empty()) option.label = json_string(o, "id");
            option.detail = json_string(o, "detail");
            if (option.detail.empty()) option.detail = json_string(o, "description");
            if (option.detail.empty()) option.detail = json_string(o, "why");
            option.recommended =
                (o.contains("recommended") && o["recommended"].is_boolean() &&
                 o["recommended"].get<bool>()) ||
                (!d.recommendation.empty() && option.label == d.recommendation);
            if (!option.label.empty()) d.options.push_back(std::move(option));
        }
    }
    if (!says_so && (d.question.empty() || (d.options.empty() && d.recommendation.empty())))
        return std::nullopt;
    if (d.title.empty() && d.question.empty()) return std::nullopt;
    return d;
}

}  // namespace detail

// The document in `bytes`. `truncated` says the read stopped at the cap, so
// a JSON prefix that can't parse draws as the text it is rather than being
// refused.
inline Document from_bytes(std::string_view bytes, std::string_view media_type,
                           std::string_view file, bool truncated = false) {
    using namespace detail;
    Document doc;
    const std::string ext = extension(file);
    const std::string media = lower(media_type);
    if (auto font = file_preview::parse_font(bytes)) {
        doc.kind = Kind::Font;
        doc.what = font->format + " font";
        doc.font = std::move(*font);
        return doc;
    }
    if (const auto sig = signature(bytes)) {
        doc.kind = sig->kind;
        doc.what = sig->what;
        if (doc.exit_card()) doc.hex = hex_lines(bytes);
        return doc;
    }
    std::optional<std::string> text = decode(bytes);
    if (!text || (text->empty() && !bytes.empty())) {
        // Named types with no signature of their own still get their own
        // card: a .mov the signature table missed is a video, not a mystery.
        if (ext == "pdf" || media == "application/pdf") {
            doc.kind = Kind::Pdf;
            doc.what = "a PDF document";
        } else if (ext == "mp4" || ext == "mov" || ext == "webm" || ext == "mkv" ||
                   ext == "m4v" || media.rfind("video/", 0) == 0) {
            doc.kind = Kind::Video;
            doc.what = "a video";
        } else if (media.rfind("audio/", 0) == 0) {
            doc.kind = Kind::Audio;
            doc.what = "an audio clip this app can't play";
        } else {
            doc.kind = Kind::Binary;
            doc.what = bytes.empty() ? "an empty file"
                                     : "binary data with no signature this app knows";
        }
        doc.hex = hex_lines(bytes);
        return doc;
    }
    doc.text = std::move(*text);
    if (doc.text.empty()) {
        doc.kind = Kind::Text;
        doc.what = "an empty file";
        doc.pages = paginate(doc.text, false);
        return doc;
    }
    const std::string_view body = trimmed(doc.text);

    if (looks_like_web(doc.text, ext)) {
        doc.kind = Kind::Web;
        doc.what = lower(body.substr(0, 4096)).find("<svg") != std::string::npos
                       ? "an SVG image"
                       : "an HTML page";
        // The words are read here, once, off the same bytes the page view
        // gets. Find counts them without asking the page anything, which
        // matters because the page runs no script to answer with.
        doc.web_text = file_preview::html_text(doc.text);
        doc.web_too_big = bytes.size() > file_preview::kHtmlPreviewCap;
        if (doc.web_too_big) doc.hex = hex_lines(bytes);
        return doc;
    }
    if (ext == "mmd" || ext == "mermaid" || media == "text/vnd.mermaid") {
        if (auto diagram = file_preview::parse_diagram(doc.text)) {
            doc.kind = Kind::Diagram;
            doc.what = diagram->kind == file_preview::DiagramKind::Sequence
                           ? "a Mermaid sequence diagram"
                           : "a Mermaid flowchart";
            doc.note = diagram->note;
            doc.diagram = std::move(*diagram);
            return doc;
        }
        // A diagram family this reader can't draw stays its source, named
        // honestly, rather than becoming boxes it never described.
        doc.kind = Kind::Code;
        doc.what = file_preview::looks_like_diagram(doc.text)
                       ? "Mermaid source this app can't draw yet"
                       : "text in a Mermaid file";
        doc.language = "Mermaid";
        doc.pages = paginate(doc.text, false);
        return doc;
    }
    // JSON, and the two things that live inside it. The parse is the test:
    // a .json that doesn't parse is text a reader still wants to see, and a
    // notebook named .txt is still a notebook.
    if (!body.empty() && (body.front() == '{' || body.front() == '[') && !truncated) {
        const auto parsed = nlohmann::ordered_json::parse(doc.text, nullptr, false);
        if (!parsed.is_discarded()) {
            if (is_notebook(parsed)) {
                read_notebook(parsed, doc);
                return doc;
            }
            if (auto decision = read_decision(parsed)) {
                doc.kind = Kind::Decision;
                doc.what = "a decision";
                doc.decision = std::move(*decision);
                return doc;
            }
            doc.kind = Kind::Json;
            doc.what = "JSON";
            if (parsed.is_object() || parsed.is_array()) {
                doc.json_root = parsed.is_object()
                                    ? count_label(parsed.size(), "property", "properties")
                                    : count_label(parsed.size(), "item", "items");
                if (parsed.is_object()) {
                    for (const auto& [k, child] : parsed.items())
                        flatten_json(child, k, 0, -1, doc);
                } else {
                    for (std::size_t i = 0; i < parsed.size(); ++i)
                        flatten_json(parsed[i], "[" + std::to_string(i) + "]", 0, -1, doc);
                }
            }
            return doc;
        }
    }
    if (ext == "csv" || ext == "tsv" || media == "text/csv" ||
        media == "text/tab-separated-values" || media == "text/tsv") {
        doc.kind = Kind::Csv;
        doc.what = ext == "tsv" || media.find("tab") != std::string::npos ? "tab-separated"
                                                                           : "comma-separated";
        return doc;
    }
    if (ext == "md" || ext == "markdown" || ext == "mdown" || ext == "mdx" ||
        media == "text/markdown" || media == "text/x-markdown" ||
        (ext.empty() && looks_like_markdown(doc.text))) {
        doc.kind = Kind::Markdown;
        doc.what = "Markdown";
        doc.pages = paginate(doc.text, true);
        return doc;
    }
    if (const auto language = language_for(ext, file)) {
        doc.kind = Kind::Code;
        doc.what = language->name;
        doc.language = language->name;
        doc.language_tag = language->tag;
        doc.pages = paginate(doc.text, false);
        return doc;
    }
    // A truncated JSON read, a log, a config with no name this app knows:
    // text, drawn as text. The JSON case keeps its name in the header.
    if (ext == "json" || ext == "ipynb") {
        doc.kind = Kind::Code;
        doc.what = "JSON, shown as text";
        doc.language = "JSON";
        doc.language_tag = "JSON";
    } else {
        doc.kind = Kind::Text;
        doc.what = ext == "log" ? "a log" : "text";
    }
    doc.pages = paginate(doc.text, false);
    return doc;
}

}  // namespace hanabi::artifact_document
