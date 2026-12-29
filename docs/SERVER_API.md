# Hanabi server API

This is Hanabi's own backend contract: what a server has to speak for the
client to work against it, written from the client code as it stands. It is
deliberately generic. No particular service, host, credential provider, or
deployment schema is named here, because none of those belong in this
repository; wherever the current client gets a base URL, a credential, or an
app identity from its environment, this document describes the shape it
expects and leaves the values to your deployment.

One gap is worth knowing about before you start, and this document flags it
where it bites rather than papering over it: a handful of companion surfaces
(groups, agent memory, link previews, people) ride a GraphQL route.
Section 12.6 gives the generic documents Hanabi sends and what each surface
needs back. The client treats those surfaces as optional and keeps working
when they answer nothing useful.

The credential seam isn't a gap any more. Hanabi's public defaults name the
credential kind, headers, cookie, and mint path, and local configuration can
replace any of them for a deployment that spells one differently. A
from-scratch server can implement the defaults as written; everything after
the credential is plain JSON.

## Contents

1. Choosing a transport, and the smallest server that boots
2. Conventions that apply everywhere
3. The generic HTTP adapter
4. What the mock proves
5. The socket protocol: dial, envelope, correlation
6. Catalog, children, and creation time
7. Attach, hello, history, and resume
8. History events the client draws or folds
9. Sending, streaming, steering, stopping
10. Questions and approvals
11. Session verbs: rename, models, nodes, fork, compact, halt, archive, move
12. Artifacts, element cards, and the web companion
13. Things no server is asked for
14. Errors, refusals, and retries
15. Privacy invariants
16. Versioning: capabilities and the event vocabulary
17. Conformance checklist
18. Executable examples

## 1. Choosing a transport, and the smallest server that boots

The app talks to exactly one backend at a time, behind the `Client`
interface in `src/api/client.h`. Three implementations sit behind that seam:

| Backend | Selected by | Surface | Use it when |
|---|---|---|---|
| `mock` | default; also the fallback when anything else is unconfigured | Nearly everything, in process | You want the reference behaviour with no server at all |
| `http` | a named endpoint in `.settings.json`, or `backend: "http"` plus a base URL | List, transcript, send, steer, SSE stream, SSE live events, settings read/write, device-code login | You are building a new backend from scratch. This is the one with no deployment baked in |
| `journal` | a named endpoint in `.settings.json`, or the `HANABI_JOURNAL_*` environment when there's no file (section 5.1) | The full journal protocol plus an optional web companion | You are serving a durable, sequence-numbered session journal and want asks, elements, compaction, halt, folders, and the rest |

The honest summary is that the two network transports are not two spellings
of one API. The HTTP adapter is a small, configurable REST client that maps
whatever JSON you already have onto Hanabi's types. The socket protocol is a
journal: every fact about a session is a numbered event, the attach snapshot
says where the journal stood, and most verbs are acknowledged by the durable
event they cause rather than by a reply. If you're starting fresh, build the
HTTP adapter's contract first and you'll have a working app in an afternoon;
adopt the journal only if you actually need its guarantees.

### 1.1 The smallest server that boots the app

Three routes get you a browsable, replying Hanabi. Everything below uses the
compiled defaults, so the only configuration is a base URL.

```http
GET /sessions
→ 200 {"sessions":[{"id":"s_1","title":"First thread","updated_at":1797730000,
                    "status":"active","preview":"hello"}]}

GET /sessions/s_1/messages?limit=40
→ 200 {"title":"First thread","hasMore":false,"messages":[
        {"id":"m1","role":"user","text":"hello","created_at":1797730000},
        {"id":"m2","role":"assistant","text":"Hi.","created_at":1797730060}]}

POST /chat            {"session_id":"s_1","message":"and then?"}
→ 200 {"id":"m3","role":"assistant","text":"Then this.","created_at":1797730120}
```

Two things will surprise you if you stop there. First, the live-events path
defaults to `/sessions/{id}/events` and the client subscribes whenever a
base URL exists — that path isn't read from the config file or the
environment today, whatever the comments near it suggest — so a clean
minimal server also answers that route with an event stream that says
`connected` and then stays open (section 3.7), or accepts that the client
will keep retrying it quietly. Second, `/chat` is also the create route: a
body with no `session_id` has to create a session and return its id, or the
New Thread page won't work even though replies do.

An empty list is fine on this transport; `{"sessions":[]}` boots to an empty
sidebar. The socket transport is stricter, and section 6 says why.

### 1.2 Mock parity, in dependency order

The mock implements almost the whole interface, which makes it a poor
definition of "minimal" and a good definition of "finished". Build in this
order and each step is testable on its own:

1. Catalog and transcript, windowed. The app is now readable.
2. Create and reply. The composer works.
3. Streaming (SSE, or journal frames) and live activity. Replies feel live.
4. Steering and stopping.
5. Attach state: brakes, access, control modes, tokens, plan and goal.
   Control modes belong here rather than at the end, because they decide
   what the client may cache (section 15).
6. Questions and approvals, artifacts, element cards.
7. Rename, model menu and options, nodes, fork, compaction, halt.
8. The web companion: inbox state, folders, pins and their order, saved
   drafts, the element broker.
9. The optional GraphQL surfaces, if your deployment has them.

## 2. Conventions that apply everywhere

**Absence is information, and it doesn't always mean the same thing.** The
client distinguishes "the server said no", "the server said nothing", and
"the server said something unreadable" in several places where collapsing
them would be a bug — control modes, capabilities, brakes, token counts,
pin membership. Each section states which reading applies. When you're
unsure, omit the key; `null` is not always the same as absent, and a
present-but-malformed value is sometimes refused outright.

**Unknown keys are ignored, everywhere.** Parsers read the keys they know
and don't validate the rest, so you can add fields freely. Unknown event
tags are the one place growth is visible rather than silent (section 16.4).

**Types are checked, not coerced, on the socket.** A string field that
arrives as a number reads as absent; an integer field that arrives as a
float or a numeric string does too. The HTTP adapter is more forgiving,
since it exists to map other people's JSON. Send the types in the examples.

**Clocks.** The journal speaks milliseconds (`created_at_unix_ms`,
`last_activity_unix_ms`, `deadline_unix_ms`) and the client divides down to
seconds for display. The web companion's inbox state speaks seconds. The
HTTP adapter accepts either, by magnitude: anything past 10,000,000,000 is
read as milliseconds. Zero and absence both mean "unknown"; don't send a
fabricated time to fill a field.

**Ids are opaque strings.** The client never parses a session id, with two
narrow exceptions: inbox and overlay writes refuse an id that's empty or
longer than 255 bytes, and group ids have to be 1–64 ASCII digits. On the
HTTP transport the id is substituted into the path template verbatim, with
no percent-encoding, so keep ids URL-safe there. The socket's HTTP routes
(message upload, artifact content) do percent-encode.

**The client is the one that sorts.** Catalog order, folder order, pin
order, and ask order are all decided client-side from the facts you send.
Send complete sets and don't worry about ordering them, except inside a
transcript, where order is the whole point.

## 3. The generic HTTP adapter

### 3.1 Configuration surface

Configuration comes from `~/.config/hanabi/config.json` (or `$HANABI_CONFIG`,
or `$XDG_CONFIG_HOME/hanabi/config.json`), with environment variables layered
on top. A missing or malformed file isn't an error. `docs/config.example.json`
is the annotated sample; the table below is what the loader actually reads,
which isn't quite the same list.

| Config key | Environment | Default | Meaning |
|---|---|---|---|
| `backend` | `HANABI_BACKEND` | `mock` | Backend selection |
| `api_base_url` (or `base_url`) | `HANABI_API_BASE_URL`, else `HANABI_BASE_URL` | — | Origin plus optional path prefix, e.g. `https://example.invalid/api/v1` |
| `token` | `HANABI_TOKEN` | — | Opaque bearer token |
| `web_base_url` | `HANABI_WEB_BASE_URL` | — | Base for copied thread links |
| `tracker_base_url` | `HANABI_TRACKER_BASE_URL` | — | Where a work-tracker id in a message points; unset leaves ids as prose |
| `code_base_url` | `HANABI_CODE_BASE_URL` | — | Where a bare repository path in a markdown image opens; unset gives the chip no address |
| `sessions_path` | `HANABI_SESSIONS_PATH` | `/sessions` | Catalog |
| `messages_path` | `HANABI_MESSAGES_PATH` | `/sessions/{id}/messages` | Transcript; `{id}` is substituted once |
| `chat_path` | `HANABI_CHAT_PATH` | `/chat` | Create and reply. Set it to `""` in the file to disable sending |
| `steer_path` | `HANABI_STEER_PATH` | empty | Steering; empty means the client always sends normally |
| `stream_path` | `HANABI_STREAM_PATH` | empty | SSE reply stream; empty keeps replies synchronous |
| `settings_path` | `HANABI_SETTINGS_PATH` | `/whoami` | Settings read |
| `settings_update_path` | `HANABI_SETTINGS_UPDATE_PATH` | empty | Settings write; empty keeps settings local |
| `auth_device_path`, `auth_token_path`, `auth_refresh_path` | `HANABI_AUTH_*_PATH` | `/api/cli/auth/code`, `/poll`, `/refresh` | Device-code login |
| `auth_base_url` | `HANABI_AUTH_BASE_URL` | empty | Auth origin; empty derives it from the base URL |
| `auth_client_type` | `HANABI_AUTH_CLIENT_TYPE` | `cli` | Sent in the code request |
| `auth_poll_interval`, `auth_expires_in` | `HANABI_AUTH_POLL_INTERVAL`, `HANABI_AUTH_EXPIRES_IN` | 2, 600 | Seconds |
| `context_budget_tokens` | `HANABI_CONTEXT_BUDGET_TOKENS` | 0 | Declared compaction budget; 0 draws no meter bar |

Field-name overrides follow the same pattern — `field_id` in the file,
`HANABI_FIELD_ID` in the environment — for `id`, `title`, `updated_at`,
`status`, `preview`, `messages`, `role`, `text`, `created_at`, `prompt`,
`session_id`, the block keys, the SSE event keys and type values, the
settings keys, and the auth keys. The attention-state keys
(`field_attention_state` and friends) are read from the file only.

Three things look configurable and aren't. The live-events path
(`/sessions/{id}/events`), its frame keys, the `hasMore` flag name, the
tool-block key names in section 3.4, and the transcript window (40 rows,
decided by the loader) are all compiled in. If your server needs different
spellings for those, that's a client change, not config.

Path resolution has one wrinkle: a configured path normally hangs off the
base URL's prefix, so `https://example.invalid/api/v1` plus `/sessions`
gives `/api/v1/sessions`. A path beginning with `//` is origin-absolute and
skips the prefix, which is how you reach a route that lives beside the API
rather than under it.

Compiled field defaults, for reference: `id`, `title`, `updated_at`,
`status`, `preview`, `messages`, `role`, `text`, `created_at`,
`attentionState`, `blocks`, `message` (the prompt), `session_id`. The
example config overrides some of these to camelCase; a server built to this
document should use the defaults and ship no field overrides at all.

### 3.2 Authentication

The simplest arrangement is a static token: the server issues the client a
bearer token out of band, the person puts it in config or the environment,
and the client sends `Authorization: Bearer <token>` on every request.
With no token configured, the header simply isn't sent.

If you'd rather the app sign itself in, implement the device-code flow. It
runs only when the HTTP backend is selected, a base URL exists, and no token
is stored. There's no client id or secret; the client mints its own UUIDv4
device code. Auth routes are resolved against the origin, not the API
prefix, because they're usually siblings of the API.

```http
POST /api/cli/auth/code
{"deviceCode":"3f2b…-uuid","clientType":"cli"}
→ 200 {"userCode":"WXYZ-1234","authUrl":"https://example.invalid/approve?c=WXYZ-1234"}

GET /api/cli/auth/poll?code=3f2b…-uuid
→ 200 {"status":"pending"}
→ 200 {"status":"authorized","token":"…","refreshToken":"…"}

POST /api/cli/auth/refresh
{"refreshToken":"…"}
→ 200 {"token":"…","refreshToken":"…"}
```

The client polls every `auth_poll_interval` seconds and gives up after
`auth_expires_in`; the code response isn't consulted for either number, so
don't bother sending them. Any non-2xx, any malformed body, and any poll
status other than the pending and authorized words is a hard failure with
the status shown to the person. A refresh that fails leaves the login state
alone, and a rotated refresh token replaces the stored one. The token lands
in `~/.config/hanabi/token.json` at mode 0600 and never appears in a log.

### 3.3 Catalog

`GET {sessions_path}` accepts a bare array, or an object wrapping one under
`sessions`, `data`, or `items` — the first of those that's an array wins.
There's no pagination on this transport: the client asks once and expects
the whole catalog, because search, counts, and the digest all read it whole.

```json
{"sessions":[
  {"id":"s_1","title":"Fix the retry queue","updated_at":1797730000,
   "status":"active","preview":"the backoff is capped now",
   "attentionState":"needs_user","workspace":"Backend","isPinned":false},
  {"id":"s_2","title":"Nightly import","updated_at":1797720000,
   "status":"archived"}]}
```

`id` and `title` are the only fields that matter much. `updated_at` orders
the list, `preview` fills the second line and the search corpus,
`workspace` is the folder name (a plain string; empty or null means
unfoldered), and `isPinned` — boolean or 0/1 — seeds the star.

`attentionState` is worth sending properly, because the fallback is guesswork.
The client trusts exactly two values: `running`, and `needs_user`, which
becomes a waiting-on-you row. Every other value, including a settled or done
word, falls through to heuristics over `isProcessing`, `subSessionStatus`,
`status == "archived"`, and the title's own words. That looks odd until you
see the reasoning: a backend's settled value is usually its default row for
every idle session, and reading it as "finished since you looked" would
flood the digest with calm threads. So send `attentionState` only when you
mean one of the two actionable things, and expect title heuristics to do the
rest. Rows whose ids repeat aren't deduplicated; don't repeat them.

### 3.4 Transcript

`GET {messages_path}` with `{id}` substituted. When the client wants a
window it appends `limit=N` — correctly, whether or not your path already
carries a query — and expects the newest N messages, still oldest-first
within the window. Opening a thread asks for 40. "Load older" re-fetches
with no limit at all, because this transport has no backward cursor; your
server should be ready to return a whole transcript in one response.

```json
{"title":"Fix the retry queue","hasMore":true,"messages":[
  {"id":"m1","role":"user","text":"why does it spin?","created_at":1797730000},
  {"id":"m2","role":"assistant","created_at":1797730060,"blocks":[
    {"type":"text","content":"Looking now."},
    {"type":"tool_call","toolCall":{"id":"c1","name":"bash",
      "inputs":{"command":"grep -n backoff src/queue.cpp","node":"dev1"},
      "startedAt":1797730061000}},
    {"type":"tool_result","toolResult":{"toolCallId":"c1","output":"42: …",
      "status":"completed","completedAt":1797730062400}},
    {"type":"text","content":"The cap never applied."}]}]}
```

