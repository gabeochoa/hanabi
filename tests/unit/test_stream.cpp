// Unit tests for streaming replies (Phase STREAM). Two surfaces, both PURE —
// NO graphics, NO network, NO timers:
//
//   1. MockClient streaming: a synthetic reply is split into ordered chunks
//      that reassemble EXACTLY into the one-shot reply, delivered both via the
//      sink (send_message_streaming) and via prepare_stream. Proves the bubble fills
//      across MULTIPLE ticks and the final message is assembled correctly,
//      deterministically, and asserts NO company name leaks into the reply.
//
//   2. The pure SSE parser (parse_sse_chunk): fixture "data: {json}" text —
//      including a frame SPLIT across two network reads (carry) and the generic
//      event kinds from docs/api-parity.md — drives the sink correctly and
//      reports done.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "../../src/api/http_client.h"
#include "../../src/api/mock_client.h"
#include "../../src/ecs/transcript_reconcile.h"
#include "../../src/ecs/stream_queue.h"
#include <thread>
#include "../../vendor/nlohmann/json.hpp"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

static bool has_company_name(const std::string& t) {
    // Parent-company-identifying tokens that must never appear in content we
    // ship. a company build tool that has leaked into mock tool rows
    // twice — keep it here so any recurrence fails a test, not a manual scan.
    static const std::string words[] = {"Me" "ta", "Face" "book", "internal" "fb",
                                        "fs" "source", "Insta" "gram", "bu" "ck test",
                                        "Phab" "ricator"};
    for (const std::string& w : words)
        if (t.find(w) != std::string::npos) return true;
    return false;
}

// --- The mock advertises streaming support. --------------------------------
static void test_mock_supports_stream() {
    std::printf("test_mock_supports_stream\n");
    api::MockClient m;
    CHECK(m.supports_stream());
}

// --- send_message_streaming: sink receives Thinking, N deltas, Done; the
//     concatenated deltas EXACTLY equal the final message text. --------------
static void test_stream_sink_reassembles() {
    std::printf("test_stream_sink_reassembles\n");
    api::MockClient m;
    const std::string id = m.create_session("draft release notes").value;

    std::string assembled;
    int deltas = 0;
    bool sawThinking = false;
    bool sawDone = false;
    api::Message finalMsg;
    api::StreamSink sink;
    sink.on_delta = [&](const std::string& d) { assembled += d; ++deltas; };
    sink.on_event = [&](const api::StreamEvent& e) {
        if (e.kind == api::StreamEventKind::Thinking) sawThinking = true;
    };
    sink.on_done = [&](const api::Message& mm) { finalMsg = mm; sawDone = true; };
    sink.on_error = [&](const std::string&) { CHECK(false); };

    m.send_message_streaming(id, "hi there friend", sink);

    CHECK(sawThinking);
    CHECK(sawDone);
    CHECK(deltas >= 2);                 // arrived in multiple pieces.
    CHECK(!finalMsg.text.empty());
    CHECK(finalMsg.role == api::Role::Assistant);
    CHECK(assembled == finalMsg.text);  // pieces reassemble exactly.
    CHECK(!has_company_name(finalMsg.text));
    CHECK(!has_company_name(assembled));
}

// --- prepare_stream + a per-frame drain (the LOADER's idiom): the buffer must
//     grow over MULTIPLE ticks and finish equal to the full reply. -----------
static void test_stream_drains_across_ticks() {
    std::printf("test_stream_drains_across_ticks\n");
    api::MockClient m;
    const std::string id = m.create_session("investigate the flaky test").value;

    auto plan = m.prepare_stream(id, "why is it flaky");
    CHECK(plan.ok);
    CHECK(plan.chunks.size() >= 2);     // splittable into multiple ticks.
    CHECK(!has_company_name(plan.final.text));

    // Reassembling the plan's chunks reproduces the final text exactly.
    std::string cat;
    for (const auto& c : plan.chunks) cat += c;
    CHECK(cat == plan.final.text);

    // Simulate the loader draining 2 chunks/frame; record buffer length after
    // each tick to prove it grows incrementally over MORE THAN ONE tick.
    constexpr size_t kPerFrame = 2;
    std::string buffer;
    std::vector<size_t> lengths;
    size_t cursor = 0;
    int ticks = 0;
    while (cursor < plan.chunks.size()) {
        for (size_t k = 0; k < kPerFrame && cursor < plan.chunks.size(); ++k)
            buffer += plan.chunks[cursor++];
        lengths.push_back(buffer.size());
        ++ticks;
    }
    CHECK(ticks >= 2);                          // fills over multiple frames.
    // Strictly increasing buffer length across ticks (visible growth).
    for (size_t i = 1; i < lengths.size(); ++i) CHECK(lengths[i] > lengths[i - 1]);
    CHECK(buffer == plan.final.text);           // fully assembled at the end.

    // The turn was appended to the transcript: User + Assistant.
    auto g = m.get_session(id);
    CHECK(g.ok);
    CHECK(g.value.messages.size() >= 3);        // kickoff user + user + reply.
    CHECK(g.value.messages.back().role == api::Role::Assistant);
    CHECK(g.value.messages.back().text == plan.final.text);
}

