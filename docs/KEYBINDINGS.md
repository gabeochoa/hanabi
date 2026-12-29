# Keybinding rules

Settings → Keyboard rebinds menu commands. Rules go further: a chord
can mean different commands depending on where the keyboard is, and
commands with no menu row can be bound at all.

Add a `keybindings` list to `settings.json`:

```json
"keybindings": [
  {"key": "cmd+w", "command": "close_panel", "when": "panelOpen"},
  {"key": "cmd+w", "command": "close_find", "when": "findFocus"},
  {"key": "cmd+shift+p", "command": "focus_composer"}
]
```

With those rules Cmd+W closes the find bar while find holds the
caret, closes the panel while one is open, and closes the tab
everywhere else, because the menu binding is still under the rules.

## How a chord resolves

Menu bindings come first, then your rules in the order you wrote
them. The last rule whose chord matches and whose `when` clause
holds wins. A rule with no `when` always holds. A context key this
build doesn't set is false, so a rule naming a surface that isn't
here stays quiet rather than misfiring.

`when` combines context keys with `!`, `&&`, `||` and parentheses.
The keys are `composerFocus`, `editableFocus`, `findOpen`,
`findFocus`, `panelOpen`, `viewerOpen`, `paletteOpen`, `listCursor`,
`chatOpen`, `draftThread`, `composerEmpty`, `turnRunning`,
`sidebarOpen`, `sidebarFocus`, `tabsFocus`, `paneFocus`, `panelFocus`,
`settingsOpen` and `isMac`. The four focus keys name the area the
keyboard is in, which is the area F6 would step from.

## Commands

Every menu command answers to the id settings already uses for it
(`close_tab`, `open_palette`, and so on). Five commands have no menu
row: `close_panel`, `close_find`, `focus_composer`, `show_row_menu`
(Shift+F10 by default, while a list cursor exists) and
`star_current_conversation`.

## What rules can't do

Reserved chords stay reserved, so a rule can't take Cmd+Q or
standard text editing, and the recorder's chord policy applies too —
a bare letter can't take typing away. Only the first 256 rules are
read.

A bad rule drops on its own. Hanabi says so in a toast and lists
every dropped rule in Settings → Keyboard, beside the rules that did
load, and it writes your file back exactly as you spelled it so the
entry is still there to fix.

## Moving by area, and through Settings

F6 steps between the window's areas — the sidebar, the tab strip, the
pane, the composer, and a panel when one is open — and Shift+F6 steps
back. Cmd+F6 does the same thing while F6 keeps its default binding,
for laptops that want Fn first. An area with nothing focusable in it
isn't a stop, and each area remembers the control you last had there,
however you got to it, so coming back lands where you left rather
than at the top. Both commands are ordinary menu commands
(`workspace_focus_next` and `workspace_focus_previous`), so they
rebind in Settings → Keyboard and answer to rules like anything else.

Settings walks end to end without a mouse. Tab and Shift+Tab cycle
the search field, the pane list and the form; the arrows move inside
a zone and select panes as they go; Home, End and the page keys cover
the long panes. A grouped choice is one stop that Enter or Space
steps, while controls that do different things from each other — a
chord's recorder beside its switch, a template's fields, the store's
buttons — are stops of their own. Enter or Space presses a focused
button, and fields keep their caret keys.
