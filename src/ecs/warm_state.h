#pragma once

// What the catalog feed and the speculative readers hold between frames.
//
// The workers never touch the ECS. The feed queues decoded batches here,
// the warmer and the backfill keep their queues and their failure state
// here, and the loader -- on its own thread, once a frame -- folds what
// arrived and decides what starts next. That split is what keeps a second
// of fleet pushes, or a sweep of hundreds of conversations, from ever
// becoming work the frame thread waits on.

#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../api/client.h"
#include "../api/transcript_warm.h"

namespace ecs::model {

struct CatalogFeedState {
    std::mutex mu;
    std::vector<api::CatalogUpdate> pending;
    std::atomic<bool> live{false};
    std::atomic<bool> has_pending{false};
};

struct WarmState {
    std::mutex mu;
    // The warmer: alerts first, then the recency sweep a poll replaces.
    std::vector<api::SessionSummary> alerts;
    std::vector<api::SessionSummary> recents;
    std::string current;
    std::unordered_map<std::string, api::warm::WarmRecord> warm;
    std::unordered_map<std::string, double> failed;
    int consecutive_failures = 0;
    int backoff_level = 0;
    std::optional<double> paused_until;
    std::optional<double> paused_at;
    bool pump_running = false;
    int pump_generation = 0;
    // Threads with a tab, refreshed by the loader each frame so a read
    // that returns after the reader opened its thread does not write over
    // the session's own save.
    std::unordered_set<std::string> open;

    // The backfill.
    bool backfill_running = false;
    bool sweeps_children = false;
    std::unordered_map<std::string, std::int64_t> barren;
    int abandoned_rounds = 0;
    std::optional<double> next_attempt;
    std::optional<double> abandoned_at;
    std::string last_failure;
    int read_nothing = 0;
    api::warm::CoverageState coverage;
    std::unordered_set<std::string> coverage_ids;
};

}  // namespace ecs::model
