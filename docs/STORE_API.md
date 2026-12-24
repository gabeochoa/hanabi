# Hanabi plugin store API

A plugin store is an ordinary HTTP service that somebody configures by URL.
Hanabi ships with no store, no account, and no plugins of its own. This
document is the whole contract a store has to speak, written from the client
code in `src/api/store_wire.h` and `src/plugins/plugin_host.cpp`, and the
working example lives in [`tools/reference_store/`](../tools/reference_store/).
If you're writing a plugin rather than a store, start with
[`docs/PLUGIN_API.md`](PLUGIN_API.md).

The split is simple. A store owns a catalog, one detail per plugin, the
plugins' web pages, and optionally the install records that let a person's
choices follow them to another Mac. Hanabi owns consent, placements, plugin
storage, and the web views. A store never gets to install anything by itself,
widen a permission grant, or learn what a plugin stored.

## Contents

1. The smallest store that works
2. How somebody configures your store
3. Conventions and the transport rules
4. The store document
5. The catalog and plugin details
6. Serving plugin pages
7. Install sync
8. Errors
9. Versioning
10. Conformance checklist

## 1. The smallest store that works

Three JSON routes and one static page are enough to browse and install a
plugin. Install sync is a capability on top of that, not a requirement.

```http
GET /api/v1/store
→ 200 {"api_version":1,"id":"example","name":"Example Store",
       "description":"Small tools.","capabilities":{"install_sync":false}}

GET /api/v1/plugins?limit=200
→ 200 {"plugins":[{
        "api_version":1,"id":"notes","name":"Notes","version":"1.0.0",
        "summary":"A private note for the thread you are reading.",
        "entry_url":"plugins/notes/",
        "placements":["sidebar","panel","picture_in_picture"],
        "permissions":["thread.read","storage"]}],
       "total":1,"truncated":false}

GET /api/v1/plugins/notes
→ 200 { ...the same object, plus "description":"The long version..." }

GET /plugins/notes/
→ 200 <!doctype html>...
```

Hanabi reads the store document first. If that answer isn't version 1, it
doesn't go looking for a catalog and hope. It shows the reader that the
address doesn't speak this API, and it leaves every other store alone.

## 2. How somebody configures your store

There are three spellings, and they exist for different reasons.

**Settings → Store** is the ordinary one. Somebody pastes a base URL, Hanabi
canonicalizes it, saves it on that Mac, and reads the catalog. Removing a
store there stops browsing and syncing there. It doesn't uninstall plugins,
because their snapshots and placements belong to the reader.

**`.settings.json`** is where a store that needs a token belongs. That file
is local and gitignored, so the credential stays out of the settings the app
can export:

```json
{
  "stores": [
    {"url": "https://example.com/store", "token": "a-local-secret"},
    {"url": "http://127.0.0.1:8791"}
  ],
  "endpoints": [ ... ]
}
```

**The environment** covers one launch, which is mostly how you'll develop
against a local store:

```bash
HANABI_STORE_URLS=http://127.0.0.1:8791 ./output/hanabi.exe
HANABI_STORE_URLS=https://example.com/store,http://127.0.0.1:8791 \
  HANABI_STORE_TOKEN=a-local-secret ./output/hanabi.exe
```

`HANABI_STORE_URLS` separates addresses with commas or spaces, and
`HANABI_STORE_TOKEN` applies to all of them. A file where each store has its
own token is usually the better answer when there's more than one.

The same canonical URL in more than one place is one store. The file wins,
then the environment, then Settings, because the first two may carry a token
and it shouldn't disappear just because somebody also typed the address into
a field. Hanabi keeps at most 32 stores.

## 3. Conventions and the transport rules

**The base URL is the identity.** Hanabi lowercases the scheme and host,
strips trailing slashes, and uses what's left to key installs, consent, and
plugin storage. Your store document's `id` is a label for people. Changing it
doesn't move anyone's installs, and moving a store to a new address makes it
a new store as far as the client is concerned. The same plugin id from two
stores is two plugins.

**Plain HTTP is for this Mac.** A store base has to be `https://`, unless the
host is loopback, where `http://127.0.0.1:8791` and `http://localhost:8791`
work. The same rule applies to a plugin's entry page. Install records and
plugin code don't belong in clear text, so Hanabi refuses the address rather
than repairing it. A base URL also can't carry a query, a fragment, or
credentials in the authority.

