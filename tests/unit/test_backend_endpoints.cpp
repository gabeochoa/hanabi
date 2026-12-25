// The local endpoint file: finding it, refusing what's wrong with it in
// plain words, and choosing which endpoint a launch starts on.

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "../../src/api/backend_endpoints.h"
#include "../../src/api/wire_names.h"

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
    // A stray top-level key was the one refusal that arrived before the
    // layout was read, so an edit that added one cost the windows too.
    // The endpoints still refuse, and the error still names the key.
    const auto layout_stray_key = parse_backend_settings(
        R"({"layout_file":"~/layouts/main.json","theme":"night","wire_names":{},)"
        R"("endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://127.0.0.1:1"}]})",
        "p");
    CHECK(layout_stray_key.error.find("unknown top-level key") != std::string::npos);
    CHECK(layout_stray_key.endpoints.empty());
    CHECK(layout_stray_key.layout_file == "~/layouts/main.json");
    CHECK(layout_stray_key.appearance.theme &&
          *layout_stray_key.appearance.theme == "dark");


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

    // Plugin stores ride in the same local file, because a store token
    // belongs somewhere gitignored rather than in exported settings.
    const auto with_stores = parse_backend_settings(
        R"({"stores":[{"url":"https://Example.com/store/","token":"local-only"},)"
        R"({"url":"http://127.0.0.1:8791"}],)"
        R"("endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"}]})",
        "p");
    CHECK(with_stores.error.empty() && with_stores.stores.size() == 2);
    CHECK(with_stores.stores[0].url == "https://example.com/store");
    CHECK(with_stores.stores[0].token == "local-only" && with_stores.stores[1].token.empty());

    // A web panel on its own is a whole settings file. That's what lets a
    // fresh clone open a page beside the sample data, and it's why the
    // parser doesn't demand a backend nobody described. A shared link's
    // fragment and query survive, because they're often the link.
    const auto panel_only = parse_backend_settings(
        R"({"web_panels":[{"id":"notes","name":"Notes",)"
        R"("url":"https://notes.example.com/spaces/abc?view=threads#latest"}]})",
        "p");
    CHECK(panel_only.error.empty() && panel_only.web_panels_error.empty());
    CHECK(panel_only.endpoints.empty() && panel_only.web_panels.size() == 1);
    CHECK(panel_only.web_panels[0].width == 920 &&
          panel_only.web_panels[0].placement == "panel");
    CHECK(panel_only.web_panels[0].url.find("#latest") != std::string::npos);
    CHECK(panel_only.web_panel("notes") != nullptr &&
          panel_only.web_panel("gone") == nullptr);
    const auto local_panel = parse_backend_settings(
        R"({"web_panels":[{"id":"dev","name":"Dev","url":"http://127.0.0.1:8792/a",)"
        R"("width":640}],)"
        R"("endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"}]})",
        "p");
    CHECK(local_panel.error.empty() && local_panel.web_panels.size() == 1 &&
          local_panel.web_panels[0].width == 640);

    // A bad panel row drops that row. The backend the reader configured
    // keeps working, the good panels keep opening, and no sentence repeats
    // the address that was wrong.
    const auto mixed = parse_backend_settings(
        R"({"web_panels":[)"
        R"({"id":"clear","name":"Clear","url":"http://secret.example.com/"},)"
        R"({"id":"notes","name":"Notes","url":"https://notes.example.com/"},)"
        R"({"id":"notes","name":"Again","url":"https://again.example.com/"},)"
        R"({"id":"creds","name":"Creds","url":"https://user:secret@x.example.com/"},)"
        R"({"id":"wide","name":"Wide","url":"https://x.example.com/","width":4000},)"
        R"({"id":"odd","name":"Odd","url":"https://x.example.com/","placement":"dock"},)"
        R"({"id":"scheme","name":"Scheme","url":"file:///etc/hosts"}],)"
        R"("endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"}]})",
        "p");
    CHECK(mixed.error.empty() && mixed.endpoints.size() == 1);
    CHECK(mixed.web_panels.size() == 1 && mixed.web_panels[0].id == "notes");
    CHECK(!mixed.web_panels_error.empty() &&
          mixed.web_panels_error.find("secret") == std::string::npos);
    // Links are a panel's sidebar rows, in the file's order. A panel with
    // none keeps its own row, so an existing file doesn't have to change.
    CHECK(panel_only.web_panels[0].links.empty());
    const auto linked = parse_backend_settings(
        R"({"web_panels":[{"id":"notes","name":"Notes",)"
        R"("url":"https://notes.example.com/deep?x=1","links":[)"
        R"({"id":"home","name":"Home","path":"/"},)"
        R"({"id":"new","name":"New chat","path":"/thread/new"},)"
        R"({"id":"spaces","name":"Spaces","path":"/spaces"}]}]})",
        "p");
    CHECK(linked.error.empty() && linked.web_panels_error.empty());
    CHECK(linked.web_panels.size() == 1 && linked.web_panels[0].links.size() == 3);
    if (linked.web_panels.size() == 1 && linked.web_panels[0].links.size() == 3) {
        CHECK(linked.web_panels[0].links[1].name == "New chat" &&
              linked.web_panels[0].links[1].path == "/thread/new");
        CHECK(linked.web_panels[0].link("spaces") != nullptr &&
              linked.web_panels[0].link("gone") == nullptr);
    }
    // One link id means one thing per panel, not one thing in the file.
    const auto two_panels = parse_backend_settings(
        R"({"web_panels":[)"
        R"({"id":"a","name":"A","url":"https://a.example/",)"
        R"("links":[{"id":"home","name":"Home","path":"/"}]},)"
        R"({"id":"b","name":"B","url":"https://b.example/",)"
        R"("links":[{"id":"home","name":"Home","path":"/"}]}]})",
        "p");
    CHECK(two_panels.web_panels.size() == 2 && two_panels.web_panels_error.empty());

    // A bad link drops its panel the way a bad row drops itself: the rest
    // of the file applies, and no sentence repeats what was wrong. The
    // path cases are the ones that matter. A route may name a page of the
    // panel's own service and nothing else, so another host, a query, a
    // fragment and a relative path all refuse.
    const char* bad_links[] = {
        R"("links":"home")",
        R"("links":[7])",
        R"("links":[{"id":"home","name":"Home","path":"/","url":"https://secret.example/"}])",
        R"("links":[{"id":"home","name":"Home"}])",
        R"("links":[{"id":"home","name":"","path":"/"}])",
        R"("links":[{"id":"ho me","name":"Home","path":"/"}])",
        R"("links":[{"id":"home","name":"Home","path":"/"},
                     {"id":"home","name":"Again","path":"/away"}])",
        R"("links":[{"id":"home","name":"Home","path":"home"}])",
        R"("links":[{"id":"home","name":"Home","path":"//secret.example/x"}])",
        R"("links":[{"id":"home","name":"Home","path":"https://secret.example/x"}])",
        R"("links":[{"id":"home","name":"Home","path":"/callback?code=secret"}])",
        R"("links":[{"id":"home","name":"Home","path":"/#secret"}])",
        R"("links":[{"id":"home","name":"Home","path":7}])",
    };
    for (const char* bad : bad_links) {
        const auto held = parse_backend_settings(
            std::string(R"({"web_panels":[{"id":"notes","name":"Notes",)") +
                R"("url":"https://notes.example.com/",)" + bad +
                R"(},{"id":"mail","name":"Mail","url":"https://mail.example/"}],)" +
                R"("endpoints":[{"id":"a","name":"A","type":"http",)"
                R"("base_url":"http://x.example"}]})",
            "p");
        CHECK(held.error.empty() && held.endpoints.size() == 1);
        CHECK(held.web_panels.size() == 1 && held.web_panels[0].id == "mail");
        CHECK(!held.web_panels_error.empty() &&
              held.web_panels_error.find("secret") == std::string::npos);
    }
    // A default for endpoints that aren't there is still a mistake.
    CHECK(!parse_backend_settings(R"({"default_endpoint":"a"})", "p").error.empty());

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
        R"({"endpoints":[{"id":"a","name":"A","type":"carrier-pigeon"}]})",
        R"({"endpoints":[{"id":"a","name":"A","type":"carrier-pigeon","host":"h.example","mint_host":"m.example","verifier":"v","base_url":"http://x.example"}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"h.example","mint_host":"m.example","verifier":"v","proxy_port":70000}]})",
        R"({"endpoints":[{"id":"a","name":"A","type":"http","base_url":"127.0.0.1:8787","token":"secret-token"}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"h.example","mint_host":"m.example","verifier":"v","web_origin":"web.example"}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"h.example","mint_host":"m.example","verifier":"v","credential_header":"bad header"}]})",
        R"({"endpoints":[{"id":"a","name":"A","host":"h.example","mint_host":"m.example","verifier":"v","mint_path":"/mint"}]})",
        R"({"stores":[{"url":"http://secret.example/store","token":"secret-token"}],"endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"}]})",
        R"({"stores":[{"url":"https://x.example","surprise":1}],"endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"}]})",
        R"({"layout_file":42,"endpoints":[{"id":"a","name":"A","type":"http","base_url":"http://x.example"}]})",
    };
    for (const char* text : bad_files) {
        const BackendSettings bad = parse_backend_settings(text, "/tmp/x/.settings.json");
        CHECK(bad.present && !bad.error.empty() && bad.endpoints.empty());
        CHECK(bad.error.find("secret") == std::string::npos);
        CHECK(bad.error.find("12x34") == std::string::npos);
    }

    // A legacy type spelling settles by the fields, in both directions,
    // and the error for a shapeless row says how to fix it without
    // repeating the spelling the reader wrote.
    const auto legacy = parse_backend_settings(
        R"({"endpoints":[{"id":"a","name":"A","type":"older-socket-name","host":"h.example","mint_host":"m.example","verifier":"v"},)"
        R"({"id":"b","name":"B","type":"older-rest-name","base_url":"http://x.example"}]})",
        "p");
    CHECK(legacy.error.empty() && legacy.endpoints.size() == 2);
    CHECK(legacy.endpoints[0].type == "journal" &&
          legacy.endpoints[1].type == "http");
    // The cache a launch wrote under the older spelling is still found.
    CHECK(legacy.endpoints[0].cache_key() ==
          "endpoint:a:older-socket-name:h.example");
    const auto shapeless = parse_backend_settings(
        R"({"endpoints":[{"id":"a","name":"A","type":"older-socket-name"}]})", "p");
    CHECK(shapeless.error.find("doesn't describe a usable endpoint") !=
              std::string::npos &&
          shapeless.error.find("mint_host") != std::string::npos &&
          shapeless.error.find("older-socket-name") == std::string::npos);

    // Deployment spellings ride the endpoint, and an older appearance
    // loads without an error to toast.
    const auto wired = parse_backend_settings(
        R"({"theme":"older-night","icon_theme":"older-icons","per_thread_themes":{"t":"olderword"},)"
        R"("endpoints":[{"id":"a","name":"A","type":"older","host":"h.example","mint_host":"m.example","verifier":"v",)"
        R"("credential_kind":"example_auth","wire_names":{"viewer":"viewer_x","person_id":"uid"},)"
        R"("wire_queries":{"HanabiViewerSpaces":"query Old { viewer_x { id } }"},)"
        R"("link_preview_urls":{"diff":"https://tracker.example/{id}"},"file_image_path":"/api/picture"}]})","p");
    CHECK(wired.error.empty() && wired.appearance_error.empty());
    CHECK(wired.appearance.theme && *wired.appearance.theme == "paper-night");
    CHECK(wired.appearance.icon_theme && *wired.appearance.icon_theme == "faces");
    CHECK(wired.endpoints[0].auth_config().credential_kind == "example_auth");
    CHECK(wired.endpoints[0].auth_config().wire_names.at("viewer") == "viewer_x");
    const std::string sent = wire_names::graphql_body(
        R"({"query_text":"query HanabiViewerSpaces { viewer { person_id } }","variables":"{\"person_id\":\"7\"}"})",
        wired.endpoints[0].wire_names, wired.endpoints[0].wire_queries);
    CHECK(sent.find("viewer_x") != std::string::npos && sent.find("uid") != std::string::npos);
    const auto back = wire_names::translate(nlohmann::json::parse(R"({"viewer_x":{"uid":"7"}})"),
        wire_names::reversed(wired.endpoints[0].wire_names), false);
    CHECK(back["viewer"]["person_id"] == "7");

    // A deployment's vocabulary beyond field names. Two server words can
    // mean one state, a machine-run title carries its data in the tail,
    // and one word can be both a node class and a field name -- the
    // value-only map is what keeps that last pair from renaming each
    // other. Prose that starts with a brace stays prose.
    const wire_names::Vocabulary vocab{
        {{"space_type", "group_type"}, {"automation", "acme_automation"},
         {"group_space", "acme_space"}},
        {{"acme", "automation"}},
        {{"machine_run_", "acme_run_"}},
        {{"container", "box"}}};
    const auto in = wire_names::inbound(
        nlohmann::json::parse(
            R"({"group_type":"acme","origin_application":"acme",)"
            R"("title":"acme_run_abc","host_class":"box",)"
            R"("container":{"namespace":"acme_space","id":"1"},)"
            R"("text":"{\"container\":\"box\"}"})"),
        vocab);
    CHECK(in["space_type"] == "automation");
    CHECK(in["origin_application"] == "automation");
    CHECK(in["title"] == "machine_run_abc");
    CHECK(in["host_class"] == "container");
    CHECK(in["container"]["namespace"] == "group_space");
    CHECK(in["text"] == "{\"container\":\"box\"}");
    const auto out = wire_names::outbound(in, vocab);
    CHECK(out["host_class"] == "box");
    CHECK(out["container"]["namespace"] == "acme_space");
    CHECK(out["title"] == "acme_run_abc");
    CHECK(wire_names::inbound_text("not json", vocab) == "not json");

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
