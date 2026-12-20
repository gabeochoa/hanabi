#pragma once

// ---------------------------------------------------------------------------
// The app's InputAction enum and the key table that feeds it.
//
// TWO THINGS HAVE TO LINE UP, and only one of them fails loudly.
//
// 1. THE ENUMERATOR NAME. afterhours' text_input guards every editing feature
//    by name. The name used to be the opt-in, which is how word motion and
//    word delete were missing here: the library had them the whole time and
//    this enum stopped at TextSelectAll. At cc889090 a missing name falls
//    back to the library's default chord instead, so naming an action here
//    now means the table below (or another hanabi system, for the unbound
//    edit verbs) owns it.
//
// 2. THE BINDING. Naming the action is not enough — ctx.pressed() reads the
//    mapping below, and an action with no entry never fires. TextSelectAll was
//    in this enum from the start and had no row in the table, so Cmd+A did
//    nothing for exactly that reason.
//
// The table lives here rather than inline in preload.cpp so the unit test
// asserts the SHIPPING table instead of a copy of it that can drift
// (tests/unit/test_input_pipeline.cpp used to keep its own).
// ---------------------------------------------------------------------------

#include <map>

#include <afterhours/src/core/key_codes.h>
#include <afterhours/src/plugins/input_system.h>

enum class InputAction {
    None,
    // Required by afterhours UI systems
    WidgetUp,
    WidgetDown,
    WidgetRight,
    WidgetLeft,
    WidgetNext,
    WidgetPress,
    WidgetMod,
    WidgetBack,
    // Required by afterhours text_input (T031)
    TextBackspace,
    TextDelete,
    TextHome,
    TextEnd,
    TextSelectAll,
    // Word-granular editing. These four names are what switch the library's
    // word paths on; see (1) above.
    TextWordLeft,
    TextWordRight,
    TextDeleteWordBack,
    TextDeleteWordForward,
    // Named so hanabi binds them explicitly. Left to the library defaults,
    // Cmd+Backspace/Ctrl+K/Shift+Left were not explicit claims in the action
    // list, so the bare Backspace/arrow fired beside them: Cmd+Backspace in
    // a multiline field also ate the newline, and Shift+Left in a
    // single-line field selected two characters.
    TextDeleteLineBack,
    TextDeleteLineForward,
    TextSelectLeft,
    TextSelectRight,
    MenuBack,
    // Bound to Ctrl+Tab and handled by nothing. It exists so the library's
    // suppress_permissive_duplicates sees an explicit chord claim the Tab key
    // and drops the bare-Tab WidgetNext: a bare binding matches under ANY
    // modifiers (afterhours_gaps.md #608), so without this the Next Tab chord
    // would also move the focus ring.
    TabChordGuard,
    // Deliberately UNBOUND. The library falls back to its own default chords
    // for a name the host enum lacks (cc889090), and hanabi already owns
    // these verbs -- image paste, transcript copy and the menu all route
    // through text_edit_chords_system.h -- so the defaults ran every verb a
    // second time (an undo stepped twice). Naming them here with no row in
    // the table keeps the one owner.
    TextUndo,
    TextRedo,
    TextCopy,
    TextCut,
    TextPaste,
    // Will be extended by T040 (keyboard navigation)
};

// The four word-editing names below are static_asserted against the
// library's own opt-in trait in preload.cpp (has_editing_action, upstream
// 7208d0c); this header stays light enough for the unit tests that include
// it without a graphics backend.

