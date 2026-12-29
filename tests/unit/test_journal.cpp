// Unit tests for the journal transport slice: query encoding and the
// env-driven config gate. No network — mint_token and the socket are covered
// by running the real thing, not by a test that would need a proxy.
//
// percent_encode earns a test because it fails SILENTLY: the verifier is
// `service:<name>`, and an unescaped colon comes back as an HTTP 400
// with an opaque body, which reads like an auth problem rather than a typo.
#include <atomic>
#include <chrono>
#include <mutex>
#include <future>
#include <functional>
#include <condition_variable>
#include <ctime>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <httplib.h>

#include "../../src/api/journal_auth.h"
#include "../../src/api/journal_client.h"
#include "../../src/api/catalog_packed.h"
#include "../../src/api/attachments.h"
#include "../../src/api/disk_cache.h"
#include "../../src/api/wire_envelope.h"
#include "../../src/api/wire_vocabulary.h"
#include "../../src/api/live_socket_policy.h"
#include "../../src/api/stream_budget.h"
#include "../../src/api/transcript_warm.h"
#include "../../src/version.h"
#include "../../src/ui/harness_names.h"
#include "../../src/ui/transcript_copy.h"
#include "../../src/ecs/thread_model.h"
#include "../../vendor/nlohmann/json.hpp"

static int g_failures = 0;
#define CHECK(cond)                                                 \
    do {                                                            \
        if (!(cond)) {                                              \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++g_failures;                                           \
        }                                                           \
    } while (0)

using api::journal::auth_config_from_env;
using api::journal::percent_encode;
using api::journal::parse_sessions_reply;
using api::journal::parse_page_frames;
using api::Role;
using api::journal::classify_live_frame;
using api::journal::classify_live_frame_parsed;
using api::journal::fold_session_renamed;
using api::SessionSummary;
using api::journal::delta_from_accumulated;
using LF = api::journal::LiveFrame;
using api::ThreadState;
using api::ThreadTag;

static void test_percent_encode_escapes_the_colon() {
    // The one that matters: the verifier's separator.
    CHECK(percent_encode("service:a.b.c") ==
          "service%3Aa.b.c");
}

static void test_percent_encode_keeps_unreserved() {
    // RFC 3986 unreserved: ALPHA / DIGIT / - . _ ~ pass through untouched.
    CHECK(percent_encode("azAZ09-._~") == "azAZ09-._~");
}

static void test_percent_encode_escapes_the_rest() {
    CHECK(percent_encode("a b") == "a%20b");
    CHECK(percent_encode("a/b") == "a%2Fb");
    CHECK(percent_encode("a&b=c") == "a%26b%3Dc");
    CHECK(percent_encode("") == "");
    // High bytes must not sign-extend into a negative index.
    CHECK(percent_encode("\xC3\xA9") == "%C3%A9");
}

static void test_unconfigured_by_default() {
    unsetenv("HANABI_JOURNAL_MINT_HOST");
    unsetenv("HANABI_JOURNAL_VERIFIER");
    unsetenv("HANABI_JOURNAL_HOST");
    const auto cfg = auth_config_from_env();
    // Nothing set means "run the mock", not "fail at startup" — this is what
    // keeps a machine with no proxy working out of the box.
    CHECK(!cfg.configured());
    CHECK(cfg.proxy_host == "127.0.0.1");
    CHECK(cfg.proxy_port == 10054);
    CHECK(cfg.validity_secs == 10800);
}

static void test_configured_needs_all_three() {
    setenv("HANABI_JOURNAL_MINT_HOST", "mint.example", 1);
    CHECK(!auth_config_from_env().configured());
    setenv("HANABI_JOURNAL_VERIFIER", "service:x", 1);
    CHECK(!auth_config_from_env().configured());
    setenv("HANABI_JOURNAL_HOST", "journal.example", 1);
    CHECK(auth_config_from_env().configured());
}

static void test_bad_numbers_keep_the_default() {
    setenv("HANABI_JOURNAL_PROXY_PORT", "not-a-port", 1);
    // A typo should not silently dial port 0.
    CHECK(auth_config_from_env().proxy_port == 10054);
    setenv("HANABI_JOURNAL_PROXY_PORT", "0", 1);
    CHECK(auth_config_from_env().proxy_port == 10054);
    setenv("HANABI_JOURNAL_PROXY_PORT", "9999", 1);
    CHECK(auth_config_from_env().proxy_port == 9999);
    unsetenv("HANABI_JOURNAL_PROXY_PORT");
}

static void test_empty_env_reads_as_unset() {
    setenv("HANABI_JOURNAL_PROXY_HOST", "", 1);
    // `FOO= ./hanabi` means "leave it alone", not "set it to nothing".
    CHECK(auth_config_from_env().proxy_host == "127.0.0.1");
    unsetenv("HANABI_JOURNAL_PROXY_HOST");
}


// --- sessions reply mapping -------------------------------------------------
// Shapes taken verbatim from a live `list` reply (2066 rows), including the
// nulls: 40 of those rows had title:null, which threw on the first live run
// because nlohmann's .value() only falls back for an ABSENT key.

static void test_null_title_falls_back_and_does_not_throw() {
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"a","title":null,"last_seq":5,
       "status":{"state":"done","subject":"Club table for M","attention":""}},
      {"session_id":"b","title":null,"last_seq":4}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 2);
    // A null title borrows the model's own subject rather than rendering blank.
    CHECK(out[0].title == "Club table for M");
    // With nothing to borrow, say so instead of leaving an unclickable row.
    CHECK(out[1].title == "(untitled)");
}

// iss-xxxx: the reference's ThreadTitle.named ladder on the wire. A stored
// title that is the create-time placeholder must not bury the subject; a
// server-generated title in `title` is adopted; a human title wins even
// when it reads as the placeholder; the headline is the last rung.
static void test_title_ladder_adopts_server_title() {
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"ph","title":"New session","last_seq":9,
       "status":{"state":"working","subject":"Counting invoices","headline":""}},
      {"session_id":"gen","title":"Invoice count for March","last_seq":8,
       "status":{"state":"working","subject":"Counting invoices","headline":""}},
      {"session_id":"hum","title":"New session","title_is_human":true,"last_seq":7,
       "status":{"state":"working","subject":"Counting invoices","headline":""}},
      {"session_id":"hl","title":null,"last_seq":6,
       "status":{"state":"working","subject":"","headline":"Working on it"}}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 4);
    CHECK(out[0].title == "Counting invoices");
    CHECK(out[1].title == "Invoice count for March");
    CHECK(out[2].title == "New session");
    CHECK(out[2].title_is_human);
    CHECK(out[3].title == "Working on it");
}

static void test_rows_sort_newest_first_by_seq() {
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"old","last_seq":1},
      {"session_id":"new","last_seq":900},
      {"session_id":"mid","last_seq":50}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 3);
    CHECK(out[0].id == "new");
    CHECK(out[1].id == "mid");
    CHECK(out[2].id == "old");
}

static void test_row_clocks_read_activity_then_event_and_run_complete() {
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"both","last_seq":9,"last_activity_unix_ms":5,"last_event_unix_ms":9,"last_run_complete_unix_ms":4},
      {"session_id":"zero","last_seq":8,"last_activity_unix_ms":0,"last_event_unix_ms":9},
      {"session_id":"event","last_seq":7,"last_event_unix_ms":9},
      {"session_id":"nullact","last_seq":6,"last_activity_unix_ms":null,"last_event_unix_ms":9},
      {"session_id":"neg","last_seq":5,"last_activity_unix_ms":-1,"last_event_unix_ms":-2,"last_run_complete_unix_ms":-3},
      {"session_id":"types","last_seq":4,"last_activity_unix_ms":true,"last_event_unix_ms":"9","last_run_complete_unix_ms":1.5},
      {"session_id":"huge","last_seq":3,"last_activity_unix_ms":18446744073709551615,"last_run_complete_unix_ms":9223372036854775807},
      {"session_id":"none","last_seq":2}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 8);
    const auto find = [&](const char* id) -> const api::SessionSummary* {
        for (const auto& s : out)
            if (s.id == id) return &s;
        return nullptr;
    };
    const auto* both = find("both");
    CHECK(both && both->last_event_unix_ms == std::optional<int64_t>{5} &&
          both->last_run_complete_unix_ms == std::optional<int64_t>{4});
    const auto* zero = find("zero");
    CHECK(zero && zero->last_event_unix_ms == std::optional<int64_t>{0});
    const auto* event = find("event");
    CHECK(event && event->last_event_unix_ms == std::optional<int64_t>{9} && !event->last_run_complete_unix_ms);
    const auto* nullact = find("nullact");
    CHECK(nullact && nullact->last_event_unix_ms == std::optional<int64_t>{9});
    const auto* neg = find("neg");
    CHECK(neg && !neg->last_event_unix_ms && !neg->last_run_complete_unix_ms);
    const auto* types = find("types");
    CHECK(types && !types->last_event_unix_ms && !types->last_run_complete_unix_ms);
    const auto* huge = find("huge");
    CHECK(huge && !huge->last_event_unix_ms && huge->last_run_complete_unix_ms == std::optional<int64_t>{INT64_MAX});
    const auto* none = find("none");
    CHECK(none && !none->last_event_unix_ms && !none->last_run_complete_unix_ms);
}

static void test_no_timestamp_on_this_wire() {
    // Documents a real gap rather than an oversight: the row has last_seq and
    // nothing clock-like, so relative time cannot be rendered from the list.
    const std::string reply =
        R"({"type":"sessions","sessions":[{"session_id":"a","last_seq":7}]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 1);
    CHECK(out[0].updated_at == 0);
}

static void test_children_fold_into_a_count_and_leave_the_list() {
    // A parent and its three sub-agents, exactly as the server sends them:
    // four rows, the children naming their parent. The sidebar must see ONE
    // row carrying 1/3, not four peers.
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"p","title":"coordinating","last_seq":9,
       "status":{"state":"working"}},
      {"session_id":"c1","title":"shard 1","last_seq":8,"parent":"p",
       "status":{"state":"working"}},
      {"session_id":"c2","title":"shard 2","last_seq":7,"parent":"p",
       "status":{"state":"done"}},
      {"session_id":"c3","title":"shard 3","last_seq":6,"parent":"p",
       "status":{"state":"blocked"}}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 1);
    CHECK(out[0].id == "p");
    CHECK(out[0].sub_agent_count == 3);
    // NONE of them is live, and the working one is the interesting case: it
    // CLAIMS to be working and has no run behind it, which the server's own
    // client calls a corpse — "spec 029 measured a 925-session fleet at 132
    // claiming `working` against 3 that really were" (the reference app,
    // HomeSessionList.swift, HomeGroup.of), and buckets as finished rather
    // than running. Counting a claim as a live worker is how "1/3" ends up on
    // a subtree where nothing has moved in a day.
    CHECK(out[0].sub_agent_running_count == 0);
    // The live child is the one the wire says is running, and it still counts.
    const auto live = parse_sessions_reply(R"({"type":"sessions","sessions":[
      {"session_id":"p","title":"coordinating","last_seq":9,
       "status":{"state":"working"},"running":true},
      {"session_id":"c1","title":"shard 1","last_seq":8,"parent":"p",
       "status":{"state":"working"},"running":true},
      {"session_id":"c2","title":"shard 2","last_seq":7,"parent":"p",
       "status":{"state":"done"}}
    ]})");
    CHECK(live.size() == 1);
    CHECK(live[0].sub_agent_count == 2);
    CHECK(live[0].sub_agent_running_count == 1);
}

static void test_a_childless_row_carries_no_count() {
    // Absent parentage must read as zero, not as an unset field the row then
    // draws a "0" for.
    const std::string reply =
        R"({"type":"sessions","sessions":[{"session_id":"a","last_seq":7}]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 1);
    CHECK(out[0].sub_agent_count == 0);
    CHECK(out[0].sub_agent_running_count == 0);
}

static void test_an_orphan_child_is_still_not_a_root_row() {
    // The parent is not in this page. The child is still a sub-agent, and
    // listing it as a top-level thread was the noise being removed -- so it
    // is dropped, and its count goes nowhere rather than onto a stranger.
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"root","last_seq":9},
      {"session_id":"orphan","last_seq":8,"parent":"absent"}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 1);
    CHECK(out[0].id == "root");
    CHECK(out[0].sub_agent_count == 0);
}

static void test_status_bag_drives_attention() {    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"blocked","last_seq":4,"status":{"state":"blocked"}},
      {"session_id":"review","last_seq":3,
       "status":{"state":"done","attention":"review"}},
      {"session_id":"done","last_seq":2,"status":{"state":"done"}},
      {"session_id":"working","last_seq":1,"status":{"state":"working"}},
      {"session_id":"live","last_seq":0,"status":{"state":"working"},
       "running":true},
      {"session_id":"dead","last_seq":0,"status":{"state":"failed"}}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 6);
    CHECK(out[0].state == ThreadState::Attention);
    CHECK(out[0].tag == ThreadTag::Blocked);
    // "done" plus an explicit review ask still wants the reader.
    CHECK(out[1].state == ThreadState::Attention);
    CHECK(out[1].tag == ThreadTag::Review);
    CHECK(out[2].state == ThreadState::Ready);
    CHECK(out[2].tag == ThreadTag::Done);
    // A `working` CLAIM with no run behind it is not a run. It keeps the
    // claim — the row still says the agent's last word was "working" — but it
    // is not Running, so nothing draws it a spinner.
    CHECK(out[3].state == ThreadState::Working);
    CHECK(out[4].state == ThreadState::Running);
    // "failed" is the fifth state the bag can carry. It used to match no
    // branch here at all and fell through to the resolved_status fallback,
    // which returned Ready — a dead run offered up as something to review.
    CHECK(out[5].state == ThreadState::Attention);
    CHECK(out[5].tag == ThreadTag::Failed);
}

static void test_falls_back_to_coarse_status_without_the_bag() {
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"run","last_seq":3,"running":true},
      {"session_id":"idle","last_seq":2,"running":false,
       "resolved_status":{"kind":"idle"}},
      {"session_id":"ok","last_seq":1,"running":false,
       "resolved_status":{"kind":"outcome"},"last_outcome":{"outcome":"completed"}}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 3);
    CHECK(out[0].state == ThreadState::Running);
    CHECK(out[1].state == ThreadState::Parked);
    CHECK(out[2].state == ThreadState::Ready);
    CHECK(out[2].tag == ThreadTag::Done);
}

static void test_unreadable_input_is_empty_not_a_crash() {
    CHECK(parse_sessions_reply("").empty());
    CHECK(parse_sessions_reply("not json").empty());
    CHECK(parse_sessions_reply(R"({"type":"sessions"})").empty());
    CHECK(parse_sessions_reply(R"({"type":"sessions","sessions":"nope"})").empty());
    // A row with no id could never be opened, so it is dropped, not rendered.
    CHECK(parse_sessions_reply(
              R"({"type":"sessions","sessions":[{"title":"x"}]})").empty());
}

static void test_workspace_becomes_the_folder() {
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"a","last_seq":1,"workspace":"/home/me/gdrive"}]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 1);
    CHECK(out[0].folder == "/home/me/gdrive");
}

static void test_per_session_scratch_workspace_is_not_a_folder() {
    // 2054 of 2066 live rows had a server-made scratch dir named after the
    // session. Grouping on those verbatim gave ~2055 folders of one session
    // each, which is a sidebar nobody can use. A path carrying its own session
    // id is machine-generated, not a place a person picked.
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"0051e820-bf8c","last_seq":2,
       "workspace":"/tmp/example-101-workspace/0051e820-bf8c"},
      {"session_id":"b","last_seq":1,"workspace":"/tmp"}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 2);
    CHECK(out[0].folder == "");      // scratch: no folder at all
    CHECK(out[1].folder == "/tmp");  // a real directory still groups
}


// --- the keyed fold ---------------------------------------------------------
// Shapes copied from a live `page` reply. The wire carries EVENTS, not
// messages: a tool row is assembled from up to three frames arriving apart.

static void test_user_and_assistant_text_become_messages() {
    const std::string reply = R"({"type":"page","done":true,"frames":[
      {"seq":1,"created_at_unix_ms":1700000000000,
       "event":{"type":"user_input","text":"hello"}},
      {"seq":2,"created_at_unix_ms":1700000002000,
       "event":{"type":"block","block":{"kind":"text","text":"hi back"}}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 2);
    CHECK(out[0].role == Role::User);
    CHECK(out[0].text == "hello");
    // Milliseconds on the wire, seconds in Message.
    CHECK(out[0].created_at == 1700000000);
    CHECK(out[1].role == Role::Assistant);
    CHECK(out[1].text == "hi back");
}

static void test_thinking_is_marked_not_presented_as_speech() {
    const std::string reply = R"({"type":"page","frames":[
      {"seq":1,"event":{"type":"block","block":{"kind":"thinking","text":"hmm"}}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 1);
    CHECK(out[0].subtitle == "thinking");
}

static void test_tool_result_folds_back_into_its_intent() {
    // The result names the intent's SEQ and arrives later; it must complete
    // that row rather than append one of its own.
    const std::string reply = R"({"type":"page","frames":[
      {"seq":10,"created_at_unix_ms":1700000000000,
       "event":{"type":"tool_intent","tool":"bash",
                "input":"{\"command\":\"ls -l\"}"}},
      {"seq":11,"event":{"type":"tool_node_selected","intent":10,
                         "node_id":"host.example"}},
      {"seq":12,"created_at_unix_ms":1700000003000,
       "event":{"type":"tool_result","intent":10,
                "outcome":{"outcome":"success",
                           "content":{"text":"total 0"}}}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 1);              // three frames, ONE row
    CHECK(out[0].role == Role::Tool);
    CHECK(out[0].subtitle == "bash");
    // The command, not {"command":"ls -l"}.
    CHECK(out[0].text == "ls -l");
    CHECK(out[0].tool_status == "completed");
    CHECK(out[0].tool_result == "total 0");
    CHECK(out[0].tool_node == "host.example");
    CHECK(out[0].tool_duration_ms == 3000);
}

static void test_failed_tool_reports_failed() {
    const std::string reply = R"({"type":"page","frames":[
      {"seq":10,"event":{"type":"tool_intent","tool":"bash","input":"{}"}},
      {"seq":11,"event":{"type":"tool_result","intent":10,
                         "outcome":{"outcome":"error"}}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 1);
    CHECK(out[0].tool_status == "failed");
}

static void test_result_for_an_offpage_intent_is_dropped() {
    // Paging backwards splits turns: a result whose intent is older than this
    // page has no row to complete, and must not invent one.
    const std::string reply = R"({"type":"page","frames":[
      {"seq":11,"event":{"type":"tool_result","intent":999,
                         "outcome":{"outcome":"success"}}}
    ]})";
    CHECK(parse_page_frames(reply).empty());
}

static void test_tool_use_block_does_not_double_the_row() {
    // The model ANNOUNCES a call as a block and the call itself arrives as
    // tool_intent with the same call_id. Rendering both doubles every tool row.
    const std::string reply = R"({"type":"page","frames":[
      {"seq":1,"event":{"type":"block","block":{"kind":"tool_use",
        "call_id":"c1","tool":"bash","input":"{}"}}},
      {"seq":2,"event":{"type":"tool_intent","call_id":"c1","tool":"bash",
        "input":"{\"command\":\"true\"}"}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 1);
    CHECK(out[0].role == Role::Tool);
}

static void test_a_read_intent_headlines_its_file() {
    const std::string reply = R"({"type":"page","frames":[
      {"seq":10,"event":{"type":"tool_intent","tool":"Read",
                         "input":"{\"file_path\":\"/repo/src/a.h\",\"offset\":0,\"limit\":40}"}},
      {"seq":11,"event":{"type":"tool_intent","tool":"meta__run",
                         "input":"{\"command\":\"oncall.rotation list\"}"}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 2);
    CHECK(out[0].subtitle == "Read");
    CHECK(out[0].text == "/repo/src/a.h  lines 1\xe2\x80\x93" "40");
    CHECK(out[1].text == "oncall.rotation list");
}

static void test_known_bookkeeping_events_fold_as_nothing() {
    const std::string reply = R"({"type":"page","frames":[
      {"seq":1,"event":{"type":"run_started"}},
      {"seq":2,"event":{"type":"model_call_settled"}},
      {"seq":3,"event":{"type":"noop"}},
      {"seq":4,"event":{"type":"user_input","text":"still here"}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 1);
    CHECK(out[0].text == "still here");
}

static void test_an_unknown_event_draws_a_row_naming_its_tag() {
    // The server says the vocabulary grows. A tag this build has never seen
    // must not vanish: the reader gets a muted row that names it.
    const std::string reply = R"({"type":"page","frames":[
      {"seq":3,"created_at_unix_ms":1700000000000,
       "event":{"type":"something_invented_next_quarter","x":1}},
      {"seq":4,"event":{"type":"user_input","text":"still here"}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 2);
    CHECK(out[0].kind == api::EventKind::Unsupported);
    CHECK(out[0].role == Role::System);
    CHECK(out[0].subtitle == "something_invented_next_quarter");
    CHECK(out[0].created_at == 1700000000);
    CHECK(out[1].text == "still here");
}


static std::string element_frame(int seq, const char* instance, int revision,
                                 const char* projection,
                                 const char* extra = "") {
    return "{\"seq\":" + std::to_string(seq) +
           ",\"created_at_unix_ms\":" + std::to_string(1700000000000LL + seq * 1000LL) +
           ",\"event\":{\"type\":\"element_emitted\",\"element\":{"
           "\"instance\":\"" + std::string(instance) + "\","
           "\"revision\":" + std::to_string(revision) + ","
           "\"placement\":\"pinned\",\"element\":\"std/Table\","
           "\"tree\":{\"kind\":\"table\",\"children\":[]},"
           "\"projection\":\"" + std::string(projection) + "\","
           "\"title\":\"Shard health\",\"run\":1" + std::string(extra) + "}}}";
}

static void test_a_confinement_change_is_a_silent_wire_event() {
    const std::string reply = "{\"type\":\"page\",\"frames\":[" +
        std::string(R"({"seq":1,"event":{"type":"user_input","text":"hi"}},)") +
        std::string(R"({"seq":2,"event":{"type":"confinement_changed","sandbox_preset":"none","internet":null}},)") +
        std::string(R"({"seq":3,"event":{"type":"block","block":{"kind":"text","text":"there"}}})") +
        "]}";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 2);
    CHECK(out[0].role == Role::User && out[1].role == Role::Assistant);
    for (const auto& m : out) CHECK(m.kind != api::EventKind::Unsupported);
}

static void test_a_voice_turn_is_an_unsupported_row_that_carries_none_of_its_payload() {
    const std::string reply = "{\"type\":\"page\",\"frames\":[" +
        std::string(R"({"seq":1,"event":{"type":"user_input","text":"hi"}},)") +
        std::string(R"({"seq":2,"event":{"type":"voice_turn","call_id":"call-7f3a","speaker":"agent","status":"interrupted","text":"two shards landed"}},)") +
        std::string(R"({"seq":3,"event":{"type":"block","block":{"kind":"text","text":"there"}}})") +
        "]}";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 3);
    CHECK(out[1].kind == api::EventKind::Unsupported);
    CHECK(out[1].subtitle == "voice_turn");
    CHECK(out[1].text.empty());
    for (const auto& m : out)
        for (const char* leak : {"call-7f3a", "two shards landed", "interrupted", "agent"})
            CHECK(m.text.find(leak) == std::string::npos && m.subtitle.find(leak) == std::string::npos);
}

// A std/Table's cells ride tree.p; the row shows them, not the one-line
// summary its projection is (iss-xxxx).
static void test_a_table_element_row_shows_its_cells() {
    const std::string reply = "{\"type\":\"page\",\"frames\":[" +
        std::string(R"j({"seq":1,"event":{"type":"element_emitted","element":{"instance":"audit","revision":1,)j"
                    R"j("placement":"inline","element":"std/Table","run":1,"projection":"Table: 2 rows (Activity, Measured)",)j"
                    R"j("tree":{"kind":"table","p":{"cols":["Activity","Measured"],"rows":[["Read","4 min"],["Gate",21]]}}}}})j") +
        "]}";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 1);
    if (out.size() == 1) {
        CHECK(out[0].kind == api::EventKind::Element);
        CHECK(out[0].text == "Activity | Measured\nRead | 4 min\nGate | 21");
        CHECK(out[0].element().projection == "Table: 2 rows (Activity, Measured)");
    }
}

// A std/Chart's rows+encoding ride tree.p through the wire: the row keeps
// the values as text and carries the fence JSON the plotter draws
// (iss-xxxx). Regression: revert element_chart wiring and chart_source is
// empty while the projection summary still shows.
static void test_a_chart_element_row_carries_its_plot_data() {
    const std::string reply = "{\"type\":\"page\",\"frames\":[" +
        std::string(R"j({"seq":1,"event":{"type":"element_emitted","element":{"instance":"queue","revision":1,)j"
                    R"j("placement":"inline","element":"std/Chart","run":1,"projection":"Chart: 2 series","title":"Queue",)j"
                    R"j("tree":{"t":"std/Chart","p":{"title":"Queue","kind":"line","rows":[{"day":"Mon","queue":"del","depth":4},{"day":"Tue","queue":"del","depth":7}],"encoding":{"x":"day","y":"depth","color":"queue"}}}}}})j") +
        "]}";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 1);
    if (out.size() == 1) {
        CHECK(out[0].text == "Queue (line)\ndel: Mon=4 Tue=7");
        CHECK(out[0].element().chart_source.find("\"type\":\"line\"") != std::string::npos);
        CHECK(out[0].element().chart_source.find("\"y\":7") != std::string::npos);
    }
}

