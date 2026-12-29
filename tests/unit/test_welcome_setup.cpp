#include <cstdio>
#include <string>

#include "../../src/ui/welcome_setup.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace ws = hanabi::welcome_setup;

static bool has(const std::string& text, const char* piece) {
    return text.find(piece) != std::string::npos;
}

int main() {
    CHECK(ws::clamp_step(-3) == 0);
    CHECK(ws::clamp_step(2) == 2);
    CHECK(ws::clamp_step(99) == ws::kSteps - 1);

    // Sample data is a state, not a failure, and a chat service beside it
    // doesn't turn the sample threads into an agent's.
    ws::Backend b;
    b.sample = true;
    CHECK(ws::backend_row(b).tone == ws::Tone::Quiet);
    CHECK(has(ws::backend_row(b).detail, "No agent is connected"));
    b.chat_services = 2;
    CHECK(has(ws::backend_row(b).detail, "2 chat services"));
    CHECK(!ws::start_without_needs_sample(b));

    // A named backend reads by the reader's name in every state. The error
    // keeps the transport's own words, and a live answer outranks an old
    // error -- the loader can hold both after a refresh fails.
    b = {};
    b.name = "Studio";
    CHECK(ws::backend_row(b).tone == ws::Tone::Waiting);
    CHECK(ws::start_without_needs_sample(b));
    b.error = "the proxy refused the connection";
    CHECK(ws::backend_row(b).tone == ws::Tone::Attention);
    CHECK(has(ws::backend_row(b).detail, "Studio didn't answer"));
    CHECK(has(ws::backend_row(b).detail, "the proxy refused"));
    b.answered = true;
    CHECK(ws::backend_row(b).tone == ws::Tone::Ready);
    CHECK(!ws::start_without_needs_sample(b));

    // Models: sample threads have none to check, a transport without a
    // menu hasn't failed, and an unanswered ask waits rather than claiming
    // an empty list.
    ws::Models m;
    m.sample = true;
    CHECK(ws::model_row(m).tone == ws::Tone::Quiet);
    m = {};
    CHECK(has(ws::model_row(m).detail, "doesn't list its models"));
    m.listed = true;
    CHECK(ws::model_row(m).tone == ws::Tone::Waiting);
    m.error = "the socket closed";
    CHECK(ws::model_row(m).tone == ws::Tone::Attention);
    CHECK(has(ws::model_row(m).detail, "the socket closed"));

    // One model served by two harnesses is one choice, a harness that
    // isn't offered contributes nothing, and the server's default is named.
    api::ModelMenu menu;
    api::ModelMenuHarness native;
    native.harness = "native";
    native.models = {{"spark", "Spark", true, "high", {"high"}, false},
                     {"deep", "Deep", false, "high", {"high"}, false}};
    api::ModelMenuHarness other = native;
    other.harness = "other";
    api::ModelMenuHarness hidden;
    hidden.harness = "hidden";
    hidden.offered = false;
    hidden.models = {{"ghost", "Ghost", false, "high", {"high"}, false}};
    menu.harnesses = {native, other, hidden};
    m.error.clear();
    m.loaded = true;
    m.menu = &menu;
    CHECK(ws::model_row(m).tone == ws::Tone::Ready);
    CHECK(has(ws::model_row(m).detail, "2 models available"));
    CHECK(has(ws::model_row(m).detail, "default: Spark"));

    // A pin this backend offers is named as the reader's choice. One it
    // doesn't is the finding, because the first create would ask for it.
    m.chosen = "deep";
    CHECK(has(ws::model_row(m).detail, "your choice: Deep"));
    m.chosen = "ghost";
    CHECK(ws::model_row(m).tone == ws::Tone::Attention);
    CHECK(has(ws::model_row(m).detail, "isn't offered here"));
    m.chosen = "default";
    // A failed refresh leaves the last good menu standing, and says so.
    m.error = "timed out";
    CHECK(ws::model_row(m).tone == ws::Tone::Attention);
    CHECK(has(ws::model_row(m).detail, "last check didn't get through"));
    api::ModelMenu empty;
    m.error.clear();
    m.menu = &empty;
    CHECK(has(ws::model_row(m).detail, "no models"));

    // Notifications off in Hanabi isn't a macOS problem. Denied is, and an
    // unbundled build is neither.
    CHECK(ws::notification_row(false, 2).tone == ws::Tone::Quiet);
    CHECK(ws::notification_row(true, 1).tone == ws::Tone::Ready);
    CHECK(ws::notification_row(true, 2).tone == ws::Tone::Attention);
    CHECK(ws::notification_row(true, 3).tone == ws::Tone::Waiting);
    CHECK(ws::notification_row(true, 4).tone == ws::Tone::Quiet);
    CHECK(ws::notification_row(true, 0).tone == ws::Tone::Attention);

    // Capture only flags the grants its settings use. Accessibility isn't
    // setup's business while app text is off, and Screen Recording isn't
    // a problem beside a shortcut nobody turned on -- unless it's already
    // allowed, which is worth saying either way.
    CHECK(ws::app_text_row(false, 2).tone == ws::Tone::Quiet);
    CHECK(ws::app_text_row(true, 2).tone == ws::Tone::Attention);
    CHECK(ws::app_text_row(true, 1).tone == ws::Tone::Ready);
    CHECK(ws::screen_row(false, 2).tone == ws::Tone::Quiet);
    CHECK(ws::screen_row(false, 1).tone == ws::Tone::Ready);
    CHECK(ws::screen_row(true, 2).tone == ws::Tone::Attention);
    CHECK(ws::screen_row(true, 3).tone == ws::Tone::Waiting);

    // The summary doesn't call a choice a working feature.
    CHECK(ws::notification_summary(0, 1).tone == ws::Tone::Quiet);
    CHECK(ws::notification_summary(2, 2).tone == ws::Tone::Attention);
    CHECK(ws::notification_summary(2, 1).tone == ws::Tone::Ready);
    CHECK(ws::capture_summary(true, false, 2, 2, "Ctrl Shift 4").tone ==
          ws::Tone::Attention);
    CHECK(has(ws::capture_summary(true, true, 1, 2, "Ctrl Shift 4").detail,
              "still needs Accessibility"));
    CHECK(ws::capture_summary(true, true, 1, 1, "Ctrl Shift 4").tone ==
          ws::Tone::Ready);

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    return 1;
}