// --- Determinism: same prompt -> identical chunks + final, every time. ------
// --- a prompt that begins "compact" runs a compaction round before the reply:
//     Compacting (anchor + reading), then Compacted (the summary), then the
//     reply's chunks; and the session's transcript carries the marker between
//     the echo and the reply, where a re-read would find it. -----------------
static void test_stream_compaction_round_precedes_the_reply() {
    std::printf("test_stream_compaction_round_precedes_the_reply\n");
    setenv("HANABI_MOCK_COMPACT_HOLD_MS", "0", 1);  // no real-time hold in a test
    api::MockClient m;
    const std::string id = m.create_session("fold the thread").value;

    std::vector<std::string> order;
    std::string running, summary;
    api::StreamSink sink;
    sink.on_delta = [&](const std::string&) {
        if (order.empty() || order.back() != "delta") order.push_back("delta");
    };
    sink.on_event = [&](const api::StreamEvent& e) {
        if (e.kind == api::StreamEventKind::Compacting) {
            order.push_back("compacting");
            running = e.payload;
        }
        if (e.kind == api::StreamEventKind::Compacted) {
            order.push_back("compacted");
            summary = e.payload;
        }
    };
    sink.on_done = [&](const api::Message&) { order.push_back("done"); };

    m.send_message_streaming(id, "Compact the context now", sink);
    CHECK(order.size() == 4);
    CHECK(order.size() == 4 && order[0] == "compacting" &&
          order[1] == "compacted" && order[2] == "delta" && order[3] == "done");
    CHECK(running.find("\"output_tokens\":9900") != std::string::npos);
    CHECK(running.find("\"started_at_unix_ms\":") != std::string::npos);
    // The marker payload is {"id","summary"}: the id names the row the
    // session now holds, the summary is its text.
    std::string markerId, markerText;
    {
        const auto p = nlohmann::json::parse(summary, nullptr, false);
        CHECK(p.is_object());
        markerId = p.value("id", std::string());
        markerText = p.value("summary", std::string());
    }
    CHECK(!markerId.empty());
    CHECK(markerText.find("folded into this summary") != std::string::npos);

    const auto s = m.get_session(id);
    CHECK(s.ok);
    const auto& msgs = s.value.messages;
    // ... the seed row(s), then echo, marker, reply.
    CHECK(msgs.size() >= 3);
    if (msgs.size() >= 3) {
        const auto& marker = msgs[msgs.size() - 2];
        CHECK(marker.kind == api::EventKind::Compaction);
        CHECK(marker.text == markerText);
        CHECK(marker.id == markerId);
        CHECK(msgs[msgs.size() - 3].role == api::Role::User);
        CHECK(msgs.back().role == api::Role::Assistant);
    }

    // THE REFETCH CONTROL. What the loader lands after the drain, then what a
    // re-open hands back through land_refetch -> reconcile_transcript, twice.
    // With the id carried the marker is found in place and the divider stands
    // once; with the id dropped (the first cut of this feature) the server's
    // copy is appended at the tail and it stands twice.
    const auto count_markers = [](const std::vector<api::Message>& v) {
        std::size_t n = 0;
        for (const auto& mm : v) if (mm.kind == api::EventKind::Compaction) ++n;
        return n;
    };
    const auto landed_after_drain = [&](const std::string& idForMarker) {
        std::vector<api::Message> v(msgs.begin(), msgs.end() - 3);  // before the turn
        api::Message echo = msgs[msgs.size() - 3];
        api::Message marker;
        marker.id = idForMarker;
        marker.role = api::Role::System;
        marker.kind = api::EventKind::Compaction;
        marker.text = markerText;
        api::Message reply = msgs.back();
        v.push_back(echo); v.push_back(marker); v.push_back(reply);
        return v;
    };
    {
        std::vector<api::Message> mine = landed_after_drain(markerId);
        for (int pass = 0; pass < 2; ++pass) {
            const auto out = ecs::model::reconcile_transcript(
                mine, m.get_session(id).value.messages);
            CHECK(out.kind != ecs::model::ReconcileOutcome::Kind::Appended);
            CHECK(count_markers(mine) == 1);
        }
    }
    {
        std::vector<api::Message> dropped = landed_after_drain("");
        const auto out = ecs::model::reconcile_transcript(
            dropped, m.get_session(id).value.messages);
        // The defect the id prevents, held as a negative control so the
        // reconcile's own behaviour is on record.
        CHECK(out.kind == ecs::model::ReconcileOutcome::Kind::Appended);
        CHECK(count_markers(dropped) == 2);
    }

    // An ordinary prompt runs no round.
    order.clear();
    m.send_message_streaming(id, "and now something else", sink);
    CHECK(order.size() == 2 && order[0] == "delta" && order[1] == "done");
}

