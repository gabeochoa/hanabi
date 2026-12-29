// Unit tests for the DATA/LOADER layer additions (wt/data):
//   (1) disk_cache total_bytes() / wipe_all() + transcript round-trip
//   (2) message-send queue ordering + per-session draining logic
//   (3) newest-N windowing (get_session(id, limit)) still correct
//   (4) settings read (get_settings) from the mock + shape mapping
//
// Pure logic only — no network, no graphics. The message-queue test drives the
// AppComponent queue helpers directly (the loader's dispatch decision is a
// simple predicate over the same helpers, exercised here without the ECS).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

#define AFTER_HOURS_ENTITY_HELPER
#define AFTER_HOURS_ENTITY_QUERY
#define AFTER_HOURS_SYSTEM
#include <afterhours/src/ecs.h>

#include "../../src/api/disk_cache.h"
#include "../../src/api/create_outcome.h"
#include "../../src/api/mock_client.h"
#include "../../src/ecs/components.h"
#include "../../src/ecs/tab_model.h"
#include "../../src/ecs/pane_state.h"
#include "../../src/ecs/thread_model.h"
#include "../../src/util/format.h"
#include "../../src/util/textscan.h"
#include "../../src/ui/slash_commands.h"
#include "../../src/core/model_menu.h"
#include "../../src/ui/transcript_copy.h"
#include "../../src/launch_policy.h"
#include "../../src/api/artifact_sniff.h"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

// --- (1) disk cache: round-trip + total_bytes + wipe ----------------------
static void test_disk_cache_total_and_wipe() {
    std::printf("test_disk_cache_total_and_wipe\n");
    // Isolate to a temp dir so we never touch a real user cache.
    std::string dir = "/tmp/hanabi_test_cache_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");  // flat layout for the test
    // Clean slate.
    api::disk_cache::wipe_all();
    CHECK(api::disk_cache::total_bytes() == 0);

    // Persist a session list + two transcripts.
    std::vector<api::SessionSummary> sums;
    api::SessionSummary a;
    a.id = "sess-a";
    a.title = "Alpha";
    sums.push_back(a);
    api::disk_cache::save_sessions(sums);

    api::Session s1;
    s1.summary.id = "sess-a";
    for (int i = 0; i < 5; ++i) {
        api::Message m;
        m.id = "m" + std::to_string(i);
        m.text = "hello world message body number " + std::to_string(i);
        s1.messages.push_back(m);
    }
    api::disk_cache::save_transcript(s1);

    api::Session s2;
    s2.summary.id = "sess-b";
    api::Message m2;
    m2.id = "x";
    m2.text = "second thread";
    s2.messages.push_back(m2);
    api::disk_cache::save_transcript(s2);

    // total_bytes counts sessions.json + both tx_*.json > 0.
    std::uint64_t bytes = api::disk_cache::total_bytes();
    CHECK(bytes > 0);

    // Round-trip: the transcript reads back with all messages (lazy re-read
    // from disk — the RAM-eviction / lazy-load story rests on this).
    auto back = api::disk_cache::load_transcript("sess-a");
    CHECK(back.has_value());
    CHECK(back && back->messages.size() == 5);
    CHECK(back && back->summary.id == "sess-a");

    // A tool row's STATUS survives the round trip. This is not a field the
    // transcript draws differently — it is the one find's `state:` operator
    // resolves through (find_operators.h, tool_state_of). Dropped, every
    // state: query against a restored thread answered "no matches", as a
    // VALID query, so the bar rendered no hint saying why. docs/SEARCH.md S4.
    api::Session s3;
    s3.summary.id = "sess-c";
    api::Message tm;
    tm.id = "t0";
    tm.role = api::Role::Tool;
    tm.subtitle = "shell";
    tm.text = "make test";
    tm.tool_status = "failed";
    s3.messages.push_back(tm);
    api::disk_cache::save_transcript(s3);
    auto restored = api::disk_cache::load_transcript("sess-c");
    CHECK(restored.has_value());
    CHECK(restored && restored->messages.size() == 1);
    CHECK(restored && restored->messages[0].tool_status == "failed");

    api::disk_cache::Draft draft;
    draft.text = "half typed";
    draft.attachments = {
        api::Attachment{"/tmp/report.pdf", "report.pdf", "application/pdf", "", 42},
        api::Attachment{"/tmp/chart.png", "chart.png", "image/png", "", 84},
        api::Attachment{"/tmp/chart.txt", "chart.txt", "text/plain", "", 21,
                        "App: Field Notes\n- Button \"Save\"\n"},
    };
    api::disk_cache::save_draft_state("sess-a", draft);
    const auto draftBack = api::disk_cache::load_draft_state("sess-a");
    CHECK(draftBack.text == "half typed");
    CHECK(draftBack.attachments == draft.attachments);
    api::disk_cache::outbox_add("sess-b", "send after restart");
    {
        std::ofstream(dir + "/config.json") << "config";
        std::ofstream(dir + "/token.json") << "token";
        std::ofstream(dir + "/keep.me") << "owned by someone else";
        std::ofstream(dir + "/tx_corrupt.json") << "{";
    }
    CHECK(!api::disk_cache::load_transcript("corrupt").has_value());

    const std::uint64_t beforeWipe = api::disk_cache::total_bytes();
    const std::uint64_t epochBefore = api::disk_cache::epoch();
    const auto wiped = api::disk_cache::wipe_all_report();
    CHECK(wiped.files_removed == 5);
    CHECK(wiped.bytes_reclaimed == beforeWipe);
    CHECK(wiped.bytes_remaining == 0);
    CHECK(api::disk_cache::total_bytes() == 0);
    CHECK(api::disk_cache::epoch() != epochBefore);
    CHECK(!api::disk_cache::load_transcript("sess-a").has_value());
    CHECK(api::disk_cache::load_draft("sess-a") == "half typed");
    const auto keptDraft = api::disk_cache::load_draft_state("sess-a");
    CHECK(keptDraft.attachments.size() == 3);
    CHECK(keptDraft.attachments[0].name == "report.pdf");
    const auto held = api::disk_cache::outbox_list("sess-b");
    CHECK(held.size() == 1 && held[0] == "send after restart");
    CHECK(std::filesystem::exists(dir + "/config.json"));
    CHECK(std::filesystem::exists(dir + "/token.json"));
    CHECK(std::filesystem::exists(dir + "/keep.me"));

    std::filesystem::remove_all(dir);
    unsetenv("HANABI_CACHE_DIR");
}

static void test_artifact_bytes_are_cache_bytes() {
    std::printf("test_artifact_bytes_are_cache_bytes\n");
    std::string dir = "/tmp/hanabi_test_artifacts_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();
    CHECK(api::disk_cache::total_bytes() == 0);

    const std::string old = api::disk_cache::artifact_path("art/old", "v1", "chart.png", ".png");
    const std::string young = api::disk_cache::artifact_path("art-new", "v2", "clip.wav", ".wav");
    CHECK(old.find("/artifacts/") != std::string::npos);
    CHECK(old.find("art/old") == std::string::npos);
    CHECK(api::disk_cache::store_artifact(old, std::string(3000, 'a')));
    std::filesystem::last_write_time(
        old, std::filesystem::file_time_type::clock::now() - std::chrono::hours(1));
    CHECK(api::disk_cache::store_artifact(young, std::string(2000, 'b')));
    CHECK(!api::disk_cache::store_artifact(dir + "/escaped.bin", "x"));
    CHECK(!std::filesystem::exists(dir + "/escaped.bin"));
    CHECK(api::disk_cache::total_bytes() == 5000);
    const std::string a = api::disk_cache::artifact_path("art-2", "v1", "a.png", ".png");
    const std::string b = api::disk_cache::artifact_path("art-2", "v1", "b.png", ".png");
    const std::string nameless = api::disk_cache::artifact_path("art-2", "v1", "", ".png");
    CHECK(a != b && a != nameless && b != nameless);
    CHECK(a.find("art-2-v1-a.png") != std::string::npos);
    CHECK(nameless.find("art-2-v1.png") != std::string::npos);
    const std::string big(api::disk_cache::kArtifactMaxBytes + 1, 'z');
    CHECK(!api::disk_cache::store_artifact(a, big));
    CHECK(!std::filesystem::exists(a) && !std::filesystem::exists(a + ".tmp"));
    CHECK(api::disk_cache::total_bytes() == 5000);

    api::Session s;
    s.summary.id = "sess-art";
    s.messages.push_back({"m1", api::Role::User, std::string(4000, 't'), 1, ""});
    api::disk_cache::save_transcript(s);
    const std::uint64_t withTx = api::disk_cache::total_bytes();
    CHECK(withTx > 9000);

    const std::uint64_t reclaimed = api::disk_cache::trim_to_cap(withTx - 2500, 1);
    CHECK(reclaimed >= 3000);
    CHECK(!std::filesystem::exists(old));
    CHECK(std::filesystem::exists(young));
    CHECK(api::disk_cache::load_transcript("sess-art").has_value());

    const auto wiped = api::disk_cache::wipe_all_report();
    CHECK(wiped.bytes_remaining == 0);
    CHECK(!std::filesystem::exists(young));
    CHECK(api::disk_cache::total_bytes() == 0);

    std::filesystem::remove_all(dir);
    unsetenv("HANABI_CACHE_DIR");
}