A bare array of messages also works, with `hasMore` then read as false.
`title` on the wrapper is used when it's non-empty, so a thread opened
before the catalog lands still gets its real name.

Roles are `user`, `assistant`, `system`, and `tool`; anything else reads as
assistant. A message with a flat `text` field is one row. A message with
`blocks` gets split in order, which is how tool rows appear:

- runs of `text` blocks join with a blank line between them;
- each `tool_call` becomes a tool row, with its matching `tool_result`
  found by `toolCallId` wherever it sits in the array. `name` labels the
  row; `inputs` may be an object or a JSON string, and the client lifts
  `command` and `node` out of it, falling back to a truncated blob.
  Duration comes from `completedAt - startedAt`, so send both in the same
  unit — milliseconds, if you want a duration that means anything;
- a `steering` block is the person's own mid-turn words and draws as a user
  message, not as assistant text;
- any other block type contributes its `content` (or `text`) to the
  surrounding text run, so an error-only message still shows the error;
- `image` and `show` blocks render inline only when `url` is a local path or
  a `file://` URL. Remote images aren't fetched on this transport.

A message whose blocks produce nothing renderable is dropped rather than
drawn as an empty bubble. Message ids should be stable and unique; the
client suffixes split fragments itself, but the measure cache keys on id and
an id that changes between fetches makes rows re-measure and jump.

There's no incremental fetch here. The interface has a resume call, and this
adapter answers it with the newest window, which the client reconciles onto
what it already holds. That's correct behaviour, just not cheap.

### 3.5 Create and reply

One route does both, distinguished by whether the body names a session.

```http
POST /chat   {"message":"start on the queue"}
→ 200 {"session_id":"s_9","url":"https://example.invalid/t/s_9"}

POST /chat   {"session_id":"s_9","message":"keep going"}
→ 200 {"id":"m7","role":"assistant","text":"On it.","created_at":1797730200}
```

The create reply may carry the id under `session_id`, under `id`, or nested
in a `session` object. The reply response is read generously: a single
message object, one nested under `message`, a bare array, or an array under
`messages`, where the client picks the last assistant message and otherwise
the last element. An object with no text and no id but with `session_id` or
`url` counts as an asynchronous acknowledgement — the message landed, and
the answer will arrive by stream or refetch. That's the shape to use if your
agent doesn't answer inline.

There's no idempotency key on this transport, no attachment support, and no
launch tuning. A create that carries files or a chosen model is refused
client-side before any network, with a sentence saying so, rather than being
sent stripped. The one exception is the stored effort default the client
stamps on every create: a pin nobody chose per-thread is dropped, not
refused, so a New Thread works out of the box. Retries come from the client's outbox (section 14.3), so a
server that can't deduplicate should expect the occasional repeated prompt
after an ambiguous failure.

### 3.6 Steering

`POST {steer_path}` with the same `{session_id, message}` body, read back the
same way as a reply. The client routes here only when the thread is running
and a steer path is configured; otherwise the message goes to `/chat` as an
ordinary send. If steering and sending are the same operation on your
server, leave the path empty.

### 3.7 Streaming and live events, over SSE

Both streams are `text/event-stream`, framed as `data: {json}` blocks
separated by a blank line. Multi-line `data:` payloads concatenate, CRLF is
fine, comment lines and `event:`/`id:`/`retry:` lines are ignored — the type
lives in the JSON. A malformed frame is skipped and the stream carries on.

The reply stream is `POST {stream_path}` with `{id}` substituted and the
usual send body. Frames:

```
data: {"type":"thinking","text":"checking the queue"}

data: {"type":"tool_call","text":"bash"}

data: {"type":"text","text":"The cap "}
data: {"type":"text","text":"never applied."}

data: {"type":"title_update","title":"Fix the retry cap"}

data: {"type":"done"}

```

`text` frames are increments, appended as they arrive. `thinking` and
`tool_call` drive the in-progress affordance, `title_update` renames the
thread, `done` ends the turn, and an unknown type is ignored. If the stream
closes without `done`, the client still hands back whatever text it
assembled. The read timeout is 60 seconds of silence, so a long tool round
needs an occasional frame — a `thinking` frame will do.

Live events are `GET /sessions/{id}/events`, and they're a nudge rather than
a data channel: the client doesn't diff the payload, it just marks the
thread dirty and re-fetches.

```
data: {"type":"connected"}

data: {"sessionId":"s_9","event":{"type":"message_created"},"ts":1797730200000}

data: {"sessionId":"s_9","event":{"type":"context_usage"}}

```

A top-level `connected` is ignored, `context_usage` is ignored as telemetry,
and everything else — including a frame with no recognizable kind — counts as
activity. The kind is read from `event.type`, falling back to the top-level
`type`. Refetches are debounced by a second for a thread on screen and
coalesced for one that isn't, so you can emit freely. The subscription
reconnects up to five times with a second's pause, then stops; there's no
resume token, because a refetch after reconnect covers the gap. The client
holds subscriptions for a small pool of recently used open threads, not for
the whole catalog.

### 3.8 Settings

`GET {settings_path}` returns an account summary the settings screen shows so
a person can check they're pointed at the right place:

```json
{"userId":"u_1","bankId":"b_1","contextWindowTokens":200000,
 "counts":{"sessions":412,"assets":9,"schedules":3,"authoredSkills":5}}
```

Counts may also sit at the top level. Anything absent reads as unknown
rather than zero. The context window is display only; the meter measures
against a compaction budget, which this transport takes from
`context_budget_tokens` in config and draws no bar without.

The write side is `POST {settings_update_path}` — a POST, despite a couple of
comments in the source that say PUT — with a small preference snapshot,
debounced a second and a half after the last change:

```json
{"yapLevel":2,"autoArchiveDays":30,"notificationSound":true,
 "memoryBackend":"","defaultModelId":""}
```

It's best-effort in both directions. A failure isn't surfaced, local
persistence has already happened, and the push doesn't run at all when the
path is unset or the person has turned usage sharing off. There's no read
back of these preferences on this transport, so treat the write as a mirror
for your web app, not as a source of truth the client will consult.

### 3.9 Timeouts and concurrency

Connect 5 seconds throughout. Reads: 10 seconds for a GET, 30 for a POST, 15
for auth, 60 for a reply stream, 120 for live events. Short JSON requests
are serialized process-wide in TLS builds, so a slow catalog will hold up a
transcript fetch rather than running beside it; the streams aren't part of
that lock. Redirects are followed. Any status outside 2xx is a failure whose
message is the status alone — this adapter doesn't read error bodies, so
there's no point crafting them.

## 4. What the mock proves

The mock is in process, deterministic, and selected whenever nothing else is
configured, which makes it the fastest way to see what a surface is supposed
to look like before you serve it. It's also careful in a way worth copying:
catalog rows have attach-only fields stripped, so a fixture can't prove
something the real client could never do. Creation time isn't on the row,
channel replies paused isn't on the row, and one seeded thread deliberately
withholds its freeze from the catalog so the attach propagation path is the
only way the UI can learn it.

`docs/mock-knobs.md` lists the environment knobs, grouped by seed, fault
injection, delay, and capability toggle. Those knobs are a decent checklist
of the states your server should be able to produce: a refused attach, a list
that fails after N polls, an ask that's gone by the time you answer it, a
compaction that closes mid-round, a backend with no fork or no rename. The
mock also carries the unknown-event demo row, so the drift behaviour in
section 16.4 is visible without a server.

Where the mock and a network transport disagree, the network transport is
the contract. The mock returns domain structs directly, so it can represent
states a given wire can't.

## 5. The socket protocol: dial, envelope, correlation

From here on, this document describes the journal protocol.

### 5.1 Configuration and the credential

Named endpoints live in a local `.settings.json`, which is gitignored because
it can carry deployment hosts, an app id, and an HTTP token.
`.settings.example.json` is the placeholder version. The app tries these
places in order and uses the first regular file it finds:

1. `$HANABI_SETTINGS_JSON`, when set. This path stands alone, even when it's
   missing, so a test can't drift onto a developer's real file.
2. `<working directory>/.settings.json`
3. `<executable parent>/.settings.json`
4. The repo root above the working directory, then the repo root above the
   executable. A repo root is the nearest ancestor containing `.git`, and
   duplicate candidates collapse.

The top level has `default_endpoint` and a non-empty `endpoints` array.
Omitting `default_endpoint` (or leaving it empty) chooses the first endpoint;
`"mock"` is also a legal default. Every endpoint has a unique `id`, a display
`name`, and a `type` of `"journal"` or `"http"`. Type defaults to
`"journal"`. Ids may use letters, digits, dot, dash, and underscore, up to
64 characters; `mock`, `environment`, and `default` are reserved. An optional
`web_base_url` gives copied thread links their base for that endpoint alone.
Leave it empty and Hanabi won't borrow another endpoint's links.

A few more top-level keys aren't about backends at all. `"layout_file"` names
a layout document to open read-only at startup, with `~` expanded and a
relative path read from this file's directory, and the appearance keys beside
it -- `theme`, `background_kind`, `shader_preset`, `text_scale`,
`icon_theme` and `per_thread_themes` -- carry the look a layout never had.
Both survive a refusal elsewhere in the file, a bad appearance key is dropped
on its own rather than costing anybody their backend, and empty means no
import. [`layout-import.md`](layout-import.md) is the contract, including
which of the file and a later in-app change wins.

| Socket field | Required? | Meaning |
|---|---|---|
| `host` | yes | Bare `host[:port]` serving `/ws/chat` and the socket's HTTP routes |
| `mint_host` | yes | Bare `host[:port]` where the local provider mints a credential |
| `verifier` | yes | Service identity the credential is minted against; no spaces |
| `app_id` | no | App identity issued to this client: digits only, at most 20, as a JSON string so a parser can't round it |
| `proxy_host`, `proxy_port` | no | Local forward proxy; defaults are `127.0.0.1` and `10054` |
| `validity_secs` | no | Requested credential lifetime; default `10800` |
| `web_origin`, `web_verifier` | no | The web companion's bare `host[:port]` and service identity. Both or neither; Hanabi never infers a companion from the journal host |
| `credential_kind` | no | Key inside the socket `auth` object; default `token` |
| `credential_header` | no | Credential header on journal HTTP routes; default `x-hanabi-credential` |
| `auth_cookie`, `csrf_header` | no | Companion cookie and cross-site-request header; defaults `hanabi_credential` and `x-hanabi-csrf` |
| `app_id_header`, `app_id_state_header`, `error_code_header` | no | App identity and refusal headers; defaults `x-hanabi-app-id`, `x-hanabi-app-id-state`, and `x-hanabi-error-code` |
| `mint_path` | no | Credential provider path carrying `{verifier}` and `{validity}`; default `/create?verifiers={verifier}&validity_period={validity}` |
| `wire_names` | no | Object mapping Hanabi's GraphQL and journal names to your server's spellings: fields, input keys, enums, error codes, origins, harnesses, models, and element types. Applied at every transport — socket commands and frames, the events route, GraphQL documents, variables and answers, web companion calls, and refusal-code headers — and reversed on the way in |
| `wire_aliases` | no | Object mapping an extra server spelling back to Hanabi's name, for the way in only. A server can carry two words for one state where this contract has one, and `wire_names` can only round-trip one of them |
| `wire_tokens` | no | Object mapping a Hanabi value to your server's, never applied to a field name. Use it where one word is both, like a node class that shares its name with a container field |
| `wire_prefixes` | no | Object mapping a Hanabi prefix to your server's, for tokens and titles whose tail is data, like a machine-run name. An exact `wire_names` token wins over a prefix |
| `wire_queries` | no | Object mapping a GraphQL operation name to a whole replacement document, for a server whose shape differs rather than only its names. Use aliases where a field needs Hanabi's name back |
| `link_preview_urls` | no | Object mapping `diff` or `task` to an address template with `{id}` or `{number}`, for a preview service that asks for an address instead of a kind and id |
| `file_image_path` | no | Tracker picture route on the companion; default `/api/tracker-file-image` |

An HTTP endpoint instead requires `base_url`, an `http://` or `https://` URL,
and may carry a string `token`. Its route paths and field mappings still come
from the ordinary config and environment described in section 3.1; the
endpoint's address, token, and web base replace theirs. Unknown keys, keys
belonging to the other transport, duplicate or reserved ids, pasted URLs where
a bare host belongs, bad ports, and a default naming no endpoint all refuse
the whole file. The error names the field and file, never a host, token, or app
id. Settings > Backend shows that error and the app doesn't substitute Mock,
although Mock remains available there as a deliberate choice.

A launch chooses an explicit `HANABI_BACKEND_ENDPOINT` first (`mock`,
`default`, or an endpoint id), then the choice Settings remembers, then the
file default. An explicit `HANABI_BACKEND=mock` also selects Mock for that
launch, which keeps gates and captures on their fixtures. A remembered id that
the edited file no longer contains falls through to the default; a bad explicit
override is an error instead. Settings remembers only the endpoint id.

Switching in Settings > Backend takes effect live. Hanabi stops the old
catalog and session sockets, retires in-flight answers, closes conversation
tabs, keeps Settings open, and loads the new catalog. Disk state is namespaced
by endpoint id, type, and address, so catalogs, transcripts, drafts, and held
sends can't cross backends, and an old flat cache isn't adopted by a named
endpoint. `make live` reads the same file without exports: it runs the default
socket endpoint, or the first socket endpoint when the default is Mock or HTTP,
and refuses a malformed file before building.

When there's no `.settings.json`, the old configuration still works. The app
turns a configured socket environment (or HTTP config) into an `environment`
endpoint beside Mock, so the picker can return to it after a trip to Mock.

| Variable | Default | Meaning |
|---|---|---|
| `HANABI_JOURNAL_HOST` | — | Host serving `/ws/chat` and the socket's HTTP routes |
| `HANABI_JOURNAL_PROXY_HOST`, `HANABI_JOURNAL_PROXY_PORT` | `127.0.0.1`, `10054` | Local forward proxy |
| `HANABI_JOURNAL_MINT_HOST`, `HANABI_JOURNAL_VERIFIER` | — | Where the local provider mints a credential, and the service identity it mints against |
| `HANABI_JOURNAL_VALIDITY_SECS` | `10800` | Requested credential lifetime |
| `HANABI_JOURNAL_APP_ID` | empty | App identity the deployment issued this client; digits only, at most 20 |
| `HANABI_JOURNAL_WEB_ORIGIN`, `HANABI_JOURNAL_WEB_VERIFIER` | empty | The web companion's host and service identity, together |
| `HANABI_JOURNAL_CREDENTIAL_KIND`, `HANABI_JOURNAL_CREDENTIAL_HEADER`, `HANABI_JOURNAL_AUTH_COOKIE`, `HANABI_JOURNAL_CSRF_HEADER` | public defaults | Credential wire names |
| `HANABI_JOURNAL_APP_ID_HEADER`, `HANABI_JOURNAL_APP_ID_STATE_HEADER`, `HANABI_JOURNAL_ERROR_CODE_HEADER` | public defaults | App identity and refusal headers |
| `HANABI_JOURNAL_MINT_PATH` | public default | Credential provider path template |