static void test_stream_is_deterministic() {
    std::printf("test_stream_is_deterministic\n");
    api::MockClient a, b;
    auto pa = a.prepare_stream(a.create_session("x").value, "same prompt");
    auto pb = b.prepare_stream(b.create_session("x").value, "same prompt");
    CHECK(pa.ok && pb.ok);
    CHECK(pa.final.text == pb.final.text);
    CHECK(pa.chunks == pb.chunks);
}

// --- prepare_stream on an unknown session fails cleanly (no mutation). ------
static void test_stream_unknown_session() {
    std::printf("test_stream_unknown_session\n");
    api::MockClient m;
    auto plan = m.prepare_stream("nope-nonexistent", "hi");
    CHECK(!plan.ok);
    CHECK(!plan.error.empty());
    CHECK(plan.chunks.empty());
}

// ---------------- Pure SSE parser (http adapter's config seam) --------------

// Basic: three text frames + a done frame, single chunk -> deltas reassemble,
// done reported. Uses the generic default field names / type values.
static void test_sse_parser_basic() {
    std::printf("test_sse_parser_basic\n");
    api::Config cfg;  // generic defaults (type/text/done...).
    std::string assembled_seen;
    bool doneEvent = false;
    api::StreamSink sink;
    sink.on_delta = [&](const std::string& d) { assembled_seen += d; };
    sink.on_event = [&](const api::StreamEvent& e) {
        if (e.kind == api::StreamEventKind::Done) doneEvent = true;
    };

    const std::string sse =
        "data: {\"type\":\"text\",\"text\":\"Hello \"}\n\n"
        "data: {\"type\":\"text\",\"text\":\"world\"}\n\n"
        "data: {\"type\":\"done\"}\n\n";

    std::string carry, assembled;
    bool done = api::parse_sse_chunk(sse, cfg, sink, carry, assembled);
    CHECK(done);
    CHECK(doneEvent);
    CHECK(assembled == "Hello world");
    CHECK(assembled_seen == "Hello world");
    CHECK(carry.empty());
}

// A frame SPLIT across two network reads must be buffered in `carry` and only
// parsed once complete — no partial/garbled delta.
static void test_sse_parser_split_frame() {
    std::printf("test_sse_parser_split_frame\n");
    api::Config cfg;
    std::string seen;
    api::StreamSink sink;
    sink.on_delta = [&](const std::string& d) { seen += d; };

    std::string carry, assembled;
    // First read ends mid-frame (no terminating blank line yet).
    bool d1 = api::parse_sse_chunk("data: {\"type\":\"text\",\"tex", cfg, sink,
                                   carry, assembled);
    CHECK(!d1);
    CHECK(seen.empty());        // nothing emitted from a partial frame.
    // Second read completes the frame + adds a done frame.
    bool d2 = api::parse_sse_chunk("t\":\"joined\"}\n\ndata: {\"type\":\"done\"}\n\n",
                                   cfg, sink, carry, assembled);
    CHECK(d2);
    CHECK(seen == "joined");
    CHECK(assembled == "joined");
}

