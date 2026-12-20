#pragma once

#include <string>

// The short hash of the commit the binary was built from, plus how many
// commits deep it sits ("am I even on the new build?"). Defined in
// build_stamp.cpp, the one translation unit whose compile takes the stamp
// (-DHANABI_BUILD_STAMP_VALUE, "<count>-<hash>"), so a new commit rebuilds
// one small file and relinks -- not main.cpp, and not the tree.
namespace hanabi {
const char* build_stamp();
// "v0.2.0+1833 (4a4f93a8)": the version a person reads in the corner. The
// count moves on every commit, which a hand-bumped version never reliably
// did, and the hash names the exact build.
std::string display_version();
}
