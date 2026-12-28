#pragma once

// Display-only secret redaction for transcript text. Conversation content
// can contain real credentials a user pasted or a tool echoed (an
// "export ..._KEY=…" line, a JWT, a bearer token, a presigned-URL
// signature) — hanabi should not render those in the clear. This masks only
// credential-shaped values and is applied ONLY at render time (the
// underlying api::Message is untouched, so a copy/export of the real data
// is unaffected — this is about not shoulder-surfing a secret on screen).
//
// The rule it replaced masked every run of token-ish characters >= 32 long,
// and `/` `.` `-` `_` `+` `=` counted as token characters — so the
// `//host/path…` run inside an ordinary https URL routinely crossed the
// threshold, the mask landed in the middle of the address, and the markdown
// link parser no longer recognised the `](…)` (or the bare URL), leaving
// literal text like `[label](https://…•••[redacted])` on screen. Normal
// links, GitHub links and markdown link syntax must never be redacted or
// broken, in prose, lists, headings or table cells — so this redactor
// treats link structure as sacred:
//
//   * `[label](url)`, `![label](url)` and `<url>` survive verbatim except
//     that secret-valued query parameters (`sig`, `token`, `secret`, …)
//     and a userinfo password have only their VALUE masked — the link
//     stays clickable and the label stays readable.
//   * bare `https?://` URLs survive the same way.
//   * everywhere else, only credential shapes are masked: labelled
//     assignments (`password=…`, `Authorization: Bearer …`, `export
//     FOO_KEY=…`), known token prefixes (`AKIA…`, `ghp_…`, `sk-live-…`,
//     `xoxb-…`, …), JWTs (`eyJ….eyJ….…`), and PEM private-key blocks.
//     Anything else — prose, hashes, file paths, ticket numbers — passes
//     through untouched.
//
// That rule still masked ordinary text, because a bare `key`, `token`,
// `secret` or `pwd` counted as a credential label whatever followed it,
// and an environment-style name fired on any credential word anywhere
// inside it. `key: value`, `pwd: /Users/…/src`, `cache_key=…`,
// `is_private=true` and `token_count=<forty digits>` all rendered as
// masks, which is the same complaint as the length rule in a new shape:
// long unbreakable things a person needs to read kept coming back
// redacted. Names therefore come in tiers now, and the value gets a say.
//
//   * The credential word has to be what the name ENDS in, aside from a
//     trailing number or `value`/`material`. `token_count`, `key_size`,
//     `api_key_id` and `password_length` name facts about a credential,
//     not the credential, so they never mask. Camel case splits first,
//     which closes the opposite hole: `accessToken=` and `clientSecret=`
//     used to slip through, as did the quoted JSON form.
//   * A strong name (`password`, `api_key`, `client_secret`,
//     `access_token`, `authorization`, …) masks whatever it holds,
//     unless the value plainly isn't credential material — a path in
//     `PRIVATE_KEY=/…/id_rsa`, an address, a placeholder.
//   * A weak name (a bare `key`/`token`/`secret`/`pwd`, `FOO_KEY`,
//     `FOO_TOKEN`) masks only an opaque value: hex, base64, digits
//     threaded through letters, symbol-bearing password shapes. Words,
//     identifiers, UUIDs, emails, paths and numbers render. The cost is
//     stated plainly: a readable passphrase under a bare `key:` passes,
//     because nothing in that text separates it from `key: value`, and
//     mangling the second to catch the first is what this file kept
//     doing. Known shapes don't rely on a label at all, including a
//     bare `Bearer …` or `Basic …` and `sk-proj-…`, none of which the
//     old rules caught.
//
// The composer asks the same scanner a harder question, before a send
// instead of after one: `quarantine_secrets` takes recognised keys out
// of a draft and hands back only what they were called, never their
// values. Its floor is higher than the display mask's -- a short
// labelled value people might be discussing (`password=hunter2`) stays
// sendable and still masks on screen -- because blocking a send costs
// more than masking a line. Broadcast mode is the third reader: while
// it's on, every display path through here also masks email addresses
// and IP addresses, and nothing underneath changes, so copy, export
// and the send itself carry the real text.

#include <atomic>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::redact {

// Whether broadcast mode is masking addresses as well as keys. The
// setting lives with the rest of them; this is the one flag the display
// paths read, kept here so a preview, a pinned prompt and a transcript
// body can't disagree about whether the screen is being shared. The
// caches in front of those paths name the flag in their keys.
inline std::atomic<bool>& broadcast_flag() {
    static std::atomic<bool> on{false};
    return on;
}
inline bool broadcast_mode() { return broadcast_flag().load(); }
inline void set_broadcast_mode(bool on) { broadcast_flag().store(on); }

inline const std::string& mask() {
    static const std::string m =
        "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2[redacted]";  // •••[redacted]
    return m;
}

namespace detail {

inline char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline bool word_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
}

// Case-insensitive match of `word` at `s[pos]` with word boundaries.
inline bool word_at(std::string_view s, size_t pos, std::string_view word) {
    if (s.size() - pos < word.size()) return false;
    for (size_t k = 0; k < word.size(); ++k)
        if (lower(s[pos + k]) != word[k]) return false;
    if (pos > 0 && word_char(s[pos - 1])) return false;
    const size_t end = pos + word.size();
    if (end < s.size() && word_char(s[end])) return false;
    return true;
}

inline bool is_b64(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
}

