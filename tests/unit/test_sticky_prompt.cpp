#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ecs/sticky_prompt.h"

static int g_failures = 0;
#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (0)

using namespace ecs::model;

static api::Message message(std::string id, api::Role role, std::string text,
                            api::EventKind kind = api::EventKind::Text) {
    api::Message m;
    m.id = std::move(id);
    m.role = role;
    m.text = std::move(text);
    m.kind = kind;
    return m;
}

static void note(TranscriptMutationLog& log, TranscriptMutationKind kind,
                 std::size_t first, std::size_t count) {
    const std::uint64_t base = log.revision();
    log.push({base, base + 1, kind, first, count});
}

static std::vector<api::Message> thread_rows() {
    return {
        message("b", api::Role::System, "", api::EventKind::ForkBoundary),
        message("u1", api::Role::User, "\n\n  first   ask  \nmore"),
        message("a1", api::Role::Assistant, "a long answer"),
        message("t1", api::Role::Tool, "shell", api::EventKind::ToolCall),
        message("u2", api::Role::User, "second ask"),
        message("a2", api::Role::Assistant, "another answer"),
    };
}

static void test_the_governing_prompt_is_the_last_one_above_the_viewport() {
    StickyPromptMemo memo;
    TranscriptMutationLog log;
    auto rows = thread_rows();
    note(log, TranscriptMutationKind::Reset, 0, rows.size());
    memo.sync("t", rows, log);
    CHECK(memo.governing(0) == nullptr);
    CHECK(memo.governing(1)->id == "u1");
    CHECK(memo.governing(3)->label == "first ask");
    CHECK(memo.governing(5)->id == "u2");
}

static void test_quiet_and_streaming_frames_do_not_walk_the_thread() {
    StickyPromptMemo memo;
    TranscriptMutationLog log;
    std::vector<api::Message> rows;
    for (int i = 0; i < 2000; ++i)
        rows.push_back(message("m" + std::to_string(i),
                               i % 2 ? api::Role::Assistant : api::Role::User,
                               "row " + std::to_string(i)));
    note(log, TranscriptMutationKind::Reset, 0, rows.size());
    memo.sync("t", rows, log);
    const auto built = memo.stats();

    memo.sync("t", rows, log);
    CHECK(memo.stats().rows_visited == built.rows_visited);
    CHECK(memo.stats().hits == built.hits + 1);

    // A hundred streamed tokens are a hundred update notes for one
    // assistant row. The memo visits that row each time and nothing else;
    // a revision-keyed cache would have rebuilt two thousand rows a token.
    for (int i = 0; i < 100; ++i) {
        rows.back().text += "x";
        note(log, TranscriptMutationKind::Update, rows.size() - 1, 1);
        memo.sync("t", rows, log);
    }
    CHECK(memo.stats().builds == built.builds);
    CHECK(memo.stats().rows_visited == built.rows_visited + 100);
}

static void test_mutations_keep_the_prompts_where_the_rows_went() {
    StickyPromptMemo memo;
    TranscriptMutationLog log;
    auto rows = thread_rows();
    note(log, TranscriptMutationKind::Reset, 0, rows.size());
    memo.sync("t", rows, log);
    const std::size_t builds = memo.stats().builds;

    rows.push_back(message("u3", api::Role::User, "third ask"));
    note(log, TranscriptMutationKind::Append, 6, 1);
    memo.sync("t", rows, log);
    CHECK(memo.governing(6)->id == "u3");

    rows[4].text = "second ask, edited";
    note(log, TranscriptMutationKind::Update, 4, 1);
    memo.sync("t", rows, log);
    CHECK(memo.governing(5)->label == "second ask, edited");

    rows.insert(rows.begin(),
                message("u0", api::Role::User, "earlier ask"));
    note(log, TranscriptMutationKind::Prepend, 0, 1);
    memo.sync("t", rows, log);
    CHECK(memo.governing(0)->id == "u0");
    CHECK(memo.governing(7)->id == "u3");
    CHECK(memo.stats().builds == builds);

    // A prompt that stops being one leaves; the turn before it governs.
    rows[7].kind = api::EventKind::Delivery;
    note(log, TranscriptMutationKind::Update, 7, 1);
    memo.sync("t", rows, log);
    CHECK(memo.governing(7)->id == "u2");

    // A reset anywhere ahead rebuilds from what's actually here.
    rows = {message("n1", api::Role::User, "new thread")};
    note(log, TranscriptMutationKind::Reset, 0, 1);
    memo.sync("t", rows, log);
    CHECK(memo.prompts().size() == 1);
    CHECK(memo.stats().builds == builds + 1);

    memo.sync("other", thread_rows(), log);
    CHECK(memo.prompts().size() == 2);
}

static void test_the_label_is_the_ask_not_its_container_or_its_secret() {
    auto fenced = message("u", api::Role::User,
                          "```\nwhy does this loop?\n```");
    CHECK(sticky_prompt_label(fenced) == "why does this loop?");
    auto secret = message("u", api::Role::User,
                          "use api_key=sk-live-1234567890abcdef please");
    CHECK(sticky_prompt_label(secret).find("sk-live") ==
          std::string::npos);
    auto file = message("u", api::Role::User, "");
    file.attachments.push_back(
        api::Attachment{"", "notes.pdf", "application/pdf", "", 12});
    CHECK(sticky_prompt_label(file) == "Attachment: notes.pdf");
    CHECK(sticky_prompt_label(message("u", api::Role::User, "  \n ")).empty());
}

int main() {
    test_the_governing_prompt_is_the_last_one_above_the_viewport();
    test_quiet_and_streaming_frames_do_not_walk_the_thread();
    test_mutations_keep_the_prompts_where_the_rows_went();
    test_the_label_is_the_ask_not_its_container_or_its_secret();
    if (g_failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", g_failures);
    return 1;
}
