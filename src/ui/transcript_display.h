#pragma once

// ---------------------------------------------------------------------------
// How much of a transcript this device draws, and when a reply may appear.
//
// Three choices share one safety line: an approval, a question or an error
// stays on screen in every mode. That line lives here rather than in the
// drawing code, because a mode that hides a failed call only when it sits
// beside three successful ones is exactly the kind of bug a screenshot of
// the ordinary case won't catch. The caller says what a row is; this file
// says whether the mode may hide it, and the unit test walks every pairing.
//
// The choices are this device's. Nothing here knows about a project, so a
// machine that wants quiet transcripts gets them everywhere until there's
// a project model to hang a narrower choice on.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::transcript_display {

// Tool calls in chat. Zen goes furthest: the conversation and the rows a
// reader must not miss, with thinking, deliveries and quiet events gone
// too. Artifacts and cards stay in every mode -- they're part of a reply,
// not machinery around it.
enum class Tools { ShowAll, HideSuccessful, HideAll, Zen };

inline Tools tools_from(std::string_view id) {
    if (id == "hide_successful") return Tools::HideSuccessful;
    if (id == "hide_all") return Tools::HideAll;
    if (id == "zen") return Tools::Zen;
    return Tools::ShowAll;
}
inline std::string_view tools_id(Tools m) {
    switch (m) {
        case Tools::HideSuccessful: return "hide_successful";
        case Tools::HideAll: return "hide_all";
        case Tools::Zen: return "zen";
        case Tools::ShowAll: break;
    }
    return "show_all";
}

// What the caller found a row to be. Safety is an approval, a question, a
// failed call, an alert, or a run that ended badly; the caller folds all
// of those into the one word so no mode below can forget one of them.
enum class Row { Speech, Safety, Content, Tool, Thinking, Delivery, Quiet };

inline bool hides(Tools mode, Row row, bool successful = false) {
    if (row == Row::Speech || row == Row::Safety || row == Row::Content)
        return false;
    switch (mode) {
        case Tools::ShowAll: return false;
        case Tools::HideSuccessful:
            // Only a call the wire says completed. A running, cancelled
            // or unrecorded call hasn't succeeded at anything yet.
            return row == Row::Tool && successful;
        case Tools::HideAll: return row == Row::Tool;
        case Tools::Zen: return true;
    }
    return false;
}

// A short background update folds away once a newer reply in the same turn
// replaces it. Long deliveries keep their row: a settlement somebody may
// need to read whole isn't an update, and hiding it because a reply landed
// after it would lose the only copy on screen.
inline constexpr std::size_t kShortUpdateChars = 280;
inline bool folds_background(bool on, std::size_t chars, bool replaced) {
    return on && replaced && chars <= kShortUpdateChars;
}

// Response streaming. Live is what Hanabi has always done, so it stays the
// default; the other two hold a reply back until a paragraph -- or the
// whole turn -- is finished.
enum class Streaming { Live, Paragraph, Turn };

inline Streaming streaming_from(std::string_view id) {
    if (id == "paragraph") return Streaming::Paragraph;
    if (id == "turn") return Streaming::Turn;
    return Streaming::Live;
}
inline std::string_view streaming_id(Streaming m) {
    switch (m) {
        case Streaming::Paragraph: return "paragraph";
        case Streaming::Turn: return "turn";
        case Streaming::Live: break;
    }
    return "live";
}

namespace detail {
inline std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.remove_suffix(1);
    return s;
}
}  // namespace detail

// The part of a still-arriving reply that may be drawn. A table, a list or
// a fence has no blank line inside it that counts, so each arrives whole
// rather than a row at a time; a closed fence is finished even before the
// blank line after it lands.
inline std::string streamed(std::string_view body, Streaming mode) {
    if (mode == Streaming::Live) return std::string(body);
    if (mode == Streaming::Turn) return {};
    std::size_t safe = 0;
    bool in_fence = false;
    bool have_content = false;
    for (std::size_t start = 0; start <= body.size();) {
        const std::size_t nl = body.find('\n', start);
        const std::size_t end = nl == std::string_view::npos ? body.size() : nl;
        const std::string_view line = detail::trimmed(body.substr(start, end - start));
        if (line.starts_with("```")) {
            if (in_fence) safe = end;  // the closing fence finishes the block
            in_fence = !in_fence;
            have_content = true;
        } else if (in_fence) {
            // Code arriving is one block, blank lines and all.
        } else if (line.empty()) {
            if (have_content) safe = start;
        } else {
            have_content = true;
        }
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    std::string out(body.substr(0, safe));
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

// Previous and next turn, over the reader's own prompts. Previous first
// returns to the prompt governing what's on screen, the way a reader who
// scrolled deep into a reply expects; standing on that prompt already, it
// steps to the one before. The ends stop rather than wrap.
inline std::optional<std::size_t> turn_target(
    const std::vector<std::size_t>& prompts, std::size_t here, float offset,
    int delta) {
    if (prompts.empty() || delta == 0) return std::nullopt;
    if (delta > 0) {
        for (const std::size_t p : prompts)
            if (p > here) return p;
        return std::nullopt;
    }
    std::optional<std::size_t> governing;
    std::optional<std::size_t> before;
    for (const std::size_t p : prompts) {
        if (p > here) break;
        before = governing;
        governing = p;
    }
    if (!governing) return std::nullopt;
    if (*governing == here && offset <= 8.0f) return before;
    return governing;
}

}  // namespace hanabi::transcript_display
