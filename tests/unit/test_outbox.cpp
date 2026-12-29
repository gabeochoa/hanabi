// The local-first OUTBOX, both halves.
//
// The write half (disk_cache::outbox_add/remove) shipped with the local-first
// branch and has been exercised by nothing: `grep -rn outbox src tests tools`
// before this file returned only the implementation and one call site.
// docs/COMMIT_AUDIT.md CB3: "There is also no test touching `outbox` at all."
//
// Two things are proven here, and they are the two the feature promises:
//
//   1. A PROMPT SURVIVES A RESTART. Not "survives a second call in the same
//      process" -- this test re-execs ITSELF with a marker argument and reads
//      the store back in a genuinely new process, because the interesting
//      failure (a store that is really an in-memory map with a save that never
//      happens) passes a same-process round trip.
//   2. A FAILED SEND IS RETRIED. The policy in src/api/outbox.h: FIFO within a
//      thread, round-robin across threads, one attempt in flight, exponential
//      backoff, and nothing is ever dropped except by a server confirmation.
//
// Pure logic and a filesystem. No network, no graphics, no ECS.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

#include "../../src/api/attachments.h"
#include "../../src/api/disk_cache.h"
#include "../../src/api/outbox.h"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

// ---------------------------------------------------------------------------
// (1) The store, across a real process boundary.
//
// The parent writes three prompts across two threads and re-execs itself with
// --relaunch pointing at the SAME cache dir. The child enumerates from cold --
// outbox_sessions() first, because after a restart nothing in memory knows
// which threads have unsent work, which is exactly the reason outbox_list
// alone was never enough to build a recovery path on.
// ---------------------------------------------------------------------------

static int relaunched_reader() {
    std::printf("test_outbox_survives_a_restart (relaunched process %d)\n",
                static_cast<int>(getpid()));

    const auto ids = api::disk_cache::outbox_sessions();
    CHECK(ids.size() == 4);
    if (ids.size() == 4) {
        CHECK(ids[0] == "s-alpha");
        CHECK(ids[1] == "s-beta");
        CHECK(ids[2] == "s-files");
        CHECK(ids[3] == "s-manual");
    }

    const auto alpha = api::disk_cache::outbox_list("s-alpha");
    CHECK(alpha.size() == 2);
    if (alpha.size() == 2) {
        CHECK(alpha[0] == "first thing I typed");   // FIFO, in typing order
        CHECK(alpha[1] == "second thing I typed");
    }
    const auto beta = api::disk_cache::outbox_list("s-beta");
    CHECK(beta.size() == 1);
    if (beta.size() == 1) CHECK(beta[0] == "a prompt in another thread");
    const auto files = api::disk_cache::outbox_messages("s-files");
    CHECK(files.size() == 1);
    if (files.size() == 1) {
        CHECK(files[0].local_id == "message-with-files");
        CHECK(files[0].text == "inspect these");
        CHECK(files[0].attachments.size() == 2);
        CHECK(files[0].attachments[0].name == "chart.png");
        CHECK(files[0].attachments[1].name == "notes.md");
    }

    const auto manual = api::disk_cache::outbox_messages("s-manual");
    CHECK(manual.size() == 1);
    if (manual.size() == 1) {
        CHECK(!manual[0].auto_retry);
        CHECK(manual[0].attachment_delivery_started);
        const api::OutgoingTarget expectedTarget{1, "s-manual", "s-manual"};
        CHECK(manual[0].target == expectedTarget);
        api::outbox::Retry retry;
        retry.restore({api::outbox::Entry{
            "s-manual", manual[0].text, 0, 0, manual[0]}});
        auto anywhere = [](const std::string&) { return true; };
        CHECK(retry.next(0, anywhere) == nullptr);
        CHECK(retry.retry_now("s-manual", manual[0]));
        CHECK(retry.next(0, anywhere) != nullptr);
    }

    // The confirmed one is gone and stayed gone.
    CHECK(api::disk_cache::outbox_list("s-gamma").empty());

    std::printf(g_failures == 0 ? "  relaunched reader: OK\n"
                                : "  relaunched reader: FAILED\n");
    return g_failures == 0 ? 0 : 1;
}

