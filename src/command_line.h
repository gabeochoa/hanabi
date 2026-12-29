#pragma once

// `hanabi app [path]` and `hanabi doctor`, answered by the app binary
// itself before a window is sized. The thread commands live in
// thread_commands.h, because they need a backend client and these
// two deliberately don't.
//
// The running app listens on a private socket in the state directory, the
// way Butterfly does. That choice matters more than it looks: a URL scheme
// would route to whichever copy LaunchServices registered last, and any
// web page could offer the link. A socket under the person's own home,
// mode 0600, reaches exactly the app running for that home and nobody
// else can ask it anything.
//
// Hanabi has no project model and its create wire carries no working
// directory, so opening a path doesn't pretend to register one. It opens
// a new thread whose draft names the path, ready to type after, and it
// sends nothing. A backend that grows a directory field can take the same
// request further without the command changing.
//
// Doctor is deliberately timid, because everything it looks at is
// somebody's only copy. It names what's wrong, it fixes only what it can
// prove is unreadable, and it copies a file into a dated backup folder
// before it edits that file. A whole settings file that won't parse stays
// exactly as it is: replacing it with defaults would be a tidy way to
// lose every choice in it.

#include "command_shim.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "../vendor/nlohmann/json.hpp"

extern char** environ;

namespace hanabi::command {

// ---- the control socket ---------------------------------------------------

inline std::optional<std::string> send_request(const Locations& loc,
                                               const std::string& line) {
    const std::string path = loc.socket.string();
    sockaddr_un address{};
    if (path.size() >= sizeof(address.sun_path)) return std::nullopt;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return std::nullopt;
    const timeval timeout{2, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address),
                  sizeof(address)) != 0) {
        ::close(fd);
        return std::nullopt;
    }
    const std::string wire = line + "\n";
    if (::send(fd, wire.data(), wire.size(), 0) < 0) {
        ::close(fd);
        return std::nullopt;
    }
    std::string answer;
    char buf[512];
    while (const ssize_t got = ::recv(fd, buf, sizeof(buf) - 1, 0)) {
        if (got < 0) break;
        answer.append(buf, static_cast<std::size_t>(got));
        if (answer.find('\n') != std::string::npos) break;
    }
    ::close(fd);
    if (const std::size_t end = answer.find('\n'); end != std::string::npos)
        answer.erase(end);
    return answer.empty() ? std::nullopt : std::optional(answer);
}

inline bool app_running(const Locations& loc) {
    const auto answer = send_request(loc, "ping");
    return answer.has_value() && *answer == "ok";
}

struct Control {
    std::mutex mu;
    std::deque<std::string> pending;
    bool listening = false;
    int fd = -1;
    fs::path socket;
    std::chrono::steady_clock::time_point tried{};
};

inline Control& control_state() {
    static Control state;
    return state;
}

inline void serve_control(int listener) {
    for (;;) {
        const int fd = ::accept(listener, nullptr, nullptr);
        if (fd < 0) return;
        const timeval timeout{2, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        std::string line;
        char buf[1024];
        while (line.size() < 8192) {
            const ssize_t got = ::recv(fd, buf, sizeof(buf), 0);
            if (got <= 0) break;
            line.append(buf, static_cast<std::size_t>(got));
            if (line.find('\n') != std::string::npos) break;
        }
        if (const std::size_t end = line.find('\n'); end != std::string::npos)
            line.erase(end);
        std::string answer = "error unknown request";
        if (line == "ping") {
            answer = "ok";
        } else if (line.rfind("open ", 0) == 0) {
            const fs::path path = line.substr(5);
            std::error_code ec;
            // The command already checked, and the app checks again: the
            // socket is a door, so what comes through it gets verified on
            // this side rather than trusted from the other.
            if (path.is_absolute() && fs::exists(path, ec)) {
                Control& state = control_state();
                std::lock_guard<std::mutex> lock(state.mu);
                state.pending.push_back(path.string());
                answer = "ok";
            } else {
                answer = "error that path doesn't exist";
            }
        }
        answer += "\n";
        (void)::send(fd, answer.data(), answer.size(), 0);
        ::close(fd);
    }
}

// Start listening, once. Called from the frame loop, where it costs a bool
// after the first success; a second copy of the app for the same home finds
// the socket answering and leaves it alone, then tries again in a while in
// case the first copy quit.
inline void control_install(const Locations& loc) {
    Control& state = control_state();
    if (state.listening) return;
    const auto now = std::chrono::steady_clock::now();
    if (state.tried.time_since_epoch().count() != 0 &&
        now - state.tried < std::chrono::seconds(5))
        return;
    state.tried = now;
    if (loc.home.empty()) return;
    const std::string path = loc.socket.string();
    sockaddr_un address{};
    if (path.size() >= sizeof(address.sun_path)) return;
    std::error_code ec;
    if (fs::exists(loc.socket, ec)) {
        if (app_running(loc)) return;  // another copy owns it
        if (!fs::is_socket(loc.socket, ec)) return;  // not ours to remove
        fs::remove(loc.socket, ec);    // a crash left it behind
    }
    fs::create_directories(loc.socket.parent_path(), ec);
    ::chmod(loc.socket.parent_path().c_str(), 0700);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::listen(fd, 4) != 0) {
        ::close(fd);
        return;
    }
    ::chmod(path.c_str(), 0600);
    state.listening = true;
    state.fd = fd;
    state.socket = loc.socket;
    std::thread(serve_control, fd).detach();
}

