#pragma once

// A transparent hash for string-keyed tables, so a view can ask the
// question. Archive scans look ids up by the thousand, and an owning
// string a lookup is the allocation the packed scan exists to avoid.

#include <cstddef>
#include <functional>
#include <string_view>

namespace hanabi {

struct TextHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view s) const {
        return std::hash<std::string_view>{}(s);
    }
};

}  // namespace hanabi
