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
`sidebarOpen`, `switcherOpen` and `isMac`.

## Commands

Every menu command answers to the id settings already uses for it
(`close_tab`, `open_palette`, and so on). The commands with no menu
row are `close_panel`, `close_find`, `focus_composer`, `show_row_menu`
(Shift+F10 by default, while a list cursor exists),
`star_current_conversation`, and the navigation commands below.

## Getting back to a thread

Hold Control and tap `` ` `` and the threads you've been reading come
up, most recent first. Keep tapping to walk the list, add Shift to walk
it the other way, and let Control go to land on the one that's picked.
Escape puts the panel away without going anywhere. The commands are
`thread.recent.next` and `thread.recent.previous`, and the list is
remembered between launches, so the switcher isn't empty every morning.

Control+1 through Control+9 (`thread.jump.1` to `thread.jump.9`) land
on threads in the sidebar's own sort, pinned first and across sections, whether or
not they have a tab yet. That's the part Command's digits couldn't do, since
those name tabs, workspaces and views.

All of it is in the registry, so a rule can put any of it on another
chord. If you bind the switcher to a chord with nothing to hold, a
function key say, it goes straight to the thread instead of bringing
the panel up.

Two fingers sideways over the content walk the same history Back and
Forward walk. The edge says where lifting your fingers would land, and
the swipe only counts when they lift, so you can change your mind
partway through. A gesture that starts over a table or code block that
can still scroll sideways belongs to that table, and the system
"Swipe between pages" setting turns the whole thing off.

## What rules can't do

Reserved chords stay reserved, so a rule can't take Cmd+Q or
standard text editing, and the recorder's chord policy applies too —
a bare letter can't take typing away. Only the first 256 rules are
read.

A bad rule drops on its own. Hanabi says so in a toast and lists
every dropped rule in Settings → Keyboard, beside the rules that did
load, and it writes your file back exactly as you spelled it so the
entry is still there to fix.