With no file, missing host, mint host, or verifier means "not configured", and
the app runs Mock instead of failing at startup.

The transport assumption matters if you're implementing this yourself. The
client dials plaintext `ws://` and `http://` to a local forward proxy, which
terminates and re-originates TLS carrying the device's identity; the app
performs no TLS of its own on this backend. Point it somewhere without such
a proxy and it will happily talk cleartext to the network, so the proxy isn't
optional decoration. Credentials are short-lived, cached, and re-minted five
minutes before expiry; a rejected credential is dropped so the next call
mints fresh rather than retrying one the server has already refused. There
are two credentials, one for the socket host and one for the web companion,
and they don't substitute for each other.

### 5.2 The dial

```
ws://<host>/ws/chat?v=1[&app_id=<digits>]&mux=1&client=hanabi/<version>&corr=1&caps=corr_v1
User-Agent: Hanabi/<version> (macOS)
```

`mux=1` isn't optional from the client's side: it speaks the multiplexed
envelope, and the marker also changes how a session's end arrives.
`corr=1&caps=corr_v1` asks for the connection hello, because some capability
tokens ride that hello and no attach reply. `client` is a lowercase product
token with an optional version coordinate, capped at 64 characters and
escaped so a `+` can't arrive as a space. The app identity rides along only
when one is configured and it's all digits; the key itself never goes on the
wire. The same configured string rides every HTTP call to the socket host or
its web companion in the configured app-id header (`x-hanabi-app-id` by default), exactly once — the dial's query
and the header can't drift apart, because both read one helper. Allowlisting
is per operation on the deployment this was built against, so an entry that
admits the socket doesn't admit the file route or the history read; send the
refusal's code and echoed app-id state in response headers and the client
will say which blocker it is instead of repeating a sentence that reads the
same for all of them.

Every dial uses the same helper, so no verb gets a plainer upgrade than
another. The socket is the operating system's WebSocket, with a 64 MiB maximum
message size and a receive always pending, so server pings are answered
without the client having to think about them. Send text frames. Binary
frames and non-UTF-8 text are dropped rather than guessed at.

### 5.3 Envelopes

Client to server, every message is a subscription number and a payload:

```json
{"sub":0,"payload":{"cmd":"list","auth":{"token":{"payload":"…"}}}}
{"sub":1,"payload":{"cmd":"attach","session_id":"s_1","auth":{"token":{"payload":"…"}}}}
{"sub":1,"payload":{"cmd":"page","before":18446744073709551615,"limit":40}}
```

Subscription 0 is the control channel. Subscription 1 is the one session
subscription a connection may hold. The credential travels inside the
command rather than as a header, and it appears on control commands and on
`attach` — after that, the subscription has a principal and later commands
on it don't repeat the credential.

Server to client, the envelope is `{"sub":N,"msg":{…}}`, and `msg.type` says
what it is:

```json
{"sub":0,"msg":{"type":"connection_hello","capabilities":["mux_v1","corr_v1"]}}
{"sub":1,"msg":{"type":"hello","boundary":812,"access":"owner","capabilities":["…"],"state":{…}}}
{"sub":1,"msg":{"type":"frame","frame":"durable","seq":813,"created_at_unix_ms":1797730200000,
               "event":{"type":"user_input","text":"hello"}}}
{"sub":1,"msg":{"type":"detached","reason":"requested"}}
{"sub":0,"msg":{"type":"error","message":"session s_1 is not attachable by this principal"}}
```

Reading rules, exactly as the client applies them:

- A message that isn't a JSON object with an object `msg` is dropped.
- A missing `sub` reads as the control channel. A `sub` that's present and
  isn't a non-negative integer drops the envelope, because guessing could
  put a control message on the session's lane.
- `connection_hello` counts only on subscription 0. The client records its
  capabilities and never delivers it to whoever is waiting for a reply, so
  you may send it at any point after the upgrade.
- `detached` counts only on subscription 1. On the control channel it's
  dropped, since it isn't this connection's session ending.

### 5.4 One connection per command, and correlation by type

This is the part that most shapes a server implementation, so it's worth
stating plainly: **the client opens a fresh connection for every command,
and it doesn't hold a standing subscription.** A list is a dial, a command, a
reply, and a close. Reading a thread is a dial, an attach, some pages, and a
close. Sending a message holds the connection open for the turn, and a verb
that waits for its durable echo holds it open until the echo lands or the
deadline passes. Nothing else stays connected.

Consequences you'll want to design for:

- Attach has to be cheap. The client re-attaches visible threads every 20
  seconds just to refresh pending questions, and it attaches again for every
  verb.
- There's no request id in the protocol. Correlation is "the next reply of
  type X on this connection", which works only because a connection carries
  one session and one outstanding command of a given type. The client skips
  messages whose type it isn't waiting for, except `error`, which always
  answers whatever is outstanding.
- Live frames may arrive while the client is waiting for something else.
  During paging they're skipped; during a verb's wait they're the point.
  Sending history replay on attach is safe as long as durable frames carry
  honest sequence numbers, because the boundary rule below sorts it out.
- Server-side subscription state should be disposable. The client closes
  without ceremony, often mid-turn.

### 5.5 The boundary, and what sequence numbers promise

The hello carries `boundary`: the journal sequence the attach snapshot stands
at. Only a durable frame with `seq > boundary` is a change that happened
after the snapshot. Anything at or below is replay of history the snapshot
already folded, whatever it says, and the client ignores it when settling a
verb. This one rule, plus a postcondition check, is how commands without
request ids settle correctly even when another client changes the same
session at the same moment.

So a server has to promise:

- Sequence numbers are per session, unique, and increasing in journal order,
  starting at 1 for the session's own creation row. The client reads seq 1
  specifically to learn when a session was created, and refuses a first row
  that isn't seq 1.
- A durable event's seq never changes, and paging the same range twice gives
  the same rows.
- The snapshot in `hello.state` is the fold of the journal through
  `boundary`, no more and no less. A snapshot that's ahead of its boundary
  makes the client re-apply facts; one that's behind makes it miss a verb's
  echo and report "sent, not confirmed".
- Frames on one subscription arrive in journal order. Ephemeral frames —
  block deltas, compaction progress — may interleave, but a durable frame
  shouldn't overtake an earlier durable one.
- `created_at_unix_ms` on a durable frame is the real wall clock. The client
  derives tool durations, thinking durations, and date dividers from it.

Frames carry a `frame` word. The client distinguishes `durable`, which has a
seq and belongs to the journal, and `retract`, which says a live partial is
gone. Anything else is treated as live and classified by its event type, so
`value` and `delta` style partials both work. A retract names what it
retracts in `key`, and the only key the client acts on today is
`{"Compaction":{…}}`, because a cancelled compaction round says nothing else.

### 5.6 Detach, close, reconnect

In the multiplexed dialect a session ends with `detached` and the socket
stays open. Because this client carries one session per connection, it
treats a detach as the connection's end. Three reasons are refusals rather
than weather, and the client surfaces them as coded errors:

| `reason` | Client reading |
|---|---|
| `host_draining` | Error, code `host_draining`, "reconnect to re-route" |
| `fenced` | Error, code `session_moved`, another host took the session |
| `access_revoked` | Error, code `access_revoked`, read required and none held |
| `requested`, `overflow`, `trimmed`, anything else | A bare close, reason kept for the message |

An unknown reason doesn't break anything; it just reads as a close. That's
the pattern for adding reasons later.

There's no in-place reconnect on this transport, and no resume token to
honour. Recovery is a new dial and a new attach, with the transcript resumed
by sequence number (section 7.3) and pending questions re-read from the
snapshot. That's why the snapshot has to be complete: it's the whole of the
client's recovery story. A turn whose socket closes mid-stream keeps whatever
text arrived, and only reports an error when nothing arrived at all.

Timeouts the client applies, so you know how long you have:

| Wait | Budget |
|---|---|
| Control reply, hello, page, most verb echoes | 30 s |
| Create and fork | 60 s |
| Probe hello for a child's questions | 8 s, at most 4 at once, 16 s for the batch |
| Element press, move between groups | 20 s |
| Compaction refusal window | 2 s, then silence means sent |
| Ask settlement | 30 s own, 45 s for a child's |
| A turn | 120 s of silence, not of total time |

## 6. Catalog, children, and creation time

### 6.1 `list`

```json
→ {"sub":0,"payload":{"cmd":"list","auth":{…}}}
← {"sub":0,"msg":{"type":"sessions","sessions":[
  {"session_id":"s_1","title":"Fix the retry cap","title_is_human":true,
   "last_seq":812,"running":false,"workspace":"",
   "status":{"state":"waiting","subject":"retry cap","headline":"needs a call on the cap",
             "attention":"review","updated_seq":800},
   "resolved_status":{"kind":"idle"},"last_outcome":{"outcome":"completed"},
   "control_modes":[],"hidden":false,
   "last_activity_unix_ms":1797730200000,"last_run_complete_unix_ms":1797730100000,
   "attached_nodes":["dev1"],"origin_application":""},
  {"session_id":"s_2","parent":"s_1","title":"audit the queue","last_seq":120,"running":true},
  {"session_id":"s_3","title":null,"last_seq":44,"frozen":{"by":"s_1","reason":"paused by owner"},
   "archived_at_unix_ms":1797720000000,"control_modes":["sensitive"],
   "forked_from":{"session_id":"s_1"}}]}}
```

One reply, the whole catalog, children included. There's no catalog
pagination in the protocol as the client speaks it, and a list of a couple of
thousand sessions is over a megabyte, which the 30-second budget is sized
for. A reply with no readable sessions is a failure rather than an empty
catalog — that's a deliberate choice, since a credential problem that
answered with an empty list would look like losing every thread. If your
deployment legitimately has empty catalogs, expect that error until the
first session exists.

Row fields the client reads:

| Field | Notes |
|---|---|
| `session_id` | Required. A row without one is skipped |
| `title`, `title_is_human` | Title may be null. See the ladder below |
| `status` | `{state, subject, headline, attention, updated_seq}` |
| `running` | Whether a run is live, which is a different fact from `status.state` |
| `resolved_status.kind`, `last_outcome.outcome` | Fallbacks when there's no status bag |
| `last_seq` | Recency. Rows sort by this, descending |
| `parent` | The spawning session. Children leave the list and become a count |
| `forked_from.session_id` | Fork provenance |
| `workspace` | Folder name; dropped when it contains the session's own id |
| `origin_application` | Stamped at create, never rewritten |
| `attached_nodes` | Array of node id strings |
| `frozen` | `{by, reason}`. Presence is the brake |
| `archived_at_unix_ms` | Absent or 0 means not archived |
| `control_modes` | Array of strings. Section 15 |
| `hidden` | Only an explicit true hides a row |
| `last_activity_unix_ms`, `last_event_unix_ms`, `last_run_complete_unix_ms` | Activity wins over event. A fresh row missing both keeps the clock the client already held |

Titles resolve through a ladder: a human title, then a stored title that
isn't the create-time placeholder, then the agent's `subject`, then its
`headline`, then "(untitled)". Two implications for a server. Leave the title
absent or null for a session nobody named, rather than inventing a
placeholder the client has to recognize. And when you generate a title later,
put it in `title` — the ladder adopts it on the next poll, which is how
automatic naming reaches the sidebar.

Status has five words, and the client believes the bag over any guess:

| `status.state` | Reading |
|---|---|
| `blocked` | Blocked, wants the reader |
| `waiting` | Waiting for an answer; `attention:"review"` makes it a review row instead |
| `failed` | Failed. Still rides in the blocked view, with its own mark |
| `working` | The agent's testimony. A spinner appears only when `running` is also true |
| `done` | Ready, unless `attention:"review"` asks for the reader |

An unrecognized state stays unknown, with `running` still allowed to speak
for itself, because falling through to ready presented whatever the new state
means as work waiting for a review. Without a status bag,
`resolved_status.kind == "idle"` reads as parked and `"outcome"` as ready; a
kind this build doesn't know stays unknown too. `headline` becomes the row's
preview.

Children deserve a note, because sending them is what makes sub-agent counts
work. Every session is its own row, children carrying `parent`. The client
tallies each child onto its parent — total, and how many are live, with the
child's state read exactly as a top-level row's would be — then drops the
child rows. A child whose parent isn't in the reply is dropped too. The
sub-agent view issues the same `list` and keeps the children instead, newest
first, capped at 2,000 by the caller.

### 6.2 Creation time

List rows carry no creation time, so the client learns it once per session
and keeps it: attach, then `{"cmd":"page","before":2,"limit":1}`, then read
`created_at_unix_ms` off the frame that comes back. It checks that the frame
is seq 1 and gives up otherwise. Keep seq 1 forever, even after compaction,
or the oldest-first order loses that thread's age.

## 7. Attach, hello, history, and resume

### 7.1 `attach` and the hello

```json
→ {"sub":1,"payload":{"cmd":"attach","session_id":"s_1","auth":{…}}}
← {"sub":1,"msg":{"type":"hello","boundary":812,"access":"owner",
  "capabilities":["archive_v1","elements_v1","halt_v1","input_idempotency","rename_v1"],
  "state":{
    "title":"Fix the retry cap","running":false,"harness":"native",
    "status":{"state":"waiting","headline":"needs a call on the cap"},
    "control_modes":[],"halted":false,"channel_replies_paused":false,
    "tokens":{"context":{"budget":180000,"window":200000},
              "occupancy":{"tokens":42000,"stale":false},
              "input_durable":900000,"output_durable":60000,
              "cache_read_durable":700000,"cache_creation_durable":40000,
              "last_call":{"input":42000,"output":900,"cache_read":39000,"cache_creation":500},
              "last_compaction":{"estimated_tokens_before":170000,"estimated_tokens_after":18000},
              "children_input":120000,"children_output":8000},
    "options":{"llm":{"model":"model-a","effort":"high","autocompact_pct":70}},
    "option_defaults":{"llm":{"model":"model-b"}},
    "model_fallback":{"from":"model-a","to":"model-c"},
    "attached_nodes":["dev1"],
    "plan":{"title":"Queue","revision":3,"steps":[
      {"id":"1","text":"Find the cap","status":"completed"},
      {"id":"2","text":"Ship it","status":"in_progress","note":""}]},
    "goal":{"objective":"No spin","done_when":"tests pass","phase":"active","revision":1},
    "pending_elicitations":[],"child_pending_elicitations":[],
    "pending_compaction":null,"compact_keys":{},
    "elements":[],"element_sends":[],"input_keys":{}}}}
```

