// Triage: the app's own log file, the scrub that stands between it and a
// draft, and the local feedback list. Everything here runs in a scratch
// directory with an invented home, and the log lines go through the real
// logger rather than into a file the test wrote by hand -- a test that
// plants its own log can't tell you the app writes one.

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../../src/triage.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace tr = hanabi::triage;
namespace fs = std::filesystem;

static const std::string kHome = "/Users/invented-person";

static bool holds(const std::string& text, std::string_view piece) {
    return text.find(piece) != std::string::npos;
}

static std::string read_all(const fs::path& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

static void test_scrub_takes_homes_tokens_and_addresses() {
    const std::string clean = tr::scrub(
        "[settings] couldn't open " + kHome +
            "/.config/hanabi/settings.json\n"
            "[app] token=abc123 api_key = short password=hunter2\n"
            "[app] Authorization: Bearer invented-value-1234\n"
            "[app] Cookie: session=one; other=two\n"
            "[app] {\"access_token\": \"invented-json-value\"}\n"
            "[app] key sk-proj-" "INVENTED00001111 and "
            "ghp_" "inventedinvented1234567890\n"
            "[app] wrote /Users/somebody-else/Library/x and "
            "/home/third-person/.cache/y\n"
            "[app] mailed invented.person@example.test from 192.168.4.20\n"
            "[app] get https://example.test/x?token=invented-query&page=2\n"
            "[app] token_count=42 cache_key=settings2 pwd: ~/src\n",
        kHome);
    CHECK(!holds(clean, "invented-person"));
    CHECK(!holds(clean, "somebody-else"));
    CHECK(!holds(clean, "third-person"));
    CHECK(holds(clean, "~/.config/hanabi/settings.json"));
    for (const char* secret :
         {"abc123", "hunter2", "invented-value-1234", "session=one",
          "other=two", "invented-json-value", "INVENTED00001111",
          "inventedinvented1234567890", "invented-query",
          "invented.person@example.test", "192.168.4.20"})
        CHECK(!holds(clean, secret));
    // The scheme word and the harmless neighbours still read, or the log
    // stops being evidence.
    CHECK(holds(clean, "Authorization: Bearer "));
    CHECK(holds(clean, "page=2"));
    CHECK(holds(clean, "token_count=42"));
    CHECK(holds(clean, "cache_key=settings2"));
    CHECK(holds(clean, "~/src"));
}

static void test_scrub_takes_a_whole_key_block() {
    const std::string clean = tr::scrub(
        "before\n-----BEGIN RSA PRIVATE KEY-----\n"
        "inventedkeybodyinventedkeybody\n"
        "-----END RSA PRIVATE KEY-----\nafter\n",
        kHome);
    CHECK(!holds(clean, "inventedkeybody"));
    CHECK(holds(clean, "before") && holds(clean, "after"));
}

static void test_the_real_logger_writes_and_appends(const fs::path& dir) {
    tr::buffer_log();
    // Before the file opens, the way a layout import lands while the
    // window is still being sized.
    log_error("[layout] couldn't import {}/layout.json: no such file",
              kHome);
    CHECK(tr::open_log(dir));
    log_info("[app] Hanabi started");
    log_error("[settings] chat provider didn't open; token=invented-short");
    tr::close_log();

    const std::string first = read_all(dir / "hanabi.log");
    CHECK(holds(first, "[layout] couldn't import"));
    CHECK(holds(first, "[ERROR]"));
    CHECK(holds(first, "[INFO] [app] Hanabi started"));
    struct stat st {};
    CHECK(::stat((dir / "hanabi.log").string().c_str(), &st) == 0);
    CHECK((st.st_mode & 077) == 0);

    // A relaunch appends. The crashed run is the one somebody opens
    // triage to read, so the next launch mustn't erase it.
    CHECK(tr::open_log(dir));
    log_info("[app] second launch");
    tr::close_log();
    const std::string second = read_all(dir / "hanabi.log");
    CHECK(holds(second, "[layout] couldn't import"));
    CHECK(holds(second, "second launch"));
}

static void test_collection_bounds_and_scrubs(const fs::path& dir) {
    std::ofstream helper(dir / "butterfly.log");
    for (int i = 0; i < 400; ++i)
        helper << "butterfly: line " << i << " under " << kHome << "/x\n";
    helper << "butterfly: WARNING: a service didn't answer\n";
    helper.close();

    const auto c = tr::collect(dir, kHome);
    CHECK(c.files.size() == 2);
    CHECK(c.files[0].present && c.files[1].present);
    CHECK(c.files[1].truncated);
    CHECK(c.files[1].lines.size() == tr::kLogTailLines);
    CHECK(holds(c.files[1].lines.back(), "didn't answer"));
    for (const auto& f : c.files)
        for (const auto& line : f.lines) {
            CHECK(!holds(line, kHome));
            CHECK(!holds(line, "invented-short"));
        }
    // The preview leads with the loud lines.
    const auto preview = tr::preview_lines(c);
    CHECK(!preview.empty());
    CHECK(holds(preview.front(), "[ERROR]") ||
          holds(preview.front(), "[WARN]"));
}

static void test_a_missing_log_says_so(const fs::path& dir) {
    const auto c = tr::collect(dir / "nothing-here", kHome);
    CHECK(!c.files[0].present && c.files[0].lines.empty());
    CHECK(tr::summary_of(c.files[0]) == "hanabi.log: no file yet");
    CHECK(tr::preview_lines(c).empty());
    const std::string draft =
        tr::compose_draft("it froze", "macOS 15.6", c, kHome);
    CHECK(holds(draft, "Hanabi hasn't written this log yet."));
}

static void test_the_draft_asks_before_anything(const fs::path& dir) {
    const auto c = tr::collect(dir, kHome);
    const std::string draft = tr::compose_draft(
        "the sidebar froze, token=invented-in-prose", "macOS 15.6", c,
        kHome);
    CHECK(holds(draft, "Read the logs below first"));
    CHECK(holds(draft, "Investigate only. Ask me before fixing anything"));
    CHECK(holds(draft, "before filing or posting anything anywhere"));
    CHECK(holds(draft, "Cite the exact log lines"));
    CHECK(holds(draft, "https://github.com/gabeochoa/hanabi"));
    CHECK(holds(draft, "nothing has been sent, filed or posted"));
    CHECK(holds(draft, "### hanabi.log:"));
    CHECK(holds(draft, "[layout] couldn't import ~/layout.json"));
    // The reader's own sentence gets the same scrub as the logs.
    CHECK(!holds(draft, "invented-in-prose"));
    CHECK(!holds(draft, kHome));
    CHECK(!holds(draft, "invented-short"));
}

static void test_feedback_stays_local_and_scrubbed(const fs::path& dir) {
    tr::Feedback f;
    f.kind = "bug";
    f.subject = "Sidebar freezes";
    f.expected = "rows keep updating";
    f.actual = "rows stop; log said token=invented-feedback under " + kHome;
    f.workaround = "relaunch";
    CHECK(tr::record_feedback(dir, kHome, f));
    f.subject = "Second";
    f.workaround.clear();
    CHECK(tr::record_feedback(dir, kHome, f));
    // A torn line shouldn't hide the reports before it.
    std::ofstream(dir / "feedback.jsonl", std::ios::app) << "{\"kind\":\n";
    const auto all = tr::read_feedback(dir);
    CHECK(all.size() == 2);
    CHECK(all[0].subject == "Sidebar freezes");
    CHECK(all[0].workaround == "relaunch");
    CHECK(!holds(all[0].actual, "invented-feedback"));
    CHECK(!holds(all[0].actual, kHome));
    struct stat st {};
    CHECK(::stat((dir / "feedback.jsonl").string().c_str(), &st) == 0);
    CHECK((st.st_mode & 077) == 0);
}

static void test_the_command_line_refuses_a_half_report(const fs::path& dir) {
    CHECK(tr::cli({"feedback", "--subject", "only a subject"}, "", dir,
                  kHome) == 2);
    CHECK(tr::cli({"feedback", "--kind", "rant", "--subject", "s",
                   "--expected", "e", "--actual", "a"},
                  "", dir, kHome) == 2);
    CHECK(tr::cli({"feedback", "--kind", "idea", "--subject", "s",
                   "--expected", "e", "--actual", "a"},
                  "", dir / "cli", kHome) == 0);
    CHECK(tr::read_feedback(dir / "cli").size() == 1);
    // `triage` and `feedback list` print a whole draft and the list; the
    // built binary is where those get exercised, so the suite stays quiet.
}

int main() {
    const fs::path dir = fs::temp_directory_path() /
                         ("hanabi-triage-test-" +
                          std::to_string(static_cast<long long>(::getpid())));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);

    test_scrub_takes_homes_tokens_and_addresses();
    test_scrub_takes_a_whole_key_block();
    test_the_real_logger_writes_and_appends(dir);
    test_collection_bounds_and_scrubs(dir);
    test_a_missing_log_says_so(dir);
    test_the_draft_asks_before_anything(dir);
    test_feedback_stays_local_and_scrubbed(dir);
    test_the_command_line_refuses_a_half_report(dir);

    fs::remove_all(dir, ec);
    if (failures) {
        std::printf("%d triage check(s) failed\n", failures);
        return 1;
    }
    std::printf("triage: all checks passed\n");
    return 0;
}
