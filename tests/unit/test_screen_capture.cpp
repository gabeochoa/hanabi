#include <cstdio>
#include <vector>

#include "../../src/ui/screen_capture.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace sc = hanabi::screen_capture;

int main() {
    // The window: the largest on-screen ordinary window of the app that was in front.
    const std::vector<sc::Window> ws{
        {1, 7, 0, true, 800, 600},   // the document
        {2, 7, 0, true, 1, 1},       // an invisible helper
        {3, 7, 25, true, 2000, 30},  // a menu/status layer, wider than everything
        {4, 7, 0, false, 1600, 1200},  // off screen
        {5, 9, 0, true, 3000, 2000},   // another app's
        {6, 7, 0, true, 900, 650},     // its bigger document window
    };
    const auto w = sc::frontmost(ws, 7);
    CHECK(w && w->id == 6);
    CHECK(!sc::frontmost(ws, 11));
    CHECK(!sc::frontmost({{8, 7, 0, true, 15, 400}}, 7));  // under 16 px a side

    // A flat frame is refused; two colours are a picture.
    std::vector<std::uint8_t> flat(4 * 4 * 4, 0);
    CHECK(sc::is_degenerate(flat.data(), flat.size(), 4, 4, 16));
    auto two = flat;
    two[4 * 5] = 255;  // one pixel differs
    CHECK(!sc::is_degenerate(two.data(), two.size(), 4, 4, 16));
    CHECK(sc::is_degenerate(nullptr, 0, 4, 4, 16));
    CHECK(sc::is_degenerate(flat.data(), 10, 4, 4, 16));  // short buffer
    // A big frame whose one different pixel the stride skips is still a picture.
    std::vector<std::uint8_t> big(4 * 400 * 400, 9);
    big[4 * (400 * 200 + 201) + 1] = 10;
    CHECK(!sc::is_degenerate(big.data(), big.size(), 400, 400, 1600));

    // The file name says what was photographed, never the window's title.
    CHECK(sc::file_name("Google Chrome") == "google-chrome-window.png");
    CHECK(sc::file_name("  Visual Studio Code!") == "visual-studio-code-window.png");
    CHECK(sc::file_name("") == "screenshot.png" && sc::file_name("\xe2\x9c\x93") == "screenshot.png");

    // Where it lands.
    CHECK(sc::destination_for(true, true) == sc::Destination::Session);
    CHECK(sc::destination_for(false, true) == sc::Destination::NewConversation);
    CHECK(sc::destination_for(true, false) == sc::Destination::Unsupported);

    // What a refusal says: a remedy for the two granting fixes, else the reason + the paste fallback.
    CHECK(sc::fixable_by_granting(sc::Failure::PermissionDenied) && sc::fixable_by_granting(sc::Failure::DegenerateFrame));
    CHECK(!sc::fixable_by_granting(sc::Failure::NoWindow));
    CHECK(sc::message(sc::Failure::PermissionDenied, "Hanabi").find("Screen Recording") != std::string::npos);
    CHECK(sc::message(sc::Failure::NoWindow, "Hanabi") ==
          std::string("There was no window in front to photograph. ") + sc::kFallback);
    CHECK(sc::message(sc::Failure::CaptureFailed, "Hanabi", "the stream stopped").find("(the stream stopped)") !=
          std::string::npos);
    // Only the first refusal of a launch pulls the reader to the front.
    CHECK(sc::activates_for_refusal(false) && !sc::activates_for_refusal(true));
    // App text: the file states the app and window once, then what the
    // window says. Layout stays out, a secure value never crosses, and a
    // tree past the caps says it was cut.
    const std::string text = sc::format_app_text(
        "Field Notes", "Spring planting list",
        {{0, "AXStaticText", "", "", "Spring planting list", true},
         {0, "AXGroup", "", "", "", true},
         {1, "AXStaticText", "", "", "Three beds and a greenhouse.", true},
         {1, "AXTextField", "", "First bed", "Tomatoes,\n basil", true},
         {1, "AXCheckBox", "Watered this morning", "", "1", true},
         {1, "AXSecureTextField", "", "Garden code", "not-a-real-secret", true},
         {1, "AXButton", "Archive", "", "", false}});
    CHECK(text.find("App: Field Notes\nWindow: Spring planting list\n") != std::string::npos);
    CHECK(text.find("Spring planting list", text.find("Text and controls")) == std::string::npos);
    CHECK(text.find("- Text: Three beds and a greenhouse.") != std::string::npos);
    CHECK(text.find("Text field \"First bed\": Tomatoes, basil") != std::string::npos);
    CHECK(text.find("Checkbox \"Watered this morning\" (checked)") != std::string::npos);
    CHECK(text.find("Secure text field \"Garden code\" (value not included)") != std::string::npos);
    CHECK(text.find("not-a-real-secret") == std::string::npos);
    CHECK(text.find("Button \"Archive\" (disabled)") != std::string::npos);
    CHECK(text.find("Group") == std::string::npos);
    std::vector<sc::AppTextNode> huge;
    for (int i = 0; i < 500; ++i)
        huge.push_back({0, "AXButton", "Button " + std::to_string(i), "", "", true});
    const std::string cut = sc::format_app_text("Browser", "Page", huge);
    CHECK(cut.size() <= sc::kAppTextMaxBytes + 128);
    CHECK(cut.find("[Truncated:") != std::string::npos);
    CHECK(sc::app_text_field("  a\n\n b\tc  ") == "a b c");
    CHECK(sc::app_text_role("AXDisclosureTriangle") == "Disclosure Triangle");
    CHECK(sc::app_text_file_name("Google Chrome") == "google-chrome-window.txt");
    const auto preview = sc::app_text_preview(text, 3);
    CHECK(preview.size() == 4 && preview[0] == "App: Field Notes" &&
          preview[3].find("more lines") != std::string::npos);

    // The helper only asks for what the settings use, and names exact panes.
    CHECK(sc::capture_permissions_needed(false).size() == 1);
    CHECK(sc::capture_permissions_needed(true).size() == 2);
    CHECK(sc::capture_permission_pane(sc::CapturePermission::Accessibility)
              .find("Privacy & Security") != std::string::npos);
    CHECK(sc::capture_permission_pane(sc::CapturePermission::Accessibility)
              .find("Accessibility") != std::string::npos);

    // A pair is the second reason Accessibility can be asked for, and
    // the helper says which reason brought it there.
    CHECK(sc::capture_permissions_needed(false, true).size() == 2);
    CHECK(std::string(sc::capture_permission_why(
              sc::CapturePermission::Accessibility, false, true))
              .find("modifier pair") != std::string::npos);
    CHECK(std::string(sc::capture_permission_why(
              sc::CapturePermission::Accessibility, true, false))
              .find("modifier pair") == std::string::npos);

    // Feedback: Reduce Motion outranks the two visual switches and
    // leaves the sound; no frame means no flash to place.
    const sc::Feedback wanted{true, true, true, sc::CaptureSound::Whoosh};
    CHECK(sc::feedback_for(wanted, false, true) == wanted);
    const auto reduced = sc::feedback_for(wanted, true, true);
    CHECK(reduced.sound && !reduced.flash && !reduced.animation);
    CHECK(!sc::feedback_for(wanted, false, false).flash);
    CHECK(sc::feedback_for(wanted, false, false).animation);
    CHECK(sc::capture_sound_parse("whoosh") == sc::CaptureSound::Whoosh);
    CHECK(sc::capture_sound_parse("nonsense") == sc::CaptureSound::Click);

    // The flight starts recognisable and ends on the thumbnail exactly,
    // because the arrival is the useful half.
    const auto start = sc::fly_start(1100.0f, 760.0f, 1520.0f, 960.0f);
    CHECK(start.width > 400.0f && start.x > 0.0f && start.y > 0.0f);
    CHECK(start.x + start.width < 1100.0f && start.y + start.height < 760.0f);
    const sc::FlyRect thumb{360.0f, 640.0f, 22.0f, 22.0f};
    const auto landed = sc::fly_rect(start, thumb, 1.0f);
    CHECK(landed.x == thumb.x && landed.y == thumb.y &&
          landed.width == thumb.width && landed.height == thumb.height);
    const auto midway = sc::fly_rect(start, thumb, 0.5f);
    CHECK(midway.width < start.width && midway.width > thumb.width);
    // Ease-out: halfway in time is well past halfway in size.
    CHECK(midway.width < (start.width + thumb.width) * 0.5f);
    CHECK(sc::fly_progress(0.0) == 0.0f && sc::fly_progress(9.0) == 1.0f);
    CHECK(sc::fly_start(1100.0f, 760.0f, 0.0f, 0.0f).width > 0.0f);

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    return 1;
}
