# Hanabi security

Hanabi treats servers, stores, plugin pages, message content, local files, and
other Mac apps as different principals with different authority. The goal is to
keep a compromise or a bug in one of them from silently becoming authority over
the rest. This document describes the protections in the current code, the
limits of those protections, and the threats Hanabi explicitly doesn't try to
solve.

The short version: Hanabi compiles in no service or credential, keeps backend
data separated, refuses to cache sessions whose privacy modes say no, and gives
plugins a small consented bridge with no message access or send verb. It doesn't
authorize users for a server, review plugins, encrypt local data, sandbox the
whole app, or defend against somebody who already controls the Mac account.

## Assets and trust boundaries

The assets are conversation content and titles, drafts and unsent messages,
backend and store credentials, fetched artifacts, local settings and plugin
storage, the person's ability to decide what gets sent, and the integrity of the
window they're reading.

| Principal | What Hanabi trusts it for | Where the boundary sits |
|---|---|---|
| The person at the Mac | Configuration, consent, sends, exports, and local files | Settings, local configuration, composer, file pickers |
| A configured backend | Its own conversations, identity, authorization, events, and artifacts | `api::Client`, wire parsers, cache admission |
| Message and artifact authors | Content to display, not instructions to the app | Native renderers, link policy, artifact caps and exits |
| A configured plugin store | Its catalog, plugin pages, and install-sync records for its account | Store validation, consent, sync merge |
| An installed plugin page | Its own placement and the capabilities somebody granted | Non-persistent web view, origin lock, bridge table |
| Other local apps | Narrow requests such as opening a thread, a Settings pane, or a reviewable draft | Deep-link and prompt-link parsers, native queues |
| macOS | Account isolation, keychain and permission prompts, WebKit process isolation, window server | AppKit, WebKit, filesystem permissions |

A configured endpoint isn't trusted merely because it's configured. The code
still validates shapes, identities, sizes, and privacy modes where a bad answer
could cross into local storage or another surface. Configuration does mean the
person chose to send that endpoint the requests and credentials its role needs.

## Configuration and credentials

No backend host, store, account, tracker, issue board, or credential is compiled
into Hanabi. Named backends and token-bearing stores come from gitignored local
configuration; environment variables can describe one launch. Parsers reject
unknown or malformed endpoint fields and keep configured values out of error
text. Store tokens from a file or the environment aren't copied into app
settings, plugin pages, or settings exports.

The device-code flow stores its token in a file tightened to mode `0600`.
Journal credentials are minted on demand through the configured local proxy and
cached only in memory. The conversation cache doesn't store tokens. Settings
transfer uses an allow list, so endpoints, credentials, plugin installs, and
plugin storage can't ride along because a new settings key appeared.

Transport protection depends on the transport, and the difference matters:

- Plugin stores and remote plugin pages require HTTPS. Plain HTTP is accepted
  only on loopback, store API redirects aren't followed, and API bodies are
  capped at 4 MB.
- The generic HTTP backend follows the URL somebody configured. It can be plain
  HTTP, including away from loopback, and its bearer token and conversation data
  will then travel in clear text. Hanabi doesn't silently rewrite that choice;
  a remote backend should be configured with HTTPS.
- The journal socket speaks plaintext to its configured local proxy, which is
  expected to originate the protected connection and inject device identity.
  Hanabi's security therefore includes that proxy and the local path to it. It
  isn't an end-to-end TLS client for that transport.

TLS builds use the platform or OpenSSL verification supplied by the HTTP stack.
Hanabi doesn't pin certificates, because it doesn't know which services somebody
will configure.

## Conversation data on this Mac

Each backend gets its own cache namespace, derived from the endpoint identity
and destination. Switching endpoints flushes old writes, advances an epoch, and
prevents late answers from landing in the new backend's state. The same epoch
separates fetched artifacts and account preferences.

### Privacy admission

Control modes decide whether session content may reach the transcript cache and
search index:

1. An authoritative empty set is standard and may be cached and searched.
2. Any non-empty set is refused, including a mode this build has never heard of.
   An unreadable set is refused too. Standard is the allow list, so a future
   mode doesn't need an old client to recognize it before it gets protection.
3. An absent set is unclassified. Hanabi admits it when it has no other evidence,
   because refusing every row from a server that doesn't send the field would
   disable the catalog. That's a real caveat, not a hidden detail.

A readable refusal teaches an id-only latch that survives restart. The cache
erases an older transcript, drops queued writes and search digests, removes the
row from a catalog being written because a title is content, and invalidates
search. Only an authoritative later answer can release the latch; absence can't.
Live mode changes reach storage and search before ordinary transcript work.

