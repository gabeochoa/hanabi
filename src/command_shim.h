#pragma once

// The command that ships with the app, and where its shim lives.
//
// There is no second program to download and nothing to keep in step: the
// app binary itself answers `app` and `doctor` before it opens a window
// (command_line.h), and the shim Settings installs is two lines of shell
// pointing back at that binary. A copy installed from a bundle therefore
// keeps working across updates, because it never named a version.
//
// The shim goes in ~/.local/bin, the one directory a person owns outright.
// /usr/local/bin would need an admin password for a two-line script, and a
// package manager's bin directory belongs to the package manager. macOS
// doesn't put ~/.local/bin on PATH by itself, so installing also appends
// one marked line to the shell profile -- appended, never rewritten, and
// only when the profile doesn't already mention the directory.

#include <branding.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace hanabi::command {

namespace fs = std::filesystem;

// Every path the command line is allowed to touch, resolved once. Tests
// build this by hand for a home they own; nothing below reads the
// environment again, which is what keeps a test out of a real PATH.
struct Locations {
    fs::path home;
    fs::path settings;   // the app's settings.json
    fs::path config;     // backend config.json
    fs::path token;      // token.json
    fs::path providers;  // Butterfly's providers directory
    fs::path socket;     // the running app's control socket
    fs::path bin_dir;
    fs::path shim;
    std::string name;      // the command's name
    std::string shell;     // $SHELL, as a path
    std::string path_env;  // $PATH, as this process inherited it
};

inline fs::path home_dir() {
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != 0)
        return home;
    if (const passwd* pw = getpwuid(getuid());
        pw != nullptr && pw->pw_dir != nullptr)
        return pw->pw_dir;
    return {};
}

// The layout under one home, before any environment override. The settings
// path mirrors what the files plugin resolves for the app, because the
// command runs before that plugin is up -- a dry run that created the app's
// folders on its way to promising it changed nothing would be a lie.
inline Locations locations_for(const fs::path& home, std::string shell = {},
                               std::string path_env = {}) {
    Locations loc;
    loc.home = home;
    loc.name = product_branding::kStorageName;
    loc.shell = std::move(shell);
    loc.path_env = std::move(path_env);
    const fs::path config_home = home / ".config" / loc.name;
#ifdef __APPLE__
    loc.settings = home / "Library" / "Application Support" / loc.name /
                   "settings.json";
#else
    loc.settings = config_home / "settings.json";
#endif
    loc.config = config_home / "config.json";
    loc.token = config_home / "token.json";
    loc.providers = config_home / "providers";
    // Beside Butterfly's socket, for the same reason it's there: a state
    // directory the person owns, and short enough for a socket path.
    loc.socket = home / ".local" / "state" / loc.name / "control.sock";
    loc.bin_dir = home / ".local" / "bin";
    loc.shim = loc.bin_dir / loc.name;
    return loc;
}

// The running process's locations, honouring the same overrides the app
// reads. A doctor that inspected the default config while the app was
// pointed somewhere else would be answering about another install.
inline Locations locations_from_env() {
    const char* shell = std::getenv("SHELL");
    const char* path = std::getenv("PATH");
    Locations loc = locations_for(home_dir(), shell ? shell : "",
                                  path ? path : "");
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME");
        xdg != nullptr && *xdg != 0) {
        loc.config = fs::path(xdg) / loc.name / "config.json";
        loc.token = fs::path(xdg) / loc.name / "token.json";
    }
    if (const char* p = std::getenv("HANABI_CONFIG"); p != nullptr && *p != 0)
        loc.config = p;
    if (const char* p = std::getenv("HANABI_TOKEN_FILE");
        p != nullptr && *p != 0)
        loc.token = p;
    if (const char* p = std::getenv("HANABI_PROVIDERS_DIR");
        p != nullptr && *p != 0)
        loc.providers = p;
    return loc;
}

// The binary a shim should point at: this one, with links resolved.
inline fs::path executable_path() {
    std::error_code ec;
#ifdef __APPLE__
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
    fs::path exe = fs::canonical(buf.c_str(), ec);
#elif defined(__linux__)
    fs::path exe = fs::canonical("/proc/self/exe", ec);
#else
    fs::path exe;
#endif
    return ec ? fs::path() : exe;
}

inline constexpr std::string_view kShimMarker = "# hanabi command shim";
inline constexpr std::string_view kProfileMarker = "# hanabi command (added by Hanabi)";

enum class ShimState { Missing, Managed, Foreign };

struct ShimStatus {
    ShimState state = ShimState::Missing;
    fs::path target;         // what a managed shim points at
    bool target_exists = false;
    bool bin_on_path = false;   // in this process's PATH
    bool profile_ready = false; // the profile already names the directory
    fs::path shadowed_by;       // an earlier command of the same name, if any
};

// The profile a login shell actually reads. Anything else gets no guess:
// a line appended to a file no shell opens helps nobody.
inline fs::path profile_path(const Locations& loc) {
    const std::string shell = fs::path(loc.shell).filename().string();
    if (shell == "zsh") return loc.home / ".zprofile";
    if (shell == "bash") return loc.home / ".bash_profile";
    return {};
}

