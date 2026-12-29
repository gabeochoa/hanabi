#pragma once

// Triage that reads Hanabi's own logs before anybody files a form.
//
// The app used to have no logs worth the name: the library's logger wrote
// to stdout, which is nothing to a double-clicked app, and the handful of
// startup errors went straight to stderr. So this file does the boring
// half first. It gives the logger a file beside the helper's log, appends
// rather than truncating (a crashed run is the one you want to read, and
// the next launch shouldn't erase it), rotates once past a size, and keeps
// the file owner-only because a log line can hold a path.
//
// Collection is the other half, and it's where the care goes. Nothing
// reaches a draft until it's been scrubbed: home paths become `~`,
// credentials go through the transcript's own redactor plus a stricter
// labelled-value pass, and email and IP addresses are masked whether or
// not broadcast mode is on. The display redactor lets a short labelled
// value through on purpose -- `password=hunter2` in a conversation about
// passwords shouldn't hold a send hostage -- but a log has no such excuse,
// because nobody typed it as prose.
//
// What this file never does is send, file or post anything. It composes a
// draft that tells the agent to investigate read-only and ask before
// fixing, filing or posting, and the reader is the one who sends it. The
// command-line half prints that same draft for an app too broken to open,
// and keeps structured feedback in a local list until somebody decides
// what to do with it.

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <afterhours/src/logging.h>

#include "../vendor/nlohmann/json.hpp"
#include "ecs/redact_secrets.h"
#include "version.h"

