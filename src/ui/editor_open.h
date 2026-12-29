#pragma once

// Handing a local file to the editor the reader actually uses.
//
// Hanabi doesn't edit code, so the honest escape hatch is a good one:
// the editors this Mac really has, one of them remembered as the
// favourite, and the file opened at the line the conversation last
// changed rather than at the top. Detection asks the system where an
// app lives by its bundle id -- an editor in a folder of the reader's
// own still counts -- and looks for the terminal editors on the path
// a shell would use, plus the usual places a GUI launch doesn't carry.
//
// Which files qualify is the whole safety story. A conversation may
// have run anywhere, and an absolute path that happens to exist here
// can be a different checkout that shares the name. So a file only
// gets the button when it's on this disk AND still carries the change
// the thread last made to it. The match also says where that change
// sits, which is the line the editor receives. A remote file simply
// doesn't qualify; opening one where it lives needs a route the
// backend doesn't offer yet, and guessing isn't a substitute.
//
// Line support varies, and the catalog doesn't pretend otherwise.
// Editors with a helper that takes a line get one, in that helper's
// own spelling. TextEdit and Nova have no such helper this code can
// rely on, so they open the file and the row says nothing about a
// line. HANABI_EDITOR_LOG names a file launch decisions append to
// instead of launching, which is how a script proves the handover
// without opening anyone's editor.

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>

// The AppKit half (native_extras.mm), declared here so this header
// stays linkable from a test that only exercises the plans.
extern "C" {
bool native_editor_app_path(const char* bundle_id, char* out, int cap);
bool native_editor_launch(const char* const* argv, int count);
bool native_editor_terminal(const char* command);
bool native_open_file_in_app(const char* app_path, const char* path);
bool native_reveal_file(const char* path);
}