static void test_attachment_draft_retains_its_bytes() {
    std::printf("test_attachment_draft_retains_its_bytes\n");
    const std::string dir =
        "/tmp/hanabi_test_attachment_cache_" + std::to_string(::getpid());
    const std::string source = dir + "_source.pdf";
    std::filesystem::remove_all(dir);
    {
        std::ofstream out(source, std::ios::binary);
        out << "durable attachment bytes";
    }
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::Attachment attachment{source, "source.pdf", "application/pdf", "", 24};
    const auto retained = api::disk_cache::retain_attachment(attachment);
    CHECK(retained.ok);
    if (retained.ok) {
        api::disk_cache::save_draft_state(
            "durable", api::disk_cache::Draft{"inspect it", {retained.value}});
        CHECK(api::disk_cache::total_bytes() >= retained.value.size_bytes);
        std::filesystem::remove(source);
        const auto restored = api::disk_cache::load_draft_state("durable");
        CHECK(restored.attachments.size() == 1);
        if (restored.attachments.size() == 1) {
            CHECK(std::filesystem::exists(restored.attachments[0].path));
            std::ifstream in(restored.attachments[0].path, std::ios::binary);
            std::string bytes((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
            CHECK(bytes == "durable attachment bytes");
            api::disk_cache::remove_retained_attachment(restored.attachments[0]);
        }
        api::disk_cache::clear_draft("durable");
    }
    std::filesystem::remove_all(dir);
    std::filesystem::remove(source);
    unsetenv("HANABI_CACHE_DIR");
}

// --- (1b) the content-search memo: fast, and never stale ------------------
//
// content_matches is asked for every non-title-matching session on every frame
// a sidebar query is live, and it answers by reading a file. It is memoized on
// (id, query), which is only safe if the memo can see the corpus change --
// so what this pins is the INVALIDATION, not the speed. A stale `false` is a
// thread that has silently dropped out of your search results, which is worse
// than a slow search.
static void test_content_search_memo_is_not_stale() {
    std::printf("test_content_search_memo_is_not_stale\n");
    std::string dir = "/tmp/hanabi_test_search_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();

    const auto write = [](const std::string& id, const std::string& body) {
        api::Session s;
        s.summary.id = id;
        api::Message m;
        m.id = "m1";
        m.text = body;
        s.messages.push_back(m);
        api::disk_cache::save_transcript(s);
    };

    write("t1", "the retry queue is still draining");
    write("t2", "nothing to see in this one");

    CHECK(api::disk_cache::content_matches("t1", "retry"));
    CHECK(!api::disk_cache::content_matches("t2", "retry"));
    // Asked twice, same answer -- this is the memo's hit path.
    CHECK(api::disk_cache::content_matches("t1", "retry"));
    CHECK(!api::disk_cache::content_matches("t2", "retry"));

    // THE INVALIDATION, and the ORDER of these lines is the test.
    //
    // The memo is dropped whenever the query changes, so a check that wanders
    // off to another query first has already thrown away the entry it meant to
    // catch going stale -- and then passes with the invalidation deleted,
    // which is how the first draft of this test proved nothing. Nothing
    // between the read and the rewrite may touch content_matches.
    //
    // A remembered MISS, against a file that now contains the word:
    write("t2", "the retry queue moved here");
    CHECK(api::disk_cache::content_matches("t2", "retry"));
    // ...and a remembered HIT, against a file that no longer does:
    write("t1", "nothing about queues at all");
    CHECK(!api::disk_cache::content_matches("t1", "retry"));

    // NARROWING. Typing extends the query, and the memo keeps the previous
    // query's MISSES on the argument that a longer query cannot match where a
    // shorter substring of it did not. What it must never keep is a HIT: t1
    // contains "queues", so it matches "q" and does not match "qz", and a
    // carried-forward hit would report the wrong one.
    CHECK(api::disk_cache::content_matches("t1", "q"));
    CHECK(!api::disk_cache::content_matches("t1", "qz"));
    // The kept misses have to be right too: t2 matches every prefix of a
    // phrase it contains, in the order a person types them.
    CHECK(api::disk_cache::content_matches("t2", "m"));
    CHECK(api::disk_cache::content_matches("t2", "mo"));
    CHECK(api::disk_cache::content_matches("t2", "mov"));
    CHECK(api::disk_cache::content_matches("t2", "move"));
    // And a miss under a narrow query must not survive a WIDENING one, which
    // is the direction backspacing goes: "zzq" misses, "q" hits.
    CHECK(!api::disk_cache::content_matches("t1", "zzq"));
    CHECK(api::disk_cache::content_matches("t1", "q"));

    // The FILE is matched case-insensitively; the QUERY is not folded -- the
    // parameter is named lowerQuery and the caller lowercases (the sidebar
    // does). Pinned in both directions because the name is the only thing
    // saying so, and an unfolded query silently matching nothing is the kind
    // of bug that reads as "search is broken for capital letters".
    CHECK(api::disk_cache::content_matches("t1", "queues"));
    CHECK(!api::disk_cache::content_matches("t1", "QUEUES"));
    CHECK(!api::disk_cache::content_matches("t3", "queues"));  // no transcript
    CHECK(!api::disk_cache::content_matches("t1", ""));

    // A wipe is a corpus change too, and it happens with a live memo.
    CHECK(api::disk_cache::content_matches("t2", "retry"));
    api::disk_cache::wipe_all();
    CHECK(!api::disk_cache::content_matches("t2", "retry"));

    unsetenv("HANABI_CACHE_DIR");
}

// --- (1c) the sidebar's deep search matches the CONVERSATION --------------
//
// It used to lowercase the whole cache file and call find() on it. The file is
// a JSON document, so its own field names were in the corpus: `state`, `tag`,
// `preview`, `subtitle`, `folder`, `messages`, `has_more_older` and every
// session id matched every thread that had ever been cached. Title matching
// runs first, so it only fired once the title had missed -- which is exactly
// when a false hit reads as a real deep hit. docs/SEARCH.md S3.
//
// Every assertion below that a STRUCTURE word misses was true in reverse
// before the fix.
static void test_content_search_matches_values_not_the_document() {
    std::printf("test_content_search_matches_values_not_the_document\n");
    std::string dir = "/tmp/hanabi_test_json_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();

    api::Session s;
    s.summary.id = "quota-42";
    s.summary.title = "quota migration";
    s.summary.preview = "week three";
    s.summary.folder = "billing";
    api::Message m;
    m.id = "m1";
    m.role = api::Role::Assistant;
    m.subtitle = "thinking";
    m.text = "the quota ledger reconciled cleanly";
    m.tool_status = "completed";
    s.messages.push_back(m);
    api::Message t;
    t.id = "m2";
    t.role = api::Role::Tool;
    t.text = "make test";
    t.tool_result = "214 passed, 0 failed, xylophone";
    s.messages.push_back(t);
    api::disk_cache::save_transcript(s);

    // What the user said is still found.
    CHECK(api::disk_cache::content_matches("quota-42", "ledger"));
    CHECK(api::disk_cache::content_matches("quota-42", "reconciled cleanly"));
    // Including a tool row's own text, which is a message like any other.
    CHECK(api::disk_cache::content_matches("quota-42", "make test"));

    // The document's structure is not the conversation. Every one of these
    // matched before, on any thread with a cached transcript.
    CHECK(!api::disk_cache::content_matches("quota-42", "state"));
    CHECK(!api::disk_cache::content_matches("quota-42", "tag"));
    CHECK(!api::disk_cache::content_matches("quota-42", "preview"));
    CHECK(!api::disk_cache::content_matches("quota-42", "subtitle"));
    CHECK(!api::disk_cache::content_matches("quota-42", "folder"));
    CHECK(!api::disk_cache::content_matches("quota-42", "starred"));
    CHECK(!api::disk_cache::content_matches("quota-42", "messages"));
    CHECK(!api::disk_cache::content_matches("quota-42", "has_more_older"));
    CHECK(!api::disk_cache::content_matches("quota-42", "version"));
    CHECK(!api::disk_cache::content_matches("quota-42", "created_at"));
    // The session id is written into the file twice and is not a word anybody
    // said.
    CHECK(!api::disk_cache::content_matches("quota-42", "quota-42"));
    // Neither are the values of the fields that are not the body: the folder
    // name, the tool status, the reasoning subtitle.
    CHECK(!api::disk_cache::content_matches("quota-42", "billing"));
    CHECK(!api::disk_cache::content_matches("quota-42", "completed"));
    CHECK(!api::disk_cache::content_matches("quota-42", "thinking"));
    // And tool OUTPUT is not searchable, because it is not persisted at all --
    // the comment that used to sit on this function said it was.
    CHECK(!api::disk_cache::content_matches("quota-42", "xylophone"));

    // Not a blocklist: the same words match when somebody actually said them.
    api::Session s2;
    s2.summary.id = "words";
    api::Message m2;
    m2.id = "m1";
    m2.text = "the state machine stalled; check the folder and the preview";
    s2.messages.push_back(m2);
    api::disk_cache::save_transcript(s2);
    CHECK(api::disk_cache::content_matches("words", "state"));
    CHECK(api::disk_cache::content_matches("words", "folder"));
    CHECK(api::disk_cache::content_matches("words", "preview"));

    // The value is DECODED, not read as it sits on disk: a body with a quote
    // and a newline in it is stored escaped, and a query has neither.
    api::Session s3;
    s3.summary.id = "escapes";
    api::Message m3;
    m3.id = "m1";
    m3.text = "he said \"deploy it\"\nand left";
    s3.messages.push_back(m3);
    api::disk_cache::save_transcript(s3);
    CHECK(api::disk_cache::content_matches("escapes", "said \"deploy it\""));
    CHECK(api::disk_cache::content_matches("escapes", "deploy it\"\nand left"));
    // ...and the escape sequence itself is not text anybody typed.
    CHECK(!api::disk_cache::content_matches("escapes", "\\n"));

    api::disk_cache::wipe_all();
    unsetenv("HANABI_CACHE_DIR");
}

// Swept words are searchable without a transcript, and their marks keep a
// later launch from asking for the same journal again.
static void test_search_digests() {
    std::printf("test_search_digests\n");
    const std::string dir = "/tmp/hanabi_test_digest_" + std::to_string(::getpid());
    const std::string other = dir + "_other";
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();
    api::SessionSummary row;
    row.id = "never-opened";
    row.control_modes = std::vector<std::string>{};
    CHECK(api::disk_cache::record_search_digest(row, "The Quota Shard moved", 40, 40));
    CHECK(api::disk_cache::content_matches(row.id, "quota shard"));
    CHECK(!api::disk_cache::has_transcript(row.id));
    CHECK(api::disk_cache::search_digest_cursor(row.id) == 40);
    CHECK(api::disk_cache::search_digest_current(row.id, 40));
    CHECK(!api::disk_cache::search_digest_current(row.id, 41));
    // A harvest of pure tool noise still advances the head.
    CHECK(api::disk_cache::record_search_digest(row, "", 55, 55));
    CHECK(api::disk_cache::search_digest_cursor(row.id) == 55);
    CHECK(api::disk_cache::record_search_digest(row, "then the ledger closed", 60, 60));

    // A held tail doesn't hide older swept words.
    api::Session tail;
    tail.summary = row;
    tail.messages.push_back(api::Message{"60", api::Role::Assistant, "newest row"});
    api::disk_cache::save_transcript(tail);
    CHECK(api::disk_cache::content_matches(row.id, "quota shard"));
    CHECK(api::disk_cache::total_bytes() > 0);

    // Force a manifest read rather than trusting this process's memory.
    setenv("HANABI_CACHE_DIR", other.c_str(), 1);
    CHECK(api::disk_cache::search_digest_marks().empty());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    CHECK(api::disk_cache::search_digest_cursor(row.id) == 60);
    CHECK(api::disk_cache::load_search_digest(row.id)->find("ledger closed") !=
          std::string::npos);

    api::disk_cache::erase_cached_transcript(row.id);
    CHECK(!api::disk_cache::load_search_digest(row.id));
    CHECK(api::disk_cache::search_digest_marks().empty());
    CHECK(!api::disk_cache::content_matches(row.id, "quota shard"));
    CHECK(api::disk_cache::record_search_digest(row, "words before a wipe", 70, 70));
    api::disk_cache::wipe_all();
    CHECK(api::disk_cache::search_digest_marks().empty());
    CHECK(!api::disk_cache::load_search_digest(row.id));
    std::filesystem::remove_all(dir);
    std::filesystem::remove_all(other);
    unsetenv("HANABI_CACHE_DIR");
}

static void test_cache_wipe_keeps_visible_panes_and_rejects_old_reads() {
    std::printf("test_cache_wipe_keeps_visible_panes_and_rejects_old_reads\n");
    ecs::AppComponent app;
    api::Session left;
    left.summary.id = "left";
    left.messages.push_back(api::Message{"m1", api::Role::User, "draft context"});
    api::Session right;
    right.summary.id = "right";
    right.messages.push_back(api::Message{"m2", api::Role::Assistant, "visible reply"});
    app.panes[0].selectedId = left.summary.id;
    app.panes[0].openSession = left;
    app.panes[0].findOpen = true;
    app.panes[0].findQuery = "draft";
    app.panes[1].selectedId = right.summary.id;
    app.panes[1].openSession = right;
    app.expandedPiles.insert("tool-pile");
    app.expandedMsgs.insert("long-message");
    app.thinkingRows.record("thinking-message", true);
    ecs::model::pane_states().clear();
    auto& state = ecs::model::pane_states().touch(
        ecs::model::pane_key(0, left.summary.id));
    state.replyDraft = "unsent reply";
    state.unreadComputed = true;
    state.unreadFirst = 1;
    state.latch.follow = false;
    app.transcriptCache.put(left);
    app.transcriptCache.put(right);

    const std::uint64_t oldEpoch = api::disk_cache::epoch();
    app.panes[0].diskReadPending = true;
    app.panes[0].diskReadId = left.summary.id;
    app.panes[0].diskReadEpoch = oldEpoch;
    app.clear_transcript_cache();
    api::disk_cache::wipe_all();

    CHECK(app.transcriptCache.empty());
    CHECK(app.panes[0].openSession.has_value());
    CHECK(app.panes[1].openSession.has_value());
    CHECK(app.panes[0].openSession->messages[0].text == "draft context");
    CHECK(app.panes[1].openSession->messages[0].text == "visible reply");
    CHECK(app.panes[0].findOpen && app.panes[0].findQuery == "draft");
    CHECK(app.expandedPiles.count("tool-pile") == 1);
    CHECK(app.expandedMsgs.count("long-message") == 1);
    CHECK(app.thinkingRows.is_open("thinking-message", false));
    const auto* kept = ecs::model::pane_states().peek(
        ecs::model::pane_key(0, left.summary.id));
    CHECK(kept != nullptr && kept->replyDraft == "unsent reply");
    CHECK(kept != nullptr && kept->unreadComputed && kept->unreadFirst == 1);
    CHECK(kept != nullptr && !kept->latch.follow);
    CHECK(!app.panes[0].diskReadPending);
    CHECK(!app.panes[0].accepts_disk_read("left", oldEpoch,
                                         api::disk_cache::epoch()));
}

// --- (2) message-send queue: ordering + per-session draining --------------
// The loader's rule: enqueue when a session is busy; dispatch the FIFO head of
// a FREE session, one per turn. We model "busy" with sendPending/sendSessionId
// (the same fields sending_for() reads) and verify order + independence.
static void test_message_queue_ordering() {
    std::printf("test_message_queue_ordering\n");
    ecs::AppComponent app;

    // Session "s1" has a reply in flight; three sends arrive for it.
    app.sendPending = true;
    app.sendSessionId = "s1";
    CHECK(app.sending_for("s1"));
    app.enqueue_send("s1", "first");
    app.enqueue_send("s1", "second");
    app.enqueue_send("s1", "third");
    // A different, IDLE session gets one send — its queue is independent.
    app.enqueue_send("s2", "other");

    CHECK(app.pending_send_count("s1") == 3);
    CHECK(app.pending_send_count("s2") == 1);

    // While s1 is busy, the loader dispatches nothing FOR s1 but drains s2 (its
    // one queued send) since s2 is free. Emulate the loader's drain predicate.
    auto drain_one = [&](const std::string& openId) -> std::string {
        for (auto it = app.pendingSendQueue.begin();
             it != app.pendingSendQueue.end(); ++it) {
            if (it->sessionId != openId) continue;      // only the open thread
            if (app.sending_for(it->sessionId)) continue;  // busy: keep queued
            std::string p = it->prompt;
            app.pendingSendQueue.erase(it);
            return p;
        }
        return "";
    };

    // Open s2 -> its one send drains.
    CHECK(drain_one("s2") == "other");
    CHECK(app.pending_send_count("s2") == 0);

    // s1 still busy -> nothing drains even when it's the open thread.
    CHECK(drain_one("s1").empty());
    CHECK(app.pending_send_count("s1") == 3);

    // The reply completes -> s1 is free -> sends drain in FIFO order.
    app.sendPending = false;
    app.sendSessionId.clear();
    CHECK(!app.sending_for("s1"));
    CHECK(drain_one("s1") == "first");
    CHECK(drain_one("s1") == "second");
    CHECK(drain_one("s1") == "third");
    CHECK(app.pending_send_count("s1") == 0);
    CHECK(app.pendingSendQueue.empty());
}

static void test_composer_target_prefers_selected_session_over_stale_view() {
    std::printf("test_composer_target_prefers_selected_session_over_stale_view\n");
    ecs::AppComponent app;
    app.view = ecs::SmartView::Chat;
    app.focusedPane = 1;
    app.panes[1].selectedId = "new-tab";
    app.panes[1].openSession.emplace();
    app.panes[1].openSession->summary.id = "stale-tab";
    const api::OutgoingTarget target = app.current_composer_target();
    CHECK(target.pane_index == 1);
    CHECK(target.session_id == "new-tab");
    CHECK(target.draft_key == "new-tab");
}

static void test_outgoing_target_survives_focus_change() {
    std::printf("test_outgoing_target_survives_focus_change\n");
    ecs::AppComponent app;
    app.focusedPane = 0;
    app.panes[0].selectedId = "left";
    app.panes[1].selectedId = "right";
    ecs::model::PaneState state;
    state.attachments.push_back(
        api::Attachment{"/tmp/left.pdf", "left.pdf", "application/pdf", "", 8});
    const api::OutgoingTarget target{0, "left", "left"};
    api::OutgoingMessage message = ecs::model::snapshot_outgoing(
        state, "left-only", target, true);
    app.enqueue_send("left", message);
    app.focusedPane = 1;
    app.panes[0].selectedId = "replacement";
    CHECK(app.pendingSendQueue.size() == 1);
    if (app.pendingSendQueue.size() == 1) {
        const auto& held = app.pendingSendQueue.front().message;
        CHECK(held.target == target);
        CHECK(held.attachments.size() == 1);
        CHECK(held.attachments[0].name == "left.pdf");
    }
}

// sending_for() must cover the streaming paths too (collect + active).
static void test_sending_for_covers_stream() {
    std::printf("test_sending_for_covers_stream\n");
    ecs::AppComponent app;
    CHECK(!app.sending_for("z"));
    app.streamCollecting = true;
    app.streamPendingSession = "z";
    CHECK(app.sending_for("z"));
    app.streamCollecting = false;
    app.streamPendingSession.clear();
    app.streamActive = true;
    app.streamSessionId = "z";
    CHECK(app.sending_for("z"));
    CHECK(!app.sending_for("other"));
}

// --- (3) newest-N windowing still correct ---------------------------------
static void test_newest_n_window() {
    std::printf("test_newest_n_window\n");
    setenv("HANABI_BIG_TRANSCRIPT", "1", 1);
    api::MockClient m;
    // Full transcript (no limit).
    auto full = m.get_session("rbig");
    CHECK(full.ok);
    const size_t total = full.value.messages.size();
    CHECK(total > 40);  // the big fixture is large enough to window
    CHECK(!full.value.has_more_older);  // full load => complete

    // Windowed to newest 10: exactly the LAST 10 messages, in order, with
    // has_more_older set.
    auto win = m.get_session("rbig", 10);
    CHECK(win.ok);
    CHECK(win.value.messages.size() == 10);
    CHECK(win.value.has_more_older);
    // The windowed messages are the tail of the full transcript (same ids,
    // same order — newest-N is a suffix, not a reshuffle).
    for (size_t i = 0; i < 10; ++i) {
        CHECK(win.value.messages[i].id ==
              full.value.messages[total - 10 + i].id);
    }

    // A limit >= total returns everything with has_more_older == false.
    auto all = m.get_session("rbig", static_cast<int>(total) + 100);
    CHECK(all.ok);
    CHECK(all.value.messages.size() == total);
    CHECK(!all.value.has_more_older);
    unsetenv("HANABI_BIG_TRANSCRIPT");
}

// --- (4) settings read from the api ---------------------------------------
static void test_settings_read_mock() {
    std::printf("test_settings_read_mock\n");
    api::MockClient m;
    CHECK(m.supports_settings());
    auto r = m.get_settings();
    CHECK(r.ok);
    CHECK(r.value.ok);
    CHECK(!r.value.user_id.empty());
    CHECK(!r.value.bank_id.empty());
    CHECK(!r.value.raw_json.empty());
    CHECK(r.value.session_count >= 0);
}

// The http adapter's settings config is opt-in but defaults to a reachable
// path; a base-URL-less config is honestly "not ready".
static void test_settings_config_gate() {
    std::printf("test_settings_config_gate\n");
    api::Config c;               // no base_url
    CHECK(!c.settings_ready());  // no base url => not ready
    c.base_url = "https://example.invalid/api";
    CHECK(c.settings_ready());   // default settings_path "/whoami" is set
    c.settings_path.clear();
    CHECK(!c.settings_ready());  // cleared path => opt-out
}

// --- (5) composer footer figures --------------------------------------------
// The composer prints the open thread's size as "~4.2k tokens". Both halves are
// pure: the char->token estimate and the short-count formatting.
static void test_compact_count() {
    std::printf("test_compact_count\n");
    CHECK(fmtutil::compact_count(0) == "0");
    CHECK(fmtutil::compact_count(940) == "940");
    CHECK(fmtutil::compact_count(999) == "999");
    CHECK(fmtutil::compact_count(1000) == "1k");
    CHECK(fmtutil::compact_count(4200) == "4.2k");
    CHECK(fmtutil::compact_count(4999) == "4.9k");   // truncates, never rounds up
    CHECK(fmtutil::compact_count(10500) == "10k");   // no decimal past 10k
    CHECK(fmtutil::compact_count(130000) == "130k");
    // Millions get the decimal thousands get. Without it a 1M-token budget
    // renders every reading from 1.0M to 1.9M as the same "1M".
    CHECK(fmtutil::compact_count(1000000) == "1M");
    CHECK(fmtutil::compact_count(1500000) == "1.5M");
    CHECK(fmtutil::compact_count(1999999) == "1.9M");  // truncates here too
    CHECK(fmtutil::compact_count(2500000) == "2.5M");
    CHECK(fmtutil::compact_count(12500000) == "12M");  // no decimal past 10M
    CHECK(fmtutil::compact_count(-1).empty());
}

static void test_clock_time() {
    std::printf("test_clock_time\n");
    CHECK(fmtutil::clock_time(0).empty());     // unset stamp prints nothing
    CHECK(fmtutil::clock_time(-5).empty());
    const std::string t = fmtutil::clock_time(1700000000);
    CHECK(t.size() == 5);                      // HH:MM
    CHECK(t[2] == ':');
    CHECK(t[0] >= '0' && t[0] <= '2');
    // Whatever the machine's zone, an hour later reads an hour later.
    const std::string later = fmtutil::clock_time(1700000000 + 3600);
    CHECK(later != t);
    CHECK(later.substr(3) == t.substr(3));     // same minute-of-hour
}

// --- (6) find-in-conversation match scanning --------------------------------
// The offsets the highlight paints from. Case-insensitive, non-overlapping.
// --- (6) transcript date rows -----------------------------------------------
// The divider asks two questions of a pair of stamps: are they the same local
// day, and what is that day called. Both are pure, and both are wrong in ways
// a screenshot cannot show — an hours-apart rule that straddles midnight, or a
// zero-padded "August 09".
static void test_day_boundaries_and_labels() {
    std::printf("test_day_boundaries_and_labels\n");
    // Local noon today, so every offset below stays inside the day it means.
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    tm.tm_hour = 12; tm.tm_min = 0; tm.tm_sec = 0; tm.tm_isdst = -1;
    const int64_t noon = static_cast<int64_t>(std::mktime(&tm));

    CHECK(fmtutil::same_local_day(noon, noon + 3600));
    CHECK(fmtutil::same_local_day(noon - 6 * 3600, noon + 6 * 3600));
    // Eleven hours apart, but either side of midnight: a different day.
    CHECK(!fmtutil::same_local_day(noon + 8 * 3600, noon + 19 * 3600));
    CHECK(!fmtutil::same_local_day(noon, noon - 86400));

    CHECK(fmtutil::day_label(noon, noon) == "Today");
    CHECK(fmtutil::day_label(noon + 8 * 3600, noon) == "Today");
    CHECK(fmtutil::day_label(noon - 86400, noon) == "Yesterday");
    CHECK(fmtutil::day_label(0, noon).empty());   // unset stamp names no day

    // Older than yesterday: a named day, no zero-padding, and the year only
    // when it is not this one.
    const std::string old = fmtutil::day_label(noon - 5 * 86400, noon);
    CHECK(old != "Today" && old != "Yesterday");
    CHECK(old.find(", ") != std::string::npos);   // "Monday, August 19"
    CHECK(old.find(" 0") == std::string::npos);   // never "August 09"
    const std::string lastYear = fmtutil::day_label(noon - 400 * 86400, noon);
    CHECK(lastYear.find("20") != std::string::npos);  // carries its year
}

static void test_find_occurrences() {
    std::printf("test_find_occurrences\n");
    using textscan::occurrences;
    CHECK(occurrences("", "x").empty());
    CHECK(occurrences("abc", "").empty());
    CHECK(occurrences("abc", "abcd").empty());        // needle longer than hay
    {
        auto o = occurrences("ledger and Ledger and LEDGER", "ledger");
        CHECK(o.size() == 3);
        if (o.size() == 3) {
            CHECK(o[0] == 0);
            CHECK(o[1] == 11);
            CHECK(o[2] == 22);
        }
    }
    {
        // Non-overlapping: "aa" occurs twice in "aaaa", not three times.
        auto o = occurrences("aaaa", "aa");
        CHECK(o.size() == 2);
        if (o.size() == 2) { CHECK(o[0] == 0); CHECK(o[1] == 2); }
    }
    {
        auto o = occurrences("acct 8842 - ledger $128.60", "LEDGER");
        CHECK(o.size() == 1);
        if (o.size() == 1) CHECK(o[0] == 12);
    }
}

// --- slash-command parsing ------------------------------------------------
static void test_slash_parsing() {
    std::printf("test_slash_parsing\n");
    namespace sl = hanabi::slash;

    // A verb and its argument, verbatim after the space.
    {
        auto p = sl::parse("/btw Why did it refuse?");
        CHECK(p.matched);
        CHECK(p.known);
        CHECK(p.verb == "btw");
        CHECK(p.args == "Why did it refuse?");
    }
    // A verb with the space typed but nothing after it.
    {
        auto p = sl::parse("/btw ");
        CHECK(p.matched);
        CHECK(p.verb == "btw");
        CHECK(p.args.empty());
    }
    // A slash and a space is a sentence, not a command.
    {
        auto p = sl::parse("/ btw");
        CHECK(!p.matched);
    }
    // The slash has to be first: a message that mentions a path is not one.
    CHECK(!sl::parse("see /etc/hosts").matched);
    CHECK(!sl::is_command_text("see /etc/hosts"));
    // A bare slash is a command in progress with no verb yet.
    {
        auto p = sl::parse("/");
        CHECK(p.matched);
        CHECK(p.verb.empty());
        CHECK(!p.known);
    }
    // Case does not decide whether a verb is recognized.
    CHECK(sl::parse("/COMPACT").known);
    // A verb this client does not have is parsed but not known.
    CHECK(sl::parse("/rename").known);
    CHECK(sl::parse("/autocompact").known && sl::parse("/draft").known);

    // The menu offers everything for a bare slash, narrows on the prefix, and
    // has nothing to say once the argument has started.
    CHECK(sl::filter("/").size() == sl::all().size());
    {
        auto rows = sl::filter("/mode");
        CHECK(rows.size() == 2);  // /mode and /model both answer
    }
    CHECK(sl::filter("/zzz").empty());
    CHECK(sl::filter("/model gpt").empty());

    CHECK(sl::completion(*sl::find("model")) == "/model ");
    // /new takes an optional first message now, so completing it leaves the
    // caret past a space with the argument still to type -- the same shape as
    // /btw, and the reason a typed argument is RUN rather than completed away.
    CHECK(sl::completion(*sl::find("new")) == "/new ");
    CHECK(sl::completion(*sl::find("btw")) == "/btw ");

    CHECK(sl::all().size() == 19);
    CHECK(sl::find("clear") != nullptr && sl::find("fast") != nullptr);
    CHECK(sl::btw_title("why?") == "BTW: why?");
    CHECK(sl::btw_title("  why   now?  ") == "BTW: why now?");
    CHECK(sl::btw_title("\xE2\x80\x8B\xE2\x80\xAE\n") == "BTW: Question");
    CHECK(sl::btw_title("what about \xF0\x9F\x94\xA5?") ==
          "BTW: what about \xF0\x9F\x94\xA5?");
    std::string longPrompt(240, 'a');
    CHECK(sl::btw_title(longPrompt).size() == 200);
}

// --- the model menu -------------------------------------------------------
static void test_model_menu() {
    std::printf("test_model_menu\n");
    namespace mm = hanabi::models;

    // The stored default is the first entry, so a fresh install has a real
    // answer rather than an id off the menu.
    CHECK(mm::all().front().id == "default");
    CHECK(mm::display_name("default") == "Server default");

    // Ids are the gateway's own spelling — the exact id has to survive.
    CHECK(mm::index_of("aurora-spark-1.2") < mm::all().size());

    CHECK(mm::display_name("claude-sonnet-5") == "Sonnet 5");
    // An id the curated menu does not carry shows as itself: family routing
    // takes ids this list does not, and a later build may have written one.
    CHECK(mm::display_name("claude-opus-9") == "claude-opus-9");
    // The retired "fast"/"reasoning" tokens were never served by anything;
    // they now read as themselves rather than posing as a real model.
    CHECK(mm::index_of("fast") == mm::all().size());
}

static void test_mock_forks_and_subagent_catalog() {
    std::printf("test_mock_forks_and_subagent_catalog\n");
    api::MockClient mock;
    const auto sourceBefore = mock.get_session("t2");
    CHECK(sourceBefore.ok);
    const std::size_t sourceMessages =
        sourceBefore.ok ? sourceBefore.value.messages.size() : 0;

    const auto fork = mock.fork_with_prompt("t2", "why did it refuse?",
                                            "BTW: why did it refuse?");
    CHECK(fork.ok);
    if (fork.ok) {
        const auto destination = mock.get_session(fork.value);
        CHECK(destination.ok);
        if (destination.ok) {
            CHECK(destination.value.summary.forked_from == "t2");
            CHECK(api::fork_source_of(destination.value.summary) == "t2");
            CHECK(destination.value.summary.title == "BTW: why did it refuse?");
            CHECK(destination.value.messages.size() == sourceMessages + 2);
            CHECK(destination.value.messages.front().kind ==
                  api::EventKind::ForkBoundary);
            CHECK(destination.value.messages.back().role == api::Role::User);
            CHECK(destination.value.messages.back().text ==
                  "why did it refuse?");
            CHECK(destination.value.sub_agents.empty());
            CHECK(destination.value.summary.state == api::ThreadState::Running);
        }
    }
    const auto sourceAfter = mock.get_session("t2");
    CHECK(sourceAfter.ok);
    if (sourceAfter.ok)
        CHECK(sourceAfter.value.messages.size() == sourceMessages);

    const auto bare = mock.fork_session("t2");
    CHECK(bare.ok);
    if (bare.ok) {
        const auto destination = mock.get_session(bare.value);
        CHECK(destination.ok);
        if (destination.ok) {
            CHECK(destination.value.messages.size() == sourceMessages + 1);
            CHECK(destination.value.messages.front().kind ==
                  api::EventKind::ForkBoundary);
        }
        CHECK(destination.value.sub_agents.empty());
        CHECK(destination.value.summary.title ==
              sourceBefore.value.summary.title);
    }

    // No provenance and a row naming itself both read as "not a fork", so
    // the row menu offers no door in either case.
    if (sourceAfter.ok) CHECK(api::fork_source_of(sourceAfter.value.summary).empty());
    api::SessionSummary self;
    self.id = "s1";
    self.forked_from = "s1";
    CHECK(api::fork_source_of(self).empty());
    self.forked_from = "s0";
    CHECK(api::fork_source_of(self) == "s0");

    const auto children = mock.list_subagents(2);
    CHECK(children.ok);
    if (children.ok) {
        CHECK(children.value.size() == 2);
        for (const auto& child : children.value)
            CHECK(!child.parent_id.empty());
        if (!children.value.empty())
            CHECK(mock.get_session(children.value.front().id).ok);
    }
}

// --- (1b) disk cache: the brakes survive a restart ------------------------
// A frozen thread that came back unfrozen from the cache would draw the wrong
// mark and take a message the server will never answer, for the whole window
// between startup and the first refresh. Both cache files share one
// serializer, so both are checked here; and a file written by a build that
// predates these fields must still load, as a thread with no brakes.
static void test_disk_cache_round_trips_the_brakes() {
    std::printf("test_disk_cache_round_trips_the_brakes\n");
    std::string dir = "/tmp/hanabi_test_brakes_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();

    api::SessionSummary frozen;
    frozen.id = "ice";
    frozen.title = "canary cohort rollout";
    frozen.frozen = true;
    frozen.frozen_by = "root7";
    frozen.frozen_reason = "canary owner is reviewing";
    api::SessionSummary paused;
    paused.id = "quiet";
    paused.title = "nightly digest";
    paused.replies_paused = true;
    api::SessionSummary filed;
    filed.id = "filed";
    filed.title = "filed from the web";
    filed.server_archived_at_ms = 1781520000000LL;
    api::disk_cache::save_sessions({frozen, paused, filed});

    auto rows = api::disk_cache::load_sessions();
    CHECK(rows.has_value());
    if (!rows.has_value()) return;
    CHECK(rows->size() == 3);
    if (rows->size() != 3) return;
    CHECK((*rows)[0].frozen);
    CHECK((*rows)[0].frozen_by == "root7");
    CHECK((*rows)[0].frozen_reason == "canary owner is reviewing");
    CHECK(!(*rows)[0].replies_paused);
    CHECK((*rows)[1].replies_paused);
    CHECK(!(*rows)[1].frozen);
    CHECK((*rows)[2].server_archived_at_ms == 1781520000000LL);
    // The whole point of persisting them: the mark and the archive view are
    // right on the first frame, before any refresh has happened.
    CHECK(ecs::model::status_glyph((*rows)[0]) ==
          ecs::model::StatusGlyph::Frozen);
    CHECK(ecs::model::status_glyph((*rows)[1]) ==
          ecs::model::StatusGlyph::Paused);
    CHECK(ecs::model::is_archived((*rows)[2]));

    // The transcript cache uses the same serializer, so it carries them too.
    api::Session s;
    s.summary = frozen;
    s.messages.push_back({"m1", api::Role::User, "hello", 1000, ""});
    s.plan = api::SessionPlan{
        "Ship", {{"s1", "Verify", "running now",
                   api::SessionPlanStep::Status::InProgress}}, 3};
    s.goal = api::SessionGoal{"Ship the fix", "tests pass",
                              api::GoalPhase::Active, "", "user", 2};
    api::disk_cache::save_transcript(s);
    auto back = api::disk_cache::load_transcript("ice");
    CHECK(back.has_value());
    CHECK(back->summary.frozen);
    CHECK(back->summary.frozen_by == "root7");
    CHECK(back->summary.frozen_reason == "canary owner is reviewing");
    CHECK(back->plan.has_value());
    CHECK(back->plan->title == "Ship");
    CHECK(back->plan->current() != nullptr);
    CHECK(back->plan->current()->note == "running now");
    api::PendingAsk parked;
    parked.seq = 41;
    parked.message = "a question the server was still waiting on";
    s.pending_asks.push_back(parked);
    api::disk_cache::save_transcript(s);
    auto reread = api::disk_cache::load_transcript("ice");
    CHECK(reread.has_value());
    CHECK(reread->pending_asks.empty());
    CHECK(back->goal.has_value());
    CHECK(back->goal->objective == "Ship the fix");
    CHECK(back->goal->done_when == "tests pass");

    api::disk_cache::wipe_all();
}

static void test_disk_cache_round_trips_an_unknown_event_row() {
    std::printf("test_disk_cache_round_trips_an_unknown_event_row\n");
    std::string dir = "/tmp/hanabi_test_unknown_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();

    api::Session s;
    s.summary.id = "tag";
    api::Message unknown;
    unknown.id = "4471";
    unknown.role = api::Role::System;
    unknown.kind = api::EventKind::Unsupported;
    unknown.subtitle = "quota_ledger_rebalanced";
    unknown.created_at = 1700000000;
    api::Message spoken;
    spoken.id = "4472";
    spoken.role = api::Role::Assistant;
    spoken.text = "still here";
    s.messages = {unknown, spoken};
    api::disk_cache::save_transcript(s);

    auto back = api::disk_cache::load_transcript("tag");
    CHECK(back.has_value());
    if (!back) return;
    CHECK(back->messages.size() == 2);
    CHECK(back->messages[0].id == "4471");
    CHECK(back->messages[0].kind == api::EventKind::Unsupported);
    CHECK(back->messages[0].role == api::Role::System);
    CHECK(back->messages[0].subtitle == "quota_ledger_rebalanced");
    CHECK(back->messages[0].created_at == 1700000000);
    CHECK(back->messages[1].text == "still here");

    api::disk_cache::wipe_all();
}

// A cache file written before these fields existed has none of the keys. It
// must load as a thread with no brakes rather than failing to load.
static void test_an_old_cache_file_still_loads() {
    std::printf("test_an_old_cache_file_still_loads\n");
    std::string dir = "/tmp/hanabi_test_oldcache_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();

    // Exactly the shape the previous build wrote: nine keys, no brakes.
    const std::string legacy =
        R"({"sessions":[{"id":"old","title":"Before the brakes",)"
        R"("updated_at":1781520000,"status":"idle","preview":"",)"
        R"("state":0,"tag":0,"folder":"","starred":false}]})";
    std::filesystem::create_directories(api::disk_cache::cache_dir());
    const std::string path = api::disk_cache::cache_dir() + "/sessions.json";
    std::ofstream(path) << legacy;

    auto rows = api::disk_cache::load_sessions();
    CHECK(rows.has_value());
    if (!rows.has_value()) return;
    CHECK(rows->size() == 1);
    if (rows->size() != 1) return;
    CHECK((*rows)[0].id == "old");
    CHECK((*rows)[0].title == "Before the brakes");
    CHECK(!(*rows)[0].frozen);
    CHECK((*rows)[0].frozen_by.empty());
    CHECK((*rows)[0].frozen_reason.empty());
    CHECK(!(*rows)[0].replies_paused);
    CHECK((*rows)[0].server_archived_at_ms == 0);
    CHECK(!ecs::model::is_archived((*rows)[0]));

    api::disk_cache::wipe_all();
}

// THE RESTART PATH, end to end: a paused thread must survive a relaunch AND
// the key-absent catalog refresh that immediately follows it.
//
// The sequence that broke it: the cache restores `replies_paused=true`, the
// app paints it, the first poll returns rows with no such key (the server
// never sends it on a summary row), the fresh rows REPLACE the cached ones,
// and the mark is gone -- then the re-save writes the unpaused rows back, so
// the next launch has lost it too. Seeding the overlay from the cache at
// restore time is what closes it, and this walks the whole loop.
static void test_paused_survives_restart_and_the_next_refresh() {
    std::printf("test_paused_survives_restart_and_the_next_refresh\n");
    std::string dir = "/tmp/hanabi_test_restart_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();

    // Launch 1 learned the pause on an attach and saved the catalog.
    api::SessionSummary paused;
    paused.id = "quiet";
    paused.title = "nightly digest";
    paused.replies_paused = true;
    api::SessionSummary other;
    other.id = "busy";
    other.title = "profiling the disk";
    api::disk_cache::save_sessions({paused, other});

    // Launch 2: restore from cache, and SEED the overlay from what it carries.
    ecs::AppComponent app;
    auto restored = api::disk_cache::load_sessions();
    CHECK(restored.has_value());
    if (!restored.has_value()) return;
    app.seed_attach_brakes_from(*restored);
    app.overlay_attach_brakes(*restored);
    CHECK((*restored)[0].replies_paused);
    CHECK(ecs::model::status_glyph((*restored)[0]) ==
          ecs::model::StatusGlyph::Paused);

    // The first poll of the new launch. The server sends no such key -- this
    // is exactly what the real catalog looks like -- and these rows replace
    // the restored ones.
    std::vector<api::SessionSummary> fresh;
    api::SessionSummary q;
    q.id = "quiet";
    q.title = "nightly digest";
    api::SessionSummary b;
    b.id = "busy";
    b.title = "profiling the disk";
    fresh.push_back(q);
    fresh.push_back(b);
    CHECK(!fresh[0].replies_paused);  // the wire really is silent
    app.overlay_attach_brakes(fresh);
    CHECK(fresh[0].replies_paused);   // ...and the overlay speaks for it
    CHECK(!fresh[1].replies_paused);  // without inventing one for anyone else
    CHECK(ecs::model::status_glyph(fresh[0]) ==
          ecs::model::StatusGlyph::Paused);

    // The re-save writes the OVERLAID rows, so launch 3 starts where launch 2
    // did rather than losing the flag one launch later.
    api::disk_cache::save_sessions(fresh);
    auto again = api::disk_cache::load_sessions();
    CHECK(again.has_value());
    if (!again.has_value()) return;
    CHECK((*again)[0].replies_paused);

    // A resume clears it everywhere: the set, the catalog, and the next save.
    app.replace_sessions(std::vector<api::SessionSummary>(*again));
    app.apply_attach_brakes("quiet", ecs::AppComponent::AttachBrakes{});
    CHECK(app.attachPausedIds.empty());
    std::vector<api::SessionSummary> after = app.sessions;
    app.overlay_attach_brakes(after);
    CHECK(!after[0].replies_paused);

    api::disk_cache::wipe_all();
}


// THE CATALOG IS WHAT THE UI READS. `brake_for` is handed
// `app.find_summary(id)`, not the pane's own copy -- so an attach fact that
// stays on `Session::summary` changes nothing anybody can see. This is the
// stale-row race a live client hits whenever a freeze lands between two polls.
static void test_an_attach_freeze_reaches_the_catalog_row() {
    std::printf("test_an_attach_freeze_reaches_the_catalog_row\n");
    ecs::AppComponent app;

    // The catalog, as the last poll left it: running, no freeze.
    api::SessionSummary stale;
    stale.id = "bz6";
    stale.title = "frozen since the last poll";
    stale.state = api::ThreadState::Running;
    std::vector<api::SessionSummary> rows{stale};
    app.replace_sessions(std::move(rows));
    CHECK(app.find_summary("bz6") != nullptr);
    CHECK(!app.find_summary("bz6")->frozen);
    CHECK(!ecs::model::brake_for("bz6", app.find_summary("bz6"), nullptr)
               .engaged);

    // The attach says otherwise, and it is the fresher answer.
    ecs::AppComponent::AttachBrakes frozen;
    frozen.frozen = true;
    frozen.frozen_by = "bz6";
    frozen.frozen_reason = "frozen after the catalog was read";
    app.apply_attach_brakes("bz6", frozen);

    // The CATALOG row carries it now -- which is what the composer reads.
    const api::SessionSummary* row = app.find_summary("bz6");
    CHECK(row != nullptr);
    if (row == nullptr) return;
    CHECK(row->frozen);
    CHECK(row->frozen_reason == "frozen after the catalog was read");
    CHECK(ecs::model::status_glyph(*row) == ecs::model::StatusGlyph::Frozen);
    const ecs::model::Brake b = ecs::model::brake_for("bz6", row, nullptr);
    CHECK(b.engaged);
    CHECK(b.refuses_input);

    // ...and the NEXT LIVE POLL is allowed to take it away again. `frozen` is
    // a summary-row key, so a row that arrives without it is the server
    // AFFIRMING the thread is not frozen -- not a row that simply cannot
    // speak. Re-applying the remembered freeze here would outvote the server
    // and pin a brake the user could never clear, which is why the sticky
    // overlay covers `replies_paused` and nothing else.
    std::vector<api::SessionSummary> poll{stale};
    CHECK(!poll[0].frozen);
    app.overlay_attach_brakes(poll);
    CHECK(!poll[0].frozen);
    app.replace_sessions(std::move(poll));
    CHECK(!app.find_summary("bz6")->frozen);
    CHECK(!ecs::model::brake_for("bz6", app.find_summary("bz6"), nullptr)
               .engaged);

    // A reattach thaw clears it on the spot too, without waiting for a poll.
    app.apply_attach_brakes("bz6", frozen);
    CHECK(app.find_summary("bz6")->frozen);
    app.apply_attach_brakes("bz6", ecs::AppComponent::AttachBrakes{});
    CHECK(!app.find_summary("bz6")->frozen);
    CHECK(app.find_summary("bz6")->frozen_by.empty());
    CHECK(!ecs::model::brake_for("bz6", app.find_summary("bz6"), nullptr)
               .engaged);
}

// A thread the server refused to attach reads as FAILED on its catalog row --
// the sidebar and the tab strip both read `find_summary` -- and keeps reading
// so across the next catalog replacement, until an attach succeeds.
static void test_a_refused_attach_reads_as_failed_in_the_list() {
    std::printf("test_a_refused_attach_reads_as_failed_in_the_list\n");
    ecs::AppComponent app;

    api::SessionSummary row;
    row.id = "t3";
    row.title = "style guide written";
    row.state = api::ThreadState::Unknown;
    row.tag = api::ThreadTag::Done;
    row.preview = "three variants";
    std::vector<api::SessionSummary> rows{row};
    app.replace_sessions(std::move(rows));
    CHECK(ecs::model::status_glyph(*app.find_summary("t3")) ==
          ecs::model::StatusGlyph::Done);

    // The refusal is typed, not a string the loader would have to sniff.
    const auto refused = api::Result<api::Session>::refusal("attach refused: x");
    CHECK(!refused.ok);
    CHECK(refused.refused);
    CHECK(!api::Result<api::Session>::failure("timed out").refused);

    app.apply_attach_refusal("t3", refused.error);
    const api::SessionSummary* s = app.find_summary("t3");
    CHECK(s != nullptr);
    if (s == nullptr) return;
    CHECK(s->tag == api::ThreadTag::Failed);
    CHECK(ecs::model::status_glyph(*s) == ecs::model::StatusGlyph::Blocked);
    CHECK(ecs::model::in_blocked_view(*s));
    CHECK(s->preview == "attach refused: x");
    CHECK(app.is_refused("t3"));

    // The next list poll knows nothing about it and must not wash it away.
    std::vector<api::SessionSummary> poll{row};
    app.overlay_attach_refusals(poll);
    app.replace_sessions(std::move(poll));
    CHECK(app.find_summary("t3")->tag == api::ThreadTag::Failed);
    CHECK(ecs::model::status_glyph(*app.find_summary("t3")) ==
          ecs::model::StatusGlyph::Blocked);

    // A successful attach lifts it, and the poll after that reads clean.
    app.clear_attach_refusal("t3");
    CHECK(!app.is_refused("t3"));
    std::vector<api::SessionSummary> clean{row};
    app.overlay_attach_refusals(clean);
    app.replace_sessions(std::move(clean));
    CHECK(app.find_summary("t3")->tag == api::ThreadTag::Done);
    CHECK(ecs::model::status_glyph(*app.find_summary("t3")) ==
          ecs::model::StatusGlyph::Done);
}

static api::SessionSummary refusal_fixture_row(const char* id,
                                               api::ThreadTag tag,
                                               const char* preview) {
    api::SessionSummary row;
    row.id = id;
    row.title = "style guide written";
    row.state = api::ThreadState::Unknown;
    row.tag = tag;
    row.preview = preview;
    return row;
}

static void test_a_lifted_refusal_restores_the_row_before_the_next_poll() {
    std::printf("test_a_lifted_refusal_restores_the_row_before_the_next_poll\n");
    ecs::AppComponent app;
    const api::SessionSummary row =
        refusal_fixture_row("t3", api::ThreadTag::Done, "three variants");
    app.replace_sessions({row});
    api::Session open;
    open.summary = row;
    app.panes[0].selectedId = "t3";
    app.panes[0].openSession = open;

    app.apply_attach_refusal("t3", "attach refused: x");
    CHECK(app.find_summary("t3")->tag == api::ThreadTag::Failed);
    CHECK(app.find_summary("t3")->preview == "attach refused: x");
    CHECK(app.panes[0].openSession->summary.tag == api::ThreadTag::Failed);
    CHECK(*app.attach_refusal_reason("t3") == "attach refused: x");

    const std::uint64_t before = app.sessionCatalogRevision;
    app.clear_attach_refusal("t3");
    CHECK(!app.is_refused("t3"));
    CHECK(app.attach_refusal_reason("t3") == nullptr);
    CHECK(app.sessionCatalogRevision != before);
    const api::SessionSummary* s = app.find_summary("t3");
    CHECK(s->tag == api::ThreadTag::Done);
    CHECK(s->state == api::ThreadState::Unknown);
    CHECK(s->preview == "three variants");
    CHECK(ecs::model::status_glyph(*s) == ecs::model::StatusGlyph::Done);
    CHECK(app.panes[0].openSession->summary.tag == api::ThreadTag::Done);
    CHECK(app.panes[0].openSession->summary.preview == "three variants");

    app.clear_attach_refusal("t3");
    CHECK(app.find_summary("t3")->tag == api::ThreadTag::Done);
}

static void test_a_poll_under_a_refusal_refreshes_what_the_lift_restores() {
    std::printf(
        "test_a_poll_under_a_refusal_refreshes_what_the_lift_restores\n");
    ecs::AppComponent app;
    app.replace_sessions(
        {refusal_fixture_row("t3", api::ThreadTag::Done, "three variants")});
    app.apply_attach_refusal("t3", "attach refused: x");

    std::vector<api::SessionSummary> poll{
        refusal_fixture_row("t3", api::ThreadTag::Review, "now a review")};
    app.overlay_attach_refusals(poll);
    app.replace_sessions(std::move(poll));
    CHECK(app.find_summary("t3")->tag == api::ThreadTag::Failed);
    CHECK(app.find_summary("t3")->preview == "attach refused: x");

    app.apply_attach_refusal("t3", "attach refused: y");
    CHECK(app.find_summary("t3")->preview == "attach refused: y");

    app.clear_attach_refusal("t3");
    CHECK(app.find_summary("t3")->tag == api::ThreadTag::Review);
    CHECK(app.find_summary("t3")->preview == "now a review");
}

static void test_a_refusal_reaches_a_child_row_and_survives_its_poll() {
    std::printf("test_a_refusal_reaches_a_child_row_and_survives_its_poll\n");
    ecs::AppComponent app;
    app.replace_subagent_sessions(
        {refusal_fixture_row("c1", api::ThreadTag::Done, "child done")});
    const std::uint64_t seeded = app.subagentCatalogRevision;

    app.apply_attach_refusal("c1", "attach refused: child");
    CHECK(app.subagentCatalogRevision != seeded);
    CHECK(app.find_summary("c1")->tag == api::ThreadTag::Failed);
    CHECK(ecs::model::status_glyph(*app.find_summary("c1")) ==
          ecs::model::StatusGlyph::Blocked);

    std::vector<api::SessionSummary> poll{
        refusal_fixture_row("c1", api::ThreadTag::Done, "child done")};
    app.overlay_attach_refusals(poll);
    app.replace_subagent_sessions(std::move(poll));
    CHECK(app.find_summary("c1")->tag == api::ThreadTag::Failed);

    const std::uint64_t projected = app.subagentCatalogRevision;
    app.clear_attach_refusal("c1");
    CHECK(app.subagentCatalogRevision != projected);
    CHECK(app.find_summary("c1")->tag == api::ThreadTag::Done);
    CHECK(app.find_summary("c1")->preview == "child done");
}

static void test_archived_children_park_on_disk_until_somebody_names_them() {
    std::printf("test_archived_children_park_on_disk_until_somebody_names_them\n");
    ecs::AppComponent app;
    const auto kid = [](const char* id, const char* parent, bool archived) {
        api::SessionSummary s;
        s.id = id;
        s.title = id;
        s.parent_id = parent;
        s.server_archived_at_ms = archived ? 5000 : 0;
        return s;
    };
    auto working = kid("working", "p", true);
    working.state = api::ThreadState::Running;
    auto frozen = kid("frozen", "p", true);
    frozen.frozen = true;
    auto guarded = kid("guarded", "p", true);
    guarded.control_modes = std::vector<std::string>{"sensitive"};
    auto asking = kid("asking", "p", true);
    asking.asking = true;
    app.replace_subagent_sessions({kid("old", "p", true), kid("live", "p", false),
                                   working, frozen, guarded, asking,
                                   kid("orphan", "", true)});
    // Only the quiet archived child goes to the file. Work, a brake, a
    // question, a refused set and a child with no parent stay hot,
    // because a frame reads the first four and nobody could hand the
    // last one back.
    CHECK(app.coldChildren.size() == 1);
    CHECK(app.subagentSessions.size() == 6);
    CHECK(app.child_catalog_size() == 7);
    CHECK(app.coldChildren.child_count("p") == 1);
    // Catalog order survives the split, and one named child hydrates.
    CHECK(app.find_summary("old") != nullptr);
    CHECK(app.find_summary("old")->catalog_order == 0);
    CHECK(app.subagentSessions.front().catalog_order == 1);
    // A refusal promotes it before writing, so the single writer still
    // sees it and the file doesn't keep a stale copy.
    app.apply_attach_refusal("old", "attach refused: child");
    CHECK(app.coldChildren.size() == 0);
    CHECK(app.subagentSessions.front().id == "old");
    CHECK(app.subagentSessions.front().tag == api::ThreadTag::Failed);
    app.clear_attach_refusal("old");
    // Clearing is both halves.
    app.clear_subagent_sessions();
    CHECK(app.child_catalog_size() == 0);
}

static void test_the_saved_catalog_never_carries_a_refusal() {
    std::printf("test_the_saved_catalog_never_carries_a_refusal\n");
    ecs::AppComponent app;
    app.replace_sessions(
        {refusal_fixture_row("t3", api::ThreadTag::Done, "three variants"),
         refusal_fixture_row("t4", api::ThreadTag::Review, "untouched")});
    app.apply_attach_refusal("t3", "attach refused: x");

    const auto saved = app.catalog_without_refusals();
    CHECK(saved.size() == 2);
    CHECK(saved[0].tag == api::ThreadTag::Done);
    CHECK(saved[0].state == api::ThreadState::Unknown);
    CHECK(saved[0].preview == "three variants");
    CHECK(saved[1].tag == api::ThreadTag::Review);
    CHECK(saved[1].preview == "untouched");
    CHECK(app.find_summary("t3")->tag == api::ThreadTag::Failed);

    ecs::AppComponent restarted;
    std::vector<api::SessionSummary> fromDisk = saved;
    restarted.overlay_attach_refusals(fromDisk);
    restarted.replace_sessions(std::move(fromDisk));
    CHECK(restarted.find_summary("t3")->tag == api::ThreadTag::Done);
    CHECK(!restarted.is_refused("t3"));
}

static void test_a_failed_transcript_fetch_keeps_its_reason_and_retry() {
    std::printf("test_a_failed_transcript_fetch_keeps_its_reason_and_retry\n");
    ecs::AppComponent app;
    app.replace_sessions(
        {refusal_fixture_row("t3", api::ThreadTag::Done, "three variants")});

    app.note_transcript_fetch_failure("t3", "the socket closed", false);
    CHECK(app.transcript_fetch_failure("t3") != nullptr);
    CHECK(app.transcript_fetch_failure("t3")->why == "the socket closed");
    CHECK(!app.transcript_fetch_failure("t3")->history);
    CHECK(!app.is_refused("t3"));

    // A refused backward page is both facts at once. Projecting the
    // refusal must not lose which read Retry owes.
    app.note_transcript_fetch_failure("t3", "page refused: no", true,
                                      /*history=*/true);
    CHECK(app.is_refused("t3"));
    CHECK(app.transcript_fetch_failure("t3")->why == "page refused: no");
    CHECK(app.transcript_fetch_failure("t3")->history);

    // An attach that merely answers lifts the row, not the missing
    // transcript. Only landing that transcript clears the banner.
    app.clear_attach_refusal("t3");
    CHECK(!app.is_refused("t3"));
    CHECK(app.transcript_fetch_failure("t3") != nullptr);
    app.clear_transcript_fetch_failure("t3");
    CHECK(app.transcript_fetch_failure("t3") == nullptr);

    app.note_transcript_fetch_failure("t3", "", false);
    CHECK(!app.transcript_fetch_failure("t3")->why.empty());
}

// COLD START, then a thaw that happened while the app was closed. The cache
// remembers a freeze; the first live poll does not. The server wins: the mark
// goes, the brake lifts, and the re-save must not write the freeze back --
// otherwise the stale brake reappears on every launch forever.
static void test_a_server_thaw_beats_a_cached_freeze() {
    std::printf("test_a_server_thaw_beats_a_cached_freeze\n");
    std::string dir = "/tmp/hanabi_test_thaw_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();

    api::SessionSummary cached;
    cached.id = "ice";
    cached.title = "canary cohort rollout";
    cached.frozen = true;
    cached.frozen_by = "ice";
    cached.frozen_reason = "under review by the canary owner";
    api::SessionSummary alsoPaused;
    alsoPaused.id = "quiet";
    alsoPaused.title = "nightly digest";
    alsoPaused.replies_paused = true;
    api::disk_cache::save_sessions({cached, alsoPaused});

    // Launch: the cached rows paint immediately, freeze and all.
    ecs::AppComponent app;
    auto restored = api::disk_cache::load_sessions();
    CHECK(restored.has_value());
    if (!restored.has_value()) return;
    app.seed_attach_brakes_from(*restored);
    app.overlay_attach_brakes(*restored);
    CHECK((*restored)[0].frozen);
    CHECK(ecs::model::status_glyph((*restored)[0]) ==
          ecs::model::StatusGlyph::Frozen);
    app.replace_sessions(std::vector<api::SessionSummary>(*restored));

    // The first live poll: the thread was thawed while the app was closed, so
    // the row simply has no `frozen`.
    std::vector<api::SessionSummary> live;
    api::SessionSummary thawed;
    thawed.id = "ice";
    thawed.title = "canary cohort rollout";
    thawed.state = api::ThreadState::Running;
    api::SessionSummary quiet;
    quiet.id = "quiet";
    quiet.title = "nightly digest";
    live.push_back(thawed);
    live.push_back(quiet);
    app.overlay_attach_brakes(live);

    // The freeze is GONE -- the seed did not resurrect it...
    CHECK(!live[0].frozen);
    CHECK(live[0].frozen_by.empty());
    CHECK(ecs::model::status_glyph(live[0]) !=
          ecs::model::StatusGlyph::Frozen);
    CHECK(!ecs::model::brake_for("ice", &live[0], nullptr).engaged);
    // ...while the pause, which no row can carry, is still there.
    CHECK(live[1].replies_paused);
    CHECK(ecs::model::status_glyph(live[1]) ==
          ecs::model::StatusGlyph::Paused);

    app.replace_sessions(std::vector<api::SessionSummary>(live));
    CHECK(!app.find_summary("ice")->frozen);
    CHECK(!ecs::model::brake_for("ice", app.find_summary("ice"), nullptr)
               .engaged);

    // The re-save writes the THAWED row, so the next launch starts clean
    // rather than reviving the freeze from disk.
    api::disk_cache::save_sessions(app.sessions);
    auto next = api::disk_cache::load_sessions();
    CHECK(next.has_value());
    if (!next.has_value()) return;
    for (const auto& s : *next) {
        if (s.id == "ice") CHECK(!s.frozen);
        if (s.id == "quiet") CHECK(s.replies_paused);
    }

    api::disk_cache::wipe_all();
}

// A catalog row can never carry `channel_replies_paused` -- it is a
// `WireState` key with no `WireSessionSummary` equivalent -- so the MOCK must
// not project one either. A fixture that leaks it would let the no-attach path
// look tested when the real client can never reach that state.
static void test_the_mock_catalog_cannot_carry_paused() {
    std::printf("test_the_mock_catalog_cannot_carry_paused\n");
    setenv("HANABI_BRAKES_DEMO", "1", 1);
    api::MockClient mock;

    // WITHOUT an attach: every row is unpaused, bz2 included.
    auto listed = mock.list_sessions();
    CHECK(listed.ok);
    bool sawBz2 = false;
    for (const auto& s : listed.value) {
        CHECK(!s.replies_paused);
        if (s.id == "bz2") sawBz2 = true;
    }
    CHECK(sawBz2);
    for (const auto& s : listed.value)
        if (s.id == "bz2")
            CHECK(ecs::model::status_glyph(s) !=
                  ecs::model::StatusGlyph::Paused);

    // The ATTACH is where the flag lives, and it does carry it.
    auto opened = mock.get_session("bz2");
    CHECK(opened.ok);
    CHECK(opened.value.summary.replies_paused);

    // Attach -> overlay -> the row, which is the only route there is.
    ecs::AppComponent app;
    app.replace_sessions(std::vector<api::SessionSummary>(listed.value));
    CHECK(!app.find_summary("bz2")->replies_paused);
    ecs::AppComponent::AttachBrakes brakes;
    brakes.replies_paused = true;
    app.apply_attach_brakes("bz2", brakes);
    CHECK(app.find_summary("bz2")->replies_paused);
    CHECK(ecs::model::status_glyph(*app.find_summary("bz2")) ==
          ecs::model::StatusGlyph::Paused);

    // And it survives the next refresh, which still says nothing.
    auto again = mock.list_sessions();
    CHECK(again.ok);
    app.overlay_attach_brakes(again.value);
    for (const auto& s : again.value)
        if (s.id == "bz2") CHECK(s.replies_paused);

    // The freeze is NOT stripped: it is a real summary-row key, and bz1 is
    // frozen on the row with no attach at all.
    bool sawFrozen = false;
    for (const auto& s : again.value)
        if (s.id == "bz1") {
            CHECK(s.frozen);
            sawFrozen = true;
        }
    CHECK(sawFrozen);
    unsetenv("HANABI_BRAKES_DEMO");
}

// ── spec 115 in the mock: the server's refusals, null-unsets-one-knob, the
// echo as the merged layer, and that a change is counted as outbound ──────
static void test_mock_patch_session_options_follows_the_server_rules() {
    std::printf("test_mock_patch_session_options_follows_the_server_rules\n");
    api::MockClient m;
    using P = api::SessionOptionsPatch;
    const int before = api::MockClient::outbound_calls().load();

    // Refusals, in the server's terms, and nothing changes.
    // ...and each is a TYPED refusal (the server said no), never the unknown
    // outcome a dry socket would be.
    for (auto r : {m.patch_session_options("t2", P{}),
                   m.patch_session_options("t2", P::set_effort("turbo")),
                   m.patch_session_options("t2", P::set_model("not-a-model")),
                   m.patch_session_options("nope", P::set_effort("low"))}) {
        CHECK(!r.ok);
        CHECK(r.refused);
    }
    {
        auto s = m.get_session("t2");
        CHECK(s.ok && !s.value.model.model_pinned && s.value.model.requested_effort.empty());
    }

    // Set model: pinned, echo carries it, effort untouched (empty).
    auto r1 = m.patch_session_options("t2", P::set_model("claude-sonnet-5"));
    CHECK(r1.ok && r1.value.model == "claude-sonnet-5" && r1.value.effort.empty());
    // Set effort: the echo is the MERGED layer -- the model pin survives.
    auto r2 = m.patch_session_options("t2", P::set_effort("xhigh"));
    CHECK(r2.ok && r2.value.model == "claude-sonnet-5" && r2.value.effort == "xhigh");
    // Unset the model only: effort survives; the resolved model falls back
    // to the harness default and is no longer a pin.
    auto r3 = m.patch_session_options("t2", P::unset_model());
    CHECK(r3.ok && r3.value.model.empty() && r3.value.effort == "xhigh");
    {
        auto s = m.get_session("t2");
        CHECK(s.ok && !s.value.model.model_pinned);
        CHECK(s.value.model.requested == s.value.model.harness_default);
        CHECK(s.value.model.requested_effort == "xhigh");
    }
    // Unset the effort only.
    auto r4 = m.patch_session_options("t2", P::unset_effort());
    CHECK(r4.ok && r4.value.model.empty() && r4.value.effort.empty());

    // Another session was never touched.
    {
        auto s = m.get_session("t9");
        CHECK(s.ok && !s.value.model.model_pinned && s.value.model.requested_effort.empty());
    }
    // Every attempt -- refused or not -- was an outbound call.
    CHECK(api::MockClient::outbound_calls().load() == before + 8);
}

// A create's launch tuning becomes the NEW session's own (what the panel and
// expect_backend_tuning read); a message to an existing session carries a
// launch field too (every OutgoingMessage has one) and it changes nothing.
static void test_mock_create_records_the_launch_tuning_and_send_ignores_it() {
    std::printf("test_mock_create_records_the_launch_tuning_and_send_ignores_it\n");
    api::MockClient m;
    api::StreamSink sink;
    api::OutgoingMessage kick;
    kick.text = "start the regional backfill.";
    kick.launch = api::LaunchTuning{"claude-opus-5", "low"};
    auto created = m.create_with_message(kick, sink);
    CHECK(created.ok && !created.value.session_id.empty());
    {
        auto s = m.get_session(created.value.session_id);
        CHECK(s.ok && s.value.model.model_pinned);
        CHECK(s.value.model.requested == "claude-opus-5");
        CHECK(s.value.model.requested_effort == "low");
    }
    // Neither knob: the new session is untuned.
    api::OutgoingMessage plain;
    plain.text = "plain";
    auto created2 = m.create_with_message(plain, sink);
    CHECK(created2.ok);
    {
        auto s = m.get_session(created2.value.session_id);
        CHECK(s.ok && !s.value.model.model_pinned && s.value.model.requested_effort.empty());
    }
    // A send to an EXISTING session with a launch field set: untouched.
    api::OutgoingMessage follow;
    follow.text = "and now this";
    follow.launch = api::LaunchTuning{"gpt-5.5", "max"};
    (void)m.send_message(created2.value.session_id, follow);
    {
        auto s = m.get_session(created2.value.session_id);
        CHECK(s.ok && !s.value.model.model_pinned && s.value.model.requested_effort.empty());
    }
    CHECK(!m.get_session("t2").value.model.model_pinned);
}

// A backend whose create has no place for tuning (the base Client's legacy
// path) REFUSES a tuned kickoff before any create -- it does not start an
// untuned thread as if nothing had been asked -- and still creates an
// untuned one.
namespace {
struct LegacyCreateClient : api::Client {
    int creates = 0;
    api::Result<std::vector<api::SessionSummary>> list_sessions() override {
        return api::Result<std::vector<api::SessionSummary>>::success({});
    }
    api::Result<api::Session> get_session(const std::string&) override {
        return api::Result<api::Session>::failure("none");
    }
    std::string backend_label() const override { return "legacy"; }
    api::Result<std::string> create_session(const std::string&) override {
        ++creates;
        return api::Result<std::string>::success("legacy-1");
    }
};
}  // namespace

static void test_legacy_create_refuses_tuning_and_still_creates_untuned() {
    std::printf("test_legacy_create_refuses_tuning_and_still_creates_untuned\n");
    LegacyCreateClient c;
    api::StreamSink sink;
    api::OutgoingMessage tuned;
    tuned.text = "go";
    tuned.launch = api::LaunchTuning{"", "low"};
    auto refused = c.create_with_message(tuned, sink);
    // A known, local outcome: the Result is ok, the outcome says not
    // created, and the failure is a definite Rejected -- so the verdict
    // is "nothing was created" with a retry, never "we never heard".
    CHECK(refused.ok);
    CHECK(!refused.value.created);
    CHECK(refused.value.create_failure.kind == api::SendFailureKind::Rejected);
    CHECK(refused.value.create_failure.message.find("model or effort") !=
          std::string::npos);
    CHECK(c.creates == 0);
    {
        const api::CreateVerdict v = api::classify_create(refused);
        CHECK(v.disposition == api::CreateDisposition::NotCreatedRejected);
        CHECK(v.restore_draft);
        CHECK(v.offer_retry);
        CHECK(v.notice.find("nothing was created") != std::string::npos);
        CHECK(v.notice.find("never heard") == std::string::npos);
    }
    api::OutgoingMessage plain;
    plain.text = "go";
    auto made = c.create_with_message(plain, sink);
    CHECK(made.ok && made.value.session_id == "legacy-1");
    CHECK(c.creates == 1);
}

// The mock's `models` menu: one native row, the catalog (or the fixture's
// HANABI_MOCK_MODELS list), the harness default marked, five efforts each.
static void test_mock_model_menu_is_the_catalog_with_the_default_marked() {
    std::printf("test_mock_model_menu_is_the_catalog_with_the_default_marked\n");
    api::MockClient m;
    CHECK(m.supports_model_menu());
    auto r = m.model_menu();
    CHECK(r.ok && r.value.harnesses.size() == 1);
    const auto* native = r.value.row_for("native");
    CHECK(native != nullptr && !native->models.empty());
    int defaults = 0;
    for (const auto& e : native->models) {
        if (e.is_default) ++defaults;
        CHECK(e.efforts.size() == 5 && e.effort_default == "high");
        CHECK(!e.name.empty());
    }
    CHECK(defaults == 1);
    bool hasOpus = false;
    for (const auto& e : native->models)
        if (e.key == "claude-opus-5" && e.is_default) hasOpus = true;
    CHECK(hasOpus);
}

// "Compact now" against the mock: the send proves SENT and the receipt is
// the pending slot; the next streamed turn takes it up in the server's
// order (compact_applied -> compacting -> compacted); a keyed repeat while
// pending is a no-op and a keyed repeat AFTER the compaction ran queues
// nothing; a fresh key is a fresh request; a busy session still queues.
static void test_mock_compact_queues_then_the_next_turn_takes_it_up() {
    std::printf("test_mock_compact_queues_then_the_next_turn_takes_it_up\n");
    api::MockClient m;
    api::MockClient::compact_keys_seen().clear();
    api::MockClient::compact_sends().clear();
    CHECK(m.supports_compact());
    CHECK(!m.get_session("t2").value.pending_compaction.has_value());

    api::CompactionRequest req;
    req.idempotency_key = "gesture-1";
    auto sent = m.compact_session("t2", req);
    CHECK(sent.ok && sent.value == "gesture-1");
    // SENT is not queued: the authoritative fact is the slot.
    auto s1 = m.get_session("t2");
    CHECK(s1.ok && s1.value.pending_compaction.has_value());
    CHECK(s1.value.pending_compaction->apply == "after_tool_round");
    CHECK(!s1.value.pending_compaction->has_instructions);
    // The same gesture again while pending: a no-op (still one slot).
    CHECK(m.compact_session("t2", req).ok);
    CHECK(m.get_session("t2").value.pending_compaction->request == 1);
    CHECK(api::MockClient::compact_sends().size() == 2);

    // The next turn takes it up, in order.
    std::vector<api::StreamEventKind> seen;
    api::StreamSink sink;
    sink.on_event = [&](const api::StreamEvent& ev) { seen.push_back(ev.kind); };
    api::OutgoingMessage msg;
    msg.text = "carry on";
    m.send_message_streaming("t2", msg, sink);
    auto applied = std::find(seen.begin(), seen.end(), api::StreamEventKind::CompactApplied);
    auto compacting = std::find(seen.begin(), seen.end(), api::StreamEventKind::Compacting);
    auto compacted = std::find(seen.begin(), seen.end(), api::StreamEventKind::Compacted);
    CHECK(applied != seen.end() && compacting != seen.end() && compacted != seen.end());
    CHECK(applied < compacting && compacting < compacted);
    auto s2 = m.get_session("t2");
    CHECK(s2.ok && !s2.value.pending_compaction.has_value());
    bool marker = false;
    for (const auto& mm : s2.value.messages)
        if (mm.kind == api::EventKind::Compaction && mm.id.find("-cq") != std::string::npos)
            marker = true;
    CHECK(marker);

    // The SAME key after the compaction ran: answered, queues nothing.
    CHECK(m.compact_session("t2", req).ok);
    CHECK(!m.get_session("t2").value.pending_compaction.has_value());
    // A fresh gesture (fresh key) queues again, with its steering noted.
    api::CompactionRequest req2;
    req2.idempotency_key = "gesture-2";
    req2.apply = "end_of_turn";
    req2.instructions = "keep the harvest numbers";
    CHECK(m.compact_session("t2", req2).ok);
    auto s3 = m.get_session("t2");
    CHECK(s3.ok && s3.value.pending_compaction.has_value());
    CHECK(s3.value.pending_compaction->apply == "end_of_turn");
    CHECK(s3.value.pending_compaction->has_instructions);
    // A missing key is the client's defect, refused before anything is queued.
    api::CompactionRequest bare;
    auto r = m.compact_session("t2", bare);
    CHECK(!r.ok && !r.refused);
    CHECK(m.get_session("t2").value.pending_compaction->request == 2);  // unchanged
    api::MockClient::compact_keys_seen().clear();
    api::MockClient::compact_sends().clear();
}

// The gesture's settlement is by KEY against the server's compact_keys map
// and the stream's compact_requested -- never by the pending slot alone.
static void test_compaction_gesture_settles_only_on_its_own_key() {
    std::printf("test_compaction_gesture_settles_only_on_its_own_key\n");
    ecs::AppComponent app;
    auto& g = app.compactionBySession["t2"];
    g.last.idempotency_key = "ours";
    g.outcome = ecs::AppComponent::CompactionOutcome::Sent;

    api::Session fresh;
    fresh.summary.id = "t2";
    // A foreign key in the map and a foreign slot: nothing of ours settles.
    fresh.compact_keys["theirs"] = 7;
    fresh.pending_compaction = api::PendingCompaction{"after_tool_round", false, 7};
    CHECK(!app.settle_compaction_if_known("t2", fresh));
    CHECK(app.compaction_gesture("t2") != nullptr);
    CHECK(!app.pending_slot_is_ours("t2", fresh));
    // A slot with ANOTHER request even though our key is known elsewhere.
    fresh.compact_keys["ours"] = 9;
    CHECK(!app.pending_slot_is_ours("t2", fresh));  // slot is 7, ours is 9
    // Our key in the map: settles -- and would even with the slot gone
    // (fast boundary / reconnect / dedup): keys persist.
    fresh.pending_compaction.reset();
    CHECK(app.settle_compaction_if_known("t2", fresh));
    CHECK(app.compaction_gesture("t2") == nullptr);
    // Replay: settling again is a no-op, not an error.
    CHECK(!app.settle_compaction_if_known("t2", fresh));

    // The stream path: a foreign key does not settle; ours does; out of
    // order (theirs after ours) changes nothing.
    auto& g2 = app.compactionBySession["t9"];
    g2.last.idempotency_key = "k9";
    CHECK(!app.settle_compaction_if_key("t9", "someone-else"));
    CHECK(!app.settle_compaction_if_key("t9", ""));
    CHECK(app.compaction_gesture("t9") != nullptr);
    CHECK(app.settle_compaction_if_key("t9", "k9"));
    CHECK(app.compaction_gesture("t9") == nullptr);
    CHECK(!app.settle_compaction_if_key("t9", "someone-else"));
    // Our slot: key maps to the slot's request.
    auto& g3 = app.compactionBySession["t3"];
    g3.last.idempotency_key = "k3";
    api::Session s3;
    s3.summary.id = "t3";
    s3.compact_keys["k3"] = 12;
    s3.pending_compaction = api::PendingCompaction{"now", true, 12};
    CHECK(app.pending_slot_is_ours("t3", s3));
    // A gesture with no key (a defect upstream) settles on nothing.
    auto& g4 = app.compactionBySession["t4"];
    g4.last.idempotency_key.clear();
    api::Session s4;
    s4.compact_keys[""] = 1;
    CHECK(!app.settle_compaction_if_known("t4", s4));
}

// The mock serves compact_keys like the server: the key persists after the
// slot is consumed, so a late attach settles a fast-applied gesture.
static void test_mock_compact_keys_persist_after_the_slot_is_consumed() {
    std::printf("test_mock_compact_keys_persist_after_the_slot_is_consumed\n");
    api::MockClient m;
    api::MockClient::compact_keys_seen().clear();
    api::MockClient::compact_sends().clear();
    api::CompactionRequest req;
    req.idempotency_key = "fast";
    CHECK(m.compact_session("t7", req).ok);
    auto s1 = m.get_session("t7");
    CHECK(s1.ok && s1.value.pending_compaction.has_value());
    CHECK(s1.value.compact_keys.count("fast") == 1 &&
          s1.value.compact_keys.at("fast") == s1.value.pending_compaction->request);
    api::StreamSink sink;
    api::OutgoingMessage msg;
    msg.text = "go";
    m.send_message_streaming("t7", msg, sink);
    auto s2 = m.get_session("t7");
    CHECK(s2.ok && !s2.value.pending_compaction.has_value());
    CHECK(s2.value.compact_keys.count("fast") == 1);  // still known
    // The production rule over it: our gesture settles from the map alone.
    ecs::AppComponent app;
    app.compactionBySession["t7"].last.idempotency_key = "fast";
    CHECK(app.settle_compaction_if_known("t7", s2.value));
    api::MockClient::compact_keys_seen().clear();
    api::MockClient::compact_sends().clear();
}

// compact_applied clears the cached slot only when it names THAT request:
// an older applied event, out of order or replayed, leaves a newer queued
// request in place.
static void test_an_older_compact_applied_does_not_erase_a_newer_queued_request() {
    std::printf("test_an_older_compact_applied_does_not_erase_a_newer_queued_request\n");
    api::Session s;
    s.pending_compaction = api::PendingCompaction{"after_tool_round", false, 12};
    // An applied event for request 11 (older): the slot for 12 stays.
    CHECK(!ecs::AppComponent::clear_pending_slot_if_applied(s, 11));
    CHECK(s.pending_compaction.has_value() && s.pending_compaction->request == 12);
    // A replay of 11 after the fact: still nothing.
    CHECK(!ecs::AppComponent::clear_pending_slot_if_applied(s, 11));
    // The matching applied event clears it; a second (replayed) one is a no-op.
    CHECK(ecs::AppComponent::clear_pending_slot_if_applied(s, 12));
    CHECK(!s.pending_compaction.has_value());
    CHECK(!ecs::AppComponent::clear_pending_slot_if_applied(s, 12));
    // A NEWER request queued after an old applied arrives late: untouched.
    s.pending_compaction = api::PendingCompaction{"now", true, 13};
    CHECK(!ecs::AppComponent::clear_pending_slot_if_applied(s, 12));
    CHECK(s.pending_compaction->request == 13);
    // No slot: nothing to clear, false.
    api::Session empty;
    CHECK(!ecs::AppComponent::clear_pending_slot_if_applied(empty, 1));
}

// A refetch that lands late must not roll the pane's slot back: the key map
// only grows, so a snapshot missing a known key is older and is ignored.
static void test_an_older_refetch_cannot_clear_a_newer_pending_slot() {
    std::printf("test_an_older_refetch_cannot_clear_a_newer_pending_slot\n");
    api::Session have;
    have.compact_keys["g1"] = 12;
    have.pending_compaction = api::PendingCompaction{"after_tool_round", false, 12};
    api::Session older;  // fetched before g1 was journaled: no key, no slot
    CHECK(!ecs::AppComponent::compaction_snapshot_not_older(have, older));
    api::Session same = have;  // the same fetch again
    CHECK(ecs::AppComponent::compaction_snapshot_not_older(have, same));
    api::Session newer = have;  // a later fetch: knows g1, slot consumed, plus g2
    newer.pending_compaction.reset();
    newer.compact_keys["g2"] = 15;
    CHECK(ecs::AppComponent::compaction_snapshot_not_older(have, newer));
    api::Session empty;  // a pane that knows nothing accepts anything
    CHECK(ecs::AppComponent::compaction_snapshot_not_older(empty, older));
}

// The parent's contract check: an access DOWNGRADE from an attach is applied
// even when that attach's compaction snapshot is rejected as older.
static void test_access_follows_every_attach_even_when_the_slot_snapshot_is_older() {
    std::printf("test_access_follows_every_attach_even_when_the_slot_snapshot_is_older\n");
    api::Session have;
    have.access = api::SessionAccess::Owner;
    have.compact_keys["g1"] = 12;
    have.pending_compaction = api::PendingCompaction{"after_tool_round", false, 12};
    api::Session older;  // fetched before g1: no key, no slot -- but read-only now
    older.access = api::SessionAccess::Read;
    ecs::AppComponent::adopt_slot_facts(have, older);
    CHECK(have.access == api::SessionAccess::Read);  // the downgrade landed
    CHECK(have.pending_compaction.has_value());       // the slot did not roll back
    CHECK(have.compact_keys.count("g1") == 1);
    api::Session newer = have;  // a later fetch: slot consumed, owner again
    newer.access = api::SessionAccess::Owner;
    newer.pending_compaction.reset();
    ecs::AppComponent::adopt_slot_facts(have, newer);
    CHECK(have.access == api::SessionAccess::Owner);
    CHECK(!have.pending_compaction.has_value());
}

// Copy Message / Copy Turn payloads (reference: a message copies its text
// minus trailing newlines and is offered only when that leaves something; a
// turn runs from the user message that opened it to the message before the
// next, rendered by one per-row mapping, thinking omitted, trailing blank
// lines cut to one).
static api::Message tc_msg(const char* id, api::Role role, const char* text,
                           api::EventKind kind = api::EventKind::Text) {
    api::Message m(id, role, text, 0, "");
    m.kind = kind;
    return m;
}
static void test_copy_message_trims_trailing_newlines_and_is_offered_only_with_text() {
    std::printf("test_copy_message_trims_trailing_newlines_and_is_offered_only_with_text\n");
    namespace tc = hanabi::transcript_copy;
    CHECK(tc::clipboard_text("ls -la\n") == "ls -la");
    CHECK(tc::clipboard_text("a\n\n\r\n") == "a");
    CHECK(tc::clipboard_text("  keep leading  ") == "  keep leading  ");
    CHECK(tc::clipboard_text("code {\n  x\n}\n") == "code {\n  x\n}");
    CHECK(tc::clipboard_text("\n\n").empty());
    CHECK(!tc::is_worth_showing("\n"));
    CHECK(tc::is_worth_showing("x\n"));
    CHECK(tc::offers_copy_message(tc_msg("u", api::Role::User, "hi")));
    CHECK(tc::offers_copy_message(tc_msg("a", api::Role::Assistant, "yes")));
    CHECK(tc::offers_copy_message(tc_msg("d", api::Role::Assistant, "delivered", api::EventKind::Delivery)));
    CHECK(!tc::offers_copy_message(tc_msg("e", api::Role::Assistant, "")));
    CHECK(!tc::offers_copy_message(tc_msg("t", api::Role::Tool, "bash output")));
    CHECK(!tc::offers_copy_message(tc_msg("s", api::Role::System, "joined")));
    CHECK(!tc::offers_copy_message(tc_msg("th", api::Role::Assistant, "hmm", api::EventKind::Thinking)));
    CHECK(!tc::offers_copy_message(tc_msg("n", api::Role::Assistant, "note", api::EventKind::Notice)));
    std::vector<api::Message> ms{tc_msg("u1", api::Role::User, "hello\n")};
    CHECK(tc::copy_message_payload(ms, "u1") == "hello");
    CHECK(tc::copy_message_payload(ms, "nope").empty());
    CHECK(tc::copy_message_payload(ms, "").empty());
}
static void test_copy_turn_spans_from_the_opening_user_message_to_the_next() {
    std::printf("test_copy_turn_spans_from_the_opening_user_message_to_the_next\n");
    namespace tc = hanabi::transcript_copy;
    std::vector<api::Message> ms;
    ms.push_back(tc_msg("u1", api::Role::User, "first question"));
    ms.push_back(tc_msg("th1", api::Role::Assistant, "private reasoning", api::EventKind::Thinking));
    api::Message tool = tc_msg("t1", api::Role::Tool, "ls output");
    tool.subtitle = "bash";
    tool.tool_node = "shared-mac";
    tool.tool_status = "completed";
    ms.push_back(tool);
    api::Message a1 = tc_msg("a1", api::Role::Assistant, "first answer\n");
    a1.run_outcome = "completed";
    ms.push_back(a1);
    ms.push_back(tc_msg("u2", api::Role::User, "second question"));
    ms.push_back(tc_msg("a2", api::Role::Assistant, "second answer"));

    const auto span1 = tc::turn_around(ms, "t1");
    CHECK(span1.first == 0 && span1.last == 3);
    // The anchor being the user message must not end the turn it starts.
    const auto spanU = tc::turn_around(ms, "u1");
    CHECK(spanU.first == 0 && spanU.last == 3);
    const auto span2 = tc::turn_around(ms, "a2");
    CHECK(span2.first == 4 && span2.last == 5);
    CHECK(tc::turn_around(ms, "missing").empty());
    CHECK(tc::turn_key_at(ms, 3) == "u1");
    CHECK(tc::turn_key_at(ms, 0) == "u1");
    CHECK(tc::turn_key_at(ms, 5) == "u2");
    CHECK(tc::turn_key_at(ms, 9).empty() && tc::turn_key_at(ms, -1).empty());
    CHECK(tc::turn_key_at(ms, 3) == ms[static_cast<std::size_t>(span1.first)].id);

    const std::string turn1 = tc::copy_turn_payload(ms, "a1");
    const std::string want1 =
        "### **You**\n\nfirst question\n\n"
        "*tool: bash on shared-mac \xe2\x80\x94 completed*\n\n"
        "### **Assistant**\n\nfirst answer\n\n\n"
        "---\n\n*(turn completed)*\n";
    if (turn1 != want1) std::printf("turn1:\n%s\n--- want:\n%s\n", turn1.c_str(), want1.c_str());
    CHECK(turn1 == want1);
    CHECK(turn1.find("private reasoning") == std::string::npos);
    CHECK(tc::copy_turn_payload(ms, "u2") == "### **You**\n\nsecond question\n\n### **Assistant**\n\nsecond answer\n");
    CHECK(tc::copy_turn_payload(ms, "missing").empty());
    // Copying from the same turn by any member yields the same bytes.
    CHECK(tc::copy_turn_payload(ms, "u1") == turn1);
    CHECK(tc::copy_turn_payload(ms, "t1") == turn1);
    CHECK(tc::copy_turn_payload(ms, "th1") == turn1);
}
static void test_export_transcript_is_the_title_then_every_row_untrimmed() {
    std::printf("test_export_transcript_is_the_title_then_every_row_untrimmed\n");
    namespace tc = hanabi::transcript_copy;
    CHECK(tc::render_transcript({}, "quiet thread") == "# quiet thread\n\n");
    CHECK(tc::render_transcript({}, "") == "# \n\n");

    std::vector<api::Message> ms;
    ms.push_back(tc_msg("u1", api::Role::User, "first question"));
    ms.push_back(tc_msg("th1", api::Role::Assistant, "private reasoning", api::EventKind::Thinking));
    api::Message tool = tc_msg("t1", api::Role::Tool, "ls output");
    tool.subtitle = "bash";
    tool.tool_node = "shared-mac";
    tool.tool_status = "completed";
    ms.push_back(tool);
    api::Message a1 = tc_msg("a1", api::Role::Assistant, "first answer\n");
    a1.run_outcome = "completed";
    ms.push_back(a1);
    ms.push_back(tc_msg("n1", api::Role::Assistant, "the node went away", api::EventKind::Notice));
    ms.push_back(tc_msg("c1", api::Role::System, "", api::EventKind::Compaction));
    api::Message sk = tc_msg("k1", api::Role::Assistant, "", api::EventKind::Skill);
    sk.subtitle = "meta-cli";
    ms.push_back(sk);
    api::Message d1 = tc_msg("d1", api::Role::Assistant, "shipped it", api::EventKind::Delivery);
    d1.subtitle = "chat";
    ms.push_back(d1);
    ms.push_back(tc_msg("s1", api::Role::System, "Halted by the owner", api::EventKind::Status));
    api::Message un = tc_msg("x1", api::Role::Assistant, "payload", api::EventKind::Unsupported);
    un.subtitle = "mystery_event";
    ms.push_back(un);
    ms.push_back(tc_msg("u2", api::Role::User, "second question"));
    ms.push_back(tc_msg("a2", api::Role::Assistant, "second answer"));

    const std::string got = tc::render_transcript(ms, "SKU backfill");
    const std::string want =
        "# SKU backfill\n\n"
        "### **You**\n\nfirst question\n\n"
        "*tool: bash on shared-mac \xe2\x80\x94 completed*\n\n"
        "### **Assistant**\n\nfirst answer\n\n\n"
        "---\n\n*(turn completed)*\n\n"
        "> **notice** \xe2\x80\x94 the node went away\n\n"
        "*(context compacted)*\n\n"
        "*(skill: meta-cli)*\n\n"
        "### **Delivered** (chat)\n\nshipped it\n\n"
        "*(halted by the owner)*\n\n"
        "> **mystery_event** \xe2\x80\x94 payload\n\n"
        "### **You**\n\nsecond question\n\n"
        "### **Assistant**\n\nsecond answer\n\n";
    if (got != want) std::printf("export:\n%s\n--- want:\n%s\n", got.c_str(), want.c_str());
    CHECK(got == want);
    CHECK(got.find("private reasoning") == std::string::npos);
    CHECK(got.size() >= 2 && got.compare(got.size() - 2, 2, "\n\n") == 0);
    CHECK(got.find("first answer\n\n\n---") != std::string::npos);
    std::string concat = "# SKU backfill\n\n";
    for (const auto& m : ms) concat += tc::body_of(m);
    CHECK(got == concat);
}
static void test_export_title_is_the_catalog_title_else_eight_id_characters() {
    std::printf("test_export_title_is_the_catalog_title_else_eight_id_characters\n");
    namespace tc = hanabi::transcript_copy;
    CHECK(tc::export_title("SKU backfill", "", "t6") == "SKU backfill");
    CHECK(tc::export_title("  [P] SKU backfill \n", "", "t6") == "[P] SKU backfill");
    CHECK(tc::export_title("catalog says", "open says", "t6") == "catalog says");
    CHECK(tc::export_title("", "open says", "t6") == "open says");
    CHECK(tc::export_title("New task", "open says", "t6") == "open says");
    CHECK(tc::export_title("  ", "[P] open says", "t6") == "[P] open says");
    CHECK(tc::export_title("", "", "0123456789abcdef") == "01234567");
    CHECK(tc::export_title("New task", "New task", "abc-123") == "abc-123");
    CHECK(tc::export_title("(untitled)", "(untitled)", "0123456789") == "01234567");
    CHECK(tc::export_title("New session", "", "0123456789") == "01234567");
    CHECK(tc::export_title("New session", "", "0123456789", true) == "New session");
    CHECK(tc::export_title("(untitled)", "New session", "0123456789", false, true) == "New session");
    CHECK(tc::export_title("", "", "t6") == "t6");
    CHECK(tc::render_transcript({}, tc::export_title("", "", "0123456789ab")) == "# 01234567\n\n");
    api::Message withFile = tc_msg("f1", api::Role::User, "see this");
    withFile.attachments.push_back(api::Attachment{"", "notes.pdf", "application/pdf", "", 12});
    withFile.attachments.push_back(api::Attachment{"", "voice.m4a", "audio/mp4", "", 34});
    api::Message asked = tc_msg("q1", api::Role::System, "Which way?");
    asked.kind = api::EventKind::Ask;
    asked.ask_mut().action = "accept";
    asked.ask_mut().answer = "Left";
    CHECK(tc::body_of(asked) ==
          "### **The agent asks**\n\nWhich way?\n\n*(Answered)*\n\nLeft\n\n");
    CHECK(tc::body_of(withFile) ==
          "### **You**\n\nsee this\n\n*(attachment: notes.pdf)*\n\n*(attachment: voice.m4a)*\n\n");
}
static void test_export_payload_is_absent_for_a_detached_target_even_with_cache_and_another_pane_live() {
    std::printf("test_export_payload_is_absent_for_a_detached_target_even_with_cache_and_another_pane_live\n");
    namespace tc = hanabi::transcript_copy;
    ecs::AppComponent app;
    app.splitOpen = true;
    api::Session left;
    left.summary.id = "t2";
    left.summary.title = "left thread";
    left.messages.push_back(tc_msg("l1", api::Role::User, "left body"));
    api::Session right;
    right.summary.id = "t9";
    right.summary.title = "scheduler-tick";
    right.messages.push_back(tc_msg("r1", api::Role::Assistant, "right body"));
    app.panes[0].selectedId = "t2";
    app.panes[0].openSession = left;
    app.panes[1].selectedId = "t9";
    app.panes[1].openSession = right;
    app.transcriptCache.put(right);

    const auto before = tc::export_clipboard_payload(app.session_with_messages("t9"), nullptr, "t9");
    CHECK(before.has_value());
    CHECK(*before == "# scheduler-tick\n\n### **Assistant**\n\nright body\n\n");

    ecs::model::reset_pane_to(app.panes[1], "");
    CHECK(app.transcriptCache.peek("t9") != nullptr);
    CHECK(app.panes[0].openSession && app.panes[0].openSession->summary.id == "t2");
    CHECK(app.session_with_messages("t9") == nullptr);

    const auto after = tc::export_clipboard_payload(app.session_with_messages("t9"), nullptr, "t9");
    CHECK(!after.has_value());
    CHECK(!tc::export_clipboard_payload(app.session_with_messages("t2"), nullptr, "t9").has_value());
    const auto other = tc::export_clipboard_payload(app.session_with_messages("t2"), nullptr, "t2");
    CHECK(other.has_value() && other->find("left body") != std::string::npos &&
          other->find("right body") == std::string::npos);
}
static void test_launch_policy_admits_only_the_headless_e2e_entry() {
    std::printf("test_launch_policy_admits_only_the_headless_e2e_entry\n");

    namespace lp = hanabi::policy;
    using R = lp::EntryRequest;
    const auto e2e = [] { R r; r.e2e_script = true; return r; };
    const auto with = [](R r, auto f) { f(r); return r; };
    CHECK(lp::parse_policy(nullptr) == lp::Policy::Unset);
    CHECK(lp::parse_policy("") == lp::Policy::Unset);
    CHECK(lp::parse_policy("1") == lp::Policy::HeadlessOnly);
    CHECK(lp::parse_policy("0") == lp::Policy::Malformed);
    CHECK(lp::parse_policy("yes") == lp::Policy::Malformed);
    CHECK(lp::parse_policy("HEADLESS_ONLY") == lp::Policy::Malformed);
    CHECK(lp::windowed_armed("1") && lp::windowed_armed("yes") && !lp::windowed_armed("0") &&
          !lp::windowed_armed("") && !lp::windowed_armed(nullptr));
    {
        R modes[] = {e2e(), with(R{}, [](R& r) { r.screenshot = true; }),
                     with(R{}, [](R& r) { r.atlas_stress = true; }),
                     with(R{}, [](R& r) { r.native_diagnostics = true; }),
                     with(R{}, [](R& r) { r.notify_probe = true; }),
                     with(R{}, [](R& r) { r.chime_probe = true; }),
                     with(R{}, [](R& r) { r.parse_url = true; }),
                     with(R{}, [](R& r) { r.version = true; }),
                     with(R{}, [](R& r) { r.default_app = true; }),
                     with(e2e(), [](R& r) { r.windowed_env_active = true; }),
                     with(e2e(), [](R& r) { r.screenshot = true; })};
        for (const R& r : modes) CHECK(lp::admits(r, lp::Policy::Unset).admitted);
    }
    CHECK(lp::admits(e2e(), lp::Policy::HeadlessOnly).admitted);
    const auto refused_naming = [&](R r, const char* needle) {
        const auto v = lp::admits(r, lp::Policy::HeadlessOnly);
        return !v.admitted && v.reason.find(needle) != std::string::npos;
    };
    CHECK(refused_naming(with(e2e(), [](R& r) { r.windowed_env_active = true; }), "HANABI_E2E_WINDOWED (armed)"));
    CHECK(refused_naming(with(e2e(), [](R& r) { r.screenshot = true; }), "--screenshot"));
    CHECK(refused_naming(with(e2e(), [](R& r) { r.atlas_stress = true; }), "--atlas-stress"));
    CHECK(refused_naming(with(R{}, [](R& r) { r.screenshot = true; }), "--screenshot"));
    CHECK(refused_naming(with(R{}, [](R& r) { r.default_app = true; }), "default app launch"));
    CHECK(refused_naming(with(R{}, [](R& r) { r.atlas_stress = true; }), "--atlas-stress"));
    CHECK(refused_naming(with(R{}, [](R& r) { r.notify_probe = true; }), "--notify-probe"));
    CHECK(refused_naming(with(R{}, [](R& r) { r.chime_probe = true; }), "--chime-probe"));
    CHECK(refused_naming(with(R{}, [](R& r) { r.native_diagnostics = true; }), "--native-diagnostics"));
    CHECK(refused_naming(with(R{}, [](R& r) { r.default_app = true; }), "no script"));
    {
        const auto v = lp::admits(with(e2e(), [](R& r) { r.screenshot = true; }), lp::Policy::HeadlessOnly);
        CHECK(!v.admitted && v.reason.find("--screenshot") != std::string::npos &&
              v.reason.find("beside --e2e") != std::string::npos);
        const auto w = lp::admits(with(e2e(), [](R& r) { r.screenshot = true; r.windowed_env_active = true; }),
                                  lp::Policy::HeadlessOnly);
        CHECK(!w.admitted && w.reason.find("HANABI_E2E_WINDOWED (armed), --screenshot") != std::string::npos);
    }
    CHECK(refused_naming(with(R{}, [](R& r) { r.version = true; }), "--version"));
    CHECK(refused_naming(with(R{}, [](R& r) { r.parse_url = true; }), "--parse-thread-url/--parse-settings-url"));
    CHECK(refused_naming(with(e2e(), [](R& r) { r.version = true; }), "--version"));
    CHECK(refused_naming(with(e2e(), [](R& r) { r.parse_url = true; }), "--parse-thread-url/--parse-settings-url"));
    CHECK(refused_naming(with(e2e(), [](R& r) { r.default_app = true; }), "default app launch"));
    for (const char* bad : {"0", "yes", "HEADLESS_ONLY"}) {
        const auto a = lp::admits(e2e(), lp::Policy::Malformed, bad);
        const auto b = lp::admits(with(R{}, [](R& r) { r.default_app = true; }), lp::Policy::Malformed, bad);
        CHECK(!a.admitted && a.reason.find(std::string("'") + bad + "'") != std::string::npos);
        CHECK(!b.admitted && b.reason.find(std::string("'") + bad + "'") != std::string::npos);
    }
}
static void test_artifact_sniff_names_what_the_bytes_are() {
    std::printf("test_artifact_sniff_names_what_the_bytes_are\n");
    namespace sn = hanabi::artifact_sniff;
    CHECK(sn::media_type(std::string("\x89PNG\r\n\x1a\n....", 12)) == "image/png");
    CHECK(sn::media_type("\xFF\xD8\xFF\xE0tail") == "image/jpeg");
    CHECK(sn::media_type("GIF89a...") == "image/gif");
    CHECK(sn::media_type("RIFF....WEBPVP8 ") == "image/webp");
    CHECK(sn::media_type("RIFF....WAVEfmt ") == "audio/wav");
    CHECK(sn::media_type("ID3\x04....") == "audio/mpeg");
    CHECK(sn::media_type("....ftypM4A ") == "audio/mp4");
    CHECK(sn::media_type("%PDF-1.7") == "application/pdf");
    CHECK(sn::media_type("") == "");
    CHECK(sn::usable("image/png") && !sn::usable("application/octet-stream") &&
          !sn::usable("text/plain") && !sn::usable(""));
}

static void test_copy_and_export_keep_the_artifact_line_hidden_or_not() {
    std::printf("test_copy_and_export_keep_the_artifact_line_hidden_or_not\n");
    namespace tc = hanabi::transcript_copy;
    api::Message shown = tc_msg("a1", api::Role::System, "image/png  \xc2\xb7  4 KB");
    shown.kind = api::EventKind::Artifact;
    shown.subtitle = "price-rows.png";
    shown.artifact_mut().id = "art-chart";
    api::Message hidden = shown;
    hidden.id = "a2";
    hidden.artifact_mut().hidden = true;
    const std::string line = "*(artifact: price-rows.png \xe2\x80\x94 image/png  \xc2\xb7  4 KB)*\n\n";
    CHECK(tc::body_of(shown) == line);
    CHECK(tc::body_of(hidden) == line);
    CHECK(tc::render_transcript({shown, hidden}, "t") == "# t\n\n" + line + line);
}
static void test_copy_turn_starts_at_what_is_loaded_and_maps_every_row_kind() {
    std::printf("test_copy_turn_starts_at_what_is_loaded_and_maps_every_row_kind\n");
    namespace tc = hanabi::transcript_copy;
    std::vector<api::Message> ms;
    ms.push_back(tc_msg("a0", api::Role::Assistant, "mid-turn answer, opener paged out"));
    api::Message d = tc_msg("d1", api::Role::Assistant, "the platform said", api::EventKind::Delivery);
    d.subtitle = "cron";
    ms.push_back(d);
    ms.push_back(tc_msg("n1", api::Role::Assistant, "watch out", api::EventKind::Notice));
    api::Message sk = tc_msg("s1", api::Role::Assistant, "meta-cli", api::EventKind::Skill);
    ms.push_back(sk);
    ms.push_back(tc_msg("c1", api::Role::Assistant, "", api::EventKind::Compaction));
    ms.push_back(tc_msg("nd", api::Role::Assistant, "Node attached", api::EventKind::Node));
    api::Message un = tc_msg("x1", api::Role::Assistant, "payload", api::EventKind::Unsupported);
    un.subtitle = "future_event";
    ms.push_back(un);
    ms.push_back(tc_msg("sys", api::Role::System, "Halted by the owner"));
    const std::string got = tc::copy_turn_payload(ms, "n1");
    const std::string want =
        "### **Assistant**\n\nmid-turn answer, opener paged out\n\n"
        "### **Delivered** (cron)\n\nthe platform said\n\n"
        "> **notice** \xe2\x80\x94 watch out\n\n"
        "*(skill: meta-cli)*\n\n"
        "*(context compacted)*\n\n"
        "*(node attached)*\n\n"
        "> **future_event** \xe2\x80\x94 payload\n\n"
        "*(halted by the owner)*\n";
    if (got != want) std::printf("got:\n%s\n--- want:\n%s\n", got.c_str(), want.c_str());
    CHECK(got == want);
    // Delivery text is worth copying on its own; a turn never starts at it.
    CHECK(tc::copy_message_payload(ms, "d1") == "the platform said");
    CHECK(tc::turn_around(ms, "d1").first == 0);
}

static void test_element_rows_export_through_one_fenced_body_arm() {
    std::printf("test_element_rows_export_through_one_fenced_body_arm\n");
    namespace tc = hanabi::transcript_copy;
    namespace el = api::elements;
    std::vector<api::Message> ms;
    ms.push_back(tc_msg("1", api::Role::User, "show me the shard health table"));
    api::ElementFacts table;
    table.instance = "shard-health";
    table.revision = 2;
    table.placement = "pinned";
    table.element = "std/Table";
    table.title = "Shard health";
    table.projection = "shard  status\nA      ok\n```not a fence```";
    el::fold_element(ms, table, 3, 0);
    api::ElementFacts note;
    note.instance = "fence-note";
    note.revision = 1;
    note.placement = "inline";
    note.element = "std/Note";
    note.projection = "**literal stars** and [not a link](http://example.invalid)";
    el::fold_element(ms, note, 4, 0);
    ms.push_back(tc_msg("5", api::Role::Assistant, "Done."));

    CHECK(tc::offers_copy_message(ms[1]));
    CHECK(tc::copy_message_payload(ms, "element:shard-health") == table.projection);
    CHECK(tc::copy_message_payload(ms, "element:fence-note") == note.projection);
    api::Message empty_projection;
    empty_projection.kind = api::EventKind::Element;
    CHECK(!tc::offers_copy_message(empty_projection));

    const std::string want =
        "### **You**\n\nshow me the shard health table\n\n"
        "### **Element: Shard health** (pinned \xc2\xb7 std/Table \xc2\xb7 rev 2)\n\n"
        "````text\n"
        "shard  status\nA      ok\n```not a fence```\n"
        "````\n\n"
        "### **Element: std/Note**\n\n"
        "```text\n"
        "**literal stars** and [not a link](http://example.invalid)\n"
        "```\n\n"
        "### **Assistant**\n\nDone.\n";
    const std::string turn = tc::copy_turn_payload(ms, "element:fence-note");
    if (turn != want) std::printf("turn:\n%s\n--- want:\n%s\n", turn.c_str(), want.c_str());
    CHECK(turn == want);
    CHECK(tc::render_transcript(ms, "shard health table") ==
          "# shard health table\n\n" + want + "\n");
    CHECK(tc::turn_around(ms, "element:shard-health").first == 0);

    setenv("HANABI_ELEMENTS_DEMO", "1", 1);
    api::MockClient mock;
    const auto fixture = mock.get_session("relements");
    unsetenv("HANABI_ELEMENTS_DEMO");
    CHECK(fixture.ok);
    if (fixture.ok) {
        const auto& rows = fixture.value.messages;
        CHECK(rows.size() == 7);
        std::size_t elements = 0;
        for (const auto& m : rows)
            if (m.kind == api::EventKind::Element) ++elements;
        CHECK(elements == 3);
        CHECK(rows[1].id == "2");
        CHECK(rows[2].id == "element:shard-health");
        CHECK(rows[2].element().revision == 2);
        CHECK(rows[2].element().anchor_seq == 3);
        CHECK(rows[2].text.find("| C | ok | 0s |") != std::string::npos);
        CHECK(rows[3].id == "4");
        CHECK(rows[4].id == "element:fence-note");
        CHECK(rows[6].id == "element:run-summary");
        CHECK(rows[6].text == "Run summary");
        CHECK(el::provenance(rows[6].element()) == "artifact art_9 \xc2\xb7 std/Card");
        CHECK(el::fence_enclosing(rows[4].text) == "````");
    }
}

static void test_disk_cache_round_trips_the_run_terminal_and_the_artifact_identity() {
    std::printf("test_disk_cache_round_trips_the_run_terminal_and_the_artifact_identity\n");
    std::string dir = "/tmp/hanabi_test_terminal_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();

    api::Session s;
    s.summary.id = "term";
    api::Message answer;
    answer.id = "10";
    answer.role = api::Role::Assistant;
    answer.text = "done what I could";
    answer.run_outcome = "failed";
    answer.run_note = "2 of 3 declared calls did not run";
    api::Message bare;
    bare.id = "run_finished:20";
    bare.role = api::Role::System;
    bare.kind = api::EventKind::RunOutcome;
    bare.run_outcome = "completed";
    bare.run_note = "1 of 1 declared call did not run";
    api::Message hidden;
    hidden.id = "30";
    hidden.role = api::Role::System;
    hidden.kind = api::EventKind::Artifact;
    hidden.subtitle = "price-rows.png";
    hidden.artifact_mut().id = "art-1";
    hidden.artifact_mut().version = "v1";
    hidden.artifact_mut().file = "price-rows.png";
    hidden.artifact_mut().media_type = "image/png";
    hidden.artifact_mut().size_bytes = 4901;
    hidden.artifact_mut().file_count = 2;
    hidden.artifact_mut().hidden = true;
    hidden.artifact_mut().shown_seq = 6;
    hidden.artifact_mut().local_path = "/old/launch/art-1-v1-price-rows.png";
    hidden.artifact_mut().fetch = api::ArtifactFetch::Ready;
    hidden.artifact_mut().unavailable_reason = "stale";
    hidden.image_path = "/old/launch/art-1-v1-price-rows.png";
    api::Message shown = hidden;
    shown.id = "31";
    shown.artifact_mut().version = "v2";
    shown.artifact_mut().file = "chart.png";
    shown.artifact_mut().file_count = 1;
    shown.artifact_mut().hidden = false;
    shown.artifact_mut().shown_seq = 9;
    shown.image_path = "/old/launch/art-1-v2-chart.png";
    api::Message picture;
    picture.id = "40";
    picture.role = api::Role::User;
    picture.text = "look";
    picture.image_path = "/attachments/photo.png";
    s.messages = {answer, bare, hidden, shown, picture};
    api::disk_cache::save_transcript(s);

    auto back = api::disk_cache::load_transcript("term");
    CHECK(back.has_value());
    if (!back) return;
    CHECK(back->messages.size() == 5);
    const auto& m = back->messages;
    CHECK(m[0].run_outcome == "failed" && m[0].run_note == "2 of 3 declared calls did not run");
    CHECK(m[1].kind == api::EventKind::RunOutcome && m[1].id == "run_finished:20");
    CHECK(m[1].run_outcome == "completed" && m[1].run_note == "1 of 1 declared call did not run");
    CHECK(m[1].text.empty());
    CHECK(m[2].kind == api::EventKind::Artifact && m[2].artifact().id == "art-1");
    CHECK(m[2].artifact().version == "v1" && m[2].artifact().file == "price-rows.png");
    CHECK(m[2].artifact().media_type == "image/png" && m[2].artifact().size_bytes == 4901);
    CHECK(m[2].artifact().file_count == 2 && m[2].artifact().hidden && m[2].artifact().shown_seq == 6);
    CHECK(m[2].artifact().local_path.empty() && m[2].artifact().unavailable_reason.empty());
    CHECK(m[2].artifact().fetch == api::ArtifactFetch::Idle);
    CHECK(m[2].image_path.empty());
    CHECK(!m[3].artifact().hidden && m[3].artifact().version == "v2" && m[3].artifact().file == "chart.png");
    CHECK(m[3].image_path.empty() && m[3].artifact().local_path.empty());
    CHECK(m[3].artifact().fetch == api::ArtifactFetch::Idle);
    CHECK(m[4].image_path == "/attachments/photo.png");

    const std::string legacy = R"({"version":1,
      "summary":{"id":"old","title":"old thread","state":0},
      "messages":[
        {"id":"1","local_id":"","role":0,"kind":0,"text":"hi","created_at":1700000000,"subtitle":"","image_path":"","attachments":[],"tool_status":""},
        {"id":"2","local_id":"","role":2,"kind":13,"text":"image/png","created_at":1700000001,"subtitle":"legacy.png","image_path":"/old/legacy.png","attachments":[],"tool_status":""}
      ],
      "sub_agents":[],"has_more_older":false})";
    {
        std::ofstream f(dir + "/tx_old.json");
        f << legacy;
    }
    auto old = api::disk_cache::load_transcript("old");
    CHECK(old.has_value());
    if (old) {
        CHECK(old->messages.size() == 2);
        CHECK(old->messages[0].run_outcome.empty() && old->messages[0].run_note.empty());
        CHECK(old->messages[0].artifact().empty() && !old->messages[0].artifact().hidden);
        CHECK(old->messages[1].kind == api::EventKind::Artifact);
        CHECK(old->messages[1].artifact().empty() && old->messages[1].image_path.empty());
        CHECK(old->messages[1].subtitle == "legacy.png");
    }

    api::disk_cache::wipe_all();
    std::filesystem::remove_all(dir);
    unsetenv("HANABI_CACHE_DIR");
}

