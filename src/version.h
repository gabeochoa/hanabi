#pragma once

// Single source of truth for the app version string. Used by the `--version`
// CLI flag and shown in the Settings footer so the in-app "About" line and the
// CLI never drift. Bump here only; display_version() in build_stamp.h
// appends the commit count and short hash, so every build visibly differs.
namespace hanabi {
inline constexpr const char* kVersion = "0.2.0";
}  // namespace hanabi
