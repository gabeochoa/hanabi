#pragma once

#include <cstdlib>
#include <mutex>
#include <set>
#include <string>
#include <string_view>

namespace api::mock_faults {

inline constexpr const char* kPageDelayEnv = "HANABI_MOCK_PAGE_DELAY_MS";
inline constexpr const char* kOpenFailOnceEnv = "HANABI_MOCK_OPEN_FAIL_ONCE";
inline constexpr const char* kHistoryFailOnceEnv = "HANABI_MOCK_HISTORY_FAIL_ONCE";

inline int page_delay_ms() {
    const char* v = std::getenv(kPageDelayEnv);
    if (v == nullptr || *v == '\0') return 0;
    const int n = std::atoi(v);
    return n < 0 ? 0 : n;
}

inline constexpr const char* kOpenDelayEnv = "HANABI_MOCK_OPEN_DELAY_MS";
inline constexpr const char* kOpenRowEnv = "HANABI_MOCK_OPEN_ROW_US";

inline int open_delay_ms() {
    const char* v = std::getenv(kOpenDelayEnv);
    if (v == nullptr || *v == '\0') return 0;
    const int n = std::atoi(v);
    return n < 0 ? 0 : n;
}

inline int open_row_us() {
    const char* v = std::getenv(kOpenRowEnv);
    if (v == nullptr || *v == '\0') return 0;
    const int n = std::atoi(v);
    return n < 0 ? 0 : n;
}

inline long open_cost_us(std::size_t rows_returned) {
    return static_cast<long>(open_delay_ms()) * 1000L +
           static_cast<long>(open_row_us()) * static_cast<long>(rows_returned);
}

inline std::string open_fail_once_session(std::string_view spec) {
    const std::size_t colon = spec.find(':');
    return std::string(colon == std::string_view::npos ? spec : spec.substr(0, colon));
}

inline std::string open_fail_once_why(std::string_view spec) {
    const std::size_t colon = spec.find(':');
    if (colon == std::string_view::npos || colon + 1 >= spec.size()) return "the backend did not answer the open";
    return std::string(spec.substr(colon + 1));
}

template <typename Consumed>
bool consume_open_failure(std::string_view id, std::string_view spec, Consumed& consumed, std::string* why) {
    if (spec.empty() || id != open_fail_once_session(spec)) return false;
    if (!consumed.insert(std::string(spec)).second) return false;
    if (why != nullptr) *why = open_fail_once_why(spec);
    return true;
}

inline bool consume_failure_from_env(const char* name, const std::string& id,
                                     std::string* why) {
    const char* v = std::getenv(name);
    if (v == nullptr || *v == '\0') return false;
    static std::mutex m;
    static std::set<std::string> consumed;
    std::lock_guard<std::mutex> lock(m);
    // The variable name joins the consumed key, so an open failure and a
    // history failure with the same words still happen once each.
    std::set<std::string> mine;
    if (consumed.count(std::string(name) + "=" + v) != 0) return false;
    if (!consume_open_failure(id, std::string_view(v), mine, why)) return false;
    consumed.insert(std::string(name) + "=" + v);
    return true;
}

inline bool consume_open_failure_from_env(const std::string& id, std::string* why) {
    return consume_failure_from_env(kOpenFailOnceEnv, id, why);
}

inline bool consume_history_failure_from_env(const std::string& id,
                                             std::string* why) {
    return consume_failure_from_env(kHistoryFailOnceEnv, id, why);
}

}
