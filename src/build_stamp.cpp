#include "build_stamp.h"

#include "version.h"

#ifndef HANABI_BUILD_STAMP_VALUE
#define HANABI_BUILD_STAMP_VALUE "unknown"
#endif

namespace hanabi {
const char* build_stamp() { return HANABI_BUILD_STAMP_VALUE; }

std::string display_version() {
    const std::string stamp = HANABI_BUILD_STAMP_VALUE;
    const auto dash = stamp.rfind('-');
    if (dash == std::string::npos || dash == 0)
        return std::string("v") + kVersion;
    return std::string("v") + kVersion + "+" + stamp.substr(0, dash) +
           " (" + stamp.substr(dash + 1) + ")";
}
}
