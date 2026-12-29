#pragma once

// Prompt links: a URL another app hands Hanabi, turned into a draft the
// person can read before anything happens.
//
// This is a trust boundary (docs/SECURITY.md). macOS doesn't tell Hanabi
// who opened a URL, so the link's author is a stranger by default, and
// this parser is deliberately narrower than a general URL parser:
//
//   * The only shapes are <scheme>://new?prompt=... and
//     <scheme>://thread/<id>?prompt=..., with optional model and change
//     parameters. Unknown or repeated parameters refuse the whole link;
//     there is no parameter that sends, runs a command, installs
//     anything, or changes a permission, and no spelling that becomes
//     one. Percent-decoding happens exactly once, so double-encoded
//     text stays literal text.
//   * Scheme, host and parameter names match exact ASCII. A Cyrillic
//     lookalike in a key refuses the link, while Cyrillic in the prompt
//     itself is ordinary words and survives untouched.
//   * The prompt is checked as real UTF-8 (overlong forms, surrogates
//     and truncations refuse it), then invisible and direction-changing
//     characters come out and the count rides along, because the
//     composer has to warn about them. What the person reads in the
//     draft is exactly what a send would carry.
//   * Model and change are small ASCII tokens, never free text. The
//     caller stages a model only for a new conversation; on an existing
//     thread a link can't retune the session.
//
// The parser decides nothing about drafts, tabs or backends. It answers
// "not a prompt link" for the scheme's other shapes (a plain thread,
// Settings, a bare new) so the existing handler keeps them, and a
// refusal with a plain reason for a link that tried to carry a prompt
// and couldn't be trusted to say what it showed.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace hanabi::prompt_link {

// Caps. The URL cap has room for a fully percent-encoded prompt at the
// character cap, and it still bounds the work a stranger can hand the
// frame loop. Past either cap the link refuses whole: truncating a
// prompt could cut off the sentence that changed its meaning.
inline constexpr std::size_t kMaxUrlBytes = 128 * 1024;
inline constexpr std::size_t kMaxPromptCharacters = 8000;
inline constexpr std::size_t kMaxThreadIdBytes = 256;

enum class Kind { NotPromptLink, Refused, NewThread, Thread };

struct Link {
    Kind kind = Kind::NotPromptLink;
    std::string thread_id;  // Thread only
    std::string prompt;     // sanitised; the draft's words
    std::string model;      // optional token, "" when absent
    std::string change;     // optional token, "" when absent
    std::size_t removed = 0;  // invisible/control characters taken out
    std::string refusal;    // Refused only; safe to show, echoes nothing
};

namespace detail {

inline Link refused(const char* why) {
    Link link;
    link.kind = Kind::Refused;
    link.refusal = why;
    return link;
}

inline int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Percent-decode once. '+' is a space in a query value, as every URL
// builder writes it; in a path segment it stays a plus. A malformed
// escape refuses rather than guessing.
inline bool decode(std::string_view in, bool plus_is_space, std::string& out) {
    out.clear();
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (c == '%') {
            if (i + 2 >= in.size()) return false;
            const int hi = hex_value(in[i + 1]);
            const int lo = hex_value(in[i + 2]);
            if (hi < 0 || lo < 0) return false;
            out.push_back(static_cast<char>(hi * 16 + lo));
            i += 2;
        } else if (c == '+' && plus_is_space) {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    return true;
}

// Strict UTF-8: shortest form only, no surrogates, nothing past
// U+10FFFF. Returns the code point and width, or 0 width when invalid.
inline std::size_t code_point(std::string_view s, std::size_t at,
                              std::uint32_t& cp) {
    const auto byte = [&](std::size_t i) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(s[i]));
    };
    const std::uint32_t lead = byte(at);
    if (lead < 0x80) {
        cp = lead;
        return 1;
    }
    std::size_t width = 0;
    std::uint32_t value = 0;
    std::uint32_t least = 0;
    if ((lead & 0xe0) == 0xc0) {
        width = 2; value = lead & 0x1f; least = 0x80;
    } else if ((lead & 0xf0) == 0xe0) {
        width = 3; value = lead & 0x0f; least = 0x800;
    } else if ((lead & 0xf8) == 0xf0) {
        width = 4; value = lead & 0x07; least = 0x10000;
    } else {
        return 0;
    }
    if (at + width > s.size()) return 0;
    for (std::size_t i = 1; i < width; ++i) {
        const std::uint32_t part = byte(at + i);
        if ((part & 0xc0) != 0x80) return 0;
        value = (value << 6) | (part & 0x3f);
    }
    if (value < least || value > 0x10ffff ||
        (value >= 0xd800 && value <= 0xdfff))
        return 0;
    cp = value;
    return width;
}