inline bool is_b64url(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_';
}

inline bool is_alnum(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9');
}

// -- Does a name hold a credential, and does its value look like one? -----
//
// Two questions, kept apart because they fail differently. The name says
// how much evidence the label is; the value only gets consulted where
// the label alone isn't enough.

enum class NameKind { None, Weak, Strong };

// A name as lower-case words. Underscores, dashes, dots and digits all
// separate (`FOO_SECRET_2` is foo/secret), and so do camel humps,
// acronym included: `APIKey` is api/key, `accessToken` is access/token,
// `tokenCount` is token/count -- which matters, because only the last
// word gets to call a name a credential.
inline std::vector<std::string> name_segments(std::string_view name) {
    std::vector<std::string> out;
    const auto alpha = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    };
    const auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    size_t i = 0;
    while (i < name.size()) {
        while (i < name.size() && !alpha(name[i])) ++i;
        size_t j = i;
        while (j < name.size() && alpha(name[j])) ++j;
        size_t start = i;
        for (size_t k = i + 1; k <= j; ++k) {
            const bool cut =
                k == j ||
                (!upper(name[k - 1]) && upper(name[k])) ||
                (upper(name[k - 1]) && upper(name[k]) && k + 1 < j &&
                 !upper(name[k + 1]));
            if (!cut) continue;
            std::string seg;
            for (size_t m = start; m < k; ++m) seg.push_back(lower(name[m]));
            if (!seg.empty()) out.push_back(std::move(seg));
            start = k;
        }
        i = j;
    }
    return out;
}

inline bool one_of(std::string_view word,
                   std::initializer_list<std::string_view> words) {
    for (const auto w : words)
        if (word == w) return true;
    return false;
}

// How much a name proves on its own. The credential word has to end the
// name: a name that goes on past it (`token_count`, `key_id`,
// `secret_name`, `password_policy`, `private_key_path`, `tokens_used`)
// describes something about a credential, and `private` on its own
// describes visibility, not a secret. Only `value`, `material` and
// `pem` may trail it, since those still name the bytes themselves.
//
// `query` promotes the names a presigned address uses. A `sig` or a
// `token` inside a URL is there to be replayed, which a `signature:`
// in prose usually isn't.
inline NameKind classify_name(std::string_view name, bool query = false) {
    std::vector<std::string> segs = name_segments(name);
    if (segs.empty()) return NameKind::None;
    // `is_secret`, `has_token`: a yes/no fact, whatever it ends in.
    if (segs.size() > 1 && one_of(segs.front(), {"is", "has", "can"}))
        return NameKind::None;
    while (segs.size() > 1 &&
           one_of(segs.back(), {"value", "material", "pem"}))
        segs.pop_back();
    const std::string& last = segs.back();
    const std::string_view prev =
        segs.size() > 1 ? std::string_view(segs[segs.size() - 2])
                        : std::string_view{};
    // Glued spellings no hump separates.
    if (one_of(last, {"apikey", "accesstoken", "refreshtoken",
                      "sessiontoken", "authtoken", "clientsecret",
                      "privatekey", "secretkey"}))
        return NameKind::Strong;
    if (one_of(last, {"password", "passwd", "authorization", "credential",
                      "credentials"}))
        return NameKind::Strong;
    if (one_of(last, {"secret", "secrets"}))
        return segs.size() > 1 ? NameKind::Strong : NameKind::Weak;
    if (one_of(last, {"token", "tokens"})) {
        // A cursor is opaque on purpose and still isn't a credential.
        if (one_of(prev, {"page", "next", "prev", "previous", "cursor",
                          "pagination", "continuation", "sync"}))
            return NameKind::None;
        if (query) return NameKind::Strong;
        if (one_of(prev, {"access", "refresh", "session", "id", "auth",
                          "bearer", "csrf", "api", "security", "login",
                          "oauth"}))
            return NameKind::Strong;
        return NameKind::Weak;
    }
    if (one_of(last, {"key", "keys"})) {
        // Keys that identify or order things. `cache_key=` and
        // `sort_key=` are everywhere in a transcript and hold nothing
        // worth hiding.
        if (one_of(prev, {"cache", "primary", "partition", "sort", "row",
                          "idempotency", "dedupe", "dedup", "group",
                          "grouping", "shard", "foreign", "unique",
                          "lookup", "index", "map", "dict", "object",
                          "join", "merge", "hot", "keyboard", "shortcut"}))
            return NameKind::None;
        if (one_of(prev, {"api", "private", "secret", "access",
                          "encryption", "signing", "auth", "security",
                          "license", "ssh", "gpg", "pgp", "master",
                          "client", "app", "service", "consumer",
                          "shared", "preshared", "session"}))
            return NameKind::Strong;
        return NameKind::Weak;
    }
    if (last == "pwd")
        // `db_pwd` is a password. A bare `pwd` is at least as likely to
        // be the working directory, so its value has to prove it.
        return segs.size() > 1 ? NameKind::Strong : NameKind::Weak;
    if (one_of(last, {"sig", "signature"}))
        return query ? NameKind::Strong : NameKind::Weak;
    if (last == "auth")
        return prev == "basic" ? NameKind::Strong : NameKind::Weak;
    if (last == "bearer") return NameKind::Weak;
    return NameKind::None;
}

inline bool is_hex(std::string_view v) {
    if (v.empty()) return false;
    for (const char c : v)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F')))
            return false;
    return true;
}

