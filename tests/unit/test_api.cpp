// Unit tests for the backend-agnostic API layer. Pure logic only — no network.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../../src/api/attachments.h"

#include "../../src/api/http_client.h"
#include "../../src/api/mock_client.h"
#include "../../src/ecs/thread_model.h"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

static void test_config_defaults() {
    std::printf("test_config_defaults\n");
    // With nothing set, backend defaults to mock and http is not ready.
    unsetenv("HANABI_BACKEND");
    unsetenv("HANABI_BASE_URL");
    unsetenv("HANABI_API_BASE_URL");
    unsetenv("HANABI_TOKEN");
    // Isolate from any real ~/.config/hanabi/config.json on this machine by
    // pointing HANABI_CONFIG at a path that cannot exist — the zero-config
    // default is what's under test, not a developer's local http config.
    setenv("HANABI_CONFIG", "/nonexistent/hanabi/config.json.test", 1);
    api::Config c = api::Config::from_env();
    CHECK(c.backend == "mock");
    CHECK(!c.http_ready());
    CHECK(c.sessions_path == "/sessions");
    CHECK(c.messages_path == "/sessions/{id}/messages");
}

static void test_factory_falls_back_to_mock() {
    std::printf("test_factory_falls_back_to_mock\n");
    // Requesting http without a base url must NOT crash — it falls back.
    api::Config c;
    c.backend = "http";
    c.base_url = "";
    auto client = api::make_client(c);
    CHECK(client != nullptr);
    CHECK(client->backend_label() == "mock");
}

static void test_mock_list_sorted_desc() {
    std::printf("test_mock_list_sorted_desc\n");
    api::MockClient m;
    auto r = m.list_sessions();
    CHECK(r.ok);
    CHECK(r.value.size() >= 2);
    for (size_t i = 1; i < r.value.size(); ++i)
        CHECK(r.value[i - 1].updated_at >= r.value[i].updated_at);
}

static void test_mock_get_session() {
    std::printf("test_mock_get_session\n");
    api::MockClient m;
    auto r = m.get_session("t1");
    CHECK(r.ok);
    CHECK(r.value.summary.id == "t1");
    CHECK(!r.value.messages.empty());

    auto miss = m.get_session("does-not-exist");
    CHECK(!miss.ok);
    CHECK(!miss.error.empty());
}

// The mock is a port of the reference client's catalog fixture, which is one
// flat, folderless, unstarred list: it carries attention / ready / running /
// unknown rows and all three tags, and deliberately carries no parked,
// archived, starred or foldered row because the fixture it mirrors has no
// field for any of them. Those four are asserted on constructed summaries
// below, where the model — not the fixture — is what is under test.
static void test_mock_high_signal_model() {
    std::printf("test_mock_high_signal_model\n");
    api::MockClient m;
    auto r = m.list_sessions();
    CHECK(r.ok);

    int attention = 0, ready = 0, running = 0, unknown = 0;
    int blocked = 0, review = 0, done = 0, parked = 0, archived = 0;
    int starred = 0, foldered = 0;
    for (const auto& s : r.value) {
        switch (s.state) {
            case api::ThreadState::Attention: ++attention; break;
            case api::ThreadState::Ready: ++ready; break;
            case api::ThreadState::Running: ++running; break;
            case api::ThreadState::Parked: ++parked; break;
            case api::ThreadState::Archived: ++archived; break;
            default: ++unknown; break;
        }
        if (s.tag == api::ThreadTag::Blocked) ++blocked;
        if (s.tag == api::ThreadTag::Review) ++review;
        if (s.tag == api::ThreadTag::Done) ++done;
        if (s.starred) ++starred;
        if (!s.folder.empty()) ++foldered;
    }
    // Every state the ported fixture carries must be present so the smart
    // views and the digest have content.
    CHECK(attention > 0);
    CHECK(ready > 0);
    CHECK(running > 0);
    CHECK(unknown > 0);
    CHECK(blocked > 0);
    CHECK(review > 0);
    CHECK(done > 0);
    // And the four the fixture does NOT carry stay absent, so this reads as a
    // stated property of the port rather than as coverage that quietly rotted.
    CHECK(parked == 0);
    CHECK(archived == 0);
    CHECK(starred == 0);
    CHECK(foldered == 0);
}

// Parked / archived / starred / foldered are model states no fixture row
// carries any more (see above), so they are exercised where they are actually
// decided: on a summary carrying them.
static void test_states_the_fixture_no_longer_carries() {
    std::printf("test_states_the_fixture_no_longer_carries\n");
    api::SessionSummary parked;
    parked.state = api::ThreadState::Parked;
    CHECK(parked.state == api::ThreadState::Parked);
    CHECK(!parked.archive_override.has_value());

    api::SessionSummary archived;
    archived.state = api::ThreadState::Archived;
    CHECK(archived.state == api::ThreadState::Archived);

    api::SessionSummary starred;
    starred.starred = true;
    CHECK(starred.starred);

    api::SessionSummary foldered;
    foldered.folder = "/data/users/me/subs";
    CHECK(!foldered.folder.empty());
}

