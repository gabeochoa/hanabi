// Native chat providers: the settings rows, the ids, the stream parser,
// the local store, and the router's one hard rule -- a provider id never
// reaches the primary backend. The transport runs against a real
// loopback server here, because refusal, retry and Stop are exactly the
// paths a fake would let this suite imagine.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include <httplib.h>

#include "../../src/api/chat_providers.h"

static int failures = 0;
static int checks = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        ++checks;                                                 \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace fs = std::filesystem;
using namespace api;

static bool holds(const std::string& s, const std::string& part) {
    return s.find(part) != std::string::npos;
}

// A primary that remembers every conversation it was asked about. The
// router test is this list staying empty of provider ids.
struct FakePrimary : Client {
    std::vector<std::string> asked;
    bool list_fails = false;
    CatalogSink catalog;

    Result<std::vector<SessionSummary>> list_sessions() override {
        if (list_fails)
            return Result<std::vector<SessionSummary>>::failure("backend down");
        SessionSummary s;
        s.id = "backend-1";
        s.title = "Backend thread";
        SessionSummary forged;
        forged.id = "cp4_muse_c99";  // the local store owns this namespace
        forged.title = "Forged";
        return Result<std::vector<SessionSummary>>::success({s, forged});
    }
    Result<Session> get_session(const std::string& id) override {
        asked.push_back(id);
        Session out;
        out.summary.id = id;
        return Result<Session>::success(out);
    }
    std::string backend_label() const override { return "mock"; }
    std::unique_ptr<EventSubscription> subscribe_catalog(CatalogSink sink) override {
        catalog = std::move(sink);
        return nullptr;
    }
    Result<std::string> rename_session(const std::string& id,
                                       const std::string&) override {
        asked.push_back(id);
        return Result<std::string>::success("renamed");
    }
    Result<bool> set_archived(const std::string& id, bool on) override {
        asked.push_back(id);
        return Result<bool>::success(on);
    }
    Result<InboxStateWrite> write_read(const std::string& id) override {
        asked.push_back(id);
        return Result<InboxStateWrite>::success({});
    }
    std::unique_ptr<EventSubscription> subscribe_events(const std::string& id,
                                                        EventSink) override {
        asked.push_back(id);
        return nullptr;
    }
    Result<SearchHarvest> read_search_text(const std::string& id, std::uint64_t,
                                           int) override {
        asked.push_back(id);
        return Result<SearchHarvest>::success({});
    }
    bool supports_send() const override { return true; }
};

struct Server {
    httplib::Server svr;
    std::thread th;
    int port = 0;
    std::atomic<int> chats{0};
    std::atomic<int> flaky{0};
    std::string last_auth;
    std::string last_body;
    std::mutex mu;

    static std::string sse(const std::string& text) {
        return "data: {\"choices\":[{\"delta\":{\"content\":\"" + text +
               "\"}}]}\n\n";
    }
    void start() {
        svr.Get("/v1/models", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(R"({"data":[{"id":"served-one"},{"id":"served-two"}]})",
                            "application/json");
        });
        svr.Post("/v1/chat/completions",
                 [&](const httplib::Request& req, httplib::Response& res) {
            ++chats;
            {
                std::lock_guard<std::mutex> lock(mu);
                last_auth = req.get_header_value("Authorization");
                last_body = req.body;
            }
            if (holds(req.body, "refuse me")) {
                res.status = 401;
                res.set_content(
                    R"({"error":{"message":"the key qq-secret-123 isn't valid"}})",
                    "application/json");
                return;
            }
            if (holds(req.body, "flaky") && ++flaky == 1) {
                res.set_content(sse("Half a ") +
                                    "data: {\"error\":{\"message\":\"overloaded\"}}\n\n",
                                "text/event-stream");
                return;
            }
            if (holds(req.body, "slowly")) {
                res.set_chunked_content_provider(
                    "text/event-stream",
                    [](std::size_t n, httplib::DataSink& sink) {
                        if (n == 0) {
                            const std::string first = sse("Started. ");
                            sink.write(first.data(), first.size());
                            return true;
                        }
                        std::this_thread::sleep_for(std::chrono::seconds(6));
                        sink.done();
                        return true;
                    });
                return;
            }
            if (holds(req.body, "one document")) {
                res.set_content(
                    R"({"choices":[{"message":{"role":"assistant","content":"Whole."}}]})",
                    "application/json");
                return;
            }
            res.set_content(sse("A considered ") + sse("reply.") +
                                "data: [DONE]\n\n",
                            "text/event-stream");
        });
        port = svr.bind_to_any_port("127.0.0.1");
        th = std::thread([&] { svr.listen_after_bind(); });
        svr.wait_until_ready();
    }
    void stop() {
        svr.stop();
        th.join();
    }
};