**A path prefix works.** `https://example.com/store` puts the API at
`https://example.com/store/api/v1/...`. Hanabi doesn't follow redirects on
store API requests, because a store that redirects its API is pointing the
client somewhere nobody configured. Serve the API at the address you publish.

**Authentication is a bearer token, when one is configured.** Hanabi sends
`Authorization: Bearer <token>` on every API request to that store, and
`Accept: application/json` either way. It doesn't log the token, persist one
from the file or the environment, or hand one to a plugin page. How a token
maps to a person is entirely your store's business. Hanabi has no login flow
for stores and no opinion about your accounts.

**Unknown keys are ignored; known keys are checked.** You can add fields
freely. A field Hanabi reads has to have the type this document gives it, or
the row that carries it may be dropped. Consent is the strict part. An
unknown permission drops the whole plugin, since this build can't explain it
on a consent page, while an unknown placement is simply ignored as long as
one known placement remains.

**Clocks.** `updated_at` on a manifest is unix seconds and only informs.
Install records use `updated_at_ms`, and that one decides sync, so it's
required and it means what it says.

**Limits.** Hanabi reads at most 200 catalog rows and 500 install records in
one visit, and it caps an API body at 4 MB. It counts catalog rows it couldn't
stand behind and tells the reader, rather than quietly showing a shorter
store.

## 4. The store document

`GET /api/v1/store` returns:

| Field | Required | Meaning |
|---|---|---|
| `api_version` | yes | `1`. Anything else and Hanabi stops here |
| `id` | yes | Letters, digits, dot, dash and underscore, up to 128 characters |
| `name` | yes | What Settings calls the store |
| `description` | no | One short line under the name, up to 500 characters |
| `capabilities.install_sync` | no | `true` if the routes in section 7 work |

Say `install_sync: false`, or leave the capability out, and Hanabi won't ask
for install records at all. Installs then live on one Mac, which is a fine
store and a much smaller one to run.

## 5. The catalog and plugin details

### 5.1 The catalog

`GET /api/v1/plugins?limit=200` returns `{"plugins":[...]}`, with optional
`total` and `truncated` beside it. Hanabi asks for 200 and doesn't page
further during a visit. Set `truncated: true` when there's more, and Settings
will say the catalog is longer than it reads. Your store may accept `query`,
`limit`, and `offset`, and the reference store does, but Hanabi searches the
catalog it already has so typing stays instant. Every word somebody types has
to land in the id, name, summary, author, or tags.

Catalog rows may omit `description`. That's the point of having a detail
route: the catalog stays small, and the long text arrives when somebody opens
the plugin.

### 5.2 One plugin

`GET /api/v1/plugins/{id}` returns one manifest, with the description filled
in. Hanabi checks that the answer's id is the id it asked for. A detail that
fails doesn't take the catalog down with it. Settings keeps showing the row
and says the full detail couldn't be read.

| Field | Required | Meaning |
|---|---|---|
| `api_version` | no | The plugin API the page targets. Absent means 1; anything else is refused |
| `id` | yes | Stable and URL-safe: letters, digits, dot, dash, underscore, up to 128 |
| `name` | yes | Up to 120 characters |
| `version` | yes | Up to 64 characters. Dotted numbers compare as numbers |
| `summary` | yes | One line, up to 500 characters |
| `description` | detail | The long version, up to 20,000 characters. Plain text; blank lines make paragraphs |
| `author` | no | Who made it |
| `license` | no | A short label such as `MIT` |
| `homepage_url` | no | Relative or absolute, under the transport rules |
| `entry_url` | yes | The page Hanabi mounts. See below |
| `placements` | yes | Any of `sidebar`, `panel`, `picture_in_picture` |
| `permissions` | no | The closed list in `PLUGIN_API.md`. An unknown one drops the plugin |
| `tags` | no | Up to 12 short search words |
| `updated_at` | no | Unix seconds |

`entry_url` resolves against the store base. `plugins/notes/` hangs off the
base, `/apps/notes/` hangs off the origin, and an absolute URL has to pass
the same HTTPS-or-loopback rule as a store. A scheme-relative `//other-host/`
is refused, because that's another host wearing a relative path's clothes.

Versions matter in one place. When the catalog's version is newer than the
one somebody installed, Settings offers an update, and the update goes
through the consent page again with the new manifest. Nothing updates on its
own. A page that changes without a version change is a page that changes, so
bump the version when the permissions, placements, or behavior move.