// Thinking / tool_call / title_update map to on_event with the right kind, and
// custom (config-mapped) field names / type values are honored — proving the
// parser is config-driven, not hardcoded.
static void test_sse_parser_events_and_custom_fields() {
    std::printf("test_sse_parser_events_and_custom_fields\n");
    api::Config cfg;
    cfg.field_event_type = "kind";     // custom mapping.
    cfg.field_event_text = "delta";
    cfg.field_event_title = "heading";
    cfg.event_type_text = "chunk";
    cfg.event_type_thinking = "reasoning";
    cfg.event_type_tool_call = "tool";
    cfg.event_type_title_update = "rename";
    cfg.event_type_done = "end";

    std::vector<api::StreamEventKind> kinds;
    std::string title, toolLabel, text;
    api::StreamSink sink;
    sink.on_delta = [&](const std::string& d) { text += d; };
    sink.on_event = [&](const api::StreamEvent& e) {
        kinds.push_back(e.kind);
        if (e.kind == api::StreamEventKind::TitleUpdate) title = e.payload;
        if (e.kind == api::StreamEventKind::ToolCall) toolLabel = e.payload;
    };

    const std::string sse =
        "data: {\"kind\":\"reasoning\"}\n\n"
        "data: {\"kind\":\"tool\",\"delta\":\"running search\"}\n\n"
        "data: {\"kind\":\"chunk\",\"delta\":\"partial\"}\n\n"
        "data: {\"kind\":\"rename\",\"heading\":\"New Title\"}\n\n"
        "data: {\"kind\":\"end\"}\n\n";

    std::string carry, assembled;
    bool done = api::parse_sse_chunk(sse, cfg, sink, carry, assembled);
    CHECK(done);
    CHECK(text == "partial");
    CHECK(title == "New Title");
    CHECK(toolLabel == "running search");
    bool sawThinking = false, sawTool = false, sawTitle = false, sawDone = false;
    for (auto k : kinds) {
        if (k == api::StreamEventKind::Thinking) sawThinking = true;
        if (k == api::StreamEventKind::ToolCall) sawTool = true;
        if (k == api::StreamEventKind::TitleUpdate) sawTitle = true;
        if (k == api::StreamEventKind::Done) sawDone = true;
    }
    CHECK(sawThinking && sawTool && sawTitle && sawDone);
}

// A malformed / unknown-type frame is skipped without breaking the stream.
static void test_sse_parser_tolerates_garbage() {
    std::printf("test_sse_parser_tolerates_garbage\n");
    api::Config cfg;
    std::string seen;
    api::StreamSink sink;
    sink.on_delta = [&](const std::string& d) { seen += d; };

    const std::string sse =
        "data: not-json\n\n"
        ": a comment line\n\n"
        "data: {\"type\":\"mystery_future_kind\"}\n\n"
        "data: {\"type\":\"text\",\"text\":\"ok\"}\n\n"
        "data: {\"type\":\"done\"}\n\n";
    std::string carry, assembled;
    bool done = api::parse_sse_chunk(sse, cfg, sink, carry, assembled);
    CHECK(done);
    CHECK(seen == "ok");
}

// --- The accepted input names the user row, so the refetch a finished
//     stream owes finds the bubble on screen instead of appending the
//     server's copy under it. The mock used to accept a made-up count
//     beside a "t2-u4" row; every sent message stood twice. --------------
static void test_stream_accepted_input_survives_the_refetch() {
    std::printf("test_stream_accepted_input_survives_the_refetch\n");
    api::MockClient m;
    const std::string id = m.create_session("refetch the turn").value;
    auto before = m.get_session(id).value.messages;
    std::uint64_t accepted = 0;
    api::Message finalMsg;
    api::StreamSink sink;
    sink.on_accepted = [&](std::uint64_t input) { accepted = input; };
    sink.on_done = [&](const api::Message& mm) { finalMsg = mm; };
    api::OutgoingMessage message;
    message.text = "review the image and report";
    m.send_message_streaming(id, message, sink);
    CHECK(accepted != 0);
    // What the loader lands: the echo under the accepted id, then the reply.
    api::Message echo;
    echo.id = std::to_string(accepted);
    echo.role = api::Role::User;
    echo.text = message.text;
    before.push_back(echo);
    before.push_back(finalMsg);
    const std::size_t landed = before.size();
    const auto out = ecs::model::reconcile_transcript(
        before, m.get_session(id).value.messages);
    CHECK(out.kind != ecs::model::ReconcileOutcome::Kind::Appended);
    CHECK(before.size() == landed);
}

