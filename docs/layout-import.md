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
is how you go back to the saved one.

Hanabi reads the reference client's document, a document in its own spelling,
and an export envelope that wraps the document under `layout_document` with
sidebar state beside it. What comes across:

- windows, their frames, focus, and whether a window has a sidebar
- nested splits on both axes, with their fractions
- Multiplex groups as tabs, with their names and their own strips inside
- tab order, every strip's selection, stored titles and themes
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
  A catalog refusal doesn't hold the window hostage either — the layout opens
  once the list answers either way.

## The source is never written

The importer opens one input stream and creates nothing beside the file — no
backup, no temporary file, no directory. `tests/unit/test_layout_import.cpp`
proves it with an old modification time on the source: after importing,
changing the document, and saving Hanabi's own store twice, the source's bytes
and time haven't moved. A path that turns out to be Hanabi's own layout store
is refused as an external import, symlinks included, because that's the one
path a save would legitimately write.