static void test_an_element_emit_is_one_row_at_its_seq_not_an_unknown_event() {
    const std::string reply = "{\"type\":\"page\",\"frames\":[" +
        std::string(R"({"seq":1,"event":{"type":"user_input","text":"show the table"}},)") +
        element_frame(2, "shard-health", 1, "A ok\\nB ok") + "," +
        R"({"seq":3,"event":{"type":"block","block":{"kind":"text","text":"there"}}})" +
        "]}";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 3);
    CHECK(out[1].kind == api::EventKind::Element);
    CHECK(out[1].role == Role::System);
    CHECK(out[1].id == "element:shard-health");
    CHECK(out[1].subtitle == "Shard health");
    CHECK(out[1].text == "A ok\nB ok");
    CHECK(out[1].element().instance == "shard-health");
    CHECK(out[1].element().revision == 1);
    CHECK(out[1].element().placement == "pinned");
    CHECK(out[1].element().element == "std/Table");
    CHECK(out[1].element().run == 1);
    CHECK(out[1].element().anchor_seq == 2);
    CHECK(out[1].created_at == 1700000002);
    CHECK(out[2].text == "there");
    CHECK(out[1].text.find("children") == std::string::npos);
}

static void test_a_page_folds_every_revision_of_an_instance_into_one_row() {
    const std::string reply = "{\"type\":\"page\",\"frames\":[" +
        std::string(R"({"seq":10,"event":{"type":"user_input","text":"show"}},)") +
        element_frame(11, "shard-health", 1, "rev one") + "," +
        R"({"seq":12,"event":{"type":"block","block":{"kind":"text","text":"first"}}},)" +
        element_frame(13, "shard-health", 2, "rev two") + "," +
        R"({"seq":14,"event":{"type":"block","block":{"kind":"text","text":"second"}}},)" +
        element_frame(15, "shard-health", 3, "rev three") +
        "]}";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 4);
    CHECK(out[0].text == "show");
    CHECK(out[1].id == "element:shard-health");
    CHECK(out[1].text == "rev three");
    CHECK(out[1].element().revision == 3);
    CHECK(out[1].element().anchor_seq == 11);
    CHECK(out[1].created_at == 1700000015);
    CHECK(out[2].text == "first");
    CHECK(out[3].text == "second");
    const auto again = parse_page_frames(reply);
    CHECK(again.size() == out.size());
    CHECK(again[1].text == out[1].text && again[1].element() == out[1].element());
}

static void test_a_malformed_element_frame_is_the_degraded_row_at_its_seq() {
    const std::string long_instance(121, 'i');
    const std::string reply = "{\"type\":\"page\",\"frames\":[" +
        element_frame(1, "zero-rev", 0, "x") + "," +
        R"({"seq":2,"event":{"type":"element_emitted","element":{"instance":"no-proj","revision":1,"placement":"inline","element":"std/Note","run":0}}},)" +
        element_frame(3, long_instance.c_str(), 1, "x") + "," +
        R"({"seq":4,"event":{"type":"element_emitted","element":"not an object"}},)" +
        R"({"seq":5,"event":{"type":"element_emitted"}},)" +
        element_frame(6, "fine", 1, "ok") +
        "]}";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 6);
    // The long instance is a coordinate, kept whole: it parses now.
    for (std::size_t i : {0u, 1u, 3u, 4u}) {
        CHECK(out[i].kind == api::EventKind::Unsupported);
        CHECK(out[i].subtitle == "element_emitted");
        CHECK(out[i].id == std::to_string(i + 1));
    }
    CHECK(out[2].kind == api::EventKind::Element);
    CHECK(out[2].element().instance == long_instance);
    CHECK(out[5].kind == api::EventKind::Element);
    CHECK(out[5].text == "ok");
    const std::string huge(16 * 1024 + 1, 'p');
    const auto big = parse_page_frames("{\"type\":\"page\",\"frames\":[" +
                                       element_frame(7, "big", 1, huge.c_str()) + "]}");
    // An oversized projection truncates; the card still stands.
    CHECK(big.size() == 1 && big[0].kind == api::EventKind::Element);
    CHECK(big[0].element().projection.size() == 16 * 1024);
    const auto sparse = parse_page_frames(R"({"type":"page","frames":[
      {"seq":8,"event":{"type":"element_emitted","element":{"instance":"bare","revision":1,"placement":"inline","element":"std/Note","projection":"","run":0}}},
      {"seq":9,"event":{"type":"element_emitted","element":{"instance":"runless","revision":1,"placement":"inline","element":"std/Note","projection":"x"}}}
    ]})");
    CHECK(sparse.size() == 2 && sparse[0].kind == api::EventKind::Element);
    CHECK(sparse[0].subtitle == "std/Note" && sparse[0].text == "std/Note");
    CHECK(sparse[0].element().run == 0);
    CHECK(sparse[1].kind == api::EventKind::Unsupported && sparse[1].id == "9");
    api::ElementFacts facts;
    CHECK(api::journal::element_facts_from_json(
        R"({"instance":"a","revision":2,"placement":"artifact","element":"std/Card","projection":"p","run":3,"artifact":{"artifact_id":"art_9","version_id":"v2"}})",
        &facts));
    CHECK(facts.run == 3);
    CHECK(facts.artifact_id == "art_9" && facts.artifact_version_id == "v2");
    CHECK(!api::journal::element_facts_from_json(R"({"instance":"a","revision":-1,"placement":"inline","element":"e","projection":"p"})", &facts));
    CHECK(!api::journal::element_facts_from_json(R"({"instance":"a","revision":1,"placement":"inline","element":"e","projection":"p","run":"one"})", &facts));
    CHECK(!api::journal::element_facts_from_json("not json", &facts));
}

static void test_the_attach_seed_folds_into_the_page_and_moves_a_windowed_anchor() {
    api::Session session;
    session.messages = parse_page_frames("{\"type\":\"page\",\"frames\":[" +
        std::string(R"({"seq":40,"event":{"type":"user_input","text":"later question"}},)") +
        element_frame(45, "shard-health", 3, "rev three") + "," +
        R"({"seq":50,"event":{"type":"block","block":{"kind":"text","text":"answer"}}})" +
        "]}");
    CHECK(session.messages.size() == 3);
    CHECK(session.messages[1].id == "element:shard-health");
    const std::string hello = R"({"type":"hello","capabilities":["elements_v1"],"state":{"elements":[
      {"anchor_seq":15,"instance":"shard-health","revision":3,"placement":"pinned","element":"std/Table","projection":"rev three","title":"Shard health","run":1},
      {"anchor_seq":30,"instance":"run-summary","revision":1,"placement":"artifact","element":"std/Card","projection":"","title":"Run summary","run":1,"artifact":{"artifact_id":"art_9","version_id":"v1"}},
      {"anchor_seq":31,"instance":"broken","revision":0,"placement":"inline","element":"std/Note","projection":"x","run":1},
      {"instance":"unanchored","revision":1,"placement":"inline","element":"std/Note","projection":"x","run":1},
      {"anchor_seq":32,"instance":"runless","revision":1,"placement":"inline","element":"std/Note","projection":"x"},
      {"anchor_seq":33,"instance":"run-zero","revision":1,"placement":"inline","element":"std/Note","projection":"first run","run":0}
    ]}})";
    const auto outcome = api::journal::parse_element_state(hello, session);
    CHECK(outcome.folded == 3);
    CHECK(outcome.skipped == 3);
    CHECK(session.elements_advertised);
    CHECK(session.messages.size() == 5);
    CHECK(session.messages[0].id == "element:shard-health");
    CHECK(session.messages[0].element().anchor_seq == 15);
    CHECK(session.messages[0].text == "rev three");
    CHECK(session.messages[0].element().revision == 3);
    CHECK(session.messages[1].id == "element:run-summary");
    CHECK(session.messages[1].element().anchor_seq == 30);
    CHECK(session.messages[1].text == "Run summary");
    CHECK(session.messages[1].element().artifact_id == "art_9");
    CHECK(session.messages[2].id == "element:run-zero");
    CHECK(session.messages[2].element().run == 0);
    CHECK(session.messages[3].text == "later question");
    CHECK(session.messages[4].text == "answer");
    const auto again = api::journal::parse_element_state(hello, session);
    CHECK(again.folded == 3 && session.messages.size() == 5);
}

static void test_the_elements_capability_is_recorded_and_changes_nothing() {
    api::Session with;
    api::Session without;
    const char* elements = R"("elements":[{"anchor_seq":5,"instance":"i","revision":1,"placement":"inline","element":"std/Note","projection":"note","run":1}])";
    api::journal::parse_element_state(
        std::string(R"({"type":"hello","capabilities":["elements_v1","halt_v1"],"state":{)") + elements + "}}", with);
    api::journal::parse_element_state(
        std::string(R"({"type":"hello","capabilities":["halt_v1"],"state":{)") + elements + "}}", without);
    CHECK(with.elements_advertised);
    CHECK(!without.elements_advertised);
    CHECK(with.messages.size() == 1 && without.messages.size() == 1);
    CHECK(with.messages[0].text == without.messages[0].text);
    CHECK(with.messages[0].element() == without.messages[0].element());
    api::Session bare;
    const auto none = api::journal::parse_element_state(R"({"type":"hello","state":{}})", bare);
    CHECK(none.folded == 0 && none.skipped == 0 && bare.messages.empty());
    CHECK(!bare.elements_advertised);
    const auto junk = api::journal::parse_element_state("{{not json", bare);
    CHECK(junk.folded == 0 && junk.skipped == 0);
}

static void test_progress_and_harness_config_events_fold_as_nothing() {
    const std::string reply = R"({"type":"page","frames":[
      {"seq":1,"event":{"type":"task_progress","task":"7","done":2,"total":5}},
      {"seq":2,"event":{"type":"options.harness_config_set","key":"model"}},
      {"seq":3,"event":{"type":"options.harness_config_resolved","key":"model"}},
      {"seq":4,"event":{"type":"user_input","text":"still here"}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 1);
    CHECK(out[0].text == "still here");
}

static bool has_control_bytes(const std::string& s) {
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7f) return true;
    return false;
}

static void test_declared_tool_calls_that_did_not_run_are_counted_on_the_run_terminal() {
    std::printf("test_declared_tool_calls_that_did_not_run_are_counted_on_the_run_terminal\n");
    namespace tc = hanabi::transcript_copy;
    const std::string t1 = R"({"type":"page","frames":[
      {"seq":10,"event":{"type":"run_started","run":10}},
      {"seq":11,"event":{"type":"tool_run_requested","calls":[{"tool":"a"},{"tool":"b","input":"x"},{"tool":"c","timeout_ms":5},{"input":"no tool"}]}},
      {"seq":12,"event":{"type":"tool_intent","tool":"a","input":"{}","call_id":"tool_run:10:0"}},
      {"seq":13,"event":{"type":"tool_intent","tool":"z","input":"{}","call_id":"call_free"}},
      {"seq":14,"event":{"type":"block","block":{"kind":"text","text":"Done what I could."}}},
      {"seq":15,"event":{"type":"run_finished","run":10,"outcome":{"outcome":"failed"}}}
    ]})";
    auto out = parse_page_frames(t1);
    CHECK(out.size() == 3);
    for (const auto& m : out) CHECK(m.kind != api::EventKind::Unsupported);
    CHECK(out[2].role == Role::Assistant && out[2].text == "Done what I could.");
    CHECK(out[2].run_outcome == "failed");
    CHECK(out[2].run_note == "2 of 3 declared calls did not run");
    CHECK(out[0].run_outcome.empty() && out[1].run_outcome.empty());
    CHECK(tc::body_of(out[2]) ==
          "### **Assistant**\n\nDone what I could.\n\n---\n\n"
          "*(turn failed \xc2\xb7 2 of 3 declared calls did not run)*\n\n");

    const std::string t2 = R"({"type":"page","frames":[
      {"seq":20,"event":{"type":"run_started","run":20}},
      {"seq":21,"event":{"type":"tool_run_requested","calls":[{"tool":"only"}]}},
      {"seq":22,"event":{"type":"run_finished","run":20}}
    ]})";
    out = parse_page_frames(t2);
    CHECK(out.size() == 1);
    CHECK(out[0].kind == api::EventKind::RunOutcome && out[0].id == "run_finished:20");
    CHECK(out[0].text.empty() && out[0].run_outcome == "completed");
    CHECK(out[0].run_note == "1 of 1 declared call did not run");
    CHECK(tc::body_of(out[0]) == "---\n\n*(turn completed \xc2\xb7 1 of 1 declared call did not run)*\n\n");

    const std::string t3 = R"({"type":"page","frames":[
      {"seq":30,"event":{"type":"run_started","run":30}},
      {"seq":31,"event":{"type":"tool_run_requested","calls":[{"tool":"a"},{"tool":"b"},{"tool":"c"}]}},
      {"seq":32,"event":{"type":"tool_intent","tool":"a","input":"{}","call_id":"tool_run:30:0"}},
      {"seq":33,"event":{"type":"tool_intent","tool":"b","input":"{}","call_id":"tool_run:30:1"}},
      {"seq":34,"event":{"type":"tool_intent","tool":"c","input":"{}","call_id":"tool_run:30:2"}},
      {"seq":35,"event":{"type":"run_finished","run":30,"outcome":{"outcome":"completed"}}}
    ]})";
    out = parse_page_frames(t3);
    CHECK(out.size() == 3);
    CHECK(out[2].run_outcome == "completed" && out[2].run_note.empty());
    CHECK(tc::body_of(out[2]).find("*(turn completed)*") != std::string::npos);
    const std::string quiet = R"({"type":"page","frames":[
      {"seq":36,"event":{"type":"run_started","run":36}},
      {"seq":37,"event":{"type":"run_finished","run":36}}
    ]})";
    CHECK(parse_page_frames(quiet).empty());

    const std::string t4 = R"({"type":"page","frames":[
      {"seq":40,"event":{"type":"run_started","run":40}},
      {"seq":41,"event":{"type":"tool_run_requested","calls":[{"tool":"a"},{"tool":"b"}]}},
      {"seq":41,"event":{"type":"tool_run_requested","calls":[{"tool":"a"},{"tool":"b"}]}},
      {"seq":42,"event":{"type":"tool_run_requested","calls":[{"tool":"a"},{"tool":"b"},{"tool":"c"},{"tool":"d"}]}},
      {"seq":43,"event":{"type":"tool_intent","tool":"a","input":"{}","call_id":"tool_run:40:0"}},
      {"seq":44,"event":{"type":"block","block":{"kind":"text","text":"first run's answer"}}},
      {"seq":45,"event":{"type":"run_finished","run":40}},
      {"seq":50,"event":{"type":"run_started","run":50}},
      {"seq":51,"event":{"type":"tool_run_requested","calls":[{"tool":"q"}]}},
      {"seq":52,"event":{"type":"run_finished","run":50,"outcome":{"outcome":"failed"}}}
    ]})";
    out = parse_page_frames(t4);
    CHECK(out.size() == 3);
    CHECK(out[1].text == "first run's answer");
    CHECK(out[1].run_outcome == "completed" && out[1].run_note == "1 of 2 declared calls did not run");
    CHECK(out[2].kind == api::EventKind::RunOutcome && out[2].id == "run_finished:50");
    CHECK(out[2].run_outcome == "failed" && out[2].run_note == "1 of 1 declared call did not run");

    const std::string t5 = R"({"type":"page","frames":[
      {"seq":61,"event":{"type":"tool_run_requested","calls":[{"tool":"a"}]}},
      {"seq":60,"event":{"type":"run_started","run":60}},
      {"seq":62,"event":{"type":"tool_run_requested","calls":[]}},
      {"seq":63,"event":{"type":"run_finished","run":60,"outcome":{"outcome":"failed"}}}
    ]})";
    out = parse_page_frames(t5);
    CHECK(out.size() == 1);
    CHECK(out[0].kind == api::EventKind::RunOutcome && out[0].run_outcome == "failed" &&
          out[0].run_note.empty());

    const std::string bc = R"({"type":"page","frames":[
      {"seq":70,"event":{"type":"run_started","run":70}},
      {"seq":71,"event":{"type":"tool_run_requested","calls":[{"tool":"a"},{"tool":"b"}]}},
      {"seq":72,"event":{"type":"block","block":{"kind":"text","text":"the answer"}}},
      {"seq":73,"event":{"type":"block","block":{"kind":"thinking","text":"afterthought"}}},
      {"seq":74,"event":{"type":"run_finished","run":70}},
      {"seq":80,"event":{"type":"run_started","run":80}},
      {"seq":81,"event":{"type":"tool_run_requested","calls":[{"tool":"a"}]}},
      {"seq":82,"event":{"type":"block","block":{"kind":"thinking","text":"only reasoning"}}},
      {"seq":83,"event":{"type":"run_finished","run":80}}
    ]})";
    out = parse_page_frames(bc);
    CHECK(out.size() == 4);
    CHECK(out[0].text == "the answer" && out[0].run_note == "2 of 2 declared calls did not run");
    CHECK(out[1].kind == api::EventKind::Thinking && out[1].run_outcome.empty());
    CHECK(out[2].kind == api::EventKind::Thinking && out[2].run_outcome.empty());
    CHECK(out[3].kind == api::EventKind::RunOutcome && out[3].id == "run_finished:80");
    CHECK(out[3].run_note == "1 of 1 declared call did not run");
    CHECK(tc::body_of(out[1]).empty());
    CHECK(tc::body_of(out[3]) == "---\n\n*(turn completed \xc2\xb7 1 of 1 declared call did not run)*\n\n");

    using api::journal::undispatched_declared_calls_note;
    CHECK(undispatched_declared_calls_note(3, 1) == "2 of 3 declared calls did not run");
    CHECK(undispatched_declared_calls_note(1, 0) == "1 of 1 declared call did not run");
    CHECK(undispatched_declared_calls_note(3, 3).empty());
    CHECK(undispatched_declared_calls_note(0, 0).empty());
    CHECK(undispatched_declared_calls_note(2, 5).empty());
}

static void test_a_delivered_input_is_labelled_by_its_source_kind() {
    std::printf("test_a_delivered_input_is_labelled_by_its_source_kind\n");
    const std::string reply = R"({"type":"page","frames":[
      {"seq":1,"event":{"type":"user_input","text":"[goal driver] check the goal","origin":"delivery","source":{"kind":"goal_drive","revision":3}}},
      {"seq":2,"event":{"type":"user_input","text":"a task","origin":"delivery","source":{"kind":"task","task":12}}},
      {"seq":3,"event":{"type":"user_input","text":"a check","origin":"delivery","source":{"kind":"task_check","task":"12"}}},
      {"seq":4,"event":{"type":"user_input","text":"hook says","origin":"delivery","source":{"kind":"hook"}}},
      {"seq":5,"event":{"type":"user_input","text":"a sub","origin":"delivery","source":{"kind":"delivery"}}},
      {"seq":6,"event":{"type":"user_input","text":"cancelled","origin":"delivery","source":{"kind":"task_cancel_notice"}}},
      {"seq":7,"event":{"type":"user_input","text":"mystery","origin":"delivery","source":{"kind":"something_new"}}},
      {"seq":8,"event":{"type":"user_input","text":"no source","origin":"delivery"}},
      {"seq":9,"event":{"type":"user_input","text":"typed by a person"}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 9);
    for (std::size_t i = 0; i < 8; ++i) {
        CHECK(out[i].kind == api::EventKind::Delivery);
        CHECK(out[i].role == Role::System);
    }
    CHECK(out[0].subtitle == "goal driver" && out[0].text == "[goal driver] check the goal");
    CHECK(out[1].subtitle == "task 12");
    CHECK(out[2].subtitle == "task check 12");
    CHECK(out[3].subtitle == "hook output");
    CHECK(out[4].subtitle == "subscription");
    CHECK(out[5].subtitle == "task cancelled");
    CHECK(out[6].subtitle.empty());
    CHECK(out[7].subtitle.empty());
    CHECK(out[8].kind == api::EventKind::Text && out[8].role == Role::User);
    CHECK(api::journal::delivery_label_for("goal_drive", "") == "goal driver");
    CHECK(api::journal::delivery_label_for("task", "") == "task");
    CHECK(api::journal::delivery_label_for("", "").empty());
    // The reference's D123456789 arms.
    CHECK(api::journal::delivery_label_for("handoff", "") == "handoff brief");
    CHECK(api::journal::delivery_label_for("hook_delay_notice", "7") == "hook delayed");
    // Every dial declares the multiplexed dialect, this client, and the
    // connection-hello ask. The app identity rides along only when it is a
    // number.
    api::journal::AuthConfig c;
    c.host = "journal.example:443";
    const std::string tail = std::string("&mux=1&client=hanabi/") + hanabi::kVersion +
                             "&corr=1&caps=corr_v1";
    CHECK(api::journal::ws_chat_url(c) ==
          "ws://journal.example:443/ws/chat?v=1" + tail);
    c.app_id = "1234567890123456";
    CHECK(api::journal::ws_chat_url(c) ==
          "ws://journal.example:443/ws/chat?v=1&app_id=1234567890123456" + tail);
    c.app_id = "12&x=1";
    CHECK(api::journal::ws_chat_url(c) ==
          "ws://journal.example:443/ws/chat?v=1" + tail);
    // A `+` in a version survives form decoding only escaped, and a version
    // that is not a coordinate declares the product alone.
    CHECK(api::journal::client_declaration("1.0+x") == "hanabi/1.0+x");
    CHECK(api::journal::dial_query_value("hanabi/1.0+x") == "hanabi/1.0%2Bx");
    CHECK(api::journal::client_declaration(" (dev) ") == "hanabi/dev");
    CHECK(api::journal::client_declaration("") == "hanabi");
    CHECK(api::journal::user_agent() ==
          std::string("Hanabi/") + hanabi::kVersion + " (macOS)");
    // The mint path is the public template unless local configuration
    // replaces it.
    c.verifier = "service:x.y";
    c.validity_secs = 60;
    CHECK(api::journal::mint_path(c) ==
          "/create?verifiers=service%3Ax.y&validity_period=60");
    CHECK(!api::journal::is_app_id("") && !api::journal::is_app_id("-1") &&
          !api::journal::is_app_id(std::string(21, '1')) && api::journal::is_app_id("42"));
    CHECK(c.app_id_header == "x-hanabi-app-id");
    // The dial and every HTTP call present this one string. A malformed
    // configured value becomes nothing on both, never a value on one.
    c.app_id = "1234567890123456";
    CHECK(api::journal::configured_app_id(c) == "1234567890123456");
    CHECK(api::journal::ws_chat_url(c).find(
              "&app_id=" + api::journal::configured_app_id(c) + "&") !=
          std::string::npos);
    c.app_id = "12&x=1";
    CHECK(api::journal::configured_app_id(c).empty());
    // The echoed state names the blocker the body's one sentence can't.
    const auto refusal = [](const char* state) {
        return api::journal::app_id_refusal_message(
            "app_id_not_allowed", state, "sending files");
    };
    CHECK(refusal("registered").find("saw Hanabi's registered app id") !=
          std::string::npos);
    CHECK(refusal("registered").find("allowlist entry") != std::string::npos);
    CHECK(refusal("unregistered").find("doesn't recognize") !=
          std::string::npos);
    CHECK(refusal("absent").find("No well-formed app id reached") !=
          std::string::npos);
    CHECK(api::journal::app_id_refusal_message("other", "registered",
                                                  "sending files")
              .empty());
}

static void test_the_parser_keeps_thinking_tags_in_the_stored_text() {
    std::printf("test_the_parser_keeps_thinking_tags_in_the_stored_text\n");
    const std::string reply = R"({"type":"page","frames":[
      {"seq":2,"event":{"type":"block","block":{"kind":"text","text":"<thinking></thinking>"}}},
      {"seq":3,"event":{"type":"block","block":{"kind":"text","text":"<thinking>plan</thinking>\nAnswer"}}},
      {"seq":7,"event":{"type":"block","block":{"kind":"thinking","text":"<thinking>real block</thinking>"}}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 3);
    CHECK(out[0].text == "<thinking></thinking>");
    CHECK(out[1].text == "<thinking>plan</thinking>\nAnswer");
    CHECK(hanabi::transcript_copy::body_of(out[1]) ==
          "### **Assistant**\n\n<thinking>plan</thinking>\nAnswer\n\n");
    CHECK(out[2].kind == api::EventKind::Thinking && out[2].text == "<thinking>real block</thinking>");
}