struct Heard {
    std::string text;
    std::string error;
    SendFailureKind kind = SendFailureKind::Retryable;
    bool done = false;
    std::atomic<bool> heard_delta{false};
    std::uint64_t accepted = 0;
    StreamSink sink() {
        StreamSink s;
        s.on_delta = [this](const std::string& d) { text += d; heard_delta = true; };
        s.on_done = [this](const Message&) { done = true; };
        s.on_failure = [this](const SendFailure& f) {
            error = f.message;
            kind = f.kind;
        };
        s.on_accepted = [this](std::uint64_t id) { accepted = id; };
        return s;
    }
};

static OutgoingMessage words(const char* local, const char* text) {
    OutgoingMessage m;
    m.local_id = local;
    m.text = text;
    return m;
}

int main() {
    std::printf("test_chat_providers\n");

    // --- The settings rows ---
    const auto good = parse_backend_settings(
        R"({"chat_providers":[)"
        R"({"id":"muse","name":"Muse","kind":"openai_compat",)"
        R"("base_url":"http://127.0.0.1:8000/v1","api_key_env":"MUSE_API_KEY",)"
        R"("model":"muse-spark","models":["muse-spark"],"send_chat_id":true},)"
        R"({"id":"hosted","name":"Hosted","base_url":"https://models.example.com/v1",)"
        R"("models":["big","fast"]}]})",
        "/tmp/x/.settings.json");
    CHECK(good.error.empty() && good.chat_providers_error.empty());
    CHECK(good.chat_providers.size() == 2 && good.endpoints.empty());
    CHECK(good.chat_providers[1].default_model() == "big");
    CHECK(good.chat_provider("muse") != nullptr &&
          good.chat_provider("gone") == nullptr);
    // A loopback bridge may ask for the local chat id; the hosted row
    // beside it didn't ask and couldn't have it if it had.
    CHECK(good.chat_providers[0].send_chat_id &&
          !good.chat_providers[1].send_chat_id);
    // A bad row drops alone, and the error never repeats a value: one of
    // these fields can be a key.
    const auto mixed = parse_backend_settings(
        R"({"chat_providers":[)"
        R"({"id":"both","name":"Both","base_url":"https://x.example/v1",)"
        R"("api_key":"qq-secret-123","api_key_env":"X","model":"m"},)"
        R"({"id":"plain","name":"Plain","base_url":"http://elsewhere.example/v1","model":"m"},)"
        R"({"id":"query","name":"Query","base_url":"https://x.example/v1?k=qq-secret-123","model":"m"},)"
        R"({"id":"kind","name":"Kind","kind":"other","base_url":"https://x.example/v1","model":"m"},)"
        R"({"id":"stray","name":"Stray","base_url":"https://x.example/v1","model":"m","nope":1},)"
        R"({"id":"curious","name":"Curious","base_url":"https://x.example/v1","model":"m","send_chat_id":true},)"
        R"({"id":"vague","name":"Vague","base_url":"http://127.0.0.1:8000/v1","model":"m","send_chat_id":"yes"},)"
        R"({"id":"kept","name":"Kept","base_url":"https://x.example/v1","model":"m"}]})",
        "/tmp/x/.settings.json");
    CHECK(mixed.chat_providers.size() == 1 && mixed.chat_providers[0].id == "kept");
    CHECK(!mixed.chat_providers_error.empty());
    CHECK(!holds(mixed.chat_providers_error, "qq-secret-123"));
    CHECK(!holds(mixed.chat_providers_error, "elsewhere"));

    // --- Ids ---
    CHECK(chat_provider::make_id("muse", "c1") == "cp4_muse_c1");
    const auto tricky = chat_provider::parse(
        chat_provider::make_id("my.models_v2-x", "c12"));
    CHECK(tricky && tricky->provider == "my.models_v2-x" && tricky->chat == "c12");
    for (const char* bad : {"cp4_muse", "cp04_muse_c1", "cp0__c1", "cp4_muse_..",
                            "cp4_muse_c/1", "hanabi:surface:chat", "backend-1",
                            "cp4_muse_c1:2"})
        CHECK(!chat_provider::is_id(bad));
    CHECK(chat_provider::provider_of_section("chat:muse").value_or("") == "muse");
    CHECK(!chat_provider::provider_of_section("space:muse"));

    // --- The stream parser, fed the way a network feeds it ---
    {
        chat_provider::SseParser p;
        const std::string wire =
            ": keepalive\r\n\r\n"
            "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"hmm\"}}]}\r\n\r\n"
            "data: {\"choices\":[{\"delta\":{\"content\":\"Hel\"}}]}\n\n"
            "data: {\"choices\":[{\"delta\":{\"content\":\"lo\"}}]}\n\n"
            "data: not json at all\n\n"
            "data: [DONE]\n\n";
        std::string text;
        bool thinking = false, done = false;
        for (std::size_t at = 0; at < wire.size(); at += 7)
            for (const auto& piece : p.feed(wire.data() + at,
                                            std::min<std::size_t>(7, wire.size() - at))) {
                text += piece.text;
                thinking = thinking || piece.thinking;
                done = done || piece.done;
            }
        CHECK(text == "Hello" && thinking && done);
        chat_provider::SseParser e;
        const std::string err =
            "data: {\"error\":{\"message\":\"bad key sk-abcdefgh12345678 here\"}}";
        const auto pieces = [&] {
            auto out = e.feed(err.data(), err.size());
            const auto rest = e.finish();
            out.insert(out.end(), rest.begin(), rest.end());
            return out;
        }();
        CHECK(pieces.size() == 1 && holds(pieces[0].error, "[key]"));
        CHECK(!holds(pieces[0].error, "sk-abcdefgh"));
    }
    CHECK(chat_provider::json_completion_text(
              R"({"choices":[{"message":{"content":"Whole."}}]})")
              .value_or("") == "Whole.");
    std::string said;
    CHECK(!chat_provider::json_completion_text(
               R"({"error":{"message":"no such model"}})", &said) &&
          said == "no such model");
    CHECK(chat_provider::error_sentence(R"({"detail":"flat refusal"})") ==
          "flat refusal");
    CHECK(chat_provider::auto_title("\n\n## Plan the garden\nmore") ==
          "Plan the garden");
    CHECK(chat_provider::auto_title(
              "Explain why the harbour lights blink in that particular "
              "rhythm every evening")
              .find("evening") == std::string::npos);
    CHECK(chat_provider::one_line("a\n  b\t c") == "a b c");
    // An imported title's emoji survives the store's own cleaning
    // whole. The diamond a reader used to see was the renderer, never
    // mangled bytes here, and a cut at the cap drops a sequence rather
    // than leaving half of one.
    CHECK(chat_provider::one_line("🤖 Cold Transmission") ==
          "🤖 Cold Transmission");
    CHECK(chat_provider::one_line(std::string(159, 'a') + "🤖") ==
          std::string(159, 'a'));

    // --- The router and the store, against a real server ---
    Server server;
    server.start();
    const fs::path store =
        fs::temp_directory_path() / ("hanabi-chat-test-" + std::to_string(server.port));
    fs::remove_all(store);
    ::setenv("CHAT_TEST_KEY", "qq-secret-123", 1);
    ChatProvider muse;
    muse.id = "muse";
    muse.name = "Muse";
    muse.base_url = "http://127.0.0.1:" + std::to_string(server.port) + "/v1";
    muse.api_key_env = "CHAT_TEST_KEY";
    muse.model = "muse-spark";
    muse.models = {"muse-spark"};
    muse.send_chat_id = true;
    ChatProvider dark;  // configured, never answering
    dark.id = "dark";
    dark.name = "Dark";
    dark.base_url = "http://127.0.0.1:1/v1";
    dark.models = {"configured-one", "configured-two"};

    auto primary = std::make_unique<FakePrimary>();
    FakePrimary* fake = primary.get();
    auto client = with_chat_providers(std::move(primary), {muse, dark}, store);
    CHECK(client->backend_label() == "mock");

    const auto made = client->create_provider_chat("muse");
    CHECK(made.ok && made.value.id == "cp4_muse_c1" &&
          made.value.title == "New chat");
    const std::string id = made.value.id;
    const auto catalog = client->list_sessions();
    CHECK(catalog.ok && catalog.value.size() == 2);
    CHECK(catalog.value[0].id == "backend-1" && catalog.value[1].id == id);
    fake->list_fails = true;
    CHECK(!client->list_sessions().ok);  // a primary failure stays one
    fake->list_fails = false;

    // The catalog feed: snapshots gain the local rows, deltas can't
    // remove them.
    (void)client->subscribe_catalog({});
    CatalogUpdate heard;
    CatalogSink sink;
    sink.on_update = [&heard](CatalogUpdate u) { heard = std::move(u); };
    (void)client->subscribe_catalog(sink);
    CatalogUpdate snapshot;
    snapshot.snapshot = true;
    SessionSummary backend;
    backend.id = "backend-1";
    snapshot.roots = {backend};
    fake->catalog.on_update(snapshot);
    CHECK(heard.roots.size() == 2 && heard.roots[1].id == id);
    CatalogUpdate delta;
    delta.removed = {id, "backend-9"};
    delta.roots = {backend};
    fake->catalog.on_update(delta);
    CHECK(heard.removed == std::vector<std::string>{"backend-9"});

    // A turn, then its history going back exactly once.
    Heard first;
    client->send_message_streaming(id, words("send-1", "Plan the garden"),
                                   first.sink());
    CHECK(first.done && first.text == "A considered reply." && first.accepted == 1);
    {
        std::lock_guard<std::mutex> lock(server.mu);
        CHECK(server.last_auth == "Bearer qq-secret-123");
        CHECK(holds(server.last_body, "\"stream\":true"));
        CHECK(holds(server.last_body, "\"model\":\"muse-spark\""));
        // The local bridge hears which chat this is, by its local name.
        CHECK(holds(server.last_body, "\"hanabi_chat\":\"c1\""));
    }
    auto held = client->get_session(id);
    CHECK(held.ok && held.value.messages.size() == 2);
    CHECK(held.value.summary.title == "Plan the garden");
    CHECK(held.value.messages[0].id == "1" && held.value.messages[1].id == "2");
    CHECK(held.value.model.requested == "muse-spark");
    // The same send again settles from the store. The server isn't asked
    // to say it again, and no row is written twice.
    const int before = server.chats.load();
    Heard replay;
    client->send_message_streaming(id, words("send-1", "Plan the garden"),
                                   replay.sink());
    CHECK(replay.done && server.chats.load() == before);
    CHECK(client->get_session(id).value.messages.size() == 2);
    Heard second;
    client->send_message_streaming(id, words("send-2", "And the watering?"),
                                   second.sink());
    CHECK(second.done);
    {
        std::lock_guard<std::mutex> lock(server.mu);
        const std::size_t at = server.last_body.find("Plan the garden");
        CHECK(at != std::string::npos &&
              server.last_body.find("Plan the garden", at + 1) ==
                  std::string::npos);
        CHECK(holds(server.last_body, "A considered reply."));
    }

    // A refusal gives the words back and keeps the key out of its sentence,
    // even when the server echoes the exact configured key.
    Heard refused;
    client->send_message_streaming(id, words("send-3", "refuse me"), refused.sink());
    CHECK(refused.kind == SendFailureKind::Rejected);
    CHECK(holds(refused.error, "401") && !holds(refused.error, "qq-secret-123"));
    CHECK(client->get_session(id).value.messages.size() == 4);
    // Words, then a dead stream: the fragment stays, and the retry reuses
    // the turn instead of writing the prompt twice.
    Heard cut;
    client->send_message_streaming(id, words("send-4", "flaky question"), cut.sink());
    CHECK(!cut.error.empty() && cut.accepted != 0);
    CHECK(client->get_session(id).value.messages.back().text == "Half a ");
    Heard retried;
    client->send_message_streaming(id, words("send-4", "flaky question"),
                                   retried.sink());
    CHECK(retried.done);
    held = client->get_session(id);
    CHECK(held.value.messages.size() == 6);
    CHECK(held.value.messages.back().text == "A considered reply.");
    // No answer at all stays retryable, with the words kept.
    const std::string dark_id = client->create_provider_chat("dark").value.id;
    Heard unreachable;
    client->send_message_streaming(dark_id, words("send-5", "Anyone there?"),
                                   unreachable.sink());
    CHECK(unreachable.kind == SendFailureKind::Retryable);
    CHECK(client->get_session(dark_id).value.messages.size() == 1);
    // Model fallback when discovery can't answer, and the chat's own model
    // always has a row.
    CHECK(client->provider_chat_models(dark_id) ==
          (std::vector<std::string>{"configured-one", "configured-two"}));

    // Stop keeps what arrived, as a finished turn.
    const std::string slow_id = client->create_provider_chat("muse").value.id;
    Heard slow;
    auto streaming = std::async(std::launch::async, [&] {
        client->send_message_streaming(slow_id, words("send-6", "Answer slowly"),
                                       slow.sink());
    });
    // Stop only once the first words actually arrived: interrupting on a
    // timer raced the socket, and a Stop before any delta correctly keeps
    // an empty reply instead of the partial this check is about.
    for (int i = 0; i < 400 && !slow.heard_delta; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    CHECK(slow.heard_delta.load());
    const bool stopped = client->interrupt_session(slow_id).ok;
    CHECK(stopped);
    CHECK(streaming.wait_for(std::chrono::seconds(10)) ==
          std::future_status::ready);
    streaming.get();
    CHECK(slow.done && slow.text == "Started. ");
    CHECK(client->get_session(slow_id).value.messages.back().text == "Started. ");

    // Rename, model, fork, archive, search, delete -- all local.
    CHECK(client->rename_session(id, "The garden").ok);
    CHECK(client->patch_session_options(
                     id, SessionOptionsPatch::set_model("served-two"))
              .ok);
    CHECK(client->get_session(id).value.model.requested == "served-two");
    CHECK(!client->patch_session_options(
                      id, SessionOptionsPatch::set_autocompact(50))
               .ok);
    const auto forked = client->fork_session(id);
    CHECK(forked.ok && forked.value != id);
    CHECK(client->get_session(forked.value).value.messages.size() == 6);
    CHECK(holds(client->get_session(forked.value).value.summary.title, "(copy)"));
    CHECK(client->set_archived(forked.value, true).ok);
    CHECK(client->get_session(forked.value).value.summary.state ==
          ThreadState::Archived);
    const auto harvest = client->read_search_text(id, 0, 0);
    CHECK(harvest.ok && holds(harvest.value.text, "watering"));
    (void)client->write_read(id);
    (void)client->subscribe_events(id, {});
    CHECK(client->delete_provider_chat(forked.value).ok);
    CHECK(!client->get_session(forked.value).ok);
    // A deleted chat's name is never minted again.
    CHECK(client->create_provider_chat("muse").value.id != forked.value);

    // The store holds no key, and a reopened client finds the chats.
    {
        std::ifstream in(store / "muse" / "c1.json");
        const std::string body((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        CHECK(holds(body, "The garden") && !holds(body, "qq-secret-123"));
        CHECK(!holds(body, "127.0.0.1"));
    }
    auto again = with_chat_providers(std::make_unique<FakePrimary>(),
                                     {muse, dark}, store);
    CHECK(again->get_session(id).value.messages.size() == 6);
    // A provider that left the file: the chat says so, and nothing can send.
    auto without = with_chat_providers(std::make_unique<FakePrimary>(), {dark},
                                       store);
    const auto missing = without->get_session(id);
    CHECK(!missing.ok && holds(missing.error, ".settings.json"));
    CHECK(!without->client_for(id)->supports_send());
    CHECK(fs::exists(store / "muse" / "c1.json"));

    // The one hard rule.
    for (const std::string& asked : fake->asked)
        CHECK(!chat_provider::is_id(asked));
    CHECK(client->client_for(id)->supports_stream());
    CHECK(!client->client_for(id)->supports_attachments());
    CHECK(!client->client_for(id)->supports_server_queue());

    // A bridge writing behind the app's back, which is how `make muse`
    // imports now that it doesn't hold the window for it. The change check
    // stats the directory and names what moved, once; Hanabi's own writes
    // aren't news, or a streaming reply would ask for a catalog read every
    // time it saved.
    {
        CHECK(again->list_sessions().ok);
        CHECK(again->local_store_changes().empty());
        const auto write_import = [&](const std::string& title,
                                      const std::string& reply) {
            std::ofstream out(store / "muse" / "muse-main.json");
            out << "{\"version\":1,\"provider\":\"muse\","
                   "\"chat\":\"muse-main\",\"title\":\""
                << title
                << "\",\"model\":\"muse-spark\",\"created_at\":10,"
                   "\"updated_at\":20,\"next_seq\":3,\"messages\":["
                   "{\"id\":1,\"role\":\"user\",\"text\":\"Pots?\","
                   "\"created_at\":10,\"complete\":true},"
                   "{\"id\":2,\"role\":\"assistant\",\"text\":\""
                << reply
                << "\",\"created_at\":20,\"complete\":true,"
                   "\"widgets\":[{\"widget_id\":\"q\",\"kind\":\"option\","
                   "\"data\":{\"options\":[\"Yes\",\"No\"]}}]}]}\n";
        };
        write_import("Main chat", "Three pots");
        CHECK(again->local_store_changes() ==
              std::vector<std::string>{"cp4_muse_muse-main"});
        CHECK(again->local_store_changes().empty());  // said once
        const auto imported = again->list_sessions();
        const auto row = std::find_if(
            imported.value.begin(), imported.value.end(),
            [](const SessionSummary& r) { return r.id == "cp4_muse_muse-main"; });
        CHECK(row != imported.value.end() && row->preview == "Three pots" &&
              row->last_seq == 2 && row->last_run_complete_unix_ms == 20000);
        // A second import of the same chat is news again, and the cached
        // row gives way to it rather than standing in front of it.
        write_import("Main chat, later", "Four pots and a long hose");
        CHECK(again->local_store_changes().size() == 1);
        CHECK(again->get_session("cp4_muse_muse-main").value.summary.title ==
              "Main chat, later");
        {
            const auto later = again->list_sessions();
            const auto moved = std::find_if(
                later.value.begin(), later.value.end(),
                [](const SessionSummary& r) {
                    return r.id == "cp4_muse_muse-main";
                });
            CHECK(moved != later.value.end() &&
                  moved->preview == "Four pots and a long hose");
        }
        // Cards a bridge imported reach the transcript with the loopback
        // root joined at load, and an app write doesn't erase them.
        CHECK(holds(again->get_session("cp4_muse_muse-main")
                        .value.messages[1].widgets_json, "hanabi_base"));
        CHECK(again->rename_session("cp4_muse_muse-main", "Mine").ok);
        CHECK(holds(again->get_session("cp4_muse_muse-main")
                        .value.messages[1].widgets_json, "\"option\""));
        CHECK(again->local_store_changes().empty());
        // A file Hanabi can't parse costs that row and nothing else, and
        // its name stays reserved for minting.
        { std::ofstream(store / "muse" / "c900.json") << "not json at all"; }
        CHECK(again->local_store_changes().size() == 1);
        const auto with_corrupt = again->list_sessions();
        CHECK(std::none_of(with_corrupt.value.begin(),
                           with_corrupt.value.end(),
                           [](const SessionSummary& r) {
                               return r.id == "cp4_muse_c900";
                           }));
        CHECK(again->create_provider_chat("muse").value.id ==
              "cp4_muse_c901");
        fs::remove(store / "muse" / "muse-main.json");
        CHECK(again->local_store_changes() ==
              std::vector<std::string>{"cp4_muse_muse-main"});
    }

    server.stop();
    fs::remove_all(store);
    std::printf("test_chat_providers: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
