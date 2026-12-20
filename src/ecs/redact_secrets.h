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

#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::redact {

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

// A query-parameter name whose VALUE is a credential: presigned-URL
// signatures, tokens, keys, passwords, auth material. Matched on
// underscore/dash-delimited segments so `author` does not match `auth`
// and `monkey` does not match `key`.
inline bool secret_param_name(std::string_view name) {
    size_t i = 0;
    while (i < name.size()) {
        while (i < name.size() && !std::isalpha(static_cast<unsigned char>(name[i]))) ++i;
        size_t j = i;
        while (j < name.size() && std::isalpha(static_cast<unsigned char>(name[j]))) ++j;
        if (j > i) {
            std::string seg;
            seg.reserve(j - i);
            for (size_t k = i; k < j; ++k) seg.push_back(lower(name[k]));
            if (seg == "sig" || seg == "signature" || seg == "token" ||
                seg == "secret" || seg == "passwd" || seg == "password" ||
                seg == "pwd" || seg == "auth" || seg == "key" ||
                seg == "apikey" || seg == "credential" ||
                seg == "credentials" || seg == "private")
                return true;
        }
        i = j;
    }
    return false;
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
            if (!tail.empty() && secret_param_name(tail)) {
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

// A `label`/`label`/`label` assignment: `password = hunter2`,
// `Authorization: Bearer abc`, `"api_key": "xyz"`. Returns the span of the
// VALUE to mask, or npos. A `Bearer`/`Basic`/`Token` scheme word stays so
// the line still reads as an auth header.
inline size_t labeled_value(std::string_view s, size_t pos, size_t label_len, size_t* val_end) {
    size_t i = pos + label_len;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    if (i >= s.size() || (s[i] != ':' && s[i] != '=')) return std::string::npos;
    ++i;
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
    *val_end = end;
    return i;
}

// `export FOO_KEY=…` / `FOO-SECRET = …`: the keyword must be a whole
// underscore/dash-delimited segment of the name, so `monkey=…` is safe.
inline bool env_name_at(std::string_view s, size_t pos, size_t* name_len) {
    size_t start = pos;
    while (start > 0 && (word_char(s[start - 1]) || s[start - 1] == '-' ||
                         s[start - 1] == '.' || s[start - 1] == '$' ||
                         s[start - 1] == '{'))
        --start;
    size_t end = pos;
    while (end < s.size() && (word_char(s[end]) || s[end] == '-')) ++end;
    std::string_view name = s.substr(start, end - start);
    size_t i = 0;
    bool hit = false;
    while (i < name.size()) {
        while (i < name.size() && !std::isalpha(static_cast<unsigned char>(name[i]))) ++i;
        size_t j = i;
        while (j < name.size() && std::isalpha(static_cast<unsigned char>(name[j]))) ++j;
        if (j > i) {
            std::string seg;
            for (size_t k = i; k < j; ++k) seg.push_back(lower(name[k]));
            if (seg == "key" || seg == "keys" || seg == "secret" ||
                seg == "secrets" || seg == "password" || seg == "passwd" ||
                seg == "pwd" || seg == "token" || seg == "tokens" ||
                seg == "private" || seg == "credentials" ||
                seg == "credential") {
                hit = true;
                break;
            }
        }
        i = j;
    }
    if (!hit) return false;
    *name_len = end - start;
    return true;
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
        // Stripe / OpenAI style: sk-live-… / sk-test-… / sk-ant-….
        if ((i == 0 || !word_char(s[i - 1])) && s.substr(i, 3) == "sk-") {
            std::string_view rest = s.substr(i + 3);
            std::string_view pre;
            if (rest.starts_with("live-"))
                pre = rest.substr(0, 5);
            else if (rest.starts_with("test-"))
                pre = rest.substr(0, 5);
            else if (rest.starts_with("ant-"))
                pre = rest.substr(0, 4);
            if (!pre.empty()) {
                size_t j = i + 3 + pre.size();
                size_t k = j;
                while (k < s.size() && (is_alnum(s[k]) || s[k] == '-' || s[k] == '_')) ++k;
                if (k - j >= 8) return Hit{i, k - i};
            }
        }
        // Labelled assignments: password=…, api_key: …, Authorization: ….
        static const std::string_view kLabels[] = {
            "authorization", "client_secret", "access_token", "refresh_token",
            "session_token", "id_token",      "auth_token",   "api_key",
            "apikey",        "api-key",       "password",     "passwd",
            "secret",        "bearer",        "token",        "pwd",
            "key",
        };
        if (i == 0 || !word_char(s[i - 1]) || s[i - 1] == '_') {
            for (const auto& lab : kLabels) {
                // `key`/`token`/… also match as the tail segment of
                // `FOO_KEY`-style names (preceded by `_`/`-`); longer
                // labels need a real boundary.
                if (lab.size() <= 5) {
                    if (s.size() - i < lab.size()) continue;
                    bool ok = true;
                    for (size_t k = 0; k < lab.size(); ++k)
                        if (lower(s[i + k]) != lab[k]) {
                            ok = false;
                            break;
                        }
                    if (!ok) continue;
                    if (i + lab.size() < s.size() && word_char(s[i + lab.size()])) continue;
                    if (i > 0 && word_char(s[i - 1]) && s[i - 1] != '_') continue;
                } else if (!word_at(s, i, lab)) {
                    continue;
                }
                size_t vend = 0;
                const size_t v = labeled_value(s, i, lab.size(), &vend);
                if (v != std::string::npos) return Hit{v, vend - v};
                break;
            }
        }
        // ENV-style `NAME_KEY=…`: `=`-assignment to a name with a
        // credential segment. Checked at the `=`.
        if (s[i] == '=') {
            size_t j = i;
            while (j > 0 && (s[j - 1] == ' ' || s[j - 1] == '\t')) --j;
            if (j > 0 && (word_char(s[j - 1]) || s[j - 1] == '-')) {
                size_t nl = 0;
                if (env_name_at(s, j - 1, &nl)) {
                    size_t k = i + 1;
                    while (k < s.size() && (s[k] == ' ' || s[k] == '\t')) ++k;
                    if (k < s.size() && (s[k] == '"' || s[k] == '\'')) ++k;
                    const size_t vend = value_end(s, k);
                    if (vend > k) return Hit{k, vend - k};
                }
            }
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
    return out;
}

}  // namespace hanabi::redact
