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
`sidebarOpen`, `sidebarRow` and `isMac`. The sidebar row is the
search cursor while a search stands, then the list cursor when the
sidebar drew it, then the row the focused pane has open.

## Commands

Every menu command answers to the id settings already uses for it
(`close_tab`, `open_palette`, and so on). Six commands have no menu
row: `close_panel`, `close_find`, `focus_composer`, `show_row_menu`
(Shift+F10 by default, while a list or sidebar row exists),
`rename_row` (F2, while a sidebar row is current) and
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
