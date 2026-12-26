#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "../../src/api/chat_widgets.h"

static int failures = 0;
static int checks = 0;
#define CHECK(cond)                                                \
    do {                                                           \
        ++checks;                                                  \
        if (!(cond)) {                                             \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__);  \
            ++failures;                                            \
        }                                                          \
    } while (0)

namespace cw = hanabi::chat_widgets;

int main() {
    // The published option shape, data as a JSON string and state wrapped
    // in a version, exactly as the gadget SDK documents it.
    auto widgets = cw::parse(R"([{"widget_id":"meal","kind":"option","title":"Which meal?",
        "data":"{\"options\":[\"Pasta\",\"Salad\",\"Soup\"]}",
        "state":{"version":3,"data":{"selectedText":"Salad"}}}])");
    CHECK(widgets.size() == 1);
    CHECK(widgets[0].kind == cw::Kind::Choices);
    CHECK(widgets[0].options.size() == 3 && widgets[0].options[1] == "Salad");
    CHECK(widgets[0].selected == "Salad" && widgets[0].version == 3);
    CHECK(widgets[0].title == "Which meal?");

    // HTML under a kind name nobody published still runs, because the
    // markup is the fact and the name isn't.
    widgets = cw::parse(R"([{"widget_id":"demo","kind":"whatever_the_server_calls_it",
        "title":"Live demo","data":{"html":"<button>+</button>","height":300},
        "state":{"count":2}}])");
    CHECK(widgets[0].kind == cw::Kind::Html);
    CHECK(widgets[0].html.find("button") != std::string::npos);
    CHECK(widgets[0].state_json.find("2") != std::string::npos);
    CHECK(cw::height(widgets[0], 560) > 300);
    CHECK(cw::height(widgets[0], 560, 410) > cw::height(widgets[0], 560, 200));
    CHECK(cw::height(widgets[0], 560, 99999) == cw::height(widgets[0], 560, 1200));

    // The 1 MB cap refuses the markup and keeps the card.
    const std::string big = "<p>" + std::string(cw::kHtmlCap + 10, 'x') + "</p>";
    widgets = cw::parse(cw::json::array({cw::json{{"widget_id", "big"},
                                                  {"kind", "html"},
                                                  {"data", {{"html", big}}}}}).dump());
    CHECK(widgets[0].kind == cw::Kind::Html && widgets[0].html.empty());
    CHECK(widgets[0].html_too_big);

    // A Space card knows where its Space lives on the loopback bridge.
    widgets = cw::parse(R"([{"widget_id":"s","kind":"space_build_completed",
        "hanabi_base":"http://127.0.0.1:18610",
        "data":{"space_slug":"garden-clock","display_name":"Garden clock"}}])");
    CHECK(widgets[0].kind == cw::Kind::Space);
    CHECK(widgets[0].title == "Garden clock" && widgets[0].action_label == "Open");
    CHECK(widgets[0].action_url ==
          "http://127.0.0.1:18610/spaces/garden-clock/index.html");

    // Hotels keep the nested price; flights name both ends; list rows keep
    // their family and their tap.
    widgets = cw::parse(R"([{"widget_id":"h","kind":"hotel_results","data":{
        "location":"Kyoto","trip":{"check_in":"Mar 3","check_out":"Mar 6"},
        "hotels":[{"name":"Machiya House","room_name":"Garden room",
                   "total_price":{"amount":"612","currency":"USD"}}]}}])");
    CHECK(widgets[0].kind == cw::Kind::List && widgets[0].title == "Hotels in Kyoto");
    CHECK(widgets[0].rows.size() == 1 && widgets[0].rows[0].glyph == "travel");
    CHECK(widgets[0].rows[0].subtitle.find("$612") != std::string::npos);
    widgets = cw::parse(R"([{"widget_id":"l","kind":"list_card","title":"Today","data":{"items":[
        {"kind":"link","title":"Docs","url":"https://example.test/docs"},
        {"kind":"reply","title":"Book it","reply":"Book the garden room"},
        {"kind":"calendar","title":"Dentist","subtitle":"2:30 PM"},
        {"kind":"email","title":"Lease","subtitle":"Landlord"},
        {"title":"Plain","subtitle":"Two","third_line":"Three"}]}}])");
    CHECK(widgets[0].rows.size() == 5);
    CHECK(widgets[0].rows[0].glyph == "link" && widgets[0].rows[1].glyph == "reply");
    CHECK(widgets[0].rows[2].glyph == "calendar" && widgets[0].rows[3].glyph == "mail");
    CHECK(widgets[0].rows[1].reply == "Book the garden room");
    CHECK(widgets[0].rows[4].detail == "Three");

    // Agenda warnings, places with coordinates, pictures, an idea, a control.
    widgets = cw::parse(R"([{"widget_id":"a","kind":"agenda","data":{"items":[
        {"title":"Flight lands","subtitle":"9:10 AM","warning":true}]}},
      {"widget_id":"m","kind":"map_card","data":{"places":[
        {"name":"Fushimi Inari","lat":34.96,"lng":135.77}]}},
      {"widget_id":"p","kind":"image_options","data":{"multi_select":true,"images":[
        {"label":"Dawn"},{"label":"Dusk"},{"label":"Noon"},{"label":"Rain"},{"label":"Extra"}]}},
      {"widget_id":"i","kind":"idea_card","data":{"title":"Ferry tracker","description":"Live boats"}},
      {"widget_id":"n","kind":"navigation","data":{"target":"settings","label":"Open Settings"}}])");
    CHECK(widgets[0].kind == cw::Kind::Agenda && widgets[0].rows[0].warning);
    CHECK(widgets[1].kind == cw::Kind::Places);
    CHECK(widgets[1].rows[0].url.find("maps.apple.com") != std::string::npos);
    CHECK(widgets[2].kind == cw::Kind::Pictures && widgets[2].pictures.size() == 4);
    CHECK(widgets[2].multi);
    CHECK(widgets[3].kind == cw::Kind::Idea && !widgets[3].action_text.empty());
    CHECK(widgets[4].kind == cw::Kind::Control && widgets[4].action_target == "settings");

    // Nothing unknown vanishes. A briefing and a kind from the future both
    // keep a title and their readable fields, and neither prints an id or
    // an address as if it were reading matter.
    widgets = cw::parse(R"([{"widget_id":"x","kind":"letter_briefing","data":{
        "title":"Your morning","weather":"Rain by noon","unread_count":4,
        "internal_id":"abc","source_url":"https://example.test/x"}},
      {"widget_id":"y","kind":"quantum_cart_v9","fallback_text":"Three things held",
       "data":{"total":"$42"}}])");
    CHECK(widgets.size() == 2 && widgets[0].title == "Your morning");
    CHECK(widgets[0].fields.size() == 2);
    CHECK(widgets[1].title == "Quantum Cart V9" && widgets[1].fallback == "Three things held");
    for (const auto& w : widgets) CHECK(cw::height(w, 560) > 40);

    // Malformed input is no cards, never a crash or a half card.
    CHECK(cw::parse("").empty() && cw::parse("nope").empty());
    CHECK(cw::parse(R"({"kind":"option"})").empty());
    CHECK(cw::parse(R"([7,"x",null])").empty());

    // State survives a restart: written to disk under a hashed key, read
    // back by a cache that has never seen it, and refused when it's a
    // database rather than a checklist.
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "hanabi-widget-test";
    std::filesystem::remove_all(dir);
    setenv("HANABI_WIDGET_STATE_DIR", dir.c_str(), 1);
    const std::string key = cw::state_key("cp4_muse_c1", "demo");
    CHECK(key.size() == 16 && key != cw::state_key("cp4_muse_c2", "demo"));
    CHECK(cw::save_state(key, "demo", R"({"count":3,"note":"hi"})", 1));
    CHECK(std::filesystem::exists(dir / (key + ".json")));
    cw::state_cache().clear();  // a fresh launch
    CHECK(cw::load_state(key, "{}").find("3") != std::string::npos);
    CHECK(cw::load_state(cw::state_key("s", "fresh"), R"({"a":1})") == R"({"a":1})");
    CHECK(!cw::save_state(key, "demo", "not json"));
    CHECK(!cw::save_state(key, "demo",
                          cw::json{{"x", std::string(cw::kStateCap + 1, 'x')}}.dump()));

    // The sandbox line: the document itself and nothing it asks for.
    CHECK(cw::navigation_allowed("about:blank", false));
    CHECK(cw::navigation_allowed("about:srcdoc", false));
    CHECK(!cw::navigation_allowed("https://example.test/", false));
    CHECK(!cw::navigation_allowed("http://127.0.0.1:18610/v1/chat/completions", false));
    CHECK(!cw::navigation_allowed("file:///etc/passwd", false));
    CHECK(!cw::navigation_allowed("about:blank", true));  // no form submission
    CHECK(std::string(cw::content_rules()).find("block") != std::string::npos);
    const std::string bridge = cw::bridge_script(R"({"count":3})");
    CHECK(bridge.find("getState") != std::string::npos);
    CHECK(bridge.find("setState") != std::string::npos);
    CHECK(bridge.find("reportHeight") != std::string::npos);
    CHECK(bridge.find("count") != std::string::npos);
    // State that isn't an object can't smuggle script into the bridge.
    CHECK(cw::bridge_script("]; malicious() //").find("malicious") == std::string::npos);

    std::printf("chat widgets: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
