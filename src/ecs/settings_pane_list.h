#pragma once

// What a host of the settings pane list needs to know, without the sheet.
//
// The sidebar draws the pane list in its own column and the sheet draws the
// rest of Settings beside it, so the two systems genuinely talk. They used
// to talk through settings_system.h whole, which put all 5,900 lines of the
// sheet into the sidebar's translation unit for one function, two anchors
// and one width -- and made any settings edit rebuild the sidebar too. This
// header is that conversation and nothing else; the definition stays in
// settings_system.h, in the unit that owns the sheet.

#include "ui_imports.h"

namespace ecs {

// Below this the sheet cannot sit beside the host and still be read. The
// sheet reads it through SettingsSystem::kMinSheetW, which is this number.
inline constexpr float kSettingsMinSheetW = 520.0f;

// The anchor the hosted list wants focused this frame, handed to the sheet's
// own focus pass because the host draws first and the sheet is the one owner.
inline afterhours::EntityID& hosted_focus_anchor() {
    static afterhours::EntityID id = 0;
    return id;
}

// The search FIELD, when the sidebar draws it. The reference puts "Search
// settings" in the sidebar under the shelf, above the pane list -- not in
// the content pane -- so hosted, the sidebar owns the field and the sheet
// only needs its focusable id to keep the caret and to route Down/Enter.
// 0 when the sidebar did not draw one this frame (sheet path, or too
// narrow to host), in which case the sheet draws its own row as before.
inline afterhours::EntityID& hosted_search_field() {
    static afterhours::EntityID id = 0;
    return id;
}

// The pane list, drawn into whatever host asks for it. The sheet calls this
// with its own column; the sidebar calls it with the sidebar's, at the width
// the sidebar reserves and over the sidebar's own fill -- the host owns both,
// so the list never paints a background or carries a width of its own.
void render_settings_pane_list(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app, float width, bool rail,
                               float height = 0.0f);

}  // namespace ecs
