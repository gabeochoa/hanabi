#pragma once

// A hotkey photographs the window in front into the composer (Issues iss-xxxx;
// the reference's ScreenCapture.swift, iss-xxxx). Pure: which window, whether a
// frame is a picture of anything, what the file is called, where the shot
// lands, how the window's accessibility text reads beside the pixels, and
// what a refusal says. The capture itself is native
// (native_capture_window); this decides around it, so every rule is testable
// without a window server or a Screen Recording grant.

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hanabi::screen_capture {

// A window that could be photographed, reduced to what the choice turns on.
struct Window {
    std::uint32_t id = 0;
    int pid = -1;
    int layer = 0;  // 0 = an ordinary document window
    bool onScreen = false;
    int width = 0, height = 0;
    [[nodiscard]] long long area() const { return static_cast<long long>(width) * height; }
};

// An app's invisible helper windows are a pixel or two: never the target.
inline constexpr int kMinimumEdge = 16;

// The window to photograph: the LARGEST on-screen ordinary window of the app
// that was frontmost when the chord fired (read before Hanabi activates --
// read after, and the app photographs itself). The window list's order is not
// documented, so "the first" would be a guess; the biggest is deterministic.
inline std::optional<Window> frontmost(const std::vector<Window>& windows, int pid) {
    std::optional<Window> best;
    for (const auto& w : windows) {
        if (w.pid != pid || !w.onScreen || w.layer != 0) continue;
        if (w.width < kMinimumEdge || w.height < kMinimumEdge) continue;
        if (!best || w.area() > best->area()) best = w;
    }
    return best;
}

// Whether a captured RGBA bitmap is a photograph of nothing: every pixel one
// colour (alpha included). A denied or not-yet-composited capture comes back
// a flat frame rather than an error, and an attachment built from one looks
// like evidence and shows the model nothing. One colour is refused, two is
// accepted (a blank editor pane is a real thing to photograph). A strided
// pass first; a frame it calls flat is scanned in full before it is refused.
inline bool is_flat(const std::uint8_t* rgba, int width, int height, int bytesPerRow, long stride) {
    const long pixels = static_cast<long>(width) * height;
    bool have = false;
    std::uint32_t first = 0;
    for (long i = 0; i < pixels; i += stride) {
        const long off = (i / width) * bytesPerRow + (i % width) * 4;
        const std::uint32_t c = (std::uint32_t(rgba[off]) << 24) | (std::uint32_t(rgba[off + 1]) << 16) |
                                (std::uint32_t(rgba[off + 2]) << 8) | std::uint32_t(rgba[off + 3]);
        if (!have) {
            first = c;
            have = true;
        } else if (c != first) {
            return false;
        }
    }
    return true;
}
inline constexpr long kSampleBudget = 32768;
inline bool is_degenerate(const std::uint8_t* rgba, std::size_t size, int width, int height, int bytesPerRow) {
    if (rgba == nullptr || width <= 0 || height <= 0 || bytesPerRow < width * 4) return true;
    if (size < static_cast<std::size_t>(height - 1) * bytesPerRow + static_cast<std::size_t>(width) * 4) return true;
    const long pixels = static_cast<long>(width) * height;
    const long stride = std::max(1L, pixels / kSampleBudget);
    if (!is_flat(rgba, width, height, bytesPerRow, stride)) return false;
    return is_flat(rgba, width, height, bytesPerRow, 1);
}

// "<app>-window.png" so three staged shots say what they are; the window's
// TITLE is the reader's business and stays out of a name that travels.
inline std::string file_name(const std::string& appName) {
    std::string out;
    for (char c : appName) {
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (alnum) {
            out += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        } else if (!out.empty() && out.back() != '-') {
            out += '-';
        }
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? "screenshot.png" : out + "-window.png";
}

// Every way the chord can fire and stage nothing; each sentence names a move.
enum class Failure { PermissionDenied, NoWindow, CaptureFailed, DegenerateFrame, EncodingFailed };

// In the app's own chord words (the UI font has no key glyphs).
inline constexpr const char* kFallback = "Shift Cmd 4 still works: take the shot, then paste it into the composer.";

inline std::string reason(Failure f, const std::string& appName, const std::string& detail = {}) {
    switch (f) {
        case Failure::PermissionDenied:
            return appName + " has not been granted Screen Recording, so it cannot photograph the screen.";
        case Failure::NoWindow: return "There was no window in front to photograph.";
        case Failure::CaptureFailed: return "macOS refused the capture (" + detail + ").";
        case Failure::DegenerateFrame:
            return "The capture came back blank, so nothing was attached \xe2\x80\x94 that is what a screenshot "
                   "taken without Screen Recording looks like.";
        case Failure::EncodingFailed: return "The capture could not be encoded as a PNG.";
    }
    return "";
}

// Granting Screen Recording can fix these two; the others it cannot.
inline bool fixable_by_granting(Failure f) {
    return f == Failure::PermissionDenied || f == Failure::DegenerateFrame;
}

// What the reader is told: for a refusal granting can fix, where to grant it
// (the pane is opened for them on the first one); otherwise the reason and
// the paste fallback.
inline std::string message(Failure f, const std::string& appName, const std::string& detail = {}) {
    if (fixable_by_granting(f))
        return "Turn on " + appName + " in System Settings \xe2\x80\xba Privacy & Security \xe2\x80\xba Screen Recording, "
               "then press the shortcut again.";
    return reason(f, appName, detail) + " " + kFallback;
}

// Where a shot lands: the conversation on screen; none on screen opens a new
// conversation and waits there; a conversation whose backend cannot carry
// attachments is refused, never quietly routed to a different thread.
enum class Destination { Session, NewConversation, Unsupported };
inline Destination destination_for(bool threadOnScreen, bool supportsAttachments) {
    if (!supportsAttachments) return Destination::Unsupported;
    return threadOnScreen ? Destination::Session : Destination::NewConversation;
}
inline constexpr const char* kUnsupported =
    "This backend cannot carry attachments, so the screenshot was not staged.";

// What a refusal may do to the reader's afternoon: the FIRST of a launch
// comes to the front and says it (where the remedy is); later ones say it
// without pulling the reader out of the app they are in.
inline bool activates_for_refusal(bool alreadyRefusedThisLaunch) { return !alreadyRefusedThisLaunch; }

// The chord: Ctrl+Shift+4 (the reference's shipped one). Not Cmd+Shift+3/4/5,
// which are macOS's own screenshot chords. Off by default: it is the one chord
// held while Hanabi is NOT in front -- every other global chord is released
// then, by the owner's rule that an unfocused app never swallows a chord.
inline constexpr const char* kChordLabel = "Ctrl Shift 4";

// ---- The window's own text, beside the pixels -------------------------------
// A screenshot makes the agent read a picture of words it could have had as
// words. With "Include app text" on, the capture also walks the photographed
// window's accessibility tree and stages the result as a plain-text file
// next to the PNG: the app, the window's title, then its text and controls.
// The walk is native (native_capture_app_text); what a node becomes on the
// page is decided here, so the caps and the refusals are testable without a
// grant. Two refusals matter. A secure field's value never crosses, named or
// not -- the pixels show dots and the text must not undo that. And the whole
// file is capped, because a browser window's tree runs to tens of thousands
// of nodes and a draft shouldn't carry a novel the reader didn't look at.
struct AppTextNode {
    int depth = 0;
    std::string role;         // the accessibility role, "AXButton" and friends
    std::string title;
    std::string description;  // the accessibility label, when there is one
    std::string value;
    bool enabled = true;
};

inline constexpr std::size_t kAppTextMaxLines = 200;
inline constexpr std::size_t kAppTextMaxBytes = 12000;
inline constexpr std::size_t kAppTextMaxField = 300;

// One field, one line: runs of whitespace (newlines included) become one
// space, and a field past the cap ends in an ellipsis rather than mid-
// character -- the cut walks back off UTF-8 continuation bytes.
inline std::string app_text_field(const std::string& raw) {
    std::string out;
    bool space = false;
    for (const unsigned char c : raw) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = !out.empty();
            continue;
        }
        if (c < 0x20 || c == 0x7f) continue;  // control bytes aren't text
        if (space) out += ' ';
        space = false;
        out += static_cast<char>(c);
    }
    if (out.size() > kAppTextMaxField) {
        std::size_t cut = kAppTextMaxField;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xc0) == 0x80) --cut;
        out.resize(cut);
        out += "\xe2\x80\xa6";
    }
    return out;
}

