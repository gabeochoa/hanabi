#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "../../src/ui/artifact_exits.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace ex = hanabi::artifact_exits;

int main() {
    std::printf("=== test_artifact_exits ===\n");
    // A server's file name is not a path this app gets to trust.
    CHECK(ex::one_component("../../.ssh/config") == "config");
    CHECK(ex::one_component("a/b/c.md") == "c.md");
    CHECK(ex::one_component("..\\..\\evil.sh") == "evil.sh");
    CHECK(ex::one_component("...") == "artifact");
    CHECK(ex::one_component("") == "artifact");
    CHECK(ex::one_component(".hidden.md") == "hidden.md");
    CHECK(ex::one_component(std::string(300, 'x') + ".md").size() <= 180);
    CHECK(ex::one_component(std::string(300, 'x') + ".md").substr(177) == ".md");

    // Save Image As offers the right extension even when the server didn't.
    CHECK(ex::named_for("chart", "image/png") == "chart.png");
    CHECK(ex::named_for("chart.png", "image/png") == "chart.png");
    CHECK(ex::named_for("report.md", "text/plain") == "report.md");
    CHECK(ex::named_for("clip", "video/quicktime") == "clip.mov");

    // A download never overwrites the file already there.
    const auto dir = std::filesystem::temp_directory_path() / "hanabi-exits-test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    CHECK(ex::unique_in(dir.string(), "report.md") == (dir / "report.md").string());
    std::ofstream(dir / "report.md") << "mine";
    CHECK(ex::unique_in(dir.string(), "report.md") == (dir / "report 2.md").string());
    std::ofstream(dir / "report 2.md") << "mine too";
    CHECK(ex::unique_in(dir.string(), "report.md") == (dir / "report 3.md").string());
    std::ofstream(dir / "LICENSE") << "x";
    CHECK(ex::unique_in(dir.string(), "LICENSE") == (dir / "LICENSE 2").string());
    std::filesystem::remove_all(dir);

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