`access` is one of `none`, `read`, `write`, `owner`. Absence, or a word this
build can't name, reads as unknown, and unknown is not read-only — the server
stays the enforcer of every write, and the client would rather offer a
composer that gets refused than hide one that would have worked. Halt is the
exception: it needs owner access and the capability both.

The snapshot replaces rather than merges. A key that stopped being sent means
the fact went away, which is how a resumed thread loses its brake. The brakes:

- `halted` is the session's own journal-folded flag, skipped when false.
- `halted_by` is `{by, reason}` and is a separate fact: halt containment over
  the ancestor chain. A descendant arrives as `halted:false` with a
  `halted_by`, and `by` names the session to resume, never a person.
- `frozen` is `{by, reason}`, and its presence alone freezes. An empty object
  still brakes the composer, because treating a malformed freeze as unfrozen
  would let a person send a message nothing will answer. Only absence, or an
  explicit null, means not frozen.
- `channel_replies_paused` exists only here. The catalog can't know it, so a
  thread has to be opened before the client can mark it.

Tokens: `context.budget` is the denominator, because the budget is what
triggers compaction and the window is trivia beside that. `occupancy.stale`
accepts a boolean or 0/1. Every other count is additive and absent stays
"the server didn't say" rather than zero, so send what you have and omit what
you don't. Nothing here should be estimated; the client labels the
compaction figures as estimates because you named them that way.

Model state comes from three places. `options.llm` is the session's own pin,
`option_defaults.llm.model` is what an unset pin falls to, and
`model_fallback` says a different model is serving right now. `harness` is
read-only for the session's life. `autocompact_pct` outside 25–90 is ignored
rather than clamped.

Plan steps take `pending`, `in_progress`, `completed`, `cancelled`, with
`text` (or `step`) and an optional `note`; a plan with no steps isn't a plan.
Goal phases are `active`, `paused`, `blocked`, `completed`, `cleared`. An
unknown word in either keeps the row and loses only the label.

The rest of the snapshot — pending asks, pending compaction and its
idempotency keys, element seeds and sends, input keys — is covered with the
features that read it.

### 7.2 `page`

```json
→ {"sub":1,"payload":{"cmd":"page","before":18446744073709551615,"limit":40}}
← {"sub":1,"msg":{"type":"page","done":false,"frames":[
  {"seq":773,"created_at_unix_ms":1797730000000,"event":{"type":"user_input","text":"…"}},
  {"seq":812,"created_at_unix_ms":1797730200000,"event":{"type":"run_finished","run":7,
     "outcome":{"outcome":"completed"}}}]}}
```

Pages walk backward. The client starts at `before = 2^64 - 1`, so your
server has to accept that as "from the end" rather than overflowing into a
negative. Each page is oldest-first within itself, `before` is exclusive, and
the next page ends where this one began. `done` says there's nothing older,
and only `done` says it: an absent key reads as false, and an empty `frames`
array ends the walk without changing that answer. Send `done` either way.

Limits: a window request asks for the window, capped at 500 frames, in a
single page. "Load older" asks for everything in pages of 500, up to 20 pages,
and the client still reports that more exists when it stops early. Note that
the limit counts journal frames, not drawn rows — a window of 40 frames may
draw far fewer rows once bookkeeping is folded away, and a dormant session's
window may draw none. That's expected and not something to compensate for
server-side: the pane pages backward on its own when the tail is empty and
`done` says history stands behind it.

An error frame answering `page` is a refusal, even when `hello` already
carried the session snapshot. The client keeps any copy it holds, names the
failure in a banner and offers Retry; it won't present that copy's missing
rows as a conversation that hasn't started.

The client splices pages into one continuous history before folding, so a
tool result can find an intent from an earlier page. It can't find one that
was never fetched: a result whose intent is off-page is dropped quietly.

### 7.3 Resume

When the client already holds a transcript through some seq, it pages
backward from the end until a page's oldest seq reaches or passes what it
holds, up to 200 pages. The reply overlaps the held rows on purpose, since a
result has to find its intent, and the client reconciles rather than
installing. If a page fails partway through a resume, the client keeps the
pages it got and reports that older history is missing; a failure on the
first page, or on any page of a plain window fetch, fails the whole read.

This means resume needs no server support beyond honest paging. It also
means a long absence costs a walk, and a server that wants to help should
make `page` fast rather than inventing a delta verb the client won't call.

## 8. History events the client draws or folds

Each frame is `{"seq":N,"created_at_unix_ms":M,"event":{"type":"…",…}}`. The
row's id is the seq as a string, which is what lets a later refetch refresh a
row in place instead of appending a copy.

| Tag | Fields read | What it becomes |
|---|---|---|
| `user_input` | `text`, `files:[{file_id,name,media_type}]`, `origin`, `source:{kind,task}`, `idempotency_key` | A user message with its attachments. `origin:"delivery"` makes it a delivery row instead, labelled from `source.kind`. Empty text with no files draws nothing |
| `block` | `block:{kind,text}`, `index`, `run`, `call` | `kind:"text"` is assistant speech, `kind:"thinking"` is reasoning behind a disclosure. `tool_use` is dropped, since `tool_intent` makes the same call for real |
| `tool_intent` | `tool`, `input` (a JSON string), `call_id`, `background`, `task:{mode,timeout_ms,check_ms}` | A tool row, headlined from the argument that is the call |
| `tool_result` | `intent` (a seq), `outcome:{outcome,content:{text}}` | Folded into the intent's row. `outcome:"success"` completes it and `"error"` fails it. A word this build predates settles the row without calling it a failure |
| `tool_node_selected` | `intent`, `node_id` | The node the call ran on, folded into the row |
| `task_detached` | `task` (a seq) | Marks that tool row as background work |
| `skill_invoked` | `name`, `source` | One line. The skill body is prompt material and isn't read |
| `child_spawn_intended` | `child`, `prompt` | A sub-agent row, running |
| `child_spawned` | `child`, `title` | Replaces the id on that row with the child's real title; stands alone if the intent was off-page |
| `child_spawn_settled` | `intent`, `outcome:{outcome}` | Settles the sub-agent row |
| `node_attached`, `node_detached`, `node_granted`, `node_released`, `node_reserved` | `node_id` | A node row naming the verb |
| `subscription_delivered` | `key:{kind}`, `body` | A delivery row: a child settling, a timer, a peer speaking |
| `message_enqueued` / `message_delivered` | `to`, `body` / `intent`, `outcome:{outcome}` | An outbound delivery and its settlement |
| `notice` | `kind`, `message` | A platform notice, loudness decided by kind |
| `status_reported` | `state`, `headline` | The agent's own status testimony |
| `plan_updated` | `plan`, `explanation` | One line: title, progress, current step |
| `goal_updated` | `goal` | One line: phase and objective |
| `artifact_created`, `artifact_version_added` | `title`, `lineage:{artifact_id}`, `version:{version_id,source:{payload:{files:[…]}}}` | Remembered, not drawn. Section 12.1 |
| `artifact_shown` / `artifact_hidden` | `audience`, `artifact_id`, `version_id` | An artifact row, or that row hidden. Only `audience:"to_client"` counts |
| `run_started` | — | Opens a run for the accounting below |
| `tool_run_requested` | `calls:[{tool}]` | How many calls the model declared |
| `run_finished` | `run`, `outcome:{outcome}` | The run's outcome, riding on the last row that can carry it |
| `compacted` | `summary` | A divider with the summary behind a disclosure. An empty summary still draws |
| `fork_boundary` | — | A quiet forked-from divider where the frame stands. This contract documents no payload field for the tag, so the client reads none: no source title or id can reach the transcript or an export |
| `element_emitted` | `element:{…}` | A card. Section 12.2 |

A few of those carry more contract than the table shows.

**Tool input is a JSON string**, not an object: `"input":"{\"command\":\"ls -l\"}"`.
The client parses it to find the argument that is the call, and keeps the raw
string only for edits and writes, which feed the files-changed panel.
`call_id` in the form `tool_run:<run>:…` is how the client counts dispatched
calls against declared ones, so a run where the model declared three calls
and one ran says so instead of looking complete.

**Run outcomes are free strings.** An outcome this build predates prints as
itself rather than as "unknown". Absence reads as `completed`.

**Notice kinds** the client has rulings for: `refusal`, `model_retry`,
`skill_digest_mismatch`, `skill_load_failed`, `no_reply`,
`approval_timeouts_parked`, `media_withheld`, `components`, `budget_breached`,
`conversation_lost`, `ancestor_halted`, `mcp_roster_updated`,
`memory_not_loaded`, `settings_switch`, `plugin_hook`,
`delivery_failures_parked`, `directory_context_unavailable`. An unknown kind
draws as a generic platform notice, one row, never dropped. Adding a kind is
cheap; getting it the right loudness takes a client change.

**Delivery labels** come from `source.kind`: `goal_drive`, `task`,
`task_check`, `hook`, `delivery`, `task_cancel_notice`, `handoff`,
`hook_delay_notice`. Anything else draws unlabelled, with its body intact.
The important part is `origin:"delivery"` itself, because a delivery that
reads as the person talking is a lie about who said what.

Section 16.4 has the complete tag vocabulary, including the tags that draw
nothing.

## 9. Sending, streaming, steering, stopping

### 9.1 Create

```json
→ {"sub":0,"payload":{"cmd":"create","title":"Fix the retry cap",
     "node":{"existing":{"node_id":"dev1"}},
     "options":{"llm":{"model":"model-a","effort":"high","autocompact_pct":70},
                "control":{"may_add":["sensitive"]}},
     "auth":{…}}}
← {"sub":0,"msg":{"type":"created","session":{"session_id":"s_9"}}}
```

Omission carries the meaning here, so don't require these keys:

- No `title` means nobody named the thread and automatic naming is on. That
  omission is what licenses your server to name it. A typed name always wins,
  and with automatic naming off the client sends the prompt's first line.
- No `options` means no launch tuning. Inside it, an empty knob is omitted
  rather than sent as `""` or null, because absent means the outer layers —
  the person's server-side preference, then the harness default — apply.
- `autocompact_pct` appears only when it's inside 25–90.
- `options.control` appears only when asked for. `{"may_add":["sensitive"]}`
  reserves the transition so the agent may ask later, with a person still
  approving. `{"initial_modes":["sensitive"],"may_add":[]}` is born
  sensitive, so the first message already runs under that policy. An omitted
  key and an empty `may_add` both leave a standard session with no switch
  later, which means transition authority really is fixed at birth.

Create is two legs. The client creates, attaches the named node if there was
one, then posts the first message over HTTP (section 9.4) even when it has no
attachments. Each leg can fail separately and the client says which, so a
create that succeeded followed by a refused message has to be representable:
return the session id, and refuse the message on its own terms.

Fork answers with the same `created` shape (section 11.4).

### 9.2 Input over the socket

Text with no attachments goes over the attached subscription:

```json
→ {"sub":1,"payload":{"cmd":"input","text":"keep going","apply":"after_tool_round",
                      "idempotency_key":"hanabi-1797730200000000000-3"}}
```

`apply` is `after_tool_round` for an ordinary send and `interrupt` for a
steer. There's no acknowledgement to send. The durable `user_input` frame is
the acknowledgement, and the reply then arrives as live frames until
`run_finished`.

The idempotency key appears only when the hello advertised
`input_idempotency`. Without that token the client leaves the key off
entirely, since a server that doesn't know the field might refuse the whole
command. When you do advertise it, the promise is the usual one: the same key
on the same session journals one input, however many times it arrives, and
the key has to be echoed on the durable `user_input` event as
`idempotency_key`. Keys are minted once per gesture and reused across retries
of that gesture, including retries that survive a relaunch through the
outbox. Your snapshot's `state.input_keys` — an object whose keys are the
keys already journaled — is how a send that landed while the client was away
settles without a new frame.

### 9.3 Streaming a turn

The client reads frames until `run_finished`, an ask is raised, an error
arrives, or 120 seconds pass in silence.

```json
{"sub":1,"msg":{"type":"frame","frame":"durable","seq":813,
  "event":{"type":"model_call_started","call":128}}}
{"sub":1,"msg":{"type":"frame","frame":"delta","event":{"type":"block_delta","index":0,
  "delta":{"delta":"start","kind":{"kind":"thinking"}}}}}
{"sub":1,"msg":{"type":"frame","frame":"delta","event":{"type":"block_delta","index":0,
  "delta":{"delta":"append","text":"the cap is"}}}}
{"sub":1,"msg":{"type":"frame","frame":"delta","event":{"type":"block_delta","index":1,
  "delta":{"delta":"start","kind":{"kind":"text"}}}}}
{"sub":1,"msg":{"type":"frame","frame":"delta","event":{"type":"block_delta","index":1,
  "delta":{"delta":"append","text":"Fixed."}}}}
{"sub":1,"msg":{"type":"frame","frame":"durable","seq":820,
  "event":{"type":"block","index":1,"block":{"kind":"text","text":"Fixed."}}}}
{"sub":1,"msg":{"type":"frame","frame":"durable","seq":821,
  "event":{"type":"run_finished","run":7,"outcome":{"outcome":"completed"}}}}
```

Block indices are per model call and restart at zero, so `model_call_started`
has to precede the deltas it scopes; the client clears its index map there,
and a stale map would attribute the next call's reply to the last call's
reasoning. A `start` delta names the block kind, and appends inherit it. An
append for an index the client never saw start counts as text. Appends to
`tool_use` and `redacted_thinking` blocks are swallowed, since a tool's
arguments arriving a few characters at a time belong to the tool row that
`tool_intent` builds.

The durable `block` that settles a streamed block carries the accumulated
text. Send it whole: the client diffs it against what it already emitted, so
the settled copy doesn't print twice, and a client that attached mid-turn
gets the lot from that one frame. A payload that isn't an extension of what
came before reads as a new block rather than a rewind.

Other frames the turn reader acts on:

| Event | Effect |
|---|---|
| `tool_intent` | The tool affordance, labelled with `tool` |
| `session_renamed` | `title` renames the thread live |
| `model_call_fallback` | `to` is the model now answering |
| `options_changed` | The session's model pin changed; empty means no pin |
| `compaction_started`, `compact_requested`, `compact_applied`, `compacted` | Section 11.5 |
| `elicitation_requested` | A question. The turn reader stops here |
| `elicitation_resolved`, `child_elicitation_update`, `child_elicitation_notice` | Asks re-folded |
| `session_halted`, `session_resumed` | Durable and past the boundary: the brake changes live |
| `control_mode_changed` | Durable and past the boundary: `to` is the complete new set |

