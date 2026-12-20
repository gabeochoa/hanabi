// Commands and the surfaces that offer them: the palette and the inbox
// triage both include command_system.h already, so they were never going
// to compile apart from it cheaply.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "command_system.h"
#include "palette_system.h"
#include "inbox_triage_system.h"
#include "bulk_select_system.h"
#include "catalog_board_panels.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_command_system() {
    return std::make_unique<commands::System>();
}

std::unique_ptr<afterhours::SystemBase> make_palette_system() {
    return std::make_unique<PaletteSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_inbox_triage_system() {
    return std::make_unique<InboxTriageSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_bulk_select_system() {
    return std::make_unique<BulkSelectSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_catalog_board_panels_system() {
    return std::make_unique<CatalogBoardPanelsSystem>();
}

void request_settings_pane(AppComponent& app, const char* slug) {
    commands::open_settings_pane(app, slug);
}

}  // namespace ecs
