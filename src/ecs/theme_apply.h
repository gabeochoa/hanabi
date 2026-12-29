#pragma once

// Applying a theme choice and the two editable colours, in one place.
//
// Settings had these to itself until the palette learned to change the
// theme too. Two copies would drift in the details that matter --
// which choice persists, that System stays System instead of freezing
// to whatever the OS said at click time, that picking by hand buys a
// whole rotation interval -- so the setters live here and both
// surfaces call them.

#include <string>

#include "../native_extras.h"
#include "../settings.h"
#include "../ui/theme.h"
#include "components.h"
#include "theme_rotation_system.h"

namespace ecs::theme_apply {

inline void theme(AppComponent& app, const std::string& value) {
    app.themeChoice = value;
    // "System" now tracks the real macOS appearance, and the choice
    // persists as the CHOICE, so System stays System across relaunch and
    // re-resolves against the OS each launch. The setter asks for the
    // coalesced save; writing here too would put the whole file back
    // inside the click that picked the theme.
    Settings::get().set_theme(value);
    ::theme::set_look(::theme::look_for_choice(value, hanabi::os_is_dark_mode()));
    // Picking a theme by hand buys a WHOLE interval of it, rather than
    // however many seconds were left on the rotation clock.
    theme_rotation::restart();
}

// Apply and persist a colour choice. The theme setter re-layers the
// token over the active palette immediately, so every surface retints
// this frame.
inline void accent(const std::string& key) {
    ::theme::set_accent_choice(key);
    Settings::get().set_accent_choice(key);
}
inline void highlight(const std::string& key) {
    ::theme::set_highlight_choice(key);
    Settings::get().set_highlight_choice(key);
}

// The appearance after this one: System, then the light preset last
// worn, then the dark one, then System again. A named preset isn't
// thrown away by cycling past it, because the light and dark halves
// each remember their own last choice (theme.h).
inline std::string next_appearance(const std::string& choice) {
    if (choice == "system") return ::theme::g_last_light;
    return ::theme::choice_is_light(choice, false)
               ? ::theme::g_last_dark
               : "system";
}

}  // namespace ecs::theme_apply
