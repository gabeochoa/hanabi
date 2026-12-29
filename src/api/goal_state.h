#pragma once

// Goal state, and the only goal words this client will send for a reader.
//
// The server has no goal command a client can call. Goal state arrives
// on the attach and in durable `goal_updated` frames, and changing a
// goal works by sending slash text that the server's ingress consumes.
// The slash registry records the shape that evidence supports --
// `/goal <objective or verb>`, with bare `/goal` showing the goal and
// edit, pause, resume, done and clear named as verbs -- and no evidence
// records what an argument to `edit` would look like, whether a pause
// interrupts running work, or what a refusal says.
//
// So the controls stay inside the evidence. Editing puts
// `/goal <current objective>` in the composer and sends nothing: the
// objective shape is the recorded one, and the reader sees and owns
// the words before Return. Pause and resume send exactly the bare
// verbs a reader could type, and nothing in the client moves until a
// durable `goal_updated` past the attach boundary says what the
// server holds now. Done and clear stay typed words rather than
// buttons, because a destructive button wants a contracted refusal
// shape behind it. No socket verb is invented anywhere here.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "types.h"

namespace hanabi::goal {

inline api::GoalPhase phase_from_wire(std::string_view value) {
    if (value == "active") return api::GoalPhase::Active;
    if (value == "paused") return api::GoalPhase::Paused;
    if (value == "blocked") return api::GoalPhase::Blocked;
    if (value == "completed") return api::GoalPhase::Completed;
    if (value == "cleared") return api::GoalPhase::Cleared;
    return api::GoalPhase::Unknown;
}

// One goal, from the attach's state or a `goal_updated` frame: the
// same fields either way, read by the same code so the chip can't
// understand its first goal better than its echoes.
inline std::optional<api::SessionGoal> from_json(const nlohmann::json& value) {
    if (!value.is_object()) return std::nullopt;
    const auto str = [&value](const char* key) -> std::string {
        const auto it = value.find(key);
        return it != value.end() && it->is_string()
                   ? it->get<std::string>()
                   : std::string();
    };
    api::SessionGoal goal;
    goal.objective = str("objective");
    goal.done_when = str("done_when");
    goal.phase = phase_from_wire(str("phase"));
    goal.note = str("note");
    goal.set_by = str("set_by");
    const auto revision = value.find("revision");
    if (revision != value.end() && revision->is_number_integer())
        goal.revision = revision->get<std::int64_t>();
    if (goal.objective.empty() && goal.phase == api::GoalPhase::Unknown)
        return std::nullopt;
    return goal;
}

enum class Verb { Pause, Resume };

// The exact text a button sends. An allowlist of two bare verbs, so a
// future caller can't widen a button into an argument shape nobody
// has seen the server accept.
inline const char* text_for(Verb verb) {
    switch (verb) {
        case Verb::Pause: return "/goal pause";
        case Verb::Resume: return "/goal resume";
    }
    return "";
}

// What the chip may offer for the phase the server last reported.
// Pause belongs to an active goal and resume to a paused one; a
// blocked goal gets neither, because what either word would do to a
// blocker isn't recorded anywhere. Editing needs an objective to put
// back in the composer, and a finished goal isn't edited -- typing a
// new objective is how a new goal starts.
struct Controls {
    bool edit = false;
    std::optional<Verb> verb;
    [[nodiscard]] bool any() const { return edit || verb.has_value(); }
};

inline Controls controls_for(const api::SessionGoal& goal) {
    Controls out;
    switch (goal.phase) {
        case api::GoalPhase::Active:
            out.edit = !goal.objective.empty();
            out.verb = Verb::Pause;
            break;
        case api::GoalPhase::Paused:
            out.edit = !goal.objective.empty();
            out.verb = Verb::Resume;
            break;
        case api::GoalPhase::Blocked:
            out.edit = !goal.objective.empty();
            break;
        case api::GoalPhase::Completed:
        case api::GoalPhase::Cleared:
        case api::GoalPhase::Unknown:
            break;
    }
    return out;
}

// The composer text for Edit: the recorded objective shape, carrying
// the objective the server holds. Not `/goal edit ...` -- the registry
// names the word without recording its argument, and guessing one
// here would be inventing the grammar this file exists to avoid.
inline std::string edit_text(const api::SessionGoal& goal) {
    if (goal.objective.empty()) return "/goal ";
    return "/goal " + goal.objective;
}

enum class Settle { Ignore, Echo, Refused };

// What settles a sent goal verb: a typed error is the refusal, and a
// durable `goal_updated` past the attach boundary is the answer,
// goal and all. A frame at or behind the boundary is history the
// attach already folded, a live partial isn't durable yet, and every
// other frame -- the input's own echo included -- proves only that
// words arrived, not that a goal moved.
inline Settle settle(const nlohmann::json& msg, std::int64_t boundary,
                     std::optional<api::SessionGoal>* echoed,
                     std::string* refusal) {
    if (!msg.is_object()) return Settle::Ignore;
    const auto str = [](const nlohmann::json& j, const char* key) -> std::string {
        if (!j.is_object()) return {};
        const auto it = j.find(key);
        return it != j.end() && it->is_string() ? it->get<std::string>()
                                                : std::string();
    };
    const std::string type = str(msg, "type");
    if (type == "error") {
        if (refusal != nullptr) {
            *refusal = str(msg, "message");
            if (refusal->empty()) *refusal = "the server refused the goal change";
        }
        return Settle::Refused;
    }
    if (type != "frame" || str(msg, "frame") != "durable")
        return Settle::Ignore;
    std::int64_t seq = 0;
    if (const auto it = msg.find("seq");
        it != msg.end() && it->is_number_integer())
        seq = it->get<std::int64_t>();
    if (seq <= boundary) return Settle::Ignore;
    const auto event = msg.find("event");
    if (event == msg.end() || !event->is_object() ||
        str(*event, "type") != "goal_updated")
        return Settle::Ignore;
    const auto value = event->find("goal");
    std::optional<api::SessionGoal> goal =
        value == event->end() ? std::nullopt : from_json(*value);
    if (!goal) return Settle::Ignore;
    if (echoed != nullptr) *echoed = std::move(goal);
    return Settle::Echo;
}

}  // namespace hanabi::goal
