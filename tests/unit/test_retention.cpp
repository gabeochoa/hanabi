// Retention for downloaded artifacts and logs, in a home invented for
// the test. The files that matter most here are the ones that stay:
// a draft's attachment, a transcript, a token beside the bridge logs,
// and everything a symlink points at are all older than every rule.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../src/api/disk_cache.h"

namespace fs = std::filesystem;
namespace cache = api::disk_cache;

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

static constexpr std::int64_t kNow = 1800000000;
static constexpr std::int64_t kDay = 86400;

static fs::path write_old(const fs::path& path, std::size_t bytes,
                          std::int64_t age_days) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << std::string(bytes, 'x');
    out.close();
    const timespec times[2] = {
        {static_cast<time_t>(kNow - age_days * kDay), 0},
        {static_cast<time_t>(kNow - age_days * kDay), 0}};
    ::utimensat(AT_FDCWD, path.c_str(), times, 0);
    return path;
}

static std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

int main() {
    std::printf("=== test_retention ===\n");
    std::string home_template =
        (fs::temp_directory_path() / "hanabi-retention-XXXXXX").string();
    const fs::path home = ::mkdtemp(home_template.data());
    CHECK(!home.empty());
    const fs::path cache_dir = home / "cache";
    const fs::path state = home / "state";
    const fs::path config = home / "config";
    ::setenv("HOME", home.string().c_str(), 1);
    ::setenv("HANABI_CACHE_DIR", cache_dir.string().c_str(), 1);
    ::setenv("HANABI_STATE_DIR", state.string().c_str(), 1);
    ::setenv("HANABI_MUSE_CONFIG_DIR", config.string().c_str(), 1);

    // Two backends' downloads and the flat cache from before namespaces.
    const fs::path one = cache_dir / "0123456789abcdef";
    const fs::path two = cache_dir / "fedcba9876543210";
    const fs::path old_report =
        write_old(one / "artifacts/report.pdf", 1000, 40);
    const fs::path boundary =
        write_old(one / "artifacts/exactly-thirty.png", 100, 30);
    const fs::path fresh = write_old(one / "artifacts/fresh.png", 500, 1);
    const fs::path old_face = write_old(one / "people/person.jpg", 200, 90);
    const fs::path other_backend =
        write_old(two / "artifacts/chart.png", 300, 60);
    const fs::path flat = write_old(cache_dir / "artifacts/flat.txt", 50, 60);

    // Everything here would be a loss, and all of it is ancient.
    const fs::path draft_file =
        write_old(one / "attachments/unsent-notes.md", 700, 900);
    const fs::path transcript = write_old(one / "tx_thread.json", 700, 900);
    const fs::path drafts = write_old(one / "drafts.json", 700, 900);
    const fs::path digest = write_old(one / "search_thread.txt", 700, 900);
    const fs::path parked =
        write_old(cache_dir / "parked/artifacts/kept.txt", 700, 900);
    const fs::path outside = write_old(home / "outside/kept.txt", 700, 900);
    fs::create_symlink(outside, one / "artifacts/linked.txt");
    fs::create_directories(home / "linked-namespace/artifacts");
    const fs::path linked_namespace =
        write_old(home / "linked-namespace/artifacts/kept.txt", 700, 900);
    fs::create_directory_symlink(home / "linked-namespace",
                                 cache_dir / "deadbeefdeadbeef");
    fs::create_directories(cache_dir / "aaaaaaaaaaaaaaaa");
    fs::create_directory_symlink(home / "outside",
                                 cache_dir / "aaaaaaaaaaaaaaaa/artifacts");

    // Logs by exact name. The current helper log is old too, which is
    // the idle-helper case: clearing it in place keeps the file its
    // open handle writes to.
    const fs::path helper_log = write_old(state / "butterfly.log", 400, 20);
    const fs::path rotation = write_old(state / "hanabi.log.1", 250, 20);
    const fs::path fresh_log = write_old(state / "hanabi.log", 90, 1);
    const fs::path bridge_log = write_old(config / "muse-bridge.log", 150, 20);
    const fs::path token = write_old(config / "token.json", 700, 900);
    const fs::path unknown_log = write_old(state / "somebody-elses.log", 700, 900);
    const fs::path backup = write_old(state / "butterfly.log.bak", 700, 900);
    struct stat helper_before {};
    CHECK(::stat(helper_log.c_str(), &helper_before) == 0);

    // Off means off, however old the disk is.
    CHECK(cache::preview_retention({0, 0}, kNow).files() == 0);

    // The dry run counts the boundary file, both namespaces, the flat
    // cache and the face -- and changes nothing, record included.
    const cache::RetentionReport preview =
        cache::preview_retention({30, 14}, kNow);
    CHECK(preview.artifacts.files == 5);
    CHECK(preview.artifacts.bytes == 1650);
    CHECK(preview.logs.files == 3);
    CHECK(preview.logs.bytes == 800);
    CHECK(fs::exists(old_report) && fs::file_size(helper_log) == 400);
    CHECK(!cache::last_retention_report().has_value());

    const std::uint64_t epoch = cache::epoch();
    const cache::RetentionReport ran =
        cache::run_retention({30, 14}, false, kNow);
    CHECK(ran.artifacts.files == preview.artifacts.files);
    CHECK(ran.artifacts.bytes == preview.artifacts.bytes);
    CHECK(ran.logs.files == preview.logs.files);
    CHECK(ran.logs.bytes == preview.logs.bytes);
    CHECK(ran.failed() == 0);
    CHECK(!fs::exists(old_report) && !fs::exists(boundary) &&
          !fs::exists(old_face) && !fs::exists(other_backend) &&
          !fs::exists(flat) && !fs::exists(rotation));
    CHECK(fs::exists(fresh) && fs::exists(fresh_log));
    // A downloaded picture keyed by the old epoch is fetched again.
    CHECK(cache::epoch() != epoch);

    struct stat helper_after {};
    CHECK(::stat(helper_log.c_str(), &helper_after) == 0);
    CHECK(helper_after.st_ino == helper_before.st_ino);
    CHECK(helper_after.st_size == 0);
    CHECK(fs::exists(bridge_log) && fs::file_size(bridge_log) == 0);

    for (const fs::path& kept :
         {draft_file, transcript, drafts, digest, parked, outside,
          linked_namespace, token, unknown_log, backup})
        CHECK(fs::file_size(kept) == 700);
    CHECK(fs::is_symlink(one / "artifacts/linked.txt"));

    // The record says what happened without naming what somebody had
    // downloaded.
    const auto last = cache::last_retention_report();
    CHECK(last.has_value());
    if (last) {
        CHECK(last->ran_at == kNow && !last->automatic);
        CHECK((last->rules == cache::RetentionRules{30, 14}));
        CHECK(last->files() == 8 && last->bytes() == 2450);
    }
    CHECK(slurp(state / "cleanup-report.json").find("report.pdf") ==
          std::string::npos);

    // A run that finds nothing still records itself, and an empty
    // current log isn't claimed again.
    const cache::RetentionReport again =
        cache::run_retention({30, 14}, false, kNow + kDay);
    CHECK(again.files() == 0 && again.failed() == 0);
    CHECK(cache::last_retention_report()->ran_at == kNow + kDay);

    // A file the disk won't give up is a failure in the report, not a
    // silent success.
    const fs::path stuck = write_old(one / "artifacts/stuck.bin", 123, 90);
    fs::permissions(one / "artifacts",
                    fs::perms::owner_read | fs::perms::owner_exec);
    const cache::RetentionReport refused =
        cache::run_retention({30, 0}, false, kNow);
    fs::permissions(one / "artifacts", fs::perms::owner_all);
    CHECK(refused.artifacts.files == 0 && refused.artifacts.failed == 1);
    CHECK(fs::exists(stuck));

    // A file that comes back fresh between the preview and the delete
    // stays, because the real run scans again and revalidates.
    CHECK(cache::preview_retention({30, 0}, kNow).artifacts.files == 1);
    write_old(stuck, 123, 0);
    CHECK(cache::run_retention({30, 0}, false, kNow).files() == 0);
    CHECK(fs::exists(stuck));

    // The launch run is the same run on its own thread, marked as the
    // launch's. Its clock is the wall clock, so this file is old
    // against that rather than against kNow.
    const fs::path launch_old = one / "artifacts/launch.bin";
    {
        std::ofstream out(launch_old, std::ios::binary | std::ios::trunc);
        out << std::string(64, 'x');
    }
    const std::int64_t wall =
        static_cast<std::int64_t>(std::time(nullptr));
    const timespec old[2] = {{static_cast<time_t>(wall - 90 * kDay), 0},
                             {static_cast<time_t>(wall - 90 * kDay), 0}};
    ::utimensat(AT_FDCWD, launch_old.c_str(), old, 0);
    cache::run_retention_at_launch({30, 0});
    bool landed = false;
    for (int i = 0; i < 500 && !landed; ++i) {
        const auto report = cache::last_retention_report();
        landed = report && report->automatic && !fs::exists(launch_old);
        if (!landed)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(landed);

    std::error_code ec;
    fs::remove_all(home, ec);
    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
