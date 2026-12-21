#import <AppKit/AppKit.h>

#include "return_keys.h"

// The AppKit half of return_keys.h: a local monitor that writes down
// the flags each Return keyDown arrived with, before the frame that
// handles the press runs and the modifier keys have moved on. It
// observes and returns the event untouched, so the responder chain
// and sokol see exactly what they always saw.

extern "C" void hanabi_return_keys_install(void) {
    static bool installed = false;
    if (installed || NSApp == nil) return;
    installed = true;
    [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
                                          handler:^NSEvent*(NSEvent* event) {
        // 36 is Return, the only key sokol maps to Enter here; the
        // keypad's Enter is its own code and binds to nothing. Repeats
        // latch too: the first read between repeats expires the latch,
        // so a repeat that didn't restate its flags could send what
        // the press before it broke.
        if (event.keyCode == 36) {
            const NSEventModifierFlags f = event.modifierFlags;
            hanabi::return_keys::latch(
                {(f & NSEventModifierFlagCommand) != 0,
                 (f & NSEventModifierFlagControl) != 0,
                 (f & NSEventModifierFlagShift) != 0,
                 (f & NSEventModifierFlagOption) != 0});
        }
        return event;
    }];
}
