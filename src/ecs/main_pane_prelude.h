#pragma once

// The main pane's own header, precompiled for the five units that define it.
//
// Splitting the class into units grouped by what they draw only helps if the
// units don't each pay the whole header again. main_pane_system.h still
// carries the declarations, the small helpers, the nested types and the
// hundred-odd headers those need, and parsing that was most of each new
// unit's compile -- five units bought parallelism by spending several times
// the compiler CPU. Precompiling it once, on top of the system floor, is
// what makes the split a saving rather than a trade.
//
// The coupling this accepts is narrow and worth naming. Editing the header
// rebuilds this prelude and then the five units, in series, where they'd
// otherwise rebuild side by side; editing a method doesn't touch it at all.
// That's the right way round now, because the methods are where the work is
// and the header is mostly declarations that change when a method is added.

#include "system_prelude.h"
#include "main_pane_system.h"
