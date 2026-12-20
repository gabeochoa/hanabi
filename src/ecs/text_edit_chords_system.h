#pragma once

// ---------------------------------------------------------------------------
// The editing chords afterhours has no action for.
//
// The key table (src/input_mapping.h) covers everything the widget itself can
// carry out: word motion, word delete, line ends, select-all. macOS has one
// more that the library has no InputAction for at all — Cmd+Backspace, delete
// from the caret back to the start of the line — and vendor/afterhours is
// read-only here, so it is hanabi's to do (afterhours_gaps.md #257).
//
// HOW IT DOES IT, AND WHY NOT THE OBVIOUS WAY. The obvious way is to erase the
// text out of the field's state directly, the way the library's own
// delete_word_before_cursor does. That does not survive the frame. The widget
// is immediate-mode and re-seeds itself from the std::string it is bound to on
// every call:
//
//     if (s.text() != text) { s.storage.clear(); s.storage.insert(0, text); }
//
// An outside system that erases from the state and not from the bound string
// leaves the two disagreeing, and that line puts the deleted text straight
// back — with the caret thrown to the end for good measure. It is why
// escape-to-clear in main_pane_system.h has to clear BOTH, and why doing this
// generically that way would mean naming every bound string in the app.
//
// So this sets the SELECTION and lets the widget do the deleting. A selection
// is not text, so the re-seed above never fires on it; the widget's own
// TextBackspace sees a selection and deletes it, pushes the undo snapshot, and
// writes the result back to the bound string. One consequence worth stating:
// this must run BEFORE the pane builds its UI, since the widget consumes the
// same keypress later in the same frame.
//
// Cmd+Backspace is deliberately NOT in the key table. An explicit chord on
// BACKSPACE would claim the key (suppress_permissive_duplicates in
// input_system.h) and suppress the plain TextBackspace binding — the very one
// this relies on to perform the delete. So the modifier is read off the key
// state instead, and reads Ctrl as well as Cmd for the reason keys.h gives.
// ---------------------------------------------------------------------------

#include <cstdio>
#include <string>

#include "../keys.h"
#include "../menubar.h"
#include "../shortcuts.h"
#include "../native_extras.h"
#include "../ui/text_select.h"
#include "attachment_intake_system.h"
#include "components.h"
#include "keyboard_focus.h"
#include "text_edit_actions.h"
#include "ui_imports.h"

namespace ecs {

namespace edit_actions {

inline EditOwner perform(AppComponent& app, EditVerb verb) {
    auto* area = focused_text_area();
    auto* field = area == nullptr ? focused_text_field() : nullptr;
    const Focus focus{composer_field_focused(), area != nullptr, field != nullptr};
    char path[4096] = {};
    const bool image = verb == EditVerb::Paste && focus.composer && native_take_clipboard_image(path, sizeof(path));
    const char* refusal = (verb == EditVerb::Paste && focus.composer && !image)
                              ? native_take_clipboard_image_refusal()
                              : "";
    const bool refused = refusal != nullptr && refusal[0] != '\0';
    const EditOwner owner = owner_for(verb, focus, image || refused);
    switch (owner) {
        case EditOwner::Image:
            if (refused) AttachmentIntakeSystem::refuse(app, refusal);
            else AttachmentIntakeSystem::add(app, path);
            break;
        case EditOwner::Field:
            if (verb == EditVerb::Paste && focus.composer) app.composerPastePending = true;
            pending_field_edits().push(focused_text_entity(), verb);
            break;
        case EditOwner::Transcript: hanabi::text_select::copy(); break;
        case EditOwner::None: break;
    }
    return owner;
}

inline bool chord_pressed(EditVerb verb) {
    using hanabi::keys::shortcut_pressed;
    using hanabi::shortcuts::CommandModifier;
    using hanabi::shortcuts::Shortcut;
    using hanabi::shortcuts::ShiftModifier;
    switch (verb) {
        case EditVerb::Undo: return shortcut_pressed(Shortcut{hanabi::keys::kZ, CommandModifier});
        case EditVerb::Redo:
            return shortcut_pressed(
                Shortcut{hanabi::keys::kZ, static_cast<std::uint8_t>(CommandModifier | ShiftModifier)});
        case EditVerb::Cut: return shortcut_pressed(Shortcut{hanabi::keys::kX, CommandModifier});
        case EditVerb::Copy: return shortcut_pressed(Shortcut{hanabi::keys::kC, CommandModifier});
        case EditVerb::Paste: return shortcut_pressed(Shortcut{hanabi::keys::kV, CommandModifier});
        case EditVerb::SelectAll: return false;
        case EditVerb::Count: break;
    }
    return false;
}

}

struct TextEditChordsSystem : afterhours::System<> {
    bool should_iterate() const override { return false; }

