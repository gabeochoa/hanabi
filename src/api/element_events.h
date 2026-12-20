#pragma once

// How a press on a card stands, from the tap to the server's echo.
//
// An interaction is an ordinary input with no text whose metadata carries the
// element event, so there is no acknowledgement to wait for: the durable
// echo is the acknowledgement, and a refusal names no key at all. Three
// settlement routes cover the gaps between those facts -- the echo settles by
// idempotency key, the attach snapshot's input keys settle a send that landed
// while the connection was away, and a refusal goes to the oldest waiting
// send. Twenty seconds without any of them says the session did not confirm
// it, in words that admit it may still have landed.
//
// State is keyed by slot and revision. A control takes one press per
// revision and revives when the agent re-emits its card; each Query row and
// each row button keeps its own slot, so one row's press never stills the
// list. Pure, with the clock as an argument.

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "element_tree.h"
#include "types.h"

namespace api::elements {

inline constexpr std::size_t kPayloadMaxBytes = 15 * 1024;
inline constexpr std::int64_t kConfirmWindowMs = 20000;
inline constexpr const char* kUnconfirmed =
    "The session did not confirm this interaction. It may still have landed; "
    "check the conversation before trying again.";

struct Tap {
    std::string slot;      // where the control sits, revision aside
    std::string instance;  // the node the event names
    std::string event;
    Json payload = Json::object();
    std::uint64_t revision = 0;
    std::string key;  // the idempotency key, minted once per gesture
};

enum class PressState { Idle, Sending, Sent, Failed };

struct Press {
    PressState state = PressState::Idle;
    std::uint64_t revision = 0;
    std::string key;
    std::string instance, event, id;
    std::string reason;
    std::int64_t sent_at_ms = 0;
};

// The words under a control, from the shared words table.
inline std::string press_words(const Press& p) {
    switch (p.state) {
        case PressState::Sending:
            return "Sending\xe2\x80\xa6";
        case PressState::Sent:
            return "Sent to the agent.";
        case PressState::Failed:
            return "Couldn't send: " + p.reason;
        case PressState::Idle:
            return {};
    }
    return {};
}

class Sends {
   public:
    // Start a press. False when the slot already sent or is sending on this
    // revision, or when the payload runs past the local cap (a kilobyte
    // under the server's, so the refusal is ours and immediate).
    bool begin(const Tap& tap, std::int64_t now_ms) {
        if (tap.payload.dump().size() > kPayloadMaxBytes) {
            Press& p = by_slot_[tap.slot];
            p = Press{PressState::Failed,
                      tap.revision,
                      tap.key,
                      tap.instance,
                      tap.event,
                      field_string(tap.payload, "id"),
                      "the answer is too large to send",
                      now_ms};
            return false;
        }
        const Press held = state(tap.slot, tap.revision);
        if (held.state == PressState::Sending || held.state == PressState::Sent)
            return false;
        by_slot_[tap.slot] = Press{PressState::Sending,
                                   tap.revision,
                                   tap.key,
                                   tap.instance,
                                   tap.event,
                                   field_string(tap.payload, "id"),
                                   "",
                                   now_ms};
        waiting_.push_back(tap.key);
        return true;
    }

    [[nodiscard]] Press state(const std::string& slot,
                              std::uint64_t revision) const {
        const auto it = by_slot_.find(slot);
        if (it == by_slot_.end() || it->second.revision != revision) return {};
        return it->second;
    }

    // A press that can send again every time (a widget menu pick, a switch
    // flip back): its slot never settles into silence.
    void clear(const std::string& slot) { by_slot_.erase(slot); }

    bool settle_key(const std::string& key) {
        for (auto& [slot, p] : by_slot_) {
            (void) slot;
            if (p.key == key && p.state == PressState::Sending) {
                p.state = PressState::Sent;
                drop_waiting(key);
                return true;
            }
        }
        return false;
    }

    // The attach snapshot's keys: a send that landed while the connection
    // was away journals nothing new, so this is the only echo it gets.
    void settle_input_keys(const std::vector<std::string>& keys) {
        for (const std::string& key : keys) settle_key(key);
    }

