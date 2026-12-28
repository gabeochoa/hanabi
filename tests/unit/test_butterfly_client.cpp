// Butterfly discovery on the client side: the metadata comes out, the
// rest goes through the settings parser the local file already uses, and
// a Butterfly that doesn't answer is an error rather than sample data.
// The requests run against a real loopback server, because the token,
// the refusal and the reload are exactly the paths a fake would let
// this suite imagine. The daemon has its own suite; this one holds the
// client's half of the contract.

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

#include <httplib.h>

#include "../../src/api/butterfly_client.h"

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

using namespace api;

static bool holds(const std::string& s, const std::string& part) {
    return s.find(part) != std::string::npos;
}

static BackendSettings one_provider(const std::string& base,
                                    const std::string& extra = {}) {
    return parse_backend_settings(
        "{\"chat_providers\":[{\"id\":\"studio\",\"name\":\"Studio\",\"base_url\":\"" +
            base + "\",\"model\":\"m\"" + extra + "}]}",
        "p");
}

struct Server {
    httplib::Server svr;
    std::thread th;
    int port = 0;
    std::mutex mu;
    std::string document;
    std::string last_auth;
    std::string last_body;
    std::atomic<int> reloads{0};

    std::string url() const {
        return "http://127.0.0.1:" + std::to_string(port);
    }
    void start() {
        port = svr.bind_to_any_port("127.0.0.1");
        document =
            R"({"default_endpoint":null,"endpoints":[],"layout_file":"~/layouts/main.json",)"
            R"("appearance":{"theme":"night","text_scale":1.1},)"
            R"("web_panels":[],)"
            R"("chat_providers":[{"id":"ollama","name":"Ollama","kind":"openai_compat",)"
            R"("base_url":")" +
            url() +
            R"(/p/ollama/v1","model":"llama","api_key":"qq-secret-123"}],)"
            R"("butterfly":{"name":"desk-mac","version":1,)"
            R"("providers_dir":"/tmp/providers",)"
            R"("providers":[{"id":"ollama","name":"Ollama","kind":"openai_compat",)"
            R"("source":"providers_dir","ok":true,"detail":""}]}})";
        svr.Get("/api/butterfly/settings",
                [&](const httplib::Request& req, httplib::Response& res) {
                    std::lock_guard<std::mutex> lock(mu);
                    last_auth = req.get_header_value("Authorization");
                    res.set_content(document, "application/json");
                });
        svr.Post("/api/butterfly/test",
                 [&](const httplib::Request& req, httplib::Response& res) {
                     if (holds(req.body, "unreachable")) {
                         res.set_content(
                             R"({"ok":false,"detail":"nothing answered there","models":[]})",
                             "application/json");
                         return;
                     }
                     res.set_content(
                         R"({"ok":true,"detail":"the service answered","models":["llama","qwen"]})",
                         "application/json");
                 });
        svr.Post("/api/butterfly/providers",
                 [&](const httplib::Request& req, httplib::Response& res) {
                     std::lock_guard<std::mutex> lock(mu);
                     last_body = req.body;
                     if (holds(req.body, "bad-id")) {
                         res.status = 400;
                         res.set_content(
                             R"({"error":"that id isn't usable; the key Bearer qq-secret-123 stays out"})",
                             "application/json");
                         return;
                     }
                     // The save a later refetch has to see.
                     document =
                         R"({"chat_providers":[)"
                         R"({"id":"ollama","name":"Ollama","base_url":")" +
                         url() +
                         R"(/p/ollama/v1","model":"llama"},)"
                         R"({"id":"muse","name":"Muse","base_url":")" +
                         url() +
                         R"(/p/muse/v1","model":"muse-spark","send_chat_id":true}],)"
                         R"("butterfly":{"name":"desk-mac","version":1,)"
                         R"("providers_dir":"/tmp/providers","providers":[)"
                         R"({"id":"ollama","name":"Ollama","kind":"openai_compat","source":"providers_dir","ok":true},)"
                         R"({"id":"muse","name":"Muse","kind":"muse","source":"providers_dir","ok":true}]}})";
                     res.set_content(R"({"providers":[]})", "application/json");
                 });
        svr.Post("/api/butterfly/reload",
                 [&](const httplib::Request&, httplib::Response& res) {
                     ++reloads;
                     res.set_content(R"({"providers":[]})", "application/json");
                 });
        th = std::thread([&] { svr.listen_after_bind(); });
        svr.wait_until_ready();
    }
    void stop() {
        svr.stop();
        th.join();
    }
};