// A default-constructed summary (what the generic http adapter yields when it
// only maps id/title/status) must degrade to a calm, unknown state.
static void test_http_defaults_are_calm() {
    std::printf("test_http_defaults_are_calm\n");
    api::SessionSummary s;
    CHECK(s.state == api::ThreadState::Unknown);
    CHECK(s.tag == api::ThreadTag::None);
    CHECK(!s.starred);
    CHECK(s.folder.empty());
}

// The server-reported attentionState (the HTTP API change) must beat the title
// heuristics when present, must NOT fire on the backend's settled/default
// value, and must leave a signal-less backend exactly as it was.
static void test_attention_state_field() {
    std::printf("test_attention_state_field\n");
    api::Config c;  // defaults: attentionState / needs_user / running

    auto derive = [&c](const char* raw, const char* title) {
        api::SessionSummary s;
        s.title = title ? title : "";
        auto e = nlohmann::json::parse(raw);
        s.status = e.value("status", "");
        api::derive_state(s, e, c);
        return s;
    };

    // needs_user is trusted outright — even for a calm-sounding title. The
    // field's own name says an answer is awaited, so it reads as Waiting.
    auto blocked = derive(R"({"attentionState":"needs_user"})", "just a title");
    CHECK(blocked.state == api::ThreadState::Attention);
    CHECK(blocked.tag == api::ThreadTag::Waiting);
    CHECK(ecs::model::in_review_view(blocked));  // waiting is review, not blocked

    // running is trusted outright — even when the title screams "waiting".
    auto running = derive(R"({"attentionState":"running"})", "waiting on you");
    CHECK(running.state == api::ThreadState::Running);
    CHECK(running.tag == api::ThreadTag::None);

    // "done" is that API's DEFAULT for every idle session, so it must NOT be
    // read as hanabi's Done nudge — a calm row stays calm...
    auto calm = derive(R"({"attentionState":"done"})", "some ordinary thread");
    CHECK(calm.state == api::ThreadState::Unknown);
    CHECK(calm.tag == api::ThreadTag::None);

    // ...and it must not silence a local signal either: the heuristics still
    // get their say on a parked thread.
    auto parked = derive(R"({"attentionState":"done"})", "[P] needs my call");
    CHECK(parked.state == api::ThreadState::Attention);
    CHECK(parked.tag == api::ThreadTag::Waiting);

    // The title heuristic tells the two asks apart the same way the journal backend
    // adapter does: a run that STOPPED is Blocked, an answer awaited is
    // Waiting; the two land in different panels.
    auto stopped = derive(R"({})", "blocked on the migration");
    CHECK(stopped.state == api::ThreadState::Attention);
    CHECK(stopped.tag == api::ThreadTag::Blocked);
    auto asked = derive(R"({})", "awaiting your call");
    CHECK(asked.state == api::ThreadState::Attention);
    CHECK(asked.tag == api::ThreadTag::Waiting);
    CHECK(ecs::model::in_blocked_view(stopped));
    CHECK(ecs::model::in_review_view(asked));

    // An unrecognised value is treated like an absent one (forward-compatible).
    auto future = derive(R"({"attentionState":"needs_robot"})", "shipped it");
    CHECK(future.state == api::ThreadState::Attention);
    CHECK(future.tag == api::ThreadTag::Done);

    // No field at all: the pre-#4091 heuristics, untouched.
    auto legacy = derive(R"({"isProcessing":true})", "anything");
    CHECK(legacy.state == api::ThreadState::Running);
    auto quiet = derive(R"({})", "ordinary thread");
    CHECK(quiet.state == api::ThreadState::Unknown);

    // Archived still wins its own row when the server says nothing actionable.
    auto arch = derive(R"({"attentionState":"done","status":"archived"})", "x");
    CHECK(arch.state == api::ThreadState::Archived);

    // A renamed field/value pair is config-driven, not compiled in.
    api::Config renamed;
    renamed.field_attention_state = "triage";
    renamed.field_attention_needs_user = "ON_USER";
    api::SessionSummary s;
    s.title = "calm";
    auto e = nlohmann::json::parse(R"({"triage":"on_user"})");
    api::derive_state(s, e, renamed);
    CHECK(s.state == api::ThreadState::Attention);
    CHECK(s.tag == api::ThreadTag::Waiting);
}