// "AXSecureTextField" as a person would say it. The common roles are spelled
// out; anything else loses its prefix and gains spaces at its capitals, so a
// role this code hasn't met still reads as words.
inline std::string app_text_role(const std::string& role) {
    static constexpr struct { const char* ax; const char* words; } kKnown[] = {
        {"AXStaticText", "Text"}, {"AXTextField", "Text field"},
        {"AXSecureTextField", "Secure text field"}, {"AXTextArea", "Text area"},
        {"AXCheckBox", "Checkbox"}, {"AXRadioButton", "Radio button"},
        {"AXPopUpButton", "Pop-up button"}, {"AXComboBox", "Combo box"},
        {"AXMenuItem", "Menu item"}, {"AXMenuBar", "Menu bar"},
        {"AXImage", "Image"}, {"AXLink", "Link"}, {"AXButton", "Button"},
        {"AXHeading", "Heading"}, {"AXTabGroup", "Tabs"},
    };
    for (const auto& k : kKnown)
        if (role == k.ax) return k.words;
    std::string body = role.rfind("AX", 0) == 0 ? role.substr(2) : role;
    std::string out;
    for (std::size_t i = 0; i < body.size(); ++i) {
        if (i > 0 && body[i] >= 'A' && body[i] <= 'Z' && body[i - 1] >= 'a' && body[i - 1] <= 'z')
            out += ' ';
        out += body[i];
    }
    return out.empty() ? "Element" : out;
}

