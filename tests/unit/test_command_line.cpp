// The bundled command: a shim in a home the test owns, a doctor that has
// to earn every change it makes, and the socket a running app answers on.
//
// Nothing here touches the machine's PATH or profile. Locations are built
// by hand under /tmp, which is also why the shim code takes them as an
// argument instead of reading the environment when it feels like it.

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "../../src/command_line.h"

static int failures = 0;
#define CHECK(cond)                                                \
    do {                                                           \
        if (!(cond)) {                                             \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__);  \
            ++failures;                                            \
        }                                                          \
    } while (0)

namespace command = hanabi::command;
namespace fs = std::filesystem;

static std::string slurp(const fs::path& path) { return command::read_small_file(path); }
static void put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}
static int mode_of(const fs::path& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 ? static_cast<int>(st.st_mode & 0777) : -1;
}
static bool names(const command::DoctorReport& report, const std::string& text) {
    for (const auto& finding : report.findings)
        if (finding.message.find(text) != std::string::npos) return true;
    return false;
}

int main() {
    const fs::path root = "/tmp/hcmd-" + std::to_string(::getpid());
    fs::remove_all(root);

    // --- the shim ---------------------------------------------------------
    {
        const fs::path home = root / "home";
        fs::create_directories(home);
        const auto loc = command::locations_for(home, "/bin/zsh", "/usr/bin:/bin");
        // A binary where a bundle with a space and an apostrophe would put
        // one, because shell quoting that only works for tidy paths isn't.
        const fs::path exe = root / "My App's" / "hanabi";
        put(exe, "#!/bin/sh\necho \"ran:$1\"\n");
        ::chmod(exe.c_str(), 0755);
        put(home / ".zprofile", "export EDITOR=vi");  // no trailing newline

        const auto done = command::install_shim(loc, exe);
        CHECK(done.error.empty());
        CHECK(done.profile_added);
        CHECK(mode_of(loc.shim) == 0755);
        CHECK(command::shim_status(loc).state == command::ShimState::Managed);
        CHECK(command::shim_status(loc).target == exe);
        const std::string profile = slurp(home / ".zprofile");
        CHECK(profile.find("export EDITOR=vi\n") == 0);
        CHECK(profile.find("$HOME/.local/bin") != std::string::npos);

        // The shim really runs the binary, and installing twice doesn't
        // grow the profile a second line.
        CHECK(std::system((loc.shim.string() + " doctor > " +
                           (root / "out.txt").string()).c_str()) == 0);
        CHECK(slurp(root / "out.txt") == "ran:doctor\n");
        CHECK(!command::install_shim(loc, exe).profile_added);
        CHECK(slurp(home / ".zprofile") == profile);

        // An earlier command of the same name gets named.
        const fs::path earlier = root / "earlier";
        put(earlier / loc.name, "#!/bin/sh\n");
        ::chmod((earlier / loc.name).c_str(), 0755);
        const auto shadowed = command::locations_for(
            home, "/bin/zsh", earlier.string() + ":" + loc.bin_dir.string());
        CHECK(command::shim_status(shadowed).shadowed_by == earlier / loc.name);
        CHECK(command::shim_status(shadowed).bin_on_path);

        CHECK(command::remove_shim(loc).empty());
        CHECK(!fs::exists(loc.shim));
        CHECK(slurp(home / ".zprofile") == profile);  // other tools may use it

        // Somebody else's file at that path is refused in both directions.
        put(loc.shim, "#!/bin/sh\necho mine\n");
        CHECK(!command::install_shim(loc, exe).error.empty());
        CHECK(!command::remove_shim(loc).empty());
        CHECK(slurp(loc.shim).find("mine") != std::string::npos);
    }

    // --- doctor -----------------------------------------------------------
    const std::string defaults =
        "{\"quiet_start_minutes\": 1320, \"theme\": \"dark\","
        " \"restore_tabs\": true, \"open_tabs\": []}";
    {
        const fs::path home = root / "doctor";
        fs::create_directories(home);
        const auto loc = command::locations_for(home, "/bin/zsh", "");
        const std::string settings =
            "{\n  \"quiet_start_minutes\": \"midnight\",\n"
            "  \"theme\": \"light\",\n  \"restore_tabs\": false,\n"
            "  \"a_newer_builds_setting\": {\"kept\": 1}\n}\n";
        put(loc.settings, settings);
        put(loc.token, "{\"access_token\": \"not-a-real-token\"}\n");
        ::chmod(loc.token.c_str(), 0644);
        put(loc.providers / "broken.json", "{not json, and a key could be here");
        put(loc.providers / "fine.json", "{\"id\": \"local\"}\n");
        put(loc.config, "{\"backend\": \"mock\"}\n");

        const auto dry = command::doctor(loc, defaults, false);
        CHECK(names(dry, "quiet_start_minutes is a string, not a number"));
        CHECK(names(dry, "can be read by other people"));
        CHECK(names(dry, "broken.json"));
        CHECK(!names(dry, "a key could be here"));  // contents never quoted
        CHECK(slurp(loc.settings) == settings);
        CHECK(mode_of(loc.token) == 0644);
        CHECK(dry.backup_dir.empty());
        CHECK(!fs::exists(loc.settings.parent_path() / "doctor-backups"));

        // Asking for both is asking to be careful.
        CHECK(command::run_doctor_command(loc, {"--fix", "--dry-run"}, defaults,
                                          {}) == 1);
        CHECK(slurp(loc.settings) == settings);

        const auto fixed = command::doctor(loc, defaults, true);
        CHECK(!fixed.backup_dir.empty());
        CHECK(slurp(fixed.backup_dir / "settings.json") == settings);
        const std::string after = slurp(loc.settings);
        CHECK(after.find("quiet_start_minutes") == std::string::npos);
        CHECK(after.find("\"theme\": \"light\"") != std::string::npos);
        CHECK(after.find("a_newer_builds_setting") != std::string::npos);
        CHECK(mode_of(loc.token) == 0600);
        // The broken provider file is the person's to fix, byte for byte.
        CHECK(slurp(loc.providers / "broken.json") ==
              "{not json, and a key could be here");
        // A second run finds only what doctor refused to touch.
        const auto again = command::doctor(loc, defaults, true);
        CHECK(!names(again, "quiet_start_minutes"));
        CHECK(names(again, "broken.json"));
    }
    {
        // A settings file that won't parse at all is never replaced.
        const fs::path home = root / "torn";
        fs::create_directories(home);
        const auto loc = command::locations_for(home, "/bin/zsh", "");
        put(loc.settings, "{\"theme\": \"ligh");
        const auto report = command::doctor(loc, defaults, true);
        CHECK(names(report, "isn't valid JSON"));
        CHECK(slurp(loc.settings) == "{\"theme\": \"ligh");
        CHECK(report.backup_dir.empty());

        // A socket a crash left behind goes; a regular file doesn't.
        fs::create_directories(loc.socket.parent_path());
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::strncpy(address.sun_path, loc.socket.c_str(),
                     sizeof(address.sun_path) - 1);
        CHECK(::bind(fd, reinterpret_cast<sockaddr*>(&address),
                     sizeof(address)) == 0);
        ::close(fd);
        CHECK(names(command::doctor(loc, defaults, true), "left over"));
        CHECK(!fs::exists(loc.socket));
        put(loc.socket, "mine\n");
        CHECK(names(command::doctor(loc, defaults, true), "isn't a socket"));
        CHECK(slurp(loc.socket) == "mine\n");
    }

    // --- the socket, and doctor while the app answers ---------------------
    {
        const fs::path home = root / "live";
        fs::create_directories(home);
        const auto loc = command::locations_for(home, "/bin/zsh", "");
        const fs::path folder = root / "orchard-notes";
        fs::create_directories(folder);
        command::control_install(loc);
        CHECK(command::app_running(loc));
        CHECK(mode_of(loc.socket) == 0600);
        CHECK(command::send_request(loc, "open " + folder.string()) ==
              std::optional<std::string>("ok"));
        CHECK(command::take_open_path() ==
              std::optional<std::string>(folder.string()));
        CHECK(!command::take_open_path().has_value());
        const auto refused =
            command::send_request(loc, "open /tmp/no-such-folder-here");
        CHECK(refused.has_value() && refused->rfind("error", 0) == 0);
        CHECK(command::draft_for_path(folder) ==
              "Work in " + folder.string() + ": ");
        put(folder / "notes.md", "pruning\n");
        CHECK(command::draft_for_path(folder / "notes.md") ==
              "Work on " + (folder / "notes.md").string() + ": ");

        // Settings stay put while the app could write them back.
        const std::string settings = "{\"quiet_start_minutes\": \"midnight\"}\n";
        put(loc.settings, settings);
        const auto report = command::doctor(loc, defaults, true);
        CHECK(report.running);
        CHECK(names(report, "quiet_start_minutes"));
        CHECK(slurp(loc.settings) == settings);
        command::control_shutdown();
        CHECK(!fs::exists(loc.socket));
    }

    fs::remove_all(root);
    if (failures == 0) std::printf("OK\n");
    return failures == 0 ? 0 : 1;
}