// --- HttpClient streams the loader's overload: an OutgoingMessage rides the
//     SSE path, not the synchronous fallback. -------------------------------
// The loader always sends an OutgoingMessage, so without the override the
// base-class sync fallback runs and an http endpoint never streams. Proved
// without a network: a client with a stream path but no chat path, pointed
// at a port nothing listens on, must fail in the SSE transport ("stream
// request failed"); the sync fallback would fail earlier with "not
// configured for sending". On the pre-fix bytes this fails — the base
// overload ran the sync path instead.
static void test_http_streaming_outgoing_rides_sse() {
    std::printf("test_http_streaming_outgoing_rides_sse\n");
    api::Config c;
    c.base_url = "http://127.0.0.1:9";  // nothing listens: refused, fast.
    c.chat_path = "";                   // sync send NOT ready.
    c.stream_path = "/stream";          // SSE streaming ready.
    api::HttpClient h(c);
    CHECK(h.supports_stream());
    CHECK(!h.supports_send());
    api::Client& viaBase = h;  // the loader's call shape (hides nothing).

    api::OutgoingMessage m;
    m.text = "hi";
    std::string err;
    api::StreamSink sink;
    sink.on_error = [&](const std::string& e) { err = e; };
    sink.on_failure = [&](const api::SendFailure& f) { err = f.message; };
    viaBase.send_message_streaming("s1", m, sink);
    CHECK(!err.empty());
    CHECK(err.find("stream request failed") != std::string::npos);
}

// --- The Outgoing streaming overload refuses files like the contract says.
//     The HTTP contract carries no attachments, so text is everything it
//     allows; a message with files is refused before any network, never sent
//     stripped. (Passes on the pre-fix bytes too — the base refused as well;
//     it locks the contract, not the dispatch.)
static void test_http_streaming_outgoing_refuses_attachments() {
    std::printf("test_http_streaming_outgoing_refuses_attachments\n");
    api::Config c;
    c.base_url = "http://127.0.0.1:9";
    c.stream_path = "/stream";
    api::HttpClient h(c);
    api::Client& viaBase = h;  // the loader's call shape (hides nothing).

    api::OutgoingMessage m;
    m.text = "see attached";
    m.attachments.push_back(api::Attachment{});
    std::string err;
    api::StreamSink sink;
    sink.on_error = [&](const std::string& e) { err = e; };
    sink.on_failure = [&](const api::SendFailure& f) { err = f.message; };
    viaBase.send_message_streaming("s1", m, sink);
    CHECK(err.find("attachments") != std::string::npos);
}

// --- An interrupt through the streaming overload rides the synchronous
//     steer path, exactly as the base overload does (the SSE stream is for
//     fresh turns only). No steer path here, so steering reports it is
//     unconfigured — the point is the overload routes to steer, not SSE.
static void test_http_streaming_outgoing_interrupt_steers() {
    std::printf("test_http_streaming_outgoing_interrupt_steers\n");
    api::Config c;
    c.base_url = "http://127.0.0.1:9";
    c.chat_path = "";
    c.stream_path = "/stream";
    api::HttpClient h(c);
    CHECK(!h.supports_steer());
    api::Client& viaBase = h;  // the loader's call shape (hides nothing).

    api::OutgoingMessage m;
    m.text = "stop that";
    m.apply = api::Apply::Interrupt;
    std::string err;
    api::StreamSink sink;
    sink.on_error = [&](const std::string& e) { err = e; };
    sink.on_failure = [&](const api::SendFailure& f) { err = f.message; };
    viaBase.send_message_streaming("s1", m, sink);
    CHECK(err.find("steering") != std::string::npos);
}

