#pragma once

// ---------------------------------------------------------------------------
// Edit verbs and the chords the key table can't express.
//
// The table (src/input_mapping.h) now binds line kills explicitly, which
// retired this file's old Cmd+Backspace selection trick: the library gained
// a default for that chord, so the trick, the default and the bare
// Backspace all fired on one press and a multiline field lost its newline
// too. What stays here is routing (who owns copy/cut/paste/undo, including
// image paste for a real composer only), the word-motion collapse, and
// vertical caret chords, which move only the caret and selection -- never
// text, because the widget re-seeds text from its bound string each frame.
// ---------------------------------------------------------------------------

#include <cstdio>
#include <cstdlib>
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

// `inline_paste` is Cmd+Shift+V: the words themselves, past the
// large-paste file and past an image on the pasteboard alike.
inline EditOwner perform(AppComponent& app, EditVerb verb,
                         bool inline_paste = false) {
    auto* area = focused_text_area();
    auto* field = area == nullptr ? focused_text_field() : nullptr;
    const Focus focus{composer_field_focused(), area != nullptr, field != nullptr};
    char path[4096] = {};
    const bool image = verb == EditVerb::Paste && !inline_paste && focus.composer && native_take_clipboard_image(path, sizeof(path));
    const char* refusal = (verb == EditVerb::Paste && !inline_paste && focus.composer && !image)
                              ? native_take_clipboard_image_refusal()
                              : "";
    const bool refused = refusal != nullptr && refusal[0] != '\0';
    const EditOwner owner = owner_for(verb, focus, image || refused);
    if (std::getenv("HANABI_DBG_EDIT"))
        std::fprintf(stderr, "[edit] perform verb=%d composer=%d area=%d field=%d entity=%d owner=%d\n",
                     (int)verb, (int)focus.composer, (int)focus.area, (int)focus.field,
                     focused_text_entity(), (int)owner);
    switch (owner) {
        case EditOwner::Image:
            if (refused) AttachmentIntakeSystem::refuse(app, refusal);
            else AttachmentIntakeSystem::add(app, path);
            break;
        case EditOwner::Field:
            // A paste too large for the box becomes a named text file
            // here, before the field ever sees it (large_paste.h).
            // Only the composer's own paste: a search field or an ask
            // card keeps its words, however many there are.
            if (verb == EditVerb::Paste && !inline_paste && focus.composer &&
                AttachmentIntakeSystem::add_large_paste(
                    app, hanabi::clipboard::get_text()))
                break;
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

    // Vertical caret chords Cocoa gives every field. Cmd+Up/Down are the
    // document ends (Option+Up/Down stay conversation navigation), and a
    // plain Up/Down (or
    // Ctrl+P/N) inside a multiline area moves a source line when there is
    // one in that direction. WidgetUp/Down stay unbound because the
    // composer's history walk reads the caret after the widget would have
    // moved it; here the arrow intent is spent instead, so one press never
    // moves the caret AND recalls history. At the first/last line the
    // intent stands and history keeps the key, as it always has.
    static void vertical_caret(AppComponent& app) {
        const bool upKey = hanabi::keys::pressed(hanabi::keys::kUp);
        const bool downKey = hanabi::keys::pressed(hanabi::keys::kDown);
        const bool ctrlP = hanabi::keys::ctrl_down() && hanabi::keys::pressed(hanabi::keys::kP);
        const bool ctrlN = hanabi::keys::ctrl_down() && hanabi::keys::pressed(hanabi::keys::kN);
        const bool up = upKey || ctrlP;
        const bool down = downKey || ctrlN;
        if (up == down) return;
        auto* st = focused_text_field();
        if (st == nullptr) return;
        const std::string text = st->text();
        const size_t caret = std::min(st->cursor_position, text.size());
        const auto land = [&](size_t to) {
            if (hanabi::keys::shift_down()) {
                if (!st->selection_anchor) st->selection_anchor = caret;
            } else {
                st->clear_selection();
            }
            st->cursor_position = to;
            afterhours::text_input::reset_blink(*st);
            app.arrow = ArrowIntent::None;
            app.arrowDelta = 0;
        };
        if ((upKey || downKey) && hanabi::keys::cmd_down() &&
            !hanabi::keys::ctrl_down() && !hanabi::keys::option_down()) {
            land(up ? 0 : text.size());
            return;
        }
        // Plain/Shift arrows and Ctrl+P/N: multiline areas only, and never
        // under the slash menu, which drives its own selection off them.
        if (focused_text_area() == nullptr || app.slashMenuOpen) return;
        if (hanabi::keys::cmd_down() || hanabi::keys::option_down()) return;
        const size_t start = afterhours::text_input::find_line_start(text, caret);
        const size_t end = afterhours::text_input::find_line_end(text, caret);
        const size_t column = caret - start;
        size_t targetStart = 0, targetEnd = 0;
        if (up) {
            if (start == 0) return;  // history keeps it
            targetEnd = start - 1;
            targetStart = afterhours::text_input::find_line_start(text, targetEnd);
        } else {
            if (end >= text.size()) return;
            targetStart = end + 1;
            targetEnd = afterhours::text_input::find_line_end(text, targetStart);
        }
        size_t to = std::min(targetStart + column, targetEnd);
        while (to > targetStart && to < text.size() &&
               (static_cast<unsigned char>(text[to]) & 0xC0) == 0x80)
            --to;  // don't land inside a UTF-8 sequence
        land(to);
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
            if (hanabi::keys::shortcut_pressed(hanabi::shortcuts::Shortcut{
                    hanabi::keys::kV,
                    static_cast<std::uint8_t>(
                        hanabi::shortcuts::CommandModifier |
                        hanabi::shortcuts::ShiftModifier)}))
                edit_actions::perform(*app, edit_actions::EditVerb::Paste, true);
        }
        collapse_before_word_motion();
        if (app != nullptr) vertical_caret(*app);
    }
};

}  // namespace ecs
