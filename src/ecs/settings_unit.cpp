// The settings sheet, with the shortcuts sheet and the theme rotation
// it already includes.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "settings_system.h"
#include "shortcuts_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_settings_system() {
    return std::make_unique<SettingsSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_shortcuts_system() {
    return std::make_unique<ShortcutsSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_theme_rotation_system() {
    return std::make_unique<ThemeRotationSystem>();
}

}  // namespace ecs