Drafts, queued messages, the send outbox, retained attachments, and fetched
artifact bytes don't pass through transcript admission. They exist because the
person typed, queued, sent, attached, or opened something, and losing that work
would be its own failure. A sensitive thread can therefore still leave a local
draft, an unconfirmed outbox entry, or an artifact the reader fetched. Cache
clearing and account-level disk protection are the controls for those stores.

Search excludes refused sessions entirely and erases a session that a later
catalog refuses. Spotlight indexing is optional, bounded, and limited to titles
and dates for indexable top-level sessions; it has no preview field. Bug reports
show the exact text, context lines, destination, and capture choice before
filing, and nothing attaches a window capture invisibly. Hanabi sends no usage
telemetry of its own. When account preference sync is enabled, it sends only the
shared choices somebody moved in Hanabi to the configured backend.

### Data at rest

Local caches, settings, drafts, outbox entries, artifacts, and plugin storage
are plaintext files under the Mac user's account. Hanabi relies on macOS account
isolation and disk encryption. It doesn't encrypt them itself, hide them from
backup software, securely erase flash storage, or protect them from another
process running as the same user. The token file gets tighter permissions, but
that isn't a general at-rest encryption claim.

Display redaction is similarly narrow. The transcript masks credential-shaped
values at render time so a secret a person or tool pasted isn't casually visible.
The underlying message remains unchanged for copy and export, and the redactor
can miss a readable passphrase that looks like ordinary prose. It's a
shoulder-surfing defense, not data-loss prevention. Broadcast mode widens the
same display pass to email and IP addresses for a shared screen; it changes
nothing underneath, and it doesn't reach thread titles, file names, paths or
anything a message says in words.

The composer asks the scanner before a send instead of after one. A recognised
key -- a known key shape, a private-key block, a bearer token, or a credential
label holding substantial material -- leaves the draft the frame it's seen,
whether it arrived by paste, typing or restore, and it isn't written to the
draft file. Only a label stands on a chip, and the send, the queue and slash
commands all hold until the reader removes that chip. That's the whole claim.
Hanabi doesn't store the key, send it anywhere safer, or put it where an agent
could use it; a private server file for that is server work this client
doesn't fake. Short labelled values (`password=hunter2` in a bug report),
readable passphrases, secrets inside attachments, and shapes the scanner
doesn't know all pass, and a key that reached a server before this guard did
is still in that history, masked on screen and nowhere else.

## Content from a server

Conversation content is drawn natively. HTML in a message's words or in an
artifact doesn't become a web view, and tracker companion data is parsed into
bounded native diff, task, and project values with the requested identity
checked before the answer is believed. Unknown journal events become muted
unsupported rows rather than executable instructions.

Cards a chat provider attaches to a message are the one deliberate exception,
and it's a narrow one. Choices, lists, agendas, places, picture pickers,
ideas, controls, Spaces and kinds this build hasn't heard of all draw as
bounded native cards, and tapping one that answers sends words the reader can
see through the ordinary send path. A custom HTML widget -- markup a provider
put in a card's own field, never markup found in prose -- runs in its own
non-persistent `WKWebView`, capped at 1 MB. A content rule list blocks every
network scheme and a navigation policy allows only the document itself, so it
has no network, no cookies, no files, no form submission and no windows. Its
bridge is three verbs: read its own state, save its own state, and say how
tall it is. It can't see a thread, a token, another widget or the composer,
and it can't send a message. State lives in a private file per widget, and
the app also offers it to a loopback bridge when the provider has one; a
provider out on the network never gets that call. This is still WebKit running
content an assistant wrote, so the residual risk is WebKit's own attack
surface, which is the same caveat plugins carry below.

External links from message content pass through a native opener that accepts
only HTTP and HTTPS. A message can't use `file:` or a custom scheme to make
Hanabi act for its author. Tracker and code links stay plain text when local
configuration doesn't name a destination. Plugin links are stricter still:
HTTPS only, and only under the `links.open` grant.

Artifacts fetch proactively only when they're images or playable audio within
the preview cap; other kinds wait until somebody opens them. Stored artifact
bytes are capped at 32 MB, names are derived from sanitized identity parts, and
writes are atomic. Native image, audio, JSON, Markdown, and document parsers are
still attack surface. Caps and format checks reduce the blast radius, but Hanabi
doesn't claim that a hostile file can't exploit a decoder bug.

Attachments and file drops are explicit local actions. A backend receives files
only through its configured upload contract, and a transport that can't carry
attachments refuses them rather than dropping them quietly. Retained attachment
copies can remain locally so an outbox retry still has the file somebody chose.

## Stores and plugins