// Characters with no honest place in a draft somebody is asked to
// review: controls, bidi overrides and isolates, zero-width and
// format characters, tag and variation-selector payloads, interlinear
// annotation marks, fillers and blanks that draw as nothing, and
// noncharacters. Newline and tab are ordinary writing and aren't here;
// the Unicode line and paragraph separators become newlines instead.
inline bool invisible(std::uint32_t cp) {
    if (cp < 0x20 || (cp >= 0x7f && cp <= 0x9f)) return true;
    if (cp == 0x00ad || cp == 0x034f || cp == 0x061c || cp == 0x115f ||
        cp == 0x1160 || cp == 0x17b4 || cp == 0x17b5 || cp == 0x180e ||
        cp == 0x2800 || cp == 0x3164 || cp == 0xfeff || cp == 0xffa0)
        return true;
    if (cp >= 0x200b && cp <= 0x200f) return true;   // zero width, marks
    if (cp >= 0x202a && cp <= 0x202e) return true;   // bidi embeddings
    if (cp >= 0x2060 && cp <= 0x2064) return true;   // joiner, invisibles
    if (cp >= 0x2066 && cp <= 0x206f) return true;   // isolates, deprecated
    if (cp >= 0xfe00 && cp <= 0xfe0f) return true;   // variation selectors
    if (cp >= 0xfff9 && cp <= 0xfffb) return true;   // annotation marks
    if (cp >= 0xfdd0 && cp <= 0xfdef) return true;   // noncharacters
    if ((cp & 0xfffe) == 0xfffe) return true;        // ...FFFE / ...FFFF
    if (cp >= 0x1bca0 && cp <= 0x1bca3) return true;
    if (cp >= 0x1d173 && cp <= 0x1d182) return true;
    if (cp >= 0xe0000 && cp <= 0xe0fff) return true;  // tags, selectors
    return false;
}

struct Sanitised {
    bool valid = false;
    std::string text;
    std::size_t removed = 0;
    std::size_t characters = 0;
};

inline Sanitised sanitise(std::string_view in) {
    Sanitised out;
    out.text.reserve(in.size());
    for (std::size_t i = 0; i < in.size();) {
        std::uint32_t cp = 0;
        const std::size_t width = code_point(in, i, cp);
        if (width == 0) return out;
        if (cp == '\r') {
            // CRLF and a lone CR both mean one newline. Line endings
            // aren't a warning; they're how text travels.
            out.text.push_back('\n');
            ++out.characters;
            i += width;
            if (i < in.size() && in[i] == '\n') ++i;
            continue;
        }
        if (cp == 0x2028 || cp == 0x2029) {
            out.text.push_back('\n');
            ++out.characters;
            ++out.removed;
        } else if (cp != '\n' && cp != '\t' && invisible(cp)) {
            ++out.removed;
        } else {
            out.text.append(in.substr(i, width));
            ++out.characters;
        }
        i += width;
    }
    out.valid = true;
    return out;
}

inline bool valid_utf8(std::string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        std::uint32_t cp = 0;
        const std::size_t width = code_point(s, i, cp);
        if (width == 0 || invisible(cp)) return false;
        i += width;
    }
    return true;
}

// A thread id from a link names a backend conversation, nothing else.
// Reserved tab spellings (a colon), path separators and the pseudo-id
// prefix stay out, so a link can't aim a draft at Settings or at a
// new-conversation panel of its own invention.
inline bool valid_thread_id(std::string_view id) {
    if (id.empty() || id.size() > kMaxThreadIdBytes) return false;
    if (id.substr(0, 2) == "__" || id.front() == ' ' || id.back() == ' ')
        return false;
    for (const char c : id)
        if (c == '/' || c == '\\' || c == ':' || c == '?' || c == '#' ||
            c == '%')
            return false;
    return valid_utf8(id);
}

inline bool valid_model(std::string_view m) {
    if (m.empty() || m.size() > 128) return false;
    for (std::size_t i = 0; i < m.size(); ++i) {
        const char c = m[i];
        const bool word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9');
        if (!word && (i == 0 || (c != '.' && c != '_' && c != '-')))
            return false;
    }
    return true;
}

// The tracker spelling the app already reads everywhere: D and digits.
inline bool valid_change(std::string_view c) {
    if (c.size() < 2 || c.size() > 13 || c.front() != 'D') return false;
    for (std::size_t i = 1; i < c.size(); ++i)
        if (c[i] < '0' || c[i] > '9') return false;
    return true;
}

}  // namespace detail