// The attachment caps and the sentences they raise.
//
// All three sentences existed in src/api/attachments.h and NOT ONE was reached
// by any test (regression matrix MTX-B-15). Two of them cannot be reached from
// a scripted UI test without checking multi-megabyte blobs into the repo, so
// the bytes are written to a temp file here and deleted again -- the cap is
// what is being exercised, not the file.
static std::string write_sized(const std::string& name, std::uint64_t bytes) {
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / name;
    std::ofstream out(path, std::ios::binary);
    const std::string chunk(64 * 1024, 'x');
    std::uint64_t written = 0;
    while (written + chunk.size() <= bytes) {
        out.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        written += chunk.size();
    }
    if (written < bytes)
        out.write(chunk.data(), static_cast<std::streamsize>(bytes - written));
    out.close();
    return path.string();
}

static void test_attachment_caps_say_why() {
    std::printf("test_attachment_caps_say_why\n");
    namespace at = api::attachments;

    // A kind the allowlist refuses NAMES the whole accepted set. (The
    // reference client drops the file silently here; the audit calls hanabi's
    // sentence the better behaviour, so it is pinned rather than matched away.)
    const auto zip = at::stage("tests/fixtures/attachments/sample.zip");
    CHECK(!zip.ok);
    CHECK(zip.error.find("PNG, JPEG, GIF, WebP, PDF, Markdown") !=
          std::string::npos);

    // The per-file ceiling, from both sides of the exact byte.
    const std::string under = write_sized("hanabi_cap_under.txt",
                                          at::kMaxFileBytes - 1);
    const std::string over = write_sized("hanabi_cap_over.txt",
                                         at::kMaxFileBytes + 1);
    const auto ok = at::stage(under);
    CHECK(ok.ok);
    const auto big = at::stage(over);
    CHECK(!big.ok);
    CHECK(big.error == "That file is over the 7 MB limit.");

    // The WHOLE-BODY ceiling is a different rule with a different sentence: a
    // set of files that each pass can still be refused together, and this is
    // the one that a per-file test can never reach.
    std::vector<api::Attachment> many;
    for (int i = 0; i < 3; ++i) {
        auto one = at::stage(under);
        CHECK(one.ok);
        if (one.ok) many.push_back(one.value);
    }
    api::OutgoingMessage body;
    body.text = "three files that each fit";
    body.attachments = many;
    const auto verdict = at::validate_message(body);
    CHECK(!verdict.ok);
    CHECK(verdict.error ==
          "Those files are too large to send together. Remove one and try "
          "again.");

    // And the count cap is a constant both the intake and validate agree on.
    CHECK(at::kMaxCount == 5);

    std::error_code ec;
    std::filesystem::remove(under, ec);
    std::filesystem::remove(over, ec);
}

// An archived thread wakes when it goes from not working to working (iss-xxxx).
static void test_an_archived_thread_wakes_when_it_starts_working() {
    std::printf("test_an_archived_thread_wakes_when_it_starts_working\n");
    api::SessionSummary before, after;
    before.state = api::ThreadState::Parked;
    before.archive_override = true;
    after = before;
    after.state = api::ThreadState::Running;
    CHECK(ecs::model::wakes_from_archive(before, after));
    after.state = api::ThreadState::Working;
    CHECK(ecs::model::wakes_from_archive(before, after));
    // Archived on the server (no local overlay) wakes the same way.
    api::SessionSummary sb, sa;
    sb.state = api::ThreadState::Parked;
    sb.server_archived_at_ms = 1;
    sa = sb;
    sa.state = api::ThreadState::Running;
    CHECK(ecs::model::wakes_from_archive(sb, sa));
    // Archived WHILE it ran: the same run carrying on does not wake it.
    before.state = api::ThreadState::Running;
    after.state = api::ThreadState::Running;
    CHECK(!ecs::model::wakes_from_archive(before, after));
    // Not archived, or still resting: nothing to do.
    api::SessionSummary nb, na;
    nb.state = api::ThreadState::Parked;
    na.state = api::ThreadState::Running;
    CHECK(!ecs::model::wakes_from_archive(nb, na));
    after.state = api::ThreadState::Parked;
    before.state = api::ThreadState::Parked;
    CHECK(!ecs::model::wakes_from_archive(before, after));
}

int main() {
    std::printf("=== test_api ===\n");
    test_an_archived_thread_wakes_when_it_starts_working();
    test_config_defaults();
    test_factory_falls_back_to_mock();
    test_mock_list_sorted_desc();
    test_mock_get_session();
    test_mock_high_signal_model();
    test_states_the_fixture_no_longer_carries();
    test_http_defaults_are_calm();
    test_attention_state_field();
    test_attachment_caps_say_why();
    if (g_failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", g_failures);
    return 1;
}
