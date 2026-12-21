#pragma once

// What every app system unit starts from, and what the build precompiles.
//
// It began as ui_imports.h and no more: the library's UI layer, the
// components, the theme and the aliases the systems are written against.
// That was the shared floor, and also the expensive part, at roughly seven
// seconds of frontend for a unit that then draws nothing at all, most of it
// instantiating templates the headers call inline. Naming it in one place is
// what lets build.zig compile it once as a precompiled header and hand that
// to each unit, instead of every unit parsing the same 200,000 lines to
// reach its own first line.
//
// The depfiles said the floor had grown past ui_imports.h. Ten of the eleven
// system units (main.cpp counted) were each parsing afterhours' text-input
// plugin on top of the prelude, all eleven parsed native_extras.h, and nine
// or ten parsed the icons, the clipboard and the UI clock. Those are here
// now. The plugin is the one that matters: it's vendored, it's mostly
// templates the headers call inline, and -fpch-instantiate-templates means
// the precompiled copy hands over the instantiations as well as the parse.
//
// Keep it honest, and note that "every unit already reads it" isn't quite
// the whole test. tab_model.h and layout_json.h reach nine of the eleven and
// they stay out, because hanabi edits them constantly: a header in here
// rebuilds the prelude first and its users after it, in series, where today
// those nine units rebuild side by side. A prelude is for code that is common
// AND still. Vendored code qualifies almost by definition, and the few
// hanabi headers above earn it by not having moved in weeks.

#include "ui_imports.h"

#include <afterhours/src/plugins/ui/text_input/text_input.h>

#include "../native_extras.h"
#include "../ui/icons.h"
#include "../util/clipboard.h"
#include "ui_clock.h"
