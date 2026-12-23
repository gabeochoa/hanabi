#include "build_stamp.h"

#include "version.h"

#include <cstdlib>

#ifndef HANABI_BUILD_STAMP_VALUE
#define HANABI_BUILD_STAMP_VALUE "unknown"
#endif
#ifndef HANABI_BUILD_OPT_VALUE
#define HANABI_BUILD_OPT_VALUE 2
#endif
#ifndef HANABI_BUILD_SANITIZE_VALUE
#define HANABI_BUILD_SANITIZE_VALUE 0
#endif

#define HANABI_STRINGIFY_INNER(x) #x
#define HANABI_STRINGIFY(x) HANABI_STRINGIFY_INNER(x)

namespace hanabi {
const char* build_stamp() {
    // Settings prints this, so a frozen capture freezes it too.
    if (const char* frozen = std::getenv("HANABI_DISPLAY_VERSION");
        frozen && *frozen)
        return "capture";
    return HANABI_BUILD_STAMP_VALUE;
}

const char* build_mode() {
    return "hanabi-build-mode=opt=" HANABI_STRINGIFY(HANABI_BUILD_OPT_VALUE)
           ";sanitize=" HANABI_STRINGIFY(HANABI_BUILD_SANITIZE_VALUE) ";";
}

std::string build_mode_display() {
    std::string out = "-O" HANABI_STRINGIFY(HANABI_BUILD_OPT_VALUE);
    if (HANABI_BUILD_SANITIZE_VALUE) out += ", sanitized";
    return out;
}

std::string display_version() {
    // Screenshot baselines freeze this: the git stamp moves every commit,
    // so the sidebar footer alone failed nearly every scene at 0.0000%.
    if (const char* frozen = std::getenv("HANABI_DISPLAY_VERSION");
        frozen && *frozen)
        return frozen;
    const std::string stamp = HANABI_BUILD_STAMP_VALUE;
    const auto dash = stamp.rfind('-');
    if (dash == std::string::npos || dash == 0)
        return std::string("v") + kVersion;
    return std::string("v") + kVersion + "+" + stamp.substr(0, dash) +
           " (" + stamp.substr(dash + 1) + ")";
}
}
