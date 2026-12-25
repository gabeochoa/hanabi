#pragma once

// Where a send goes when the one slot it needs is already taken.
//
// The loader holds one streamed turn and one plain reply, whatever
// conversation each belongs to. It used to ask only whether the send's
// own conversation was busy, so a message for an idle thread sat in the
// request slot, invisible, for as long as another conversation kept
// streaming -- and a second send overwrote it. The slot is the resource,
// so the slot is what this asks about.
//
// The two slots stay independent. A plain reply doesn't wait behind a
// stream it never needed, and a stream doesn't wait behind a plain
// reply. The steer shares the plain reply's slot, because both settle
// through the same held message.

namespace ecs::model {

enum class SendSlot { Stream, Reply };

struct SendSlots {
    bool streamActive = false;
    bool streamCollecting = false;
    bool sendPending = false;
    bool steerPending = false;
};

inline bool send_slot_busy(SendSlots slots, SendSlot slot) {
    return slot == SendSlot::Stream
               ? slots.streamActive || slots.streamCollecting
               : slots.sendPending || slots.steerPending;
}

// A conversation's own turn always holds its next message, even when
// that turn is using the other slot: order within a conversation isn't
// something a free slot gets to rearrange.
inline bool send_blocked(SendSlots slots, SendSlot slot,
                         bool conversationBusy) {
    return conversationBusy || send_slot_busy(slots, slot);
}

enum class SendRoute { Start, ServerQueue, LocalQueue };

// A request already in the slot blocks a new one too. The loader fills
// a request at the end of its pass, and the composer runs after it, so
// assigning over that request would lose the older message outright.
inline SendRoute route_send(SendSlots slots, SendSlot slot,
                            bool conversationBusy, bool requestOccupied,
                            bool serverQueue) {
    if (!requestOccupied && !send_blocked(slots, slot, conversationBusy))
        return SendRoute::Start;
    return serverQueue ? SendRoute::ServerQueue : SendRoute::LocalQueue;
}

}  // namespace ecs::model
