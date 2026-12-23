#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>

#include "../../src/util/small_vector.h"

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

int main() {
    g_counting = true;
    for (int rep = 0; rep < 500; ++rep) {
        hanabi::SmallVector<int, 8> v;
        for (int i = 0; i < 8; ++i) v.push_back(i);
        REQUIRE(v.size() == 8 && v.back() == 7);
    }
    g_counting = false;
    REQUIRE(g_allocs == 0);

    // Spilling keeps every element and the order, then clearing starts over.
    hanabi::SmallVector<std::string, 2> v = {"a", "b"};
    v.push_back("c");
    v.push_back("d");
    REQUIRE(v.size() == 4);
    REQUIRE(v[0] == "a" && v[1] == "b" && v[2] == "c" && v[3] == "d");
    const auto copy = v;
    REQUIRE(copy.size() == 4 && copy.back() == "d");
    v.clear();
    v.push_back("again");
    REQUIRE(v.size() == 1 && v[0] == "again");
    if (g_failures != 0) return 1;
    std::puts("small vector: PASS");
    return 0;
}