Everything else is ignored during a turn, including tags the client has never
seen. Live growth is therefore safe in a way history growth isn't quite.

One behaviour is worth knowing before you design turn lifetimes: an ask ends
the client's turn reader. The answer goes over a fresh attach, and the
transcript catches up by refetch. Don't expect the original connection to be
there when the agent resumes.

### 9.4 Attachments, up

A message with files — and every create's first message — goes over HTTP to
the socket host, because base64 doesn't belong in a WebSocket text frame
that's also carrying a turn.

```http
POST /sessions/s_9/messages
x-hanabi-credential: …
x-hanabi-app-id: <the same digits the dial carried>
Content-Type: application/json

{"messages":[{"text":"see attached","apply":"after_tool_round","attachments":[
  {"media_type":"image/png","name":"chart.png","data":"iVBORw0KGgo…"}]}]}
→ 202 {"input_ids":[4711]}
```

The credential rides in the configured credential header here rather than in the
body. The client sends exactly one message in the array and expects exactly
one unsigned, non-zero input id back; anything else is an unknown outcome,
not a success. Status 202 is the only success. A 401 drops the credential and
retries once with a fresh one.

Limits the client enforces before sending, which your server should match or
exceed: five files, 7 MiB each, 10 MiB for the whole encoded request, and a
media-type list of PNG, JPEG, GIF, WebP, PDF, Markdown, and plain text,
decided by extension. A file that can't be read at send time doesn't hold the
message — its words still go, with a line naming the file and where it was —
while a file over the cap is still a refusal, since that one is readable and
sending it would be wrong rather than impossible.

This route carries no idempotency key today, and the client compensates by
never auto-retrying a message whose attachment delivery has started. If the
connection dies mid-upload, the person gets "check the transcript before
retrying" instead of a silent duplicate. Keep that in mind before you make
the route slow.

### 9.5 Attachments, down

There isn't a download route. A durable `user_input` carries
`files:[{file_id,name,media_type}]`, and the client draws the attachment from
that metadata plus any local copy it still holds. A file without a `file_id`
is skipped, so always send one. Markdown images in message text follow the
same honesty rule: a local path renders, and anything else becomes a chip
naming the picture with a button to where it can be seen. An app-relative
`/api/…` address resolves against the web companion's origin, which is the
one place your server can usefully serve attachment bytes today.

### 9.6 Steering and stopping

Steering is `input` with `apply:"interrupt"`; there's no separate verb on
this transport. Stopping is the bare form:

```json
→ {"sub":1,"payload":{"cmd":"interrupt"}}
```

No text, no acknowledgement, and the client returns as soon as the frame is
sent. The run's end arrives as `run_finished` on whatever subscription is
reading, or shows up on the next refetch. An interrupt for a session that
isn't running should be harmless.

## 10. Questions and approvals

Pending asks live in the attach snapshot, because a question that only
existed as a live frame would be lost by every client that wasn't connected
when it was asked.

```json
"pending_elicitations":[
  {"elicitation":814,"tool":"ask","kind":"form","message":"How should the cap behave?",
   "timeout_ms":900000,"deadline_unix_ms":1797731100000,
   "requested_schema":"{\"properties\":{\"cap\":{\"title\":\"Cap\",\"type\":\"string\",\"oneOf\":[{\"const\":\"hard\",\"title\":\"hard — drop\"},{\"const\":\"soft\",\"title\":\"soft\"}]},\"cap_other\":{\"title\":\"Other\",\"type\":\"string\"}}}",
   "file_keys":[],"file_limits":{"max_b64_bytes":7000000,"accepted_media_types":["image/png"]}},
  {"elicitation":815,"tool":"bash","kind":"approval","message":"Run this?",
   "input":"{\"command\":\"rm -rf build\"}","timeout_ms":300000}],
"child_pending_elicitations":[
  {"session":"s_2","elicitation":{"elicitation":91,"tool":"ask","message":"…",
                                   "requested_schema":"{…}"}}]
```

`elicitation` is the seq of the request, and it's the identity everything
else uses. `kind:"approval"` makes an approval card with the tool's `input`
shown, capped at 4,000 characters for display; anything else is a form.
`deadline_unix_ms` wins when present, and otherwise the client derives it
from the frame's stamp plus `timeout_ms`.

`requested_schema` is a JSON string holding a JSON Schema object, and the
client reads `properties` in natural key order:

- `oneOf` or `anyOf` entries with a string `const` become options, labelled by
  `title`. A title of the form `value — detail` splits into label and detail.
- `enum` with optional `enumNames` does the same job.
- `"type":"array"`, or options under `items`, makes the control multi-select.
- `boolean` becomes Yes/No. `integer` and `number` stay text fields whose
  answers are typed on the way out, and an answer that doesn't parse as its
  type is dropped rather than sent as a string.
- A text property named `<key>_other` beside a choice property `<key>` folds
  into that question as its free-text escape.
- A text property listed in `file_keys` becomes a file question.

A schema that's present but yields no questions draws as unreadable rather
than as an empty form. A child's ask arrives without its file keys, so the
client attaches to the child to learn them — at most four probes at once,
with failures remembered for 30 seconds — and a child's file question still
can't be answered from the parent.

Answering:

```json
→ {"sub":1,"payload":{"cmd":"resolve_elicitation","elicitation":814,"action":"accept",
     "content":{"cap":"hard"}}}
→ {"sub":1,"payload":{"cmd":"resolve_elicitation","elicitation":91,"action":"decline",
     "session":"s_2"}}
```

`action` is `accept`, `decline`, or `cancel`. Content rides only on a form
accept, and only when there's some; an approval accept carries none, and the
client refuses an empty form accept before sending. Multi-select values are
sorted. The escaped content is capped at 256 KiB. File answers don't go in
`content` at all:

```json
{"cmd":"resolve_elicitation","elicitation":814,"action":"accept",
 "files":[{"key":"screenshot","file":{"media_type":"image/png","file_id":"f_1","name":"a.png"}}],
 "file_bytes":[{"file_id":"f_1","data":"iVBORw0KGgo…"}]}
```

The file id is client-minted, the server stages the bytes and folds key to
file itself, and both arrays are omitted when there's no file answer. A file
question is answerable only when the entry named `file_limits` with a
positive `max_b64_bytes`; an empty `accepted_media_types` means any.

Before sending, the client re-attaches and checks the ask is still pending,
so a question somebody else answered gets "this question is no longer
pending" rather than a wasted resolve. Settlement is the durable
`elicitation_resolved` event — `{elicitation, action, by:{by}}` — and `by`
matters: empty or `"user"` counts as this client, and anything else means the
server settled it first, through a timeout say, which the person is told.
A child's settlement is a `child_elicitation_update` (or `_notice`) for that
session and seq with no `pending` object. Those child updates carry a `cause`
sequence, and the client drops one whose cause it has already passed, so
out-of-order delivery can't resurrect an answered question. An update with no
integer `cause` is ignored entirely.

If nothing settles before the deadline, the client re-reads the snapshot
before deciding what to say. It won't claim success it didn't see.

## 11. Session verbs

Every verb here follows one pattern: dial, attach, check the hello, send one
command, wait for the durable echo past the boundary. The echo is the
acknowledgement, and the client displays what the server echoed rather than
what it asked for. A server that normalizes a title or refuses half a patch
therefore gets its own answer shown, which is the point.

### 11.1 Rename

```json
→ {"sub":1,"payload":{"cmd":"rename","title":"Retry cap, fixed"}}
← {"sub":1,"msg":{"type":"frame","frame":"durable","seq":830,
     "event":{"type":"session_renamed","title":"Retry cap, fixed"}}}
```

Gated on `rename_v1`, in the permissive direction: a capability list that
exists and omits the token blocks the verb, while no list at all doesn't.
Section 16.1 explains the two readings.

### 11.2 Model menu and session options

```json
→ {"sub":0,"payload":{"cmd":"models","auth":{…}}}
← {"sub":0,"msg":{"type":"models","harnesses":[
  {"harness":"native","models":[
    {"model_key":"model-a","friendly_name":"Model A","default":true,
     "effort":{"default":"high","supported":["low","medium","high","max"]}}]}]}}
```

The menu is the authoritative advertisement of what each harness serves this
caller, with efforts weakest first. Entries without a `model_key` are
skipped, and a missing friendly name falls back to the key. The client caches
the snapshot and refreshes one older than two hours on the next open. A
backend that can't answer gets the catalog the client already knows, with the
fact that the server wasn't asked — never an empty list presented as an
answer.

Changing a session's tuning is a merge patch per knob:

```json
→ {"sub":1,"payload":{"cmd":"patch_session_options",
     "patch":{"llm":{"model":"model-c","effort":null}}}}
← {"sub":1,"msg":{"type":"frame","frame":"durable","seq":831,
     "event":{"type":"options_changed","options":{"llm":{"model":"model-c","autocompact_pct":70}}}}}
```

An untouched knob is absent, a knob to unset is `null`, and a value sets it.
`autocompact_pct` is the third knob. The echo has to carry the session
layer's complete merged options, not the delta, because the client replaces
what it holds and checks a postcondition against it: every touched knob must
read as asked, while untouched knobs aren't constrained. A concurrent change
that doesn't satisfy the patch is skipped rather than mistaken for the echo.
Accepted regardless of run state, applying at the next boundary, is what the
client assumes; a typed `error` is the refusal, and its message is shown, so
name the problem — unknown effort, a model this harness doesn't serve, a
concurrent change that won.

### 11.3 Nodes

```json
→ {"sub":0,"payload":{"cmd":"nodes","auth":{…}}}
← {"sub":0,"msg":{"type":"nodes","nodes":[
  {"node_id":"dev1","attributes":{"os":"macos","host_class":"laptop"},
   "last_seen_unix_ms":1797730200000}]}}

→ {"sub":1,"payload":{"cmd":"attach_node","node_id":"dev1"}}
← {"sub":1,"msg":{"type":"frame","frame":"durable","seq":832,
     "event":{"type":"node_attached","node_id":"dev1"}}}
```

The roster is the caller's own worker nodes, sorted client-side by last seen.
Attaching a node that's already attached succeeds from the snapshot without
sending anything, and either `node_attached` or `node_reserved` for that id
settles the command.

### 11.4 Fork

```json
→ {"sub":0,"payload":{"cmd":"fork","source_session_id":"s_1","auth":{…}}}
→ {"sub":0,"payload":{"cmd":"fork_with_prompt","source_session_id":"s_1",
     "prompt":"what if we cap it lower?","title":"Lower cap","auth":{…}}}
← {"sub":0,"msg":{"type":"created","session":{"session_id":"s_10"}}}
```

Plain fork copies the session. Fork-with-prompt needs `fork_with_prompt_v1`
on the source session's hello, read strictly — the client attaches to the
source first to check, and no list means no. A fork carrying attachments goes
the long way round: plain fork, then the message over HTTP, since the prompt
verb has nowhere to put files. Both get 60 seconds.

### 11.5 Compaction

```json
→ {"sub":1,"payload":{"cmd":"compact","apply":"after_tool_round",
     "instructions":"keep the file list","idempotency_key":"hanabi-…-7"}}
```

`apply` and `instructions` are omitted when empty; the boundaries the client
knows are `after_tool_round`, `end_of_turn`, and `now`. The idempotency key
is always there, minted once per gesture and reused for retries of that
gesture, because a retry landing after the compaction ran would otherwise
queue a second one for one click.

This verb has no direct acknowledgement, and the client is built around that.
It listens for two seconds: a typed `error` is a refusal, silence on an open
socket is "sent", and a socket that closed is unknown. The receipts come
later, on whatever subscription is reading:

```json
{"type":"frame","frame":"durable","seq":840,"event":{"type":"compact_requested",
  "apply":"after_tool_round","idempotency_key":"hanabi-…-7"}}
{"type":"frame","frame":"value","key":{"Compaction":{"run":3}},
 "event":{"type":"compaction_started","started_at_unix_ms":1797730210000,"usage":{"output":9900}}}
{"type":"frame","frame":"durable","seq":845,"event":{"type":"compact_applied","request":840}}
{"type":"frame","frame":"durable","seq":846,"event":{"type":"compacted","summary":"…"}}
```

`compaction_started` is re-staged as the summarizer reports usage, with the
anchor on every re-stage and the usage only once it exists; the client shows
each part only when the wire has it. A cancelled or failed round retracts its
partial, and that retract is the only word it ever says.

The snapshot carries the rest. `pending_compaction` is
`{apply, has_instructions, request}` or null — at most one, since a fresh
request replaces the slot rather than queueing behind it — and it has to be
there so a late-attaching client renders the owed compaction without
replaying the journal. `compact_keys` maps every key a compaction already
carried to the seq of its `compact_requested`, and keys persist after the
slot is consumed, because a keyed retry whose original was journaled before
this attach is deduplicated server-side with no frame at all.

### 11.6 Halt and resume

```json
→ {"sub":1,"payload":{"cmd":"halt"}}
→ {"sub":1,"payload":{"cmd":"halt","subtree":true}}
→ {"sub":1,"payload":{"cmd":"resume"}}
← {"sub":1,"msg":{"type":"frame","frame":"durable","seq":850,
     "event":{"type":"session_halted","reason":""}}}
```

`halt_v1` is read strictly, and its presence doubles as permission: advertise
it only when this connection may actually halt this session. The client reads
the snapshot first and sends nothing when the intent already holds, which
makes halt idempotent from its side even if yours isn't. A session contained
by an ancestor's halt can't be resumed from here, and the client says which
session to resume instead.

An echo has to be durable and past the boundary. Silence is unconfirmed, not
failed, and the client won't issue another halt intent until a fresh attach
tells it where things stand. That serializer is worth respecting: if your
server is slow to journal a halt, the person sees an unconfirmed state rather
than a queue of competing commands.

### 11.7 Archive and moving between groups

```json
→ {"sub":1,"payload":{"cmd":"set_archived","archived":true}}
← {"sub":1,"msg":{"type":"archive_result","archived_at_unix_ms":1797730300000}}

→ {"sub":1,"payload":{"cmd":"refile","container":{"namespace":"group_space","id":"12345"}}}
→ {"sub":1,"payload":{"cmd":"refile"}}
← {"sub":1,"msg":{"type":"frame","frame":"durable","seq":860,
     "event":{"type":"container_changed","container":{"namespace":"group_space","id":"12345"}}}}
```