Configuring a store is a trust decision. Hanabi validates what the store says,
but it doesn't review the store, sign its catalog, verify plugin authors, or
decide whether a plugin's description is honest. A store can serve malicious or
misleading pages, change a page without bumping its version, refuse service,
return sync records for its account, or learn which plugins that account
installed. The controls below limit what that store and its pages can reach
inside Hanabi; they don't make an untrusted store safe to configure.

Catalog validation is strict where consent depends on it. Unknown permissions,
another API version, unsafe entry URLs, duplicate ids, and entries with no known
placement don't become installable plugins. Catalogs, descriptions, installs,
and API bodies have caps. A detail must answer with the id that was requested.
One store failing doesn't empty another store's catalog or uninstall its
plugins.

Consent names every requested capability in ordinary language and lets the
person choose placements. The bridge enforces the grant that was consented to,
not whatever the current manifest asks for. If an update or synced manifest asks
for more, Hanabi pauses the plugin until somebody reviews it. Removing a store
stops browsing and syncing there without pretending the person also asked to
uninstall everything.

An installed page runs in its own non-persistent `WKWebView` for each placement.
The bridge exists only in the main frame. Main-frame navigation stays on the
consented entry origin, the page can't open its own windows, and web storage and
cookies don't survive the view. Context contains the plugin id and placement;
the current thread id and title appear only under `thread.read`, and theme data
only under `theme.read`. The closed bridge can also provide private capped
storage, composer insertion, clipboard writing, toasts, and HTTPS link opening
when those capabilities were granted.

There's no bridge method for messages, clipboard reading, files, shell commands,
native code, backend credentials, store tokens, other plugins' storage, or
sending a message. Composer insertion appends unsent text and leaves Send with
the person. Plugin storage is keyed by canonical store URL and plugin id, capped
by keys and bytes, kept across updates, and deleted on uninstall. Sync carries
version, placements, consent, timestamp, and tombstone state; it never carries
plugin storage.

The web boundary has limits worth stating plainly. Hanabi doesn't inject a
content security policy or block ordinary subresources and fetches from an
installed page. A plugin can send its own storage, the thread id and title it was
granted, and anything somebody types into it to servers the web platform lets it
reach. It can consume CPU and memory, draw deceptive content inside its
placement, ask for granted toasts or clipboard writes at annoying times, and
exploit a WebKit bug if one exists. Consent controls Hanabi's authority, not the
page's network or its character.

## Web panels

A web panel ([WEB_PANELS.md](WEB_PANELS.md)) is the opposite trust decision
from a store, and it gets the opposite controls. The person names the address
in their own gitignored file, so Hanabi treats the page the way a browser
would: its own persistent website data store per panel id, redirects to
wherever a sign-in leads, real popup windows with their opener, and the
ordinary sheets for questions, uploads and downloads. What it never gets is a
bridge. Hanabi injects no script, registers no message handler, sends no
context, and refuses to evaluate anything in the page, including from the
scripted proof commands that can press a sample plugin's own button. The page
can't see a thread, a theme, a backend credential or another panel's cookies.

Schemes stay a line in both directions. A configured address is https, or http
on this Mac, with no credentials in it, and navigation that isn't http or
https is refused, so a page can't reach a file or another app through Hanabi.
A link under a panel is narrower still: an absolute path on that panel's own
origin, with no other host, query or fragment in it. A download's filename
comes from the page and its folder doesn't. Nothing Hanabi prints about a
panel goes past host and path, because a sign-in callback carries its code in
the query. The layout document stores panel and link ids, and at most a
same-origin path for a page somebody copied. It never stores an address.
Every tab of one panel shares that panel's data store, which is what one login
means; two panels don't share one, and Hanabi doesn't read either. Beyond that, the page has what any browser tab has: it can see what somebody
types into it, talk to its own servers, draw whatever it likes inside its rect,
and exploit a WebKit bug if one exists. Naming a page is the decision, the same
as bookmarking it.

## Local actions and other apps

Deep links can open a thread id, a Settings pane, or a new-task surface. The URL
handler isn't authenticated, because macOS URL schemes don't identify a caller
in a way Hanabi can rely on here. Another local app can therefore bring Hanabi
forward and ask it to show those surfaces, and thread ids may appear in local
diagnostic logs. A deep link can't send a message, install a plugin, change a
backend, or grant a permission.

Prompt links ([PROMPT_LINKS.md](PROMPT_LINKS.md)) add words to that surface,
so their parser is narrower than a general URL parser and treats the author as
a stranger. Only a prompt, a model token and a change token may ride along;
unknown or repeated parameters refuse the whole link, percent-decoding happens
exactly once, and scheme, host and parameter names must be exact ASCII. There
is no parameter that sends or runs a command and no encoding that becomes one.
The prompt has to be valid UTF-8 within a size cap, and invisible,
direction-changing and tag characters come out before the draft is shown, with
the count stated in the composer. The words never reach a log.

