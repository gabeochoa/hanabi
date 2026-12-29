// menubar.h
// C API for the native macOS menu-bar extra (NSStatusItem). Implemented in
// menubar.mm (Obj-C++). The C++ app calls these from main.cpp; the AppKit
// side lives entirely behind this extern "C" seam, mirroring the pattern used
// by metal_activate_app() in sokol_impl.mm.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Create the NSStatusItem (idempotent — safe to call more than once). Must run
// on the main thread AFTER NSApp exists. NEVER call from the headless path.
void menubar_install(void);

// Update the menu-bar title + the live status row to reflect the blocked
// count. Cheap; safe to call every frame (the .mm no-ops if unchanged).
void menubar_set_blocked(int n);
// The preview's menu-bar chip beside the glyph ("2 working · 1 needs you"),
// or an empty string while its switch is off. Change-guarded.
void menubar_set_chip(const char* text);
// Faces: the status item wears the resting face (the reference's MenuBarIcon.faces,
// a template image of Face.neutral) instead of the spark; off restores it.
void menubar_set_faces(bool on);
// What the Faces face says (ui/face_menubar.h): threads waiting on you, runs in
// flight, and whether the catalog can be read. Change-guarded; call per frame.
void menubar_set_faces_mood(int needsYou, int working, bool offline);

// Action flags set by the menu items, polled + cleared by the C++ side once
// per frame. Each returns true exactly once per fire, then clears.
bool menubar_take_show(void);
bool menubar_take_new_task(void);
void menubar_refresh_shortcuts(void);
void menubar_set_shortcut_recording(int command);
bool menubar_command_pending(void);
bool menubar_take_command(int* command);
bool menubar_recorded_shortcut_pending(void);
bool menubar_take_recorded_shortcut(int* key, unsigned char* modifiers);
void menubar_diagnostics(char* out, int cap);
bool menubar_edit_binding(const char* selector, unsigned short* key_code,
                           unsigned long long* modifiers);
void menubar_simulate_command(int command);
void menubar_set_command_enabled(int command, bool enabled);
// Quit, asking first when the setting says to. The question is a sheet on
// the window, so this returns before it's answered; the sheet's own
// completion is what terminates, and only on Quit.
void menubar_request_quit(void);
void menubar_push_edit_verb(int verb);
bool menubar_take_edit_verb(int* verb);
bool menubar_command_enabled(int command);
// A Cmd chord the reader's keybinding rules claim, taken by the native
// monitor before the main menu could answer it. The command system
// resolves it through the registry, defaults included.
bool menubar_take_rule_chord(int* key, unsigned char* modifiers);
// 1 while a Cmd+Q hold is under way, 2 after the first of a double
// press, 0 otherwise. Taken once, so the hint shows once per attempt.
int menubar_take_quit_hint(void);
// Escape pressed with a modifier down. AppKit never turns that into a key
// down the app can poll -- a scripted Control+Escape left the recent
// switcher up and the release committed it -- so the chord monitor hands
// it over instead. Bare Escape keeps its exact path.
bool menubar_take_modified_escape(void);

#ifdef __cplusplus
}
#endif