Archive is the one verb with a correlated reply rather than a journal echo:
`archive_result`, where a numeric `archived_at_unix_ms` means archived and its
absence means not. Gated on `archive_v1`, permissively. This is the session's
own archive state, the same stamp the catalog row carries, and it's separate
from the per-viewer inbox archive in section 12.5.

Moving a thread leaves `container` out entirely to mean "out of every group".
The container namespace is `group_space` in this contract; a deployment
that spells it differently names its own in `wire_names`, and the client
translates the command on the way out and the echo on the way in. The client waits for a durable `container_changed` past the
boundary whose container matches the whole reference, because a concurrent
move from the web journals a different filing on the same subscription and
mustn't settle this one. Owner only, enforced server-side; `refile_v1` is
permissive, and the client also checks `access` when the hello carried it.

Both verbs are offered only when the web companion is configured, even though
they travel over the socket. That's a client-side gate you should know about
before you wonder why Archive doesn't appear.

## 12. Artifacts, element cards, and the web companion

### 12.1 Artifacts

An artifact becomes known through `artifact_created` or
`artifact_version_added`, and becomes visible through `artifact_shown`:

```json
{"seq":700,"event":{"type":"artifact_created","title":"Retry chart",
  "lineage":{"artifact_id":"a_1"},
  "version":{"version_id":"v2","source":{"payload":{"files":[
    {"path":"chart.png","mime":"image/png","bytes_len":81234}]}}}}}
{"seq":701,"event":{"type":"artifact_shown","audience":"to_client",
  "artifact_id":"a_1","version_id":"v2"}}
{"seq":702,"event":{"type":"artifact_hidden","audience":"to_client","artifact_id":"a_1"}}
```

`artifacts.artifact_registered` draws nothing. Registration is the
store's bookkeeping and carries no audience, so it can't say whether this
reader was shown anything; `artifact_shown` remains the one event that
puts a row in the transcript, and a registration that never gets shown
leaves no trace here.

Only the first file of a version is read for its path, media type, and size,
though the count is kept. A shown artifact the client never saw created —
because the creation was off-page — still draws, titled by its file or its id,
and fetches on demand. Hiding applies to rows shown at or before that seq.

Bytes come over HTTP from the socket host:

```http
GET /artifacts/a_1/content?session=s_1&version=v2&path=chart.png
x-hanabi-credential: …
→ 200, Content-Type: image/png, Content-Disposition: attachment; filename="chart.png"
```

`version` and `path` appear only when the reference has them. The client
caps the body at 32 MiB, checking `Content-Length` first and then counting as
it reads, and it sniffs the bytes when the media type is missing or generic.
A 401 drops the credential and retries once; a 403 is an answer about the
artifact and isn't retried. Images, playable audio, CSV and TSV, and archives
preview in the app; anything else says why it can't be shown here. Authorize
this route against the session in the query, since that's the claim the
client is making.

### 12.2 Element cards

A card is a durable `element_emitted` event, and the same facts seed the
attach snapshot's `state.elements`, each entry there carrying an extra
`anchor_seq` that says where the card stands in the transcript.

```json
{"seq":710,"event":{"type":"element_emitted","element":{
  "instance":"card-1","revision":2,"placement":"inline","element":"std/Card",
  "title":"Queue","run":7,
  "projection":"Queue: 3 waiting, 1 running.",
  "artifact":{"artifact_id":"a_1","version_id":"v2"},
  "tree":{"t":"std/Card","i":"card-1","p":{"title":"Queue"},"c":[
    {"t":"std/Text","c":["3 waiting"],"o":"3 waiting"},
    {"t":"std/Actions","a":true,"c":[
      {"t":"std/Text","c":["Drain"]}]}],
   "b":{"drain":{"i":"card-1","e":"drain","p":{"id":"drain"}}}}}}}
```

A card needs a non-empty `instance`, a `revision` of at least 1, and a
`placement`; `revision` and `run` must be unsigned integers, and `element`
must be a string. It also needs a `projection` or a `tree` — with neither
there's nothing to draw and the client shows an unsupported row instead of
vanishing the card. Revisions for one instance only move forward: a newer
revision replaces the row in place, an older or equal one is ignored, and a
lower anchor can reposition a card the client first met through the snapshot.
The projection is truncated at 16 KiB on a UTF-8 boundary.

The tree is the annotated form, and the annotations are what let a client that
doesn't know a kind still draw something honest:

| Key | Meaning |
|---|---|
| `t` | Registry key, at most 128 bytes. Required |
| `i` | The node's own instance id, when the agent named it |
| `p` | Validated props |
| `c` | Children: strings for text, objects for nodes |
| `o` | The server's own text for this node, capped at 16 KiB |
| `l` | A filled layout standing in for this node |
| `a` | This node is a control and can send an event |
| `lp` | The layout leaves out an action |
| `b` | On a button row inside a layout, the event each button sends, keyed by button id: `{i, e, p}` |

Bounds: 1 MiB of tree JSON, depth 24, 4,000 nodes. A tree past the byte cap
stays off the row and the projection draws instead. One bad child never sinks
a card — it stays in the tree marked unreadable, and the ladder counts it as
fallen text.

The ladder itself is the contract worth internalizing. For each node the
client asks whether it can draw the kind natively, props and all; if not,
whether the server filled a layout; if not, it shows the node's own text and
its children still climb. A card Hanabi has never heard of keeps the table and
the buttons inside it, and any piece that fell ends the card with one door to
the web. So filling `l` and `o` at emit time buys you forward compatibility
for every kind you add later, and skipping them is what makes new kinds look
broken in old clients.

Kinds drawn natively today are the `std/` family minus the editors:
`Actions`, `Ask`, `AvatarGroup`, `Badge`, `Breadcrumbs`, `Callout`, `Card`,
`Chart`, `ClickableCard`, `Code`, `Collapsible`, `Confirm`, `Diff`, `Divider`,
`EmptyState`, `Facts`, `Grid`, `Heading`, `Icon`, `ItemList`, `Kbd`,
`KeyValue`, `Link`, `List`, `Markdown`, `Person`, `Progress`, `Query`,
`Quote`, `Section`, `Select`, `Skeleton`, `Sources`, `Spinner`, `Stack`,
`Stat`, `StatusDot`, `Steps`, `Table`, `Tabs`, `Text`, `Timer`, `Switch`,
`Toggle`, `Tokens`, `Toolbar`. Individual props can still except a node out of
native drawing and into its layout. A deployment's own card kinds exist too
and aren't listed here.

Links inside cards are restricted, since the tree is agent output: an https
address, a path on the web companion, or a `?dock=` address on the session's
own page. Plain http, `javascript:`, `data:`, protocol-relative hosts, and
backslash spellings all stay unpressable.

### 12.3 Presses back to the agent

A press is an ordinary input with no text, carrying the event in its metadata:

```json
→ {"sub":1,"payload":{"cmd":"input","text":"","apply":"after_tool_round",
     "idempotency_key":"hanabi-…-11",
     "metadata":{"element_event":{"instance":"card-1","event":"drain",
       "payload":{"id":"drain"},"revision_seen":2,"via":"hanabi"}}}}}
```

The hello must advertise `elements_v1`, read strictly. The payload is capped
at 15 KiB client-side, a kilobyte under what the client believes the server's
cap is, so that refusal is immediate and local. A control takes one press per
revision and revives when the agent re-emits its card.

Settlement has three routes, because the echo names a key and a refusal
doesn't. The durable `user_input` past the boundary carrying the key settles
it directly. The snapshot's `input_keys` settles a press that landed while the
connection was away, which the client checks before sending at all. An `error`
frame refuses it, with an `element event rejected:` prefix stripped before
the person sees the reason. Twenty seconds of silence is unconfirmed, in words
that admit it may still have landed.

`state.element_sends` closes the loop across devices: entries of
`{instance, event, id}` for the viewer's own sends, so a control answered on
the web reads as sent here. The client stamps each seeded send with the
revision its card stands at now, so a re-emit revives the control instead of
the seed settling it forever.

### 12.4 Live data and the broker

A `std/Query` node reads exactly one of `declared`, `data`, or a query
document prop. Declared queries run for any reader; an agent's own definition
runs only in the owner's live session, and the renderer doesn't ask for what
it may not run. Your broker has to enforce that anyway — the client's
restraint isn't a security boundary.

```http
POST /api/elements/query
{"queryId":"queue.depth","args":{"team":"backend"}}
→ 200 {"result":{"rows":[{"id":"q1","waiting":3}]}}
→ 500 {"error":"the warehouse is down"}
```

Agent-written definitions arrive as the reserved query ids `std.data`, whose
args are the data definition itself, and `std.graphql`, whose args are
`{"document":"…","variables":{…}}`. A deployment's own live cards use their
built-in ids `app.diff`, `app.task`, `app.session`, `app.person`, and
`app.artifact`, matching the `app/Diff`-style card types.

Answers over 256 KiB are refused as too large for a card, and rows are capped
at 200. A good answer holds for the query's declared ttl — 30 seconds by
default, with some declared queries at 10 seconds or five minutes — and a
failed refresh keeps showing the last good rows. Failures never hold. A 504
earns one retry after 1.2 seconds; a 502, 503, other 5xx, or a dead connection
earns two, at 400 ms and 1.2 s. Anything else is final, with your `error`
string shown on the card.

### 12.5 The web companion's JSON routes

These routes live on the web origin, and they share an arrangement: the web
credential in a cookie, a cross-site-request header on writes, `Accept:
application/json`, and the app identity header when one is configured. The
cookie and header names default to `hanabi_credential` and
`x-hanabi-csrf`, and local configuration can replace either. Redirects aren't followed,
because a redirect here means a sign-in page and the client would rather say
so than parse HTML as JSON. Connect 5 seconds, read 20.

Support is all-or-nothing from the client's side. When the web origin isn't
configured, inbox state, folders, pins, drafts, the broker, groups, memory,
and link previews are all absent, and the app keeps what it can on this
machine and says so.

**Inbox state** is per viewer: read, archived, starred, last seen, snoozes,
labels.

```http
GET /api/inbox/state
→ 200 {"read":["s_1"],"archived":[],"starred":["s_3"],
       "lastSeenAt":{"s_1":1797730200},
       "snoozes":{"s_4":{"snoozedUntil":1797733800,"snoozedAt":1797730200}},
       "labels":{"s_1":["backend"]}}

POST /api/inbox/state   {"sessionId":"s_1","read":true}
POST /api/inbox/state   {"sessionId":"s_4","snoozedUntil":1797733800}
POST /api/inbox/state   {"sessionId":"s_4","snoozedUntil":null}
→ 200 {"ok":true,"lastSeenAt":1797730210,"snoozedAt":1797730210,"snoozedUntil":1797733800}
```

Times are seconds, and floats truncate. A snapshot has to carry at least one
of `read`, `archived`, `starred`, `lastSeenAt`, or `snoozes` to count as a
snapshot at all, which is what stops a sign-in page reading as "nothing is
read". Writes are patches naming one session and only the fields that
changed; the client sends `read` true or false, and `snoozedUntil` as a time
or an explicit null to clear. The patch type also carries `archived` and
`starred`, which this client doesn't currently send.

Echo the settled state. A snooze counts as confirmed only when `ok` is true
and both `snoozedAt` and `snoozedUntil` come back, with the until matching
what was asked; a clear is confirmed when both come back null. Anything else
is unconfirmed, and the client won't pretend the snooze travelled.

Note that there are two archives and two stars in this protocol, and mixing
them up is the easiest mistake available. The session's own archive is
section 11.7. The sidebar pin is the overlay row below. The inbox's
`archived` and `starred` are the inbox's own marks.

**Folders and the session overlay:**

```http
GET    /api/session-folders       → {"folders":[{"id":"f1","name":"Backend","position":0}]}
GET    /api/session-overlay       → {"overlays":[{"sessionId":"s_1","folderId":"f1","isPinned":true}]}
POST   /api/session-folders       {"name":"Backend"} → {"folder":{"id":"f1","name":"Backend","position":0}}
PATCH  /api/session-folders/f1    {"name":"Platform"}
DELETE /api/session-folders/f1
POST   /api/session-overlay       {"sessionId":"s_1","folderId":"f1"}
POST   /api/session-overlay       {"sessionId":"s_1","folderId":null}
POST   /api/session-overlay       {"sessionId":"s_1","isPinned":true}
```

Names are trimmed and have to be 1–100 bytes; the client checks before
sending. Filing a thread out of every folder is an explicit null, since a
body that names nothing to update should be refused. A refusal answers
`{"error":"…"}`, and that sentence is what's shown. Folders draw in position,
then name, then id order, and a membership naming a folder that isn't in the
list is dropped, so a folder deleted between the two reads doesn't create a
section nobody can name. Folder ids go into the path verbatim.

**Pins** need both halves: membership on the overlay row, and order in synced
preferences.

```http
GET /api/user/preferences
→ {"preferences":{"pinnedSessionOrderIds":["s_3","s_1"]},
   "synced":{"pinnedSessionOrderIds":["s_3","s_1"],"autocompactPct":70}}
PUT /api/user/preferences   {"pinnedSessionOrderIds":["s_1","s_3"]}
```

PUT, not POST. The order is read from `preferences` first and then from the
raw `synced` document; a document without the key means nobody has arranged
anything, which is an empty list rather than an error. Ids are normalized the
same way on both sides — empties, duplicates, and ids over 255 bytes dropped,
capped at 256 ids and 20 KiB serialized — so what the client sends is what
reads back. Unarranged pins come first in their incoming order, arranged ones
follow in list order, and anything the cap couldn't hold keeps its place at
the end rather than being silently unpinned.

Two absence rules carry the whole feature. A row saying `isPinned:false` is
the server stating a position, which is what lets an unpin elsewhere be told
apart from a pin the server was never told about — so keep overlay rows for
sessions that were once pinned. And an unread order forbids writing one,
because pushing a list that was never read would overwrite the person's web
arrangement with a guess.

`synced.autocompactPct` is read from `synced` only, never from `preferences`,
which fills in a default for a person who never chose. Auto, an absent key,
and anything outside 25–90 all read as never set. The client carries that
boundary into new threads it creates.

**Saved drafts** are a read:

```http
GET /api/inbox/drafts
→ {"drafts":[{"id":"d1","body":"Draft the launch post…","sessionId":"s_1",
               "updatedAt":"2026-12-20T01:00:00Z"}],"limit":50}
```

Rows without an id or a body are skipped. This is an import, not a sync: the
client never writes composer drafts to a server. Section 13 covers where
drafts actually live.

### 12.6 The GraphQL route, abstractly

One route serves groups, the session-to-group index, agent memory, link
previews, companion panels for referenced work, people search and photos, and
an eligibility gate for sensitive threads.