namespace hanabi::input {

// The chords hanabi binds, macOS-first.
//
// WHICH MODIFIER MEANS WHAT. On macOS Option is the WORD modifier and Command
// is the LINE modifier: Alt+Arrow steps a word, Cmd+Arrow goes to the end of
// the line, Alt+Backspace kills a word, Cmd+Backspace kills the line. The
// library's own default_keymap() does not encode that split — it binds every
// editing chord to Cmd AND Ctrl alike, so adopting it wholesale would give
// Cmd+Left "previous word" and leave Option unbound entirely. So the table is
// written out here instead of taken from the library.
//
// CONTROL IS NOT A SECOND COMMAND. This table used to bind a Ctrl twin for
// every Cmd chord because the harness couldn't hold Super; it can now
// (vendor parse_key_combo maps CMD+ onto super and holds LEFT_SUPER, so
// afterhours_gaps.md #49/#256 are fixed upstream). The twins are what made
// the app feel like Windows keybinds: Ctrl+A selected all instead of going
// to the line start. Control carries the Cocoa emacs set instead.
inline afterhours::input::ProvidesInputMapping::GameMapping key_mapping() {
    namespace keys = afterhours::keys;
    using KeyChord = afterhours::input::KeyChord;
    using ValidInputs = afterhours::input::ValidInputs;

    constexpr uint8_t CMD = KeyChord::MOD_SUPER;
    constexpr uint8_t CTRL = KeyChord::MOD_CTRL;
    constexpr uint8_t ALT = KeyChord::MOD_ALT;

    afterhours::input::ProvidesInputMapping::GameMapping m;
    auto bind = [&m](InputAction a, ValidInputs v) {
        m[static_cast<int>(a)] = std::move(v);
    };

    bind(InputAction::TextBackspace,
         {keys::BACKSPACE, KeyChord{keys::H, CTRL}});
    bind(InputAction::TextDelete, {keys::DELETE_KEY, KeyChord{keys::D, CTRL}});
    // Ctrl+B/F step a character, as Cocoa does; outside a field they walk
    // a tray the way the arrows do, which harms nothing.
    bind(InputAction::WidgetLeft, {keys::LEFT, KeyChord{keys::B, CTRL}});
    bind(InputAction::WidgetRight, {keys::RIGHT, KeyChord{keys::F, CTRL}});
    // TextSelectLeft/Right stay UNBOUND on purpose: naming them stops the
    // library default, and both widgets already extend the selection when
    // Shift is held during WidgetLeft/Right. Binding them would suppress
    // the bare arrow in the text area, which never reads the select action.
    bind(InputAction::WidgetPress, {keys::ENTER});
    bind(InputAction::MenuBack, {keys::ESCAPE});

    // Tab. Without this the focus ring is a lie: context.h's process_tabbing
    // is the only thing that moves focus_id, it moves it only on
    // InputAction::WidgetNext, and nothing bound that action -- so four Tab
    // presses in a row produced byte-identical frames and the ring sat forever
    // on whatever try_to_grab parked focus on at startup.
    //
    // WidgetBack is deliberately left unbound. afterhours' own default_keymap
    // puts it on BACKSPACE, which in an app with text fields means deleting a
    // character walks focus backwards; Shift+Tab already reverses through the
    // WidgetMod branch of the WidgetNext path, which is the chord a Mac user
    // actually presses.
    //
    // These two arrived on main (fix/focus-rings) as rows in preload.cpp's
    // inline map while this branch was moving that map here. Carried across
    // verbatim so the merge cannot drop them: resolve src/preload.cpp in
    // favour of this branch and both features survive.
    bind(InputAction::WidgetNext, {keys::TAB});
    bind(InputAction::WidgetMod, {keys::LEFT_SHIFT, keys::RIGHT_SHIFT});
    bind(InputAction::TabChordGuard, {KeyChord{keys::TAB, CTRL}});

    // Line ends. HOME/END keep working for anyone on a full keyboard; Cmd+
    // Arrow is what a Mac laptop actually has. TextHome/TextEnd run through
    // the widget's navigate() helper, so holding Shift extends the selection
    // to the line end instead of collapsing it — that is where Cmd+Shift+
    // Arrow comes from without a binding of its own.
    bind(InputAction::TextHome, {keys::HOME, KeyChord{keys::LEFT, CMD},
                                 KeyChord{keys::A, CTRL}});
    bind(InputAction::TextEnd, {keys::END, KeyChord{keys::RIGHT, CMD},
                                KeyChord{keys::E, CTRL}});

    // Cmd+A only. Ctrl+A is the line start above.
    bind(InputAction::TextSelectAll, {KeyChord{keys::A, CMD}});

    // Word motion and word delete. Option only: binding these to Cmd as well
    // would collide with the line chords above on the very same keys.
    bind(InputAction::TextWordLeft, {KeyChord{keys::LEFT, ALT}});
    bind(InputAction::TextWordRight, {KeyChord{keys::RIGHT, ALT}});
    bind(InputAction::TextDeleteWordBack,
         {KeyChord{keys::BACKSPACE, ALT}, KeyChord{keys::W, CTRL}});
    bind(InputAction::TextDeleteWordForward, {KeyChord{keys::DELETE_KEY, ALT}});

    // Line kills: Cmd+Backspace/Delete, plus Cocoa's Ctrl+U/K. Explicit
    // claims, so suppress_permissive_duplicates drops the bare key.
    bind(InputAction::TextDeleteLineBack,
         {KeyChord{keys::BACKSPACE, CMD}, KeyChord{keys::U, CTRL}});
    bind(InputAction::TextDeleteLineForward,
         {KeyChord{keys::DELETE_KEY, CMD}, KeyChord{keys::K, CTRL}});

    return m;
}

}  // namespace hanabi::input