int main() {
    std::printf("test_butterfly_client\n");
    unsetenv("HANABI_SETTINGS_JSON");
    unsetenv("HANABI_BUTTERFLY_URL");
    unsetenv("HANABI_BUTTERFLY_TOKEN");

    // --- A private network is not the internet ------------------------
    // Plain http to the reader's own Tailscale node works, by name and
    // by address, at both ends of the range.
    for (const char* base :
         {"http://100.64.0.1:18620/p/ollama/v1",
          "http://100.127.255.254:18620/v1", "http://studio.ts.net:18620/v1",
          "http://desk-mac.tail1234.ts.net/v1", "http://STUDIO.TS.NET/v1"}) {
        const auto settings = one_provider(base);
        CHECK(settings.chat_providers.size() == 1);
        CHECK(settings.chat_providers_error.empty());
    }
    // Exactly that range and exactly that suffix. The addresses beside
    // 100.64/10, a household LAN, and names that only look like nodes
    // all keep the https rule.
    for (const char* base :
         {"http://100.63.255.255/v1", "http://100.128.0.1/v1",
          "http://100.64.0.999/v1", "http://192.168.1.5:11434/v1",
          "http://ts.net/v1", "http://studio.ts.net.example.com/v1",
          "http://-studio.ts.net/v1", "http://studio..ts.net/v1",
          "http://100.64.0.1.example.com/v1"}) {
        const auto settings = one_provider(base);
        CHECK(settings.chat_providers.empty());
        CHECK(holds(settings.chat_providers_error, "Tailscale"));
    }
    // The local chat id didn't move with the address rule. A node across
    // the tunnel gets the history, and nothing about how Hanabi files a
    // chat here.
    CHECK(one_provider("http://studio.ts.net/v1", R"(,"send_chat_id":true)")
              .chat_providers.empty());
    CHECK(one_provider("http://127.0.0.1:18620/v1", R"(,"send_chat_id":true)")
              .chat_providers.size() == 1);
    // And a panel didn't gain the exception either: a browser view with
    // its own login is a different promise from a completions address.
    const auto panel = parse_backend_settings(
        R"({"web_panels":[{"id":"dash","name":"Dash","url":"http://studio.ts.net/"}]})",
        "p");
    CHECK(panel.web_panels.empty() && !panel.web_panels_error.empty());

    // --- The document, without a socket ---------------------------------
    {
        std::string error;
        const auto settings = butterfly::parse_discovery(
            R"({"default_endpoint":"live","layout_file":"~/layouts/main.json",)"
            R"("theme":"night",)"
            R"("endpoints":[{"id":"live","name":"Live","type":"journal",)"
            R"("host":"socket.example","mint_host":"mint.example",)"
            R"("verifier":"service:example","proxy_host":"127.0.0.1",)"
            R"("proxy_port":18621}],)"
            R"("chat_providers":[)"
            // A Butterfly reached directly over the tunnel: the chat-id
            // flag goes, the service stays, and no key arrives either way.
            R"({"id":"far","name":"Far","base_url":"http://studio.ts.net:18620/p/muse/v1",)"
            R"("model":"m","send_chat_id":true,"api_key_env":"FAR_KEY"}],)"
            R"("butterfly":{"name":"studio","version":1,"providers_dir":"/p",)"
            R"("providers":[{"id":"live","name":"Live","kind":"pelican",)"
            R"("source":"settings","ok":true,"detail":""}]}})",
            "http://studio.ts.net:18620", &error);
        CHECK(settings && settings->error.empty());
        if (settings) {
            CHECK(settings->endpoints.size() == 1 &&
                  settings->endpoints[0].proxy_port == 18621);
            CHECK(settings->layout_file == "~/layouts/main.json");
            CHECK(settings->appearance.theme &&
                  *settings->appearance.theme == "dark");
            CHECK(settings->chat_providers.size() == 1 &&
                  !settings->chat_providers[0].send_chat_id &&
                  settings->chat_providers[0].api_key_env.empty());
        }
        CHECK(butterfly::state().connected);
        CHECK(butterfly::state().name == "studio");
        CHECK(butterfly::state().providers_dir == "/p");
        CHECK(butterfly::state().services.size() == 1 &&
              butterfly::state().services[0].kind == "pelican");
    }
    {
        // Nothing connected yet is a document too. The file parser never
        // had to say that, because a file with nothing in it isn't one
        // anybody wrote; onboarding is exactly where it happens.
        std::string error;
        const auto settings = butterfly::parse_discovery(
            R"({"default_endpoint":"","endpoints":[],"chat_providers":[],)"
            R"("web_panels":null,"stores":[],"layout_file":null,)"
            R"("butterfly":{"name":"desk-mac","version":1,"providers":[]}})",
            "http://127.0.0.1:18620", &error);
        CHECK(settings && settings->present && settings->error.empty());
        CHECK(settings && settings->endpoints.empty() &&
              settings->chat_providers.empty());
    }
    {
        // The legacy file Butterfly couldn't read isn't a quiet trip to
        // sample data, and the folder's services still ride along.
        std::string error;
        const auto settings = butterfly::parse_discovery(
            R"({"chat_providers":[{"id":"ollama","name":"Ollama",)"
            R"("base_url":"http://127.0.0.1:18620/p/ollama/v1","model":"m"}],)"
            R"("butterfly":{"name":"desk-mac","version":1,"providers":[],)"
            R"("detail":"the legacy settings file isn't readable JSON"}})",
            "http://127.0.0.1:18620", &error);
        CHECK(settings && holds(settings->error, "isn't readable JSON"));
        CHECK(settings && settings->chat_providers.size() == 1);
        CHECK(holds(butterfly::state().error, "isn't readable JSON"));
    }
    {
        // Machines and traces ride in Butterfly's metadata, and an older
        // Butterfly that sends neither still parses above.
        std::string error;
        const auto settings = butterfly::parse_discovery(
            R"({"butterfly":{"name":"Desk","version":1,"providers":[],)"
            R"("process":{"pid":4242,"uptime_seconds":700},)"
            R"("machines":[{"this_machine":true,"name":"Desk","icon":"home",)"
            R"("state":"ok","ok":true,"version":1,"platform":"darwin"},)"
            R"({"id":"studio","name":"Studio","icon":"cpu","state":"refused",)"
            R"("phase":"connect","ok":false,"trace_id":"bf-1234abcd",)"
            R"("detail":"the machine refused the connection"}],)"
            R"("traces":[{"trace_id":"bf-1234abcd","method":"GET",)"
            R"("path":"/api/butterfly/health","at":99}]}})",
            "http://127.0.0.1:18620", &error);
        CHECK(settings.has_value());
        const auto& state = butterfly::state();
        CHECK(state.pid == 4242 && state.uptime_seconds == 700);
        CHECK(state.machines.size() == 2 && state.machines[0].this_machine);
        CHECK(state.machines[1].state == "refused" &&
              state.machines[1].trace_id == "bf-1234abcd" &&
              state.machines[1].version == -1);
        CHECK(state.traces.size() == 1 && state.traces[0].at == 99);
    }
    {
        std::string error;
        CHECK(!butterfly::parse_discovery("not json", "http://x.example",
                                          &error));
        CHECK(holds(error, "isn't a discovery document"));
    }

    // --- The requests -----------------------------------------------------
    Server server;
    server.start();
    setenv("HANABI_BUTTERFLY_TOKEN", "reader-token", 1);
    {
        std::string error;
        // A trailing slash is how people paste an address.
        const auto settings =
            butterfly::fetch_settings(server.url() + "/", &error);
        CHECK(settings && settings->error.empty());
        if (settings) {
            CHECK(settings->chat_providers.size() == 1 &&
                  settings->chat_providers[0].api_key.empty());
            CHECK(settings->layout_file == "~/layouts/main.json");
            CHECK(settings->appearance.theme &&
                  settings->appearance.text_scale &&
                  *settings->appearance.text_scale > 1.0);
        }
        std::lock_guard<std::mutex> lock(server.mu);
        CHECK(server.last_auth == "Bearer reader-token");
    }
    {
        std::string detail;
        CHECK(butterfly::test_provider(R"({"kind":"openai_compat"})", &detail));
        CHECK(holds(detail, "llama") && holds(detail, "qwen"));
        CHECK(!butterfly::test_provider(R"({"id":"unreachable"})", &detail));
        CHECK(holds(detail, "nothing answered"));
    }
    {
        std::string error;
        CHECK(!butterfly::save_provider(R"({"id":"bad-id"})", &error));
        CHECK(holds(error, "that id isn't usable"));
        CHECK(!holds(error, "qq-secret-123"));
        CHECK(butterfly::save_provider(R"({"id":"muse","kind":"muse"})", &error));
        CHECK(butterfly::reload(&error));
        CHECK(server.reloads == 1);
        const auto fresh = butterfly::refetch(&error);
        CHECK(fresh && fresh->chat_providers.size() == 2);
        CHECK(fresh && fresh->chat_provider("muse") != nullptr &&
              fresh->chat_provider("muse")->send_chat_id);
        CHECK(butterfly::state().services.size() == 2);
    }
    server.stop();
    unsetenv("HANABI_BUTTERFLY_TOKEN");

    // --- A named Butterfly that isn't there --------------------------------
    {
        std::string error;
        CHECK(!butterfly::fetch_settings(server.url(), &error));
        CHECK(holds(error, "didn't answer"));
        CHECK(!butterfly::state().connected);
        CHECK(butterfly::state().url == server.url());
        // The launch shape main.cpp turns into the unavailable client:
        // present, no endpoints, the error standing. Sample data isn't
        // in it anywhere.
        setenv("HANABI_BUTTERFLY_URL", server.url().c_str(), 1);
        const auto launch = butterfly::launch_settings();
        CHECK(launch && launch->present && launch->endpoints.empty());
        CHECK(launch && holds(launch->error, "didn't answer"));
        unsetenv("HANABI_BUTTERFLY_URL");
        // An address with a credential in it is refused without being
        // repeated back.
        CHECK(!butterfly::fetch_settings(
            "http://reader:qq-secret-123@127.0.0.1:18620", &error));
        CHECK(!holds(error, "qq-secret-123"));
        CHECK(butterfly::state().url.empty());
    }

    std::printf("test_butterfly_client: %d checks, %d failures\n", checks,
                failures);
    return failures ? 1 : 0;
}