namespace hanabi::triage {

namespace fs = std::filesystem;

// One file's worth of tail. The byte cap bounds what a runaway log can
// cost to read; the line cap bounds what it can cost an agent to read.
inline constexpr std::size_t kLogTailBytes = 64 * 1024;
inline constexpr std::size_t kLogTailLines = 120;
inline constexpr std::size_t kLogLineBytes = 500;
inline constexpr std::uintmax_t kLogRotateBytes = 1024 * 1024;

// Where the helper already keeps its log (api/butterfly_client.cpp), so a
// person hunting for one finds both. HANABI_STATE_DIR moves the pair for a
// test that wants them somewhere of its own.
inline fs::path state_dir() {
    if (const char* p = std::getenv("HANABI_STATE_DIR"); p && *p) return p;
    if (const char* home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".local" / "state" / "hanabi";
    return {};
}

inline std::string home_dir() {
    const char* home = std::getenv("HOME");
    return home && *home ? std::string(home) : std::string();
}

inline std::string timestamp(std::time_t when) {
    std::tm tm{};
    ::gmtime_r(&when, &tm);
    char buf[32] = {};
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

inline std::string now_stamp() { return timestamp(std::time(nullptr)); }

// -- The log file ----------------------------------------------------------

inline std::mutex& log_mutex() {
    static std::mutex m;
    return m;
}
inline std::FILE*& log_handle() {
    static std::FILE* f = nullptr;
    return f;
}

inline std::vector<std::string>& log_pending() {
    static std::vector<std::string> lines;
    return lines;
}

// The library's sink. One line at a time and flushed, because a crash
// takes an unflushed tail with it and the tail is the whole point. Before
// the file opens the lines wait in a bounded buffer instead: the layout
// import runs while the window is being sized, which is before a
// windowed script's guard has decided whether this process may touch
// anything at all, and those are lines worth keeping either way.
inline void write_log_line(const char* level, const char* message) {
    std::lock_guard<std::mutex> guard(log_mutex());
    const std::string line =
        now_stamp() + " " + level + " " + message + "\n";
    if (log_handle() == nullptr) {
        if (log_pending().size() < 512) log_pending().push_back(line);
        return;
    }
    std::fputs(line.c_str(), log_handle());
    std::fflush(log_handle());
}

inline void buffer_log() { log_sink_fn = write_log_line; }

// Open (never truncate) hanabi.log in `dir` and point the logger at it.
// False means logging stays on the console alone, which is where it was;
// a diagnostic that can stop the app opening is worse than none.
inline bool open_log(const fs::path& dir) {
    if (dir.empty()) return false;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return false;
    const fs::path path = dir / "hanabi.log";
    // One generation. Keeping more would need a retention story, and a
    // megabyte of startup lines is already months of them.
    if (fs::is_regular_file(path, ec) &&
        fs::file_size(path, ec) > kLogRotateBytes && !ec) {
        fs::remove(dir / "hanabi.log.1", ec);
        ec.clear();
        fs::rename(path, dir / "hanabi.log.1", ec);
        ec.clear();
    }
    std::lock_guard<std::mutex> guard(log_mutex());
    if (log_handle() != nullptr) std::fclose(log_handle());
    log_handle() = std::fopen(path.string().c_str(), "a");
    if (log_handle() == nullptr) return false;
    ::chmod(path.string().c_str(), 0600);
    log_sink_fn = write_log_line;
    for (const auto& line : log_pending()) std::fputs(line.c_str(), log_handle());
    log_pending().clear();
    std::fflush(log_handle());
    return true;
}

inline void close_log() {
    std::lock_guard<std::mutex> guard(log_mutex());
    if (log_sink_fn == write_log_line) log_sink_fn = nullptr;
    if (log_handle() == nullptr) return;
    std::fflush(log_handle());
    std::fclose(log_handle());
    log_handle() = nullptr;
}

// -- Scrubbing -------------------------------------------------------------

inline std::string lowered(std::string_view s) {
    std::string out;
    for (const char c : s)
        out.push_back(c == '-' ? '_'
                               : static_cast<char>(std::tolower(
                                     static_cast<unsigned char>(c))));
    return out;
}

inline void replace_all(std::string& text, std::string_view from,
                        std::string_view to) {
    if (from.empty()) return;
    for (std::size_t at = 0; (at = text.find(from, at)) != std::string::npos;) {
        text.replace(at, from.size(), to);
        at += to.size();
    }
}

// `/Users/<somebody>` and `/home/<somebody>` become `~`, whoever they are.
// The exact home goes first, because a test home or a mounted volume
// doesn't have either shape and still names a person.
inline std::string scrub_homes(std::string text, const std::string& home) {
    if (home.size() > 1) {
        replace_all(text, home + "/", "~/");
        replace_all(text, home, "~");
    }
    for (const std::string_view prefix : {"/Users/", "/home/"}) {
        std::size_t at = 0;
        while ((at = text.find(prefix, at)) != std::string::npos) {
            std::size_t end = at + prefix.size();
            while (end < text.size() &&
                   std::string_view(" \t\r\n\"':;,)]}").find(text[end]) ==
                       std::string_view::npos &&
                   text[end] != '/')
                ++end;
            if (end == at + prefix.size()) {
                at += prefix.size();
                continue;
            }
            text.replace(at, end - at, "~");
            ++at;
        }
    }
    return text;
}

inline bool credential_name(const std::string& name) {
    for (const char* known :
         {"token", "access_token", "refresh_token", "id_token",
          "session_token", "auth_token", "bearer_token", "api_key",
          "apikey", "x_api_key", "secret", "client_secret", "password",
          "passwd", "authorization", "cookie", "set_cookie",
          "private_key", "credential", "credentials", "signature", "sig"})
        if (name == known) return true;
    return false;
}

// Every labelled credential, however short. The transcript's redactor
// asks a weak name's value to prove itself, which is right for prose and
// wrong here: `token=abc123` in a log is a token. Names that describe a
// credential rather than holding one (`token_count=42`) aren't in the
// list, so they still read.
inline std::string scrub_labelled(std::string text) {
    std::string out;
    std::size_t i = 0;
    const auto word = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' ||
               c == '-';
    };
    while (i < text.size()) {
        const bool boundary =
            i == 0 || (!word(text[i - 1]) && text[i - 1] != '.');
        if (!boundary ||
            !(std::isalpha(static_cast<unsigned char>(text[i])) ||
              text[i] == '_')) {
            out.push_back(text[i++]);
            continue;
        }
        std::size_t j = i;
        while (j < text.size() && word(text[j])) ++j;
        const std::string name = lowered(std::string_view(text).substr(i, j - i));
        std::size_t k = j;
        if (k < text.size() && (text[k] == '"' || text[k] == '\'')) ++k;
        while (k < text.size() && (text[k] == ' ' || text[k] == '\t')) ++k;
        if (!credential_name(name) || k >= text.size() ||
            (text[k] != '=' && text[k] != ':')) {
            out.append(text, i, j - i);
            i = j;
            continue;
        }
        ++k;
        while (k < text.size() && (text[k] == ' ' || text[k] == '\t')) ++k;
        if (k < text.size() && (text[k] == '"' || text[k] == '\'')) ++k;
        std::size_t end = k;
        if (name == "cookie" || name == "set_cookie") {
            // A cookie header is credentials all the way to the newline.
            while (end < text.size() && text[end] != '\n') ++end;
        } else {
            // `Authorization: Bearer <value>` keeps its scheme word, so
            // the line still says what kind of header it was.
            for (const std::string_view scheme : {"bearer ", "basic ", "token "})
                if (lowered(std::string_view(text).substr(k, scheme.size())) ==
                    scheme) {
                    out.append(text, i, k + scheme.size() - i);
                    i = k + scheme.size();
                    k = i;
                    end = k;
                    break;
                }
            while (end < text.size() &&
                   std::string_view(" \t\r\n\"',;)]}&").find(text[end]) ==
                       std::string_view::npos)
                ++end;
        }
        if (end == k) {
            // Nothing after the label (or its scheme, already written).
            if (i < j) out.append(text, i, j - i);
            i = std::max(i, j);
            continue;
        }
        out.append(text, i, k - i);
        out += hanabi::redact::mask();
        i = end;
    }
    return out;
}

// The whole scrub, in the order that matters: homes, then labelled
// credentials, then the transcript's scanner for the shapes a label
// doesn't announce (key prefixes, JWTs, PEM blocks, signed addresses),
// then addresses.
inline std::string scrub(const std::string& text, const std::string& home) {
    return hanabi::redact::detail::mask_addresses(hanabi::redact::redact_secrets(
        scrub_labelled(scrub_homes(text, home))));
}

// -- Collection ------------------------------------------------------------

struct LogTail {
    std::string name;
    bool present = false;
    bool truncated = false;
    std::vector<std::string> lines;  // scrubbed, oldest first
};

struct Collection {
    std::string collected_at;
    std::vector<LogTail> files;
};

inline std::string cut_line(std::string line) {
    if (line.size() <= kLogLineBytes) return line;
    std::size_t cut = kLogLineBytes;
    while (cut > 0 &&
           (static_cast<unsigned char>(line[cut]) & 0xC0) == 0x80)
        --cut;
    return line.substr(0, cut) + " \xe2\x80\xa6[line truncated]";
}

inline LogTail read_tail(const fs::path& path, const std::string& home) {
    LogTail out;
    out.name = path.filename().string();
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) return out;
    out.present = true;
    in.seekg(0, std::ios::end);
    const auto size = static_cast<std::streamoff>(in.tellg());
    std::streamoff from = 0;
    if (size > static_cast<std::streamoff>(kLogTailBytes)) {
        from = size - static_cast<std::streamoff>(kLogTailBytes);
        out.truncated = true;
    }
    in.seekg(from);
    std::string bytes(static_cast<std::size_t>(std::max<std::streamoff>(
                          0, size - from)),
                      '\0');
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<std::size_t>(in.gcount()));
    // A tail that started mid-line would show half a sentence as if it
    // were a whole one.
    if (from > 0) {
        const std::size_t nl = bytes.find('\n');
        bytes = nl == std::string::npos ? std::string() : bytes.substr(nl + 1);
    }
    // One scrub over the whole tail, not a line at a time: a private-key
    // block spans lines, and splitting first would leave its body behind.
    const std::string clean = scrub(bytes, home);
    std::size_t at = 0;
    while (at < clean.size()) {
        const std::size_t nl = clean.find('\n', at);
        const std::size_t end = nl == std::string::npos ? clean.size() : nl;
        std::string line = clean.substr(at, end - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) out.lines.push_back(cut_line(std::move(line)));
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    if (out.lines.size() > kLogTailLines) {
        out.truncated = true;
        out.lines.erase(out.lines.begin(),
                        out.lines.begin() +
                            static_cast<std::ptrdiff_t>(out.lines.size() -
                                                        kLogTailLines));
    }
    return out;
}

inline Collection collect(const fs::path& dir, const std::string& home) {
    Collection out;
    out.collected_at = now_stamp();
    // The app's own log, then the helper's. The helper's log says whether
    // a service even started, which is half of most "nothing loaded"
    // reports, and it was already sitting in the same directory.
    out.files.push_back(read_tail(dir / "hanabi.log", home));
    out.files.push_back(read_tail(dir / "butterfly.log", home));
    return out;
}

inline std::string summary_of(const LogTail& log) {
    if (!log.present) return log.name + ": no file yet";
    if (log.lines.empty()) return log.name + ": empty";
    if (log.lines.size() == 1 && !log.truncated) return log.name + ": 1 line";
    return log.name + ": " + std::to_string(log.lines.size()) +
           (log.truncated ? " most recent lines" : " lines");
}

// The lines a sheet can show in the room it has: the most recent warnings
// and errors where there are any, because those are why somebody opened
// it, and otherwise the tail as it stands.
inline std::vector<std::string> preview_lines(const Collection& c,
                                              std::size_t most = 8) {
    std::vector<std::string> loud;
    for (const auto& f : c.files)
        for (const auto& line : f.lines)
            if (line.find("[ERROR]") != std::string::npos ||
                line.find("[WARN]") != std::string::npos)
                loud.push_back(line);
    if (loud.empty() && !c.files.empty()) loud = c.files.front().lines;
    if (loud.size() > most)
        loud.erase(loud.begin(),
                   loud.begin() + static_cast<std::ptrdiff_t>(loud.size() - most));
    return loud;
}

// -- The draft -------------------------------------------------------------

inline std::string compose_draft(const std::string& described,
                                 const std::string& os, const Collection& c,
                                 const std::string& home = "") {
    // The reader's own words get the same scrub as the logs. Somebody
    // describing a failure pastes the line that failed, and the draft
    // shouldn't be safer in one half than the other.
    const std::string issue = scrub(described, home);
    std::string out =
        "Triage a Hanabi issue. Read the logs below first, then tell me "
        "what most likely happened.\n\nWhat I saw: " +
        (issue.empty() ? std::string("(not described)") : issue) +
        "\n\nHow to work on this:\n"
        "- Investigate only. Ask me before fixing anything, and ask me "
        "before filing or posting anything anywhere.\n"
        "- Cite the exact log lines your answer rests on. If the logs "
        "don't prove a cause, say what doesn't fit and name the cheapest "
        "check that would settle it.\n"
        "- Hanabi's source is public at "
        "https://github.com/gabeochoa/hanabi, so you can read the code "
        "that wrote these lines. If you can't reach it, say so rather "
        "than guessing at what it does.\n"
        "- The logs were scrubbed before this draft was made, so home "
        "paths read as `~` and credentials are masked. Don't ask me to "
        "paste a secret or an unscrubbed log.\n\nHanabi " +
        std::string(kVersion) + (os.empty() ? "" : " on " + os) +
        ". Logs collected on this Mac at " + c.collected_at +
        "; nothing has been sent, filed or posted.\n";
    for (const auto& f : c.files) {
        out += "\n### " + summary_of(f) + "\n\n";
        if (f.lines.empty()) {
            out += f.present ? "The file holds nothing.\n"
                             : "Hanabi hasn't written this log yet.\n";
            continue;
        }
        out += "````\n";
        for (const auto& line : f.lines) {
            std::string safe = line;
            replace_all(safe, "````", "` ` ` `");
            out += safe + "\n";
        }
        out += "````\n";
    }
    return out;
}

// -- Local feedback --------------------------------------------------------

struct Feedback {
    std::string at, kind, subject, expected, actual, workaround;
};

inline fs::path feedback_path(const fs::path& dir) {
    return dir / "feedback.jsonl";
}

// Appends one structured report to the local list. The fields go through
// the same scrub as a log, because people paste log lines into "actual"
// and the list shouldn't become the one place a token survives.
inline bool record_feedback(const fs::path& dir, const std::string& home,
                            Feedback f) {
    if (dir.empty()) return false;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return false;
    if (f.at.empty()) f.at = now_stamp();
    nlohmann::json j;
    j["at"] = f.at;
    j["kind"] = f.kind;
    j["subject"] = scrub(f.subject, home);
    j["expected"] = scrub(f.expected, home);
    j["actual"] = scrub(f.actual, home);
    j["workaround"] = scrub(f.workaround, home);
    const fs::path path = feedback_path(dir);
    std::ofstream out(path, std::ios::app);
    if (!out.good()) return false;
    out << j.dump() << "\n";
    out.flush();
    ::chmod(path.string().c_str(), 0600);
    return out.good();
}

inline std::vector<Feedback> read_feedback(const fs::path& dir) {
    std::vector<Feedback> out;
    std::ifstream in(feedback_path(dir));
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        // A torn last line shouldn't hide the reports before it.
        const auto j = nlohmann::json::parse(line, nullptr, false);
        if (!j.is_object()) continue;
        Feedback f;
        f.at = j.value("at", "");
        f.kind = j.value("kind", "");
        f.subject = j.value("subject", "");
        f.expected = j.value("expected", "");
        f.actual = j.value("actual", "");
        f.workaround = j.value("workaround", "");
        out.push_back(std::move(f));
    }
    return out;
}

