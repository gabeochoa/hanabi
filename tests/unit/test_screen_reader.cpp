// What a screen reader hears, at each level (src/util/screen_reader.h).
//
// The cases that matter aren't the happy ones. A transcript doesn't grow
// at the end -- history pages in at the top and a refetch inserts tool
// rows behind the reply -- so most of this holds the tracker to telling
// those apart. Reasoning gets its own checks because "never" is the kind
// of promise a refactor breaks quietly.
#include <cstdio>
#include <string>
#include <vector>

#include "../../src/util/screen_reader.h"

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

namespace sr = hanabi::screen_reader;
using sr::Level;
using sr::Row;
using sr::RowKind;
using sr::Status;
using sr::ToolState;

static Row row(const char* id, RowKind kind, const char* text = "",
               const char* label = "", ToolState tool = ToolState::None) {
    Row r;
    r.id = id;
    r.kind = kind;
    r.text = text;
    r.label = label;
    r.tool = tool;
    return r;
}

static std::string joined(const std::vector<std::string>& said) {
    std::string out;
    for (const std::string& s : said) {
        if (!out.empty()) out += " | ";
        out += s;
    }
    return out;
}

static void status_levels_and_silences() {
    std::printf("status_levels_and_silences\n");
    sr::ThreadFacts open;
    open.title = "Ledger check";
    open.open = true;
    CHECK(sr::status_announcement(Status::Idle, Status::Working, open,
                                  Level::Status) ==
          "A run is working in Ledger check.");
    // A live run that lands idle finished, tag or no tag.
    CHECK(sr::status_announcement(Status::Working, Status::Idle, open,
                                  Level::Status) ==
          "A run finished in Ledger check.");
    CHECK(!sr::status_announcement(Status::Finished, Status::Idle, open,
                                   Level::Status));
    CHECK(!sr::status_announcement(Status::Idle, Status::Working, open,
                                   Level::Off));
    CHECK(sr::status_announcement(Status::Working, Status::Approval, open,
                                  Level::Status) ==
          "An approval is waiting on you in Ledger check.");

    sr::ThreadFacts background;
    background.title = "Nightly export";
    background.muted = true;
    CHECK(!sr::status_announcement(Status::Working, Status::Finished,
                                   background, Level::Everything));
    // Muting silences banners, not the conversation in front of you.
    background.open = true;
    CHECK(sr::status_announcement(Status::Working, Status::Finished, background,
                                  Level::Status));
    background = sr::ThreadFacts{};
    background.title = "Probe";
    background.child = true;
    CHECK(!sr::status_announcement(Status::Working, Status::Finished,
                                   background, Level::Messages));
    CHECK(sr::status_announcement(Status::Working, Status::Finished, background,
                                  Level::Everything));
    background.child = false;
    background.routine_automation = true;
    CHECK(!sr::status_announcement(Status::Working, Status::Finished,
                                   background, Level::Everything));
    // A routine automation that blocks still speaks.
    CHECK(sr::status_announcement(Status::Working, Status::Blocked, background,
                                  Level::Status));
    background.sensitive = true;
    CHECK(sr::status_announcement(Status::Working, Status::Blocked, background,
                                  Level::Status) == "A run is blocked.");
}

static void the_window_title_leads_with_status() {
    std::printf("the_window_title_leads_with_status\n");
    CHECK(sr::window_title(Status::Working, "Ledger check", "Hanabi") ==
          "Working \xe2\x80\x94 Ledger check \xe2\x80\x94 Hanabi");
    CHECK(sr::window_title(Status::Waiting, "Ledger check", "Hanabi") ==
          "Waiting on you \xe2\x80\x94 Ledger check \xe2\x80\x94 Hanabi");
    CHECK(sr::window_title(Status::Working, "Secret plan", "Hanabi", true) ==
          "Working \xe2\x80\x94 Sensitive thread \xe2\x80\x94 Hanabi");
    CHECK(sr::window_title(Status::Idle, "", "Hanabi") ==
          "Idle \xe2\x80\x94 Untitled thread \xe2\x80\x94 Hanabi");
}

