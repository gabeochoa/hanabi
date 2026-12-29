#pragma once

// Choosing the app theme, and importing one.
//
// Settings, a dropped theme file and a settings import all end at the same
// place: the choice stored, the look applied, the rotation clock given a
// whole interval. Keeping that in one function is what stops a drop from
// painting a theme a relaunch hasn't heard of.

#include <string>

#include "../native_extras.h"  // hanabi::os_is_dark_mode (System theme)
#include "../settings.h"
#include "../ui/theme.h"
#include "components.h"
#include "theme_rotation_system.h"  // theme_rotation::restart

namespace ecs {

inline void apply_theme_choice(AppComponent& app, const std::string& value) {
    app.themeChoice = value;
    // "System" now tracks the real macOS appearance; a filed preset and an
    // imported theme are explicit, and both resolve through the same table.
    const theme::Look look =
        theme::look_for_choice(value, hanabi::os_is_dark_mode());
    // Persist the CHOICE, so System stays System across relaunch and an
    // imported theme stays itself rather than the side it landed on.
    Settings::get().set_theme(value);
    theme::set_look(look);
    // Picking a theme by hand buys a WHOLE interval of it, rather than
    // however many seconds were left on the rotation clock.
    theme_rotation::restart();
}

// One theme file into the store, the tokens and the window. The Import
// button and the drop intake share it, so the two routes can't drift into
// importing different things.
inline Settings::ThemeImport import_theme_into_app(AppComponent& app,
                                                   const std::string& path) {
    Settings::ThemeImport done = Settings::get().import_theme_file(path);
    if (done.id.empty()) {
        app.themeImportNote = "Not imported: " + done.error + ".";
        return done;
    }
    theme::set_imported_themes(Settings::get().get_imported_themes());
    app.themeImportNote.clear();
    apply_theme_choice(app, hanabi::imported_themes::choice_for(done.id));
    return done;
}

}  // namespace ecs