static void test_survives_a_restart(const char* self, const char* dir) {
    std::printf("test_outbox_survives_a_restart\n");

    api::disk_cache::outbox_add("s-alpha", "first thing I typed");
    api::disk_cache::outbox_add("s-alpha", "second thing I typed");
    api::disk_cache::outbox_add("s-beta", "a prompt in another thread");
    api::OutgoingMessage files;
    files.local_id = "message-with-files";
    files.text = "inspect these";
    files.attachments = {
        api::Attachment{"/tmp/chart.png", "chart.png", "image/png", "", 4},
        api::Attachment{"/tmp/notes.md", "notes.md", "text/markdown", "", 5},
    };
    api::disk_cache::outbox_add("s-files", files);
    api::OutgoingMessage manual = files;
    manual.local_id = "manual-in-flight";
    manual.text = "do not replay after restart";
    manual.target = api::OutgoingTarget{1, "s-manual", "s-manual"};
    api::disk_cache::outbox_add("s-manual", manual);
    api::disk_cache::outbox_begin_delivery("s-manual", manual);
    // One that the server DID confirm: it must not come back from the dead.
    api::disk_cache::outbox_add("s-gamma", "this one landed");
    api::disk_cache::outbox_remove("s-gamma", "this one landed");

    // Visible in this process first, so a failure below is attributable.
    CHECK(api::disk_cache::outbox_sessions().size() == 4);

    std::string cmd = std::string("HANABI_CACHE_DIR='") + dir + "' '" + self +
                      "' --relaunch";
    const int rc = std::system(cmd.c_str());
    CHECK(rc == 0);
    if (rc != 0)
        std::printf("  (the relaunched reader exited %d — the store did not "
                    "survive the process boundary)\n", rc);
}

// ---------------------------------------------------------------------------
// (2) The retry policy.
// ---------------------------------------------------------------------------

static std::vector<api::outbox::Entry> store(
    std::initializer_list<std::pair<const char*, const char*>> rows) {
    std::vector<api::outbox::Entry> v;
    for (const auto& r : rows)
        v.push_back(api::outbox::Entry{r.first, r.second, 0, 0, {}});
    return v;
}

static void test_backoff_curve() {
    std::printf("test_outbox_backoff_curve\n");
    using api::outbox::Retry;
    // Never wait before the first attempt: a restored entry is ready NOW,
    // because the reason the app is starting is usually that the last one died.
    CHECK(Retry::backoff_for(0) == 0);
    CHECK(Retry::backoff_for(1) == 2);
    CHECK(Retry::backoff_for(2) == 4);
    CHECK(Retry::backoff_for(3) == 8);
    CHECK(Retry::backoff_for(4) == 16);
    CHECK(Retry::backoff_for(5) == 32);
    // Capped, and capped forever: a backend down for an hour is retried every
    // minute, not once a fortnight.
    CHECK(Retry::backoff_for(6) == 60);
    CHECK(Retry::backoff_for(40) == 60);
}

static void test_a_failed_send_is_retried() {
    std::printf("test_outbox_a_failed_send_is_retried\n");
    api::outbox::Retry r;
    auto anywhere = [](const std::string&) { return true; };

    r.restore(store({{"s1", "hello"}}));
    CHECK(r.size() == 1);

    // Ready immediately at t=0.
    const api::outbox::Entry* first = r.next(0, anywhere);
    CHECK(first != nullptr);
    if (!first) return;
    CHECK(first->prompt == "hello");
    r.attempted(*first);

    // ONE at a time: while that attempt is unresolved nothing else is handed
    // out, or two copies of the same turn race into one transcript.
    CHECK(r.in_flight());
    CHECK(r.next(0, anywhere) == nullptr);

    // It failed. Still held -- this is the whole promise -- and now backing off.
    r.failed("s1", "hello", 100);
    CHECK(r.size() == 1);
    CHECK(!r.in_flight());
    CHECK(r.attempts_for("s1", "hello") == 1);
    CHECK(r.next(101, anywhere) == nullptr);   // 2s not elapsed
    const api::outbox::Entry* again = r.next(102, anywhere);
    CHECK(again != nullptr);                   // 2s elapsed: try again
    if (!again) return;
    r.attempted(*again);
    CHECK(r.attempts_for("s1", "hello") == 2);

    // The server took it. Gone, and it does not come back.
    r.confirmed("s1", "hello");
    CHECK(r.empty());
    CHECK(!r.in_flight());
    CHECK(r.next(1000, anywhere) == nullptr);
}