Applying a link keeps the same line. A new conversation gets a fresh tab and
stages the model on that draft alone, never in a standing preference; an
existing thread keeps its model, permissions and files, and a composer that
already holds a draft asks before anything is replaced. A draft opening with
a slash lands disarmed, so Return would send words rather than run a command
a link chose. Nothing is fetched about a named change, and the words reach a
backend only through the person's own Send. The honest residue is the one the
plain links already had: a local app can bring Hanabi forward, open a thread
id the backend will then be asked about, and leave a draft sitting in a
composer. It can't make that draft go anywhere.

Notifications can carry a reply the person typed in macOS's own interface.
Screen capture, notifications, login items, and Spotlight follow macOS
permissions and settings; opening Permissions doesn't raise a prompt just to
learn the current state. The capture chord is off by default, and scripted runs
replace capture and other desktop effects with fixtures.

Bug filing runs only an absolute issue-command path from local configuration,
with arguments passed directly rather than through a shell, a timeout, and no
real command in test builds. That command is trusted local code and receives the
report the person approved, including a capture if they attached one. Restarting
after an on-disk update launches Hanabi's own resolved executable or bundle; it
doesn't download or verify an update. The bundle is ad-hoc signed and isn't
notarized, so Hanabi doesn't provide a distribution trust chain.

## Threats Hanabi addresses

- A server or store returning malformed, oversized, mismatched, or future-shaped
  data shouldn't crash the app, cross backend namespaces, or widen authority.
- A session that becomes sensitive shouldn't remain in the transcript cache,
  search index, or Spotlight because an older catalog was more permissive.
- Message content shouldn't execute as HTML, invoke local URL schemes, or turn a
  tracker id into a destination nobody configured.
- A plugin shouldn't read conversations, credentials, files, the clipboard, or
  another plugin's storage, and it shouldn't send messages or update its own
  grant.
- A link another app opened shouldn't send a message, run a command, hide
  words inside a draft, or replace one the person already typed.
- A crash, dropped connection, backend switch, or store outage shouldn't quietly
  lose drafts, sends, installed-plugin snapshots, or the distinction between
  backends.
- Test and screenshot runs shouldn't touch real issues, notifications, login
  items, capture permissions, or a developer's real backend configuration.

## Explicit non-threats

Hanabi doesn't try to protect against these, and features shouldn't be described
as if it does:

- **A compromised Mac account or operating system.** Malware, another process as
  the same user, a malicious administrator, or somebody with the unlocked Mac
  can read local files, inspect memory, replace the app or configuration, and
  act through the user's credentials.
- **A malicious or compromised configured backend's own data.** The server can
  lie about conversations, identity, permissions, events, and artifacts it owns.
  Hanabi validates shape and limits local effects; it can't establish that the
  server's facts are true or enforce access the server failed to enforce.
- **A malicious configured store or plugin beyond the bridge boundary.** Hanabi
  doesn't review, sign, sandbox-network, or behaviorally monitor plugin pages.
  It can't stop a page from misusing data it was granted or content somebody
  types into it.
- **Network attackers on transports somebody configured without protection.**
  Plain remote HTTP, a compromised local journal proxy, hostile DNS with a
  trusted certificate, and traffic analysis aren't solved by the client.
- **Loss or disclosure of plaintext local data through backups, exports, screen
  sharing, screenshots, notifications, or copied text.** Exports and bug reports
  are explicit, but Hanabi can't control where their contents go next.
- **Physical access, coercion, shoulder surfing beyond display redaction, and
  forensic recovery.** Cache clearing isn't secure erasure, and redaction isn't
  a guarantee that every secret shape will be masked.
- **Denial of service by a chosen server, store, plugin, artifact, or local
  configuration.** Caps, timeouts, virtualization, and bounded work keep ordinary
  excess from taking the window with it, but a hostile endpoint can still waste
  network, disk within caps, CPU, and the reader's time.
- **Supply-chain compromise.** Hanabi pins and checks its vendored UI framework
  and runs source checks, but it doesn't provide reproducible builds, signed
  releases, notarization, dependency provenance, or a verified update channel.
- **Privacy from the configured services themselves.** A backend sees requests
  and messages sent to it; a store sees catalog and sync requests for its
  account; a plugin page sees its own network traffic. No telemetry from Hanabi
  doesn't mean no configured service can log what it was asked to do.

## Reporting a problem

There's no separate security contact or release channel in this repository.
Report a vulnerability through the same private channel used for the deployment
or repository access you have, and don't put credentials, conversation content,
or a working exploit against somebody else's backend into a public issue. A
useful report names the build, transport or store shape, the boundary crossed,
and the smallest local reproduction. The mock backend and reference store exist
so most boundary bugs can be demonstrated without real data.
