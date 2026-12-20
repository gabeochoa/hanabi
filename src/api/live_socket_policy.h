#pragma once

// How often a held session socket may redial, and how a herd of them starts.
//
// This is the bug class a live socket buys, and the audit named it as the
// honest downside: the reference spent an autumn on reconnect fixes. The
// rules here are its settled ones, because inventing gentler ones would
// just re-earn the same lessons on a real account.
//
//   * A consecutive-failure ladder alone cannot bound a storm, since a
//     successful attach resets it: a server that attaches and then errors
//     redials at zero delay forever. So a rolling window counts redials
//     whether or not they worked, with a floor that grows once a session
//     is visibly flapping and a refusal when the budget is spent.
//   * The first redials stay free. One migration is ordinary, and the fast
//     path is the point of it. Planned moves the server asked for by code
//     (`host_draining`, `session_moved` -- a redeploy close among them)
//     are not charged at all inside their own allowance, so a redeploy
//     redials at once; past it they are faults like any other.
//   * Nothing bounds how many sessions redial in the same instant, and a
//     drain hands every one of them the same event. A leaky bucket spaces
//     zero-delay starts across the process, bounded so a large fan-out
//     ends in seconds rather than queueing for minutes.
//
// Pure: no clock and no thread of its own. The caller passes `now`, which
// is what makes a storm testable without spending two minutes of wall
// clock proving it stops.

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace api::live {

inline constexpr int kMaxAttempts = 8;

struct ReconnectGovernor {
    static constexpr double kWindowSecs = 120;
    static constexpr int kBudget = 12;
    static constexpr int kFreeRedials = 2;
    static constexpr int kPlannedMoves = 8;
    static constexpr double kMaxFloorSecs = 30;

    enum class Cause { Fault, PlannedMove };
    struct Verdict {
        bool give_up = false;
        double wait_secs = 0;
        bool charged = true;  // false: a planned move inside its allowance
        std::string reason;
    };

    std::vector<double> recent;
    std::vector<double> planned;

    static double backoff(int attempt) {
        return std::min(kMaxFloorSecs, std::pow(2.0, std::min(attempt, 5)));
    }
    // `count` includes the redial being scheduled.
    static double floor_for(int count) {
        if (count <= kFreeRedials) return 0;
        return std::min(kMaxFloorSecs, std::pow(2.0, count - kFreeRedials));
    }

    Verdict admit(Cause cause, bool immediate, int attempt, double now) {
        std::erase_if(planned, [&](double at) { return now - at >= kWindowSecs; });
        if (cause == Cause::PlannedMove &&
            static_cast<int>(planned.size()) < kPlannedMoves) {
            planned.push_back(now);
            return Verdict{false, 0, false, {}};
        }
        std::erase_if(recent, [&](double at) { return now - at >= kWindowSecs; });
        if (static_cast<int>(recent.size()) >= kBudget)
            return Verdict{true, 0, true,
                           "the orchestrator dropped this conversation " +
                               std::to_string(recent.size()) + " times in " +
                               std::to_string(static_cast<int>(kWindowSecs)) +
                               "s; not redialling again"};
        recent.push_back(now);
        const double requested = immediate ? 0 : backoff(attempt);
        return Verdict{false,
                       std::max(requested,
                                floor_for(static_cast<int>(recent.size()))),
                       true, {}};
    }
};

// Spaces zero-delay dial starts across every session in the process.
struct RedialPacer {
    static constexpr double kSpacingSecs = 0.03;
    static constexpr int kBurst = 4;
    static constexpr double kMaxWaitSecs = 1.5;
    double next_free = 0;
    long granted = 0;
    long delayed = 0;

    // How long a dial starting at `now` waits. `jitter` samples [0,1).
    double slot(double now, double jitter) {
        ++granted;
        // A clock that stepped backwards must not wedge the pacer.
        if (next_free - now > kMaxWaitSecs + (kBurst + 1) * kSpacingSecs)
            next_free = now;
        const double queued = std::max(0.0, next_free - now);
        const double excess = queued - kBurst * kSpacingSecs;
        const double wait = excess > 1e-5 ? excess : 0;
        if (wait >= kMaxWaitSecs) {
            ++delayed;
            return kMaxWaitSecs + std::clamp(jitter, 0.0, 1.0) * kMaxWaitSecs;
        }
        next_free = std::max(next_free, now) + kSpacingSecs;
        if (wait > 0) ++delayed;
        return wait;
    }
};

// The coded refusals that ask for a move rather than report a fault, and
// the ones no redial will change. An access refusal and a journal the
// server has retired are answers, not weather: redialling either is a
// request the server has already settled, and one thread in the reference
// sat on "Reconnecting" for five hours proving it.
inline bool planned_move_code(const std::string& code) {
    return code == "host_draining" || code == "session_moved" ||
           code == "fenced";
}
inline bool terminal_refusal(const std::string& code, const std::string& message) {
    if (code == "access_revoked" || code == "insufficient_access" ||
        code == "app_id_not_grandfathered" || code == "app_id_required" ||
        code == "app_id_ill_formed")
        return true;
    std::string lower = message;
    for (char& c : lower)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (lower.find("missing its session-creation row") != std::string::npos &&
        lower.find("retire the journal") != std::string::npos)
        return true;
    return lower.find("invalid session id") != std::string::npos ||
           lower.find("unknown session") != std::string::npos;
}

}  // namespace api::live
