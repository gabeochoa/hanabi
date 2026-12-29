// The thread commands against a client the test owns.
//
// The fake records what it was asked, so a flag that parses but never
// reaches the wire shape fails here rather than looking configured in
// a terminal. The exit codes get the same treatment: a wait has to
// tell done from failed from a person being needed, and a backend
// that reports no outcome has to run out of time instead of guessing.

#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "../../src/thread_commands.h"

static int failures = 0;
#define CHECK(cond)                                                \
    do {                                                           \
        if (!(cond)) {                                             \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__);  \
            ++failures;                                            \
        }                                                          \
    } while (0)

using nlohmann::json;
namespace command = hanabi::command;

struct Fake : api::Client {
    std::vector<api::SessionSummary> rows;
    // What successive reads of a thread answer. The last one stands,
    // which is how a wait watches a run finish.
    std::vector<api::Session> reads;
    std::size_t read_at = 0;
    bool queue = true;
    bool options = true;
    bool input_accepted = true;

    api::OutgoingMessage created;
    api::OutgoingMessage sent;
    std::string sent_to;
    api::SessionOptionsPatch patched;
    std::string patched_id;
    int last_limit = -1;

    api::Result<std::vector<api::SessionSummary>> list_sessions() override {
        return api::Result<std::vector<api::SessionSummary>>::success(rows);
    }
    api::Result<api::Session> get_session(const std::string&) override {
        return get_session("", 0);
    }
    api::Result<api::Session> get_session(const std::string& id,
                                          int limit) override {
        last_limit = limit;
        if (reads.empty() || id == "missing")
            return api::Result<api::Session>::failure("no such thread");
        api::Session held = reads[std::min(read_at, reads.size() - 1)];
        ++read_at;
        return api::Result<api::Session>::success(std::move(held));
    }
    api::Result<api::CreateOutcome> create_with_message(
        const api::OutgoingMessage& message, const api::StreamSink&) override {
        created = message;
        api::CreateOutcome out;
        out.session_id = "thread-new";
        out.input_accepted = input_accepted;
        out.input_failure.message = "the queue refused it";
        return api::Result<api::CreateOutcome>::success(out);
    }
    bool supports_server_queue() const override { return queue; }
    api::Result<std::uint64_t> send_input(
        const std::string& id, const api::OutgoingMessage& message) override {
        sent_to = id;
        sent = message;
        return api::Result<std::uint64_t>::success(42);
    }
    api::Result<api::Message> send_message(
        const std::string& id, const api::OutgoingMessage& message) override {
        sent_to = id;
        sent = message;
        return api::Result<api::Message>::success(
            api::Message("m2", api::Role::Assistant, "Noted."));
    }
    bool supports_session_options() const override { return options; }
    api::Result<api::SessionOptionsEcho> patch_session_options(
        const std::string& id, const api::SessionOptionsPatch& patch) override {
        patched_id = id;
        patched = patch;
        // The server settled on less than was asked, which is the
        // whole reason the command prints the echo.
        return api::Result<api::SessionOptionsEcho>::success(
            {"model-b", "", 70});
    }
    std::string backend_label() const override { return "fake"; }
};

static api::SessionSummary row(const std::string& id, const std::string& title,
                               const std::string& status) {
    api::SessionSummary s;
    s.id = id;
    s.title = title;
    s.status = status;
    s.updated_at = 1798000000;
    return s;
}

static api::Session session(const std::string& status) {
    api::Session s;
    s.summary = row("thread-1", "Prune the north row", status);
    s.summary.state = status == "working" ? api::ThreadState::Running
                                           : api::ThreadState::Ready;
    s.messages.push_back(
        api::Message("m1", api::Role::User, "Which row first?", 1798000000));
    s.messages.push_back(
        api::Message("m2", api::Role::Assistant, "The north one."));
    s.context.input_durable = 900000;
    s.context.output_durable = 60000;
    s.context.cache_read_durable = 700000;
    s.context.children_input = 120000;
    s.context.children_output = 8000;
    s.context.used_tokens = 42000;
    s.context.budget_tokens = 180000;
    return s;
}

static command::ThreadIo io_for(std::string stdin_text = "") {
    command::ThreadIo io;
    io.read_stdin = [stdin_text] { return stdin_text; };
    io.sleep = [](std::chrono::milliseconds) {};
    return io;
}

static json parsed(const command::ThreadRun& run) {
    return json::parse(run.out.empty() ? run.err : run.out, nullptr, false);
}

