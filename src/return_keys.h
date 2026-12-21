#pragma once

// The modifiers Return arrived with, read off the event rather than
// off whatever keys happen to still be down when the frame runs.
//
// Enter's press is latched for the frame, but a modifier is only a
// poll (keys.h shift_down), and the two don't survive the same trip.
// A CGEvent Return with the Shift flag set -- what automation posts --
// has no flagsChanged in front of it, so no Shift key ever goes down
// and every poll reads false; the real window sent the draft for it.
// A fast hand can leave the same shape behind, since Shift can go
// back up before the frame that latched the press gets to run. Sokol
// does carry the event's own modifiers, but afterhours' backend drops
// them, and the library isn't ours to edit.
//
// So a local monitor (return_keys.mm) writes the Return keyDown's
// flags down here, and the composer asks this file instead of polling
// the modifier keys on its own. Held modifiers still count, because
// the scripted harness holds them and posts no native event at all.
// The latch only answers while Enter is pressed this frame and is
// dropped on the first read where it isn't, so a Return a menu ate
// can't lend its Shift to some later press.

#include "keys.h"

// Installs the monitor the first time there's an NSApplication to
// install it on; a headless run never has one and never needs it.
extern "C" void hanabi_return_keys_install(void);

namespace hanabi::return_keys {

struct Modifiers {
    bool cmd = false;
    bool ctrl = false;
    bool shift = false;
    bool option = false;

    bool cmd_or_ctrl() const { return cmd || ctrl; }
};

// What the monitor last saw. One variable across the units that
// include this, which is what `inline` buys.
inline Modifiers& latched() {
    static Modifiers value;
    return value;
}

inline void latch(Modifiers mods) { latched() = mods; }

// The modifiers this frame's Return means. Read it once per frame at
// least -- the early send router does -- because that read is also
// what expires a latch whose press never reached a frame.
inline Modifiers current() {
    hanabi_return_keys_install();
    if (!keys::pressed(keys::kEnter)) latched() = {};
    const Modifiers event = latched();
    return {keys::cmd_down() || event.cmd, keys::ctrl_down() || event.ctrl,
            keys::shift_down() || event.shift,
            keys::option_down() || event.option};
}

}  // namespace hanabi::return_keys
