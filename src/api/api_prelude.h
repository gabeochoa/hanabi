#pragma once

// nlohmann/json and the standard library around it, precompiled for the
// units that speak JSON without opening a socket.
//
// json.hpp is 893 KB of header-only templates, and nine app units parsed it
// separately because the only prelude in the tree belonged to the ECS
// systems, which reach JSON through components.h and so had it precompiled
// already. It's vendored, so it changes when somebody updates it and at no
// other time, which makes it the safest thing a prelude can hold.
//
// Nothing of hanabi's belongs here. client.h and types.h would save a little
// more parse and cost much more than that: they're edited constantly, and a
// header in a prelude rebuilds the prelude and then every user of it in
// series, where today those users rebuild side by side.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"
