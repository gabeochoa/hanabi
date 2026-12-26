# Hanabi plugin API

A Hanabi plugin is a web page. Hanabi mounts it in an isolated view in the
sidebar, in a panel beside the workspace, or in a small floating
picture-in-picture panel, and it injects one object, `window.hanabi`, before
your own scripts run. There's no build step to adopt and no native code to
ship. Thread Notes in
[`tools/reference_store/plugins/thread-notes/`](../tools/reference_store/plugins/thread-notes/)
is a complete plugin in one HTML file, and it's the fastest way to see the
shape of this.

Getting the plugin in front of somebody is a store's job, described in
[`docs/STORE_API.md`](STORE_API.md). This document covers what the page itself
can count on.

A chat widget isn't a plugin. Markup a chat provider attaches to one message
gets no `window.hanabi`, no consent page and no capabilities at all, because
nobody chose to install it; `docs/SECURITY.md` describes the sandbox it runs
in instead.

## Contents

1. What a plugin declares
2. Placements and sizes
3. The bridge
4. Context and events
5. Storage
6. Asking the app to do something
7. Permissions
8. Lifecycle and the walls
9. Developing and testing

## 1. What a plugin declares

Your manifest lives in the store's catalog, not in the page:

```json
{
  "api_version": 1,
  "id": "thread-notes",
  "name": "Thread Notes",
  "version": "1.0.0",
  "summary": "A private note for the thread you are reading.",
  "description": "The long version, shown on the detail page.",
  "author": "You",
  "license": "MIT",
  "entry_url": "plugins/thread-notes/",
  "placements": ["sidebar", "panel", "picture_in_picture"],
  "permissions": ["thread.read", "theme.read", "storage", "composer.insert", "ui.toast"],
  "tags": ["notes", "writing"]
}
```

Ask for the placements your page genuinely works in and the permissions it
genuinely uses. Both lists are shown to the reader before anything installs,
and a shorter list is a more believable plugin. Bump `version` whenever the
permissions, placements, or behavior change. Settings offers the update from
that number, and if the new manifest asks for more than the reader granted,
Hanabi pauses the plugin until they review it.

## 2. Placements and sizes

A reader chooses placements on the consent page and changes them later in
Settings or with the × on the placement's own header. One plugin holds a
placement at a time, across every store, and turning yours on there turns the
previous one off. Your page can be mounted in several placements at once.
Each mount is its own web view with its own context, and they share nothing
except bridge storage.

| Placement | Room it gets | Notes |
|---|---|---|
| `sidebar` | The sidebar's width, about 30% of the window height (180–264pt, less a 30pt header) | Under the thread list. Doesn't mount while the sidebar is a rail or the window is under 520pt tall |
| `panel` | 320pt wide, the workspace's full height, less the header | Beside the conversation. Gives the room back when the workspace would fall under 520pt |
| `picture_in_picture` | A floating panel, 360×282pt to start, resizable down to 240×180 | Stays above other windows and joins every Space. Its close button turns the placement off |

Design for a narrow column that changes height, because that's what all three
are. A placement the window is too small for simply isn't mounted, and the
switch stays on, so widening the window brings your page back with its storage
intact.

## 3. The bridge

`window.hanabi` exists before your scripts run, in the main frame only.
Everything returns a promise.

```js
const context = await hanabi.context();
await hanabi.storage.set("note:" + context.thread.id, "check the budget");
const note = await hanabi.storage.get("note:" + context.thread.id);
await hanabi.toast("Saved");
```

The conveniences are thin names over one call, and `hanabi.invoke(method,
params)` reaches the same methods directly:

| Call | Method | Permission |
|---|---|---|
| `hanabi.context()` | `context.get` | none |
| `hanabi.storage.get(key)` | `storage.get` | `storage` |
| `hanabi.storage.set(key, value)` | `storage.set` | `storage` |
| `hanabi.storage.remove(key)` | `storage.remove` | `storage` |
| `hanabi.storage.keys()` | `storage.keys` | `storage` |
| `hanabi.toast(message)` | `ui.toast` | `ui.toast` |
| `hanabi.composer.insertText(text)` | `composer.insertText` | `composer.insert` |
| `hanabi.clipboard.writeText(text)` | `clipboard.writeText` | `clipboard.write` |
| `hanabi.links.open(url)` | `links.open` | `links.open` |

A refused call throws an `Error` with a `code`: `permission_denied`,
`unknown_method`, `bad_params`, `bad_url`, or `storage_refused`. The message
is written for a person, so showing it in your page is usually the right move.

Opened in an ordinary browser, your page has no `window.hanabi` at all. Check
for it and say so, the way Thread Notes does, rather than pretending a note
went somewhere.

## 4. Context and events

```js
{
  apiVersion: 1,
  pluginId: "thread-notes",
  placement: "panel",
  thread: { id: "t2", title: "two shards died" },   // or null
  theme: { dark: true, colors: { bg, panel, ink, muted, accent, line } }
}
```