## 6. Serving plugin pages

A plugin is a web page you serve however you like. Static files are plenty.
Hanabi mounts `entry_url` in an isolated web view with a non-persistent data
store, injects the bridge from `PLUGIN_API.md` into the main frame, and keeps
the main frame on the entry's origin. Subresources behave like the ordinary
web, so your content security policy is yours to set. The reference store
sends `Cache-Control: no-store` and `X-Content-Type-Options: nosniff`, and
both are worth copying.

Two consequences are worth designing for. Web storage and cookies don't
survive the view, because persistence is the bridge's `storage`, which the
reader can clear by uninstalling. And a plugin can't open windows. A link
that should leave the app goes through `links.open`, where the grant and the
scheme are both checked.

## 7. Install sync

Advertise `install_sync: true` and Hanabi reconciles installs with your store
at launch, on Refresh, and after every local change. There are two routes.

```http
GET /api/v1/installs
→ 200 {"installs":[<record>, ...]}

PUT /api/v1/installs/{plugin_id}
     <record>
→ 200 <the record that stands>
```

A record is the reader's choice and nothing more:

```json
{
  "plugin_id": "notes",
  "version": "1.0.0",
  "placements": ["panel", "picture_in_picture"],
  "consented_permissions": ["thread.read", "storage"],
  "updated_at_ms": 1798130000000,
  "deleted": false
}
```

There's no manifest in a record because your store already owns it. A client
that meets a synced install for the first time fetches the detail, and if that
read fails it doesn't adopt the record half-way. The next sync tries again.

**Newer wins, and a tombstone wins a tie.** That's the whole merge rule, and
your store has to apply it on `PUT` exactly as the client applies it on `GET`.
An uninstall is a record with `deleted: true`, not an absent record, because
absence can't beat a stale copy on another Mac. Return the record that stands
after a `PUT`, whether it was the one you were sent or the one you already
had.

**Consent travels; storage doesn't.** `consented_permissions` is what the
reader granted on a consent page, so a synced install can mount on a fresh
Mac without asking again. If your current manifest asks for more than that
grant covers, Hanabi pauses the plugin everywhere and asks the reader to
review it. Plugin storage stays on the Mac that wrote it. No route here moves
it, and your store never sees it.

**A placement holds one plugin.** Turning one on in the panel turns the
previous one off, across stores too, and Hanabi records both changes. If a
sync brings in a second claim anyway, the newest record keeps the placement,
the losers get fresh timestamps, and that resolution syncs rather than being
re-argued at every launch.

Validate what you keep. The reference store refuses a record whose id doesn't
match the path, whose plugin it doesn't serve, or whose placements and
permissions name things that don't exist. It also separates accounts by a hash
of the bearer token, so its state file never holds a token. A real store
should authenticate the token instead of believing it.

## 8. Errors

Use the status code you mean, and send a sentence when you have one:

```json
{"error": {"code": "store_error", "message": "This store needs its bearer token for installs."}}
```

Hanabi shows `error.message` in Settings when it's there, trimmed to 300
characters, and falls back to the status otherwise. A 404 on the store
document reads as "that address doesn't speak the store API", which is usually
the truth. Keep messages free of tokens and hosts you'd rather not see in a
screenshot. One store failing never empties another store's catalog, and a
store going down doesn't stop installed plugins from mounting, since each
install keeps its own manifest snapshot.

## 9. Versioning

`api_version: 1` names this document. Adding optional keys doesn't need a new
version, because Hanabi ignores what it doesn't know. Changing what a known
key means does. The permission list is closed for the same reason: a plugin
that needs a capability this build can't explain should be refused by this
build, not installed with a promise nobody read.

## 10. Conformance checklist

- The store document says version 1, and its capability claim is true.
- The catalog's ids are stable, unique, and URL-safe, and each detail answers
  with the id that was asked for.
- Entry pages are HTTPS, or loopback HTTP, and the main frame stays on its
  origin.
- A version bump accompanies any change to permissions or placements.
- With sync on: `PUT` applies newer-wins with tombstones winning ties,
  returns the standing record, and refuses records for plugins you don't
  serve.
- Accounts can't read or write each other's installs, and no error message
  repeats a token.
- `python3 tools/reference_store/server.py` beside yours, added through
  Settings, gives you a comparison that already passes
  `zig build plugin-store-gate`.