static void test_an_unknown_tag_reaches_the_row_bounded_and_clean() {
    using api::journal::kUntypedWireTag;
    using api::journal::kWireTagMaxBytes;
    using api::journal::sanitized_wire_tag;

    CHECK(sanitized_wire_tag("quota_ledger_rebalanced") ==
          "quota_ledger_rebalanced");
    CHECK(sanitized_wire_tag("a\n\tb\x01\x7f  c") == "a b c");
    CHECK(sanitized_wire_tag("  padded  ") == "padded");
    CHECK(sanitized_wire_tag("") == kUntypedWireTag);
    CHECK(sanitized_wire_tag(" \n\t\x1b") == kUntypedWireTag);

    const std::string longTag(300, 'x');
    const std::string bounded = sanitized_wire_tag(longTag);
    CHECK(bounded.size() == kWireTagMaxBytes);
    CHECK(bounded.compare(bounded.size() - 3, 3, "\xe2\x80\xa6") == 0);
    CHECK(bounded.compare(0, kWireTagMaxBytes - 3,
                          longTag.substr(0, kWireTagMaxBytes - 3)) == 0);

    const std::string straddling =
        std::string(kWireTagMaxBytes - 4, 'y') + "\xc3\xa9" + "zzzzzz";
    const std::string cut = sanitized_wire_tag(straddling);
    CHECK(cut == std::string(kWireTagMaxBytes - 4, 'y') + "\xe2\x80\xa6");

    const std::string reply =
        std::string(R"({"type":"page","frames":[
      {"seq":3,"event":{"type":"weird)") +
        "\\n\\t\\u0001tag\\u001b[31m" +
        R"(","x":1}},
      {"seq":4,"event":{"type":")" +
        std::string(200, 'q') + R"("}},
      {"seq":5,"event":{"x":1}},
      {"seq":6},
      {"seq":7,"event":{"type":"user_input","text":"still here"}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 5);
    if (out.size() != 5) return;
    CHECK(out[0].kind == api::EventKind::Unsupported);
    CHECK(out[0].subtitle == "weird tag [31m");
    CHECK(!has_control_bytes(out[0].subtitle));
    CHECK(out[1].kind == api::EventKind::Unsupported);
    CHECK(out[1].subtitle.size() == kWireTagMaxBytes);
    CHECK(out[2].kind == api::EventKind::Unsupported);
    CHECK(out[2].subtitle == kUntypedWireTag);
    CHECK(out[3].kind == api::EventKind::Unsupported);
    CHECK(out[3].subtitle == kUntypedWireTag);
    CHECK(out[4].text == "still here");
}

static void test_bad_page_input_is_empty_not_a_crash() {
    CHECK(parse_page_frames("").empty());
    CHECK(parse_page_frames("not json").empty());
    CHECK(parse_page_frames(R"({"type":"page"})").empty());
    CHECK(parse_page_frames(R"({"type":"page","frames":{}})").empty());
    // Empty text must not become an empty bubble.
    CHECK(parse_page_frames(
              R"({"type":"page","frames":[{"seq":1,"event":{"type":"user_input","text":""}}]})")
              .empty());
}


// --- streaming a live turn --------------------------------------------------

static void test_accumulated_text_becomes_an_increment() {
    // The server sends the WHOLE text at a key each time, not the new part.
    CHECK(delta_from_accumulated("", "Hel") == "Hel");
    CHECK(delta_from_accumulated("Hel", "Hello") == "lo");
    CHECK(delta_from_accumulated("Hello", "Hello") == "");
}

static void test_a_new_block_is_emitted_whole_not_diffed() {
    // A payload that does not extend what we have is a DIFFERENT block, not a
    // rewind. Emitting a suffix of unrelated text would corrupt the bubble.
    CHECK(delta_from_accumulated("Hello there", "Goodbye") == "Goodbye");
    // Shorter but not a prefix -- still a different block.
    CHECK(delta_from_accumulated("Hello", "Hi") == "Hi");
}

static void test_live_text_and_thinking_are_told_apart() {
    const std::string text =
        R"({"type":"frame","frame":"value","seq":1,
            "event":{"type":"block","block":{"kind":"text","text":"hi"}}})";
    CHECK(classify_live_frame(text).kind == LF::Kind::Text);
    CHECK(classify_live_frame(text).payload == "hi");

    const std::string think =
        R"({"type":"frame","frame":"value","seq":1,
            "event":{"type":"block","block":{"kind":"thinking","text":"hmm"}}})";
    CHECK(classify_live_frame(think).kind == LF::Kind::Thinking);
}

static void test_live_tool_call_and_finish() {
    const std::string tool =
        R"({"type":"frame","frame":"durable","seq":2,
            "event":{"type":"tool_intent","tool":"bash","input":"{}"}})";
    CHECK(classify_live_frame(tool).kind == LF::Kind::ToolCall);
    CHECK(classify_live_frame(tool).payload == "bash");

    const std::string fin =
        R"({"type":"frame","frame":"durable","seq":3,
            "event":{"type":"run_finished","outcome":{"outcome":"completed"}}})";
    CHECK(classify_live_frame(fin).kind == LF::Kind::Finished);
}

static void test_retract_and_tool_use_show_nothing() {
    // A retract says a live partial is gone -- there is nothing to render.
    const std::string retract =
        R"({"type":"frame","frame":"retract","key":{"x":1},
            "event":{"type":"block","block":{"kind":"text","text":"gone"}}})";
    CHECK(classify_live_frame(retract).kind == LF::Kind::Ignore);
    // tool_use duplicates the tool_intent that follows it.
    const std::string use =
        R"({"type":"frame","frame":"value",
            "event":{"type":"block","block":{"kind":"tool_use","tool":"bash"}}})";
    CHECK(classify_live_frame(use).kind == LF::Kind::Ignore);
}

static void test_unknown_live_frames_are_ignored_not_fatal() {
    CHECK(classify_live_frame("").kind == LF::Kind::Ignore);
    CHECK(classify_live_frame("not json").kind == LF::Kind::Ignore);
    CHECK(classify_live_frame(R"({"type":"frame"})").kind == LF::Kind::Ignore);
    CHECK(classify_live_frame(
              R"({"type":"frame","event":{"type":"invented_next_quarter"}})")
              .kind == LF::Kind::Ignore);
}


static void test_block_delta_append_is_a_true_increment() {
    // Learned from real traffic, not the docs: block_delta carries the NEW
    // text, while a settled `block` carries the whole thing. Treating an
    // append as accumulated (or the reverse) prints the reply twice.
    const std::string start =
        R"({"type":"frame","frame":"delta","seq":81,
            "event":{"type":"block_delta","index":0,
                     "delta":{"delta":"start","kind":{"kind":"text"}}}})";
    CHECK(classify_live_frame(start).kind == LF::Kind::BlockStart);

    const std::string app =
        R"({"type":"frame","frame":"delta","seq":82,
            "event":{"type":"block_delta","index":0,
                     "delta":{"delta":"append","text":"\n2\n3"}}})";
    CHECK(classify_live_frame(app).kind == LF::Kind::TextAppend);
    CHECK(classify_live_frame(app).payload == "\n2\n3");

    // An unknown delta shape must not be guessed at.
    const std::string weird =
        R"({"type":"frame","event":{"type":"block_delta",
            "delta":{"delta":"rewrite","text":"x"}}})";
    CHECK(classify_live_frame(weird).kind == LF::Kind::Ignore);
}

// The five event classes the transcript could not represent, in the shapes a
// real session emits them (captured from be9a28d7 and 144601bb, 2026-08-26).
static const char* const kEventClassPage = R"({"type":"page","frames":[
  {"seq":3,"created_at_unix_ms":1787710982169,
   "event":{"type":"node_granted","grant_id":"g-1","node_id":"laptop-1",
            "granted_by":"be9a28d7"}},
  {"seq":9,"created_at_unix_ms":1787710985000,
   "event":{"type":"node_attached","node_id":"laptop-1"}},
  {"seq":14,"created_at_unix_ms":1787710990000,
   "event":{"type":"skill_invoked","name":"meta-cli","source":"platform",
            "content":"# the CLI Quick Reference\n…"}},
  {"seq":21,"created_at_unix_ms":1787711000000,
   "event":{"type":"child_spawn_intended","child":"ff0c19ed",
            "prompt":"You are working on hanabi…"}},
  {"seq":22,"created_at_unix_ms":1787711000500,
   "event":{"type":"child_spawned","child":"ff0c19ed",
            "title":"vis: tab strip, reopened","harness":"native"}},
  {"seq":40,"created_at_unix_ms":1787711400000,
   "event":{"type":"child_spawn_settled","intent":21,
            "outcome":{"outcome":"completed"}}},
  {"seq":41,"created_at_unix_ms":1787711401000,
   "event":{"type":"subscription_delivered","subscription":3916,
            "key":{"kind":"child","child":"ff0c19ed","run_seq":80511},
            "body":"child session ff0c19ed settled: completed"}},
  {"seq":50,"created_at_unix_ms":1787711500000,
   "event":{"type":"message_enqueued","message_id":"m-1","to":"96b16ae2",
            "body":"git stash is per-REPOSITORY, not per-worktree."}},
  {"seq":51,"created_at_unix_ms":1787711500500,
   "event":{"type":"message_delivered","intent":50,
            "outcome":{"outcome":"delivered"}}},
  {"seq":60,"created_at_unix_ms":1787711600000,
   "event":{"type":"notice","kind":"refusal","message":"the model declined"}},
  {"seq":61,"created_at_unix_ms":1787711601000,
   "event":{"type":"status_reported","state":"working",
            "headline":"reading the transcript renderer"}},
  {"seq":62,"created_at_unix_ms":1787711602000,
   "event":{"type":"plan_updated","plan":{"revision":1,"steps":[
     {"id":"s1-0","text":"Read the source","status":"in_progress"}]}}},
  {"seq":63,"created_at_unix_ms":1787711603000,
   "event":{"type":"goal_updated","goal":{"objective":"ship the audit",
     "phase":"active","set_by":"user","revision":1}}},
  {"seq":70,"created_at_unix_ms":1787711700000,
   "event":{"type":"node_detached","node_id":"laptop-1"}}
]})";

static const api::Message* row_of(const std::vector<api::Message>& rows,
                                  api::EventKind kind, const std::string& label) {
    for (const auto& m : rows)
        if (m.kind == kind && m.subtitle == label) return &m;
    return nullptr;
}

static void test_every_event_class_gets_a_row() {
    // "you are missing thinking and deliveries" / "you are missing subagents"
    // / "you are missing nodes" / "you are missing skills". All one cause:
    // an event that was not one of four ROLES had nowhere to land, so the
    // fold dropped it and the reader saw a gap.
    const auto rows = parse_page_frames(kEventClassPage);

    CHECK(row_of(rows, api::EventKind::Node, "laptop-1") != nullptr);
    CHECK(row_of(rows, api::EventKind::Skill, "meta-cli") != nullptr);
    CHECK(row_of(rows, api::EventKind::Notice, "refusal") != nullptr);
    CHECK(row_of(rows, api::EventKind::Status, "working") != nullptr);
    CHECK(row_of(rows, api::EventKind::Plan, "") != nullptr);
    CHECK(row_of(rows, api::EventKind::Goal, "") != nullptr);
    CHECK(row_of(rows, api::EventKind::Delivery, "sub-agent 'vis: tab strip, reopened' finished (completed)") != nullptr);

    // A node row says WHICH node and WHAT happened to it -- three node events
    // that all read "node" would be no better than dropping two of them.
    int node_rows = 0;
    std::string verbs;
    for (const auto& m : rows)
        if (m.kind == api::EventKind::Node) { ++node_rows; verbs += m.text + " "; }
    CHECK(node_rows == 3);
    CHECK(verbs == "granted attached detached ");

    // An event row is not authored by anybody, and must never render as one.
    for (const auto& m : rows)
        if (m.kind != api::EventKind::Text && m.kind != api::EventKind::Thinking &&
            m.kind != api::EventKind::ToolCall)
            CHECK(m.role == Role::System);
}

static void test_the_new_notice_kinds_each_get_a_row() {
    // The kinds the reference added in 2026-11-16, and the reserve tool:
    // each notice keeps its wire word and its message, a reserved node is
    // a node row, and a reserve tool call is a tool row. A kind this build
    // predates folds the same way, so this also pins the tolerance.
    static const char* const kNewKindsPage = R"({"frames":[
      {"seq":80,"created_at_unix_ms":1787711800000,
       "event":{"type":"notice","kind":"conversation_lost","message":"the earlier conversation is gone"}},
      {"seq":81,"created_at_unix_ms":1787711801000,
       "event":{"type":"notice","kind":"ancestor_halted","message":"queued behind a halt"}},
      {"seq":82,"created_at_unix_ms":1787711802000,
       "event":{"type":"notice","kind":"mcp_roster_updated","message":"the tool roster changed"}},
      {"seq":83,"created_at_unix_ms":1787711803000,
       "event":{"type":"notice","kind":"memory_not_loaded","message":"memory was not loaded"}},
      {"seq":84,"created_at_unix_ms":1787711804000,
       "event":{"type":"notice","kind":"settings_switch","message":"skills come from settings"}},
      {"seq":85,"created_at_unix_ms":1787711805000,
       "event":{"type":"notice","kind":"plugin_hook","message":"check the path"}},
      {"seq":86,"created_at_unix_ms":1787711806000,
       "event":{"type":"notice","kind":"delivery_failures_parked","message":"deliveries are parked"}},
      {"seq":87,"created_at_unix_ms":1787711807000,
       "event":{"type":"notice","kind":"directory_context_unavailable","message":"no directory context"}},
      {"seq":88,"created_at_unix_ms":1787711808000,
       "event":{"type":"notice","kind":"kind_from_next_quarter","message":"something new happened"}},
      {"seq":89,"created_at_unix_ms":1787711809000,
       "event":{"type":"node_reserved","node_id":"mac-RES1"}},
      {"seq":90,"created_at_unix_ms":1787711810000,
       "event":{"type":"tool_intent","tool":"node__reserve","input":"{}","call_id":"c-reserve"}}
    ]})";
    const auto rows = parse_page_frames(kNewKindsPage);
    const char* const kinds[] = {
        "conversation_lost", "ancestor_halted", "mcp_roster_updated",
        "memory_not_loaded", "settings_switch", "plugin_hook",
        "delivery_failures_parked", "directory_context_unavailable",
        "kind_from_next_quarter",
    };
    for (const char* k : kinds) {
        const api::Message* m = row_of(rows, api::EventKind::Notice, k);
        CHECK(m != nullptr);
        if (m != nullptr) CHECK(!m->text.empty());
    }
    CHECK(row_of(rows, api::EventKind::Node, "mac-RES1") != nullptr);
    bool reserve_tool = false;
    for (const auto& m : rows)
        if (m.kind == api::EventKind::ToolCall && m.subtitle == "node__reserve")
            reserve_tool = true;
    CHECK(reserve_tool);
}

static void test_a_spawn_row_learns_its_title_and_its_outcome() {
    // Three events, one row: the intent carries the prompt, `child_spawned`
    // the title (the only human-readable name a spawn gets), and the
    // settlement the outcome -- each arriving later than the last.
    const auto rows = parse_page_frames(kEventClassPage);
    const api::Message* spawn =
        row_of(rows, api::EventKind::SubAgent, "vis: tab strip, reopened");
    CHECK(spawn != nullptr);
    if (spawn == nullptr) return;
    CHECK(spawn->tool_status == "completed");
    CHECK(spawn->text == "You are working on hanabi…");
    // One row, not three.
    int spawn_rows = 0;
    for (const auto& m : rows)
        if (m.kind == api::EventKind::SubAgent) ++spawn_rows;
    CHECK(spawn_rows == 1);
}

static void test_an_outbound_message_carries_its_receipt() {
    // message_enqueued is this session speaking to another; the delivery
    // receipt lands later and names the enqueue's seq, exactly as a tool
    // result names its intent.
    const auto rows = parse_page_frames(kEventClassPage);
    const api::Message* sent =
        row_of(rows, api::EventKind::Delivery, "to 96b16ae2");
    CHECK(sent != nullptr);
    if (sent != nullptr) CHECK(sent->tool_status == "delivered");
}

// Every frame below is the shape a real turn puts on the wire, taken from a
// capture of one (session 69167c25, 2026-08-26): a thinking block and a
// tool_use block stream through the SAME `block_delta{append}` frames the
// reply does, and only the `start` says which is which.
static const char* const kRealTurnFrames[] = {
    R"({"type":"frame","frame":"delta","seq":135,"event":{"type":"model_call_started","call":128}})",
    R"({"type":"frame","frame":"delta","seq":136,"event":{"type":"block_delta","run":7,"call":128,"index":0,
        "delta":{"delta":"start","kind":{"kind":"thinking"}}}})",
    R"({"type":"frame","frame":"delta","seq":137,"event":{"type":"block_delta","run":7,"call":128,"index":0,
        "delta":{"delta":"append","text":"I shouldn't reuse any existing nodes"}}})",
    R"({"type":"frame","frame":"durable","seq":152,"event":{"type":"block","run":7,"call":128,"index":0,
        "block":{"kind":"thinking","text":"I shouldn't reuse any existing nodes"}}})",
    R"({"type":"frame","frame":"delta","seq":154,"event":{"type":"block_delta","run":7,"call":128,"index":1,
        "delta":{"delta":"start","kind":{"kind":"tool_use","call_id":"toolu_1","tool":"step"}}}})",
    R"({"type":"frame","frame":"delta","seq":156,"event":{"type":"block_delta","run":7,"call":128,"index":1,
        "delta":{"delta":"append","text":"{\"text\": \"Probing\"}"}}})",
    R"({"type":"frame","frame":"durable","seq":164,"event":{"type":"block","run":7,"call":128,"index":1,
        "block":{"kind":"tool_use","call_id":"toolu_1","tool":"step","input":"{\"text\": \"Probing\"}"}}})",
    R"({"type":"frame","frame":"durable","seq":180,"event":{"type":"tool_intent","call_id":"toolu_1","tool":"step"}})",
    R"({"type":"frame","frame":"delta","seq":190,"event":{"type":"block_delta","run":7,"call":128,"index":2,
        "delta":{"delta":"start","kind":{"kind":"text"}}}})",
    R"({"type":"frame","frame":"delta","seq":191,"event":{"type":"block_delta","run":7,"call":128,"index":2,
        "delta":{"delta":"append","text":"PONG-A1"}}})",
    R"({"type":"frame","frame":"durable","seq":192,"event":{"type":"block","run":7,"call":128,"index":2,
        "block":{"kind":"text","text":"PONG-A1"}}})",
    R"({"type":"frame","frame":"durable","seq":200,"event":{"type":"run_finished","run":7,
        "outcome":{"outcome":"completed"}}})",
};

static void test_a_live_turn_is_only_what_the_agent_said() {
    // A1. Reply text, reasoning and the JSON argument object of a tool call
    // all arrive as block_delta appends carrying nothing but `index` and
    // `text`. Streaming every append as reply text concatenated all three
    // into one bubble: against the real session above, the reply came back
    //     {"text": "Probing"}PONG-A1
    // and in a turn with real reasoning and a dozen tool rounds the answer is
    // a fragment buried in a wall of JSON -- "i cant see your messages to me".
    api::StreamSink sink;
    std::string streamed;
    int thinking_events = 0, tool_events = 0;
    sink.on_delta = [&](const std::string& d) { streamed += d; };
    sink.on_event = [&](const api::StreamEvent& e) {
        if (e.kind == api::StreamEventKind::Thinking) ++thinking_events;
        if (e.kind == api::StreamEventKind::ToolCall) ++tool_events;
    };

    api::journal::LiveTurn turn;
    bool finished = false;
    for (const char* f : kRealTurnFrames) {
        if (!turn.feed(nlohmann::json::parse(f, nullptr, false), sink)) {
            finished = true;
            break;
        }
    }
    CHECK(finished);
    CHECK(turn.assembled().text == "PONG-A1");
    CHECK(streamed == "PONG-A1");
    // Reasoning and the call are still REPORTED -- they are just not the reply.
    CHECK(thinking_events >= 1);
    CHECK(tool_events == 1);
}

static void test_a_compaction_marker_is_a_divider_not_a_message() {
    // The durable `compacted` used to be silenced, so a compacted thread read
    // exactly like one that had not been. Now it is its own row kind: the
    // summary is the text, and nothing about it says anyone spoke.
    const std::string reply = R"({"type":"page","frames":[
      {"seq":1,"created_at_unix_ms":1700000000000,
       "event":{"type":"user_input","text":"hello"}},
      {"seq":7,"created_at_unix_ms":1700000900000,
       "event":{"type":"compacted","summarized_up_to":6,
                "summary":"The thread so far, in one paragraph.",
                "metrics":{}}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 2);
    CHECK(out[1].kind == api::EventKind::Compaction);
    CHECK(out[1].role == Role::System);
    CHECK(out[1].text == "The thread so far, in one paragraph.");
    CHECK(out[1].created_at == 1700000900);
    // A pre-spec marker with no summary still draws the divider.
    const std::string bare = R"({"type":"page","frames":[
      {"seq":7,"event":{"type":"compacted","summarized_up_to":6,"summary":""}}
    ]})";
    const auto out2 = parse_page_frames(bare);
    CHECK(out2.size() == 1);
    CHECK(out2[0].kind == api::EventKind::Compaction);
    CHECK(out2[0].text.empty());
}

static void test_a_fork_boundary_keeps_only_the_tag_this_repo_can_prove() {
    std::printf("test_a_fork_boundary_keeps_only_the_tag_this_repo_can_prove\n");
    // The vocabulary names the tag and the compaction contract places it at
    // a forked journal's genesis; nothing here documents a payload field.
    // The invented extra key is the point: whatever a server sends beside
    // the type, none of it becomes row text or clipboard text.
    const std::string reply = R"({"type":"page","frames":[
      {"seq":1,"created_at_unix_ms":1700000000000,
       "event":{"type":"fork_boundary","unread_field":"sentinel-9f3"}},
      {"seq":2,"created_at_unix_ms":1700000060000,
       "event":{"type":"user_input","text":"where did we leave it?"}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 2);
    if (out.size() != 2) return;
    CHECK(out[0].kind == api::EventKind::ForkBoundary);
    CHECK(out[0].role == Role::System);
    CHECK(out[0].id == "1");
    CHECK(out[0].created_at == 1700000000);
    CHECK(out[0].text.empty() && out[0].subtitle.empty());
    CHECK(!api::carries_run_terminal(out[0]));
    const std::string exported =
        hanabi::transcript_copy::render_transcript(out, "the fork");
    CHECK(exported ==
          "# the fork\n\n---\n\n*(forked from another conversation)*\n\n"
          "### **You**\n\nwhere did we leave it?\n\n");
    CHECK(exported.find("sentinel") == std::string::npos);
}

static void test_a_shown_artifact_is_a_row_with_its_file_and_size() {
    const std::string reply = R"({"type":"page","frames":[
      {"seq":1,"created_at_unix_ms":1700000000000,
       "event":{"type":"user_input","text":"chart it"}},
      {"seq":4,"created_at_unix_ms":1700000100000,
       "event":{"type":"artifact_created",
                "lineage":{"artifact_id":"art-1","owner":{"kind":"user","person_id":1},"origin_session_id":"s1"},
                "version":{"version_id":"v1","created_by":{"kind":"user","person_id":1},
                           "actor":{"kind":"agent","run":3},
                           "source":{"source_type":"stored_file",
                                     "payload":{"files":[{"path":"price-rows.png","mime":"image/png",
                                                          "bytes_len":4901,"storage_ref":"manifold://x"}]}}},
                "title":"Price tiers"}},
      {"seq":5,"created_at_unix_ms":1700000100000,
       "event":{"type":"artifact_shown","artifact_id":"art-1","version_id":"v1",
                "audience":"to_model","selection":"latest"}},
      {"seq":6,"created_at_unix_ms":1700000100000,
       "event":{"type":"artifact_shown","artifact_id":"art-1","version_id":"v1",
                "audience":"to_client","selection":"latest"}},
      {"seq":9,"created_at_unix_ms":1700000200000,
       "event":{"type":"artifact_version_added",
                "lineage":{"artifact_id":"art-1","owner":{"kind":"user","person_id":1},"origin_session_id":"s1"},
                "version":{"version_id":"v2","created_by":{"kind":"user","person_id":1},
                           "actor":{"kind":"agent","run":4},
                           "source":{"source_type":"stored_file",
                                     "payload":{"files":[{"path":"note.wav","mime":"audio/wav",
                                                          "bytes_len":2097152,"storage_ref":"manifold://y"}]}}}}},
      {"seq":10,"created_at_unix_ms":1700000200000,
       "event":{"type":"artifact_shown","artifact_id":"art-1","version_id":"v2",
                "audience":"to_client","selection":"pinned"}},
      {"seq":11,"created_at_unix_ms":1700000300000,
       "event":{"type":"artifact_shown","artifact_id":"art-unknown","version_id":"v9",
                "audience":"to_client","selection":"latest"}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 4);
    CHECK(out[1].kind == api::EventKind::Artifact);
    CHECK(out[1].role == Role::System);
    CHECK(out[1].subtitle == "Price tiers");
    CHECK(out[1].artifact().id == "art-1");
    CHECK(out[1].artifact().version == "v1");
    CHECK(out[1].artifact().file == "price-rows.png");
    CHECK(out[1].artifact().media_type == "image/png");
    CHECK(out[1].artifact().size_bytes == 4901);
    CHECK(out[1].artifact().is_image());
    CHECK(out[1].artifact().local_path.empty());
    CHECK(out[1].text == "image/png  \xc2\xb7  4 KB");
    CHECK(out[1].created_at == 1700000100);
    CHECK(out[2].artifact().version == "v2");
    CHECK(out[2].artifact().file == "note.wav");
    CHECK(out[2].artifact().is_audio());
    CHECK(out[2].text == "audio/wav  \xc2\xb7  2.0 MB");
    CHECK(out[3].kind == api::EventKind::Artifact);
    CHECK(out[3].subtitle == "art-unknown");
    CHECK(out[3].artifact().media_type.empty());
    CHECK(out[3].text.empty());
    CHECK(api::journal::artifact_size_label(512) == "512 B");
    CHECK(api::journal::artifact_size_label(20u * 1024u * 1024u) == "20 MB");
    CHECK(out[1].artifact().shown_seq == 6);
    CHECK(out[1].artifact().file_count == 1);
    CHECK(!out[1].artifact().hidden && !out[2].artifact().hidden && !out[3].artifact().hidden);
}

