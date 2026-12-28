# N-pane tiling

## A split makes a Multiplex (owner, 2026-12-27)

"if you split a panel it should make a multiplex automatically" and "we
need a way to split a panel in half without splitting the window". So
no reader-facing split cuts the window any more. `layout_split_panel`
in `src/core/layout_ops.h` is the one operation, and every door comes
through it or its siblings: Cmd+\ and Split Panel Right/Down, the
Window menu and the palette rows those chords name, the tab menu's
Split Panel in Half, the split button in every pane and cell header,
Open in Split, and a tab dropped on a panel's side.

- A panel standing in the window gets a Multiplex around it, in its
  own tab's place. A strip with another panel in it keeps the meaning
  Split always had -- the target moves to the new half, the
  conversation showing (or the one the reader came from) stays beside
  it -- and tabs that weren't involved stay tabs. A lone panel splits
  too, which it never could: the new half is an empty Multiplex cell
  with Create new chat in it.
- A panel already in a Multiplex subdivides where it sits, so the
  cells around it and everything outside the group keep their rects.
  A Multiplex itself grows a half inside its own stage.
- The new half takes the keyboard. Materialising reads the focus from
  the document rather than keeping whatever index was still in range,
  and the focus chords walk cells, skipping the host pane that draws
  a stage instead of a body.
- Closing or moving a Multiplex down to one pane gives that pane's tab
  back. A deliberate one-cell Multiplex somebody converted a tab into
  isn't touched by somebody else's close. Ungrouping splices the
  chats into the strip and drops empty cells, so Cmd+\ inside a
  Multiplex undoes what it made instead of cutting the window.
- Window splits still exist where they came from somewhere else:
  restored and imported layouts, and a Multiplex dragged beside a
  pane, since one Multiplex can't go inside another. The tree
  primitives (`layout_split`, `layout_split_beside`) stay for those
  and for the model's own tests.

The evidence is `test_splitting_a_panel_makes_a_multiplex` and its
siblings in `tests/unit/test_layout_document.cpp`, plus the scripted
scripts that press the real chords and the real header button
(`pane_split`, `splitting_a_lone_panel_makes_a_multiplex`,
`closing_a_split_half_gives_the_tab_back`). Scripts about window
panes themselves now restore one from a saved layout.

Everything below is the October record of how tiling arrived, and its
split rows describe the window cuts this section replaced.

Reference model: the reference app's `TabModel` — every tab carries a group, groups are
contiguous and numbered 0..n, each group has its own selection, a split inserts a group
(`splitOff`, `reserveGroup`), an emptied group collapses (`normalizeGroups`), pane identity is a
key that outlives renumbering, widths are equal shares with a 480 px floor and the window grows.

| file | what |
|---|---|
| `src/core/tab_groups.h` | the model: open, preview reuse, select, close, split_off, reserve_group, move_to_group, move_group, merge_all, step, pane_step, kept run, group keys |
| `src/core/tab_groups_json.h` | layout to and from JSON, dropping what is gone; a saved mirror split becomes two panes |
| `src/ecs/pane_layout.h` | shares per pane, drag stopping at the floor, widths past the floor, window extent needed |
| `src/ecs/pane_geometry.h` | pane widths and origins, and the half of a pane a drop lands on |
| `src/ecs/tab_model.h` | the app side: groups_of / apply_groups / repair_groups, split_tab, move_tab_to_group, open_in_split, merge_panes, group-aware open / close / bulk close |
| `src/api/draft_key.h` | a draft is keyed by its thread, and saved drafts are re-keyed once |
| `src/settings.*` | `tab_layout` persisted beside `open_tabs` |

## Mirror retired (owner, 2026-10-19: "copy the reference app as much as possible")

A thread is in one pane at a time. Cmd+\ splits the focused tab out into a pane to the right (it
moves; a lone tab does not split), and with more than one pane it merges them back. Where Hanabi
differed from the reference app, and what was done:

| mirror-era behaviour | now |
|---|---|
| Cmd+\ showed the same thread in both panes | Split Right semantics: the tab moves, the moved tab takes the keyboard |
| one global tab strip, a click opened the thread in the focused pane | one strip per pane; a click shows the tab in its own pane |
| Cmd+1…9 and Cmd+[ ] counted the whole strip | count along the focused pane's strip (`session(forSlot:in:)`) |
| Close Others / Close to the Right closed across panes | act on the tab's own pane |
| a tab dropped below the strip split only to the right half of the area | the half of the pane under the pointer decides left or right; a drop on another pane's strip joins that pane |
| Open in Split (sidebar, hook) put a thread in the right pane without a tab | opens a new tab in a new pane beside the focused one; an open thread is just shown |
| tab menu "Open in split" mirrored | Split Right on that tab |
| draft, attachments and scroll state keyed by pane and thread | keyed by thread; a moved tab keeps them, saved drafts re-keyed once (pseudo ids such as the new-task composer stay per pane) |
| saved `split_open` / `split_panes` | read as a layout: the second pane's tab moves to a pane of its own; a split that cannot be two panes restores as one |
| the right pane kept its transcript after the split closed | every pane past the first is released when its pane closes |

Not aligned, with the reason:

- The pane × (merge all) has no the reference app counterpart; kept because two fixtures drive it.
- The tab and row menus carry one Split item, Split Right; the reference app has Left / Right / Up / Down in both.
  Four rows take the tab menu from 719 px to 827 px, taller than the 760 px fixture window; the
  directions are reachable by chord, the Window menu and the drag zones (Split Down needs a vertical
  layout, which is not built).
- Split Down sets the axis but panes still lay out in a row.
- The divider is a ratio for two panes and shares for three or more.

Stages, each Mac-verified (build, units, clang 21 TUs, sweep) before the next:

1. Seams that change nothing at two panes: `clamp_pane`, vector panes, pane key, `tab_layout` setting. ✓
2. Layout at N: `pane_screen_rect`, `render_split`, `divider_bar` over shares; per-pane arrays. ✓
3. A `TabGroups` kept in step with every tab mutation; panes show each group's selection. ✓
4. Split Right / Down and Move Pane commands. ✓
5. Per-group strips. ✓
6. Persist through `tab_layout`; floor of 480 and window growth. ✓
7. Mirror retired (this round).
