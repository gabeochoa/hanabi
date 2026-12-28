#include <cstdio>
#include <string>
#include <vector>

#include "../../src/api/side_chats.h"

namespace sc = api::side_chats;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

static api::Message row(api::Role role, api::EventKind kind, std::string text) {
    api::Message m;
    m.role = role;
    m.kind = kind;
    m.text = std::move(text);
    return m;
}
static api::Message user(std::string text) {
    return row(api::Role::User, api::EventKind::Text, std::move(text));
}
static api::Message assistant(std::string text) {
    return row(api::Role::Assistant, api::EventKind::Text, std::move(text));
}

int main() {
    std::printf("=== test_side_chats ===\n");

    // One record a child, and the parent's newest first.
    std::vector<sc::Record> records;
    sc::remember(records, {"c1", "p1", 10});
    sc::remember(records, {"c2", "p1", 20});
    sc::remember(records, {"c3", "p2", 30});
    sc::remember(records, {"c1", "p1", 40});
    sc::remember(records, {"", "p1", 50});
    sc::remember(records, {"p1", "p1", 50});
    CHECK(records.size() == 3);
    const auto under = sc::for_parent(records, "p1");
    CHECK(under.size() == 2 && under[0].child == "c1" && under[1].child == "c2");
    CHECK(sc::holds(records, "c3") && !sc::holds(records, "p1"));
    sc::forget(records, "c3");
    CHECK(!sc::holds(records, "c3"));

    // A fork carries the parent's history, so the parent's own answer
    // is never the result, and a question still waiting has no exchange.
    std::vector<api::Message> messages = {
        user("fix the retry cap"),
        assistant("The cap is three now."),
        user("would a smaller cap break the queue?"),
    };
    CHECK(!sc::latest_exchange(messages).has_value());

    // Thinking and the preamble before a tool call aren't the result;
    // the last assistant text after the question is.
    messages.push_back(
        row(api::Role::Assistant, api::EventKind::Thinking, "queue depth..."));
    messages.push_back(assistant("Checking the queue first."));
    messages.push_back(row(api::Role::Tool, api::EventKind::ToolCall, "grep"));
    messages.push_back(assistant("No. The queue drains inside one cap."));
    auto exchange = sc::latest_exchange(messages);
    CHECK(exchange && exchange->question == "would a smaller cap break the queue?");
    CHECK(exchange && exchange->answer == "No. The queue drains inside one cap.");

    // A follow-up moves the exchange with it.
    messages.push_back(user("and at two?"));
    CHECK(!sc::latest_exchange(messages).has_value());
    messages.push_back(assistant("Two still drains.\n\n```text\ncap=2\n```"));
    exchange = sc::latest_exchange(messages);
    CHECK(exchange && exchange->question == "and at two?");

    // Every line wears the marker, blanks and fences included, and the
    // draft the reader already typed keeps its place in front.
    const std::string draft = sc::appended("Ship it with this:", *exchange);
    CHECK(draft.rfind("Ship it with this:\n\n> Side chat", 0) == 0);
    CHECK(draft.find("\n>\n> ```text\n> cap=2\n> ```\n\n") != std::string::npos);
    // A second press doesn't quote it twice.
    CHECK(sc::appended(draft, *exchange) == draft);
    CHECK(sc::appended("", *exchange).rfind("> Side chat", 0) == 0);

    if (failures == 0) { std::printf("OK\n"); return 0; }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