static void test_the_artifact_fetch_keeps_a_capped_prefix_and_stops() {
    std::printf("test_the_artifact_fetch_keeps_a_capped_prefix_and_stops\n");
    httplib::Server svr;
    const std::uint64_t cap = api::disk_cache::kArtifactMaxBytes;
    svr.Get("/artifacts/big-declared/content", [&](const httplib::Request&, httplib::Response& res) {
        res.set_content_provider(
            cap + 1024, "image/png",
            [&](std::size_t offset, std::size_t length, httplib::DataSink& sink) {
                (void)offset;
                const std::string chunk(length, 'x');
                return sink.write(chunk.data(), chunk.size());
            });
    });
    std::atomic<std::uint64_t> chunked_offered{0};
    svr.Get("/artifacts/big-chunked/content", [&](const httplib::Request&, httplib::Response& res) {
        res.set_chunked_content_provider("application/octet-stream",
                                         [&](std::size_t, httplib::DataSink& sink) {
                                             if (chunked_offered >= cap + (64u << 20)) return false;
                                             const std::string chunk(1 << 20, 'y');
                                             if (!sink.is_writable()) return false;
                                             if (!sink.write(chunk.data(), chunk.size())) return false;
                                             chunked_offered += chunk.size();
                                             return true;
                                         });
    });
    svr.Get("/artifacts/small/content", [&](const httplib::Request& req, httplib::Response& res) {
        CHECK(req.has_header("x-hanabi-credential"));
        CHECK(req.get_param_value("session") == "s1");
        res.set_header("Content-Disposition", "attachment; filename=\"chart.png\"");
        res.set_content(std::string("\x89PNG\r\n\x1a\n", 8) + "rest", "image/png; charset=binary");
    });
    const int port = svr.bind_to_any_port("127.0.0.1");
    CHECK(port > 0);
    std::thread th([&] { svr.listen_after_bind(); });
    svr.wait_until_ready();

    api::journal::AuthConfig cfg;
    cfg.proxy_host.clear();
    cfg.proxy_port = 0;
    cfg.host = "127.0.0.1:" + std::to_string(port);
    api::journal::Token tok;
    tok.value = "t";
    tok.expires_at = static_cast<int64_t>(std::time(nullptr)) + 3600;
    api::JournalClient client(cfg, tok);

    {
        api::ArtifactRef ref;
        ref.id = "big-declared";
        auto fut = std::async(std::launch::async, [&] { return client.fetch_artifact("s1", ref); });
        const bool ready = fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        CHECK(ready);
        if (ready) {
            auto r = fut.get();
            CHECK(r.ok && r.value.truncated);
            CHECK(r.value.bytes.size() == cap);
            CHECK(r.value.total_bytes == cap + 1024);
        }
        if (!ready) fut.wait_for(std::chrono::seconds(15));
    }

    {
        api::ArtifactRef ref;
        ref.id = "big-chunked";
        auto fut = std::async(std::launch::async, [&] { return client.fetch_artifact("s1", ref); });
        const bool ready = fut.wait_for(std::chrono::seconds(30)) == std::future_status::ready;
        CHECK(ready);
        if (ready) {
            auto r = fut.get();
            CHECK(r.ok && r.value.truncated);
            CHECK(r.value.bytes.size() == cap);
            // It stopped reading rather than draining the rest.
            CHECK(chunked_offered < cap + (32u << 20));
        } else {
            fut.wait_for(std::chrono::seconds(30));
        }
    }

    api::ArtifactRef ref;
    ref.id = "small";
    auto r = client.fetch_artifact("s1", ref);
    CHECK(r.ok);
    CHECK(r.value.media_type == "image/png");
    CHECK(r.value.file_name == "chart.png");
    CHECK(r.value.bytes.size() == 12);

    svr.stop();
    th.join();
}

static void test_a_refused_artifact_credential_is_dropped_and_retried_once() {
    std::printf("test_a_refused_artifact_credential_is_dropped_and_retried_once\n");
    httplib::Server svr;
    std::atomic<int> mints{0};
    std::atomic<int> reads{0};
    std::string mintValue = "fresh";
    svr.Get("/create", [&](const httplib::Request&, httplib::Response& res) {
        ++mints;
        res.set_content(mintValue, "text/plain");
    });
    svr.Get(R"(/artifacts/(\w+)/content)", [&](const httplib::Request& req, httplib::Response& res) {
        ++reads;
        const std::string tok = req.get_header_value("x-hanabi-credential");
        const std::string id = req.matches[1];
        if (id == "forbidden") {
            res.status = 403;
            return;
        }
        if (tok != "fresh") {
            res.status = 401;
            return;
        }
        res.set_content(std::string("\x89PNG\r\n\x1a\n", 8) + "ok", "image/png");
    });
    const int port = svr.bind_to_any_port("127.0.0.1");
    CHECK(port > 0);
    std::thread th([&] { svr.listen_after_bind(); });
    svr.wait_until_ready();

    api::journal::AuthConfig cfg;
    cfg.proxy_host.clear();
    cfg.proxy_port = 0;
    cfg.host = "127.0.0.1:" + std::to_string(port);
    cfg.mint_host = cfg.host;
    cfg.verifier = "v";
    api::journal::Token stale;
    stale.value = "stale";
    stale.expires_at = static_cast<int64_t>(std::time(nullptr)) + 3600;

    // The cached token is refused: dropped, re-minted, read again -- once.
    {
        api::JournalClient client(cfg, stale);
        api::ArtifactRef ref;
        ref.id = "img";
        auto r = client.fetch_artifact("s1", ref);
        CHECK(r.ok);
        CHECK(reads == 2 && mints == 1);
    }
    // A second refusal is final: no third read.
    {
        reads = 0;
        mints = 0;
        mintValue = "also-refused";
        api::JournalClient client(cfg, stale);
        api::ArtifactRef ref;
        ref.id = "img";
        auto r = client.fetch_artifact("s1", ref);
        CHECK(!r.ok && r.value.http_status == 401);
        CHECK(reads == 2 && mints == 1);
    }
    // A 403 is about the artifact, not the credential: one read, no mint.
    {
        reads = 0;
        mints = 0;
        api::JournalClient client(cfg, stale);
        api::ArtifactRef ref;
        ref.id = "forbidden";
        auto r = client.fetch_artifact("s1", ref);
        CHECK(!r.ok && r.value.http_status == 403);
        CHECK(reads == 1 && mints == 0);
    }
    // A mint that hands back the same token does not loop.
    {
        reads = 0;
        mints = 0;
        mintValue = "stale";
        api::JournalClient client(cfg, stale);
        api::ArtifactRef ref;
        ref.id = "img";
        auto r = client.fetch_artifact("s1", ref);
        CHECK(!r.ok && r.value.http_status == 401);
        CHECK(reads == 1 && mints == 1);
    }
    svr.stop();
    th.join();
}

static void test_a_hidden_artifact_keeps_its_row_marked_and_a_stale_hide_is_ignored() {
    std::printf("test_a_hidden_artifact_keeps_its_row_marked_and_a_stale_hide_is_ignored\n");
    const std::string reply = R"({"type":"page","frames":[
      {"seq":2,"created_at_unix_ms":1700000000000,
       "event":{"type":"artifact_created",
                "lineage":{"artifact_id":"art-1","owner":{"kind":"user","person_id":1},"origin_session_id":"s1"},
                "version":{"version_id":"v1","created_by":{"kind":"user","person_id":1},
                           "source":{"source_type":"stored_file",
                                     "payload":{"files":[{"path":"a.png","mime":"image/png","bytes_len":10},
                                                         {"path":"b.png","mime":"image/png","bytes_len":11}]}}},
                "title":"Two files"}},
      {"seq":3,"created_at_unix_ms":1700000000000,
       "event":{"type":"artifact_shown","artifact_id":"art-1","version_id":"v1","audience":"to_client"}},
      {"seq":4,"created_at_unix_ms":1700000000000,
       "event":{"type":"artifact_shown","artifact_id":"art-1","version_id":"v1","audience":"to_client"}},
      {"seq":1,"created_at_unix_ms":1700000000000,
       "event":{"type":"artifact_hidden","artifact_id":"art-1","audience":"to_client"}},
      {"seq":5,"created_at_unix_ms":1700000000000,
       "event":{"type":"artifact_hidden","artifact_id":"art-1","audience":"to_model"}},
      {"seq":6,"created_at_unix_ms":1700000000000,
       "event":{"type":"artifact_hidden","artifact_id":"art-1","audience":"to_client"}},
      {"seq":7,"created_at_unix_ms":1700000000000,
       "event":{"type":"artifact_version_added",
                "lineage":{"artifact_id":"art-1","owner":{"kind":"user","person_id":1},"origin_session_id":"s1"},
                "version":{"version_id":"v2","created_by":{"kind":"user","person_id":1},
                           "source":{"source_type":"stored_file",
                                     "payload":{"files":[{"path":"c.png","mime":"image/png","bytes_len":12}]}}}}},
      {"seq":8,"created_at_unix_ms":1700000000000,
       "event":{"type":"artifact_shown","artifact_id":"art-1","version_id":"v2","audience":"to_client"}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 3);
    for (const auto& m : out) CHECK(m.kind == api::EventKind::Artifact);
    CHECK(out[0].artifact().shown_seq == 3 && out[0].artifact().hidden);
    CHECK(out[1].artifact().shown_seq == 4 && out[1].artifact().hidden);
    CHECK(out[2].artifact().shown_seq == 8 && !out[2].artifact().hidden);
    CHECK(out[2].artifact().version == "v2" && out[2].artifact().file == "c.png");
    CHECK(out[0].artifact().file == "a.png" && out[0].artifact().file_count == 2);
    CHECK(out[2].artifact().file_count == 1);
}

static void test_an_artifact_registration_is_bookkeeping_not_a_row() {
    std::printf("test_an_artifact_registration_is_bookkeeping_not_a_row\n");
    // Registration carries no audience, so it cannot say this reader was
    // shown anything. It used to draw its own wire name as a muted row
    // beside every artifact, with a drift line to match.
    const std::string reply = R"({"type":"page","frames":[
      {"seq":1,"event":{"type":"artifacts.artifact_registered","artifact_id":"art-9"}},
      {"seq":2,"event":{"type":"artifact_created","title":"Chart",
                "lineage":{"artifact_id":"art-9"},
                "version":{"version_id":"v1","source":{"payload":{"files":[
                    {"path":"c.png","mime":"image/png","bytes_len":10}]}}}}},
      {"seq":3,"event":{"type":"artifacts.artifact_registered","artifact_id":"art-never-shown"}},
      {"seq":4,"event":{"type":"artifact_shown","artifact_id":"art-9","version_id":"v1","audience":"to_client"}}
    ]})";
    const auto out = parse_page_frames(reply);
    CHECK(out.size() == 1);
    CHECK(out[0].kind == api::EventKind::Artifact);
    CHECK(out[0].artifact().id == "art-9");
}

static void test_a_compaction_round_is_reported_while_it_runs() {
    // The ephemeral carries the anchor on every re-stage and the reading only
    // once the summarizer has one; a field the wire left out stays out of the
    // payload, so "no reading yet" and "0 tokens" stay different facts.
    api::journal::LiveBlocks blocks;
    const std::string first =
        R"({"type":"frame","frame":"value","seq":9,"key":{"Compaction":{"run":3}},
            "event":{"type":"compaction_started","run":3,
                     "started_at_unix_ms":1700000000000}})";
    LF lf = classify_live_frame_parsed(
        nlohmann::json::parse(first, nullptr, false), blocks);
    CHECK(lf.kind == LF::Kind::Compacting);
    auto p = nlohmann::json::parse(lf.payload, nullptr, false);
    CHECK(p.is_object());
    CHECK(p.value("started_at_unix_ms", 0LL) == 1700000000000LL);
    CHECK(!p.contains("output_tokens"));

    const std::string restaged =
        R"({"type":"frame","frame":"value","seq":9,"key":{"Compaction":{"run":3}},
            "event":{"type":"compaction_started","run":3,
                     "started_at_unix_ms":1700000000000,
                     "usage":{"input":120,"output":9900}}})";
    lf = classify_live_frame_parsed(
        nlohmann::json::parse(restaged, nullptr, false), blocks);
    CHECK(lf.kind == LF::Kind::Compacting);
    p = nlohmann::json::parse(lf.payload, nullptr, false);
    CHECK(p.value("output_tokens", -1LL) == 9900LL);

    // The marker ends it, with the summary; a retract of the lane ends it
    // with nothing (a cancelled or failed round).
    const std::string marker =
        R"({"type":"frame","frame":"durable","seq":12,
            "event":{"type":"compacted","summarized_up_to":8,"summary":"S"}})";
    lf = classify_live_frame_parsed(
        nlohmann::json::parse(marker, nullptr, false), blocks);
    CHECK(lf.kind == LF::Kind::Compacted);
    // The marker carries its identity: the frame's seq, as the page parser
    // would id the same row, so a refetch finds the landed row instead of
    // appending the server's copy.
    p = nlohmann::json::parse(lf.payload, nullptr, false);
    CHECK(p.is_object());
    CHECK(p.value("id", std::string()) == "12");
    CHECK(p.value("summary", std::string()) == "S");
    const std::string retract =
        R"({"type":"frame","frame":"retract","key":{"Compaction":{"run":3}}})";
    lf = classify_live_frame_parsed(
        nlohmann::json::parse(retract, nullptr, false), blocks);
    CHECK(lf.kind == LF::Kind::CompactionRetracted);
    // A retract of any OTHER lane is still nothing to show.
    const std::string other =
        R"({"type":"frame","frame":"retract","key":{"Block":{"run":3,"index":0}}})";
    lf = classify_live_frame_parsed(
        nlohmann::json::parse(other, nullptr, false), blocks);
    CHECK(lf.kind == LF::Kind::Ignore);

    // And the turn hands all three to the sink as stream events, in order.
    api::StreamSink sink;
    std::vector<std::string> seen;
    sink.on_event = [&](const api::StreamEvent& e) {
        if (e.kind == api::StreamEventKind::Compacting) seen.push_back("run");
        if (e.kind == api::StreamEventKind::Compacted)
            seen.push_back("done:" + nlohmann::json::parse(e.payload, nullptr, false)
                                          .value("summary", std::string()));
        if (e.kind == api::StreamEventKind::CompactionRetracted)
            seen.push_back("gone");
    };
    api::journal::LiveTurn turn;
    turn.feed(nlohmann::json::parse(first, nullptr, false), sink);
    turn.feed(nlohmann::json::parse(marker, nullptr, false), sink);
    turn.feed(nlohmann::json::parse(retract, nullptr, false), sink);
    CHECK(seen.size() == 3);
    CHECK(seen.size() == 3 && seen[0] == "run" && seen[1] == "done:S" &&
          seen[2] == "gone");
}

static void test_an_unattributed_increment_is_still_shown() {
    // Attaching mid-block means the `start` that named the kind is already
    // past. Dropping the append would lose real reply text, so an increment
    // this build cannot attribute is text -- the same reading the stateless
    // classifier has always taken.
    api::journal::LiveBlocks blocks;
    const std::string app =
        R"({"type":"frame","frame":"delta","event":{"type":"block_delta","index":4,
            "delta":{"delta":"append","text":"orphan"}}})";
    const LF lf = classify_live_frame_parsed(
        nlohmann::json::parse(app, nullptr, false), blocks);
    CHECK(lf.kind == LF::Kind::TextAppend);
    CHECK(lf.payload == "orphan");
}

static void test_block_indices_restart_with_each_model_call() {
    // Indices are per model call. Without the reset, call N+1's index 0 --
    // its reply -- inherits call N's index 0, which is usually reasoning.
    api::journal::LiveBlocks blocks;
    const auto feed = [&](const std::string& s) {
        return classify_live_frame_parsed(nlohmann::json::parse(s, nullptr, false),
                                          blocks);
    };
    feed(R"({"type":"frame","event":{"type":"block_delta","index":0,
             "delta":{"delta":"start","kind":{"kind":"thinking"}}}})");
    CHECK(feed(R"({"type":"frame","event":{"type":"block_delta","index":0,
                  "delta":{"delta":"append","text":"x"}}})")
              .kind == LF::Kind::ThinkingAppend);
    feed(R"({"type":"frame","event":{"type":"model_call_started","call":2}})");
    CHECK(feed(R"({"type":"frame","event":{"type":"block_delta","index":0,
                  "delta":{"delta":"append","text":"x"}}})")
              .kind == LF::Kind::TextAppend);
}

static void test_the_parsed_frame_overload_is_what_the_socket_uses() {
    // The websocket receive loop parses each frame to read its "type", then
    // classifies it. It used to hand the CLASSIFIER a msg.dump() of the object
    // it was already holding, so every frame was parse -> dump -> parse (2.3 us
    // a frame, at token rate). It now passes the object.
    //
    // This test exists because that made the production path a DIFFERENT
    // overload from the one every other test in this file drives. Both must
    // agree on every frame shape, including the malformed ones -- a json
    // overload that quietly disagreed about, say, retract would corrupt live
    // bubbles while the whole string-driven suite above stayed green.
    const std::string frames[] = {
        R"({"type":"frame","frame":"value","seq":1,
            "event":{"type":"block","block":{"kind":"text","text":"hi"}}})",
        R"({"type":"frame","frame":"value","seq":1,
            "event":{"type":"block","block":{"kind":"thinking","text":"hmm"}}})",
        R"({"type":"frame","frame":"durable","seq":2,
            "event":{"type":"tool_intent","tool":"bash","input":"{}"}})",
        R"({"type":"frame","frame":"durable","seq":3,
            "event":{"type":"run_finished","outcome":{"outcome":"completed"}}})",
        R"({"type":"frame","frame":"retract","key":{"x":1},
            "event":{"type":"block","block":{"kind":"text","text":"gone"}}})",
        R"({"type":"frame","frame":"value",
            "event":{"type":"block","block":{"kind":"tool_use","tool":"bash"}}})",
        R"({"type":"frame","frame":"delta","seq":81,
            "event":{"type":"block_delta","index":0,
                     "delta":{"delta":"start","kind":{"kind":"text"}}}})",
        R"({"type":"frame","frame":"delta","seq":82,
            "event":{"type":"block_delta","index":0,
                     "delta":{"delta":"append","text":"\n2\n3"}}})",
        R"({"type":"frame","event":{"type":"block_delta",
            "delta":{"delta":"rewrite","text":"x"}}})",
        R"({"type":"frame","event":{"type":"session_renamed","title":"new"}})",
        R"({"type":"frame"})",
        R"({"type":"frame","event":{"type":"invented_next_quarter"}})",
    };
    for (const std::string& f : frames) {
        const auto viaString = classify_live_frame(f);
        const auto viaObject =
            classify_live_frame_parsed(nlohmann::json::parse(f, nullptr, false));
        CHECK(viaString.kind == viaObject.kind);
        CHECK(viaString.payload == viaObject.payload);
    }

    // The json overload must survive the shapes the string one turns into a
    // discarded parse, because a socket can hand it anything.
    CHECK(classify_live_frame_parsed(nlohmann::json::parse("not json", nullptr, false))
              .kind == LF::Kind::Ignore);
    CHECK(classify_live_frame_parsed(nlohmann::json(nlohmann::json::value_t::null))
              .kind == LF::Kind::Ignore);
    CHECK(classify_live_frame_parsed(nlohmann::json::array()).kind == LF::Kind::Ignore);
}

static void test_rename_echo_folds_into_the_title() {
    // The durable echo is the ONLY thing that renames a session: the modal
    // sends a title, and what the sidebar row and the tab then read is
    // whatever comes back on this frame -- including a title the server
    // normalised into something other than what was asked for.
    SessionSummary s;
    s.id = "abc";
    s.title = "old title";
    const std::string echo =
        R"({"type":"frame","frame":"durable","seq":7,
            "event":{"type":"session_renamed","title":"quarterly numbers"}})";
    CHECK(fold_session_renamed(echo, s));
    CHECK(s.title == "quarterly numbers");
}

static void test_only_a_rename_frame_touches_the_title() {
    SessionSummary s;
    s.title = "untouched";
    const std::string other =
        R"({"type":"frame","frame":"durable","seq":8,
            "event":{"type":"block","block":{"kind":"text","text":"hi"}}})";
    CHECK(!fold_session_renamed(other, s));
    // A rename with no title is not an instruction to blank the row.
    const std::string titleless =
        R"({"type":"frame","event":{"type":"session_renamed"}})";
    CHECK(!fold_session_renamed(titleless, s));
    CHECK(!fold_session_renamed("not json", s));
    CHECK(!fold_session_renamed("", s));
    CHECK(s.title == "untouched");
}

static void test_settled_block_does_not_reprint_streamed_text() {
    // The end of a turn: appends streamed "1\n2\n3", then the durable block
    // arrives carrying the same text whole. The diff must be empty, or the
    // bubble shows the reply twice.
    const std::string streamed = "1\n2\n3";
    CHECK(delta_from_accumulated(streamed, "1\n2\n3") == "");
    // ...but a tail the appends missed still gets through.
    CHECK(delta_from_accumulated(streamed, "1\n2\n3\n4") == "\n4");
}

// --- the context meter's numbers --------------------------------------------
// Shape copied from a live attach greeting. The denominator decision lives
// here: budget, never window.

static void test_attach_greeting_carries_budget_and_occupancy() {
    const std::string hello = R"({"type":"hello","state":{"title":"t",
      "tokens":{"context":{"budget":800000,"window":1000000},
                "occupancy":{"tokens":258937,"basis":"settled","stale":0,
                             "anchor_seq":1329894}}}})";
    const auto u = api::journal::parse_context_usage(hello);
    CHECK(u.used_tokens == 258937);
    // 800k, not the 1M window: the budget is what triggers compaction.
    CHECK(u.budget_tokens == 800000);
    CHECK(!u.stale);
    CHECK(u.counted());
    CHECK(u.has_denominator());
}

static void test_stale_occupancy_is_reported_not_swallowed() {
    const std::string as_int = R"({"state":{"tokens":{
      "context":{"budget":100},"occupancy":{"tokens":5,"stale":1}}}})";
    CHECK(api::journal::parse_context_usage(as_int).stale);
    // The wire says 0/1 today; a server that switches to a real boolean must
    // not silently start reading as fresh.
    const std::string as_bool = R"({"state":{"tokens":{
      "context":{"budget":100},"occupancy":{"tokens":5,"stale":true}}}})";
    CHECK(api::journal::parse_context_usage(as_bool).stale);
}

static void test_no_tokens_bag_means_no_meter() {
    const std::string hello = R"({"type":"hello","state":{"title":"t"}})";
    const auto u = api::journal::parse_context_usage(hello);
    CHECK(!u.counted());
    CHECK(!u.has_denominator());
    CHECK(!u.stale);
}

static void test_occupancy_without_a_budget_still_counts() {
    // A count with no budget is a real figure and must survive; it just draws
    // no bar.
    const std::string hello =
        R"({"state":{"tokens":{"occupancy":{"tokens":4200}}}})";
    const auto u = api::journal::parse_context_usage(hello);
    CHECK(u.counted());
    CHECK(u.used_tokens == 4200);
    CHECK(!u.has_denominator());
}

static void test_unreadable_greeting_is_empty_not_a_crash() {
    CHECK(!api::journal::parse_context_usage("{not json").counted());
    CHECK(!api::journal::parse_context_usage("").has_denominator());
    const std::string nulls =
        R"({"state":{"tokens":{"context":{"budget":null},
                               "occupancy":{"tokens":null,"stale":null}}}})";
    const auto u = api::journal::parse_context_usage(nulls);
    CHECK(!u.counted());
    CHECK(!u.has_denominator());
    CHECK(!u.stale);
}

static void test_fork_wire_contract_and_child_catalog() {
    const auto fork =
        nlohmann::json::parse(api::journal::fork_command_json("source-1"));
    CHECK(fork["cmd"] == "fork");
    CHECK(fork["source_session_id"] == "source-1");
    CHECK(!fork.contains("before_seq"));

    const auto btw =
        nlohmann::json::parse(api::journal::fork_with_prompt_command_json(
            "source-1", "why?", "BTW: why?"));
    CHECK(btw["cmd"] == "fork_with_prompt");
    CHECK(btw["source_session_id"] == "source-1");
    CHECK(btw["prompt"] == "why?");
    CHECK(btw["title"] == "BTW: why?");
    CHECK(!btw.contains("input"));

    CHECK(api::journal::parse_created_session_id(
              R"({"type":"created","session":{"session_id":"fork-1"}})") ==
          "fork-1");
    CHECK(api::journal::parse_created_session_id("{}") == "");
    CHECK(api::journal::hello_has_capability(
        R"({"capabilities":["rename_v1","fork_with_prompt_v1"]})",
        "fork_with_prompt_v1"));
    CHECK(!api::journal::hello_has_capability(
        R"({"capabilities":["rename_v1"]})", "fork_with_prompt_v1"));
    CHECK(!api::journal::hello_has_capability("{}", "fork_with_prompt_v1"));

    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"root","last_seq":9},
      {"session_id":"run","title":"active child","last_seq":8,
       "parent":"root","running":true},
      {"session_id":"fail","title":"failed child","last_seq":7,
       "parent":"root","status":{"state":"failed"}},
      {"session_id":"done","title":"done child","last_seq":6,
       "parent":"root","status":{"state":"done"}}
    ]})";
    const auto children = api::journal::parse_subagents_reply(reply, 2);
    CHECK(children.size() == 2);
    if (children.size() == 2) {
        CHECK(children[0].id == "run");
        CHECK(children[0].parent_id == "root");
        CHECK(children[0].state == api::ThreadState::Running);
        CHECK(children[1].id == "fail");
        CHECK(children[1].tag == api::ThreadTag::Failed);
    }
}

