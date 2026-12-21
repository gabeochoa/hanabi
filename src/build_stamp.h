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
// "hanabi-build-mode=opt=2;sanitize=0;". Deliberately a whole, findable
// string rather than two integers a reader has to know the offsets of:
// scripts/check_build_mode.py reads it out of the binary before any gate
// measures one, so a dev or explicitly unoptimised build can't be mistaken
// for the program the baselines describe. It rides this unit for the same
// reason the hash does -- changing it must not recompile the tree.
const char* build_mode();
// The same fact for a person: "-O0", "-O2", "-O1, sanitized".
std::string build_mode_display();
}