static void a_reply_is_named_not_read_out() {
    std::printf("a_reply_is_named_not_read_out\n");
    const std::string opening = sr::opening_words(
        "## Ledger check\n\nThe **settlement total** matches, and "
        "[the full report](https://example.com/ledger) names every row.\n\n"
        "| Check | Count |\n| --- | --- |\n| sites | 3 |\n");
    CHECK(opening == "Ledger check The settlement total matches, and the full report names every row.");
    CHECK(sr::opening_words("The **total** matches [the report](https://x.test). "
                            "Nothing else needs you.") ==
          "The total matches the report. Nothing else needs you.");
    // A fence doesn't open a reply, and a long one cuts on a word.
    CHECK(sr::opening_words("```python\nsecret = 1\n```\n\nThe helper caps at "
                            "five seconds.") == "The helper caps at five seconds.");
    const std::string cut =
        sr::opening_words(std::string(40, 'a') + " " + std::string(40, 'b'), 50);
    CHECK(cut.size() < 50);
    CHECK(cut.ends_with("\xe2\x80\xa6"));
}

static std::vector<Row> opening() {
    return {row("1", RowKind::Ignored, "reconcile the ledger"),
            row("2", RowKind::Reply, "Two accounts don't match.")};
}

static void opening_a_thread_says_nothing() {
    std::printf("opening_a_thread_says_nothing\n");
    sr::TranscriptTracker tracker;
    CHECK(tracker.step("t", "Ledger", false, Level::Everything, opening()).empty());
    // The same transcript again is still nothing.
    CHECK(tracker.step("t", "Ledger", false, Level::Everything, opening()).empty());
    // A different thread starts from its own baseline.
    CHECK(tracker.step("u", "Other", false, Level::Everything,
                       {row("9", RowKind::Reply, "Hello.")})
              .empty());
}

static void the_three_levels() {
    std::printf("the_three_levels\n");
    const auto grown = [] {
        auto rows = opening();
        rows.push_back(row("3", RowKind::Ignored, "reasoning nobody should hear"));
        rows.push_back(row("4", RowKind::Tool, "zig build test", "bash",
                           ToolState::Finished));
        rows.push_back(row("5", RowKind::Reply, "The total matches now."));
        rows.push_back(row("6", RowKind::Skill, "platform", "ledger-query"));
        return rows;
    };
    for (const auto& [level, want] :
         {std::pair{Level::Status, std::string()},
          std::pair{Level::Messages,
                    std::string("New reply in Ledger. The total matches now.")},
          std::pair{Level::Everything,
                    std::string("Tool call finished: bash, zig build test. | "
                                "New reply in Ledger. The total matches now. | "
                                "Skill loaded: ledger-query.")}}) {
        sr::TranscriptTracker tracker;
        tracker.step("t", "Ledger", false, level, opening());
        const std::string said =
            joined(tracker.step("t", "Ledger", false, level, grown()));
        if (said != want)
            std::printf("  level %s said: %s\n", sr::level_name(level), said.c_str());
        CHECK(said == want);
    }
}

static void history_above_is_not_news_but_a_refetch_insert_is() {
    std::printf("history_above_is_not_news_but_a_refetch_insert_is\n");
    sr::TranscriptTracker tracker;
    tracker.step("t", "Ledger", false, Level::Everything, opening());
    // Older messages page in at the top.
    std::vector<Row> rows = {row("0a", RowKind::Reply, "Last week."),
                             row("0b", RowKind::Tool, "old", "bash",
                                 ToolState::Finished)};
    for (const Row& r : opening()) rows.push_back(r);
    CHECK(tracker.step("t", "Ledger", false, Level::Everything, rows).empty());
    // The authoritative refetch puts a tool row where it ran: behind the
    // reply that streamed in front of it, not at the end.
    rows.insert(rows.end() - 1, row("2t", RowKind::Tool, "zig build test", "bash",
                                    ToolState::Finished));
    CHECK(joined(tracker.step("t", "Ledger", false, Level::Everything, rows)) ==
          "Tool call finished: bash, zig build test.");
    // A window with nothing in common is a new baseline, not a flood.
    CHECK(tracker.step("t", "Ledger", false, Level::Everything,
                       {row("x", RowKind::Reply, "Elsewhere.")})
              .empty());
}