```http
POST /api/graphql
{"query_text":"query …","variables":"{\"input\":{…}}"}
→ 200 {"success":true,"result":{"data":{"<field>":{…}},"errors":[]}}
```

`variables` is a JSON string, not an object. The answer is two envelopes deep,
and a reply without `success` and `result.data` is malformed rather than
empty, with the first error message carried into the log. A 401 or 403 drops
the web credential and retries once with a fresh one when it differs.

What each surface needs, without the documents:

- **Groups.** The viewer's groups in one round trip, archived ones excluded
  server-side: id, name, emoji, type, whether the viewer pinned it, the
  viewer's rank, visibility, sensitivity, whether the viewer may administer
  it, and their role. Named agents come back in the same list and the client
  drops them. Order is pinned, then rank with nulls last, then name, then id.
- **Session-to-group index.** A paged walk of the viewer's sessions, 200 at a
  time and at most 25 pages, children included because a child inherits its
  parent's container. Positive evidence only: an unfiled session, or one in a
  group the viewer can't see, is simply absent. An unreadable page ends the
  walk, and a failure after the first page keeps what arrived.
- **Group management.** Roster, the viewer, people search, and writes for
  rename, emoji, visibility, add and remove member, role, leave, and archive.
  The client offers controls based on role and sensitivity — a sensitive
  group locks its visibility — but the server decides every write, and its
  refusal words are what the person reads.
- **Agent memory.** The viewer's personal memory files, a folder at a time:
  list with a cursor, read, and write. Writes say create-only for a new file
  and update-only with the version that was read for an edit, so a save never
  silently overwrites somebody else's change. Every answer is checked against
  what was asked — namespace, folder, key — before it's believed. Content is
  capped at 256 KiB, folder paths at 1 KiB with no empty, `.`, or `..`
  segments, and a key has no slash in it.
- **Link previews and companions.** A referenced diff, task, or issue as a
  card, with the server's freshness in seconds; no card for this viewer is a
  result, not an error. Companion panels read the same objects in more depth,
  bounded on files, comments, tags, subscribers, related rows, and prose.
- **People.** Search by name from two characters, at most six results, plus a
  small photo the client caches for a day and caps at 2 MB. "No picture" is a
  monogram, not a fault.
- **Sensitive gate.** Whether this viewer may be offered sensitive threads at
  all. The client asks once and doesn't offer the choice without a yes.

The documents use plain names, and the headers in `src/api/` carry the exact
selections: `viewer { spaces }` and `space_by_id` for groups,
`session_list_for_viewer` for the index, `people_search` and `person` for
people, `memory_namespace`, `memory`, and `memory_write` for memory,
`link_preview` for cards, `diff_query`, `diff_version`, `task`, and `project`
for companion panels, `session_from_reference` for shortcodes (`HNB` plus
digits), and `viewer { sensitive_mode { allowed } }` for the gate. People
carry a numeric `person_id` and a `handle`. A link-preview request sends only
`{"kind":"diff","id":"D1234"}` in its params; the server returns the address
to open, because the client doesn't know your tracker host. Photo answers
must be HTTPS on a public-looking host — no localhost, IP literal, or bare
name — or the client keeps the monogram.

Tracker ids elsewhere follow the same rule. `tracker_base_url` gives diff and
task ids somewhere to go, `code_base_url` does that for repository paths, and
without either one the text stays plain rather than linking to a guess.

Filing an issue is the one surface that isn't HTTP. Set `HANABI_ISSUE_CLI` to
the absolute path of a command that accepts `issue create`, `issue locate`,
`issue get`, `board join`, and `file upload`, each answering JSON on stdout
with `--output json` where the client asks for it. Boards default to
`hanabi/app` and `hanabi/backend`, replaced by `HANABI_ISSUE_NAMESPACE` and
`HANABI_ISSUE_BACKEND_NAMESPACE`; `HANABI_ISSUE_BASE_URL` only fills in an
address when `issue create` didn't return one. With no command configured,
filing says so and nothing runs. Test builds never spawn it at all.

A server without this route loses those surfaces and nothing else. Groups
don't appear, memory says the backend has none, references stay plain links.

## 13. Things no server is asked for

Several features look like they must have a wire and don't. Implementing a
route for any of these would be work nothing calls.

**Search is local.** There's no search verb in the interface and no search
path in config. The client indexes every title and preview, plus the
transcripts it holds in memory and on disk, and the panel says what it
couldn't read. Your contribution is a complete catalog with useful previews,
and honest control modes, since a refused session leaves the corpus entirely.

**Typing and presence aren't sent.** `session_typing_v1` is a capability
token this build knows the name of and reads nowhere. The composer doesn't
report keystrokes, and no other person's presence is drawn.

**Notifications come from catalog transitions.** The client compares each
thread's state against the previous refresh and reports blocked, waiting, and
finished transitions per thread. The first observation of a thread never
notifies, muted threads are dropped before the snapshot is recorded so
unmuting can't fire a stale banner, and an automation's finish isn't news
unless the person pinned it. There's no push channel, no subscription to
register, and `notify_v1` is vocabulary only. Liveness is therefore however
often the catalog refreshes, plus the 20-second ask refresh for visible
threads.

**Drafts and the outbox are local.** Composer drafts, queued prompts, and
unsent sends live in a crash-safe JSON file under the cache namespace, keyed
by session and pane. They survive a cache wipe, because reclaiming transcript
disk mustn't throw away work somebody is mid-typing. The only draft route is
the read in section 12.5.

**Most settings are local.** Theme, shortcuts, layout, tabs, mutes, and view
state never leave the machine. What travels is the small snapshot in section
3.8 on the HTTP transport, and pin order plus the compaction boundary on the
web companion. The socket backend doesn't implement the settings read or
write at all.

**Sessions can't be deleted.** `delete_v1` is another token this build names
and doesn't read, and `session_deleted` rides the silent bookkeeping lane.
That's a missing contract rather than a decision: the lane, the way the
session is named, the hello the token rides, the acknowledgement and the
refusal shape are all unrecorded, and section 11's verbs disagree with each
other on every one of those points, so none of them can be copied. A server
implementing delete for this client should answer the questions in
`docs/delete-session-contract.md` first, since a client that guesses at the
acknowledgement either keeps showing a deleted session or throws away a live
one.

**Stars, local archives, and mutes have local answers too.** A machine-local
archive override has to be able to say "not archived" about a thread the
server archived, or Unarchive could never mean anything. Expect the client to
hold opinions your server didn't give it.

## 14. Errors, refusals, and retries

### 14.1 The distinction that runs through everything

The client separates a server that said no from a transport that never
answered, and both from an outcome nobody heard. A refusal is a fact about
the thread and the list should say so. A timeout is weather. An unknown fate
is the dangerous one, because retrying it is how a person ends up with two
conversations.

On the socket, `{"type":"error","message":"…"}` is the refusal. The client
reads `message` and shows it, so write messages for a person rather than for
a log: name the session, name the problem, skip the status code. Extra keys
are ignored today, which means you can add a `code` for your own clients
without breaking this one, but don't expect Hanabi to branch on it. An error
answering a control command or an attach also drops the cached credential,
since a token the server rejects may be one the client's clock still believes
in.

List failures get one more reading. An error that looks like a credential
problem — it mentions 401, 403, credential, unauthorized, forbidden, sign-in,
or an unconfigured backend — becomes "this Mac isn't signed in", with the one
move that fixes it and no status code. Anything else keeps your words. Either
way a saved list stays on screen with a notice, rather than being replaced by
an error.

### 14.2 HTTP statuses

The generic adapter treats anything outside 2xx as a failure named by its
status. The socket's HTTP routes are more careful:

| Route | Success | Reading |
|---|---|---|
| Message upload | 202 only | 400, 401, 403, 404, 409, 413, 415, 422, 431 are rejections. Everything else, including 5xx, is unknown |
| Artifact content | 200 | 401 retries once with a fresh credential; 403 is final |
| Inbox state, overlay, preferences, folders | 200 | 401/403 drop the web credential. A redirect or HTML means signed out |
| Element broker | 200 with `result` | 504 retries once; 502/503/5xx and dead connections retry twice |
| GraphQL | 200 with the envelope | 401/403 retry once with a fresh credential |

For the upload, put the reason in `message`, or in `error`, or in
`error.message` or `error.detail`. The client looks in all four before falling
back to the status.

### 14.3 What the client retries on its own

Very little, on purpose.

- **The outbox** retries unsent prompts with exponential backoff — 2, 4, 8, 16,
  32 seconds, then a minute forever — one in flight at a time, in order within
  a thread and round-robin across threads. It never gives up and never drops
  an entry, because the entry is somebody's words. A message whose attachment
  delivery started isn't auto-retried.
- **Live events** on the HTTP transport reconnect five times.
- **The element broker** retries transient answers, as above.
- **Credentials** get exactly one fresh attempt after a 401.

Everything else waits for a person or for the next natural refresh. A create
whose fate is unknown hands the exact text and files back with a sentence
naming the doubt and no Retry button; a proven refusal gets the button,
because pressing it can't produce a second conversation. That asymmetry is
the reason your server should refuse loudly and specifically rather than
timing out: a clear no is much more useful than silence.

### 14.4 Malformed answers

Parsers are defensive throughout, because real data has nulls in it. A null
title, a missing status bag, a plan with no steps, an element with no
projection, a folder with no name — each degrades to the honest smaller thing
rather than failing the read. The exceptions are the places where guessing
would be worse than stopping: a catalog with no readable sessions, a
transcript response with no messages array, an inbox snapshot with none of
its keys, a control-mode set that can't be read, and an upload that returns no
input id.

## 15. Privacy invariants

Control modes are the load-bearing part of this contract, and a server that
gets them wrong in the permissive direction causes a client to cache content
it shouldn't have.

`control_modes` is an array of strings on the catalog row and on the attach
snapshot, and `control_mode_changed` carries the complete new set in `to`.
Three readings, and they're not interchangeable:

1. **An empty array is standard, said authoritatively.** This session may be
   cached, searched, and indexed.
2. **An absent field says this row can't know.** The client admits an
   unclassified write when it has no other evidence, which is a stated caveat
   rather than a guess — refusing those would kill the catalog on no evidence
   — but a latch stops it when evidence exists.
3. **Anything else refuses storage.** A non-empty set, whether it names
   `sensitive`, a create-only protected mode, or a mode this build has never
   heard of, and a set that arrived unreadable — not an array, or an array
   with a non-string in it. Standard is the allow list, so the list of
   refusals never has to be kept current, and a mode you invent next year is
   refused by clients that predate it. That's the behaviour you want; don't
   work around it by sending an empty set for a session that isn't standard.

A refusal isn't only a skipped write. The client erases the transcript an
older build already wrote, drops anything queued for it, drops the row from a
catalog being written because a title is content, and invalidates the search
corpus. A live `control_mode_changed` reaches storage and search before it
reaches anything else, since a switch nobody heard about is a sensitive body
in search until the next refetch.

The known-sensitive latch holds ids and nothing else, and it outlives the
attach and the launch, because the next catalog row for that id may carry no
set at all. An authoritative set that isn't sensitive releases it, since the
server has answered the question again. Absence never does, and an unreadable
set neither latches nor releases — it refuses for this launch only.

What this doesn't claim, stated plainly: drafts, the send outbox, and fetched
artifact bytes are separate stores with their own reasons to exist, and they
don't go through this admission path. The cache never holds tokens or
credentials, and it's namespaced by backend so two servers can't read each
other's data.

For your server, the obligations are short. Send `control_modes` on every
catalog row and every hello, including the empty array. Journal
`control_mode_changed` durably with the complete set. Honour
`options.control` at create, since transition authority is fixed there. And
enforce access yourself: the client fails open on an unknown `access` word,
offers controls based on role, and draws what you send it.

## 16. Versioning: capabilities and the event vocabulary

### 16.1 Capabilities, and the two ways the client reads them

Capabilities arrive in two places that the client keeps apart, because some
tokens ride the connection hello and no attach reply, and merging them would
claim an attach said something it never did. Naming a token claims only that
this build knows the token exists.

The client distinguishes an empty list from no list. The first is the server
answering; the second is a shape this build doesn't know. Verbs read that
difference in whichever direction is safe for them:

| Token | Reading | What it gates |
|---|---|---|
| `input_idempotency` | Strict | The client sends an idempotency key on socket input at all |
| `elements_v1` | Strict | Element presses, and whether cards are interactive |
| `halt_v1` | Strict | Halt and resume, together with owner access |
| `fork_with_prompt_v1` | Strict | Fork with a prompt, checked on the source session |
| `rename_v1` | Permissive | Rename. A list that omits it blocks; no list doesn't |
| `archive_v1` | Permissive | The session's own archive |
| `refile_v1` | Permissive | Moving between groups, where presence is also the permission |

Strict suits a verb that would be wrong to attempt blind, or a field an older
server might refuse the whole command over. Permissive suits a verb an older
server refuses loudly on its own. When you add a capability, decide which of
those yours is, and advertise it on the hello of the session it applies to
rather than only on the connection.

Those seven are the whole of the gating. The client knows the names of many
more tokens and reads none of them, which is deliberate: the list buys the
difference between growth somebody looked at and growth nobody was watching.
An unrecognized token produces one log line per process and changes nothing
about what the client does.

Known tokens as of this writing: `app_notes_v1`, `archive_v1`,
`attach_open_v1`, `attach_pending_v1`, `auth_remediation_report_v1`,
`channel_replies_binding_state_v1`, `channel_replies_bound_v1`,
`channel_replies_reply_target_v1`, `channel_replies_v1`, `client_context_v1`,
`control_mode_switch_v1`, `corr_v1`, `cos_record_v1`, `create_app_notes_v1`,
`create_input_metadata_v1`, `create_node_provision_exact_v1`,
`create_node_v1`, `create_v2`, `delete_v1`, `edit_queued_apply_v1`,
`element_questions_typed_v1`, `element_questions_v1`, `elements_v1`,
`exec_v1`, `extend_elicitation_v1`, `fast_command_v1`, `fleet_filter_v1`,
`fleet_roots_v1`, `fork_any_point_v1`, `fork_v2`,
`fork_with_prompt_compact_v1`, `fork_with_prompt_input_v1`,
`fork_with_prompt_v1`, `freeze_v1`, `halt_v1`, `harness_config_describe_v1`,
`harness_config_v1`, `incognito_create_v1`, `ingress_commands_v1`,
`input_attachments_v1`, `input_idempotency`, `input_uploads_v1`,
`internet_level_switch_v1`, `internet_level_switch_v2`,
`internet_level_switch_v3`, `keyed_interrupt_echo_v1`, `latency_v1`,
`mcp_effective_v1`, `memory_change_notes_v1`, `model_failover_v1`, `mux_v1`,
`node_service_authorization_v1`, `notify_v1`, `page_data_v1`, `page_floor_v1`,
`panel_action_v1`, `personal_memory_access_v1`, `queue_item_ops_v1`,
`recap_v1`, `refile_v1`, `register_artifact_v1`,
`registration_remediation_v1`, `rename_author_v1`, `rename_v1`,
`report_status_v1`, `retry_element_share_v1`, `rewind_v1`,
`session_typing_v1`, `set_confinement_v1`, `signals_watch_options_v1`,
`skills_v1`, `startup_folder_v1`, `tasks_v1`, `tuning_v1`,
`url_session_context_v2`, `user_harness_config_v1`, `view_board_v1`,
`voice_turn_v1`.

