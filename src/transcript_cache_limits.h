#pragma once

namespace hanabi::transcript_cache_limits {

// The closed conversations kept in memory, and how much of each one. The
// defaults are the bound the cache always had. The thread ceiling stays
// modest on purpose: the same bound admits live subscriptions, so keeping
// more conversations also keeps more of them current, and that shouldn't
// turn into a worker per tab.
inline constexpr int kDefaultThreads = 5;
inline constexpr int kMinThreads = 1;
inline constexpr int kMaxThreads = 20;
inline constexpr int kDefaultMessages = 20;
inline constexpr int kMinMessages = 1;
inline constexpr int kMaxMessages = 500;

inline int clamp_threads(int threads) {
    if (threads < kMinThreads) return kMinThreads;
    if (threads > kMaxThreads) return kMaxThreads;
    return threads;
}

inline int clamp_messages(int messages) {
    if (messages < kMinMessages) return kMinMessages;
    if (messages > kMaxMessages) return kMaxMessages;
    return messages;
}

}  // namespace hanabi::transcript_cache_limits
