#pragma once

// What every app system unit starts from, and what the build precompiles.
//
// This is ui_imports.h and no more: the library's UI layer, the components,
// the theme and the aliases the systems are written against. It was already
// the shared floor -- ui_imports.h said so -- and it is also the expensive
// part, at roughly seven seconds of frontend for a unit that then draws
// nothing at all, most of it instantiating templates the headers call inline.
// Naming it in one place is what lets build.zig compile it once as a
// precompiled header and hand that to each unit, instead of every unit
// parsing the same 200,000 lines to reach its own first line.
//
// Keep it honest: a header belongs here only when essentially every system
// already includes it. Anything narrower would make units rebuild for edits
// they never read, which is the coupling the split exists to remove.

#include "ui_imports.h"