// A thread WAITING for an answer and a thread whose run is BLOCKED are two
// different asks, and hanabi used to tag them both Blocked. The split is the
// point of the mark, so it is pinned here rather than only where it is drawn.
static void test_waiting_is_not_blocked() {
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"waiting","last_seq":2,"status":{"state":"waiting"}},
      {"session_id":"blocked","last_seq":1,"status":{"state":"blocked"}},
      {"session_id":"asked","last_seq":0,
       "status":{"state":"waiting","attention":"review"}}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 3);
    CHECK(out[0].tag == ThreadTag::Waiting);
    CHECK(out[1].tag == ThreadTag::Blocked);
    // An explicit review ask still outranks the plain wait: it says which KIND
    // of answer is owed, which is more than "waiting" does.
    CHECK(out[2].tag == ThreadTag::Review);
    // Both still want the reader.
    CHECK(out[0].state == ThreadState::Attention);
    CHECK(out[1].state == ThreadState::Attention);
}

// The three brakes/stamps the CATALOG ROW carries. They ride the row rather
// than an attach, which is the whole reason the list can mark them.
static void test_row_carries_the_server_brakes() {
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"ice","last_seq":3,"running":true,
       "frozen":{"by":"root7","reason":"canary owner is reviewing"}},
      {"session_id":"filed","last_seq":1,"archived_at_unix_ms":1781520000000},
      {"session_id":"plain","last_seq":0}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 3);
    CHECK(out[0].frozen);
    CHECK(out[0].frozen_by == "root7");
    CHECK(out[0].frozen_reason == "canary owner is reviewing");
    // A frozen thread can be running at the same time; the freeze does not
    // overwrite what the run is doing, it sits on top of it.
    CHECK(out[0].state == ThreadState::Running);
    CHECK(out[1].server_archived_at_ms == 1781520000000LL);
    // Absent everywhere means absent, not defaulted-on.
    CHECK(!out[2].frozen);
    CHECK(out[2].server_archived_at_ms == 0);
    CHECK(out[2].frozen_by.empty());
}

// The brakes an ATTACH carries. `channel_replies_paused` is a `WireState` key
// with no summary-row equivalent, so this is the only path that can learn it:
// a row-shaped fixture would pass while the real client saw nothing.
static void test_attach_state_carries_the_brakes() {
    api::Session s;
    api::journal::parse_session_brakes(
        R"({"type":"hello","state":{"channel_replies_paused":true,
            "halted":true,
            "halted_by":{"by":"root9","reason":"parent halted the subtree"}}})",
        s);
    CHECK(s.summary.replies_paused);
    CHECK(s.halted);
    CHECK(s.halt_engaged());
    CHECK(s.halted_by == "root9");
    CHECK(s.halted_reason == "parent halted the subtree");

    // Both are skip-if-false, and both REPLACE: a re-attach after the brakes
    // were lifted sends neither key, and neither may survive it.
    api::journal::parse_session_brakes(R"({"type":"hello","state":{}})", s);
    CHECK(!s.summary.replies_paused);
    CHECK(!s.halted);
    CHECK(!s.halt_engaged());
    CHECK(s.halted_by.empty());
    CHECK(s.halted_reason.empty());

    // Paused alone, which is the ordinary case: a live thread that will not
    // answer is not a halted one.
    api::journal::parse_session_brakes(
        R"({"type":"hello","state":{"channel_replies_paused":true}})", s);
    CHECK(s.summary.replies_paused);
    CHECK(!s.halted);

    // Explicit false clears, and unreadable input changes nothing.
    api::journal::parse_session_brakes(
        R"({"type":"hello","state":{"channel_replies_paused":false,
            "halted":false}})",
        s);
    CHECK(!s.summary.replies_paused);
    s.summary.replies_paused = true;
    s.halted = true;
    api::journal::parse_session_brakes("{not json", s);
    CHECK(s.summary.replies_paused);
    CHECK(s.halted);
}

// A DESCENDANT of a halted session: `halted` is its own journal-folded flag
// and stays false, while `halted_by` is the containment the server derived
// over the ancestor chain. The two are separate facts -- the wire's own doc
// calls halted_by "distinct from `halted`" -- so reading the containment only
// when the own flag is set leaves the descendant unbraked, which is a thread
// that will start no run while the composer says everything is fine.
static void test_containment_engages_without_the_own_flag() {
    api::Session s;
    api::journal::parse_session_brakes(
        R"({"type":"hello","state":{"halted":false,
            "halted_by":{"by":"root9","reason":"the parent halted the whole subtree"}}})",
        s);
    CHECK(!s.halted);
    CHECK(s.halt_contained);
    CHECK(s.halt_engaged());
    CHECK(s.halted_by == "root9");

    // The brake the composer reads engages on it, and warns rather than
    // refusing -- input still queues against the resume.
    const ecs::model::Brake b = ecs::model::brake_for("child1", nullptr, &s);
    CHECK(b.engaged);
    CHECK(!b.refuses_input);
    CHECK(b.caption ==
          "Halted by an ancestor thread \xe2\x80\x94 the parent halted the "
          "whole subtree");

    // `halted_by` is cleared by ABSENCE alone. An own-halt with no containment
    // is the other half of the pair and still engages.
    api::journal::parse_session_brakes(
        R"({"type":"hello","state":{"halted":true}})", s);
    CHECK(s.halted);
    CHECK(!s.halt_contained);
    CHECK(s.halt_engaged());
    CHECK(s.halted_by.empty());
    CHECK(ecs::model::brake_for("s", nullptr, &s).caption ==
          "Halted \xe2\x80\x94 no run will start until it is resumed");

    // Neither key: nothing engaged.
    api::journal::parse_session_brakes(R"({"type":"hello","state":{}})", s);
    CHECK(!s.halt_engaged());
    CHECK(!ecs::model::brake_for("s", nullptr, &s).engaged);
}

// A freeze FAILS CLOSED: the object's presence is the brake, and `by`/`reason`
// are display metadata. A malformed one that read as unfrozen would let the
// composer take a message nothing will ever answer.
static void test_a_malformed_freeze_still_freezes() {
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"empty","last_seq":4,"frozen":{}},
      {"session_id":"noby","last_seq":3,"frozen":{"reason":"x"}},
      {"session_id":"full","last_seq":2,
       "frozen":{"by":"root7","reason":"canary owner is reviewing"}},
      {"session_id":"none","last_seq":1},
      {"session_id":"null","last_seq":0,"frozen":null}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 5);
    CHECK(out[0].frozen);
    CHECK(out[0].frozen_by.empty());
    CHECK(out[1].frozen);
    CHECK(out[1].frozen_reason == "x");
    CHECK(out[2].frozen);
    CHECK(out[2].frozen_by == "root7");
    // Absence, and only absence, means unfrozen.
    CHECK(!out[3].frozen);
    CHECK(!out[4].frozen);
    // A freeze with no prose still refuses the composer.
    CHECK(ecs::model::brake_for("empty", &out[0], nullptr).refuses_input);
    CHECK(ecs::model::brake_for("empty", &out[0], nullptr).caption == "Frozen");
    CHECK(ecs::model::status_glyph(out[0]) == ecs::model::StatusGlyph::Frozen);
}

// The attach greeting carries `frozen` too. Without reading it there, a freeze
// that lands after the last catalog poll leaves the composer open until the
// next refresh -- the window in which the reader types into a dead thread.
static void test_attach_state_carries_the_freeze() {
    api::Session s;
    api::journal::parse_session_brakes(
        R"({"type":"hello","state":{"frozen":{"by":"root7","reason":"under review"}}})",
        s);
    CHECK(s.summary.frozen);
    CHECK(s.summary.frozen_by == "root7");
    CHECK(s.summary.frozen_reason == "under review");
    CHECK(ecs::model::brake_for("s", &s.summary, &s).refuses_input);

    // REPLACE, like every other key in the bag: a re-attach after the thaw
    // omits it, and the brake must lift rather than persist.
    api::journal::parse_session_brakes(R"({"type":"hello","state":{}})", s);
    CHECK(!s.summary.frozen);
    CHECK(s.summary.frozen_by.empty());
    CHECK(!ecs::model::brake_for("s", &s.summary, &s).engaged);
}

// The row carries the OTHER two and not this one. A `channel_replies_paused`
// on a summary row is not a thing the server sends, and reading one would be
// a field that is always false pretending to be a feature.
static void test_the_row_does_not_carry_paused() {
    const std::string reply = R"({"type":"sessions","sessions":[
      {"session_id":"quiet","last_seq":2,"channel_replies_paused":true}
    ]})";
    const auto out = parse_sessions_reply(reply);
    CHECK(out.size() == 1);
    CHECK(!out[0].replies_paused);
}

static void test_backward_paging_never_rewinds_the_live_plan() {
    api::Session session;
    api::journal::parse_plan_goal_state(
        R"({"type":"hello","state":{
          "goal":{"objective":"ship the fix","done_when":"all tests pass",
                  "phase":"active","note":"one failure left","set_by":"user",
                  "revision":2},
          "plan":{"title":"Release","revision":4,"steps":[
            {"id":"s4-0","text":"Reproduce","status":"completed","note":"done"},
            {"id":"s4-1","text":"Fix","status":"in_progress"},
            {"id":"s4-2","text":"Verify","status":"pending"},
            {"id":"s4-3","text":"Drop old path","status":"cancelled"},
            {"id":"s4-4","text":"Future state","status":"new_status"}]}}})",
        session);
    CHECK(session.plan.has_value());
    CHECK(session.goal.has_value());
    CHECK(session.plan->title == "Release");
    CHECK(session.plan->steps.size() == 5);
    CHECK(session.plan->steps[0].id == "s4-0");
    CHECK(session.plan->steps[0].note == "done");
    CHECK(session.plan->steps[0].text == "Reproduce");
    CHECK(session.plan->steps[3].status ==
          api::SessionPlanStep::Status::Cancelled);
    CHECK(session.plan->steps[4].status == api::SessionPlanStep::Status::Unknown);
    CHECK(session.plan->completed() == 1);
    CHECK(session.plan->current() != nullptr);
    CHECK(session.plan->current()->text == "Fix");
    CHECK(!session.plan->finished());
    CHECK(session.plan->chip_label() == "1 of 5");
    CHECK(session.goal->objective == "ship the fix");
    CHECK(session.goal->done_when == "all tests pass");
    CHECK(session.goal->phase == api::GoalPhase::Active);

    api::Session mismatched;
    api::journal::parse_plan_goal_state(
        R"({"state":{"plan":{"steps":[
          {"step":"Tolerated decoder spelling","status":"completed"}]}}})",
        mismatched);
    CHECK(mismatched.plan.has_value());
    CHECK(mismatched.plan->steps[0].text == "Tolerated decoder spelling");

    api::SessionPlan completed;
    completed.steps = {
        {"a", "One", "", api::SessionPlanStep::Status::Completed},
        {"b", "Two", "", api::SessionPlanStep::Status::Completed},
    };
    CHECK(completed.finished());
    CHECK(completed.chip_label() == "Plan complete");
    completed.steps[1].status = api::SessionPlanStep::Status::Cancelled;
    CHECK(completed.finished());
    CHECK(completed.chip_label() == "Plan cancelled");

    const auto read_phase = [](const std::string& phase) {
        api::Session value;
        api::journal::parse_plan_goal_state(
            "{\"state\":{\"goal\":{\"objective\":\"x\",\"phase\":\"" +
                phase + "\"}}}",
            value);
        return value.goal->phase;
    };
    CHECK(read_phase("active") == api::GoalPhase::Active);
    CHECK(read_phase("paused") == api::GoalPhase::Paused);
    CHECK(read_phase("blocked") == api::GoalPhase::Blocked);
    CHECK(read_phase("completed") == api::GoalPhase::Completed);
    CHECK(read_phase("cleared") == api::GoalPhase::Cleared);
    CHECK(read_phase("future") == api::GoalPhase::Unknown);

    const std::string old_page = R"({"type":"page","frames":[
      {"seq":80,"created_at_unix_ms":1700000000000,
       "event":{"type":"plan_updated","explanation":"Dropped the rollout step",
         "plan":{"revision":1,"steps":[
           {"id":"s1-0","text":"Old plan","status":"completed"}]}}},
      {"seq":81,"created_at_unix_ms":1700000001000,
       "event":{"type":"goal_updated","goal":{"objective":"old goal",
         "phase":"completed","set_by":"user","revision":1}}}]})";
    api::journal::install_paged_transcript(old_page, session);
    CHECK(session.plan->revision == 4);
    CHECK(session.plan->current()->text == "Fix");
    CHECK(session.goal->revision == 2);
    CHECK(session.goal->phase == api::GoalPhase::Active);
    CHECK(session.messages.size() == 2);
    CHECK(session.messages[0].kind == api::EventKind::Plan);
    CHECK(session.messages[0].subtitle.empty());
    CHECK(session.messages[0].text.find("Dropped the rollout step") !=
          std::string::npos);
    CHECK(session.messages[1].kind == api::EventKind::Goal);

    api::journal::parse_plan_goal_state(R"({"state":{}})", session);
    CHECK(!session.plan.has_value());
    CHECK(!session.goal.has_value());
    api::journal::install_paged_transcript(old_page, session);
    CHECK(!session.plan.has_value());
    CHECK(!session.goal.has_value());
    CHECK(session.messages.size() == 2);
}

static void test_the_watermark_drops_a_late_frame() {
    std::printf("latest-cause-wins, at the fold not the parser\n");
    const auto frame = [](std::uint64_t seq, std::uint64_t cause,
                          bool pending) {
        nlohmann::json ev = nlohmann::json::object();
        ev["type"] = "child_elicitation_update";
        ev["session"] = "kid";
        ev["elicitation"] = seq;
        ev["cause"] = cause;
        if (pending)
            ev["pending"] = {{"tool", "AskUserQuestion"},
                             {"message", "the child asks"},
                             {"requested_schema", ""}};
        return nlohmann::json({{"type", "frame"},
                               {"seq", cause},
                               {"event", ev}});
    };

    std::vector<std::string> reports;
    api::StreamSink sink;
    sink.on_event = [&reports](const api::StreamEvent& e) {
        if (e.kind == api::StreamEventKind::AsksChanged)
            reports.push_back(e.payload);
    };

    const auto asks_now = [&reports]() -> std::size_t {
        if (reports.empty()) return 0;
        const auto st = nlohmann::json::parse(reports.back(), nullptr, false);
        return api::elicitation::asks_from_state(st, "owner").size();
    };

    api::journal::LiveTurn turn;
    turn.seed_asks(nlohmann::json::object(), sink);

    turn.feed(frame(41, 41, true), sink);
    CHECK(asks_now() == 1);

    turn.feed(frame(41, 55, false), sink);
    CHECK(asks_now() == 0);

    turn.feed(frame(41, 41, true), sink);
    CHECK(asks_now() == 0);

    turn.feed(frame(41, 70, true), sink);
    CHECK(asks_now() == 1);

    nlohmann::json noCause = frame(41, 90, true);
    noCause["event"].erase("cause");
    turn.feed(noCause, sink);
    CHECK(asks_now() == 1);

    // The reachable half: a key with NO watermark yet. Once one exists the
    // absent cause folds to 0 and the <= test drops the frame anyway, so this
    // is the only shape that ever installed on a malformed required field.
    api::journal::LiveTurn fresh;
    fresh.seed_asks(nlohmann::json::object(), sink);
    nlohmann::json headless = frame(52, 5, true);
    headless["event"]["session"] = "other";
    headless["event"].erase("cause");
    fresh.feed(headless, sink);
    CHECK(asks_now() == 0);
}

static void test_the_watermark_outlives_the_turn() {
    std::printf("a cleared entry stays cleared across turns\n");
    const auto frame = [](std::uint64_t seq, std::uint64_t cause,
                          bool pending) {
        nlohmann::json ev = nlohmann::json::object();
        ev["type"] = "child_elicitation_update";
        ev["session"] = "kid";
        ev["elicitation"] = seq;
        ev["cause"] = cause;
        if (pending)
            ev["pending"] = {{"tool", "AskUserQuestion"},
                             {"message", "the child asks"},
                             {"requested_schema", ""}};
        return nlohmann::json({{"type", "frame"},
                               {"seq", cause},
                               {"event", ev}});
    };

    std::vector<std::string> reports;
    api::StreamSink sink;
    sink.on_event = [&reports](const api::StreamEvent& e) {
        if (e.kind == api::StreamEventKind::AsksChanged)
            reports.push_back(e.payload);
    };
    const auto asks_now = [&reports]() -> std::size_t {
        if (reports.empty()) return 0;
        const auto st = nlohmann::json::parse(reports.back(), nullptr, false);
        return api::elicitation::asks_from_state(st, "owner").size();
    };

    api::journal::LiveTurn::ChildCauseMap causes;
    {
        api::journal::LiveTurn first;
        first.share_child_causes(&causes);
        first.seed_asks(nlohmann::json::object(), sink);
        first.feed(frame(41, 41, true), sink);
        CHECK(asks_now() == 1);
        first.feed(frame(41, 55, false), sink);
        CHECK(asks_now() == 0);
    }

    api::journal::LiveTurn second;
    second.share_child_causes(&causes);
    second.seed_asks(nlohmann::json::object(), sink);
    second.feed(frame(41, 41, true), sink);
    CHECK(asks_now() == 0);
}

// A pending_elicitations row with "elicitation": null must not kill the turn.
//
// The rows in an attach's state go into asks_ behind an is_object() check and
// nothing else, and upsert_ask then walks that list on the next
// elicitation_requested frame. It read the seq with nlohmann's .value(),
// which falls back for an ABSENT key but throws type_error.302 on a key that
// is present and null. There is no catch anywhere on the turn loop, so one
// null row in one attach was std::terminate on the next question the agent
// asked --- the same defect class as title:null above, on the ask path.
static void test_a_null_elicitation_row_does_not_kill_the_turn() {
    std::printf("a present-null elicitation seq is survived, not thrown on\n");
    nlohmann::json state = nlohmann::json::object();
    state["pending_elicitations"] = nlohmann::json::array({
        // present, and null --- the shape .value() cannot fall back for
        nlohmann::json{{"elicitation", nullptr},
                       {"tool", "AskUserQuestion"},
                       {"message", "a row the server sent without a seq"},
                       {"requested_schema", ""}},
        nlohmann::json{{"elicitation", 41},
                       {"tool", "AskUserQuestion"},
                       {"message", "a well-formed neighbour"},
                       {"requested_schema", ""}},
    });

    std::vector<std::string> reports;
    api::StreamSink sink;
    sink.on_event = [&reports](const api::StreamEvent& e) {
        if (e.kind == api::StreamEventKind::AsksChanged)
            reports.push_back(e.payload);
    };

    api::journal::LiveTurn turn;
    turn.seed_asks(state, sink);

    const nlohmann::json raised = {
        {"type", "frame"},
        {"seq", 42},
        {"event", nlohmann::json{{"type", "elicitation_requested"},
                                 {"tool", "AskUserQuestion"},
                                 {"message", "the next question"},
                                 {"requested_schema", ""}}}};
    turn.feed(raised, sink);

    // Got here at all: the null row was read as "no seq" rather than thrown
    // on. And the new ask is a new row, not a clobber of the null one.
    CHECK(!reports.empty());
    const auto st = nlohmann::json::parse(reports.back(), nullptr, false);
    CHECK(!st.is_discarded());
    const auto asks = api::elicitation::asks_from_state(st, "owner");
    bool sawNext = false;
    bool sawNeighbour = false;
    for (const auto& a : asks) {
        if (a.message == "the next question") sawNext = true;
        if (a.message == "a well-formed neighbour") sawNeighbour = true;
    }
    CHECK(sawNext);
    CHECK(sawNeighbour);
}

static void test_attachment_message_contract() {
    std::printf("attachment message wire contract\n");
    const auto dir = std::filesystem::temp_directory_path() /
                     "hanabi-attachment-contract";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "pixel.png", std::ios::binary) << "abc";
    std::ofstream(dir / "notes.md", std::ios::binary) << "# hi\n";
    auto image = api::attachments::stage((dir / "pixel.png").string());
    auto note = api::attachments::stage((dir / "notes.md").string());
    CHECK(image.ok);
    CHECK(note.ok);
    if (!image.ok || !note.ok) return;
    api::OutgoingMessage message = api::attachments::outgoing(
        "read these", {image.value, note.value},
        api::OutgoingTarget{1, "session-7", "session-7"});
    api::attachments::mark_delivery_started(message);
    const auto encoded =
        api::journal::message_request_json(message, "after_tool_round");
    CHECK(encoded.ok);
    if (encoded.ok) {
        const auto wire = nlohmann::json::parse(encoded.value);
        CHECK(wire.size() == 1);
        CHECK(wire["messages"].size() == 1);
        const auto& input = wire["messages"][0];
        CHECK(input.size() == 3);
        CHECK(input["text"] == "read these");
        CHECK(input["apply"] == "after_tool_round");
        CHECK(input["attachments"].size() == 2);
        CHECK(input["attachments"][0]["name"] == "pixel.png");
        CHECK(input["attachments"][0]["media_type"] == "image/png");
        CHECK(input["attachments"][0]["data"] == "YWJj");
        CHECK(input["attachments"][1]["name"] == "notes.md");
        CHECK(input["attachments"][1]["media_type"] == "text/markdown");
        CHECK(input["attachments"][1]["data"] == "IyBoaQo=");
        CHECK(!input.contains("files"));
        CHECK(!input.contains("file_bytes"));
    }
    std::filesystem::remove_all(dir);
}

static void test_an_unreadable_file_does_not_hold_the_message() {
    std::printf("an unreadable file does not hold the message\n");
    const auto dir = std::filesystem::temp_directory_path() / "hanabi-attachment-gone";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "kept.png", std::ios::binary) << "abc";
    std::ofstream(dir / "gone.md", std::ios::binary) << "# hi\n";
    auto kept = api::attachments::stage((dir / "kept.png").string());
    auto gone = api::attachments::stage((dir / "gone.md").string());
    CHECK(kept.ok && gone.ok);
    if (!kept.ok || !gone.ok) return;
    std::filesystem::remove(dir / "gone.md");  // staged, then deleted before the send
    api::OutgoingMessage message = api::attachments::outgoing(
        "read these", {kept.value, gone.value}, api::OutgoingTarget{1, "s", "s"});
    const auto encoded = api::journal::message_request_json(message, "after_tool_round");
    CHECK(encoded.ok);
    if (encoded.ok) {
        const auto input = nlohmann::json::parse(encoded.value)["messages"][0];
        CHECK(input["attachments"].size() == 1);
        CHECK(input["attachments"][0]["name"] == "kept.png");
        const std::string text = input["text"];
        CHECK(text.rfind("read these\n\n[gone.md could not be read from ", 0) == 0);
        CHECK(text.find("when this was sent]") != std::string::npos);
    }
    std::filesystem::remove_all(dir);
}

static void test_attachment_staging_limits() {
    const auto dir = std::filesystem::temp_directory_path() /
                     "hanabi-attachment-limits";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "archive.zip", std::ios::binary) << "zip";
    CHECK(!api::attachments::stage((dir / "archive.zip").string()).ok);
    {
        std::ofstream large(dir / "large.pdf", std::ios::binary);
        large.seekp(static_cast<std::streamoff>(api::attachments::kMaxFileBytes));
        large.put('x');
    }
    CHECK(!api::attachments::stage((dir / "large.pdf").string()).ok);
    api::OutgoingMessage tooMany;
    tooMany.attachments.resize(api::attachments::kMaxCount + 1);
    CHECK(!api::attachments::validate_message(tooMany).ok);
    std::filesystem::remove_all(dir);
}

static void test_attachment_response_contract() {
    const auto accepted =
        api::journal::parse_message_response(R"({"input_ids":[81]})");
    CHECK(accepted.ok && accepted.value == 81);
    CHECK(!api::journal::parse_message_response("{}").ok);
    CHECK(!api::journal::parse_message_response(
               R"({"input_ids":[81,82]})")
               .ok);
    CHECK(api::journal::message_http_failure(413, "{}").kind ==
          api::SendFailureKind::Rejected);
    CHECK(api::journal::message_http_failure(503, "{}").kind ==
          api::SendFailureKind::Unknown);
    CHECK(api::journal::message_http_failure(
              400, R"({"error":{"message":"hosted CLI sessions reject attachments"}})")
              .message == "hosted CLI sessions reject attachments");
    // An allowlist refusal keeps Rejected, which is the kind that hands the
    // draft and files back, and the headers outrank the body's sentence.
    const auto unallowlisted = api::journal::message_http_failure(
        403, R"({"message":"this call has none"})",
        "app_id_not_allowed", "registered");
    CHECK(unallowlisted.kind == api::SendFailureKind::Rejected);
    CHECK(unallowlisted.message.find("registered app id") !=
          std::string::npos);
    CHECK(unallowlisted.message.find("has none") == std::string::npos);
}

static void test_user_input_attachment_handles_are_preserved() {
    const std::string page = R"({"frames":[{"seq":9,"created_at_unix_ms":1000,"event":{"type":"user_input","text":"read it","files":[{"media_type":"application/pdf","file_id":"991","name":"report.pdf"},{"media_type":"image/png","file_id":"992","name":"chart.png"}]}}]})";
    const auto messages = parse_page_frames(page);
    CHECK(messages.size() == 1);
    if (messages.size() != 1) return;
    CHECK(messages[0].attachments.size() == 2);
    CHECK(messages[0].attachments[0].file_id == "991");
    CHECK(messages[0].attachments[0].name == "report.pdf");
    CHECK(!messages[0].attachments[0].is_image());
    CHECK(messages[0].attachments[1].is_image());
}