// One run of letters and digits that nobody typed as a word: a hash, a
// stretch of base64, digits threaded through letters. A word with a
// number on the end (`settings2`, `identifier123`) is how people spell
// identifiers, so one letter/digit boundary isn't enough, and a run of
// letters alone is a word however long it gets -- that last line is the
// one that keeps `someVeryLongIdentifierName` on screen.
inline bool opaque_segment(std::string_view v) {
    if (v.size() < 8) return false;
    size_t digits = 0, letters = 0, transitions = 0;
    bool upper = false, lower_seen = false, was_digit = false, first = true;
    for (const char c : v) {
        const bool digit = c >= '0' && c <= '9';
        if (!digit && !((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))
            return false;
        if (!first && digit != was_digit) ++transitions;
        first = false;
        was_digit = digit;
        if (digit) ++digits;
        else {
            ++letters;
            upper = upper || (c >= 'A' && c <= 'Z');
            lower_seen = lower_seen || (c >= 'a' && c <= 'z');
        }
    }
    if (digits == 0 || letters == 0) return false;
    if (is_hex(v) && v.size() >= 16 && digits >= 2) return true;
    if (transitions >= 3) return true;
    if (transitions >= 2 && digits >= 2 &&
        (upper && lower_seen ? v.size() >= 8 : v.size() >= 10))
        return true;
    // `fakefake1234567890`: one boundary, but half of it is digits.
    return v.size() >= 12 && digits >= 6 && letters >= 4;
}

inline bool is_uuid(std::string_view v) {
    if (v.size() != 36) return false;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (v[i] != '-') return false;
        } else if (!is_hex(v.substr(i, 1))) {
            return false;
        }
    }
    return true;
}

inline bool is_email(std::string_view v) {
    const size_t at = v.find('@');
    if (at == std::string_view::npos || at == 0 ||
        v.find('@', at + 1) != std::string_view::npos ||
        v.find('/') != std::string_view::npos)
        return false;
    const std::string_view domain = v.substr(at + 1);
    const size_t dot = domain.rfind('.');
    if (dot == std::string_view::npos || dot == 0 ||
        domain.size() - dot - 1 < 2)
        return false;
    for (const char c : domain.substr(dot + 1))
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false;
    for (const char c : v)
        if (!is_alnum(c) && std::string_view("._%+-@").find(c) ==
                                std::string_view::npos)
            return false;
    return true;
}

// A path is readable segments joined by slashes. Base64 uses the same
// slash, so a segment nobody would name a directory disqualifies the
// whole value rather than the prefix deciding.
inline bool is_path(std::string_view v) {
    if (v.find("://") != std::string_view::npos) return false;
    if (v.find('/') == std::string_view::npos)
        return v.size() > 2 && v[1] == ':' && v[2] == '\\';
    size_t i = 0;
    while (i <= v.size()) {
        size_t j = v.find('/', i);
        if (j == std::string_view::npos) j = v.size();
        const std::string_view seg = v.substr(i, j - i);
        size_t k = 0;
        while (k < seg.size()) {
            size_t m = k;
            while (m < seg.size() && is_alnum(seg[m])) ++m;
            if (opaque_segment(seg.substr(k, m - k))) return false;
            k = m + 1;
        }
        for (const char c : seg)
            if (!is_alnum(c) &&
                std::string_view("._-~+@%").find(c) == std::string_view::npos)
                return false;
        if (j == v.size()) break;
        i = j + 1;
    }
    return true;
}

// Text that stands in for a secret rather than being one: a variable
// reference, a template hole, a row of stars, the word for absent.
inline bool is_placeholder(std::string_view v) {
    if (v.empty()) return true;
    if (one_of(v.substr(0, 1), {"$", "<", "{"})) return true;
    std::string low;
    for (const char c : v) low.push_back(lower(c));
    if (one_of(low, {"none", "null", "unset", "missing", "empty",
                     "redacted", "changeme", "example", "placeholder",
                     "todo", "n/a", "...", "true", "false"}))
        return true;
    bool same = true;
    for (const char c : v) same = same && c == v.front();
    return same && v.size() >= 3 && !is_alnum(v.front());
}

// Does this value look like credential material on its own? Only a weak
// name asks. Numbers, words, identifiers, UUIDs and dates answer no,
// however long they are, because length was the original mistake.
inline bool opaque_value(std::string_view v) {
    if (v.size() < 8 || is_placeholder(v) || is_uuid(v) || is_email(v) ||
        is_path(v) || v.find("://") != std::string_view::npos)
        return false;
    size_t digits = 0, letters = 0, symbols = 0;
    for (const char c : v) {
        if (c >= '0' && c <= '9') ++digits;
        else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) ++letters;
        else if (std::string_view("_-.:").find(c) == std::string_view::npos)
            ++symbols;
    }
    if (digits == 0 || letters == 0) return false;
    // `p@ssw0rd123`, `…==`, `hunter2!`: a symbol among letters and
    // digits is a password shape, not an identifier.
    if (symbols > 0) return true;
    // A hash written in groups is still a hash.
    size_t hex = 0;
    bool grouped_hex = true;
    for (const char c : v) {
        if (c == '-') continue;
        if (!is_hex(std::string_view(&c, 1))) grouped_hex = false;
        else ++hex;
    }
    if (grouped_hex && hex >= 32) return true;
    size_t i = 0;
    while (i < v.size()) {
        size_t j = i;
        while (j < v.size() && is_alnum(v[j])) ++j;
        if (opaque_segment(v.substr(i, j - i))) return true;
        i = j + 1;
    }
    // Digits spread over a long token's groups: `abcd-1234-efgh-5678`.
    return v.size() >= 24 && digits >= 10;
}

