#pragma once

// Where a send spends its time, when somebody asks.
//
// HANABI_SEND_DIAG=1 prints one line a stage -- Enter, the route, the
// bubble, the worker, the dial, the hello, the input on the wire --
// with milliseconds since the first stage of that send. It exists
// because "sending is very slow" had three different answers hiding in
// it (two frame hops before the bubble, drafts.json rewritten on the
// frame thread, and a fresh socket that waits for a hello before it
// will carry the input), and no instrument in the repo could tell them
// apart. Off by default, one bool read a stage.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

namespace hanabi::send_diag {

inline bool enabled() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_SEND_DIAG");
        return v != nullptr && *v != '\0' && std::string(v) != "0";
    }();
    return on;
}

inline void mark(const char* stage) {
    if (!enabled()) return;
    static std::mutex mu;
    static std::chrono::steady_clock::time_point start;
    static bool started = false;
    std::lock_guard<std::mutex> lk(mu);
    const auto now = std::chrono::steady_clock::now();
    if (!started || std::string(stage) == "enter") {
        start = now;
        started = true;
    }
    std::fprintf(stderr, "[send] %-18s %8.3f ms\n", stage,
                 std::chrono::duration<double, std::milli>(now - start).count());
}

}  // namespace hanabi::send_diag