Advertise only what you've implemented. A token this build knows and doesn't
read costs nothing today, and claiming it anyway is how a later build comes
to trust a verb you never wrote.

### 16.2 Adding things without breaking old clients

- **New fields** are free. Parsers ignore what they don't know.
- **New event tags** draw one muted unsupported row naming the tag, plus one
  drift line per process. That's visible but not broken, and it's the reason
  a reader can report "this build can't draw a X" instead of looking at a gap.
  If your new tag is bookkeeping nobody should see, expect it to be visible in
  old clients until they learn to silence it, and consider whether it needs
  to be a journal event at all.
- **New notice kinds, delivery kinds, run outcomes, status words, plan and
  goal words** all degrade to a generic row or a lost label. A new thread
  state stays unknown rather than becoming ready, and a new tool outcome
  settles its row without wearing the failure glyph: a lost label is fine, a
  guessed one isn't.
- **New block kinds** draw a muted `block:<kind>` row in history. Live, their
  increments aren't folded into the reply, since the reply is the one place
  foreign text would be read as the assistant's own words.
- **New queue boundaries** keep their row on the queue. Editing isn't offered,
  because editing removes the input first and an old client couldn't restore
  a boundary it doesn't know.
- **New control modes** refuse storage, by design.
- **New element kinds** take their layout, then their own text. Fill both.
- **New detach reasons** read as a close.
- **New capabilities** log once and change nothing.
- **Changing a field's type, or making an absent field mean something new,**
  is the one move that breaks things quietly. Add a key instead.

Drift never changes behaviour. The client reports each distinct unknown value
once per process, bounded and stripped of control characters, because an
unknown tag in a long backfill is hundreds of frames and one fact. Settings >
Debug keeps the same bounded record — axis, word, count, and what the client
did about it — with no payload, thread or reply text in it. Sixty-four
distinct words are kept; anything past that is counted rather than stored.

None of this is negotiation. The client doesn't announce a protocol version
or ask a server to leave new words out, so a fleet can still serve an old
build something it can't draw well. What it can't do is make the old build
claim it understood.

### 16.3 Slow clients and byte budgets

Three queues get three rules, because what they'd lose differs. A held socket
holds at most 8 MiB of unread frames, then ends the connection and redials: a
session socket only wakes a catch-up read and the catalog has its poll, so
both recover. Commands aren't bounded this way, since one page may be larger
than the whole budget. Catalog pushes coalesce by thread and flush after one
second or 512 KiB of pending rows, whichever comes first. Reply text is never
dropped; the frame takes about 64 KiB at a time, coalescing neighbouring
deltas into one transcript update, and a backlog spreads over the next frames
instead of freezing the first one that finds it. The first delta of a drain
always arrives whole, however large.

A server can help by not needing any of this. Coalesce pushes by thread before
sending them, and expect a client that dropped a held connection to come back
asking for what it missed rather than wanting the same flood again. Debug
shows the peak each queue reached and what the budgets actually did, which is
the first place to look when a fleet feels slow.

### 16.4 The event vocabulary

Every tag the client knows falls into exactly one of three groups for history,
and a source check fails the build if a shipped tag has no decision or two.
The fixture under `tests/fixtures/` (`session_event_types.txt`) is the list;
this section is what the client does with it.

**Drawn or folded** — section 8 has the fields. Some of these produce no row
of their own, because they fold into an earlier one or feed the run
accounting, and a fold whose target was off-page disappears quietly.

`artifact_created`, `artifact_hidden`, `artifact_shown`,
`artifact_version_added`, `block`, `child_spawn_intended`,
`child_spawn_settled`, `child_spawned`, `compacted`, `element_emitted`,
`fork_boundary`,
`goal_updated`, `message_delivered`, `message_enqueued`, `node_attached`,
`node_detached`, `node_granted`, `node_released`, `node_reserved`, `notice`,
`plan_updated`, `run_finished`, `run_started`, `skill_invoked`,
`status_reported`, `subscription_delivered`, `task_detached`, `tool_intent`,
`tool_node_selected`, `tool_result`, `tool_run_requested`, `user_input`

**Named as unsupported** — facts the wire carries that this build doesn't
draw yet. Each one draws a muted unsupported row and leaves a drift line the
first time it arrives, because naming them is what keeps a dropped fact from
looking like a tag nobody has seen. Questions, personal-memory access, and a
hosted session's in-process agents want real arms of their own rather than a
generic row.

`automation_run_requested`,
`channels.sensitive_posting_granted`, `context.personal_memory_access_changed`,
`family.child_spawn_stop_owed`, `family.verdict_recorded`, `handoff_refused`,
`harness_binding.hosted_view_cursor_recorded`,
`harness_binding.subagent_ended`, `harness_binding.subagent_started`,
`inference.model_routing_chosen`, `interaction.elicitation_extended`,
`interaction.external_approval_changed`, `interaction.question_closed`,
`interaction.question_opened`, `interaction.question_set_aside`,
`internet_level_changed`, `lifecycle.budget_breached`,
`lifecycle.budget_restored`, `lifecycle.exec_boundary`,
`lifecycle.exec_requested`, `lifecycle.rewind_boundary`,
`lifecycle.session_retired`, `tenant_changed`, `voice_turn`

**Silent in history** — bookkeeping, plus facts whose home is the snapshot or
the live lane rather than a transcript row. Silent here doesn't mean unread:
`session_renamed`, `options_changed`, `model_call_started`,
`model_call_fallback`, `block_delta`, `compaction_started`,
`compact_requested`, `compact_applied`, `elicitation_requested`,
`elicitation_resolved`, `child_elicitation_update`,
`child_elicitation_notice`, `session_halted`, `session_resumed`,
`control_mode_changed`, `container_changed`, and `halt_mark_arrived` all do
real work live or while settling a verb. A queued compaction isn't a
transcript row, and neither is a rename.

`admin_action`, `artifact_metadata_updated`,
`artifacts.artifact_registered`,
`automation_task_semantic_callback_deferred`,
`automation_task_semantic_callback_invalid_request`,
`automation_task_semantic_callback_settled`,
`automation_task_semantic_completion_check_started`,
`automation_task_semantic_completion_inconclusive`,
`automation_task_semantic_completion_recorded`, `block_delta`,
`channel_input_mirrored`, `channel_message_received`,
`channel_replies_paused`, `channel_replies_resumed`, `channel_reply_delivered`,
`checkpoint_chunk`, `child_elicitation_notice`, `child_elicitation_update`,
`compact_applied`, `compact_requested`, `compaction_context_added`,
`compaction_started`, `confinement_changed`, `container_changed`,
`context_contributed`, `control_mode_changed`, `elicitation_notice_settled`,
`elicitation_requested`, `elicitation_resolved`, `epoch_change_completed`,
`epoch_change_started`, `experiment_assigned`, `experiment_serving_changed`,
`family.fork_recorded`, `halt_mark_arrived`,
`handoff_requested`, `harness_binding.background_work_reported`,
`harness_binding.components_installed`, `harness_binding.host_acquired`,
`harness_binding.host_requested`,
`harness_binding.session_instructions_laid`, `harness_binding.subagent_call`,
`harness_bound`, `harness_transcript`, `harness_tuning_delivered`,
`harness_unbound`, `hosted_catalog_reported`, `input_applied`,
`interaction.sensitive_continuation_owed`,
`interaction.sensitive_continuation_refused`,
`interaction.sensitive_continuation_started`,
`interaction.sensitive_handoff_notice_published`,
`interaction.sensitive_handoff_posting_approved`,
`legacy_archive_authority_consumed`, `lifecycle.creation_ended`,
`lifecycle.hidden_changed`, `lifecycle.owner_viewed`, `mcp_tool_disabled`,
`mcp_tool_enabled`, `model_call_fallback`, `model_call_settled`,
`model_call_started`, `model_call_superseded`, `node_grant_issued`,
`node_lease_close_noticed`, `node_lease_expiring`, `node_lease_renewed`,
`noop`, `option_defaults_changed`, `options.components_resolved`,
`options.harness_config_resolved`, `options.harness_config_set`,
`options.narration_latched`, `options_changed`, `outbound_enqueued`,
`outbound_settled`, `personal_memory_saved`, `personal_memory_scheduled`,
`queued_input_dropped`, `queued_input_edited`, `recap_requested`,
`refs_discovered`, `reply_handled`, `reply_target_configured`, `run_resumed`,
`session_archived`, `session_created`, `session_deleted`, `session_halted`,
`session_observer_callback_deferred`,
`session_observer_callback_invalid_request`,
`session_observer_callback_settled`, `session_renamed`, `session_restored`,
`session_resumed`, `session_unarchived`, `status.element_share_failed`,
`status.element_share_requested`, `status.element_shared`,
`status.finish_checked`, `status.finish_follow_up_refused`,
`status.finish_follow_up_started`, `status.resume_scheduled`,
`subscription_added`, `subscription_checkpoint`,
`subscription_hook_intent`, `subscription_hook_settled`, `subscription_removed`,
`summary_recorded`, `summary_scheduled`, `task_cancel_requested`,
`task_dispatched`, `task_progress`, `task_retagged`, `telemetry`,
`tool_approval_requested`, `tool_approval_resolved`, `tool_checkpoint`,
`tool_output`, `tool_retry_claimed`, `tool_retry_held`, `tools.call_context`,
`tools.plugin_hook_intent`, `tools.plugin_hook_settled`,
`tools.result_rewritten`, `turn.prompt_judged`, `usage_delta`,
`working_context_changed`

**Unknown** — anything else. One unsupported row with the tag sanitized for
display, bounded in length and stripped of control characters, plus one drift
line. An empty or missing type gets a placeholder name rather than a blank
row.

## 17. Conformance checklist

### Generic HTTP

- [ ] `GET` catalog returns the whole list, bare or wrapped, with stable ids
- [ ] `GET` transcript honours `limit` as newest-N, oldest-first, and sets `hasMore`
- [ ] No limit returns the whole transcript in one response
- [ ] `POST /chat` creates without an id and replies with one
- [ ] Assistant tool activity rides `blocks`, with `toolCallId` matching results to calls
- [ ] `attentionState` appears only for the two actionable states
- [ ] The events route answers `connected` and stays open, or you've accepted the retries
- [ ] A reply stream sends increments, then `done`, with no 60-second silence
- [ ] Device-code login, if offered, refuses with a status rather than hanging

### Socket core

- [ ] `/ws/chat` accepts `mux=1`, `corr=1`, and an optional digit-only `app_id`
- [ ] Envelopes are `{"sub":N,"payload":…}` in and `{"sub":N,"msg":…}` out
- [ ] The connection hello goes on subscription 0 and may arrive at any time
- [ ] Sequence numbers start at 1, never change, and increase in journal order
- [ ] `hello.boundary` is exactly where the snapshot stands
- [ ] The snapshot replaces: a lifted brake is an absent key
- [ ] `page` accepts `before = 2^64-1`, is exclusive, and always sends `done`
- [ ] `list` includes children with `parent`, and never answers an empty list for a credential problem
- [ ] Durable frames carry a real `created_at_unix_ms`
- [ ] `detached` carries a reason, and the three refusal reasons mean what they say

### Verbs and turns

- [ ] Every verb's durable echo lands past the boundary, carrying the settled state
- [ ] Options echoes carry the complete merged layer
- [ ] Idempotency keys deduplicate per session and echo on the durable input
- [ ] `input_keys` and `compact_keys` persist after the work they name is done
- [ ] `model_call_started` precedes the block deltas it scopes
- [ ] Settled blocks carry accumulated text, whole
- [ ] A turn ends with `run_finished`, and silence never reaches 120 seconds
- [ ] Pending asks are in the snapshot, with schemas the client can draw
- [ ] Compaction keeps one pending slot and journals its receipts

### Companion and cards

- [ ] Overlay rows survive an unpin, so `isPinned:false` can state a position
- [ ] Pin order is a PUT, normalized the same way on both sides
- [ ] Snooze echoes both times, or both nulls
- [ ] Element trees carry a projection, a layout, and own text for kinds clients may not know
- [ ] The broker enforces reader access itself and caps its answers
- [ ] Artifact content authorizes against the session in the query

### Privacy and growth

- [ ] `control_modes` is on every row and every hello, empty array included
- [ ] Mode changes journal durably with the complete set
- [ ] Access is enforced server-side; the client only decides what to offer
- [ ] Capabilities are advertised only for verbs you've implemented
- [ ] New facts arrive as new fields or new tags, never as changed types

## 18. Executable examples

The parsers are pure and unit-tested against fixture text, which makes the
tests the most precise statement of several shapes in this document.
`tests/unit/` holds them: the socket classifier, paging, and verb settlement;
the HTTP adapter, SSE frames, and block splitting; auth against a fake
transport; elicitation schemas and resolve bodies; element trees, rows,
tables, and kinds; folders, pins, inbox state, and drafts; halt settlement;
the outbox policy; and the disk cache's admission rules.

`src/api/mock_client.h` is the behavioural reference, with `docs/mock-knobs.md`
listing how to put it into each state, and `tests/fixtures/` carries the event
tag list plus real artifact and attachment files — a chart, a clip, a bundle,
a table — so preview paths are exercised against bytes rather than
descriptions. `scripts/check_wire_event_vocabulary.py` is the gate that keeps
section 16.4 honest: it fails when a shipped tag has no decision, when a tag
is both silent and unsupported, and when the parser stops drawing an unknown
tag as an unsupported row.

Sparse pointers into the client, for when this document and the code seem to
disagree and the code wins: `src/api/client.h` for the interface and config,
`src/api/types.h` for the domain types, `src/api/wire_envelope.h` and
`src/api/wire_vocabulary.h` for framing and drift, `src/api/resume_paging.h`
for the paging arithmetic, `src/api/elicitation.h`, `src/api/element_tree.h`,
`src/api/element_events.h`, and `src/api/element_broker.h` for asks and cards,
`src/api/inbox_state_wire.h`, `src/api/folders_wire.h`, `src/api/pins_wire.h`,
and `src/api/drafts_wire.h` for the companion, and `src/api/disk_cache.h` for
what may be stored.
