#pragma once

// The one channel between a streaming worker and the frame.
//
// The worker owns a socket and must never touch the transcript; the frame
// owns the transcript and must never wait on a socket. Before this queue the
// worker kept every delta in a vector only its future could hand back, so
// the frame could not see the reply until the turn had finished and then
// replayed it a few chunks at a time. Each sink callback now pushes what it
// just heard, in the order it heard it, and the loader drains the queue on
// the frame thread.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace ecs::model {

struct StreamItem {
    enum class Kind {
        Text,        // text = one reply delta, exactly as it arrived
        Thinking,    // the agent is reasoning; text may carry reasoning
        ToolCall,    // text = the tool's short name or label
        Accepted,    // input = the durable id of the reader's own message
        Compaction,  // id/text = the marker row a finished round journaled
    };
    Kind kind = Kind::Text;
    std::string text;
    std::string id;
    std::uint64_t input = 0;
};

class StreamQueue {
  public:
    void push(StreamItem item) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            items_.push_back(std::move(item));
        }
        pending_.fetch_add(1);
    }

    // Read without the lock, because the frame scheduler asks on every
    // display callback whether a delta is waiting.
    [[nodiscard]] std::size_t pending() const { return pending_.load(); }

    // Take everything waiting, stopping before a text delta that would pass
    // `max_text`. Activity in front of that delta still comes through, so a
    // token cap held at zero photographs the thinking or tool row the turn
    // actually reached rather than a row invented for the capture. The cap
    // belongs to demos; a real frame passes the whole budget and drains the
    // queue, because pacing the drain would put the replay back.
    std::vector<StreamItem> take(std::size_t max_text) {
        std::vector<StreamItem> out;
        std::lock_guard<std::mutex> lock(mu_);
        std::size_t text = 0;
        while (!items_.empty()) {
            if (items_.front().kind == StreamItem::Kind::Text) {
                if (text >= max_text) break;
                ++text;
            }
            out.push_back(std::move(items_.front()));
            items_.pop_front();
        }
        pending_.store(items_.size());
        return out;
    }

  private:
    std::mutex mu_;
    std::deque<StreamItem> items_;
    std::atomic<std::size_t> pending_{0};
};

}  // namespace ecs::model
