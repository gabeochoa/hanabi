#pragma once

// The standard library, precompiled for the unit tests.
//
// Two hundred test executables each parse <string>, <vector> and friends to
// reach a few hundred lines of assertions, and that parse measured at about
// a tenth of a typical test's compile -- small per test, and tens of
// CPU-seconds across the suite. Nothing project-owned belongs in here: a
// test that includes one header of the app shouldn't rebuild because another
// one changed, and keeping this to the standard library is what guarantees
// that. The system prelude can hold app headers only because every unit
// using it already reads all of them.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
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