static void test_the_serving_model_is_read_off_the_attach() {
    std::printf("test_the_serving_model_is_read_off_the_attach\n");
    api::Session s;
    api::journal::parse_serving_model(R"({"state":{
        "options":{"llm":{"model":null,"effort":"high"}},
        "option_defaults":{"llm":{"model":"claude-fable-5","effort":"high"}}}})",
        s);
    CHECK(s.model.harness_default == "claude-fable-5");
    CHECK(s.model.requested == "claude-fable-5");
    CHECK(s.model.serving == "claude-fable-5");
    CHECK(!s.model.fallback);

    api::journal::parse_serving_model(R"({"state":{
        "options":{"llm":{"model":"gpt-5.5"}},
        "option_defaults":{"llm":{"model":"claude-fable-5"}}}})", s);
    CHECK(s.model.requested == "gpt-5.5");
    CHECK(s.model.serving == "gpt-5.5");
    CHECK(!s.model.fallback);

    api::journal::parse_serving_model(R"({"state":{
        "options":{"llm":{"model":null}},
        "option_defaults":{"llm":{"model":"claude-fable-5"}},
        "model_fallback":{"from":"claude-fable-5","to":"claude-opus-4-8",
                          "hops":1,"seq":40}}})", s);
    CHECK(s.model.requested == "claude-fable-5");
    CHECK(s.model.serving == "claude-opus-4-8");
    CHECK(s.model.fallback);

    api::journal::parse_serving_model(R"({"state":{}})", s);
    CHECK(s.model.serving.empty());
    CHECK(s.model.requested.empty());
    CHECK(!s.model.fallback);
}

static void test_a_fallback_frame_names_the_model_now_answering() {
    std::printf("test_a_fallback_frame_names_the_model_now_answering\n");
    api::journal::LiveFrame lf = api::journal::classify_live_frame(
        R"({"seq":41,"event":{"type":"model_call_fallback","call":38,
            "from":"claude-fable-5","to":"claude-opus-4-8"}})");
    CHECK(lf.kind == api::journal::LiveFrame::Kind::ModelFallback);
    CHECK(lf.payload == "claude-opus-4-8");

    lf = api::journal::classify_live_frame(
        R"({"seq":42,"event":{"type":"options_changed","principal":"u",
            "options":{"llm":{"model":"gpt-5.5"}}}})");
    CHECK(lf.kind == api::journal::LiveFrame::Kind::ModelPinned);
    CHECK(lf.payload == "gpt-5.5");

    lf = api::journal::classify_live_frame(
        R"({"seq":43,"event":{"type":"options_changed","principal":"u",
            "options":{"llm":{"model":null}}}})");
    CHECK(lf.kind == api::journal::LiveFrame::Kind::ModelPinned);
    CHECK(lf.payload.empty());
}

static void test_the_node_roster_and_the_create_node_clause() {
    std::printf("test_the_node_roster_and_the_create_node_clause\n");
    const auto roster = api::journal::parse_nodes_reply(R"({"type":"nodes",
        "nodes":[
          {"node_id":"box-1","attributes":{"os":"linux","host_class":"container"},
           "instance":{},"capabilities":[],"last_seen_unix_ms":1000},
          {"node_id":"mac-2","attributes":{"os":"macos"},
           "instance":{},"capabilities":[],"last_seen_unix_ms":5000},
          {"attributes":{},"instance":{},"capabilities":[],"last_seen_unix_ms":9}
        ]})");
    CHECK(roster.size() == 2);
    CHECK(roster[0].id == "mac-2");
    CHECK(roster[0].os == "macos");
    CHECK(roster[0].host_class.empty());
    CHECK(roster[1].id == "box-1");
    CHECK(roster[1].host_class == "container");
    CHECK(api::journal::parse_nodes_reply("not json").empty());

    api::Session s;
    api::journal::parse_attached_nodes(
        R"({"state":{"attached_nodes":["box-1","mac-2"]}})", s);
    CHECK(s.attached_nodes.size() == 2 && s.attached_nodes[1] == "mac-2");
    api::journal::parse_attached_nodes(R"({"state":{}})", s);
    CHECK(s.attached_nodes.empty());

    const auto bare = nlohmann::json::parse(
        api::journal::create_command_json("a title", ""));
    CHECK(bare["cmd"] == "create");
    CHECK(bare["title"] == "a title");
    CHECK(!bare.contains("node"));
    const auto withNode = nlohmann::json::parse(
        api::journal::create_command_json("", "box-1"));
    CHECK(!withNode.contains("title"));
    CHECK(withNode["node"]["existing"]["node_id"] == "box-1");
    // Neither launch knob: no `options` at all (the create seam's
    // skip-if-empty rule; the outer layers apply).
    CHECK(!bare.contains("options"));
    CHECK(!withNode.contains("options"));
}

// The launch tuning a create carries (`options.llm`, the create command's own
// field): model only, effort only, both, neither -- an empty knob is OMITTED
// (never "" or null), and title/node ride unchanged beside it.
// synced.autocompactPct, and only from synced; Auto (0), out of range and a
// string are "never set" (the reference's SyncedPreferences tests).
static void test_the_account_compaction_boundary_is_read_from_synced() {
    std::printf("test_the_account_compaction_boundary_is_read_from_synced\n");
    using api::pins::parse_autocompact;
    CHECK(parse_autocompact(R"({"synced":{"autocompactPct":75}})") == 75);
    CHECK(!parse_autocompact(R"({"preferences":{"autocompactPct":75}})"));
    CHECK(!parse_autocompact(R"({"synced":{"autocompactPct":0}})"));
    CHECK(!parse_autocompact(R"({"synced":{"autocompactPct":12}})"));
    CHECK(!parse_autocompact(R"({"synced":{"autocompactPct":95}})"));
    CHECK(!parse_autocompact(R"({"synced":{"autocompactPct":"75"}})"));
    CHECK(!parse_autocompact("not json"));
    CHECK(parse_autocompact(R"({"synced":{"autocompactPct":25}})") == 25);
    CHECK(parse_autocompact(R"({"synced":{"autocompactPct":90}})") == 90);
}

static void test_create_carries_the_launch_tuning_as_options_llm() {
    std::printf("test_create_carries_the_launch_tuning_as_options_llm\n");
    using api::LaunchTuning;
    using api::journal::create_command_json;
    using nlohmann::json;
    {
        const auto j = json::parse(create_command_json("t", "box-1", LaunchTuning{"gpt-5.5", ""}));
        CHECK(j["cmd"] == "create" && j["title"] == "t");
        CHECK(j["node"]["existing"]["node_id"] == "box-1");
        CHECK(j["options"]["llm"]["model"] == "gpt-5.5");
        CHECK(!j["options"]["llm"].contains("effort"));
        CHECK(j["options"].size() == 1);
    }
    {
        const auto j = json::parse(create_command_json("t", "", LaunchTuning{"", "xhigh"}));
        CHECK(j["options"]["llm"]["effort"] == "xhigh");
        CHECK(!j["options"]["llm"].contains("model"));
        CHECK(!j.contains("node"));
    }
    {
        const auto j = json::parse(create_command_json("", "", LaunchTuning{"claude-opus-5", "low"}));
        CHECK(j["options"]["llm"]["model"] == "claude-opus-5");
        CHECK(j["options"]["llm"]["effort"] == "low");
        CHECK(!j.contains("title") && !j.contains("node"));
    }
    {
        // The account's compaction boundary rides options.llm.autocompact_pct;
        // a value the wire would refuse is omitted, never sent.
        LaunchTuning ac;
        ac.autocompactPct = 75;
        const auto j = json::parse(create_command_json("t", "", ac));
        CHECK(j["options"]["llm"]["autocompact_pct"] == 75);
        LaunchTuning bad;
        bad.autocompactPct = 95;
        const auto k = json::parse(create_command_json("t", "", bad));
        CHECK(!k.contains("options"));
    }
    {
        LaunchTuning sensitive;
        sensitive.allowSensitiveSwitch = true;
        const auto j = json::parse(create_command_json("t", "", sensitive));
        CHECK(j["options"]["control"]["may_add"] == json::array({"sensitive"}));
        CHECK(!j["options"].contains("llm"));
        CHECK(!sensitive.empty());
    }
    {
        // Born Sensitive (the reference's bornSensitiveControl): in the set
        // from the first message, nothing left to add -- and it wins over a
        // reserve asked for at the same time.
        LaunchTuning born;
        born.bornSensitive = true;
        born.allowSensitiveSwitch = true;
        const auto j = json::parse(create_command_json("t", "", born));
        CHECK(j["options"]["control"]["initial_modes"] == json::array({"sensitive"}));
        CHECK(j["options"]["control"]["may_add"] == json::array());
        CHECK(!born.empty());
    }
    {
        LaunchTuning staged;
        staged.harness = "codex_container";
        staged.selection = "automatic";
        staged.fast = true;
        const auto j = json::parse(create_command_json("t", "box-1", staged));
        CHECK(j["harness"] == "codex_container");
        CHECK(j["options"]["llm"]["selection"] == "automatic");
        CHECK(j["options"]["llm"]["fast"] == true);
        CHECK(!staged.empty());
    }
    {
        const auto j = json::parse(create_command_json("t", "box-1", LaunchTuning{}));
        CHECK(!j.contains("options"));
        CHECK(j["title"] == "t" && j["node"]["existing"]["node_id"] == "box-1");
    }
    CHECK(LaunchTuning{}.empty());
    CHECK(!(LaunchTuning{"", "low"}.empty()));
}

// ── spec 115: patch_session_options wire shape and its echo ─────────────
static void test_session_options_patch_wire_shape() {
    std::printf("test_session_options_patch_wire_shape\n");
    using api::SessionOptionsPatch;
    using api::journal::session_options_patch_json;
    // RFC 7386 per knob: absent = untouched, null = unset, value = set. A
    // patch that names one knob must not mention the other.
    {
        const auto j = session_options_patch_json(SessionOptionsPatch::set_model("gpt-5.5"));
        CHECK(j["llm"]["model"] == "gpt-5.5");
        CHECK(!j["llm"].contains("effort"));
    }
    {
        const auto j = session_options_patch_json(SessionOptionsPatch::unset_effort());
        CHECK(j["llm"].contains("effort"));
        CHECK(j["llm"]["effort"].is_null());
        CHECK(!j["llm"].contains("model"));
    }
    {
        SessionOptionsPatch both = SessionOptionsPatch::set_effort("xhigh");
        both.model = std::optional<std::string>{};  // unset model, set effort
        const auto j = session_options_patch_json(both);
        CHECK(j["llm"]["model"].is_null());
        CHECK(j["llm"]["effort"] == "xhigh");
    }
    CHECK(SessionOptionsPatch{}.empty());
    CHECK(!SessionOptionsPatch::unset_model().empty());
    {
        const auto j = session_options_patch_json(SessionOptionsPatch::set_autocompact(60));
        CHECK(j["llm"]["autocompact_pct"] == 60);
        CHECK(!j["llm"].contains("model") && !j["llm"].contains("effort"));
        const auto u = session_options_patch_json(SessionOptionsPatch::unset_autocompact());
        CHECK(u["llm"]["autocompact_pct"].is_null());
        CHECK(!SessionOptionsPatch::unset_autocompact().empty());
    }
}

static void test_options_changed_echo_is_the_merged_layer() {
    std::printf("test_options_changed_echo_is_the_merged_layer\n");
    using api::journal::fold_options_changed;
    api::SessionOptionsEcho echo;
    // The echo carries the COMPLETE merged llm layer: a knob the patch did
    // not touch comes back as it was (here effort survives a model change).
    CHECK(fold_options_changed(
        R"({"type":"frame","seq":41,"event":{"type":"options_changed","principal":{"kind":"user"},"options":{"llm":{"model":"claude-sonnet-5","effort":"xhigh"}}}})",
        echo));
    CHECK(echo.model == "claude-sonnet-5");
    CHECK(echo.effort == "xhigh");
    CHECK(echo.autocompact_pct == 0);
    CHECK(fold_options_changed(
        R"({"type":"frame","seq":43,"event":{"type":"options_changed","options":{"llm":{"effort":"low","autocompact_pct":60}}}})",
        echo));
    CHECK(echo.autocompact_pct == 60);
    CHECK(fold_options_changed(
        R"({"type":"frame","seq":44,"event":{"type":"options_changed","options":{"llm":{"autocompact_pct":7}}}})",
        echo));
    CHECK(echo.autocompact_pct == 0);
    // Unset knobs are absent (or null) in the merged layer: "" here.
    CHECK(fold_options_changed(
        R"({"type":"frame","seq":42,"event":{"type":"options_changed","options":{"llm":{"effort":"low"}}}})",
        echo));
    CHECK(echo.model.empty());
    CHECK(echo.effort == "low");
    // An untuned session echoes no llm layer at all.
    CHECK(fold_options_changed(
        R"({"type":"frame","seq":43,"event":{"type":"options_changed","options":{}}})", echo));
    CHECK(echo.model.empty() && echo.effort.empty());
    // Anything else is not this echo: another event, a typed error, garbage.
    CHECK(!fold_options_changed(
        R"({"type":"frame","seq":44,"event":{"type":"session_renamed","title":"x"}})", echo));
    CHECK(!fold_options_changed(R"({"type":"error","message":"unknown effort 'turbo'"})", echo));
    CHECK(!fold_options_changed("not json", echo));
}

static void test_hello_state_folds_the_session_tuning() {
    std::printf("test_hello_state_folds_the_session_tuning\n");
    api::Session s;
    // The attach snapshot: a pinned model and effort in state.options; the
    // harness default in option_defaults.
    api::journal::parse_serving_model(
        R"({"type":"hello","state":{"option_defaults":{"llm":{"model":"claude-fable-5"}},"options":{"llm":{"model":"gpt-5.5","effort":"max"}}}})",
        s);
    CHECK(s.model.model_pinned);
    CHECK(s.model.requested == "gpt-5.5");
    CHECK(s.model.requested_effort == "max");
    CHECK(s.model.harness_default == "claude-fable-5");
    // The driver stamped at create rides the hello too (WireState.harness),
    // in three states: a known kind, a kind this build has no name for
    // (kept as the token, never guessed), and absent (an old server or a
    // pre-stamp journal omits the key; `null` reads the same).
    api::Session h;
    api::journal::parse_serving_model(
        R"({"type":"hello","state":{"harness":"claude_code","options":{}}})", h);
    CHECK(h.model.harness == "claude_code");
    api::Session hu;
    api::journal::parse_serving_model(
        R"({"type":"hello","state":{"harness":"some_future_kind","options":{}}})", hu);
    CHECK(hu.model.harness == "some_future_kind");
    CHECK(s.model.harness.empty());  // the first hello did not carry it
    api::Session hn;
    api::journal::parse_serving_model(R"({"type":"hello","state":{"harness":null}})", hn);
    CHECK(hn.model.harness.empty());
    // And the label each state gets on the panel's Harness row.
    CHECK(hanabi::harness::display_name("native") == "journal");
    CHECK(hanabi::harness::display_name("claude_code") == "Claude Code");
    CHECK(hanabi::harness::display_name("codex") == "Codex (tier)");
    CHECK(hanabi::harness::display_name("aurora_code") == "Aurora Code");
    CHECK(hanabi::harness::display_name("some_future_kind") == "some_future_kind");
    // Untuned: requested copies the harness default but is NOT a pin, and
    // there is no effort pin -- the "default" rows are what is current.
    api::Session u;
    api::journal::parse_serving_model(
        R"({"type":"hello","state":{"option_defaults":{"llm":{"model":"claude-fable-5"}},"options":{}}})",
        u);
    CHECK(!u.model.model_pinned);
    CHECK(u.model.requested == "claude-fable-5");
    CHECK(u.model.requested_effort.empty());
}

// ── spec 115: the settle rule over an actual message sequence ────────────
// Everything the loop can see after our send, in order, classified against
// OUR patch. The protocol has no request id; what decides is the typed error
// (ours, on our connection) or the postcondition on the echoed merged layer.
static void test_options_patch_settles_only_on_its_own_postcondition() {
    std::printf("test_options_patch_settles_only_on_its_own_postcondition\n");
    using api::SessionOptionsPatch;
    using api::journal::PatchSettle;
    api::SessionOptionsEcho echo;
    std::string why;
    const auto set_model = SessionOptionsPatch::set_model("claude-sonnet-5");
    // Boundary 0 here: every durable frame is post-snapshot; the boundary
    // gate has its own test below.
    const auto settle_options_patch = [&](const std::string& m, const SessionOptionsPatch& p,
                                          api::SessionOptionsEcho& e, std::string& w) {
        return api::journal::settle_options_patch(m, 0, p, e, w);
    };

    // 1. The attach snapshot is a hello, not a frame: ignored even though it
    //    carries options (and even options equal to our ask).
    CHECK(settle_options_patch(
              R"({"type":"hello","state":{"options":{"llm":{"model":"claude-sonnet-5"}}}})",
              set_model, echo, why) == PatchSettle::Ignore);
    // 2. Unrelated frames between send and echo: ignored.
    CHECK(settle_options_patch(R"({"type":"frame","seq":7,"event":{"type":"run_started"}})",
                               set_model, echo, why) == PatchSettle::Ignore);
    CHECK(settle_options_patch(R"({"type":"pong"})", set_model, echo, why) == PatchSettle::Ignore);
    // 3. ANOTHER client's options_changed landing first, to a different
    //    value: it does not satisfy our postcondition -> ignored, keep reading.
    CHECK(settle_options_patch(
              R"({"type":"frame","frame":"durable","seq":8,"event":{"type":"options_changed","options":{"llm":{"model":"gpt-5.5"}}}})",
              set_model, echo, why) == PatchSettle::Ignore);
    // 4. Our own echo: the merged layer carries our value -> settled, and the
    //    echo (not the request) is what we hand back -- including the effort
    //    the other client may have set meanwhile, untouched by us.
    CHECK(settle_options_patch(
              R"({"type":"frame","frame":"durable","seq":9,"event":{"type":"options_changed","options":{"llm":{"model":"claude-sonnet-5","effort":"low"}}}})",
              set_model, echo, why) == PatchSettle::Settled);
    CHECK(echo.model == "claude-sonnet-5" && echo.effort == "low");
    // 5. A typed error on our connection: the refusal, in the server's words.
    CHECK(settle_options_patch(R"({"type":"error","message":"unknown effort 'turbo'"})",
                               set_model, echo, why) == PatchSettle::Refused);
    CHECK(why == "unknown effort 'turbo'");

    // Null unsets ONE knob: the postcondition for unset_model is "no model
    // pin in the merged layer"; an echo that still pins a model is not ours.
    const auto unset_model = SessionOptionsPatch::unset_model();
    CHECK(settle_options_patch(
              R"({"type":"frame","frame":"durable","seq":10,"event":{"type":"options_changed","options":{"llm":{"model":"gpt-5.5","effort":"xhigh"}}}})",
              unset_model, echo, why) == PatchSettle::Ignore);
    CHECK(settle_options_patch(
              R"({"type":"frame","frame":"durable","seq":11,"event":{"type":"options_changed","options":{"llm":{"effort":"xhigh"}}}})",
              unset_model, echo, why) == PatchSettle::Settled);
    CHECK(echo.model.empty() && echo.effort == "xhigh");  // effort survived

    // A two-knob patch needs BOTH satisfied.
    SessionOptionsPatch both = SessionOptionsPatch::set_effort("max");
    both.model = std::optional<std::string>{"gpt-5.5"};
    CHECK(settle_options_patch(
              R"({"type":"frame","frame":"durable","seq":12,"event":{"type":"options_changed","options":{"llm":{"model":"gpt-5.5"}}}})",
              both, echo, why) == PatchSettle::Ignore);
    CHECK(settle_options_patch(
              R"({"type":"frame","frame":"durable","seq":13,"event":{"type":"options_changed","options":{"llm":{"model":"gpt-5.5","effort":"max"}}}})",
              both, echo, why) == PatchSettle::Settled);

    // Same state made true by someone else IS the postcondition: settled.
    // (The caller asked for a state, and the authoritative layer has it.)
    CHECK(settle_options_patch(
              R"({"type":"frame","frame":"durable","seq":14,"event":{"type":"options_changed","options":{"llm":{"model":"claude-sonnet-5"}}}})",
              set_model, echo, why) == PatchSettle::Settled);
}

// ── spec 115 FR5, at the PRODUCTION loop over a scripted source: the
// hello's boundary gates replay; the postcondition gates concurrent changes;
// a typed error is a refusal; a dry source is an UNKNOWN outcome, not a
// refusal. Mirrors the journal backend's own client test
// (clients/ctl/src/lib_test.rs `patch_options_settles_on_the_durable_echo`).
static void test_patch_awaits_the_boundary_gated_durable_echo() {
    std::printf("test_patch_awaits_the_boundary_gated_durable_echo\n");
    using api::SessionOptionsPatch;
    using api::journal::await_options_patch;
    using nlohmann::json;
    const auto far = std::chrono::steady_clock::now() + std::chrono::hours(1);
    const auto scripted = [](std::vector<std::string> frames) {
        auto at = std::make_shared<std::size_t>(0);
        auto held = std::make_shared<std::vector<std::string>>(std::move(frames));
        return [at, held](std::chrono::steady_clock::time_point) -> json {
            if (*at >= held->size()) return json(json::value_t::discarded);
            return json::parse((*held)[(*at)++]);
        };
    };
    const auto dry = [] { return std::string("no confirmation (sent, not confirmed)"); };
    // The patch the ctl test sends: model set to m2, effort unset (null).
    SessionOptionsPatch patch = SessionOptionsPatch::set_model("m2");
    patch.effort = std::optional<std::string>{};

    // Hello boundary 5. seq 3 REFLECTS the patch but is replay (<= boundary):
    // skipped by the boundary gate alone -- made observably stale by a field
    // the patch leaves alone, as the ctl test does. seq 6 is a live
    // concurrent change to a different model: skipped by the postcondition.
    // seq 7 is our echo: settled, and what we return is seq 7's layer.
    {
        auto r = await_options_patch(
            scripted({
                R"({"type":"frame","frame":"durable","seq":3,"event":{"type":"options_changed","options":{"tenant":"replayed","llm":{"model":"m2"}}}})",
                R"({"type":"frame","frame":"durable","seq":6,"event":{"type":"options_changed","options":{"llm":{"model":"other"}}}})",
                R"({"type":"frame","frame":"durable","seq":7,"event":{"type":"options_changed","options":{"llm":{"model":"m2"}}}})",
            }),
            far, /*boundary=*/5, patch, dry);
        CHECK(r.ok);
        CHECK(r.value.model == "m2");
        CHECK(r.value.effort.empty());
    }
    // Only the replay arrives, then the source runs dry: NOT confirmed, and
    // NOT a refusal -- the outcome is unknown.
    {
        auto r = await_options_patch(
            scripted({
                R"({"type":"frame","frame":"durable","seq":3,"event":{"type":"options_changed","options":{"llm":{"model":"m2"}}}})",
            }),
            far, 5, patch, dry);
        CHECK(!r.ok);
        CHECK(!r.refused);
        CHECK(r.error == "no confirmation (sent, not confirmed)");
    }
    // A live concurrent change, then the server's typed refusal of OUR
    // command: refused, never falsely confirmed by the concurrent frame.
    {
        auto r = await_options_patch(
            scripted({
                R"({"type":"frame","frame":"durable","seq":6,"event":{"type":"options_changed","options":{"llm":{"model":"other"}}}})",
                R"({"type":"error","message":"a concurrent change won; retry against the new state"})",
            }),
            far, 5, patch, dry);
        CHECK(!r.ok);
        CHECK(r.refused);
        CHECK(r.error == "a concurrent change won; retry against the new state");
    }
    // A live (value) frame and a non-durable frame at seq > boundary are not
    // durable echoes; the hello is never one.
    {
        auto r = await_options_patch(
            scripted({
                R"({"type":"hello","boundary":5,"state":{"options":{"llm":{"model":"m2"}}}})",
                R"({"type":"frame","frame":"value","seq":9,"event":{"type":"options_changed","options":{"llm":{"model":"m2"}}}})",
            }),
            far, 5, patch, dry);
        CHECK(!r.ok && !r.refused);
    }
    // Same-state replay UNDER the boundary is not confirmation of our
    // command even when the live layer already equals the ask: only a
    // durable frame beyond the boundary settles.
    {
        auto r = await_options_patch(
            scripted({
                R"({"type":"frame","frame":"durable","seq":5,"event":{"type":"options_changed","options":{"llm":{"model":"m2"}}}})",
                R"({"type":"frame","frame":"durable","seq":8,"event":{"type":"options_changed","options":{"llm":{"model":"m2"}}}})",
            }),
            far, 5, patch, dry);
        CHECK(r.ok);
    }
}