Your id and placement are always there. The thread appears only under
`thread.read`, and the theme only under `theme.read`, so a plugin can't learn
either by asking for the whole context. `thread` is `null` when no thread is
in front of the reader. It carries an id and a title, never messages.

Theme colors are `#rrggbb` strings measured from what Hanabi is actually
drawing. The names line up with CSS custom properties on purpose:

```js
for (const [name, value] of Object.entries(context.theme.colors))
  document.documentElement.style.setProperty("--" + name, value);
```

`hanabi.on("context", fn)` calls you when the thread or the theme changes, and
it returns an unsubscribe function. Hanabi sends a context only when something
in yours changed, so a theme flip won't arrive as a stream of events. Don't
let an event eat what somebody is typing: Thread Notes reloads its note only
when the thread id moves, and that one check is worth copying.

`hanabi.on("storage", fn)` tells the other mounts of your own plugin that a
value changed, with `{key, value}` and `value: null` for a removal. Storage is
the one thing your mounts share, so this is what keeps a sidebar and a panel
copy from showing different notes.

Ask for the context once at startup as well as listening. The host does send
one when the page finishes loading, but a page that only listens is a page
whose first paint depends on somebody else's timing.

## 5. Storage

Bridge storage is private to your plugin on that Mac, keyed by the store that
served you as well as your id. It survives restarts and updates, and
uninstalling deletes it, because keeping a removed plugin's notes around
would be data nobody can see or clear. It doesn't sync. A store never sees it.

Values are strings, so store JSON when you want structure. The caps are 256
keys, 64 KB a value, and 1 MB in total, with keys of 1 to 256 characters. A
write past a cap is refused with `storage_refused` and a sentence saying
which cap it was.

Web storage and cookies are a different thing and they don't persist. Each
view gets a non-persistent data store, so anything you want to keep belongs in
`hanabi.storage`.

## 6. Asking the app to do something

**`composer.insertText(text)`** appends the text to the focused pane's draft,
exactly as you sent it. Nothing is sent, nothing is submitted, and there's no
method that could. If the reader has to press Send themselves, a plugin can't
put words in their mouth.

**`toast(message)`** shows Hanabi's own transient bar. Keep it short, because
messages past 300 characters are trimmed.

**`clipboard.writeText(text)`** writes and that's all. There's no read, and
there won't be one hiding behind another name.

**`links.open(url)`** opens an `https://` URL in the reader's browser through
the app's own link opener. Files and custom schemes don't pass.

## 7. Permissions

The list is closed. An unknown permission drops your plugin from the catalog
entirely, because this build can't explain it on a consent page.

| Permission | The consent page says |
|---|---|
| `thread.read` | See the current thread. The id and title of the thread you are looking at. Not its messages |
| `theme.read` | Match your theme. Whether Hanabi is dark or light, and the colours it is drawing with |
| `storage` | Keep its own notes on this Mac. A small private store for this plugin alone, kept across restarts |
| `composer.insert` | Put text in your composer. Only when the plugin asks. Nothing is ever sent for you |
| `clipboard.write` | Copy text to the clipboard. Write only. It cannot read the clipboard |
| `ui.toast` | Show short messages in Hanabi. The same transient bar the app itself uses |
| `links.open` | Open web links in your browser. HTTPS links only, and only when it asks |

## 8. Lifecycle and the walls

Your page loads when its placement mounts: at launch if it was left on, when
somebody switches it on, and again when an update changes its version, entry,
or grant. Switching a placement off retires the view. A modal surface in the
main window, like the command palette, hides the docked views while it's up
rather than unloading them, so your page keeps its state through it.

The main frame stays on your entry's origin. Navigation elsewhere is
cancelled, embedded frames get no bridge, and `window.open` doesn't produce a
window. Nothing of yours runs in Hanabi's process, and the bridge hands your
page no credential, no file path, and no object it could walk to one.

There's no background life to design around either. When the placement is
off, your plugin isn't running, and when Hanabi quits, storage is the only
thing that remains. A timer plugin should measure against the clock rather
than counting ticks, the way Focus Clock does, because a hidden view may not
get the frames it expects.

## 9. Developing and testing

Run the reference store, point a launch at it, and edit the page in place:

```bash
python3 tools/reference_store/server.py --port 8791
HANABI_STORE_URLS=http://127.0.0.1:8791 ./output/hanabi.exe
```

Add your plugin to `tools/reference_store/catalog.json` and its directory
under `plugins/`, then use Refresh in Settings → Store. Toggling a placement
off and on reloads the page, which is the whole edit loop.

`zig build plugin-store-gate` is the end-to-end proof this API is held to. It
adds the reference store through the real Settings field, searches, reads a
detail, consents, mounts Thread Notes in all three placements, saves a note
through the bridge, restarts, and then starts a fresh home that learns about
the install only from sync.