inline void control_install() {
    Control& state = control_state();
    if (state.listening) return;
    if (state.tried.time_since_epoch().count() != 0 &&
        std::chrono::steady_clock::now() - state.tried <
            std::chrono::seconds(5))
        return;
    control_install(locations_from_env());
}

inline std::optional<std::string> take_open_path() {
    Control& state = control_state();
    std::lock_guard<std::mutex> lock(state.mu);
    if (state.pending.empty()) return std::nullopt;
    std::string path = std::move(state.pending.front());
    state.pending.pop_front();
    return path;
}

inline void control_shutdown() {
    Control& state = control_state();
    if (!state.listening) return;
    std::error_code ec;
    fs::remove(state.socket, ec);
    state.listening = false;
}

// What a new thread starts with. The path is the point, and the trailing
// space after the colon is where the person keeps typing.
inline std::string draft_for_path(const fs::path& path) {
    std::error_code ec;
    return (fs::is_directory(path, ec) ? "Work in " : "Work on ") +
           path.string() + ": ";
}

// ---- doctor ---------------------------------------------------------------

struct Finding {
    std::string where;
    std::string message;
    bool fixable = false;
    bool fixed = false;
};

struct DoctorReport {
    std::vector<Finding> findings;
    std::vector<std::string> notes;
    fs::path backup_dir;
    bool running = false;
};

inline std::string json_kind(const nlohmann::json& value) {
    if (value.is_boolean()) return "a yes/no";
    if (value.is_string()) return "a string";
    if (value.is_number()) return "a number";
    if (value.is_array()) return "a list";
    if (value.is_object()) return "an object";
    return "empty";
}

inline bool same_kind(const nlohmann::json& value,
                      const nlohmann::json& expected) {
    if (expected.is_number()) return value.is_number();
    return value.type() == expected.type();
}

// A JSON file, or the reason it isn't one. The parser's own message never
// reaches the report: it quotes the bytes it choked on, and two of these
// files can hold credentials.
inline std::optional<nlohmann::json> read_json_object(const fs::path& path,
                                                       std::string& problem) {
    std::error_code ec;
    if (!fs::exists(path, ec)) return std::nullopt;
    if (!fs::is_regular_file(path, ec)) {
        problem = "it isn't a file";
        return std::nullopt;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        problem = "it can't be read";
        return std::nullopt;
    }
    const nlohmann::json parsed = nlohmann::json::parse(in, nullptr, false);
    if (parsed.is_discarded()) {
        problem = "it isn't valid JSON";
        return std::nullopt;
    }
    if (!parsed.is_object()) {
        problem = "it holds " + json_kind(parsed) + ", not an object";
        return std::nullopt;
    }
    return parsed;
}