static void test_one_dead_thread_does_not_starve_the_others() {
    std::printf("test_outbox_one_dead_thread_does_not_starve_the_others\n");
    api::outbox::Retry r;
    r.restore(store({{"dead", "p1"}, {"dead", "p2"}, {"live", "p3"}}));

    // "dead" is not dispatchable (its tab is closed, say). The live thread's
    // entry must still be reachable rather than sitting behind two entries
    // that can never go.
    auto only_live = [](const std::string& id) { return id == "live"; };
    const api::outbox::Entry* pick = r.next(0, only_live);
    CHECK(pick != nullptr);
    if (pick) CHECK(pick->sessionId == "live");

    // With everything dispatchable, order within a thread is FIFO and the
    // cursor moves on, so no single thread monopolises the slot.
    api::outbox::Retry r2;
    r2.restore(store({{"a", "a1"}, {"a", "a2"}, {"b", "b1"}}));
    auto anywhere = [](const std::string&) { return true; };
    const api::outbox::Entry* p1 = r2.next(0, anywhere);
    CHECK(p1 != nullptr);
    if (!p1) return;
    CHECK(p1->prompt == "a1");
    r2.attempted(*p1);
    r2.confirmed("a", "a1");
    const api::outbox::Entry* p2 = r2.next(0, anywhere);
    CHECK(p2 != nullptr);
    if (p2) CHECK(p2->prompt == "a2");
}

static void test_restore_does_not_reset_a_backoff() {
    std::printf("test_outbox_restore_does_not_reset_a_backoff\n");
    api::outbox::Retry r;
    auto anywhere = [](const std::string&) { return true; };
    r.restore(store({{"s1", "hello"}}));
    const api::outbox::Entry* e = r.next(0, anywhere);
    CHECK(e != nullptr);
    if (!e) return;
    r.attempted(*e);
    r.failed("s1", "hello", 1000);
    CHECK(r.attempts_for("s1", "hello") == 1);

    // A second enumeration of the same store must not look like a fresh
    // entry. It did, once: re-reading the disk every frame reset the attempt
    // count and turned the backoff into a per-frame retry loop.
    r.restore(store({{"s1", "hello"}}));
    CHECK(r.attempts_for("s1", "hello") == 1);
    CHECK(r.next(1001, anywhere) == nullptr);
}

static void test_retry_now_reuses_the_durable_entry() {
    std::printf("test_outbox_retry_now_reuses_the_durable_entry\n");
    api::outbox::Retry r;
    auto anywhere = [](const std::string&) { return true; };
    r.restore(store({{"s1", "hello"}}));
    const api::outbox::Entry* first = r.next(0, anywhere);
    CHECK(first != nullptr);
    if (!first) return;
    r.attempted(*first);
    r.failed("s1", "hello", 100);
    CHECK(r.next(101, anywhere) == nullptr);
    CHECK(r.retry_now("s1", "hello"));
    CHECK(r.size() == 1);
    const api::outbox::Entry* immediate = r.next(101, anywhere);
    CHECK(immediate != nullptr);
    if (!immediate) return;
    r.attempted(*immediate);
    CHECK(!r.retry_now("s1", "hello"));
    CHECK(r.size() == 1);
}

static void test_attachment_retry_keeps_the_original_files() {
    std::printf("test_attachment_retry_keeps_the_original_files\n");
    api::outbox::Retry r;
    api::OutgoingMessage message;
    message.local_id = "attachment-message";
    message.text = "inspect this";
    message.attachments.push_back(
        api::Attachment{"/tmp/report.pdf", "report.pdf", "application/pdf", "", 42});
    r.adopt("s-files", message);
    auto anywhere = [](const std::string&) { return true; };
    const api::outbox::Entry* first = r.next(0, anywhere);
    CHECK(first != nullptr);
    if (!first) return;
    CHECK(first->message.attachments == message.attachments);
    r.attempted(*first);
    r.failed("s-files", message, 100);
    CHECK(r.next(101, anywhere) == nullptr);
    CHECK(r.retry_now("s-files", message));
    const api::outbox::Entry* retried = r.next(101, anywhere);
    CHECK(retried != nullptr);
    if (retried)
        CHECK(retried->message.attachments == message.attachments);
}