    // Option+Left/Right over a selection in a text AREA: collapse to the
    // selection's near edge and stop, as macOS (and the single-line field)
    // does. text_area's word motion always steps a word from the caret
    // (afterhours_gaps.md #260), and runs in the same call that reads the
    // key, so it cannot be skipped -- but it can be AIMED: the caret is put
    // where one word step lands exactly on the edge (the library's own
    // find_word_end/find_word_start decide that), with no selection, and the
    // widget's step later this frame finishes the move. Runs before the
    // panes build, like the Cmd+Backspace chord below.
    static void collapse_before_word_motion() {
        if (!hanabi::keys::option_down() || hanabi::keys::shift_down() ||
            hanabi::keys::cmd_or_ctrl_down())
            return;
        const bool right = hanabi::keys::pressed(hanabi::keys::kRight);
        const bool left = hanabi::keys::pressed(hanabi::keys::kLeft);
        if (right == left) return;
        auto* area = focused_text_area();
        if (area == nullptr || !area->has_selection()) return;
        const std::string text = area->text();
        const size_t target = right ? area->selection_end() : area->selection_start();
        size_t from = target;
        bool found = false;
        if (right) {
            for (size_t p = target; p-- > 0;)
                if (afterhours::text_input::find_word_end(text, p) == target) {
                    from = p;
                    found = true;
                    break;
                }
        } else {
            for (size_t p = target + 1; p <= text.size(); ++p)
                if (afterhours::text_input::find_word_start(text, p) == target) {
                    from = p;
                    found = true;
                    break;
                }
        }
        if (!found) return;
        area->cursor_position = from;
        area->clear_selection();
    }

    void once(float) override {
        if (auto& pending = edit_actions::pending_field_edits(); !pending.verbs.empty()) {
            std::fprintf(stderr, "[edit-actions] %zu field verb(s) for entity %d were not applied last frame (field not built)\n",
                         pending.verbs.size(), pending.target);
            pending.clear();
        }
        auto* app = find_singleton<AppComponent>();
        if (app != nullptr) {
            int verb = -1;
            while (menubar_take_edit_verb(&verb))
                edit_actions::perform(*app, static_cast<edit_actions::EditVerb>(verb));
            for (int v = 0; v < static_cast<int>(edit_actions::EditVerb::Count); ++v) {
                const auto verb = static_cast<edit_actions::EditVerb>(v);
                if (edit_actions::chord_pressed(verb)) edit_actions::perform(*app, verb);
            }
        }
        collapse_before_word_motion();
        if (!hanabi::keys::cmd_or_ctrl_down()) return;
        if (!hanabi::keys::pressed(hanabi::keys::kBackspace)) return;

        auto* st = focused_text_field();
        if (!st) return;
        // A selection already stands in for the range to delete; macOS deletes
        // it and nothing more.
        if (st->has_selection()) return;

        const std::string text = st->text();
        const size_t caret = std::min(st->cursor_position, text.size());
        if (caret == 0) return;

        // Back to the start of the line, not the start of the field. The two
        // are the same in a single-line composer; written this way so it stays
        // right if the field ever grows a second line.
        const size_t nl = text.rfind('\n', caret - 1);
        const size_t line_start = (nl == std::string::npos) ? 0 : nl + 1;
        if (line_start >= caret) return;

        st->selection_anchor = line_start;
        st->cursor_position = caret;
    }
};

}  // namespace ecs
