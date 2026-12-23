// The one translation unit that defines the global operator new counters.
//
// It used to be main.cpp, with the define in front of its prof.h include.
// Then main.cpp took a precompiled prelude, the prelude reaches prof.h
// through ui_imports.h, and #pragma once made the include under the define
// a no-op: the counters quietly left the binary and every allocation gate
// read 0.0 a frame. Nothing failed, because zero allocations is what a
// ceiling wants to hear. A unit of its own takes no prelude, so the define
// is the first thing its prof.h sees, and alloc_gate.sh now refuses a zero.

#define HANABI_PROF_DEFINE_ALLOC_COUNTERS
#include "prof.h"
