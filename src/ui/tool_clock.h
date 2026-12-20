#pragma once

// A tool call's clock, from the server's stamps.
//
// The old rule invented its own threshold from the row's creation second,
// which meant it couldn't tell a call still receiving its arguments from
// one that never ran, and it called ordinary work slow at twenty seconds.
// This one reads the five facts the wire carries -- intent, dispatched,
// detached, settled, and the server's timeout -- and says only what those
// facts support. Pure, so every caption is a unit test rather than a
// screenshot someone has to catch at the right second.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace hanabi::tool_clock {

struct Timing {
    std::int64_t intent_ms = 0;
    std::int64_t dispatched_ms = 0;
    std::int64_t detached_ms = 0;
    std::int64_t settled_ms = 0;
    std::int64_t timeout_ms = 0;
    bool background = false;
    bool session_running = false;
    std::string_view tool;
};

inline constexpr std::int64_t kSlowAfterMs = 60'000;
inline constexpr std::int64_t kSkewMs = 2'000;

// "2m 00s", "42s", "1h 05m". Seconds keep their zero beside minutes,
// because a live clock that changes width every ten seconds pulls the
// eye for no reason.
inline std::string duration(std::int64_t ms) {
    if (ms < 0) ms = 0;
    const std::int64_t s = ms / 1000;
    if (s < 60) return std::to_string(s) + "s";
    const std::int64_t m = s / 60;
    if (m < 60) {
        const std::int64_t rs = s % 60;
        return std::to_string(m) + "m " + (rs < 10 ? "0" : "") +
               std::to_string(rs) + "s";
    }
    const std::int64_t h = m / 60;
    const std::int64_t rm = m % 60;
    if (h < 48)
        return std::to_string(h) + "h " + (rm < 10 ? "0" : "") +
               std::to_string(rm) + "m";
    return std::to_string(h / 24) + "d " + std::to_string(h % 24) + "h";
}

// A limit reads as the round number the server set: "2m", not "2m 00s".
inline std::string limit_label(std::int64_t ms) {
    if (ms > 0 && ms % 60'000 == 0) return std::to_string(ms / 60'000) + "m";
    return duration(ms);
}

inline bool never_slow(std::string_view tool) {
    return tool == "wait" || tool == "AskUserQuestion" ||
           tool == "ask_user_question" || tool == "question";
}

// The caption beside a running or settled call, or nothing when the call
// is simply running and has been for less than a minute.
inline std::string caption(const Timing& t, std::int64_t now_ms) {
    if (t.intent_ms <= 0)
        return t.session_running ? "receiving arguments" : "Not executed";
    if (t.detached_ms > 0 || t.background) {
        if (t.detached_ms > t.intent_ms)
            return "background after " + duration(t.detached_ms - t.intent_ms);
        return "in the background";
    }
    if (t.settled_ms > 0 || never_slow(t.tool)) return "";
    const std::int64_t from = t.dispatched_ms > 0 ? t.dispatched_ms : t.intent_ms;
    std::int64_t elapsed = now_ms - from;
    // Clock skew up to two seconds reads as zero rather than as a call
    // that started in the future.
    if (elapsed < kSkewMs) return "";
    std::string out;
    if (elapsed >= kSlowAfterMs) out = "taking a while \xc2\xb7 " + duration(elapsed);
    if (t.timeout_ms > 0 && elapsed > t.timeout_ms) {
        if (!out.empty()) out += " \xc2\xb7 ";
        out += "past its " + limit_label(t.timeout_ms) + " limit";
    }
    return out;
}

// Characters, not bytes: a result in another script shouldn't claim
// three characters for every letter it holds.
inline std::size_t character_count(std::string_view text) {
    std::size_t n = 0;
    for (const unsigned char c : text)
        if ((c & 0xc0u) != 0x80u) ++n;
    return n;
}
inline std::string grouped(std::size_t n) {
    const std::string digits = std::to_string(n);
    std::string out;
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out += ',';
        out += digits[i];
    }
    return out;
}

// A settled call's trailing detail: how much came back, then how long
// it took, in that order. Either fact stands alone when the wire
// only carried one, and neither is invented -- an empty result with no
// duration leaves the slot quiet rather than claiming "0 chars".
inline std::string settled_detail(std::string_view result,
                                  std::int64_t duration_ms) {
    std::string out;
    if (const std::size_t chars = character_count(result); chars > 0)
        out = grouped(chars) + (chars == 1 ? " char" : " chars");
    if (duration_ms > 0) {
        if (!out.empty()) out += " \xc2\xb7 ";
        out += duration_ms < 1000 ? std::to_string(duration_ms) + "ms"
                                  : duration(duration_ms);
    }
    return out;
}

// A non-zero exit isn't an error. `grep` finding nothing ends
// "[exit code: 1]" and settles; a call that couldn't start, was killed,
// or timed out stays an error, as does every other tool's failure. The
// gate is the tool's own name, so an echoed result doesn't pass.
inline bool failed(std::string_view tool, std::string_view status,
                   std::string_view result) {
    if (status != "failed" && status != "error") return false;
    if (tool != "bash" && tool != "shell") return true;
    const auto has = [result](std::string_view needle) {
        return result.find(needle) != std::string_view::npos;
    };
    if (has("[could not start]") || has("[killed by signal]") ||
        has("[timed out]"))
        return true;
    return !has("[exit code:");
}

}  // namespace hanabi::tool_clock
