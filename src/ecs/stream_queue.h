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

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "../api/stream_budget.h"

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
    // How many wire deltas this text item carries after the drain coalesced
    // neighbours. The loader's demo cap counts wire deltas, not items.
    std::size_t deltas = 1;
};

class StreamQueue {
  public:
    void push(StreamItem item) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (item.kind == StreamItem::Kind::Text) {
                queued_bytes_ += item.text.size();
                api::stream_budget::note_peak(
                    api::stream_budget::stats().reply_peak_bytes, queued_bytes_);
            }
            items_.push_back(std::move(item));
        }
        pending_.fetch_add(1);
    }
    [[nodiscard]] std::size_t queued_bytes() {
        std::lock_guard<std::mutex> lock(mu_);
        return queued_bytes_;
    }

    // Read without the lock, because the frame scheduler asks on every
    // display callback whether a delta is waiting.
    [[nodiscard]] std::size_t pending() const { return pending_.load(); }

    // Take what this frame may carry: at most `max_text` deltas and about
    // `max_bytes` of reply text. Activity in front of a held delta still
    // comes through, so a token cap held at zero photographs the thinking
    // or tool row the turn actually reached rather than a row invented for
    // the capture. The delta cap belongs to demos; the byte budget belongs
    // to real frames. A worker that ran ahead while the window was busy
    // used to hand the next frame the whole backlog at once, and that frame
    // paid for all of its markdown and layout before anything could move.
    //
    // The first delta always comes through whole, however large, because
    // splitting one could cut a UTF-8 sequence and refusing one would wedge
    // the reply forever. Adjacent deltas coalesce into one item here: the
    // loader was concatenating them into one transcript update anyway, and
    // saying so in the queue is what lets diagnostics count it. Order
    // against activity doesn't move -- a tool call between two paragraphs
    // still separates them.
    std::vector<StreamItem> take(std::size_t max_text,
                                 std::size_t max_bytes =
                                     api::stream_budget::kReplyDrainBytes) {
        std::vector<StreamItem> out;
        std::lock_guard<std::mutex> lock(mu_);
        std::size_t deltas = 0;
        std::size_t bytes = 0;
        bool held_by_bytes = false;
        while (!items_.empty()) {
            if (items_.front().kind == StreamItem::Kind::Text) {
                if (deltas >= max_text) break;
                if (deltas != 0 && bytes + items_.front().text.size() > max_bytes) {
                    held_by_bytes = true;
                    break;
                }
                ++deltas;
                bytes += items_.front().text.size();
                queued_bytes_ -= std::min(queued_bytes_, items_.front().text.size());
                if (!out.empty() && out.back().kind == StreamItem::Kind::Text) {
                    out.back().text += items_.front().text;
                    out.back().deltas += 1;
                    api::stream_budget::stats()
                        .reply_deltas_coalesced.fetch_add(
                            1, std::memory_order_relaxed);
                    items_.pop_front();
                    continue;
                }
            }
            out.push_back(std::move(items_.front()));
            items_.pop_front();
        }
        if (held_by_bytes)
            api::stream_budget::stats().reply_budgeted_drains.fetch_add(
                1, std::memory_order_relaxed);
        api::stream_budget::stats().reply_bytes_drained.fetch_add(
            bytes, std::memory_order_relaxed);
        pending_.store(items_.size());
        return out;
    }

  private:
    std::mutex mu_;
    std::deque<StreamItem> items_;
    std::size_t queued_bytes_ = 0;
    std::atomic<std::size_t> pending_{0};
};

}  // namespace ecs::model