static void test_disk_cache_round_trips_an_element_row() {
    std::printf("test_disk_cache_round_trips_an_element_row\n");
    std::string dir = "/tmp/hanabi_test_element_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();

    api::Session s;
    s.summary.id = "el";
    api::ElementFacts card;
    card.instance = "run-summary";
    card.revision = 4;
    card.placement = "artifact";
    card.element = "std/Card";
    card.title = "Run summary";
    card.projection = "12 passed";
    card.run = 2;
    card.artifact_id = "art_9";
    card.artifact_version_id = "v4";
    api::elements::fold_element(s.messages, card, 31, 1700000000);
    api::Message spoken;
    spoken.id = "32";
    spoken.role = api::Role::Assistant;
    spoken.text = "still here";
    s.messages.push_back(spoken);
    api::disk_cache::save_transcript(s);

    auto back = api::disk_cache::load_transcript("el");
    CHECK(back.has_value());
    if (back) {
        CHECK(back->messages.size() == 2);
        const api::Message& row = back->messages[0];
        CHECK(row.id == "element:run-summary");
        CHECK(row.kind == api::EventKind::Element);
        CHECK(row.text == "12 passed");
        CHECK(row.subtitle == "Run summary");
        api::ElementFacts want = card;
        want.anchor_seq = 31;
        CHECK(row.element() == want);
        CHECK(back->messages[1].text == "still here");
        CHECK(!back->messages[1].element().present());
    }
    api::disk_cache::wipe_all();
}

