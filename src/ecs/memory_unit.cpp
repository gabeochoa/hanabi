// The memory page alone. It reaches the screen-capture and attachment
// intake code, which nothing else in the old companion unit wanted.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "memory_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_memory_system() {
    return std::make_unique<MemorySystem>();
}

}  // namespace ecs