// --- The queue between the worker and the frame. ---------------------------
// Its absence was the whole defect: deltas lived in a vector only the
// future could hand back, so the frame could not see a reply until the turn
// had finished. Order has to survive the thread hop, activity has to keep
// its place among the words, and a demo cap has to stop at a text delta
// without swallowing the thinking row in front of it.
static void test_stream_queue_carries_a_turn_in_order() {
    std::printf("test_stream_queue_carries_a_turn_in_order\n");
    using ecs::model::StreamItem;
    using Kind = StreamItem::Kind;
    ecs::model::StreamQueue queue;
    std::thread worker([&] {
        queue.push({Kind::Thinking, "", "", 0});
        queue.push({Kind::ToolCall, "bash", "", 0});
        queue.push({Kind::Text, "The ", "", 0});
        queue.push({Kind::Text, "total ", "", 0});
        queue.push({Kind::Accepted, "", "", 42});
        queue.push({Kind::Text, "matches.", "", 0});
    });
    worker.join();
    CHECK(queue.pending() == 6);

    // A cap of zero still lets the activity through: that is what a thinking
    // capture photographs.
    const auto held = queue.take(0);
    CHECK(held.size() == 2);
    CHECK(held.size() == 2 && held[0].kind == Kind::Thinking &&
          held[1].kind == Kind::ToolCall && held[1].text == "bash");
    CHECK(queue.pending() == 4);

    const auto capped = queue.take(2);
    // Two neighbouring deltas coalesce into the one update the loader was
    // going to make, and the acceptance behind them keeps its place.
    CHECK(capped.size() == 2);
    CHECK(capped.size() == 2 && capped[0].text == "The total " &&
          capped[0].deltas == 2 && capped[1].kind == Kind::Accepted &&
          capped[1].input == 42);
    const auto rest = queue.take(100);
    CHECK(rest.size() == 1 && rest[0].text == "matches.");
    CHECK(queue.pending() == 0);
    CHECK(queue.take(100).empty());
}


static void test_a_reply_backlog_spreads_over_frames_and_loses_nothing() {
    std::printf("test_a_reply_backlog_spreads_over_frames_and_loses_nothing\n");
    using ecs::model::StreamItem;
    using Kind = StreamItem::Kind;
    api::stream_budget::reset_for_test();
    ecs::model::StreamQueue queue;
    std::string want;
    for (int i = 0; i < 40; ++i) {
        std::string text(100, static_cast<char>('a' + i % 26));
        want += text;
        queue.push({Kind::Text, text, "", 0});
        if (i == 19) queue.push({Kind::ToolCall, "bash", "", 0});
    }
    CHECK(queue.queued_bytes() == 4000);
    std::string got;
    int drains = 0;
    bool saw_tool = false;
    while (queue.pending() != 0) {
        const auto frame = queue.take(100000, 1000);
        CHECK(!frame.empty());
        ++drains;
        for (const auto& item : frame) {
            if (item.kind == Kind::Text) got += item.text;
            saw_tool = saw_tool || item.kind == Kind::ToolCall;
        }
        if (drains > 20) break;
    }
    CHECK(drains >= 4);
    CHECK(got == want && saw_tool && queue.queued_bytes() == 0);
    const auto stats = api::stream_budget::snapshot();
    CHECK(stats.reply_peak_bytes == 4000);
    CHECK(stats.reply_budgeted_drains >= 3);
    CHECK(stats.reply_deltas_coalesced > 0);

    // One delta larger than the whole budget still arrives whole. Splitting
    // it could cut a character; refusing it would wedge the reply.
    queue.push({Kind::Text, std::string(5000, 'z'), "", 0});
    const auto huge = queue.take(10, 1000);
    CHECK(huge.size() == 1 && huge[0].text.size() == 5000);
}


int main() {
    std::printf("=== test_stream ===\n");
    test_mock_supports_stream();
    test_stream_queue_carries_a_turn_in_order();
    test_a_reply_backlog_spreads_over_frames_and_loses_nothing();
    test_stream_sink_reassembles();
    test_stream_drains_across_ticks();
    test_stream_compaction_round_precedes_the_reply();
    test_stream_is_deterministic();
    test_stream_unknown_session();
    test_stream_accepted_input_survives_the_refetch();
    test_http_streaming_outgoing_rides_sse();
    test_http_streaming_outgoing_refuses_attachments();
    test_http_streaming_outgoing_interrupt_steers();
    test_sse_parser_basic();
    test_sse_parser_split_frame();
    test_sse_parser_events_and_custom_fields();
    test_sse_parser_tolerates_garbage();
    if (g_failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", g_failures);
    return 1;
}