namespace hanabi::editor {

// How one editor takes a file and a line. The names are the helper's
// spelling, because that's the only thing that differs.
enum class How {
    Goto,       // helper -g path:line
    Colon,      // helper path:line
    LineFlag,   // helper -l line path
    XcodeLine,  // xed --line line path
    PlusLine,   // helper +line path
    Terminal,   // editor +line path, in a terminal window
    TerminalColon,
    FileOnly,   // the app opens the file; no line reaches it
};

struct Known {
    std::string_view id;
    std::string_view label;
    std::string_view bundle_id;  // empty for a terminal editor
    std::string_view helper;     // inside the bundle, or a command name
    How how;
};

// Favourite order as well as display order: a code editor before a
// general one, and TextEdit last because every Mac has it.
inline constexpr std::array<Known, 13> kKnown{{
    {"vscode", "Visual Studio Code", "com.microsoft.VSCode",
     "Contents/Resources/app/bin/code", How::Goto},
    {"cursor", "Cursor", "com.todesktop.230313mzl4w4u92",
     "Contents/Resources/app/bin/cursor", How::Goto},
    {"zed", "Zed", "dev.zed.Zed", "Contents/MacOS/cli", How::Colon},
    {"sublime", "Sublime Text", "com.sublimetext.4",
     "Contents/SharedSupport/bin/subl", How::Colon},
    {"textmate", "TextMate", "com.macromates.TextMate",
     "Contents/Resources/mate", How::LineFlag},
    {"bbedit", "BBEdit", "com.barebones.bbedit",
     "Contents/Helpers/bbedit", How::PlusLine},
    {"xcode", "Xcode", "com.apple.dt.Xcode", "/usr/bin/xed", How::XcodeLine},
    {"nova", "Nova", "com.panic.Nova", "", How::FileOnly},
    {"nvim", "Neovim", "", "nvim", How::Terminal},
    {"vim", "Vim", "", "vim", How::Terminal},
    {"emacs", "Emacs", "", "emacs", How::Terminal},
    {"helix", "Helix", "", "hx", How::TerminalColon},
    {"textedit", "TextEdit", "com.apple.TextEdit", "", How::FileOnly},
}};

inline bool takes_a_line(How how) { return how != How::FileOnly; }

struct Editor {
    std::string id;
    std::string label;
    std::string app;     // bundle path, when it's an app
    std::string helper;  // absolute helper or command, when there is one
    How how = How::FileOnly;
};

inline bool executable(const std::string& path) {
    return !path.empty() && ::access(path.c_str(), X_OK) == 0;
}

// A command the way a shell would find it, with the folders a GUI
// launch's path usually misses added after the reader's own.
inline std::string on_path(std::string_view name) {
    std::vector<std::string> dirs;
    if (const char* path = std::getenv("PATH"); path != nullptr) {
        std::string rest(path);
        while (!rest.empty()) {
            const std::size_t colon = rest.find(':');
            dirs.push_back(rest.substr(0, colon));
            if (colon == std::string::npos) break;
            rest.erase(0, colon + 1);
        }
    }
    dirs.insert(dirs.end(), {"/opt/homebrew/bin", "/usr/local/bin", "/usr/bin"});
    if (const char* home = std::getenv("HOME"); home != nullptr && *home)
        dirs.push_back(std::string(home) + "/.local/bin");
    for (const std::string& dir : dirs) {
        if (dir.empty() || dir.front() != '/') continue;
        std::string candidate = dir + "/" + std::string(name);
        if (executable(candidate)) return candidate;
    }
    return {};
}

// The editors this Mac has, asked once. An app whose helper isn't
// where its bundle usually keeps it stays in the list and opens the
// file without a line, because losing the editor over a moved helper
// would be the worse answer. HANABI_TEST_EDITORS narrows the real
// answer to the ids a script names, so a script can say what it
// expects on a Mac that has more installed than the script knows.
inline const std::vector<Editor>& detected() {
    static const std::vector<Editor> editors = [] {
        std::string only;
        if (const char* v = std::getenv("HANABI_TEST_EDITORS"); v != nullptr)
            only = "," + std::string(v) + ",";
        std::vector<Editor> out;
        for (const Known& k : kKnown) {
            if (!only.empty() &&
                only.find("," + std::string(k.id) + ",") == std::string::npos)
                continue;
            Editor e{std::string(k.id), std::string(k.label), {}, {}, k.how};
            if (!k.bundle_id.empty()) {
                char buf[1024] = {};
                if (!native_editor_app_path(std::string(k.bundle_id).c_str(), buf,
                                            sizeof buf))
                    continue;
                e.app = buf;
                if (!k.helper.empty()) {
                    e.helper = k.helper.front() == '/'
                                   ? std::string(k.helper)
                                   : e.app + "/" + std::string(k.helper);
                    if (!executable(e.helper)) {
                        e.helper.clear();
                        e.how = How::FileOnly;
                    }
                }
            } else {
                e.helper = on_path(k.helper);
                if (e.helper.empty()) continue;
            }
            out.push_back(std::move(e));
        }
        return out;
    }();
    return editors;
}

// The remembered editor while this Mac still has it, else the first
// one it does have. A settings file from another Mac names an editor
// this one may not have, and that shouldn't strand the chord.
inline const Editor* favourite(const std::vector<Editor>& editors,
                               std::string_view remembered) {
    for (const Editor& e : editors)
        if (e.id == remembered) return &e;
    return editors.empty() ? nullptr : &editors.front();
}
inline const Editor* favourite(std::string_view remembered) {
    return favourite(detected(), remembered);
}

// One argument, safe inside a shell command whatever it holds. A path
// with a space or a quote in it is ordinary, not an edge case.
inline std::string shell_quoted(std::string_view in) {
    std::string out = "'";
    for (const char c : in) out += c == '\'' ? "'\\''" : std::string(1, c);
    return out + "'";
}

struct Plan {
    enum class Kind { Argv, Terminal, App };
    Kind kind = Kind::App;
    std::vector<std::string> argv;
    std::string command;  // Terminal only
    std::string app;      // App only
};

// What opening `path` at `line` in this editor comes to. Lines count
// from one, the way every editor counts them.
inline Plan plan_for(const Editor& e, const std::string& path, int line) {
    line = std::max(1, line);
    const std::string at = std::to_string(line);
    const std::string colon = path + ":" + at;
    switch (e.how) {
        case How::Goto:
            return {Plan::Kind::Argv, {e.helper, "-g", colon}, {}, {}};
        case How::Colon:
            return {Plan::Kind::Argv, {e.helper, colon}, {}, {}};
        case How::LineFlag:
            return {Plan::Kind::Argv, {e.helper, "-l", at, path}, {}, {}};
        case How::XcodeLine:
            return {Plan::Kind::Argv, {e.helper, "--line", at, path}, {}, {}};
        case How::PlusLine:
            return {Plan::Kind::Argv, {e.helper, "+" + at, path}, {}, {}};
        case How::Terminal:
        case How::TerminalColon: {
            Plan p{Plan::Kind::Terminal, {}, {}, {}};
            p.command = "exec " + shell_quoted(e.helper) + " " +
                        (e.how == How::Terminal
                             ? shell_quoted("+" + at) + " " + shell_quoted(path)
                             : shell_quoted(colon));
            return p;
        }
        case How::FileOnly:
            return {Plan::Kind::App, {}, {}, e.app};
    }
    return {Plan::Kind::App, {}, {}, e.app};
}

inline bool log_instead(const std::string& line) {
    const char* log = std::getenv("HANABI_EDITOR_LOG");
    if (log == nullptr || !*log) return false;
    if (std::FILE* f = std::fopen(log, "a")) {
        std::fprintf(f, "%s\n", line.c_str());
        std::fclose(f);
    }
    return true;
}

inline std::string describe(const Editor& e, const Plan& p,
                            const std::string& path, int line) {
    std::string out = e.id + " line=" + std::to_string(std::max(1, line)) +
                      " path=" + path + " ::";
    if (p.kind == Plan::Kind::Terminal) return out + " " + p.command;
    if (p.kind == Plan::Kind::App) return out + " app " + p.app;
    for (const std::string& a : p.argv) out += " " + a;
    return out;
}

// Open it. False means the system wouldn't take it, and the caller
// says so rather than leaving a press that did nothing.
inline bool open(const Editor& e, const std::string& path, int line) {
    const Plan p = plan_for(e, path, line);
    if (log_instead(describe(e, p, path, line))) return true;
    if (p.kind == Plan::Kind::Terminal)
        return native_editor_terminal(p.command.c_str());
    if (p.kind == Plan::Kind::App)
        return native_open_file_in_app(p.app.c_str(), path.c_str());
    std::vector<const char*> argv;
    for (const std::string& a : p.argv) argv.push_back(a.c_str());
    return native_editor_launch(argv.data(), static_cast<int>(argv.size()));
}

inline bool reveal(const std::string& path) {
    if (log_instead("finder path=" + path)) return true;
    return native_reveal_file(path.c_str());
}

// --- Which local file, and at which line -----------------------------------

inline std::string trimmed_newlines(std::string in) {
    const std::size_t first = in.find_first_not_of("\r\n");
    if (first == std::string::npos) return {};
    return in.substr(first, in.find_last_not_of("\r\n") - first + 1);
}

// The line `needle` starts on inside `text`, counting from one.
inline std::optional<int> line_of(const std::string& text,
                                  const std::string& needle) {
    if (needle.empty()) return std::nullopt;
    const std::size_t at = text.find(needle);
    if (at == std::string::npos) return std::nullopt;
    return 1 + static_cast<int>(
                   std::count(text.begin(), text.begin() + static_cast<long>(at), '\n'));
}

// A change is verified against the file as it stands: the new text is
// still there. A deletion leaves nothing to find, and "the old text
// isn't here" would pass for every file that never held it, so a
// deletion doesn't qualify on its own -- the caller walks back to an
// earlier change that left something behind.
inline std::optional<int> verified_line(const std::string& text,
                                        const std::string& new_text) {
    const std::string needle = trimmed_newlines(new_text);
    return needle.empty() ? std::nullopt : line_of(text, needle);
}

// The file on this disk, read once and bounded. A changed file big
// enough to matter here isn't one a reader is about to hand an editor
// a line in, and a frame shouldn't pay for it either way.
inline constexpr std::size_t kReadCap = 4 * 1024 * 1024;

// `changes` runs newest first; the first one the file still carries
// is the line, so a trailing deletion falls through to the change
// before it instead of losing the file.
inline std::optional<int> local_line(const std::string& path,
                                     const std::vector<std::string>& changes) {
    if (path.empty() || path.front() != '/') return std::nullopt;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return std::nullopt;
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::string text(kReadCap, '\0');
    in.read(text.data(), static_cast<std::streamsize>(kReadCap));
    text.resize(static_cast<std::size_t>(in.gcount()));
    for (const std::string& change : changes)
        if (const auto line = verified_line(text, change)) return line;
    return std::nullopt;
}

}  // namespace hanabi::editor