static void test_disk_cache_round_trips_a_fork_boundary() {
    std::printf("test_disk_cache_round_trips_a_fork_boundary\n");
    std::string dir = "/tmp/hanabi_test_fork_" + std::to_string(::getpid());
    setenv("HANABI_CACHE_DIR", dir.c_str(), 1);
    api::disk_cache::set_namespace("");
    api::disk_cache::wipe_all();

    api::Session s;
    s.summary.id = "forked";
    api::Message boundary;
    boundary.id = "1";
    boundary.role = api::Role::System;
    boundary.kind = api::EventKind::ForkBoundary;
    boundary.created_at = 1700000000;
    api::Message spoken;
    spoken.id = "2";
    spoken.role = api::Role::User;
    spoken.text = "still here";
    s.messages = {boundary, spoken};
    api::disk_cache::save_transcript(s);

    auto back = api::disk_cache::load_transcript("forked");
    CHECK(back.has_value());
    if (back && back->messages.size() == 2) {
        const auto& row = back->messages[0];
        CHECK(row.kind == api::EventKind::ForkBoundary);
        CHECK(row.id == "1" && row.created_at == 1700000000);
        CHECK(row.text.empty() && row.subtitle.empty());
        CHECK(hanabi::transcript_copy::body_of(row) ==
              "---\n\n*(forked from another conversation)*\n\n");
    } else {
        CHECK(false);
    }
    api::disk_cache::wipe_all();
    std::filesystem::remove_all(dir);
    unsetenv("HANABI_CACHE_DIR");
}

