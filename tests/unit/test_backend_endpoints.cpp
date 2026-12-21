// The local endpoint file: finding it, refusing what's wrong with it in
// plain words, and choosing which endpoint a launch starts on.

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "../../src/api/backend_endpoints.h"

static int g_failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);     \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

namespace fs = std::filesystem;
using namespace api;

static const char* kGood = R"({
  "default_endpoint": "staging",
  "endpoints": [
    {"id":"live","name":"Live","type":"journal","host":"socket.example",
     "mint_host":"mint.example","verifier":"service:example.prod",
     "app_id":"1234567890123456","web_origin":"web.example","web_verifier":"service:example.web",
     "credential_kind":"example_token","mint_path":"/mint?v={verifier}&ttl={validity}",
     "web_base_url":"https://app.example"},
    {"id":"staging","name":"Staging","host":"staging.example:8443",
     "mint_host":"mint.example","verifier":"service:example.rc",
     "proxy_host":"127.0.0.1","proxy_port":10055,"validity_secs":3600},
    {"id":"local","name":"Local HTTP","type":"http",
     "base_url":"http://127.0.0.1:8787","token":"local-only"}
  ]
})";

static void write(const fs::path& path, const std::string& body) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << body;
}

int main() {
    std::printf("test_backend_endpoints\n");

    const BackendSettings good = parse_backend_settings(kGood, "/tmp/x/.settings.json");
    CHECK(good.present && good.error.empty());
    CHECK(good.endpoints.size() == 3);
    CHECK(good.default_endpoint == "staging");
    const BackendEndpoint* live = good.find("live");
    CHECK(live != nullptr);
    if (live != nullptr) {
        CHECK(live->proxy_host == "127.0.0.1" && live->proxy_port == 10054);
        CHECK(live->validity_secs == 10800);
        const auto auth = live->auth_config();
        CHECK(auth.configured() && auth.host == "socket.example");
        CHECK(auth.app_id == "1234567890123456");
        CHECK(journal::ws_chat_url(auth).find("&app_id=1234567890123456&") !=
              std::string::npos);
        CHECK(auth.web_origin == "web.example" && auth.web_verifier == "service:example.web");
        CHECK(auth.credential_kind == "example_token");
        CHECK(auth.mint_path == "/mint?v={verifier}&ttl={validity}");
        CHECK(auth.credential_header == "x-hanabi-credential");
    }
    CHECK(good.find("local") != nullptr &&
          good.find("local")->type == "http");
    // Repointing an id is a different cache, not the old host's catalog.
    BackendEndpoint moved = *live;
    moved.host = "other.example";
    CHECK(moved.cache_key() != live->cache_key());

    // Selection: override, then the remembered choice, then the default.
    CHECK(select_backend_endpoint(good, "live", "").id == "live");
    CHECK(select_backend_endpoint(good, "mock", "").id == "mock");
    CHECK(select_backend_endpoint(good, "gone", "").id == "staging");
    CHECK(select_backend_endpoint(good, "live", "default").id == "staging");
    CHECK(select_backend_endpoint(good, "live", "mock").id == "mock");
    const auto bad_override = select_backend_endpoint(good, "live", "nope");
    CHECK(bad_override.id.empty() && !bad_override.error.empty());

    // No default means the first endpoint; mock is a legal default.
    const auto first = parse_backend_settings(
        R"({"endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://127.0.0.1:1"}]})",
        "p");
    CHECK(first.error.empty() && first.default_endpoint == "a");
    const auto mock = parse_backend_settings(
        R"({"default_endpoint":"mock","endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://127.0.0.1:1"}]})",
        "p");
    CHECK(mock.error.empty() && select_backend_endpoint(mock, "", "").id == "mock");

    // The read-only layout to open at startup. Empty is no import, the path
    // is kept exactly as written, and it survives a refusal elsewhere in the
    // file so a typo in an endpoint doesn't also cost the reader a window.
    const auto layout = parse_backend_settings(
        R"({"layout_file":"~/layouts/main.json","endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://127.0.0.1:1"}]})",
        "p");
    CHECK(layout.error.empty() && layout.layout_file == "~/layouts/main.json");
    const auto layout_bad_endpoint = parse_backend_settings(
        R"({"layout_file":"~/layouts/main.json","endpoints":[{"id":"a","name":"A","host":"https://secret.example/x","mint_host":"m.example","verifier":"v"}]})",
        "p");
    CHECK(!layout_bad_endpoint.error.empty() &&
          layout_bad_endpoint.layout_file == "~/layouts/main.json");
    CHECK(good.layout_file.empty());


    // Appearance in the same file. Aliases land on this store's spelling,
    // a bad key is dropped without costing the backend or the other keys,
    // and no sentence repeats what the reader wrote.
    const auto look = parse_backend_settings(
        R"({"theme":"night","background_kind":"shader","shader_preset":"lavaLamp",)"
        R"("text_scale":0.9,"icon_theme":"faces",)"
        R"("per_thread_themes":{"t1":"day","t2":"win95","t3":"inherit"},)"
        R"("endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://127.0.0.1:1"}]})",
        "p");
    CHECK(look.error.empty() && look.appearance_error.empty());
    CHECK(look.appearance.theme && *look.appearance.theme == "dark");
    CHECK(look.appearance.background_kind &&
          *look.appearance.background_kind == "shader");
    CHECK(look.appearance.shader_preset &&
          *look.appearance.shader_preset == "lava");
    CHECK(look.appearance.text_scale && *look.appearance.text_scale == 0.9);
    CHECK(look.appearance.icon_theme && *look.appearance.icon_theme == "faces");
    CHECK(look.appearance.per_thread_themes &&
          look.appearance.per_thread_themes->at("t1") == "light" &&
          look.appearance.per_thread_themes->at("t2") == "win95+light" &&
          look.appearance.per_thread_themes->at("t3").empty());

    const auto look_bad = parse_backend_settings(
        R"({"theme":"secret-theme","text_scale":90,"icon_theme":"faces",)"
        R"("per_thread_themes":{"t1":"day","t2":"secret-theme"},)"
        R"("layout_file":"~/layouts/main.json",)"
        R"("endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://127.0.0.1:1"}]})",
        "p");
    CHECK(look_bad.error.empty() && look_bad.endpoints.size() == 1);
    CHECK(look_bad.layout_file == "~/layouts/main.json");
    CHECK(!look_bad.appearance_error.empty() &&
          look_bad.appearance_error.find("secret") == std::string::npos);
    CHECK(!look_bad.appearance.theme && !look_bad.appearance.text_scale);
    CHECK(look_bad.appearance.icon_theme &&
          *look_bad.appearance.icon_theme == "faces");
    CHECK(look_bad.appearance.per_thread_themes &&
          look_bad.appearance.per_thread_themes->size() == 1 &&
          look_bad.appearance.per_thread_themes->at("t1") == "light");
    // A percent is the likely typo, and the sentence says which number
    // the reader meant rather than clamping their text to double size.
    const auto look_percent = parse_backend_settings(
        R"({"text_scale":90,"endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"}]})",
        "p");
    CHECK(look_percent.appearance_error.find("0.9") != std::string::npos);
    for (const auto& preset : hanabi::theme_presets::kPresets) {
        const auto one = parse_backend_settings(
            std::string("{\"theme\":\"") + preset.key +
                "\",\"per_thread_themes\":{\"t\":\"" + preset.key +
                "\"},\"endpoints\":[{\"id\":\"a\",\"name\":\"A\",\"type\":\"http\",\"base_url\":\"http://x.example\"}]}",
            "p");
        CHECK(one.appearance_error.empty() && one.appearance.theme &&
              *one.appearance.theme == preset.key &&
              one.appearance.per_thread_themes->count("t"));
    }
    for (const char* shader : {"flock", "beachDay", "starChart", "northlight",
                               "deepCurrent", "fogline", "tidalReef", "silkLoom",
                               "testCard"}) {
        const auto one = parse_backend_settings(
            std::string("{\"shader_preset\":\"") + shader +
                "\",\"endpoints\":[{\"id\":\"a\",\"name\":\"A\",\"type\":\"http\",\"base_url\":\"http://x.example\"}]}",
            "p");
        CHECK(one.appearance_error.empty() && one.appearance.shader_preset);
    }
    // Transparency isn't a key, because nothing here could draw it. An
    // unknown top-level key is refused the way every other one is.
    CHECK(!parse_backend_settings(
               R"({"window_transparency":80,"endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"}]})",
               "p")
               .error.empty());
    // Appearance survives a refused endpoint, the way the layout does.
    const auto look_bad_endpoint = parse_backend_settings(
        R"({"theme":"day","endpoints":[{"id":"a","name":"A","host":"https://secret.example/x","mint_host":"m.example","verifier":"v"}]})",
        "p");
    CHECK(!look_bad_endpoint.error.empty() && look_bad_endpoint.appearance.theme &&
          *look_bad_endpoint.appearance.theme == "light");

    // Every malformed shape says what's wrong, and none repeats a value
    // that could be a host, an id or a token.
    const char* bad_files[] = {
        "{",
        "[]",
        R"({"endpoints":[]})",
        R"({"endpoints":{}})",
        R"({"surprise":1,"endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"https://secret.example/x","mint_host":"m.example","verifier":"v"}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"h.example","mint_host":"m.example","verifier":"v","app_id":"12x34"}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"h.example","mint_host":"m.example","verifier":"v","app_id":123}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"h.example","mint_host":"m.example"}]})",
        R"({"endpoints":[{"id":"mock","name":"A","type":"http","base_url":"http://x.example"}]})",
        R"({"endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"},{"id":"a","name":"B","type":"http","base_url":"http://y.example"}]})",
        R"({"default_endpoint":"gone","endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"}]})",
        R"({"endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example","host":"h.example"}]})",
        R"({"endpoints":[{"id":"a","name":"A","type":"carrier-pigeon","base_url":"http://x.example"}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"h.example","mint_host":"m.example","verifier":"v","proxy_port":70000}]})",
        R"({"endpoints":[{"id":"a","name":"A","type":"http","base_url":"127.0.0.1:8787","token":"secret-token"}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"h.example","mint_host":"m.example","verifier":"v","web_origin":"web.example"}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"h.example","mint_host":"m.example","verifier":"v","credential_header":"bad header"}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"h.example","mint_host":"m.example","verifier":"v","mint_path":"/mint"}]})",
        R"({"layout_file":42,"endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"}]})",
    };
    for (const char* text : bad_files) {
        const BackendSettings bad = parse_backend_settings(text, "/tmp/x/.settings.json");
        CHECK(bad.present && !bad.error.empty() && bad.endpoints.empty());
        CHECK(bad.error.find("secret") == std::string::npos);
        CHECK(bad.error.find("12x34") == std::string::npos);
    }

    // Search order on a real little tree: cwd, executable parent, then the
    // repo roots. An explicit path stands alone, missing or not.
    const fs::path root = fs::temp_directory_path() / "hanabi-endpoints-test";
    fs::remove_all(root);
    write(root / "repo/.git/HEAD", "ref: x\n");
    write(root / "repo/.settings.json",
          R"({"endpoints":[{"id":"repo","name":"Repo","type":"http","base_url":"http://127.0.0.1:1"}]})");
    write(root / "repo/output/.keep", "");
    write(root / "elsewhere/.keep", "");
    const auto candidates = backend_settings_candidates(
        root / "elsewhere", root / "repo/output");
    CHECK(candidates.size() == 3);
    if (candidates.size() == 3) {
        CHECK(candidates[0] == fs::weakly_canonical(root / "elsewhere/.settings.json"));
        CHECK(candidates[1] == fs::weakly_canonical(root / "repo/output/.settings.json"));
        CHECK(candidates[2] == fs::weakly_canonical(root / "repo/.settings.json"));
    }
    CHECK(load_backend_settings(root / "elsewhere", root / "repo/output")
              .default_endpoint == "repo");
    write(root / "repo/output/.settings.json",
          R"({"endpoints":[{"id":"exe","name":"Exe","type":"http","base_url":"http://127.0.0.1:1"}]})");
    CHECK(load_backend_settings(root / "elsewhere", root / "repo/output")
              .default_endpoint == "exe");
    write(root / "elsewhere/.settings.json",
          R"({"endpoints":[{"id":"cwd","name":"Cwd","type":"http","base_url":"http://127.0.0.1:1"}]})");
    CHECK(load_backend_settings(root / "elsewhere", root / "repo/output")
              .default_endpoint == "cwd");
    CHECK(!load_backend_settings(root / "elsewhere", root / "repo/output",
                                 (root / "missing.json").string())
               .present);
    fs::remove_all(root);

    // The environment still describes an endpoint when there's no file.
    setenv("HANABI_JOURNAL_HOST", "socket.example", 1);
    setenv("HANABI_JOURNAL_MINT_HOST", "mint.example", 1);
    setenv("HANABI_JOURNAL_VERIFIER", "service:example.prod", 1);
    setenv("HANABI_JOURNAL_APP_ID", "424242", 1);
    Config cfg;
    cfg.backend = "journal";
    const auto env = environment_endpoint(cfg);
    CHECK(env && env->id == "environment" && env->app_id == "424242");
    unsetenv("HANABI_JOURNAL_HOST");
    unsetenv("HANABI_JOURNAL_MINT_HOST");
    unsetenv("HANABI_JOURNAL_VERIFIER");
    // A settings endpoint that omits the id inherits the environment's;
    // one that names its own keeps it, whatever the environment says.
    {
        const BackendEndpoint* staging = good.find("staging");
        CHECK(staging != nullptr && staging->app_id.empty());
        CHECK(staging != nullptr &&
              staging->auth_config().app_id == "424242");
        CHECK(live != nullptr &&
              live->auth_config().app_id == "1234567890123456");
    }
    unsetenv("HANABI_JOURNAL_APP_ID");
    Config http;
    http.backend = "http";
    http.base_url = "http://127.0.0.1:8787";
    CHECK(environment_endpoint(http) &&
          environment_endpoint(http)->type == "http");
    CHECK(!environment_endpoint(Config{}));

    std::printf("%s\n", g_failures == 0 ? "OK" : "FAILED");
    return g_failures == 0 ? 0 : 1;
}