// One node as one line, or nothing. Layout with nothing to say (an unnamed
// group, a splitter, a scrollbar) stays out: the file is what the window
// says, not how it's built. A name is the title, else the label; a value
// that only repeats the name isn't said twice.
inline std::string app_text_line(const AppTextNode& n) {
    const std::string title = app_text_field(n.title);
    const std::string label = app_text_field(n.description);
    const std::string name = !title.empty() ? title : label;
    const bool secure = n.role == "AXSecureTextField";
    std::string value = secure ? std::string() : app_text_field(n.value);
    if (value == name) value.clear();
    if (name.empty() && value.empty() && !secure) return {};
    std::string out(static_cast<std::size_t>(std::clamp(n.depth, 0, 6)) * 2, ' ');
    out += "- " + app_text_role(n.role);
    if (!name.empty() && n.role != "AXStaticText") out += " \"" + name + "\"";
    if (n.role == "AXCheckBox" || n.role == "AXRadioButton") {
        if (value == "1") out += " (checked)";
        else if (value == "0") out += " (unchecked)";
        else if (!value.empty()) out += ": " + value;
    } else if (secure) {
        out += " (value not included)";
    } else if (!value.empty()) {
        out += ": " + value;
    } else if (!name.empty() && n.role == "AXStaticText") {
        out += ": " + name;
    }
    if (!n.enabled) out += " (disabled)";
    return out;
}

// The whole file. The window's title is stated once at the top, so static
// text that only repeats it (the title bar's own text does, and a heading
// that matches it says nothing more) stays out. Past the caps the file says it was cut, with
// the numbers, rather than ending as if the window did.
inline std::string format_app_text(const std::string& app, const std::string& title,
                                   const std::vector<AppTextNode>& nodes, bool walkCapped = false) {
    std::string out = "Captured window\nApp: " + app_text_field(app) + "\n";
    const std::string cleanTitle = app_text_field(title);
    if (!cleanTitle.empty()) out += "Window: " + cleanTitle + "\n";
    out += "\nText and controls\n";
    std::size_t lines = 0, dropped = 0;
    std::string last;
    for (const AppTextNode& n : nodes) {
        if (!cleanTitle.empty() && n.role == "AXStaticText" &&
            (app_text_field(n.value) == cleanTitle || app_text_field(n.title) == cleanTitle))
            continue;
        const std::string line = app_text_line(n);
        if (line.empty() || line == last) continue;
        if (lines >= kAppTextMaxLines || out.size() + line.size() + 64 > kAppTextMaxBytes) {
            ++dropped;
            continue;
        }
        out += line + "\n";
        last = line;
        ++lines;
    }
    if (lines == 0) out += "- (the window exposed no text or controls)\n";
    if (dropped > 0 || walkCapped)
        out += "\n[Truncated: the window had more text than this file carries.]\n";
    return out;
}

// What the composer card shows of the file: the app and window lines first,
// then as many control lines as fit, and a count of what's below the fold.
// The card is a preview of a real attachment, so it reads the file's own
// lines rather than remembering a second copy of the facts.
inline std::vector<std::string> app_text_preview(const std::string& text, std::size_t maxLines) {
    std::vector<std::string> all;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t end = text.find('\n', at);
        const std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (!line.empty() && line != "Captured window" && line != "Text and controls") all.push_back(line);
        if (end == std::string::npos) break;
        at = end + 1;
    }
    if (all.size() <= maxLines) return all;
    std::vector<std::string> out(all.begin(), all.begin() + static_cast<long>(maxLines));
    out.push_back("\xe2\x80\xa6 and " + std::to_string(all.size() - maxLines) + " more lines in the text file");
    return out;
}

// The text file sits beside the picture and says so: "<app>-window.txt".
inline std::string app_text_file_name(const std::string& appName) {
    std::string png = file_name(appName);
    return png.substr(0, png.size() - 4) + ".txt";
}

// ---- The guided permission helper --------------------------------------------
// Capture needs Screen Recording. App text needs Accessibility, and only
// when it's switched on -- the helper never sends the reader to grant a
// permission the feature isn't going to use. Each step names the exact pane
// (the button opens that pane, not System Settings in general) and the rows
// read the grant live, so flipping the switch over there changes the helper
// over here without a relaunch of either.
enum class CapturePermission { ScreenRecording, Accessibility };
inline std::vector<CapturePermission> capture_permissions_needed(bool appTextOn) {
    if (appTextOn) return {CapturePermission::ScreenRecording, CapturePermission::Accessibility};
    return {CapturePermission::ScreenRecording};
}
inline const char* capture_permission_name(CapturePermission p) {
    return p == CapturePermission::ScreenRecording ? "Screen Recording" : "Accessibility";
}
inline std::string capture_permission_pane(CapturePermission p) {
    return std::string("System Settings \xe2\x80\xba Privacy & Security \xe2\x80\xba ") +
           capture_permission_name(p);
}
inline const char* capture_permission_why(CapturePermission p) {
    return p == CapturePermission::ScreenRecording
               ? "Lets the shortcut photograph the window in front."
               : "Lets the capture read that window's text and controls.";
}

}  // namespace hanabi::screen_capture
