// The loader's one stream and one plain reply, and where a send goes
// when either is somebody else's for a while.
#include <cstdio>

#include "../../src/ecs/send_routing.h"

using namespace ecs::model;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                              \
        }                                                              \
    } while (0)

int main() {
    std::printf("=== test_send_routing ===\n");
    const SendSlots idle;
    SendSlots streaming;
    streaming.streamActive = true;
    SendSlots collecting;
    collecting.streamCollecting = true;
    SendSlots replying;
    replying.sendPending = true;
    SendSlots steering;
    steering.steerPending = true;

    // The common case still starts, whichever slot it needs.
    CHECK(route_send(idle, SendSlot::Stream, false, false, true) ==
          SendRoute::Start);
    CHECK(route_send(idle, SendSlot::Reply, false, false, false) ==
          SendRoute::Start);

    // The bug: this conversation is idle, but another one holds the
    // stream. A server queue takes the message now; without one, the
    // visible local queue does. Neither leaves it in the request.
    CHECK(route_send(streaming, SendSlot::Stream, false, false, true) ==
          SendRoute::ServerQueue);
    CHECK(route_send(streaming, SendSlot::Stream, false, false, false) ==
          SendRoute::LocalQueue);
    CHECK(route_send(collecting, SendSlot::Stream, false, false, true) ==
          SendRoute::ServerQueue);
    CHECK(route_send(replying, SendSlot::Reply, false, false, true) ==
          SendRoute::ServerQueue);
    // A steer and a plain reply settle through the same held message,
    // so they share a slot even though only one of them is a reply.
    CHECK(route_send(steering, SendSlot::Reply, false, false, false) ==
          SendRoute::LocalQueue);

    // The slots don't borrow each other's waits.
    CHECK(route_send(streaming, SendSlot::Reply, false, false, false) ==
          SendRoute::Start);
    CHECK(route_send(replying, SendSlot::Stream, false, false, false) ==
          SendRoute::Start);

    // Its own turn holds a conversation's next message even on the
    // other slot, and an older request isn't overwritten by a new one.
    CHECK(route_send(replying, SendSlot::Stream, true, false, false) ==
          SendRoute::LocalQueue);
    CHECK(route_send(idle, SendSlot::Stream, false, true, true) ==
          SendRoute::ServerQueue);
    CHECK(route_send(idle, SendSlot::Reply, false, true, false) ==
          SendRoute::LocalQueue);

    if (failures == 0) { std::printf("OK\n"); return 0; }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
