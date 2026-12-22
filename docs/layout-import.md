# Opening another client's layout, read-only

Point Hanabi at a layout document and it opens those windows at startup. The
path is yours entirely — Hanabi doesn't know where another program keeps its
state — and the file is only ever read. Everything Hanabi saves goes to its
own store, so trying a layout here can't rewrite the layout you came from.

## Naming the file

Add `layout_file` to the gitignored `.settings.json` beside the app or at the
repo root ([`SERVER_API.md`](SERVER_API.md) section 5.1 has the search order):

```json
{
  "default_endpoint": "live",
  "layout_file": "~/somewhere/layout-document.json",
  "endpoints": [ ... ]
}
```

The endpoints are still required, because that file's job is naming backends.
When you don't have one, or want a single launch to differ, `--layout-file
<path>` and `HANABI_LAYOUT_FILE=<path>` say the same thing. The most explicit
one wins: the command line, then the environment, then the settings file.

`~` and `~/...` mean your home directory. A relative path in `.settings.json`
reads from that file's directory; one typed at launch reads from the working
directory. An empty value means no import.

## What a launch does with it

The file wins at startup, every startup, until you remove the line. Changes
you make during a session save to Hanabi's own store as usual, and the next
launch that names the file opens the file's layout again. Removing the line
is how you go back to the saved one. An empty store doesn't change that:
the file is read on every launch that names it, which is how a lost layout
comes back from the copy that still has it. A stray key elsewhere in
`.settings.json` refuses the endpoints and says so, but it doesn't drop
`layout_file` on the way.

Hanabi's own store gets the same care. A launch whose endpoint isn't the
one the tabs were saved for keeps them open and says they may not attach,
rather than closing them over a settings edit, and an empty document the
app arrived at on its own may not be saved over tabs on disk. Closing the
last tab yourself still sticks. Beside the store, `layout-document.json.bak`
holds the last document that had tabs; empty and unreadable saves can't
refresh it, and a store that won't parse falls back to it.

Hanabi reads the reference client's document, a document in its own spelling,
and an export envelope that wraps the document under `layout_document` with
sidebar state beside it. What comes across:

- windows, their frames, focus, and whether a window has a sidebar
- nested splits on both axes, with their fractions
- Multiplex groups as tabs, with their names and their own strips inside
- tab order, every strip's selection, stored titles, and the stored theme
  names below
- sessions, surfaces with their payloads (a chat room stays that room), new
  conversations, empty cells, and the closed stack with where each node came
  from
- sidebar sections, plus the sidebar's fold and width when the file states
  them

Kinds this build hasn't heard of keep their place as unknown panes instead of
vanishing, and unrecognized fields ride along in the document. A file that
isn't a layout, or isn't there, doesn't stop the launch: Hanabi opens its saved
layout and says so in a toast and on stderr.

## What's approximate, and why

- **One live window.** The backend owns a single window
  ([`afterhours_gaps.md`](../afterhours_gaps.md) #620), so Hanabi opens the
  main window — the one the file names, otherwise the first with a sidebar —
  at that window's size. The others stay in the document, undrawn and unharmed,
  and Hanabi's own saves carry them along.
- **Window position.** The size applies; the origin stays in the document,
  because the backend's window has nowhere to put a position yet. The one
  window also gets constrained to the screen it's on.
- **Sidebar width and fold.** The bare reference document doesn't carry them —
  they live with that client's preferences, not its layout — so an unstated
  sidebar stays where Hanabi had it rather than jumping to a stock width. An
  export envelope that states them is taken at its word.
- **Pins.** The layout document doesn't record which tabs are pinned, so
  imported tabs arrive unpinned unless the file says otherwise.
- **Conversations Hanabi can't attach.** Their tabs still open in the right
  places, with the stored title when the file has one. The pane shows why the
  backend wouldn't attach the conversation; closing the tab stays your move.
  The catalog doesn't hold the window hostage either: the saved panes are
  the first frame, whether the list is slow, broken, or still counting
  children, and each conversation attaches beside that work.

## The source is never written

The importer opens one input stream and creates nothing beside the file — no
backup, no temporary file, no directory. `tests/unit/test_layout_import.cpp`
proves it with an old modification time on the source: after importing,
changing the document, and saving Hanabi's own store twice, the source's bytes
and time haven't moved. A path that turns out to be Hanabi's own layout store
is refused as an external import, symlinks included, because that's the one
path a save would legitimately write.

## The look doesn't come with the windows

A layout document says where the windows were and almost nothing about how
they looked. The theme, the backdrop, the text size and the icons live with
each client's own preferences, so pointing `layout_file` at another client's
layout opens the right windows in this client's own appearance. That's not
the import losing something; the file never had it.

The same `.settings.json` is where the look goes, in this client's own words:

```json
{
  "layout_file": "~/somewhere/layout-document.json",
  "theme": "night",
  "background_kind": "shader",
  "shader_preset": "lavaLamp",
  "text_scale": 0.9,
  "icon_theme": "faces",
  "per_thread_themes": {
    "one-thread-id": "day",
    "another-thread-id": "win95"
  },
  "endpoints": [ ... ]
}
```

| Key | What it takes |
|---|---|
| `theme` | `system`, or any of the 33 filed presets: `dark`, `light`, `midnight`, `daylight`, `indigo`, `hyrule`, `gerudo`, `zora`, `light-world`, `sheikah`, `fisher-price`, `paper-day`, `paper-night`, `fairyfloss`, `dracula`, `nord`, `solarized-dark`, `solarized-light`, `gruvbox-dark`, `gruvbox-light`, `monokai`, `one-dark`, `tokyo-night`, `catppuccin-mocha`, `catppuccin-latte`, `github-dark`, `classic`, `win95`, `aim`, `icq`, `slack`, `google-chat`, `geocities`; `night` and `day` still mean `dark` and `light` |
| `background_kind` | `shader`, `solid`, `photo`, `off` |
| `shader_preset` | `smoke`, `flock`, `beach`, `orbit`, `gradient`, `glow`, `aurora`, `lava`, `embers`, `northlight`, `deep-current`, `fogline`, `tidal-reef`, `silk-loom`, `test-card`, `off`; the reference spells some `lavaLamp`, `beachDay`, `starChart`, `lightsInSmoke`, `deepCurrent`, `tidalReef`, `silkLoom` and `testCard`, and those work too |
| `text_scale` | A number from 0.7 to 2.0, where 1 is the stock size and 0.9 is ninety percent |
| `icon_theme` | `normal`, `faces` |
| `per_thread_themes` | Thread id to any filed preset above, or `inherit` to clear that thread's own theme |

The presets are the reference's filed rows as data -- each one's declared
colours and its resolved surfaces -- and a thread painted Dracula inside a
Night window gets its own rail, tabs, header and ground while the bed and
sidebar stay Night. Stored names in an imported document resolve the same
way. What didn't come across is the retro chrome some of those themes wear in
the reference: Classic and Windows 95 title bars, molded Fisher-Price
controls, the GeoCities page treatment and the custom-theme editor are still
absent, and custom shaders still wait on a user-shader path. The other
backdrop scenes are CPU approximations built from each scene's own timings
and constants, not the Metal programs themselves. A name Hanabi doesn't file
isn't approximated from a nearby palette: the key is dropped, a toast says
which one and what it takes, and the backend and the other keys still apply.
Window
transparency isn't a key at all, because the window is opaque and there's no
opacity or blur for a number to set. Settings > Appearance says so too,
rather than leaving a reader to wonder.

### Which one wins

A value in the file applies once, when it's new or when you edit it. Change
the same thing in Settings afterwards and that change stands, relaunch after
relaunch, until the file changes again. Hanabi keeps a record of the last
value it saw for each key and each thread, which is what makes the rule
possible: editing one thread's theme can't reapply another's, and removing
a key undoes nothing, it only makes the program forget it saw one.

Two edges are worth knowing. The background kind and the shader preset share
one stored backdrop, so whichever you edited last is the one that shows; if
both move at once, the kind says what the backdrop is. And a layout does
store a theme name on some conversations, so Hanabi draws the ones it files
under the same once-per-value rule, unless `per_thread_themes` names that
thread. The file you wrote on purpose outranks somebody else's document.

Settings > Appearance shows and changes these same values, including a Text
size row the zoom commands used to own alone. There's no second copy to keep
in step, because the file folds into Hanabi's own store at startup instead of
layering over it at draw time.
