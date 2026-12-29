#pragma once

// The app's systems, as far as main.cpp is concerned.
//
// main.cpp used to include every system header itself, which made it a
// 90-second translation unit at -O2 -- 73 of those seconds in the LLVM
// backend, because the optimizer was handed 83,000 lines of app systems and
// the header-only UI layer under them as one module. No amount of parallelism
// goes under a single unit, so that file was the clean build's critical path
// and also the price of touching anything the app draws: one changed padding
// constant in the sidebar recompiled the transcript, the settings sheet, the
// loader and the scripted commands with it.
//
// Each factory below is defined in the unit named beside it, and that unit is
// the only place its systems are compiled. main.cpp still decides the order,
// which matters more than it looks: component ids are handed out on first
// use, so a registration order that moved would renumber the app's components
// under it. The order didn't move. Nothing about a system changed either --
// the headers are where they were, and a unit file is a handful of includes
// and these factories.
//
// Why this is safe to do at all is worth writing down, because header-only
// code usually isn't. A namespace-scope `static` variable or an anonymous
// namespace in a header gives every unit its own copy, so a singleton would
// quietly become one singleton per unit. There are none in src/: every piece
// of shared state sits in an inline function or a class method, and those
// have one definition program-wide however many units include them. The
// library is built the same way, with one exception that doesn't bite --
// `imm::default_component_size` is a namespace-scope static that nothing
// ever writes (afterhours_gaps.md #650). The app was already several units
// over this layer (preload, the font system, the native files), which is the
// same bet taken earlier and never lost.

#include <memory>

namespace afterhours {
class SystemBase;
}

namespace ecs {

// main_pane_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_main_pane_system();
std::unique_ptr<afterhours::SystemBase> make_send_routing_system();
// sidebar_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_sidebar_system();
// The lava lamp's pass, run before a frame opens (ecs/shell_chrome.h).
void render_backdrop_gpu_pass();
// settings_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_settings_system();
std::unique_ptr<afterhours::SystemBase> make_shortcuts_system();
std::unique_ptr<afterhours::SystemBase> make_theme_rotation_system();
// loader_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_loader_system();
std::unique_ptr<afterhours::SystemBase> make_layout_system();
// tab_bar_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_tab_bar_system();
std::unique_ptr<afterhours::SystemBase> make_tab_flow_system();
// command_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_command_system();
std::unique_ptr<afterhours::SystemBase> make_palette_system();
std::unique_ptr<afterhours::SystemBase> make_inbox_triage_system();
std::unique_ptr<afterhours::SystemBase> make_bulk_select_system();
std::unique_ptr<afterhours::SystemBase> make_catalog_board_panels_system();
// plugin_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_plugin_system();
// companion_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_companion_system();
std::unique_ptr<afterhours::SystemBase> make_companion_container_system();
// artifact_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_artifact_viewer_system();
std::unique_ptr<afterhours::SystemBase> make_artifact_fetch_system();
// memory_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_memory_system();
// overlay_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_auth_system();
std::unique_ptr<afterhours::SystemBase> make_bug_report_system();
std::unique_ptr<afterhours::SystemBase> make_issue_system();
std::unique_ptr<afterhours::SystemBase> make_markup_system();
std::unique_ptr<afterhours::SystemBase> make_capture_helper_system();
std::unique_ptr<afterhours::SystemBase> make_rename_modal_system();
std::unique_ptr<afterhours::SystemBase> make_view_editor_system();
std::unique_ptr<afterhours::SystemBase> make_new_thread_system();
std::unique_ptr<afterhours::SystemBase> make_toast_system();
// input_unit.cpp
std::unique_ptr<afterhours::SystemBase> make_escape_system();
std::unique_ptr<afterhours::SystemBase> make_pane_zoom_system();
std::unique_ptr<afterhours::SystemBase> make_arrow_system();
std::unique_ptr<afterhours::SystemBase> make_activate_system();
std::unique_ptr<afterhours::SystemBase> make_focus_visible_system();
std::unique_ptr<afterhours::SystemBase> make_focus_routing_system();
std::unique_ptr<afterhours::SystemBase> make_char_backlog_system();
std::unique_ptr<afterhours::SystemBase> make_keyboard_claim_system();
std::unique_ptr<afterhours::SystemBase> make_text_edit_chords_system();
std::unique_ptr<afterhours::SystemBase> make_attachment_intake_system();
std::unique_ptr<afterhours::SystemBase> make_scrollbar_occlusion_reset_system();
std::unique_ptr<afterhours::SystemBase> make_scrollbar_occlusion_system();
std::unique_ptr<afterhours::SystemBase> make_scroll_snap_system();
std::unique_ptr<afterhours::SystemBase> make_pointer_state_system();
std::unique_ptr<afterhours::SystemBase> make_tooltip_system();
std::unique_ptr<afterhours::SystemBase> make_widget_retire_system();
std::unique_ptr<afterhours::SystemBase> make_screen_reader_system();
std::unique_ptr<afterhours::SystemBase> make_transcript_document_system();
std::unique_ptr<afterhours::SystemBase> make_publish_accessibility_system();
std::unique_ptr<afterhours::SystemBase> make_accessibility_action_system();

// The loader's persistence counters, which the idle timing prints. They live
// on LoaderSystem, and main.cpp shouldn't compile the loader to read four
// numbers, so loader_unit.cpp answers for them.
struct LoaderPersistStats {
    long requests = 0;
    long calls = 0;
    double total_ms = 0.0;
    double max_ms = 0.0;
};
LoaderPersistStats loader_persist_stats();

// Opening Settings on a named pane, from command_unit.cpp for the same reason.
struct AppComponent;
void request_settings_pane(AppComponent& app, const char* slug);

}  // namespace ecs
