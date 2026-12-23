// A singleton lookup reads the collection's membership list, so a steady
// frame pays nothing to rediscover an entity that never moves. The query
// it replaced allocated its filter and its results on every call; this
// counts both spellings so the saving can't quietly come back.

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <new>

#include <afterhours/src/core/entity_query.h>

#include "../../src/entity_lookup.h"

static int g_failures = 0;
#define REQUIRE(cond)                                                   \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);     \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

static unsigned long long g_allocs = 0;
static bool g_counting = false;
void* operator new(std::size_t n) {
    if (g_counting) ++g_allocs;
    void* p = std::malloc(n == 0 ? 1 : n);
    if (p == nullptr) throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t n) { return operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

struct App : afterhours::BaseComponent { int value = 7; };
struct Tab : afterhours::BaseComponent { int value = 0; };
struct Active : afterhours::BaseComponent {};

int main() {
    afterhours::EntityCollection collection;
    auto& first = collection.createEntity();
    first.addComponent<Tab>().value = 1;
    auto& app = collection.createEntity();
    app.addComponent<App>();
    // Pending on purpose: the lookup merges the way force_merge did, so a
    // tab created earlier in the frame is already findable.
    auto& active = collection.createEntity();
    active.addComponent<Tab>().value = 2;
    active.addComponent<Active>();

    REQUIRE(hanabi::first_component<App>(collection)->value == 7);
    REQUIRE(hanabi::first_entity_with<Tab>(collection) == &first);
    REQUIRE((hanabi::first_entity_with<Tab, Active>(collection) == &active));
    REQUIRE(hanabi::entities_with<Tab>(collection).size() == 2);

    constexpr int kReps = 500;
    g_allocs = 0;
    g_counting = true;
    for (int i = 0; i < kReps; ++i)
        REQUIRE(hanabi::first_component<App>(collection) != nullptr);
    g_counting = false;
    const unsigned long long ours = g_allocs;

    g_allocs = 0;
    g_counting = true;
    for (int i = 0; i < kReps; ++i) {
        auto q = afterhours::EntityQuery<>(collection, {.force_merge = true})
                     .whereHasComponent<App>()
                     .gen();
        REQUIRE(!q.empty());
    }
    g_counting = false;
    std::printf("  lookup %llu, query %llu, over %d calls\n", ours, g_allocs,
                kReps);
    REQUIRE(ours == 0);
    REQUIRE(g_allocs >= static_cast<unsigned long long>(kReps));

    if (g_failures != 0) return 1;
    std::puts("entity lookup: PASS");
    return 0;
}
