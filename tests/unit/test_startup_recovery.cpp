#include <cstdio>
#include <string>

#include "../../src/api/startup_recovery.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace sr = api::startup_recovery;

static bool holds(const std::string& s, const std::string& part) {
    return s.find(part) != std::string::npos;
}

int main() {
    std::printf("test_startup_recovery\n");
    // The helper's own folder, and nothing invented without a home.
    CHECK(sr::log_directory_for("/tmp/home") == "/tmp/home/.local/state/hanabi");
    CHECK(sr::log_directory_for("").empty());

    // Only this reader's home shortens. A neighbouring path that merely
    // starts with the same letters names somewhere else.
    CHECK(sr::display_path("/tmp/home/.local/state/hanabi", "/tmp/home") ==
          "~/.local/state/hanabi");
    CHECK(sr::display_path("/tmp/home", "/tmp/home") == "~");
    CHECK(sr::display_path("/tmp/homework/logs", "/tmp/home") ==
          "/tmp/homework/logs");
    CHECK(sr::display_path("/var/logs", "/tmp/home") == "/var/logs");
    CHECK(sr::display_path("/tmp/home/logs", "") == "/tmp/home/logs");

    // The count is the tries that failed, and a retry nobody scheduled
    // isn't promised to the reader.
    CHECK(holds(sr::retry_line(1, false, false), "One try didn't get through"));
    CHECK(holds(sr::retry_line(1, false, false), "won't keep asking"));
    CHECK(holds(sr::retry_line(3, false, true), "3 tries didn't get through"));
    CHECK(holds(sr::retry_line(3, false, true), "ask again on its own"));
    CHECK(holds(sr::retry_line(2, true, false), "Trying again now, after 2 tries"));
    CHECK(holds(sr::retry_line(1, true, false), "after 1 try that"));

    // Sample data only rescues a launch that isn't already on it. A
    // refused configuration has no endpoint id at all, and it counts.
    CHECK(sr::offers_defaults("", "unavailable"));
    CHECK(sr::offers_defaults("studio", "journal"));
    CHECK(sr::offers_defaults("environment", "http"));
    CHECK(!sr::offers_defaults("mock", "mock"));
    CHECK(!sr::offers_defaults("", "mock"));

    // What Copy details puts on the pasteboard: the build, the folder,
    // the tries and the error already on the card.
    const std::string details = sr::diagnostics(
        "v0.2.0+1 (abc)", "/tmp/home/.local/state/hanabi",
        sr::retry_line(2, false, false), "the service didn't get through");
    CHECK(holds(details, "Hanabi v0.2.0+1 (abc)"));
    CHECK(holds(details, "Logs: /tmp/home/.local/state/hanabi"));
    CHECK(holds(details, "2 tries"));
    CHECK(holds(details, "Error: the service didn't get through"));
    CHECK(holds(sr::diagnostics("v1", "", "x", "y"), "no home directory"));

    // A failure moves the count and re-reads whether the log folder is
    // there, because a service that just died may have written to it.
    sr::State state;
    state.log_directory = "/tmp";
    state.note_failure();
    CHECK(state.failed_tries == 1 && state.log_directory_exists);
    state.log_directory = "/tmp/no-such-hanabi-logs";
    state.note_failure();
    CHECK(state.failed_tries == 2 && !state.log_directory_exists);

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    return 1;
}
