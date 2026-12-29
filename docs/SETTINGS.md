# Settings, and the files beside them

A row you've changed carries its own way back. **Reset** appears under it,
and it moves only the keys that row owns — one Labs switch inside the
experiments map doesn't clear the switches beside it, and the text size
doesn't take the theme with it. A row sitting at its defaults draws
nothing extra, including a default you chose on purpose.

Three rows also have threads carrying their own choices: the theme, the
notification sound, and auto-settle. Those rows count them and offer
**Apply to all threads**, which keeps the row's value and clears the
threads' choices. Reset becomes **Reset all** there, because the default
returns and the thread choices go with it. A settled thread stays settled
either way; the auto-settle row only governs whether idle threads settle
themselves.

There's no undo on a reset. It's one row, and the control right above the
button is how you put the value back.

## What reset won't touch

Templates, saved views, plugins, configured stores and chords all have
their own way back, so a quiet button under a switch won't clear any of
them. The endpoint isn't resettable either: the live client switches
backends itself, and clearing a stored id wouldn't switch anything.
`src/ui/settings_keys.h` holds the whole registry — every persisted key,
the row that owns it, and the reason wherever a row key can't be reset —
and the parity checker refuses a key nobody classified.

## One bad key drops itself

`settings.json` is read a key at a time. A value the build can't read
drops that key and nothing else, and Settings → Sync Import/Export names
it: "`text_scale` needs a number, so it was dropped. The rest of the file
loaded." No sentence repeats the value, since a settings file can hold a
path or a pattern you wouldn't paste into a bug report. The next save
writes the default for a dropped key, so fix the file before you change
something else if the value mattered.

A key this build doesn't know at all is a newer build's work. It rides
through every save verbatim rather than being erased by one launch of an
older copy, and the same pane lists what it's keeping.

Syntax is the one failure that isn't per key. There's no honest way to
apply half of a file that won't parse, so nothing in it moves and the pane
says so. Nonsense in the right shape is the other ceiling: the loader
checks types and shapes, and the rows' own clamps catch numbers nobody
offered, but a theme name this client doesn't file still falls back at
draw time rather than being named here.

## In files on purpose

Addresses, credentials, paths and rules don't belong in a form, so they
live in files and Settings lists them under **In files** with no control.
That listing is the point: search can answer where backends, web panels,
chat providers, plugin stores with tokens, an imported layout, and
keybinding rules actually live, instead of implying the app can't do
those things. The checker holds it complete — a new top-level key in the
`.settings.json` parser fails the gate until a row names it.

There's no scope selector here, and there can't be one yet. A value
belongs to this Mac, your account, or the server, and nothing inherits,
because the server doesn't own settings. Thread overrides are the only
scope this client can offer on its own, which is exactly what Apply to
all threads covers.
