#pragma once

// Whether the palette lists a menu command: it's in the menu and it can act
// now. There is no palette flag on a definition any more, because a flag is
// a second list and second lists drift.

#include "menu_catalog.h"
#include "menubar.h"
#include "shortcuts.h"

namespace hanabi::palette_rows {

inline bool lists(const hanabi::shortcuts::Definition& item) {
    return hanabi::menu_catalog::in_menu(item.command) &&
           menubar_command_enabled(static_cast<int>(item.command));
}

}