// The `models` control command's reply: per-harness rows with the model's
// key, friendly name, default marker and effort menu; a row without a key is
// dropped; a menu that names no default has none.
static void test_models_reply_parses_the_deployment_menu() {
    std::printf("test_models_reply_parses_the_deployment_menu\n");
    const auto menu = api::journal::parse_models_reply(
        R"({"type":"models","harnesses":[
             {"harness":"native","models":[
               {"model_key":"claude-opus-5","friendly_name":"Opus 5","default":true,
                "effort":{"default":"high","supported":["low","medium","high","xhigh","max"]}},
               {"model_key":"gpt-5.6-sol","friendly_name":"GPT-5.6 Sol",
                "effort":{"default":"medium","supported":["low","medium","high"]}},
               {"friendly_name":"no key, dropped","effort":{"default":"high","supported":[]}}]},
             {"harness":"claude_code","models":[
               {"model_key":"opus","friendly_name":"","effort":{"default":"high","supported":["high"]}}]}]})");
    CHECK(menu.harnesses.size() == 2);
    const auto* native = menu.row_for("native");
    CHECK(native != nullptr && native->models.size() == 2);
    CHECK(native->models[0].key == "claude-opus-5" && native->models[0].name == "Opus 5");
    CHECK(native->models[0].is_default);
    CHECK(native->models[0].effort_default == "high" && native->models[0].efforts.size() == 5);
    CHECK(!native->models[1].is_default);
    CHECK(native->models[1].efforts == std::vector<std::string>({"low", "medium", "high"}));
    const auto* cc = menu.row_for("claude_code");
    CHECK(cc != nullptr && cc->models.size() == 1);
    CHECK(cc->models[0].name == "opus");  // an empty friendly name falls back to the key
    CHECK(menu.row_for("codex") == nullptr);
    CHECK(api::journal::parse_models_reply(R"({"type":"models"})").empty());
    CHECK(api::journal::parse_models_reply("garbage").empty());
}

// spec 081's wider token vocabulary on the attach: each key additive, absent
// stays -1 (never zero-filled), the compaction's estimates under their own
// names, the child rollup.
static void test_attach_greeting_carries_the_wider_token_accounting() {
    std::printf("test_attach_greeting_carries_the_wider_token_accounting\n");
    const auto u = api::journal::parse_context_usage(
        R"({"type":"hello","state":{"tokens":{"input_durable":412000,"output_durable":38000,
           "cache_read_durable":301000,"cache_creation_durable":44000,
           "last_call":{"input":14200,"output":620,"cache_read":9000},
           "last_compaction":{"estimated_tokens_before":188000,"estimated_tokens_after":41000},
           "children_input":96000,"children_output":7100,
           "context":{"budget":800000},"occupancy":{"tokens":258937,"stale":0}}}})");
    CHECK(u.has_lifetime());
    CHECK(u.input_durable == 412000 && u.output_durable == 38000);
    CHECK(u.cache_read_durable == 301000 && u.cache_creation_durable == 44000);
    CHECK(u.last_call_input == 14200 && u.last_call_output == 620);
    CHECK(u.last_call_cache_read == 9000 && u.last_call_cache_creation == -1);
    CHECK(u.last_compaction_before == 188000 && u.last_compaction_after == 41000);
    CHECK(u.children_input == 96000 && u.children_output == 7100);
    CHECK(u.used_tokens == 258937 && u.budget_tokens == 800000);
    // A pre-spec payload: nothing wider, and the old fields still read.
    const auto old = api::journal::parse_context_usage(
        R"({"type":"hello","state":{"tokens":{"context":{"budget":100},"occupancy":{"tokens":5}}}})");
    CHECK(!old.has_lifetime());
    CHECK(old.last_call_input == -1 && old.last_compaction_before == -1 &&
          old.children_input == -1);
    CHECK(old.used_tokens == 5 && old.budget_tokens == 100);
}

// The compact command's wire shape (ClientCmd `compact`, spec 155/314) and
// the folds it is read back through: the attach's pending slot, the
// stream's compact_requested (queued) and compact_applied (taken up).
static void test_compact_command_and_its_receipts() {
    std::printf("test_compact_command_and_its_receipts\n");
    api::CompactionRequest bare;
    bare.idempotency_key = "k1";
    CHECK(api::journal::compact_command_json(bare) ==
          R"({"cmd":"compact","idempotency_key":"k1"})");
    api::CompactionRequest steered;
    steered.idempotency_key = "k2";
    steered.apply = "now";
    steered.instructions = "keep the harvest numbers";
    const auto j = nlohmann::json::parse(api::journal::compact_command_json(steered));
    CHECK(j["cmd"] == "compact" && j["apply"] == "now" &&
          j["instructions"] == "keep the harvest numbers" && j["idempotency_key"] == "k2");
    CHECK(j.size() == 4);  // nothing else rides the frame

    api::Session s;
    api::journal::parse_pending_compaction(
        R"({"type":"hello","state":{"pending_compaction":{"apply":"end_of_turn",
           "has_instructions":true,"principal":{"kind":"user"},"request":41}}})", s);
    CHECK(s.pending_compaction.has_value());
    CHECK(s.pending_compaction->apply == "end_of_turn" && s.pending_compaction->has_instructions);
    CHECK(s.pending_compaction->request == 41);
    api::journal::parse_pending_compaction(
        R"({"type":"hello","state":{"pending_compaction":null}})", s);
    CHECK(!s.pending_compaction.has_value());
    api::journal::parse_pending_compaction(R"({"type":"hello","state":{}})", s);
    CHECK(!s.pending_compaction.has_value());

    // The stream: compact_requested carries the key and the seq; compact_applied names it.
    {
        using LF = api::journal::LiveFrame;
        const LF q = api::journal::classify_live_frame(
            R"({"type":"frame","seq":42,"event":{"type":"compact_requested","apply":"after_tool_round",
               "idempotency_key":"k1","principal":{"kind":"user"}}})");
        CHECK(q.kind == LF::Kind::CompactRequested);
        const auto p0 = nlohmann::json::parse(q.payload);
        CHECK(p0["idempotency_key"] == "k1" && p0["seq"] == 42 && p0["apply"] == "after_tool_round");
        const LF a = api::journal::classify_live_frame(
            R"({"type":"frame","seq":43,"event":{"type":"compact_applied","request":42}})");
        CHECK(a.kind == LF::Kind::CompactApplied);
        CHECK(nlohmann::json::parse(a.payload)["request"] == 42);
    }
}

// hello.access (SessionAccessLevel): none / read are read-only; write / owner
// allow; a missing key or an unknown token is Unknown -- and Unknown is NOT
// read-only (the reference fails open; the server enforces the write).
static void test_hello_access_folds_to_the_reference_read_only_rule() {
    std::printf("test_hello_access_folds_to_the_reference_read_only_rule\n");
    const auto access_of = [](const char* hello) {
        api::Session s;
        api::journal::parse_pending_compaction(hello, s);
        return s.access;
    };
    CHECK(access_of(R"({"type":"hello","access":"none","state":{}})") == api::SessionAccess::None);
    CHECK(access_of(R"({"type":"hello","access":"read","state":{}})") == api::SessionAccess::Read);
    CHECK(access_of(R"({"type":"hello","access":"write","state":{}})") == api::SessionAccess::Write);
    CHECK(access_of(R"({"type":"hello","access":"owner","state":{}})") == api::SessionAccess::Owner);
    CHECK(access_of(R"({"type":"hello","state":{}})") == api::SessionAccess::Unknown);
    CHECK(access_of(R"({"type":"hello","access":null,"state":{}})") == api::SessionAccess::Unknown);
    CHECK(access_of(R"({"type":"hello","access":"future_level","state":{}})") ==
          api::SessionAccess::Unknown);
    CHECK(api::access_is_read_only(api::SessionAccess::None));
    CHECK(api::access_is_read_only(api::SessionAccess::Read));
    CHECK(!api::access_is_read_only(api::SessionAccess::Write));
    CHECK(!api::access_is_read_only(api::SessionAccess::Owner));
    CHECK(!api::access_is_read_only(api::SessionAccess::Unknown));
}

static void test_a_detached_session_ends_the_connection() {
    std::printf("test_a_detached_session_ends_the_connection\n");
    using namespace api::wire_envelope;
    // An ordinary reply goes through untouched, on either lane.
    auto e = read(R"({"sub":1,"msg":{"type":"hello","boundary":7}})");
    CHECK(e.kind == Kind::Message && e.msg.value("boundary", 0) == 7);
    e = read(R"({"msg":{"type":"sessions"}})");  // no sub: the control channel
    CHECK(e.kind == Kind::Message);
    // The connection hello is recorded, never delivered as a turn frame.
    e = read(R"({"sub":0,"msg":{"type":"connection_hello","capabilities":["create_v2",7,"attach_open_v1"]}})");
    CHECK(e.kind == Kind::ConnectionHello);
    CHECK(e.capabilities.size() == 2 && e.capabilities[0] == "create_v2" &&
          e.capabilities[1] == "attach_open_v1");
    // A bare detach is a close with its reason on it, so nothing waits out
    // a reply timeout for a socket the server deliberately left open.
    e = read(R"({"sub":1,"msg":{"type":"detached","reason":"overflow"}})");
    CHECK(e.kind == Kind::Detached && e.closed_reason == "detached: overflow");
    CHECK(!e.msg.is_object());
    e = read(R"({"sub":1,"msg":{"type":"detached"}})");
    CHECK(e.kind == Kind::Detached && e.closed_reason == "detached: unknown");
    // The three reasons that used to come as a coded error still do.
    e = read(R"({"sub":1,"msg":{"type":"detached","reason":"fenced"}})");
    CHECK(e.kind == Kind::Detached && e.msg.value("type", "") == "error" &&
          e.msg.value("code", "") == "session_moved");
    e = read(R"({"sub":1,"msg":{"type":"detached","reason":"host_draining"}})");
    CHECK(e.msg.value("code", "") == "host_draining");
    e = read(R"({"sub":1,"msg":{"type":"detached","reason":"access_revoked"}})");
    CHECK(e.msg.value("code", "") == "access_revoked" &&
          e.msg.value("actual", "") == "none");
    // The same word on the control channel is not this session ending, and
    // a sub nobody can read is not an envelope at all.
    CHECK(read(R"({"sub":0,"msg":{"type":"detached","reason":"overflow"}})").kind == Kind::Dropped);
    CHECK(read(R"({"sub":"1","msg":{"type":"hello"}})").kind == Kind::Dropped);
    CHECK(read(R"({"sub":-1,"msg":{"type":"hello"}})").kind == Kind::Dropped);
    CHECK(read("not json").kind == Kind::Dropped);
    CHECK(read(R"({"sub":1})").kind == Kind::Dropped);
    // A correctly sent id can still be refused, and the server's one
    // sentence for that says the call has none. The hello's state is the
    // fact that keeps Hanabi from repeating a false diagnosis.
    e = read(R"({"sub":0,"msg":{"type":"connection_hello","app_id_state":"present"}})");
    CHECK(e.app_id_state == "present");
    const auto refused = explain_error(
        nlohmann::json::parse(
            R"({"type":"error","code":"app_id_not_allowed","message":"this call has none"})"),
        e.app_id_state);
    CHECK(refused.value("message", "").find("saw the id on the dial") !=
          std::string::npos);
    CHECK(refused.value("code", "") == "app_id_not_allowed");
    CHECK(api::live::terminal_refusal("app_id_not_allowed", ""));
}

static void test_a_packed_catalog_row_keeps_every_fact() {
    std::printf("test_a_packed_catalog_row_keeps_every_fact\n");
    SessionSummary s;
    s.id = "row-1"; s.title = "A title"; s.updated_at = 11; s.last_seq = 12;
    s.created_at = 13; s.status = "idle"; s.preview = "words";
    s.state = ThreadState::Attention; s.tag = ThreadTag::Waiting;
    s.starred = true; s.hidden = true; s.asking = true;
    s.archive_override = false; s.working_descendants = 3;
    s.folder = "/work"; s.parent_id = "parent"; s.forked_from = "fork";
    s.origin_application = "app"; s.attached_nodes = {"box", "mac"};
    s.space_group = "space:1"; s.web_folder = "folder:2";
    s.frozen = true; s.frozen_by = "root"; s.frozen_reason = "why";
    s.control_modes = std::vector<std::string>{"protected"};
    s.parked_wait = "a gate"; s.server_archived_at_ms = 14;
    s.last_event_unix_ms = 0; s.parked_since_unix_ms = 15;
    const auto out = api::catalog_packed::unpack(api::catalog_packed::pack(s));
    CHECK(out.id == s.id && out.title == s.title && out.preview == "words");
    CHECK(out.parent_id == "parent" && out.attached_nodes.size() == 2 &&
          out.attached_nodes[1] == "mac");
    CHECK(out.frozen_by == "root" && out.space_group == "space:1");
    CHECK(out.control_modes && (*out.control_modes)[0] == "protected");
    CHECK(out.archive_override == std::optional<bool>{false});
    CHECK(out.last_event_unix_ms == std::optional<std::int64_t>{0} &&
          !out.last_run_complete_unix_ms && !out.parked_descendants);
    // Standard and absence stay different facts through the packing.
    SessionSummary standard; standard.id = "b";
    standard.control_modes = std::vector<std::string>{};
    CHECK(api::catalog_packed::unpack(api::catalog_packed::pack(standard))
              .control_modes.has_value());
    SessionSummary absent; absent.id = "c";
    CHECK(!api::catalog_packed::unpack(api::catalog_packed::pack(absent))
               .control_modes.has_value());
}

static void test_control_modes_keep_absence_away_from_standard() {
    std::printf("test_control_modes_keep_absence_away_from_standard\n");
    const auto rows = parse_sessions_reply(R"({"type":"sessions","sessions":[
      {"session_id":"a","title":"A","last_seq":4},
      {"session_id":"b","title":"B","last_seq":3,"control_modes":[]},
      {"session_id":"c","title":"C","last_seq":2,"control_modes":["sensitive"],"hidden":true},
      {"session_id":"d","title":"D","last_seq":1,"control_modes":"sensitive"}
    ]})");
    CHECK(rows.size() == 4);
    if (rows.size() == 4) {
        CHECK(!rows[0].control_modes && !rows[0].control_modes_unreadable);
        CHECK(rows[1].control_modes && rows[1].control_modes->empty());
        CHECK(api::session_is_sensitive(rows[2]) && rows[2].hidden);
        CHECK(rows[3].control_modes_unreadable && api::session_modes_refuse_storage(rows[3]));
    }
    // An attach greeting is the same fact from the other door, and absence
    // there leaves what the summary already held.
    api::Session s;
    s.summary.control_modes = std::vector<std::string>{"sensitive"};
    api::journal::parse_session_brakes(R"({"type":"hello","state":{}})", s);
    CHECK(api::session_is_sensitive(s.summary));
    api::journal::parse_session_brakes(
        R"({"type":"hello","state":{"control_modes":["protected"]}})", s);
    CHECK(s.summary.control_modes && (*s.summary.control_modes)[0] == "protected");

    // A switch during a turn leaves the turn as state, with no row of its
    // own, and only once it is past the attach boundary.
    api::journal::LiveTurn turn;
    turn.set_boundary(5);
    std::vector<std::string> seen;
    api::StreamSink sink;
    sink.on_event = [&](const api::StreamEvent& e) {
        if (e.kind == api::StreamEventKind::ControlModesChanged) seen.push_back(e.payload);
    };
    turn.feed(nlohmann::json::parse(
                  R"({"type":"frame","frame":"durable","seq":5,"event":{"type":"control_mode_changed","to":["sensitive"]}})",
                  nullptr, false),
              sink);
    CHECK(seen.empty());
    turn.feed(nlohmann::json::parse(
                  R"({"type":"frame","frame":"durable","seq":6,"event":{"type":"control_mode_changed","to":["sensitive"]}})",
                  nullptr, false),
              sink);
    CHECK(seen.size() == 1 && seen[0].find("sensitive") != std::string::npos);
}

static void test_bookkeeping_draws_nothing_and_dropped_facts_stay_named() {
    std::printf("test_bookkeeping_draws_nothing_and_dropped_facts_stay_named\n");
    const auto out = parse_page_frames(R"({"type":"page","frames":[
      {"seq":1,"event":{"type":"tools.call_context"}},
      {"seq":2,"event":{"type":"tool_retry_held"}},
      {"seq":3,"event":{"type":"harness_binding.host_acquired"}},
      {"seq":4,"event":{"type":"lifecycle.owner_viewed"}},
      {"seq":5,"event":{"type":"automation_task_semantic_completion_recorded"}},
      {"seq":6,"event":{"type":"interaction.question_opened"}},
      {"seq":7,"event":{"type":"tag_from_next_quarter"}},
      {"seq":8,"event":{"type":"user_input","text":"still here"}}
    ]})");
    // Five rows the platform keeps for its own books draw nothing. A fact
    // this build drops on purpose and a tag it has never seen each keep one
    // row, because the server said something either way.
    CHECK(out.size() == 3);
    if (out.size() == 3) {
        CHECK(out[0].kind == api::EventKind::Unsupported &&
              out[0].subtitle == "interaction.question_opened");
        CHECK(out[1].subtitle == "tag_from_next_quarter");
        CHECK(out[2].text == "still here");
    }
    // task_detached has an arm, so it folds into its tool row rather than
    // sitting in the silence list beside it.
    const auto detached = parse_page_frames(R"({"type":"page","frames":[
      {"seq":1,"event":{"type":"tool_intent","tool":"bash","input":"{}"}},
      {"seq":2,"event":{"type":"task_detached","task":1}}
    ]})");
    CHECK(detached.size() == 1 && detached[0].tool_background);
}

static void test_capabilities_name_the_whole_vocabulary_and_gate_the_verbs() {
    std::printf("test_capabilities_name_the_whole_vocabulary_and_gate_the_verbs\n");
    CHECK(api::wire::known_capabilities().size() == 79);
    for (const char* token : {"create_v2", "attach_open_v1", "delete_v1", "refile_v1",
                              "input_idempotency", "corr_v1", "mux_v1"})
        CHECK(api::wire::known_capabilities().count(token) == 1);
    const auto caps = api::wire::capabilities_from(nlohmann::json::parse(
        R"({"capabilities":["rename_v1",7,"rename_v1"]})", nullptr, false));
    CHECK(caps.advertised && caps.has("rename_v1") && caps.tokens.size() == 1);
    CHECK(!caps.permits("refile_v1"));
    // No list is a shape this build does not know, not evidence a verb is
    // missing; a verb that needs the token still does not get it.
    const auto none = api::wire::capabilities_from(nlohmann::json::object());
    CHECK(!none.advertised && none.permits("refile_v1") && !none.has("halt_v1"));
    // One drift line per distinct value.
    CHECK(api::wire::note_drift("capability", "token_from_next_quarter"));
    CHECK(!api::wire::note_drift("capability", "token_from_next_quarter"));

    const auto keyed = nlohmann::json::parse(
        api::journal::input_command_json("hi", "steer", "local-1", true), nullptr, false);
    CHECK(keyed.value("idempotency_key", "") == "local-1");
    const auto plain = nlohmann::json::parse(
        api::journal::input_command_json("hi", "steer", "local-1", false), nullptr, false);
    CHECK(!plain.contains("idempotency_key") && plain.value("text", "") == "hi");
}

// --- Catalog scale and liveness --------------------------------------------

static api::fleet::Page fleet_page(std::vector<nlohmann::json> rows,
                                   bool more = false) {
    api::fleet::Page p;
    p.sessions = std::move(rows);
    p.total = 99;
    if (more) p.cursor = nlohmann::json{{"after", 1}};
    return p;
}
static nlohmann::json fleet_row(const char* id, long long ms = 1000,
                                const char* title = "t") {
    return nlohmann::json{{"session_id", id},
                          {"title", title},
                          {"last_seq", 3},
                          {"last_event_unix_ms", ms}};
}

static void test_the_catalog_ask_pages_and_passes_the_cursor_back() {
    const auto first = api::fleet::page_ask(5000, std::nullopt, true);
    CHECK(first == nlohmann::json({{"limit", 5000}, {"window", 5000}}));
    const nlohmann::json cursor{{"after", "opaque"}, {"n", 7}};
    const auto next = api::fleet::page_ask(5000, cursor, true);
    CHECK(next["cursor"] == cursor);  // verbatim; its shape is the server's
    CHECK(!next.contains("window"));
    CHECK(!api::fleet::page_ask(5000, std::nullopt, false).contains("window"));
    const auto whole = api::fleet::page_from_reply(
        nlohmann::json{{"type", "fleet"}, {"sessions", nlohmann::json::array()}});
    CHECK(whole && whole->whole_snapshot());
    const auto paged = api::fleet::page_from_reply(nlohmann::json{
        {"sessions", nlohmann::json::array()}, {"total", 4}});
    CHECK(paged && !paged->whole_snapshot());
}

static void test_a_walk_stops_at_every_bound_it_states() {
    // The server closed the cursor: whole, and only then.
    int calls = 0;
    std::vector<std::size_t> sunk;
    auto whole = api::fleet::walk_pages([&](const std::optional<nlohmann::json>&) {
        ++calls;
        // The first page is already gone when the second is asked for:
        // that's the whole point of the sink, and a walk that held its
        // pages would fail here rather than in somebody's RAM.
        if (calls == 2) CHECK(sunk == std::vector<std::size_t>{1});
        return api::Result<api::fleet::Page>::success(
            calls == 1 ? fleet_page({fleet_row("a")}, true)
                       : fleet_page({fleet_row("b")}));
    }, [&](std::vector<nlohmann::json> rows, std::optional<std::int64_t>) { sunk.push_back(rows.size()); });
    CHECK(whole.ok && whole.value.coverage() == api::fleet::Coverage::Whole);
    CHECK(whole.value.received == 2);
    // A cursor that never ends, at the row bound and at the trip bound.
    auto rows = api::fleet::walk_pages(
        [&](const std::optional<nlohmann::json>&) {
            return api::Result<api::fleet::Page>::success(
                fleet_page({fleet_row("a"), fleet_row("b")}, true));
        },
        [](std::vector<nlohmann::json>, std::optional<std::int64_t>) {}, nullptr, false, 5, 1000);
    CHECK(rows.ok && rows.value.stopped_early == api::fleet::WalkStop::RowBound);
    CHECK(rows.value.coverage() == api::fleet::Coverage::Partial);
    auto trips = api::fleet::walk_pages(
        [&](const std::optional<nlohmann::json>&) {
            return api::Result<api::fleet::Page>::success(
                fleet_page({fleet_row("a")}, true));
        },
        [](std::vector<nlohmann::json>, std::optional<std::int64_t>) {}, nullptr, false, 200000, 3);
    CHECK(trips.ok && trips.value.stopped_early == api::fleet::WalkStop::TripBound);
    CHECK(trips.value.pages == 3);
    // An empty page with a cursor would ask the same question forever.
    auto empty = api::fleet::walk_pages([&](const std::optional<nlohmann::json>&) {
        return api::Result<api::fleet::Page>::success(fleet_page({}, true));
    }, [](std::vector<nlohmann::json>, std::optional<std::int64_t>) {});
    CHECK(empty.ok && empty.value.stopped_early == api::fleet::WalkStop::EmptyPage);
    // A failure is the fetch's, passed through rather than half-installed.
    auto failed = api::fleet::walk_pages([&](const std::optional<nlohmann::json>&) {
        return api::Result<api::fleet::Page>::failure("timed out after 90s");
    }, [](std::vector<nlohmann::json>, std::optional<std::int64_t>) {});
    CHECK(!failed.ok && api::fleet::no_reply(failed.error));
    CHECK(!api::fleet::no_reply("server error: nope"));
}

static void test_a_head_walk_catches_up_and_a_duplicate_keeps_its_first_copy() {
    std::unordered_map<std::string, api::fleet::HeldMark> held;
    held["b"] = {api::fleet::row_digest(fleet_row("b")), 1000};
    int calls = 0;
    auto head = api::fleet::walk_pages(
        [&](const std::optional<nlohmann::json>&) {
            ++calls;
            return api::Result<api::fleet::Page>::success(
                calls == 1 ? fleet_page({fleet_row("a")}, true)
                           : fleet_page({fleet_row("b")}, true));
        },
        [](std::vector<nlohmann::json>, std::optional<std::int64_t>) {}, &held, false);
    CHECK(head.ok && head.value.coverage() == api::fleet::Coverage::Head);
    CHECK(calls == 2);
    // Under a live feed the clock answers, since rows differ in some
    // per-minute leaf every poll; without one the fingerprint must match.
    CHECK(api::fleet::holds_unchanged({fleet_row("b", 1000, "renamed")}, held, true));
    CHECK(!api::fleet::holds_unchanged({fleet_row("b", 1000, "renamed")}, held, false));
    CHECK(!api::fleet::holds_unchanged({fleet_row("b", 2000)}, held, true));
    std::vector<nlohmann::json> kept;
    int dup_calls = 0;
    auto folded = api::fleet::walk_pages(
        [&](const std::optional<nlohmann::json>&) {
            ++dup_calls;
            return api::Result<api::fleet::Page>::success(
                dup_calls == 1
                    ? fleet_page({fleet_row("a", 3000, "new")}, true)
                    : fleet_page({fleet_row("a", 1000, "old"), fleet_row("b")}));
        },
        [&](std::vector<nlohmann::json> rows, std::optional<std::int64_t>) {
            for (auto& row : rows) kept.push_back(std::move(row));
        });
    CHECK(folded.ok && kept.size() == 2 && folded.value.duplicates == 1);
    CHECK(kept[0]["title"] == "new");
    // Key order cannot change a fingerprint.
    CHECK(api::fleet::row_digest(nlohmann::json::parse(R"({"a":1,"b":[2,"x"]})")) ==
          api::fleet::row_digest(nlohmann::json::parse(R"({"b":[2,"x"],"a":1})")));
}