inline Link parse(std::string_view url, std::string_view scheme) {
    using namespace detail;
    if (url.size() > kMaxUrlBytes) {
        // Only a link in our scheme earns a refusal the person sees.
        if (url.substr(0, scheme.size()) == scheme)
            return refused("That prompt link was too long, so Hanabi didn't open it.");
        return {};
    }
    std::string_view rest;
    if (url.substr(0, scheme.size()) == scheme &&
        url.substr(scheme.size(), 3) == "://")
        rest = url.substr(scheme.size() + 3);
    else if (url.substr(0, scheme.size()) == scheme &&
             url.substr(scheme.size(), 1) == ":")
        rest = url.substr(scheme.size() + 1);
    else
        return {};

    const bool is_new = rest == "new" || rest.substr(0, 4) == "new?" ||
                        rest.substr(0, 5) == "new/?" || rest == "new/";
    const bool is_thread = rest.substr(0, 7) == "thread/";
    if (!is_new && !is_thread) return {};
    const std::size_t mark = rest.find('?');
    if (mark == std::string_view::npos) return {};  // the plain shapes
    // A query with no prompt parameter is still the plain shape -- a
    // Spotlight result may carry its own source marker, and a stray
    // send=1 with nothing to send is just noise the plain handler
    // ignores. Once a prompt is named, the link tried to carry words,
    // so a bad shape is a refusal rather than a silent fall-through.
    {
        std::string_view scan = rest.substr(mark + 1);
        bool names_prompt = false;
        while (true) {
            const std::size_t amp = scan.find('&');
            const std::string_view pair =
                amp == std::string_view::npos ? scan : scan.substr(0, amp);
            if (pair.substr(0, pair.find('=')) == "prompt")
                names_prompt = true;
            if (amp == std::string_view::npos) break;
            scan = scan.substr(amp + 1);
        }
        if (!names_prompt) return {};
    }
    for (const unsigned char c : rest)
        if (c <= 0x20 || c == 0x7f || c == '\\' || c == '#')
            return refused("That prompt link wasn't in a shape Hanabi can trust, so it didn't open it.");

    Link link;
    link.kind = is_new ? Kind::NewThread : Kind::Thread;
    if (is_thread) {
        std::string_view segment = rest.substr(7, mark - 7);
        if (!segment.empty() && segment.back() == '/')
            segment.remove_suffix(1);
        if (segment.find('/') != std::string_view::npos)
            return refused("That prompt link wasn't in a shape Hanabi can trust, so it didn't open it.");
        if (!decode(segment, false, link.thread_id) ||
            !valid_thread_id(link.thread_id))
            return refused("That prompt link named a thread Hanabi can't aim a draft at.");
    }

    std::string prompt;
    bool have_prompt = false, have_model = false, have_change = false;
    std::string_view query = rest.substr(mark + 1);
    while (true) {
        const std::size_t amp = query.find('&');
        const std::string_view pair =
            amp == std::string_view::npos ? query : query.substr(0, amp);
        const bool last = amp == std::string_view::npos;
        if (!last) query = query.substr(amp + 1);
        const std::size_t eq = pair.find('=');
        if (eq == std::string_view::npos || eq == 0)
            return refused("That prompt link wasn't in a shape Hanabi can trust, so it didn't open it.");
        const std::string_view key = pair.substr(0, eq);
        const std::string_view value = pair.substr(eq + 1);
        std::string* into = nullptr;
        bool* seen = nullptr;
        if (key == "prompt") { into = &prompt; seen = &have_prompt; }
        else if (key == "model") { into = &link.model; seen = &have_model; }
        else if (key == "change") { into = &link.change; seen = &have_change; }
        else
            return refused("Prompt links can only carry a prompt, a model and a change, so Hanabi didn't open that one.");
        if (*seen)
            return refused("That prompt link repeated a parameter, so Hanabi didn't open it.");
        *seen = true;
        if (!decode(value, true, *into))
            return refused("That prompt link had broken encoding, so Hanabi didn't open it.");
        if (last) break;
    }
    if (!have_prompt)
        return refused("That prompt link carried no prompt, so Hanabi didn't open it.");

    const Sanitised clean = sanitise(prompt);
    if (!clean.valid)
        return refused("That prompt link had broken text encoding, so Hanabi didn't open it.");
    if (clean.characters > kMaxPromptCharacters)
        return refused("That prompt link was too long, so Hanabi didn't open it.");
    if (clean.text.find_first_not_of(" \n\t") == std::string::npos)
        return refused("That prompt link carried no prompt, so Hanabi didn't open it.");
    link.prompt = clean.text;
    link.removed = clean.removed;
    if (have_model && !valid_model(link.model))
        return refused("That prompt link named a model Hanabi can't stage.");
    if (have_change && !valid_change(link.change))
        return refused("That prompt link named a change Hanabi can't stage.");
    return link;
}

// The words that land in the composer. A change stands as a visible
// line of the draft, not as hidden state: deleting it really removes
// it, and Hanabi fetches nothing about it on a stranger's say-so.
inline std::string draft_text(const Link& link) {
    if (link.change.empty()) return link.prompt;
    return "Change: " + link.change + "\n\n" + link.prompt;
}

// The one sentence the composer shows about where the draft came from.
// Provenance always rides along -- a draft nobody typed should say so
// even when it was clean -- and warnings join it in the same row.
inline std::string notice(const Link& link, std::string_view model_name,
                          bool model_staged) {
    std::string out = "Draft from a link \xe2\x80\x94 nothing was sent.";
    if (link.removed > 0)
        out += " " + std::to_string(link.removed) +
               (link.removed == 1 ? " invisible character was removed."
                                  : " invisible characters were removed.");
    if (!link.model.empty())
        out += model_staged
                   ? " Model set to " + std::string(model_name) + " for this draft."
                   : " The link's model wasn't applied to this thread.";
    return out;
}

}  // namespace hanabi::prompt_link