inline std::string read_small_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

inline ShimStatus shim_status(const Locations& loc) {
    ShimStatus status;
    std::error_code ec;
    if (fs::exists(loc.shim, ec)) {
        const std::string text = read_small_file(loc.shim);
        const std::size_t marker = text.find(kShimMarker);
        if (marker == std::string::npos) {
            status.state = ShimState::Foreign;
        } else {
            status.state = ShimState::Managed;
            const std::string_view label = "# target: ";
            const std::size_t at = text.find(label);
            if (at != std::string::npos) {
                const std::size_t start = at + label.size();
                status.target =
                    text.substr(start, text.find('\n', start) - start);
                status.target_exists = fs::exists(status.target, ec);
            }
        }
    }
    // PATH order is the whole question: an earlier command of the same name
    // wins in this process, and the reader deserves its name rather than a
    // switch that says installed while a terminal runs something else.
    std::size_t start = 0;
    while (start <= loc.path_env.size()) {
        const std::size_t end = loc.path_env.find(':', start);
        const std::string entry = loc.path_env.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        if (!entry.empty()) {
            std::error_code entry_ec;
            const fs::path dir =
                fs::weakly_canonical(fs::path(entry), entry_ec);
            if (dir == fs::weakly_canonical(loc.bin_dir, entry_ec)) {
                status.bin_on_path = true;
                break;
            }
            struct stat st {};
            const fs::path other = fs::path(entry) / loc.name;
            if (status.shadowed_by.empty() &&
                ::stat(other.c_str(), &st) == 0 && (st.st_mode & S_IXUSR) != 0)
                status.shadowed_by = other;
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (const fs::path profile = profile_path(loc); !profile.empty()) {
        const std::string text = read_small_file(profile);
        status.profile_ready = text.find(".local/bin") != std::string::npos;
    }
    return status;
}

// One path inside single quotes, whatever the bundle is called.
inline std::string shell_quoted(const std::string& text) {
    std::string out = "'";
    for (const char c : text) out += c == '\'' ? "'\\''" : std::string(1, c);
    out += "'";
    return out;
}

struct InstallResult {
    std::string error;
    bool profile_added = false;
    fs::path profile;
};

// Install or repair the shim. A file somebody else put there is refused,
// not replaced: the name being free is not ours to decide.
inline InstallResult install_shim(const Locations& loc,
                                  const fs::path& executable) {
    InstallResult result;
    if (loc.home.empty() || executable.empty()) {
        result.error = "Hanabi couldn't find its own binary or your home folder.";
        return result;
    }
    if (shim_status(loc).state == ShimState::Foreign) {
        result.error = loc.shim.string() + " already exists and isn't Hanabi's.";
        return result;
    }
    std::error_code ec;
    fs::create_directories(loc.bin_dir, ec);
    if (ec) {
        result.error = "Couldn't make " + loc.bin_dir.string() + ".";
        return result;
    }
    const fs::path tmp = loc.bin_dir / ("." + loc.name + ".tmp." +
                                        std::to_string(::getpid()));
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << "#!/bin/sh\n"
            << kShimMarker << " -- Settings can remove this file\n"
            << "# target: " << executable.string() << "\n"
            << "exec " << shell_quoted(executable.string()) << " \"$@\"\n";
        out.flush();
        if (!out) {
            fs::remove(tmp, ec);
            result.error = "Couldn't write " + loc.shim.string() + ".";
            return result;
        }
    }
    ::chmod(tmp.c_str(), 0755);
    fs::rename(tmp, loc.shim, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(tmp, ignored);
        result.error = "Couldn't write " + loc.shim.string() + ".";
        return result;
    }
    // The shell half. The app's own PATH says almost nothing here -- a
    // bundle opened from Finder inherits a stub -- so the profile is read
    // instead, and the line goes in only when nothing names the directory.
    result.profile = profile_path(loc);
    if (!result.profile.empty() &&
        read_small_file(result.profile).find(".local/bin") ==
            std::string::npos) {
        const std::string held = read_small_file(result.profile);
        std::ofstream out(result.profile, std::ios::binary | std::ios::app);
        if (out) {
            if (!held.empty() && held.back() != '\n') out << "\n";
            out << kProfileMarker << "\n"
                << "export PATH=\"$HOME/.local/bin:$PATH\"\n";
            out.flush();
            result.profile_added = static_cast<bool>(out);
        }
    }
    return result;
}

// Remove the shim, and only the shim. The profile line stays: by the time
// somebody removes this command, other tools may be relying on the same
// directory being on PATH, and Hanabi can't tell.
inline std::string remove_shim(const Locations& loc) {
    if (shim_status(loc).state == ShimState::Foreign)
        return loc.shim.string() + " isn't Hanabi's, so it stays.";
    std::error_code ec;
    fs::remove(loc.shim, ec);
    return ec ? "Couldn't remove " + loc.shim.string() + "." : std::string();
}

}  // namespace hanabi::command