static void test_the_breaker_and_the_whole_walk_clock() {
    api::fleet::AskBreaker breaker;
    CHECK(breaker.asks(0));
    breaker.note_no_reply(0);
    CHECK(breaker.asks(0));
    breaker.note_no_reply(10);
    CHECK(!breaker.asks(100));
    CHECK(breaker.asks(611));  // one probe after the hold
    breaker.note_answered();
    CHECK(breaker.asks(612) && breaker.consecutive_no_reply == 0);
    CHECK(api::fleet::whole_walk_vouches(100, 100, false));
    CHECK(!api::fleet::whole_walk_vouches(700, 700, false));
    CHECK(api::fleet::whole_walk_vouches(700, 700, true));   // the feed carries it
    CHECK(!api::fleet::whole_walk_vouches(3601, 0, true));  // wall floor either way
    api::fleet::Presence presence;
    presence.note(true, 0);
    presence.note(false, 100);
    presence.note(true, 500);
    CHECK(presence.seconds(550) == 150);
}

static void test_pushes_coalesce_into_one_batch() {
    api::fleet::DeltaCoalescer pending;
    pending.add({nlohmann::json{{"session_id", "a"},
                                {"tree", {{"root", "a"}}},
                                {"title", "one"}},
                 fleet_row("b")},
                {});
    pending.add({nlohmann::json{{"session_id", "a"}, {"title", "two"}}}, {"b", "c"});
    pending.add({fleet_row("c")}, {});  // removed, then upserted again
    const auto batch = pending.take();
    CHECK(batch.upserts.size() == 2);
    CHECK(batch.upserts[0]["title"] == "two");
    CHECK(batch.upserts[0].contains("tree"));  // omitted, so the held copy stands
    CHECK(batch.removed == std::vector<std::string>{"b"});
    CHECK(pending.empty());
    CHECK(api::fleet::feed_backoff_base(1) == 1);
    CHECK(api::fleet::feed_backoff_base(20) == 60);
}

static void test_a_newer_server_is_left_unknown_rather_than_guessed() {
    std::printf("test_a_newer_server_is_left_unknown_rather_than_guessed\n");
    api::wire::reset_drift_for_test();
    const auto rows = parse_sessions_reply(R"({"type":"sessions","sessions":[
      {"session_id":"new","last_seq":4,"running":false,
       "status":{"state":"hibernating","headline":"asleep in a new way"},
       "resolved_status":{"kind":"outcome"},"last_outcome":{"outcome":"completed"}},
      {"session_id":"live","last_seq":3,"running":true,
       "status":{"state":"hibernating"}},
      {"session_id":"coarse","last_seq":2,"running":false,
       "resolved_status":{"kind":"suspended"}},
      {"session_id":"known","last_seq":1,"running":false,
       "resolved_status":{"kind":"outcome"},"last_outcome":{"outcome":"completed"}}
    ]})");
    CHECK(rows.size() == 4);
    // Not Ready: the new state isn't work waiting for a review. Running is
    // a separate fact this build knows, so it still speaks on its own row.
    CHECK(rows[0].state == api::ThreadState::Unknown && rows[0].tag == api::ThreadTag::None);
    CHECK(rows[1].state == api::ThreadState::Running);
    CHECK(rows[2].state == api::ThreadState::Unknown);
    CHECK(rows[3].state == api::ThreadState::Ready && rows[3].tag == api::ThreadTag::Done);

    const auto out = parse_page_frames(R"({"type":"page","frames":[
      {"seq":1,"event":{"type":"tool_intent","tool":"bash","input":"{}"}},
      {"seq":2,"event":{"type":"tool_result","intent":1,"outcome":
        {"outcome":"partially_cached","content":{"text":"412 matched"}}}},
      {"seq":3,"event":{"type":"block","block":{"kind":"spatial_audio","text":"secret-ish payload"}}},
      {"seq":4,"event":{"type":"block","block":{"kind":"text","text":"the reply"}}},
      {"seq":5,"event":{"type":"run_finished","run":1,"outcome":{"outcome":"handed_off"}}}
    ]})");
    CHECK(out.size() >= 3);
    CHECK(out[0].tool_status == "unknown" && out[0].tool_result == "412 matched");
    bool named = false;
    for (const auto& m : out) {
        named = named || m.subtitle == "block:spatial_audio";
        CHECK(m.text.find("secret-ish") == std::string::npos);
    }
    CHECK(named);

    api::Session queued;
    api::journal::parse_queue(
        R"({"state":{"queue":[{"input":7,"preview":"later","apply":"after_next_input"}]}})",
        queued);
    CHECK(queued.queue.size() == 1 && queued.queue[0].apply == api::Apply::Unknown);
    CHECK(std::string(api::apply_wire(api::Apply::Unknown)).empty());
    CHECK(api::apply_from_wire("") == api::Apply::AfterToolRound);

    // A live increment of an unknown block never joins the reply, while an
    // unattributed one still does.
    api::journal::LiveBlocks blocks;
    (void)classify_live_frame_parsed(nlohmann::json::parse(
        R"({"type":"frame","event":{"type":"block_delta","index":0,"delta":{"delta":"start","kind":{"kind":"spatial_audio"}}}})"), blocks);
    const auto held = classify_live_frame_parsed(nlohmann::json::parse(
        R"({"type":"frame","event":{"type":"block_delta","index":0,"delta":{"delta":"append","text":"not words"}}})"), blocks);
    CHECK(held.kind == LF::Kind::Ignore && held.payload.empty());

    const auto drift = api::wire::drift_entries();
    auto find = [&](const char* axis, const char* value) {
        for (const auto& e : drift)
            if (e.axis == axis && e.value == value) return e.count;
        return std::uint64_t{0};
    };
    CHECK(find("thread_state", "hibernating") == 2);
    CHECK(find("resolved_status", "suspended") == 1);
    CHECK(find("tool_outcome", "partially_cached") == 1);
    CHECK(find("block_kind", "spatial_audio") == 2);
    CHECK(find("queued_apply", "after_next_input") == 1);
    CHECK(std::string(api::wire::drift_consequence("tool_outcome"))
              .find("not called a failure") != std::string::npos);

    // The record is bounded even when a server invents a word per frame.
    api::wire::reset_drift_for_test();
    for (int i = 0; i < 90; ++i)
        api::wire::note_drift("event_type", "invented_" + std::to_string(i));
    CHECK(api::wire::drift_entries().size() == api::wire::kDriftWordsKept);
    CHECK(api::wire::drift_words_not_kept() == 26);
    api::wire::reset_drift_for_test();
}

static void test_stream_budgets_bound_bytes_without_losing_the_catalog() {
    std::printf("test_stream_budgets_bound_bytes_without_losing_the_catalog\n");
    api::stream_budget::reset_for_test();
    // One command reply may be larger than the held budget; commands carry
    // no limit, and even a held feed admits its first frame whole.
    api::stream_budget::HeldBacklog command;
    CHECK(command.admit(64u << 20));
    api::stream_budget::HeldBacklog held{1024};
    CHECK(held.admit(2000));
    CHECK(!held.admit(1) && held.overflowed);
    CHECK(api::stream_budget::snapshot().held_overflows == 1);
    api::stream_budget::HeldBacklog quiet{1024};
    CHECK(quiet.admit(600) && quiet.admit(400));
    quiet.took(600);
    CHECK(quiet.admit(600) && !quiet.overflowed);

    api::fleet::DeltaCoalescer pending;
    pending.add({nlohmann::json{{"session_id", "a"}, {"title", std::string(300000, 'x')}}}, {});
    CHECK(!pending.over_budget());
    pending.add({nlohmann::json{{"session_id", "b"}, {"title", std::string(300000, 'y')}}}, {});
    CHECK(pending.over_budget());
    // Replacing a row gives its old bytes back: the budget counts what's
    // pending, not everything the burst ever carried.
    pending.add({nlohmann::json{{"session_id", "a"}, {"title", "small"}}}, {});
    CHECK(pending.coalesced() == 1 && !pending.over_budget());
    const auto batch = pending.take();
    CHECK(batch.upserts.size() == 2 && pending.pending_bytes() == 0);
}


static void test_a_fleet_row_carries_its_clock_and_its_tree() {
    const auto s = api::journal::summary_from_wire_row(nlohmann::json{
        {"session_id", "a"},
        {"last_seq", 9},
        {"last_activity_unix_ms", 1700000000000LL},
        {"tree",
         {{"root", "a"},
          {"working_descendants", 3},
          {"tree_working", 4},
          {"descendants", {{"parked", 2}}},
          {"parked_wait", "a gate"},
          {"parked_since_unix_ms", 1700000001000LL}}}});
    CHECK(s.updated_at == 1700000000);
    CHECK(s.working_descendants == 3 && s.parked_descendants == 2);
    CHECK(s.parked_wait == "a gate" && s.parked_since_unix_ms == 1700000001000LL);
    // An inconsistent set is unknown rather than half-believed.
    const auto bad = api::journal::summary_from_wire_row(nlohmann::json{
        {"session_id", "a"},
        {"tree", {{"root", "a"}, {"working_descendants", 5}, {"tree_working", 4}}}});
    CHECK(!bad.working_descendants);
    // A parked question is its own fact: the run can still be working
    // around it, and a row with no ask list teaches nothing either way.
    const auto asking = api::journal::summary_from_wire_row(nlohmann::json{
        {"session_id", "q"},
        {"running", true},
        {"status", {{"state", "working"}}},
        {"pending_elicitations", nlohmann::json::array({{{"elicitation", 7}}})}});
    CHECK(asking.asking);
    CHECK(asking.state == api::ThreadState::Running);
    const auto answered = api::journal::summary_from_wire_row(nlohmann::json{
        {"session_id", "q"},
        {"pending_elicitations", nlohmann::json::array()}});
    CHECK(!answered.asking);
}

static void test_the_reconnect_budget_survives_a_success() {
    using api::live::ReconnectGovernor;
    ReconnectGovernor g;
    // The first redials are free: one migration is ordinary.
    CHECK(g.admit(ReconnectGovernor::Cause::Fault, true, 1, 0).wait_secs == 0);
    CHECK(g.admit(ReconnectGovernor::Cause::Fault, true, 1, 1).wait_secs == 0);
    // Then the floor grows even while the attempt count keeps resetting,
    // which is the storm a consecutive-failure ladder cannot see.
    CHECK(g.admit(ReconnectGovernor::Cause::Fault, true, 1, 2).wait_secs == 2);
    CHECK(g.admit(ReconnectGovernor::Cause::Fault, true, 1, 3).wait_secs == 4);
    for (int i = 0; i < 8; ++i) g.admit(ReconnectGovernor::Cause::Fault, true, 1, 4 + i);
    const auto refused = g.admit(ReconnectGovernor::Cause::Fault, true, 1, 20);
    CHECK(refused.give_up && !refused.reason.empty());
    CHECK(!g.admit(ReconnectGovernor::Cause::Fault, true, 1, 200).give_up);
    // A redeploy redials at once and is not charged, inside its allowance.
    ReconnectGovernor moves;
    for (int i = 0; i < 8; ++i) {
        const auto v = moves.admit(ReconnectGovernor::Cause::PlannedMove, true, 1, i);
        CHECK(v.wait_secs == 0 && !v.charged);
    }
    CHECK(moves.admit(ReconnectGovernor::Cause::PlannedMove, true, 1, 9).charged);
    CHECK(api::live::planned_move_code("host_draining"));
    CHECK(api::live::planned_move_code("session_moved"));
    CHECK(api::live::terminal_refusal("access_revoked", ""));
    CHECK(api::live::terminal_refusal(
        "", "journal is missing its session-creation row; retire the journal"));
    CHECK(!api::live::terminal_refusal("", "connection closed"));
}

static void test_a_herd_of_redials_starts_spaced_and_bounded() {
    api::live::RedialPacer pacer;
    double worst = 0;
    int free_dials = 0;
    for (int i = 0; i < 500; ++i) {
        const double wait = pacer.slot(1000, 0.5);
        if (wait == 0) ++free_dials;
        worst = std::max(worst, wait);
    }
    CHECK(free_dials > 0 && free_dials < 20);
    CHECK(worst <= 3.0);  // bounded, not queueing for minutes
    CHECK(pacer.slot(2000, 0) == 0);  // a quiet period owes nothing
}

static void test_the_events_route_shapes_are_the_routes_own() {
    CHECK(api::journal::events_path("a/b", 7, 900) ==
          "/sessions/a%2Fb/events?cursor=7&limit=500");
    const auto page = api::journal::events_page_from_reply(
        nlohmann::json{{"events", nlohmann::json::array()},
                       {"next_cursor", 42},
                       {"has_more", true}},
        7, 500);
    CHECK(page.next_cursor == 42 && page.has_more);  // empty is not done
    const auto lines = api::journal::searchable_lines(
        {nlohmann::json{{"seq", 1},
                        {"event", {{"type", "block"},
                                   {"block", {{"kind", "text"}, {"text", "hello"}}}}}},
         nlohmann::json{{"seq", 2}, {"text", "on the row, not the event"}}});
    CHECK(lines.size() == 1 && lines[0].find("agent") != std::string::npos &&
          lines[0].find("hello") != std::string::npos);
    // A tool line is tagged a tool line: find cannot paint it, so the
    // digest may not flatten it into prose.
    const auto tool_lines = api::journal::searchable_lines(
        {nlohmann::json{{"seq", 3},
                        {"event", {{"type", "tool_result"},
                                   {"outcome", {{"content", {{"text", "zanzibar"}}}}}}}}});
    CHECK(tool_lines.size() == 1 && tool_lines[0].find("tool") != std::string::npos);
}

static void test_what_gets_warmed_and_what_gets_swept() {
    std::vector<api::SessionSummary> rows;
    for (int i = 0; i < 30; ++i) {
        api::SessionSummary s;
        s.id = "s" + std::to_string(i);
        s.last_seq = i;
        s.last_event_unix_ms = 100000 - i * 1000;
        rows.push_back(s);
    }
    const auto newest = api::warm::newest_rows(
        rows, 20, [](const api::SessionSummary& s) { return s.id == "s0"; });
    CHECK(newest.size() == 20 && newest.front().id == "s1");
    std::unordered_map<std::string, api::warm::WarmRecord> warm;
    warm["s1"] = {99, 0};  // warmed through this head already
    const auto queue = api::warm::warm_queue(
        newest, {"s2"}, warm, {}, {{"s3", 0}}, 100, 20);
    CHECK(std::none_of(queue.begin(), queue.end(), [](const auto& s) {
        return s.id == "s1" || s.id == "s2" || s.id == "s3";
    }));
    // An alert retries a failed thread at once.
    CHECK(!api::warm::warm_queue(newest, {}, {}, {}, {}, 100, 3).empty());

    std::vector<api::SessionSummary> children = rows;
    for (auto& c : children) { c.id += "c"; c.parent_id = "s1"; }
    const auto candidates = api::warm::backfill_candidates(
        rows, children, false, 90000, {{"s4", 99}}, {"s5"},
        [](const std::string& id, std::int64_t) { return id == "s6"; });
    CHECK(std::none_of(candidates.begin(), candidates.end(), [](const auto& s) {
        return s.child || s.id == "s4" || s.id == "s5" || s.id == "s6" ||
               s.last_event_unix_ms < 90000;
    }));
    CHECK(api::warm::backfill_candidates(rows, children, true, 0, {}, {},
                                         [](const std::string&, std::int64_t) {
                                             return false;
                                         })
              .size() == 60);
    CHECK(api::warm::backfill_step(true, 1, false) ==
          api::warm::BackfillStep::RemintAndRetry);
    CHECK(api::warm::backfill_step(true, 10, true) ==
          api::warm::BackfillStep::AbandonRound);
    CHECK(api::warm::round_backoff(1) == 30 && api::warm::round_backoff(9) == 300);
    CHECK(api::warm::warm_backoff(0, 1) == 30 && api::warm::warm_backoff(9, 1.2) == 300);
}

static void test_search_says_when_it_did_not_look() {
    api::warm::CoverageState s;
    CHECK(api::warm::coverage_line(s, 0).empty());
    s.running = true; s.done = 3; s.total = 9;
    CHECK(api::warm::coverage_line(s, 0).find("3 of 9") != std::string::npos);
    s.running = false; s.next_attempt = 600; s.last_failure = "the route refused it.";
    const std::string paused = api::warm::coverage_line(s, 0);
    CHECK(paused.find("indexing paused") != std::string::npos);
    CHECK(paused.find("Retrying in 10m") != std::string::npos);
    s.next_attempt.reset(); s.read_nothing = 12;
    CHECK(api::warm::coverage_line(s, 0).find("bug in Hanabi") != std::string::npos);
    s.read_nothing = 0; s.indexed = 4; s.catalog = 707;
    CHECK(api::warm::coverage_line(s, 0).find("4 of 707") != std::string::npos);
    s.indexed = 700;
    CHECK(api::warm::coverage_line(s, 0).empty());
}


static void test_the_server_queue_joins_previews_to_journal_words() {
    api::Session out;
    api::journal::install_paged_transcript(
        R"({"type":"page","frames":[
          {"seq":10,"event":{"type":"user_input","text":"the whole queued message, longer than its preview"}},
          {"seq":11,"event":{"type":"queued_input_edited","input":10,"text":"the edited whole message"}},
          {"seq":12,"event":{"type":"user_input","text":"dropped"}},
          {"seq":13,"event":{"type":"queued_input_dropped","input":12}},
          {"seq":14,"event":{"type":"user_input","text":"delivered long ago"}}
        ]})", out);
    api::journal::parse_queue(
        R"({"state":{"queue":[
          {"input":10,"apply":"end_of_turn","preview":"the edited whol"},
          {"input":20,"apply":"after_tool_round","preview":"preview only"},
          {"input":30,"apply":"after_tool_round","preview":"machine wake","machine_staged":true}
        ]}})", out);
    CHECK(out.queue_known && out.queue.size() == 2);
    CHECK(out.queue[0].full_text && out.queue[0].text == "the edited whole message");
    CHECK(out.queue[0].apply == api::Apply::EndOfTurn);
    CHECK(!out.queue[1].full_text);  // a preview can't seed an edit
    // Queued and dropped rows leave the transcript; an old delivered row
    // with no input_applied in its journal stays.
    CHECK(out.messages.size() == 1 && out.messages[0].text == "delivered long ago");
    CHECK(out.dropped_inputs == std::vector<std::uint64_t>{12});
    const auto catalog = api::journal::parse_skill_catalog(
        R"({"type":"skills","generation":2,"skills":[
          {"kind":"skill","name":"code-review","description":"Review","argument_hint":"<x>"},
          {"kind":"command","name":"ship-check"},
          {"kind":"mystery","name":"nope"}]})");
    CHECK(catalog.size() == 2 && catalog[1].kind == "command");
    CHECK(api::journal::queue_op_command_json(api::QueueOpKind::Remove, 10)
              .find("remove_queued") != std::string::npos);
}

int main() {
    test_the_account_compaction_boundary_is_read_from_synced();
    test_a_table_element_row_shows_its_cells();
    test_a_chart_element_row_carries_its_plot_data();
    std::printf("== test_journal (transport config, encoding, session mapping) ==\n");
    test_percent_encode_escapes_the_colon();
    test_row_clocks_read_activity_then_event_and_run_complete();
    test_models_reply_parses_the_deployment_menu();
    test_attach_greeting_carries_the_wider_token_accounting();
    test_session_options_patch_wire_shape();
    test_create_carries_the_launch_tuning_as_options_llm();
    test_compact_command_and_its_receipts();
    test_hello_access_folds_to_the_reference_read_only_rule();
    test_options_changed_echo_is_the_merged_layer();
    test_hello_state_folds_the_session_tuning();
    test_options_patch_settles_only_on_its_own_postcondition();
    test_patch_awaits_the_boundary_gated_durable_echo();
    test_percent_encode_keeps_unreserved();
    test_percent_encode_escapes_the_rest();
    test_unconfigured_by_default();
    test_configured_needs_all_three();
    test_bad_numbers_keep_the_default();
    test_empty_env_reads_as_unset();
    test_null_title_falls_back_and_does_not_throw();
    test_title_ladder_adopts_server_title();
    test_rows_sort_newest_first_by_seq();
    test_no_timestamp_on_this_wire();
    test_children_fold_into_a_count_and_leave_the_list();
    test_a_childless_row_carries_no_count();
    test_an_orphan_child_is_still_not_a_root_row();
    test_status_bag_drives_attention();
    test_waiting_is_not_blocked();
    test_row_carries_the_server_brakes();
    test_attach_state_carries_the_brakes();
    test_the_row_does_not_carry_paused();
    test_containment_engages_without_the_own_flag();
    test_a_malformed_freeze_still_freezes();
    test_attach_state_carries_the_freeze();
    test_falls_back_to_coarse_status_without_the_bag();
    test_unreadable_input_is_empty_not_a_crash();
    test_workspace_becomes_the_folder();
    test_per_session_scratch_workspace_is_not_a_folder();
    test_user_and_assistant_text_become_messages();
    test_thinking_is_marked_not_presented_as_speech();
    test_tool_result_folds_back_into_its_intent();
    test_failed_tool_reports_failed();
    test_result_for_an_offpage_intent_is_dropped();
    test_tool_use_block_does_not_double_the_row();
    test_a_read_intent_headlines_its_file();
    test_known_bookkeeping_events_fold_as_nothing();
    test_an_unknown_event_draws_a_row_naming_its_tag();
    test_progress_and_harness_config_events_fold_as_nothing();
    test_an_unknown_tag_reaches_the_row_bounded_and_clean();
    test_bad_page_input_is_empty_not_a_crash();
    test_accumulated_text_becomes_an_increment();
    test_a_new_block_is_emitted_whole_not_diffed();
    test_live_text_and_thinking_are_told_apart();
    test_live_tool_call_and_finish();
    test_a_compaction_marker_is_a_divider_not_a_message();
    test_a_fork_boundary_keeps_only_the_tag_this_repo_can_prove();
    test_a_shown_artifact_is_a_row_with_its_file_and_size();
    test_the_artifact_fetch_keeps_a_capped_prefix_and_stops();
    test_a_refused_artifact_credential_is_dropped_and_retried_once();
    test_a_hidden_artifact_keeps_its_row_marked_and_a_stale_hide_is_ignored();
    test_an_artifact_registration_is_bookkeeping_not_a_row();
    test_declared_tool_calls_that_did_not_run_are_counted_on_the_run_terminal();
    test_a_delivered_input_is_labelled_by_its_source_kind();
    test_a_detached_session_ends_the_connection();
    test_a_packed_catalog_row_keeps_every_fact();
    test_control_modes_keep_absence_away_from_standard();
    test_bookkeeping_draws_nothing_and_dropped_facts_stay_named();
    test_capabilities_name_the_whole_vocabulary_and_gate_the_verbs();
    test_the_parser_keeps_thinking_tags_in_the_stored_text();
    test_a_compaction_round_is_reported_while_it_runs();
    test_retract_and_tool_use_show_nothing();
    test_unknown_live_frames_are_ignored_not_fatal();
    test_block_delta_append_is_a_true_increment();
    test_every_event_class_gets_a_row();
    test_the_new_notice_kinds_each_get_a_row();
    test_a_spawn_row_learns_its_title_and_its_outcome();
    test_an_outbound_message_carries_its_receipt();
    test_a_live_turn_is_only_what_the_agent_said();
    test_an_unattributed_increment_is_still_shown();
    test_block_indices_restart_with_each_model_call();
    test_the_parsed_frame_overload_is_what_the_socket_uses();
    test_settled_block_does_not_reprint_streamed_text();
    test_attach_greeting_carries_budget_and_occupancy();
    test_stale_occupancy_is_reported_not_swallowed();
    test_no_tokens_bag_means_no_meter();
    test_occupancy_without_a_budget_still_counts();
    test_unreadable_greeting_is_empty_not_a_crash();
    test_rename_echo_folds_into_the_title();
    test_only_a_rename_frame_touches_the_title();
    test_fork_wire_contract_and_child_catalog();
    test_attachment_message_contract();
    test_an_unreadable_file_does_not_hold_the_message();
    test_attachment_staging_limits();
    test_attachment_response_contract();
    test_user_input_attachment_handles_are_preserved();
    test_backward_paging_never_rewinds_the_live_plan();
    test_the_watermark_drops_a_late_frame();
    test_the_watermark_outlives_the_turn();
    test_a_null_elicitation_row_does_not_kill_the_turn();
    test_the_serving_model_is_read_off_the_attach();
    test_a_fallback_frame_names_the_model_now_answering();
    test_the_node_roster_and_the_create_node_clause();
    test_a_confinement_change_is_a_silent_wire_event();
    test_a_voice_turn_is_an_unsupported_row_that_carries_none_of_its_payload();
    test_an_element_emit_is_one_row_at_its_seq_not_an_unknown_event();
    test_a_page_folds_every_revision_of_an_instance_into_one_row();
    test_a_malformed_element_frame_is_the_degraded_row_at_its_seq();
    test_the_attach_seed_folds_into_the_page_and_moves_a_windowed_anchor();
    test_the_elements_capability_is_recorded_and_changes_nothing();
    test_the_catalog_ask_pages_and_passes_the_cursor_back();
    test_a_walk_stops_at_every_bound_it_states();
    test_a_head_walk_catches_up_and_a_duplicate_keeps_its_first_copy();
    test_the_breaker_and_the_whole_walk_clock();
    test_pushes_coalesce_into_one_batch();
    test_a_newer_server_is_left_unknown_rather_than_guessed();
    test_stream_budgets_bound_bytes_without_losing_the_catalog();
    test_a_fleet_row_carries_its_clock_and_its_tree();
    test_the_reconnect_budget_survives_a_success();
    test_a_herd_of_redials_starts_spaced_and_bounded();
    test_the_events_route_shapes_are_the_routes_own();
    test_what_gets_warmed_and_what_gets_swept();
    test_search_says_when_it_did_not_look();
    test_the_server_queue_joins_previews_to_journal_words();
    if (g_failures == 0) std::printf("OK\n");
    else std::printf("%d FAILURES\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