    // A refusal names no key, so it goes to the oldest waiting send.
    bool refuse_oldest(const std::string& reason) {
        while (!waiting_.empty()) {
            const std::string key = waiting_.front();
            waiting_.erase(waiting_.begin());
            for (auto& [slot, p] : by_slot_) {
                (void) slot;
                if (p.key == key && p.state == PressState::Sending) {
                    p.state = PressState::Failed;
                    p.reason = reason;
                    return true;
                }
            }
        }
        return false;
    }

    bool fail_key(const std::string& key, const std::string& reason) {
        for (auto& [slot, p] : by_slot_) {
            (void) slot;
            if (p.key == key && p.state == PressState::Sending) {
                p.state = PressState::Failed;
                p.reason = reason;
                drop_waiting(key);
                return true;
            }
        }
        return false;
    }

    // Twenty seconds without an echo is unconfirmed, not failed-and-gone.
    bool expire(std::int64_t now_ms) {
        bool changed = false;
        for (auto& [slot, p] : by_slot_) {
            (void) slot;
            if (p.state == PressState::Sending &&
                now_ms - p.sent_at_ms >= kConfirmWindowMs) {
                p.state = PressState::Failed;
                p.reason = kUnconfirmed;
                drop_waiting(p.key);
                changed = true;
            }
        }
        return changed;
    }

    [[nodiscard]] bool waiting() const { return !waiting_.empty(); }

    // Controls answered before this attach. Each record carries the revision
    // its card stood at when the snapshot was taken, so a re-emit still
    // revives the control instead of the seed re-settling it forever.
    void seed(const std::vector<Session::ElementSendRecord>& records) {
        seeded_ = records;
    }

    // Whether a seeded send answers this control on this revision. A record
    // with an id names one button; one without names the control itself.
    [[nodiscard]] bool seeded_sent(const std::string& instance,
                                   const std::string& event,
                                   const std::string& id,
                                   std::uint64_t revision) const {
        for (const auto& r : seeded_)
            if (r.instance == instance && r.event == event &&
                (r.revision == 0 || r.revision == revision) &&
                (id.empty() || r.id.empty() || r.id == id))
                return true;
        return false;
    }

   private:
    void drop_waiting(const std::string& key) {
        waiting_.erase(std::remove(waiting_.begin(), waiting_.end(), key),
                       waiting_.end());
    }
    std::map<std::string, Press> by_slot_;
    std::vector<std::string> waiting_;
    std::vector<Session::ElementSendRecord> seeded_;
};

// Whether an error frame is an element refusal. The element route prefixes
// its own; the input handler's refusals (a closed session, an over-large
// input) settle a waiting press too, because on this socket nothing else
// was asked.
inline bool is_refusal(std::string_view message) {
    return message.rfind("element event rejected:", 0) == 0 ||
           message.find("refused") != std::string_view::npos ||
           message.find("rejected") != std::string_view::npos ||
           message.find("too large") != std::string_view::npos;
}

inline std::string refusal_reason(std::string message) {
    constexpr std::string_view kPrefix = "element event rejected:";
    if (message.rfind(kPrefix, 0) == 0) {
        message.erase(0, kPrefix.size());
        while (!message.empty() && message.front() == ' ')
            message.erase(message.begin());
    }
    return message.empty() ? "the session refused it" : message;
}

// The input command for one tap: no text, the event in the metadata, the key
// that makes a retry safe. `via` names this surface the way the capabilities
// rows name theirs.
inline Json input_command(const Tap& tap) {
    return Json{{"cmd", "input"},
                {"text", ""},
                {"apply", "after_tool_round"},
                {"idempotency_key", tap.key},
                {"metadata",
                 {{"element_event",
                   {{"instance", tap.instance},
                    {"event", tap.event},
                    {"payload", tap.payload},
                    {"revision_seen", tap.revision},
                    {"via", "hanabi"}}}}}};
}

}  // namespace api::elements