static void test_unknown_attachment_outcome_waits_for_manual_retry() {
    std::printf("test_unknown_attachment_outcome_waits_for_manual_retry\n");
    api::outbox::Retry r;
    api::OutgoingMessage message;
    message.local_id = "unknown-message";
    message.text = "inspect this";
    message.attachments.push_back(
        api::Attachment{"/tmp/chart.png", "chart.png", "image/png", "", 42});
    api::attachments::mark_delivery_started(message);
    r.adopt("s-files", message);
    auto anywhere = [](const std::string&) { return true; };
    CHECK(r.next(0, anywhere) == nullptr);
    CHECK(r.retry_now("s-files", message));
    const auto* retried = r.next(0, anywhere);
    CHECK(retried != nullptr);
    if (retried) {
        CHECK(!retried->message.auto_retry);
        r.attempted(*retried);
    }
    api::outbox::Retry afterCrash;
    afterCrash.restore({api::outbox::Entry{
        "s-files", message.text, 1, 0, message}});
    CHECK(afterCrash.next(0, anywhere) == nullptr);
}

static void test_a_hand_resend_does_not_double_send() {
    std::printf("test_outbox_a_hand_resend_does_not_double_send\n");
    api::outbox::Retry r;
    auto anywhere = [](const std::string&) { return true; };
    r.restore(store({{"s1", "hello"}}));
    // The user gave up waiting and re-sent it themselves; that send confirmed.
    r.forget("s1", "hello");
    CHECK(r.empty());
    CHECK(r.next(0, anywhere) == nullptr);
}

static void test_a_draft_snapshot_holds_composers_apart_from_sent_work() {
    std::printf("test_a_draft_snapshot_holds_composers_apart_from_sent_work\n");
    const std::uint64_t before = api::disk_cache::drafts_revision();
    api::disk_cache::save_draft_state(
        std::string("reply:t\x1fs-draft"),
        api::disk_cache::Draft{"words nobody sent",
                               {api::Attachment{"/tmp/chart.png", "chart.png",
                                                "image/png", "", 4}}});
    api::disk_cache::save_draft(std::string("reply:1\x1f__kickoff__"),
                                "a new conversation");
    api::HeldQueuedEdit held;
    held.session_id = "s-held";
    held.input = 7;
    held.original = "the queued words";
    held.stashed_draft = "the displaced draft";
    api::disk_cache::save_held_edit(held);
    CHECK(api::disk_cache::drafts_revision() > before);

    const auto snapshot = api::disk_cache::draft_snapshot();
    // The outbox entries written above share drafts.json and stay out.
    CHECK(snapshot.drafts.size() == 2);
    CHECK(snapshot.held_edit_sessions.size() == 1);
    if (snapshot.held_edit_sessions.size() == 1)
        CHECK(snapshot.held_edit_sessions[0] == "s-held");
    bool sawThread = false;
    bool sawKickoff = false;
    for (const auto& stored : snapshot.drafts) {
        sawThread = sawThread || stored.draft.text == "words nobody sent";
        sawKickoff = sawKickoff || stored.draft.text == "a new conversation";
        if (stored.draft.text == "words nobody sent")
            CHECK(stored.draft.attachments.size() == 1);
    }
    CHECK(sawThread && sawKickoff);
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--relaunch") == 0)
        return relaunched_reader();

    std::printf("=== test_outbox ===\n");

    char tmpl[] = "/tmp/hanabi_outbox_test.XXXXXX";
    const char* dir = mkdtemp(tmpl);
    if (!dir) {
        std::printf("  FAIL: could not make a temp cache dir\n");
        return 1;
    }
    setenv("HANABI_CACHE_DIR", dir, 1);

    test_survives_a_restart(argv[0], dir);
    test_backoff_curve();
    test_a_failed_send_is_retried();
    test_one_dead_thread_does_not_starve_the_others();
    test_restore_does_not_reset_a_backoff();
    test_retry_now_reuses_the_durable_entry();
    test_attachment_retry_keeps_the_original_files();
    test_unknown_attachment_outcome_waits_for_manual_retry();
    test_a_hand_resend_does_not_double_send();
    test_a_draft_snapshot_holds_composers_apart_from_sent_work();

    unsetenv("HANABI_CACHE_DIR");
    std::string rm = std::string("rm -rf '") + dir + "'";
    (void)std::system(rm.c_str());

    if (g_failures == 0) {
        std::printf("=== test_outbox: ALL PASSED ===\n");
        return 0;
    }
    std::printf("=== test_outbox: %d FAILED ===\n", g_failures);
    return 1;
}
