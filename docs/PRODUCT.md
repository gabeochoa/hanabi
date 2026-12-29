# Hanabi as a product

Hanabi is a native macOS client for people who have more long-running AI
conversations than they can keep in their head. Its job isn't to make one chat
look impressive. It's to answer three questions quickly: what needs me, what's
still working, and where was that thing I read earlier?

The app doesn't belong to a service. It compiles in no backend, account,
tracker, store, or plugin. Somebody can open the deterministic mock with no
network at all, point it at a generic HTTP service, or connect it to a server
that speaks the journal protocol in [`SERVER_API.md`](SERVER_API.md). Those
choices change what the server can offer, but they don't change the basic
shape of the window.

## Who it's for

Hanabi is for a person running several pieces of work at once, often for hours,
who returns to them between other tasks. A thread may contain a short answer,
a long investigation with tool calls and sub-agents, files the agent produced,
questions waiting for a decision, or all of that in one transcript. The reader
needs to triage that work without rereading it, then settle into one thread and
work there without the interface getting in the way.

That makes continuity part of the product. Tabs, splits, drafts, saved views,
and window layout come back after a restart. A message reaches the local outbox
before it reaches the network, so a crash or a dropped connection doesn't turn
somebody's words into a mystery. Recent conversations can paint from a local
cache while the server catches up, and local search can find content this Mac
already holds.

## The window

The sidebar is the triage surface. Home, Blocked, Archived, Snoozed,
Automations, Artifacts, Spaces, saved views, folders, and search give the
catalog several useful shapes without pretending one hierarchy fits every day.
Status marks and section labels separate work that's asking for a person from
work that's merely running. The sidebar can fold to a rail when the transcript
deserves the room.

The workspace holds tabs and splits. A conversation is a tab, and so are
surfaces such as Spaces and Artifacts, which means they restore and move under
the same rules instead of living in special windows. The transcript draws
prose, code, tables, tool runs, questions, artifacts, plans, goals, and
sub-agents according to what they are. Long or noisy work folds down; the
reader can open it when the detail matters.

The composer stays attached to its thread. Drafts and queued messages don't
leak between panes, attachments stage through one path, and slash commands,
mentions, templates, model choices, and send chords live where somebody is
already typing. Find works inside a conversation, the palette moves around the
app, and broader search reads titles and locally held conversation content.

A fresh install opens on setup rather than a tour. It checks whether the
configured backend answered and which models it offers, then offers the
notification moments and screenshot capture beside the macOS grants those
choices need. Starting without an agent stays available on every step,
including a backend that didn't answer, and quitting halfway through
comes back to the step the reader left.

Settings is a searchable registry rather than a pile of switches. It covers
appearance, reading, notifications, storage, connection details, keyboard
shortcuts, companion behavior, experiments, and the plugin Store. A feature
Hanabi doesn't have can be named as a gap in search, but it doesn't get a fake
disabled control just to make a pane look complete.

## Backends and local-first behavior

The mock is a real product surface, not a screenshot fixture. It supplies
deterministic conversations and failure shapes offline, which is how the app
can be explored and most UI tests can run without credentials. The HTTP adapter
covers the smaller REST and server-sent-events contract. The journal client
carries the richer durable-session protocol, including live events, asks,
elements, folders, memory, companion reads, and optional web-companion routes
when local configuration names them.

Local storage follows the backend. Catalogs, transcripts, search digests,
drafts, outbox entries, and fetched artifacts live under a namespace derived
from the selected endpoint, so switching servers doesn't show one server's
work under another server's name. Session content also goes through a privacy
admission check before it reaches the transcript cache or search index. The
exact rule, including its unclassified-content caveat, is in
[`SECURITY.md`](SECURITY.md).

Hanabi can export cached conversations as Markdown and structured data, clear
its cache, cap what it keeps, and move an allow-listed set of settings through
a file. It isn't a backup service, though. The server remains the authority
for conversations it owns, and anything this Mac never fetched or wasn't
allowed to cache won't be in a local export.

## Companion, artifacts, and plugins

Native rendering is the default because conversation content shouldn't need a
browser to become readable. The companion reads tracker diffs, tasks, and
projects as structured native data when the configured backend offers those
routes. Artifact previews draw the document kinds Hanabi understands. HTML,
PDF, and video get honest exits to a browser or a download rather than a fake
preview.

Plugins are the deliberate exception. Somebody can configure a store by URL,
search its catalog, read a detail page, and consent to a closed list of
capabilities before anything installs. The plugin can then live in the
sidebar, in a panel, in picture in picture, or in several of those places at
once. Install choices can sync through the store; plugin storage stays on the
Mac that wrote it.

The bridge is small on purpose. A plugin may be granted the current thread's
id and title, the theme, private capped storage, composer insertion, clipboard
writing, toasts, or HTTPS link opening. It can't read messages, read the
clipboard, run native code, or send a message. Putting text in the composer
leaves the Send decision with the person at the keyboard. The full contracts
are [`STORE_API.md`](STORE_API.md) and [`PLUGIN_API.md`](PLUGIN_API.md), and
`tools/reference_store/` runs them locally.

## Native macOS behavior

Hanabi should feel like it belongs on the Mac it's running on. It has native
menus, notifications, a menu-bar extra, a Dock badge, deep links for threads
and Settings, Spotlight indexing by title and date, an optional login item,
focus-gated hotkeys, file drops, and an opt-in screenshot-to-composer chord.
Permissions settings report what macOS allowed without raising a system prompt
just because somebody opened the pane.

Accessibility isn't a separate mode. The immediate-mode interface publishes
names, roles, focus, selection, and expansion state to a native accessibility
tree, and a VoiceOver press routes back to the same click listener. Themes use
measured contrast rules, text and fonts can change size, and Reduce Motion
stills the animations that would otherwise keep moving.

## What good looks like

Speed matters in the places people feel it. A repeat launch shouldn't wait for
the network to draw known work. Typing, scrolling, switching threads, and
opening search shouldn't get slower just because the archive grew, so the code
bounds frame work by the viewport and reads search content in slices. An idle
window shouldn't wake the frame loop because a timer exists somewhere.

Honesty matters just as much. A partial search says how much it read. A missing
backend capability produces a smaller working surface or a plain explanation.
A plugin store that's down doesn't break plugins already installed. A failed
send stays visible and retryable. Unknown server events become a muted row
naming what this build can't draw instead of disappearing.

The gate holds those claims to evidence. `zig build gate` runs unit tests, the
scripted UI suite, restart and real-window gates, performance and memory
budgets, source checks, and screenshot baselines in order. There's no CI
behind it, so a green local gate is the release evidence this repository has.

## What Hanabi isn't

Hanabi isn't an agent runtime, a model provider, a conversation server, or an
identity system. Servers decide who may read and change a session, which tools
run, and what a capability means. Hanabi can hide a control the server didn't
offer, but that isn't authorization.

It isn't a general browser either. Plugin web views exist only for pages
somebody installed from a store they configured, and conversation HTML doesn't
get promoted into one. It isn't a plugin marketplace, a code-signing authority,
or a review process for store catalogs. Configuring a store is a trust
decision, even though the bridge limits what an installed page can ask Hanabi
to do.

Finally, it isn't a promise that local data is encrypted, backed up, or safe
from another process running as the same Mac user. Those boundaries belong to
macOS and to the person operating the machine. [`DESIGN.md`](DESIGN.md)
explains how the app is put together; [`SECURITY.md`](SECURITY.md) says which
threats it addresses and which ones it explicitly doesn't.