inline bool should_mask(NameKind kind, std::string_view value) {
    if (kind == NameKind::None || value.empty() ||
        is_placeholder(value) || is_path(value) || is_email(value) ||
        value.find("://") != std::string_view::npos)
        return false;
    if (kind == NameKind::Strong) return true;
    return opaque_value(value);
}

// Mask secret-valued query parameters and a userinfo password inside an
// otherwise-verbatim URL, so the address stays clickable.
inline std::string sanitize_url(std::string_view url) {
    std::string out(url);
    // userinfo: `scheme://user:password@host` -> keep `user:`, mask password.
    const size_t scheme = out.find("://");
    const size_t ui_from = scheme == std::string::npos ? 0 : scheme + 3;
    const size_t host_end =
        out.find_first_of("/?#", ui_from == 0 ? 0 : ui_from);
    const size_t at = out.find('@');
    if (at != std::string::npos && (host_end == std::string::npos || at < host_end)) {
        const size_t colon = out.find(':', ui_from);
        if (colon != std::string::npos && colon < at) {
            // The mask holds no ':' or '@', so one pass suffices.
            out.replace(colon + 1, at - colon - 1, mask());
        }
    }
    const size_t q = out.find('?');
    if (q == std::string::npos) return out;
    size_t i = q + 1;
    while (i < out.size()) {
        size_t amp = out.find_first_of("&#;", i);
        if (amp == std::string::npos) amp = out.size();
        const size_t eq = out.find('=', i);
        if (eq != std::string::npos && eq < amp) {
            std::string_view name(out.data() + i, eq - i);
            while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.remove_prefix(1);
            std::string_view tail = name;
            while (!tail.empty() && (tail.back() == ' ' || tail.back() == '\t')) tail.remove_suffix(1);
            if (!tail.empty() &&
                should_mask(classify_name(tail, /*query=*/true),
                            std::string_view(out.data() + eq + 1,
                                             amp - eq - 1))) {
                out.replace(eq + 1, amp - eq - 1, mask());
                // The mask holds no '&' '#' ';', so rescan past it.
                const size_t nx =
                    out.find_first_of("&#;", eq + 1 + mask().size());
                if (nx == std::string::npos) break;
                if (out[nx] == '#') break;
                i = nx + 1;
                continue;
            }
        }
        if (amp >= out.size()) break;
        if (out[amp] == '#') break;
        i = amp + 1;
    }
    return out;
}

// Where a value after `label=`/`label:` ends: whitespace or a closing
// quote/bracket. The delimiter itself is kept.
inline size_t value_end(std::string_view s, size_t at) {
    size_t i = at;
    while (i < s.size()) {
        const char c = s[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '"' ||
            c == '\'' || c == ',' || c == ';' || c == ')' || c == ']' ||
            c == '}')
            break;
        ++i;
    }
    while (i > at) {
        const char c = s[i - 1];
        if (c == '.' || c == ':' || c == '!' || c == '?') {
            --i;
            continue;
        }
        break;
    }
    return i;
}

// One assignment spelling, because a transcript carries all of them:
// `password = hunter2`, `Authorization: Bearer abc`, `"api_key": "xyz"`,
// `export FOO_KEY=…`, `--api-key xyz`, `credentials := …`, a Ruby hash's
// `=>`. Returns the span of the VALUE to mask, or npos where the name and
// value between them don't make a credential. A `Bearer`/`Basic`/`Token`
// scheme word stays, so the line still reads as an auth header.
//
// The syntax gets read before the name gets classified, on purpose:
// most words in prose aren't followed by a separator, and classifying
// builds the name's segments, which is work only an assignment earns.
inline size_t labeled_value(std::string_view s, size_t pos, size_t* val_end) {
    const bool flag = pos >= 2 && s[pos - 1] == '-' && s[pos - 2] == '-' &&
                      (pos == 2 || !word_char(s[pos - 3]));
    if (pos > 0 && (word_char(s[pos - 1]) || (s[pos - 1] == '-' && !flag)))
        return std::string::npos;
    if (!((s[pos] >= 'A' && s[pos] <= 'Z') ||
          (s[pos] >= 'a' && s[pos] <= 'z') || s[pos] == '_'))
        return std::string::npos;
    size_t j = pos;
    while (j < s.size() && (word_char(s[j]) || s[j] == '-')) ++j;
    while (j > pos && s[j - 1] == '-') --j;  // a dash before the separator
    const std::string_view name = s.substr(pos, j - pos);
    size_t i = j;
    if (i < s.size() && (s[i] == '"' || s[i] == '\'')) ++i;  // JSON's quote
    const size_t spaced = i;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    if (i < s.size() && (s[i] == ':' || s[i] == '=')) {
        const char sep = s[i++];
        // `:=`, `=>` and a comparison's `==`, which holds a real value
        // often enough in a test somebody pasted.
        if (i < s.size() &&
            ((sep == ':' && s[i] == '=') ||
             (sep == '=' && (s[i] == '=' || s[i] == '>'))))
            ++i;
        else if (i < s.size() && s[i] == ':' && sep == ':')
            return std::string::npos;  // `key::value` is a namespace
    } else if (flag && i > spaced && i < s.size() && s[i] != '-') {
        // `--api-key xyz`: the space is the separator, and only a flag
        // gets to say so. Prose keeps its words.
    } else {
        return std::string::npos;
    }
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    if (i < s.size() && (s[i] == '"' || s[i] == '\'')) ++i;
    for (const std::string_view scheme : {"bearer ", "basic ", "token "}) {
        if (s.size() - i >= scheme.size()) {
            bool ok = true;
            for (size_t k = 0; k < scheme.size(); ++k)
                if (lower(s[i + k]) != scheme[k]) {
                    ok = false;
                    break;
                }
            if (ok) {
                i += scheme.size();
                break;
            }
        }
    }
    const size_t end = value_end(s, i);
    if (end == i) return std::string::npos;
    if (!should_mask(classify_name(name), s.substr(i, end - i)))
        return std::string::npos;
    *val_end = end;
    return i;
}

