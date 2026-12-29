// The prompt stash and the large-paste file: the rules, and the disk
// underneath them.
//
// Three promises get held here. A stash is many drafts that survive a
// relaunch with their files, and restoring one swaps rather than
// destroys. The secret guard reads a draft on its way back in, so a
// row an older build wrote can't smuggle a key into a send. And a
// paste at or over 32 KiB becomes a named file whose contents the
// guard already read, while anything under it stays words.
//
// The relaunch half re-execs this binary the way test_outbox does,
// because a same-process round trip can't tell a file from a map.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include <unistd.h>

#include "../../src/ecs/large_paste.h"
#include "../../src/ecs/prompt_stash.h"

static int g_failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++g_failures;                                         \
        }                                                         \
    } while (0)

namespace stash = hanabi::prompt_stash;
namespace paste = hanabi::large_paste;
using api::disk_cache::Draft;
using api::disk_cache::StashedDraft;

// Spelled in pieces, the way the secret scripts do it.
static std::string fake_key() { return std::string("sk-proj-FAKE") + "FAKE00001111"; }

static api::Attachment file(const char* name) {
    api::Attachment a;
    a.path = std::string("/tmp/") + name;
    a.name = name;
    a.media_type = "text/markdown";
    a.size_bytes = 12;
    return a;
}

static int relaunched_reader() {
    const auto rows = api::disk_cache::load_prompt_stash("reply:t2");
    CHECK(rows.size() == 2);
    if (rows.size() == 2) {
        CHECK(rows[0].text == "the newer one");
        CHECK(rows[1].text == "the older one");
        CHECK(rows[1].attachments.size() == 1);
        CHECK(rows[1].attachments[0].name == "notes.md");
        CHECK(rows[1].saved_at == 100);
    }
    CHECK(api::disk_cache::load_draft_state("reply:t2").text == "in the box");
    std::printf(g_failures == 0 ? "  relaunched reader: OK\n"
                                : "  relaunched reader: FAILED\n");
    return g_failures == 0 ? 0 : 1;
}

static void test_many_slots_and_the_swap() {
    std::vector<StashedDraft> rows;
    CHECK(stash::add(rows, Draft{"first", {file("notes.md")}}, 100, "a"));
    CHECK(stash::add(rows, Draft{"second", {}}, 200, "b"));
    CHECK(!stash::add(rows, Draft{}, 300, "empty"));
    CHECK(rows.size() == 2 && rows[0].text == "second");
    auto back = stash::take(rows, 1, Draft{"in the box", {}}, 400, "c");
    CHECK(back && back->draft.text == "first");
    CHECK(back && back->draft.attachments.size() == 1);
    CHECK(rows.size() == 2 && rows[0].text == "in the box" &&
          rows[1].text == "second");
    CHECK(!stash::take(rows, 9, Draft{}, 400, "x"));
    CHECK(stash::add(rows, Draft{"", {file("chart.png")}}, 500, "d"));
    CHECK(stash::preview(rows[0]) == "chart.png");
}

static void test_the_cap_refuses_and_pages_clamp() {
    std::vector<StashedDraft> rows;
    for (int i = 0; i < 100; ++i)
        CHECK(stash::add(rows, Draft{"draft " + std::to_string(i), {}}, i,
                         std::to_string(i)));
    CHECK(!stash::add(rows, Draft{"one too many", {}}, 101, "x"));
    CHECK(rows.size() == stash::kMaxDrafts);
    auto back = stash::take(rows, 99, Draft{"in the box", {}}, 200, "y");
    CHECK(back && rows.size() == 100 && rows[0].text == "in the box");
    CHECK(stash::pages(100) == 20);
    CHECK(stash::clamp_page(20, 100) == 19);
    CHECK(stash::clamp_page(3, 0) == 0);
    CHECK(stash::clamp_page(1, 6) == 1);
}

static void test_a_key_coming_back_is_kept_out() {
    std::vector<StashedDraft> rows;
    StashedDraft row;
    row.id = "old";
    row.text = "Deploy with " + fake_key() + " please";
    rows.push_back(row);
    CHECK(stash::preview(rows[0]).find("FAKE00001111") == std::string::npos);
    auto back = stash::take(rows, 0, Draft{}, 10, "c");
    CHECK(back && back->draft.text == "Deploy with please");
    CHECK(back && back->labels.size() == 1);
    CHECK(stash::add(rows, Draft{"Deploy with " + fake_key() + " please", {}},
                     20, "n"));
    CHECK(rows[0].text.find("FAKE00001111") == std::string::npos);
}

