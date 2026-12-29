// The thread details rows: one list holds the order the reader
// dragged them into and which ones they hid, a file from another
// build normalises instead of breaking, and the usage rows say
// tokens -- only tokens, and only where the server reported a count.
#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ui/thread_details.h"

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);        \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

int main() {
    namespace td = hanabi::thread_details;

    const auto fresh = td::defaults();
    CHECK(fresh.size() == td::kRows.size());
    for (const auto& c : fresh) CHECK(c.shown);

    // The file's spelling round-trips, hidden rows included.
    auto arranged = td::toggle(td::move(fresh, td::Row::Cache, 0), td::Row::Skills);
    CHECK(td::normalize(td::encode(arranged)) == arranged);
    CHECK(td::encode(arranged).front() == "cache");
    bool skillsHidden = false;
    for (const auto& token : td::encode(arranged))
        if (token == "-skills") skillsHidden = true;
    CHECK(skillsHidden);

    // A file this build half knows: the first spelling of a known row
    // wins, an unknown id drops out, and rows the file never had come
    // back shown at the end rather than vanishing from the catalog.
    const auto partial = td::normalize(
        {"-cache", "cache", "git_actions", "context", "", "-"});
    CHECK(partial.size() == td::kRows.size());
    CHECK(partial[0].row == td::Row::Cache && !partial[0].shown);
    CHECK(partial[1].row == td::Row::Context && partial[1].shown);
    CHECK(td::index_of(partial, td::Row::Status) == 2);
    for (const auto& c : partial)
        if (c.row != td::Row::Cache) CHECK(c.shown);
    CHECK(td::normalize({}) == fresh);
    CHECK(td::complete({{td::Row::Plan, false}}).size() == td::kRows.size());

    // Moves clamp at both ends, and a step off the end is a no-op
    // rather than a wrap.
    CHECK(td::index_of(td::move(fresh, td::Row::Status, 999), td::Row::Status) ==
          static_cast<int>(fresh.size()) - 1);
    CHECK(td::index_of(td::move(fresh, td::Row::LastActivity, -4),
                       td::Row::LastActivity) == 0);
    CHECK(td::step(fresh, td::Row::Status, -1) == fresh);
    CHECK(td::index_of(td::step(fresh, td::Row::Status, 1), td::Row::Status) == 1);
    // Moving keeps visibility: hiding a row doesn't pin it in place.
    const auto hiddenMoved = td::move(td::toggle(fresh, td::Row::Cache),
                                      td::Row::Cache, 0);
    CHECK(hiddenMoved[0].row == td::Row::Cache && !hiddenMoved[0].shown);
    CHECK(td::toggle(td::toggle(fresh, td::Row::Cache), td::Row::Cache) == fresh);

    // A drag swaps when the pointer passes a neighbour's middle, and
    // dragging back to the start restores the arrangement exactly,
    // because every preview reads the press's own snapshot.
    CHECK(td::drag_target(5, 12.0f, 26.0f, 15) == 5);
    CHECK(td::drag_target(5, 14.0f, 26.0f, 15) == 6);
    CHECK(td::drag_target(5, -14.0f, 26.0f, 15) == 4);
    CHECK(td::drag_target(5, 10000.0f, 26.0f, 15) == 14);
    CHECK(td::drag_target(5, -10000.0f, 26.0f, 15) == 0);
    CHECK(td::drag_preview(arranged, td::Row::Cache, 0.0f, 26.0f) == arranged);
    CHECK(td::index_of(td::drag_preview(fresh, td::Row::Context, 80.0f, 26.0f),
                       td::Row::Context) == 7);

    // Usage: the whole ledger, in tokens.
    api::ContextUsage usage;
    usage.used_tokens = 258937;
    usage.budget_tokens = 800000;
    usage.input_durable = 412000;
    usage.output_durable = 38000;
    usage.cache_read_durable = 301000;
    usage.cache_creation_durable = 44000;
    usage.last_call_input = 14200;
    usage.last_call_output = 620;
    usage.last_compaction_before = 188000;
    usage.last_compaction_after = 41000;
    usage.children_input = 96000;
    usage.children_output = 7100;
    CHECK(td::usage_value(td::Row::Context, usage, 800000) ==
          "258k of 800k tokens \xc2\xb7 32%");
    CHECK(td::usage_value(td::Row::Context, usage, 0) == "258k tokens");
    CHECK(td::usage_value(td::Row::Lifetime, usage, 0) ==
          "412k in \xc2\xb7 38k out");
    CHECK(td::usage_value(td::Row::Cache, usage, 0) ==
          "301k read \xc2\xb7 44k written");
    CHECK(td::usage_value(td::Row::LastCall, usage, 0) == "14k in \xc2\xb7 620 out");
    CHECK(td::usage_value(td::Row::LastCompaction, usage, 0) ==
          "~188k \xe2\x86\x92 ~41k");
    CHECK(td::usage_value(td::Row::SubAgentTokens, usage, 0) ==
          "96k in \xc2\xb7 7.1k out");
    usage.stale = true;
    CHECK(td::usage_value(td::Row::Context, usage, 800000).ends_with("stale"));
    // No row anywhere in the catalog prices a turn.
    for (const auto& d : td::kRows) {
        CHECK(std::string(d.label).find('$') == std::string::npos);
        CHECK(td::usage_value(d.row, usage, 800000).find('$') ==
              std::string::npos);
    }

    // Nothing reported, nothing drawn; half a ledger draws half its
    // rows, and a one-sided count doesn't invent the other side.
    const api::ContextUsage none;
    for (const auto& d : td::kRows)
        if (d.usage) CHECK(td::usage_value(d.row, none, 800000).empty());
    api::ContextUsage half;
    half.input_durable = 5000;
    half.cache_read_durable = 1200;
    CHECK(td::usage_value(td::Row::Lifetime, half, 0) == "5k in");
    CHECK(td::usage_value(td::Row::Cache, half, 0) == "1.2k read");
    CHECK(td::usage_value(td::Row::Context, half, 800000).empty());
    CHECK(td::usage_value(td::Row::Status, usage, 0).empty());

    if (failures) {
        std::printf("%d failures\n", failures);
        return 1;
    }
    std::printf("thread details: arrangement and token rows hold\n");
    return 0;
}