struct Hit {
    size_t at = std::string::npos;
    size_t len = 0;
};

// Known token prefixes and shapes in a plain-text chunk, relative to the
// chunk. The first (leftmost-longest) hit wins; the caller loops.
inline Hit first_credential(std::string_view s) {
    // PEM private-key block: one hit from the BEGIN line through the END
    // line, so the whole block (body included) masks at once.
    {
        static const std::string_view kBegin = "-----begin";
        for (size_t i = 0; i + kBegin.size() <= s.size(); ++i) {
            if (s[i] != '-') continue;
            bool ok = true;
            for (size_t k = 0; k < kBegin.size(); ++k)
                if (lower(s[i + k]) != kBegin[k]) {
                    ok = false;
                    break;
                }
            if (!ok) continue;
            if (i > 0 && word_char(s[i - 1])) continue;
            const size_t eol = s.find('\n', i);
            const size_t end = eol == std::string_view::npos ? s.size() : eol;
            std::string upper;
            for (size_t k = i; k < end; ++k) {
                const char c = s[k];
                upper.push_back((c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c);
            }
            if (upper.find("PRIVATE KEY") == std::string::npos) continue;
            size_t stop = (eol == std::string_view::npos) ? s.size() : eol;
            std::string_view tail = (eol == std::string_view::npos)
                                        ? std::string_view()
                                        : s.substr(eol + 1);
            size_t at = 0;
            while (at <= tail.size()) {
                const size_t nl = tail.find('\n', at);
                const size_t le =
                    nl == std::string_view::npos ? tail.size() : nl;
                std::string_view line = tail.substr(at, le - at);
                std::string lu;
                for (char c : line)
                    lu.push_back((c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c);
                if (lu.find("END") != std::string::npos &&
                    lu.find("PRIVATE KEY") != std::string::npos) {
                    stop = eol + 1 + le;
                    break;
                }
                if (nl == std::string_view::npos) break;
                at = nl + 1;
            }
            return Hit{i, stop - i};
        }
    }
    for (size_t i = 0; i < s.size(); ++i) {
        // Every rule below stands at a word start -- each one checks
        // the byte before it, a flag's dashes included, since a dash
        // isn't a word character. Asking once here turns the interior
        // of ordinary prose, which is most bytes a streaming reply
        // re-redacts a token, into one compare a byte.
        if (i > 0 && word_char(s[i - 1])) continue;
        // JWT: eyJ… . … . … (three base64url segments).
        if (i + 4 < s.size() && s[i] == 'e' && s[i + 1] == 'y' && s[i + 2] == 'J' &&
            (i == 0 || !word_char(s[i - 1]))) {
            size_t a = i;
            while (a < s.size() && is_b64url(s[a])) ++a;
            if (a < s.size() && s[a] == '.') {
                size_t b = a + 1;
                while (b < s.size() && is_b64url(s[b])) ++b;
                if (b > a + 1 && b < s.size() && s[b] == '.') {
                    size_t c = b + 1;
                    while (c < s.size() && (is_b64url(s[c]) || s[c] == '=')) ++c;
                    if (c > b + 1 && a - i >= 4) return Hit{i, c - i};
                }
            }
        }
        // AWS access key id.
        if (i + 20 <= s.size() && s[i] == 'A' && s[i + 1] == 'K' &&
            s[i + 2] == 'I' && s[i + 3] == 'A' &&
            (i == 0 || !word_char(s[i - 1]))) {
            size_t j = i + 4;
            while (j < s.size() && j < i + 20 && is_alnum(s[j])) ++j;
            if (j == i + 20 && (j >= s.size() || !word_char(s[j])))
                return Hit{i, 20};
        }
        // GitHub tokens: ghp_/gho_/ghu_/ghs_/ghr_… and github_pat_….
        if ((i == 0 || !word_char(s[i - 1])) &&
            (s.substr(i, 4) == "ghp_" || s.substr(i, 4) == "gho_" ||
             s.substr(i, 4) == "ghu_" || s.substr(i, 4) == "ghs_" ||
             s.substr(i, 4) == "ghr_")) {
            size_t j = i + 4;
            while (j < s.size() && (is_alnum(s[j]) || s[j] == '_')) ++j;
            if (j - (i + 4) >= 20) return Hit{i, j - i};
        }
        if ((i == 0 || !word_char(s[i - 1])) && s.substr(i, 11) == "github_pat_") {
            size_t j = i + 11;
            while (j < s.size() && (is_alnum(s[j]) || s[j] == '_')) ++j;
            if (j - (i + 11) >= 10) return Hit{i, j - i};
        }
        // Slack tokens.
        if ((i == 0 || !word_char(s[i - 1])) && s[i] == 'x' && i + 5 < s.size() &&
            s[i + 1] == 'o' && s[i + 2] == 'x' &&
            (s[i + 3] == 'b' || s[i + 3] == 'p' || s[i + 3] == 'r' ||
             s[i + 3] == 'a' || s[i + 3] == 's') &&
            s[i + 4] == '-') {
            size_t j = i + 5;
            while (j < s.size() && (is_alnum(s[j]) || s[j] == '-')) ++j;
            if (j - (i + 5) >= 8) return Hit{i, j - i};
        }
        // Stripe / OpenAI / Anthropic style: a named `sk-…-` family, or
        // the bare `sk-` those families grew out of where what follows is
        // long and carries a digit or a second case. `sk-learn` and a
        // long lower-case word after `sk-` stay words.
        if ((i == 0 || !word_char(s[i - 1])) && s.substr(i, 3) == "sk-") {
            std::string_view rest = s.substr(i + 3);
            std::string_view pre;
            if (rest.starts_with("live-"))
                pre = rest.substr(0, 5);
            else if (rest.starts_with("test-"))
                pre = rest.substr(0, 5);
            else if (rest.starts_with("ant-"))
                pre = rest.substr(0, 4);
            else if (rest.starts_with("proj-"))
                pre = rest.substr(0, 5);
            if (!pre.empty()) {
                size_t j = i + 3 + pre.size();
                size_t k = j;
                while (k < s.size() && (is_alnum(s[k]) || s[k] == '-' || s[k] == '_')) ++k;
                if (k - j >= 8) return Hit{i, k - i};
            } else {
                size_t k = i + 3;
                bool digit = false, upper = false;
                while (k < s.size() && (is_alnum(s[k]) || s[k] == '-' || s[k] == '_')) {
                    digit = digit || (s[k] >= '0' && s[k] <= '9');
                    upper = upper || (s[k] >= 'A' && s[k] <= 'Z');
                    ++k;
                }
                if (k - (i + 3) >= 20 && (digit || upper))
                    return Hit{i, k - i};
            }
        }
        // A bare auth scheme: `Bearer …` off a curl line, `Basic …==`.
        // The scheme is strong context but an ordinary word runs both
        // spellings ("the bearer of bad news", "basic settings"), so the
        // value still has to look like credential material.
        for (const std::string_view scheme : {"bearer", "basic"}) {
            if (!word_at(s, i, scheme)) continue;
            size_t j = i + scheme.size();
            if (j >= s.size() || (s[j] != ' ' && s[j] != '\t')) break;
            while (j < s.size() && (s[j] == ' ' || s[j] == '\t')) ++j;
            const size_t end = value_end(s, j);
            if (end > j && opaque_value(s.substr(j, end - j)))
                return Hit{j, end - j};
            break;
        }
        // Labelled assignments, every spelling labeled_value knows.
        {
            size_t vend = 0;
            const size_t v = labeled_value(s, i, &vend);
            if (v != std::string::npos) return Hit{v, vend - v};
        }
    }
    return Hit{};
}

// Redact credential shapes in a plain-text chunk (no link structure).
inline std::string redact_text_chunk(std::string_view s) {
    std::string out;
    std::string_view rest(s);
    while (!rest.empty()) {
        const Hit h = first_credential(rest);
        if (h.at == std::string::npos) {
            out.append(rest.data(), rest.size());
            break;
        }
        out.append(rest.data(), h.at);
        out += mask();
        rest.remove_prefix(h.at + h.len);
    }
    return out;
}

inline bool is_url_start(std::string_view s, size_t i) {
    if (i >= s.size() || s[i] != 'h') return false;
    if (s.substr(i, 8) == "https://") return true;
    if (s.substr(i, 7) == "http://") return true;
    return false;
}

// Bare-URL end: whitespace and quoting ends it; trailing sentence
// punctuation and an unmatched close bracket are not part of it.
inline size_t bare_url_end(std::string_view s, size_t at) {
    size_t end = at;
    while (end < s.size() && s[end] != ' ' && s[end] != '\t' &&
           s[end] != '\n' && s[end] != '\r' && s[end] != '<' &&
           s[end] != '>' && s[end] != '"' && s[end] != '`' &&
           s[end] != '\'')
        ++end;
    while (end > at) {
        const char c = s[end - 1];
        if (c == '.' || c == ',' || c == ';' || c == ':' || c == '!' ||
            c == '?') {
            --end;
            continue;
        }
        if (c == ')' || c == ']') {
            const char open = c == ')' ? '(' : '[';
            size_t opens = 0, closes = 0;
            for (size_t k = at; k < end; ++k) {
                if (s[k] == open) ++opens;
                if (s[k] == c) ++closes;
            }
            if (closes > opens) {
                --end;
                continue;
            }
        }
        break;
    }
    return end;
}

}  // namespace detail


// -- The composer's guard --------------------------------------------------
//
// What a recognised secret is called on its chip. Labels are the only
// thing the guard keeps: the value leaves the draft and isn't stored
// anywhere, so there's no copy in the composer state, the draft file or
// a log for a later bug to spill.
inline const char* secret_label(std::string_view text, std::size_t at,
                                std::string_view value) {
    if (value.starts_with("-----")) return "Private key";
    if (value.starts_with("eyJ")) return "Sign-in token";
    if (value.starts_with("AKIA") || value.starts_with("ghp_") ||
        value.starts_with("gho_") || value.starts_with("ghu_") ||
        value.starts_with("ghs_") || value.starts_with("ghr_") ||
        value.starts_with("github_pat_") || value.starts_with("xox"))
        return "Access token";
    if (value.starts_with("sk-")) return "API key";
    // A labelled value or an auth scheme. The words just before it say
    // which, and reading a few bytes back is enough: the scheme stays in
    // the draft, a key-shaped label names a key, and anything else the
    // scanner was sure enough about is a secret of some kind.
    const std::string_view before =
        text.substr(at > 32 ? at - 32 : 0, at > 32 ? 32 : at);
    std::string low;
    for (const char c : before) low.push_back(detail::lower(c));
    if (low.ends_with("bearer ") || low.ends_with("basic ") ||
        low.ends_with("token "))
        return "Access token";
    if (low.find("key") != std::string::npos) return "API key";
    if (low.find("token") != std::string::npos) return "Access token";
    if (low.find("passw") != std::string::npos) return "Password";
    return "Secret";
}

struct Quarantined {
    std::string text;
    std::vector<std::string> labels;  // one a secret, in draft order
};

// The display scanner's hits, filtered to the ones worth stopping a
// send for. Twelve bytes is the floor: every known key shape clears it,
// while a short labelled value -- the `password=hunter2` in a bug
// report about passwords -- doesn't hold a message hostage. That value
// still masks if it reaches a transcript.
inline Quarantined quarantine_secrets(const std::string& in) {
    Quarantined out;
    std::string_view rest(in);
    std::size_t base = 0;
    while (!rest.empty()) {
        detail::Hit h = detail::first_credential(rest);
        if (h.at == std::string::npos) break;
        // A labelled value runs to whitespace, which inside an address
        // would take the query parameters after the secret with it.
        // The display pass sanitizes addresses separately; the guard
        // stops a hit at the next parameter instead.
        {
            const std::string_view token = rest.substr(0, h.at);
            const std::size_t space =
                token.find_last_of(" \t\n\r");
            const std::string_view word =
                space == std::string_view::npos ? token
                                                : token.substr(space + 1);
            if (word.find("://") != std::string_view::npos &&
                word.find('?') != std::string_view::npos) {
                const std::size_t amp =
                    rest.substr(h.at, h.len).find('&');
                if (amp != std::string_view::npos) h.len = amp;
            }
        }
        if (h.len < 12) {
            out.text.append(rest.substr(0, h.at + h.len));
            base += h.at + h.len;
            rest.remove_prefix(h.at + h.len);
            continue;
        }
        out.text.append(rest.substr(0, h.at));
        out.labels.emplace_back(
            secret_label(in, base + h.at, rest.substr(h.at, h.len)));
        base += h.at + h.len;
        rest.remove_prefix(h.at + h.len);
        // `deploy with <key> please` shouldn't keep both spaces where
        // the key stood. Only a space either side of the hole goes;
        // newlines are structure somebody pasted on purpose.
        if (!out.text.empty() && out.text.back() == ' ' &&
            !rest.empty() && rest.front() == ' ') {
            rest.remove_prefix(1);
            ++base;
        }
    }
    out.text.append(rest);
    return out;
}

inline bool holds_secret(const std::string& in) {
    return !quarantine_secrets(in).labels.empty();
}

// -- Broadcast mode --------------------------------------------------------
//
// Addresses, masked for a shared screen. An IPv4 address has to have
// four real octets and nothing dotted after it, so a version with five
// parts stays; four parts still mask, because nothing in the text
// separates `1.2.3.4` the version from the address, and broadcast mode
// errs toward the screen. IPv6 needs the `::` or all eight groups, so a
// clock time isn't an address.

namespace detail {

inline std::size_t email_at(std::string_view s, std::size_t i) {
    if (!is_alnum(s[i])) return 0;
    std::size_t j = i;
    while (j < s.size() &&
           (is_alnum(s[j]) || std::string_view("._%+-").find(s[j]) !=
                                  std::string_view::npos))
        ++j;
    if (j == i || j >= s.size() || s[j] != '@') return 0;
    std::size_t k = j + 1, dots = 0, label = k, last_dot = 0;
    while (k < s.size() && (is_alnum(s[k]) || s[k] == '-' || s[k] == '.')) {
        if (s[k] == '.') {
            if (k == label) return 0;
            ++dots;
            last_dot = k;
            label = k + 1;
        }
        ++k;
    }
    while (k > j + 1 && (s[k - 1] == '.' || s[k - 1] == '-')) --k;
    last_dot = s.rfind('.', k - 1);
    if (dots == 0 || last_dot <= j || k - last_dot < 3) return 0;
    for (std::size_t m = last_dot + 1; m < k; ++m)
        if (!((s[m] >= 'A' && s[m] <= 'Z') || (s[m] >= 'a' && s[m] <= 'z')))
            return 0;
    return k - i;
}

inline std::size_t ipv4_at(std::string_view s, std::size_t i) {
    if (s[i] < '0' || s[i] > '9') return 0;
    std::size_t j = i;
    for (int part = 0; part < 4; ++part) {
        if (part > 0) {
            if (j >= s.size() || s[j] != '.') return 0;
            ++j;
        }
        const std::size_t start = j;
        int value = 0;
        while (j < s.size() && s[j] >= '0' && s[j] <= '9' && j - start < 3)
            value = value * 10 + (s[j++] - '0');
        if (j == start || value > 255 ||
            (j < s.size() && s[j] >= '0' && s[j] <= '9'))
            return 0;
    }
    if (j + 1 < s.size() && s[j] == '.' && s[j + 1] >= '0' && s[j + 1] <= '9')
        return 0;
    return j - i;
}

inline std::size_t ipv6_at(std::string_view s, std::size_t i) {
    if (!is_hex(s.substr(i, 1)) && s[i] != ':') return 0;
    std::size_t j = i;
    while (j < s.size() && (is_hex(s.substr(j, 1)) || s[j] == ':')) ++j;
    while (j > i && s[j - 1] == ':' &&
           !(j - i >= 2 && s[j - 2] == ':'))
        --j;
    const std::string_view v = s.substr(i, j - i);
    if (v.find(':') == std::string_view::npos) return 0;
    std::size_t groups = 0, doubles = 0, at = 0;
    while (at <= v.size()) {
        const std::size_t colon = v.find(':', at);
        const std::size_t end =
            colon == std::string_view::npos ? v.size() : colon;
        if (end - at > 4) return 0;
        if (end > at) ++groups;
        if (colon == std::string_view::npos) break;
        if (colon + 1 < v.size() && v[colon + 1] == ':') ++doubles;
        at = colon + 1;
    }
    if (doubles > 1) return 0;
    if (doubles == 1) return groups >= 1 && v.size() >= 3 ? j - i : 0;
    return groups == 8 ? j - i : 0;
}

inline std::string mask_addresses(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    std::string_view s(in);
    for (std::size_t i = 0; i < s.size();) {
        // Start only at a boundary, so the tail of a longer identifier
        // or address isn't rescanned as its own thing.
        const bool boundary =
            i == 0 || (!word_char(s[i - 1]) && s[i - 1] != '.' &&
                       s[i - 1] != ':' && s[i - 1] != '@' && s[i - 1] != '-');
        if (boundary) {
            if (const std::size_t n = email_at(s, i)) {
                out += "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2[email]";
                i += n;
                continue;
            }
            if (const std::size_t n = ipv4_at(s, i)) {
                out += "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2[IP]";
                i += n;
                continue;
            }
            if (const std::size_t n = ipv6_at(s, i)) {
                out += "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2[IP]";
                i += n;
                continue;
            }
        }
        out.push_back(s[i++]);
    }
    return out;
}

}  // namespace detail

inline std::string redact_secrets(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    std::string_view s(in);
    const size_t n = s.size();
    size_t i = 0;
    // Flush [i, end) through the plain-text credential rules.
    size_t plain = 0;
    auto flush_plain = [&](size_t end) {
        if (end > plain) {
            out += detail::redact_text_chunk(s.substr(plain, end - plain));
            plain = end;
        }
    };
    while (i < n) {
        // Markdown image / link: ![label](url) or [label](url). The label
        // still goes through the credential rules; the URL is sanitized
        // (secret query values masked) but otherwise verbatim, so the
        // `](…)` the link parser needs is always intact.
        size_t lb = i;
        if (s[i] == '!' && i + 1 < n && s[i + 1] == '[') lb = i + 1;
        if (lb < n && s[lb] == '[') {
            const size_t close = s.find("](", lb + 1);
            if (close != std::string_view::npos && close > lb + 1) {
                const size_t url_at = close + 2;
                const size_t url_end = s.find(')', url_at);
                if (url_end != std::string_view::npos) {
                    std::string_view url = s.substr(url_at, url_end - url_at);
                    if (url.find(' ') == std::string_view::npos &&
                        url.find('\n') == std::string_view::npos) {
                        flush_plain(i);
                        out.push_back(s[i]);
                        if (lb != i) out.push_back('[');
                        out += detail::redact_text_chunk(
                            s.substr(lb + 1, close - lb - 1));
                        out += "](";
                        out += detail::sanitize_url(url);
                        out.push_back(')');
                        i = url_end + 1;
                        plain = i;
                        continue;
                    }
                }
            }
        }
        // Autolink <https://…>.
        if (s[i] == '<' && detail::is_url_start(s, i + 1)) {
            const size_t gt = s.find('>', i + 1);
            if (gt != std::string_view::npos) {
                std::string_view url = s.substr(i + 1, gt - i - 1);
                if (url.find(' ') == std::string_view::npos) {
                    flush_plain(i);
                    out.push_back('<');
                    out += detail::sanitize_url(url);
                    out.push_back('>');
                    i = gt + 1;
                    plain = i;
                    continue;
                }
            }
        }
        // Bare https?:// URL.
        if (detail::is_url_start(s, i) &&
            (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t' ||
             s[i - 1] == '\n' || s[i - 1] == '(' || s[i - 1] == '[')) {
            const size_t end = detail::bare_url_end(s, i);
            if (end > i + 8) {
                flush_plain(i);
                out += detail::sanitize_url(s.substr(i, end - i));
                i = end;
                plain = i;
                continue;
            }
        }
        ++i;
    }
    flush_plain(n);
    return broadcast_mode() ? detail::mask_addresses(out) : out;
}

}  // namespace hanabi::redact