static void a_streaming_reply_waits_until_it_settles() {
    std::printf("a_streaming_reply_waits_until_it_settles\n");
    sr::TranscriptTracker tracker;
    tracker.step("t", "Ledger", false, Level::Messages, opening());
    auto rows = opening();
    Row live = row("live", RowKind::Reply, "The total");
    live.in_flight = true;
    rows.push_back(live);
    CHECK(tracker.step("t", "Ledger", false, Level::Messages, rows).empty());
    rows.back().text = "The total matches, and then some";
    CHECK(tracker.step("t", "Ledger", false, Level::Messages, rows).empty());
    // It settles under its durable id, and that's the one announcement.
    rows.back() = row("3", RowKind::Reply, "The total matches now, in full.");
    CHECK(tracker.step("t", "Ledger", false, Level::Messages, rows).size() == 1);
    CHECK(tracker.step("t", "Ledger", false, Level::Messages, rows).empty());
}

static void a_tool_call_is_heard_starting_and_finishing() {
    std::printf("a_tool_call_is_heard_starting_and_finishing\n");
    sr::TranscriptTracker tracker;
    tracker.step("t", "Ledger", false, Level::Everything, opening());
    auto rows = opening();
    rows.push_back(row("3", RowKind::Tool, "zig build test", "bash",
                       ToolState::Running));
    CHECK(joined(tracker.step("t", "Ledger", false, Level::Everything, rows)) ==
          "Tool call started: bash, zig build test.");
    rows.back().tool = ToolState::Failed;
    CHECK(joined(tracker.step("t", "Ledger", false, Level::Everything, rows)) ==
          "Tool call failed: bash, zig build test.");
    // Mid-stream, the live bubble has already named the tool, so its
    // durable row doesn't announce the same start again.
    rows.push_back(row("4", RowKind::Tool, "ls", "bash", ToolState::Running));
    CHECK(tracker.step("t", "Ledger", false, Level::Everything, rows,
                       /*own_stream=*/true)
              .empty());
    rows.back().tool = ToolState::Finished;
    CHECK(joined(tracker.step("t", "Ledger", false, Level::Everything, rows,
                              true)) == "Tool call finished: bash, ls.");
}

static void a_sensitive_thread_keeps_its_words() {
    std::printf("a_sensitive_thread_keeps_its_words\n");
    sr::TranscriptTracker tracker;
    tracker.step("t", "Secret plan", true, Level::Everything, opening());
    auto rows = opening();
    rows.push_back(row("3", RowKind::Tool, "cat the plan", "bash",
                       ToolState::Finished));
    rows.push_back(row("4", RowKind::Reply, "The plan is ready."));
    rows.push_back(row("5", RowKind::Question, "Approve the plan?"));
    const std::string said =
        joined(tracker.step("t", "Secret plan", true, Level::Everything, rows));
    CHECK(said == "Tool call finished. | New reply. | A question is waiting.");
}

static void questions_and_updates_ride_with_messages() {
    std::printf("questions_and_updates_ride_with_messages\n");
    sr::TranscriptTracker tracker;
    tracker.step("t", "Ledger", false, Level::Messages, opening());
    auto rows = opening();
    rows.push_back(row("3", RowKind::Question, "Approve the batch?"));
    rows.push_back(row("4", RowKind::Delivery, "The probe finished cleanly."));
    rows.push_back(row("5", RowKind::Notice, "Memory wasn't loaded."));
    CHECK(joined(tracker.step("t", "Ledger", false, Level::Messages, rows)) ==
          "A question is waiting in Ledger. | New update in Ledger. The probe "
          "finished cleanly.");
}

int main() {
    status_levels_and_silences();
    the_window_title_leads_with_status();
    a_reply_is_named_not_read_out();
    opening_a_thread_says_nothing();
    the_three_levels();
    history_above_is_not_news_but_a_refetch_insert_is();
    a_streaming_reply_waits_until_it_settles();
    a_tool_call_is_heard_starting_and_finishing();
    a_sensitive_thread_keeps_its_words();
    questions_and_updates_ride_with_messages();
    if (failures != 0) {
        std::printf("screen reader: %d FAILURES\n", failures);
        return 1;
    }
    std::printf("screen reader: ok\n");
    return 0;
}