static void test_large_pastes() {
    const std::string under(paste::kThresholdBytes - 1, 'x');
    CHECK(!paste::prepare(under));
    std::string log = "Staging deploy log for Tuesday\n";
    while (log.size() < 40 * 1024) log += "a step finished without a warning\n";
    log.resize(40 * 1024);
    auto prepared = paste::prepare(log);
    CHECK(prepared && prepared->name ==
                          "Staging deploy log for Tuesday \xc2\xb7 40 KiB.txt");
    CHECK(prepared && prepared->text.size() == 40 * 1024);
    CHECK(prepared && prepared->labels.empty());
    std::string buried = "Deploy log\n" + fake_key() + "\n";
    while (buried.size() < 40 * 1024) buried += "a step finished\n";
    auto cleaned = paste::prepare(buried);
    CHECK(cleaned && cleaned->text.find("FAKE00001111") == std::string::npos);
    CHECK(cleaned && cleaned->labels.size() == 1);
    CHECK(paste::title_of("\n\n----\nThe real first line\nmore") ==
          "The real first line");
    CHECK(paste::title_of("/tmp/build/output.log\n") == "tmp build output.log");
    CHECK(paste::title_of("12345\n678\n") == "Pasted text");
    const std::string long_title = paste::title_of(
        "Every step of the staging deploy finished without one warning\n");
    CHECK(long_title.size() <= 36 && long_title.back() != ' ');
    CHECK(paste::size_label(40 * 1024) == "40 KiB");
    CHECK(paste::size_label(1536 * 1024) == "1.5 MiB");
}

static void test_the_disk(const char* self, const char* dir) {
    auto retained = api::disk_cache::retain_pasted_text(
        "Deploy log \xc2\xb7 40 KiB.txt", "the words themselves\n");
    CHECK(retained.ok);
    if (retained.ok) {
        CHECK(retained.value.pasted_text);
        CHECK(retained.value.media_type == "text/plain");
        std::ifstream in(retained.value.path);
        std::string line;
        std::getline(in, line);
        CHECK(line == "the words themselves");
        api::disk_cache::remove_retained_attachment(retained.value);
        CHECK(!std::ifstream(retained.value.path).good());
    }
    std::vector<StashedDraft> rows;
    CHECK(stash::add(rows, Draft{"the older one", {file("notes.md")}}, 100, "a"));
    // The box stands empty with a stash beside it: the entry has to
    // survive its own pruning.
    api::disk_cache::save_draft_and_stash("reply:t2", Draft{}, rows);
    CHECK(api::disk_cache::load_prompt_stash("reply:t2").size() == 1);
    CHECK(stash::add(rows, Draft{"the newer one", {}}, 200, "b"));
    api::disk_cache::save_draft_and_stash("reply:t2", Draft{"in the box", {}},
                                          rows);
    const std::string cmd = std::string("HANABI_CACHE_DIR='") + dir + "' '" +
                            self + "' --relaunch";
    CHECK(std::system(cmd.c_str()) == 0);
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--relaunch") == 0)
        return relaunched_reader();
    std::printf("=== test_prompt_stash ===\n");
    char tmpl[] = "/tmp/hanabi_stash_test.XXXXXX";
    const char* dir = mkdtemp(tmpl);
    if (!dir) return 1;
    setenv("HANABI_CACHE_DIR", dir, 1);
    test_many_slots_and_the_swap();
    test_the_cap_refuses_and_pages_clamp();
    test_a_key_coming_back_is_kept_out();
    test_large_pastes();
    test_the_disk(argv[0], dir);
    unsetenv("HANABI_CACHE_DIR");
    const std::string rm = std::string("rm -rf '") + dir + "'";
    (void)std::system(rm.c_str());
    std::printf(g_failures == 0 ? "=== test_prompt_stash: ALL PASSED ===\n"
                                : "=== test_prompt_stash: FAILED ===\n");
    return g_failures == 0 ? 0 : 1;
}
