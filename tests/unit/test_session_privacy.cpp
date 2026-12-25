// Sensitive and protected sessions stay off disk and out of search.
//
// The cases that matter are the ones an older build already created: a
// transcript file, a catalog row, a remembered search answer, and a queued
// snapshot. Each one is planted here and then met with the fact that refuses
// it, because a check that only covers a fresh write would leave the leak
// exactly where it was.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <unistd.h>

#include "../../src/api/disk_cache.h"
#include "../../src/ecs/search_index_state.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace dc = api::disk_cache;
namespace fs = std::filesystem;

static api::SessionSummary row(const std::string& id, const std::string& title) {
    api::SessionSummary s;
    s.id = id;
    s.title = title;
    s.preview = "preview of " + id;
    return s;
}

static api::Session session(const std::string& id, const std::string& text) {
    api::Session s;
    s.summary = row(id, "title " + id);
    s.messages.push_back(api::Message("1", api::Role::User, text, 1, ""));
    return s;
}

static std::string read_all(const fs::path& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

static bool any_file_holds(const fs::path& dir, const std::string& needle) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec) && read_all(it->path()).find(needle) != std::string::npos)
            return true;
    return false;
}

int main(int argc, char** argv) {
    // The relaunch half, in a process that has learned nothing itself: the
    // latch on disk is the only thing that can refuse this write.
    if (argc > 1 && std::string(argv[1]) == "relaunched") {
        if (!dc::known_sensitive("secret")) return 2;
        dc::save_transcript(session("secret", "unclassified after relaunch"));
        if (dc::load_transcript("secret")) return 3;
        if (dc::content_matches("secret", "unclassified")) return 4;
        return 0;
    }

    char tmpl[] = "/tmp/hanabi_privacy_XXXXXX";
    const char* made = mkdtemp(tmpl);
    if (made == nullptr) return 1;
    const fs::path dir = made;
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);

    // Standard and unclassified behave as they always did.
    auto standard = session("open", "ordinary words");
    standard.summary.control_modes = std::vector<std::string>{};
    CHECK(dc::session_admission(standard.summary) == dc::Admission::Standard);
    dc::save_transcript(standard);
    CHECK(dc::load_transcript("open").has_value());
    CHECK(dc::content_matches("open", "ordinary"));
    CHECK(dc::session_admission(row("unseen", "x")) == dc::Admission::Unclassified);

    // What an older build wrote, before anything here knew better.
    dc::save_transcript(session("secret", "the sensitive sentence"));
    CHECK(dc::record_search_digest(row("secret", "the sensitive title"),
                                   "swept sensitive words", 9, 9));
    dc::save_sessions({row("open", "ordinary title"), row("secret", "the sensitive title")});
    CHECK(dc::content_matches("secret", "sensitive sentence"));  // now it is memoized, too
    CHECK(any_file_holds(dir, "the sensitive sentence"));

    // The catalog learns the set. The row leaves, the transcript behind it
    // goes, and the remembered search answer cannot outlive either.
    auto secretRow = row("secret", "the sensitive title");
    secretRow.control_modes = std::vector<std::string>{"sensitive"};
    dc::save_sessions_async({row("open", "ordinary title"), secretRow});
    const auto pending = dc::load_sessions();
    CHECK(pending && pending->size() == 1 && (*pending)[0].id == "open");
    CHECK(dc::flush_session_writes());
    CHECK(!fs::exists(dir / "tx_secret.json"));
    CHECK(!dc::load_transcript("secret"));
    CHECK(!dc::has_transcript("secret"));
    CHECK(!dc::content_matches("secret", "sensitive sentence"));
    CHECK(!any_file_holds(dir, "the sensitive sentence"));
    CHECK(!any_file_holds(dir, "the sensitive title"));
    CHECK(!dc::load_search_digest("secret"));
    CHECK(!any_file_holds(dir, "swept sensitive words"));

    // A later write with no set at all is still refused: absence is not
    // Standard, and the latch is what remembers.
    dc::save_transcript(session("secret", "the sensitive sentence again"));
    dc::save_transcript_async(session("secret", "queued sensitive words"), 0);
    CHECK(dc::flush_transcript_writes());
    CHECK(!dc::load_transcript("secret"));
    CHECK(!any_file_holds(dir, "sensitive sentence again"));
    CHECK(!any_file_holds(dir, "queued sensitive"));

    // A snapshot queued before the change does not resurrect it either.
    dc::transcript_writer_pause(true);
    dc::save_transcript_async(session("switching", "words from before the switch"), 0);
    dc::note_control_modes("switching", std::vector<std::string>{"sensitive"});
    dc::transcript_writer_pause(false);
    CHECK(dc::flush_transcript_writes());
    CHECK(!dc::load_transcript("switching"));
    CHECK(!any_file_holds(dir, "before the switch"));

    // Protected, a mode this build does not know, and a set it cannot read
    // are all refused, because Standard is the allow list.
    for (const char* mode : {"protected", "something_new"}) {
        auto s = session(mode, std::string("body under ") + mode);
        s.summary.control_modes = std::vector<std::string>{mode};
        dc::save_transcript(s);
        CHECK(!dc::load_transcript(mode));
        // And an unclassified retry in the same launch stays refused.
        dc::save_transcript(session(mode, "unclassified retry"));
        CHECK(!dc::load_transcript(mode));
    }
    auto unreadable = session("unreadable", "body nobody classified");
    unreadable.summary.control_modes_unreadable = true;
    dc::save_transcript(unreadable);
    CHECK(!dc::load_transcript("unreadable"));

    // A catalog file an older build left, purged on the read that finds it.
    {
        std::ofstream out(dir / "sessions.json", std::ios::trunc);
        out << R"({"version":1,"sessions":[)"
            << R"({"id":"open","title":"ordinary title"},)"
            << R"({"id":"secret","title":"the sensitive title","preview":"leaked preview"}]})";
    }
    {
        std::ofstream out(dir / "tx_secret.json", std::ios::trunc);
        out << R"({"version":1,"summary":{"id":"secret","title":"t"},)"
            << R"("messages":[{"id":"1","role":0,"text":"the sensitive sentence"}]})";
    }
    const auto loaded = dc::load_sessions();
    CHECK(loaded && loaded->size() == 1);
    CHECK(!any_file_holds(dir, "leaked preview"));
    CHECK(!fs::exists(dir / "tx_secret.json"));

    // Export reads the directory directly, so it asks the same question.
    {
        std::ofstream out(dir / "tx_secret.json", std::ios::trunc);
        out << R"({"version":1,"summary":{"id":"secret","title":"secret export"},)"
            << R"("messages":[{"id":"1","role":0,"text":"the sensitive sentence"}]})";
    }
    const fs::path exported = dir / "exported";
    CHECK(dc::export_all_markdown(exported.string()) >= 1);
    CHECK(!any_file_holds(exported, "sensitive sentence"));
    CHECK(!fs::exists(dir / "tx_secret.json"));

    // The message index: a refused thread contributes no preview, no held
    // copy and no queue entry, and a later refusal erases what an earlier
    // catalog indexed. Its title still shows in the list beside search,
    // because the catalog is not the index.
    {
        ecs::model::SearchIndexState state;
        auto secret = row("secret", "quarterly plan");
        secret.preview = "the sensitive preview";
        secret.control_modes = std::vector<std::string>{"sensitive"};
        auto open = row("open", "ordinary");
        open.preview = "ordinary preview";
        api::Session held = session("secret", "the sensitive sentence");
        const api::Session* heldRows[] = {&held};
        state.drive({secret, open}, {}, 1, 1, {}, heldRows);
        CHECK(state.index.doc("secret") == nullptr);
        CHECK(state.index.doc("open") != nullptr);
        CHECK(!state.index.matches(
            "secret", hanabi::sidebar_query::parse("sensitive", 100)));
        // Indexed first, refused after: the answer does not outlive it.
        ecs::model::SearchIndexState later;
        auto before = row("switching2", "plan");
        before.preview = "words before the switch";
        later.drive({before}, {}, 1, 1, {}, {});
        CHECK(later.index.doc("switching2") != nullptr);
        before.control_modes = std::vector<std::string>{"sensitive"};
        later.drive({before}, {}, 2, 1, {}, {});
        CHECK(later.index.doc("switching2") == nullptr);
    }

    // The latch survives the process.
    const std::string cmd = std::string("HANABI_CACHE_DIR='") + dir.string() + "' '" +
                            argv[0] + "' relaunched";
    CHECK(std::system(cmd.c_str()) == 0);

    // An authoritative empty set answers the question again, so it releases
    // the latch rather than leaving a thread hidden for good.
    dc::note_control_modes("secret", std::vector<std::string>{});
    CHECK(!dc::known_sensitive("secret"));

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