int main() {
    std::printf("=== test_data ===\n");
    test_disk_cache_total_and_wipe();
    test_artifact_bytes_are_cache_bytes();
    test_mock_patch_session_options_follows_the_server_rules();
    test_mock_model_menu_is_the_catalog_with_the_default_marked();
    test_mock_compact_queues_then_the_next_turn_takes_it_up();
    test_compaction_gesture_settles_only_on_its_own_key();
    test_mock_compact_keys_persist_after_the_slot_is_consumed();
    test_an_older_compact_applied_does_not_erase_a_newer_queued_request();
    test_an_older_refetch_cannot_clear_a_newer_pending_slot();
    test_copy_message_trims_trailing_newlines_and_is_offered_only_with_text();
    test_copy_turn_spans_from_the_opening_user_message_to_the_next();
    test_copy_turn_starts_at_what_is_loaded_and_maps_every_row_kind();
    test_export_transcript_is_the_title_then_every_row_untrimmed();
    test_export_title_is_the_catalog_title_else_eight_id_characters();
    test_export_payload_is_absent_for_a_detached_target_even_with_cache_and_another_pane_live();
    test_launch_policy_admits_only_the_headless_e2e_entry();
    test_artifact_sniff_names_what_the_bytes_are();
    test_copy_and_export_keep_the_artifact_line_hidden_or_not();
    test_access_follows_every_attach_even_when_the_slot_snapshot_is_older();
    test_mock_create_records_the_launch_tuning_and_send_ignores_it();
    test_legacy_create_refuses_tuning_and_still_creates_untuned();
    test_attachment_draft_retains_its_bytes();
    test_disk_cache_round_trips_the_brakes();
    test_disk_cache_round_trips_an_unknown_event_row();
    test_disk_cache_round_trips_an_element_row();
    test_disk_cache_round_trips_a_fork_boundary();
    test_disk_cache_round_trips_the_run_terminal_and_the_artifact_identity();
    test_element_rows_export_through_one_fenced_body_arm();
    test_an_old_cache_file_still_loads();
    test_paused_survives_restart_and_the_next_refresh();
    test_an_attach_freeze_reaches_the_catalog_row();
    test_a_server_thaw_beats_a_cached_freeze();
    test_a_refused_attach_reads_as_failed_in_the_list();
    test_a_lifted_refusal_restores_the_row_before_the_next_poll();
    test_a_poll_under_a_refusal_refreshes_what_the_lift_restores();
    test_a_refusal_reaches_a_child_row_and_survives_its_poll();
    test_archived_children_park_on_disk_until_somebody_names_them();
    test_the_saved_catalog_never_carries_a_refusal();
    test_a_failed_transcript_fetch_keeps_its_reason_and_retry();
    test_the_mock_catalog_cannot_carry_paused();
    test_cache_wipe_keeps_visible_panes_and_rejects_old_reads();
    test_message_queue_ordering();
    test_composer_target_prefers_selected_session_over_stale_view();
    test_outgoing_target_survives_focus_change();
    test_sending_for_covers_stream();
    test_newest_n_window();
    test_content_search_memo_is_not_stale();
    test_content_search_matches_values_not_the_document();
    test_search_digests();
    test_settings_read_mock();
    test_settings_config_gate();
    test_compact_count();
    test_clock_time();
    test_day_boundaries_and_labels();
    test_find_occurrences();
    test_slash_parsing();
    test_mock_forks_and_subagent_catalog();
    test_model_menu();
    if (g_failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", g_failures);
    return 1;
}