inline fs::path make_backup_dir(const Locations& loc, DoctorReport& report) {
    if (!report.backup_dir.empty()) return report.backup_dir;
    char stamp[32] = {};
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
    fs::path dir = loc.settings.parent_path() / "doctor-backups" /
                   (std::string(stamp) + "-" + std::to_string(::getpid()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return {};
    ::chmod(dir.c_str(), 0700);
    report.backup_dir = dir;
    return dir;
}

inline bool back_up(const Locations& loc, DoctorReport& report,
                    const fs::path& file, const std::string& as) {
    const fs::path dir = make_backup_dir(loc, report);
    if (dir.empty()) return false;
    std::error_code ec;
    fs::copy_file(file, dir / as, fs::copy_options::overwrite_existing, ec);
    return !ec;
}

// `defaults` is a fresh Settings, serialised by the app's own writer, so
// the type of every setting comes from the code that writes it rather
// than a table somebody has to remember to update. The writer omits a few
// empty choices; those get their kinds here, and anything doctor doesn't
// recognise at all is left alone, because a newer build may have written
// it.
inline DoctorReport doctor(const Locations& loc, const std::string& defaults,
                           bool fix, const fs::path& executable = {}) {
    DoctorReport report;
    report.running = app_running(loc);
    std::error_code ec;

    // Settings: one finding a setting, so the report names the choice that
    // broke instead of shrugging at the file. One wrong kind is enough for
    // the loader to stop partway through, which is why this is worth a
    // command at all.
    {
        std::string problem;
        const auto held = read_json_object(loc.settings, problem);
        if (!problem.empty()) {
            report.findings.push_back(
                {"settings", loc.settings.string() + ": " + problem +
                                 ". Doctor won't replace it; the choices "
                                 "in it are only in there."});
        } else if (held.has_value()) {
            nlohmann::json expected =
                nlohmann::json::parse(defaults, nullptr, false);
            if (!expected.is_object()) expected = nlohmann::json::object();
            const nlohmann::json optional = {
                {"tab_layout", nlohmann::json::object()},
                {"workspaces_json", ""}, {"backend_endpoint", ""},
                {"web_panel", ""}, {"keybindings", nlohmann::json::array()},
                {"pane_zoom_path", ""},
                {"notifications_before_quiet", nlohmann::json::object()},
                {"account_autocompact", 0}, {"native_diff_companion", false},
                {"companions_json", ""}, {"store_urls", nlohmann::json::array()},
                {"plugin_installs_json", ""}, {"plugin_storage_json", ""},
                {"transcript_width_choice", ""}};
            for (const auto& [key, value] : optional.items())
                if (!expected.contains(key)) expected[key] = value;
            std::vector<std::string> unreadable;
            for (const auto& [key, value] : held->items()) {
                if (!expected.contains(key)) continue;  // a newer build's
                if (same_kind(value, expected[key])) continue;
                unreadable.push_back(key);
                report.findings.push_back(
                    {"settings",
                     key + " is " + json_kind(value) + ", not " +
                         json_kind(expected[key]) +
                         " -- the app can't read this setting",
                     true});
            }
            if (fix && !unreadable.empty()) {
                if (report.running) {
                    report.notes.push_back(
                        "Hanabi is running, so settings stayed as they are: "
                        "the app would write its own copy back over a fix. "
                        "Quit it and run this again.");
                } else if (!back_up(loc, report, loc.settings,
                                    "settings.json")) {
                    report.notes.push_back(
                        "The backup couldn't be written, so nothing changed.");
                } else {
                    nlohmann::json cleaned = *held;
                    for (const std::string& key : unreadable)
                        cleaned.erase(key);
                    const fs::path tmp =
                        loc.settings.string() + ".doctor-tmp";
                    bool written = false;
                    {
                        std::ofstream out(tmp, std::ios::binary |
                                                   std::ios::trunc);
                        out << cleaned.dump(2) << "\n";
                        out.flush();
                        written = static_cast<bool>(out);
                    }
                    struct stat st {};
                    if (::stat(loc.settings.c_str(), &st) == 0)
                        ::chmod(tmp.c_str(), st.st_mode & 0777);
                    if (written) {
                        fs::rename(tmp, loc.settings, ec);
                        written = !ec;
                    }
                    if (!written) {
                        fs::remove(tmp, ec);
                        report.notes.push_back(
                            "Settings couldn't be rewritten; the backup is "
                            "still in " + report.backup_dir.string() + ".");
                    } else {
                        for (Finding& finding : report.findings)
                            if (finding.where == "settings" && finding.fixable)
                                finding.fixed = true;
                        report.notes.push_back(
                            "Removed only the unreadable settings, so their "
                            "defaults apply. Everything else, including "
                            "settings this build doesn't know, stayed.");
                    }
                }
            }
        }
    }

    // Files that can hold credentials get named and left alone. Permissions
    // are the exception, because tightening them loses nothing, and a
    // backup would only mean a second copy of a token.
    for (const auto& [where, path] :
         {std::pair<std::string, fs::path>{"config", loc.config},
          {"token", loc.token}}) {
        std::string problem;
        (void)read_json_object(path, problem);
        if (!problem.empty())
            report.findings.push_back(
                {where, path.string() + ": " + problem +
                            ". Doctor won't edit a file that can hold "
                            "credentials."});
    }
    if (struct stat st {}; ::stat(loc.token.c_str(), &st) == 0 &&
                           (st.st_mode & 0077) != 0) {
        char mode[16] = {};
        std::snprintf(mode, sizeof(mode), "%04o",
                      static_cast<unsigned>(st.st_mode & 0777));
        Finding finding{"token", loc.token.string() +
                                     " can be read by other people on "
                                     "this Mac (" + mode + ")",
                        true};
        if (fix) finding.fixed = ::chmod(loc.token.c_str(), 0600) == 0;
        report.findings.push_back(std::move(finding));
    }
    if (fs::is_directory(loc.providers, ec)) {
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(loc.providers, ec))
            if (entry.path().extension() == ".json")
                files.push_back(entry.path());
        std::sort(files.begin(), files.end());
        for (const fs::path& file : files) {
            std::string problem;
            (void)read_json_object(file, problem);
            if (!problem.empty())
                report.findings.push_back(
                    {"providers", file.string() + ": " + problem});
        }
    }

    // A socket nobody answers is what a crash leaves, and removing the
    // socket file itself can't lose anything. A regular file at that path
    // is somebody else's, so it stays and gets named.
    if (!report.running && fs::exists(loc.socket, ec)) {
        const bool socket = fs::is_socket(loc.socket, ec);
        Finding finding{
            "app",
            socket ? "a control socket is left over from an app that isn't "
                     "running"
                   : loc.socket.string() +
                         " sits where the control socket goes, and it "
                         "isn't a socket",
            socket};
        if (fix && socket) {
            fs::remove(loc.socket, ec);
            finding.fixed = !ec;
        }
        report.findings.push_back(std::move(finding));
    }

    const ShimStatus shim = shim_status(loc);
    if (shim.state == ShimState::Managed && !shim.target_exists) {
        Finding finding{"command",
                        loc.shim.string() + " points at " +
                            shim.target.string() + ", which isn't there",
                        !executable.empty()};
        if (fix && finding.fixable &&
            back_up(loc, report, loc.shim, loc.name + "-shim"))
            finding.fixed = install_shim(loc, executable).error.empty();
        report.findings.push_back(std::move(finding));
    } else if (shim.state == ShimState::Foreign) {
        report.notes.push_back(loc.shim.string() +
                               " exists and isn't Hanabi's, so doctor left "
                               "it alone.");
    }
    return report;
}

// ---- the commands ---------------------------------------------------------

inline void print_usage(const Locations& loc) {
    std::printf(
        "Hanabi's command line, from the app itself.\n\n"
        "  %s app [path]          open a folder or file in Hanabi\n"
        "  %s doctor [--dry-run]  check local data and change nothing\n"
        "  %s doctor --fix        repair what doctor can prove is broken,\n"
        "                         backing up every file it edits first\n"
        "  %s thread list|start|send|show|configure ...\n"
        "                         threads as JSON; show --wait exits 0 done,\n"
        "                         1 failed, 2 when a person is needed\n"
        "  %s usage <thread>      that thread's lifetime tokens, as JSON\n"
        "  %s --version\n\n"
        "Opening a path starts a new thread whose draft names it. Nothing\n"
        "is sent, and Hanabi starts first if it isn't running. Settings >\n"
        "General installs or removes this command.\n",
        loc.name.c_str(), loc.name.c_str(), loc.name.c_str(), loc.name.c_str(),
        loc.name.c_str(), loc.name.c_str());
}

inline bool start_app(const fs::path& executable) {
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&actions);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
    // The app outlives the terminal that asked for it, so it holds none of
    // that terminal's file descriptors.
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    const std::string exe = executable.string();
    char* argv[] = {const_cast<char*>(exe.c_str()), nullptr};
    pid_t pid = 0;
    const int rc = ::posix_spawn(&pid, exe.c_str(), &actions, &attr, argv,
                                 environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    return rc == 0;
}

inline int run_app_command(const Locations& loc,
                           const std::vector<std::string>& args,
                           const fs::path& executable) {
    if (args.size() > 1) {
        std::fprintf(stderr, "%s app takes one path.\n", loc.name.c_str());
        return 2;
    }
    std::error_code ec;
    const fs::path asked = args.empty() ? fs::current_path(ec)
                                        : fs::path(args[0]);
    const fs::path path = fs::canonical(asked, ec);
    if (ec || !fs::exists(path, ec)) {
        std::fprintf(stderr, "%s app: %s doesn't exist.\n", loc.name.c_str(),
                     asked.string().c_str());
        return 1;
    }
    if (path.string().find('\n') != std::string::npos) {
        std::fprintf(stderr, "%s app: that path holds a newline.\n",
                     loc.name.c_str());
        return 1;
    }
    bool started = false;
    if (!app_running(loc)) {
        if (executable.empty() || !start_app(executable)) {
            std::fprintf(stderr, "%s app: Hanabi isn't running and couldn't "
                                 "be started.\n", loc.name.c_str());
            return 1;
        }
        started = true;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!app_running(loc) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (!app_running(loc)) {
            std::fprintf(stderr, "%s app: Hanabi started, but it didn't "
                                 "answer in time.\n", loc.name.c_str());
            return 1;
        }
    }
    const auto answer = send_request(loc, "open " + path.string());
    if (!answer.has_value() || *answer != "ok") {
        std::fprintf(stderr, "%s app: Hanabi refused that path.\n",
                     loc.name.c_str());
        return 1;
    }
    std::printf("%s %s in Hanabi.\n", started ? "Started Hanabi and opened"
                                              : "Opened",
                path.string().c_str());
    return 0;
}

inline int run_doctor_command(const Locations& loc,
                              const std::vector<std::string>& args,
                              const std::string& defaults,
                              const fs::path& executable) {
    bool fix = false;
    for (const std::string& arg : args) {
        if (arg == "--fix") {
            // A dry run asked for anywhere wins. Somebody who typed both
            // meant to be careful, and careful is the reading that can't
            // cost them anything.
            if (std::find(args.begin(), args.end(), "--dry-run") == args.end())
                fix = true;
        } else if (arg != "--dry-run") {
            std::fprintf(stderr, "%s doctor doesn't know %s.\n",
                         loc.name.c_str(), arg.c_str());
            return 2;
        }
    }
    const DoctorReport report = doctor(loc, defaults, fix, executable);
    std::printf("Hanabi doctor%s\n",
                fix ? "" : " (dry run -- nothing changed)");
    if (report.findings.empty()) {
        std::printf("  Local data looks fine.\n");
    }
    for (const Finding& finding : report.findings)
        std::printf("  %s%s: %s\n", finding.where.c_str(),
                    finding.fixed ? " (fixed)" : "", finding.message.c_str());
    for (const std::string& note : report.notes)
        std::printf("  %s\n", note.c_str());
    if (!report.backup_dir.empty())
        std::printf("  Backup: %s\n", report.backup_dir.string().c_str());
    const std::size_t remaining = static_cast<std::size_t>(std::count_if(
        report.findings.begin(), report.findings.end(),
        [](const Finding& f) { return !f.fixed; }));
    if (!fix && remaining > 0) {
        const std::size_t fixable = static_cast<std::size_t>(std::count_if(
            report.findings.begin(), report.findings.end(),
            [](const Finding& f) { return f.fixable; }));
        std::printf("  `%s doctor --fix` would repair %zu of %zu, backing up "
                    "every file it edits first.\n",
                    loc.name.c_str(), fixable, remaining);
    }
    return remaining == 0 ? 0 : 1;
}

// The command line, if the first argument names one. Everything starting
// with a dash that isn't help belongs to the app's own launch flags, and
// no argument at all is the app.
inline std::optional<int> run_command(const std::vector<std::string>& args,
                                      const std::string& defaults) {
    if (args.empty()) return std::nullopt;
    const Locations loc = locations_from_env();
    const std::vector<std::string> rest(args.begin() + 1, args.end());
    if (args[0] == "--help" || args[0] == "-h" || args[0] == "help") {
        print_usage(loc);
        return 0;
    }
    if (args[0] == "app")
        return run_app_command(loc, rest, executable_path());
    if (args[0] == "doctor")
        return run_doctor_command(loc, rest, defaults, executable_path());
    if (!args[0].empty() && args[0][0] == '-') return std::nullopt;
    std::fprintf(stderr, "%s doesn't know '%s'. Try `%s --help`.\n",
                 loc.name.c_str(), args[0].c_str(), loc.name.c_str());
    return 2;
}

}  // namespace hanabi::command