// -- The command line ------------------------------------------------------
//
// `hanabi triage` and `hanabi feedback`, for an app that won't open and
// for a report somebody wants to write down without filing it. Triage
// prints the same draft the sheet composes; it doesn't launch an agent,
// because this client has no agent of its own to launch -- a configured
// backend holds those, and the draft is what you hand one.

inline std::string flag_value(const std::vector<std::string>& args,
                              std::string_view flag) {
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == flag && i + 1 < args.size()) return args[i + 1];
        if (args[i].rfind(std::string(flag) + "=", 0) == 0)
            return args[i].substr(flag.size() + 1);
    }
    return {};
}

inline int cli(const std::vector<std::string>& args, const std::string& os,
               const fs::path& dir, const std::string& home) {
    if (args.empty()) return 2;
    if (args[0] == "triage") {
        std::fputs(compose_draft(flag_value(args, "--issue"), os,
                                 collect(dir, home), home)
                       .c_str(),
                   stdout);
        return 0;
    }
    if (args[0] != "feedback") return 2;
    if (args.size() > 1 && args[1] == "list") {
        const auto all = read_feedback(dir);
        const bool json =
            std::find(args.begin(), args.end(), "--json") != args.end();
        if (json) {
            nlohmann::json out = nlohmann::json::array();
            for (const auto& f : all)
                out.push_back({{"at", f.at},
                               {"kind", f.kind},
                               {"subject", f.subject},
                               {"expected", f.expected},
                               {"actual", f.actual},
                               {"workaround", f.workaround}});
            std::printf("%s\n", out.dump(2).c_str());
            return 0;
        }
        if (all.empty()) {
            std::printf("No feedback kept on this Mac yet.\n");
            return 0;
        }
        for (const auto& f : all) {
            std::printf("%s  %s  %s\n  expected: %s\n  actual:   %s\n",
                        f.at.c_str(), f.kind.c_str(), f.subject.c_str(),
                        f.expected.c_str(), f.actual.c_str());
            if (!f.workaround.empty())
                std::printf("  workaround: %s\n", f.workaround.c_str());
        }
        return 0;
    }
    Feedback f;
    f.kind = flag_value(args, "--kind");
    f.subject = flag_value(args, "--subject");
    f.expected = flag_value(args, "--expected");
    f.actual = flag_value(args, "--actual");
    f.workaround = flag_value(args, "--workaround");
    if (f.kind.empty()) f.kind = "bug";
    if ((f.kind != "bug" && f.kind != "idea") || f.subject.empty() ||
        f.expected.empty() || f.actual.empty()) {
        std::fprintf(stderr,
                     "usage: hanabi feedback --kind bug|idea --subject <line> "
                     "--expected <what should happen> --actual <what did> "
                     "[--workaround <what you did instead>]\n"
                     "       hanabi feedback list [--json]\n"
                     "       hanabi triage [--issue <what you saw>]\n");
        return 2;
    }
    if (!record_feedback(dir, home, f)) {
        std::fprintf(stderr, "hanabi: couldn't keep that feedback locally\n");
        return 1;
    }
    std::printf("Kept locally, nothing sent. `hanabi feedback list` shows "
                "what's here.\n");
    return 0;
}

}  // namespace hanabi::triage
