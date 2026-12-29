#pragma once

// Single source of truth for the app version string. Used by the `--version`
// CLI flag and shown in the Settings footer so the in-app "About" line and the
// CLI never drift. Bump here only; display_version() in build_stamp.h
// appends the commit count and short hash, so every build visibly differs.
#include <sys/sysctl.h>

#include <string>

namespace hanabi {
inline constexpr const char* kVersion = "0.2.0";

// "macOS 15.6", for the context a bug report or a triage draft carries.
// Empty where the system won't say, which the callers already handle.
inline std::string macos_version() {
    char buf[64] = {0};
    std::size_t len = sizeof buf;
    if (::sysctlbyname("kern.osproductversion", buf, &len, nullptr, 0) == 0 &&
        buf[0] != 0)
        return std::string("macOS ") + buf;
    return {};
}
}  // namespace hanabi