int main() {
    // --- list -------------------------------------------------------------
    {
        Fake fake;
        for (int i = 0; i < 3; ++i)
            fake.rows.push_back(row("t" + std::to_string(i), "Row", "done"));
        const auto done =
            command::run_thread_command(fake, {"list", "--limit", "2"}, io_for());
        CHECK(done.code == 0);
        CHECK(parsed(done)["count"] == 2);
        CHECK(parsed(done)["total"] == 3);
        CHECK(parsed(done)["threads"][0]["status"] == "done");
        CHECK(command::run_thread_command(fake, {"list", "--limit=0"}, io_for())
                  .code == 0);
        CHECK(command::run_thread_command(fake, {"list", "--limt", "2"}, io_for())
                  .code == 64);
    }

    // --- start -------------------------------------------------------------
    {
        Fake fake;
        const auto done = command::run_thread_command(
            fake,
            {"start", "--title", "North row", "--model", "model-a",
             "--effort", "high", "--harness", "native", "--node", "dev1",
             "--fast", "--autocompact-pct", "70", "--", "Prune", "-carefully"},
            io_for());
        CHECK(done.code == 0);
        CHECK(parsed(done)["id"] == "thread-new");
        CHECK(fake.created.text == "Prune -carefully");
        CHECK(fake.created.title == "North row");
        CHECK(fake.created.node_id == "dev1");
        CHECK(fake.created.launch.model == "model-a");
        CHECK(fake.created.launch.effort == "high");
        CHECK(fake.created.launch.harness == "native");
        CHECK(fake.created.launch.fast);
        CHECK(fake.created.launch.autocompactPct == 70);
        CHECK(!fake.created.local_id.empty());

        // A thread that exists without its message still hands back
        // its id, on stdout, with a failing code.
        fake.input_accepted = false;
        const auto half =
            command::run_thread_command(fake, {"start", "hello"}, io_for());
        CHECK(half.code == 3);
        CHECK(parsed(half)["id"] == "thread-new");
        CHECK(parsed(half)["input_accepted"] == false);

        CHECK(command::run_thread_command(fake, {"start"}, io_for()).code == 64);
        CHECK(command::run_thread_command(
                  fake, {"start", "--stdin", "also words"}, io_for("hi\n"))
                  .code == 64);
        fake.input_accepted = true;
        CHECK(command::run_thread_command(fake, {"start", "--stdin"},
                                          io_for("from a pipe\n"))
                  .code == 0);
        CHECK(fake.created.text == "from a pipe");
    }

    // --- send ---------------------------------------------------------------
    {
        Fake fake;
        const auto done = command::run_thread_command(
            fake, {"send", "thread-1", "--apply", "interrupt", "stop", "there"},
            io_for());
        CHECK(done.code == 0);
        CHECK(parsed(done)["input"] == 42);
        CHECK(fake.sent_to == "thread-1");
        CHECK(fake.sent.text == "stop there");
        CHECK(fake.sent.apply == api::Apply::Interrupt);

        // A backend with no queue can't promise a boundary, so it
        // doesn't quietly send at another one.
        fake.queue = false;
        CHECK(command::run_thread_command(
                  fake, {"send", "thread-1", "--apply=end_of_turn", "later"},
                  io_for())
                  .code == 3);
        const auto reply = command::run_thread_command(
            fake, {"send", "thread-1", "hello"}, io_for());
        CHECK(reply.code == 0);
        CHECK(parsed(reply)["reply"]["text"] == "Noted.");
        CHECK(command::run_thread_command(
                  fake, {"send", "thread-1", "--apply", "soon", "x"}, io_for())
                  .code == 64);
    }

    // --- configure -----------------------------------------------------------
    {
        Fake fake;
        const auto done = command::run_thread_command(
            fake,
            {"configure", "thread-1", "--model", "model-a", "--effort",
             "high", "--fast", "--autocompact-pct", "70"},
            io_for());
        CHECK(done.code == 0);
        // The echo, not the request.
        CHECK(parsed(done)["model"] == "model-b");
        CHECK(parsed(done)["effort"].is_null());
        CHECK(fake.patched.model.has_value() && fake.patched.model->has_value());
        CHECK(fake.patched.selection == "manual");
        CHECK(fake.patched.fast == std::optional<bool>(true));

        CHECK(command::run_thread_command(fake, {"configure", "thread-1"},
                                          io_for())
                  .code == 64);
        CHECK(command::run_thread_command(
                  fake, {"configure", "thread-1", "--model", "x",
                         "--clear-model"},
                  io_for())
                  .code == 64);
        CHECK(command::run_thread_command(
                  fake, {"configure", "thread-1", "--automatic"}, io_for())
                  .code == 0);
        CHECK(fake.patched.selection == "automatic");
        // No flag for what the wire doesn't carry.
        CHECK(command::run_thread_command(
                  fake, {"configure", "thread-1", "--worktree", "/tmp/x"},
                  io_for())
                  .code == 64);
        fake.options = false;
        CHECK(command::run_thread_command(
                  fake, {"configure", "thread-1", "--fast"}, io_for())
                  .code == 3);
    }

    // --- show, and what a wait concludes --------------------------------------
    {
        Fake fake;
        fake.reads = {session("working"), session("working"), session("done")};
        const auto done = command::run_thread_command(
            fake, {"show", "thread-1", "--wait", "--messages", "5"}, io_for());
        CHECK(done.code == 0);
        CHECK(parsed(done)["outcome"] == "done");
        CHECK(parsed(done)["tokens"]["scope"] == "thread lifetime");
        CHECK(parsed(done)["tokens"]["input"] == 900000);
        CHECK(parsed(done)["tokens"]["children"]["output"] == 8000);
        // Absent stays absent, and no total or cost appears.
        CHECK(!parsed(done)["tokens"].contains("cache_creation"));
        CHECK(!parsed(done)["tokens"].contains("total"));
        CHECK(!parsed(done)["tokens"].contains("cost"));
        CHECK(fake.last_limit == 5);

        fake.reads = {session("failed")};
        fake.read_at = 0;
        CHECK(command::run_thread_command(fake, {"show", "thread-1", "--wait"},
                                          io_for())
                  .code == 1);
        // Reading a failed thread without waiting is still a read.
        fake.read_at = 0;
        CHECK(command::run_thread_command(fake, {"show", "thread-1"}, io_for())
                  .code == 0);

        // A question parked on a live run needs a person now, not
        // whenever the run gives up.
        api::Session asking = session("working");
        api::PendingAsk ask;
        ask.seq = 9;
        ask.owner_session = "thread-1";
        ask.message = "Which ledger do we trust?";
        asking.pending_asks.push_back(ask);
        fake.reads = {asking};
        fake.read_at = 0;
        const auto needs = command::run_thread_command(
            fake, {"show", "thread-1", "--wait"}, io_for());
        CHECK(needs.code == 2);
        CHECK(parsed(needs)["pending_asks"][0]["message"] ==
              "Which ledger do we trust?");

        for (const char* status : {"blocked", "waiting"}) {
            fake.reads = {session(status)};
            fake.read_at = 0;
            CHECK(command::run_thread_command(
                      fake, {"show", "thread-1", "--wait"}, io_for())
                      .code == 2);
        }

        // No outcome from the backend is a timeout, never a guess from
        // a title. The clock jumps past the deadline on the first nap.
        api::Session quiet = session("");
        quiet.summary.title = "all done here";
        quiet.summary.tag = api::ThreadTag::Done;
        fake.reads = {quiet};
        fake.read_at = 0;
        command::ThreadIo io = io_for();
        auto clock = std::make_shared<std::chrono::steady_clock::time_point>(
            std::chrono::steady_clock::now());
        io.now = [clock] { return *clock; };
        io.sleep = [clock](std::chrono::milliseconds ms) { *clock += ms; };
        const auto timed = command::run_thread_command(
            fake, {"show", "thread-1", "--wait", "--timeout", "4",
                   "--interval", "2"},
            io);
        CHECK(timed.code == 75);
        CHECK(parsed(timed)["outcome"] == "unknown");

        CHECK(command::run_thread_command(fake, {"show", "missing"}, io_for())
                  .code == 3);
        CHECK(command::run_thread_command(fake, {"show", "thread-1",
                                                 "--timeout", "4"},
                                          io_for())
                  .code == 64);
    }

    // --- usage, and the refusals that keep it honest --------------------------
    {
        Fake fake;
        fake.reads = {session("done")};
        const auto done = command::run_usage_command(fake, {"thread-1"});
        CHECK(done.code == 0);
        CHECK(parsed(done)["tokens"]["output"] == 60000);
        CHECK(command::run_usage_command(fake, {}).code == 64);
        const auto dated =
            command::run_usage_command(fake, {"--since", "2026-12-01"});
        CHECK(dated.code == 64);
        CHECK(dated.err.find("attributes them to a date") != std::string::npos);

        api::Session bare = session("done");
        bare.context = api::ContextUsage{};
        fake.reads = {bare};
        fake.read_at = 0;
        CHECK(parsed(command::run_usage_command(fake, {"thread-1"}))["tokens"]
                  .is_null());

        const auto settle =
            command::run_thread_command(fake, {"settle", "thread-1"}, io_for());
        CHECK(settle.code == 3);
        CHECK(settle.err.find("won't archive") != std::string::npos);
        CHECK(command::run_thread_command(fake, {}, io_for()).code == 64);
        CHECK(command::run_thread_command(fake, {"delete", "x"}, io_for()).code ==
              64);
    }

    if (failures != 0) std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
