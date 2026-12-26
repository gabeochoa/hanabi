# Hanabi design

Hanabi is a C++23 native macOS app built on the vendored afterhours ECS and
immediate-mode UI, rendered through Sokol and Metal. AppKit appears at narrow
seams: the window, menus, notifications, accessibility, pasteboard and file
drops, screen capture, and plugin web views. The conversation interface itself
is native immediate-mode code, which is why the app can bound its frame work,
publish its own accessibility tree, and run most UI tests without a browser.

This document describes the code as it stands. Product intent lives in
[`PRODUCT.md`](PRODUCT.md), wire contracts live in
[`SERVER_API.md`](SERVER_API.md), [`STORE_API.md`](STORE_API.md), and
[`PLUGIN_API.md`](PLUGIN_API.md), and trust boundaries live in
[`SECURITY.md`](SECURITY.md).

## The shape of the program

```text
local configuration ──> backend client ──> loader and app state
mock / HTTP / journal        │                    │
                             │                    ├── local cache and search
                             │                    ├── drafts and send outbox
                             │                    └── ECS systems ──> Metal window
configured stores ──> plugin host ──> layout room ──> native plugin views
macOS events ───────> native seams ──> queues drained on the frame thread
```

`src/main.cpp` owns launch order and the system manager. It doesn't implement
the surfaces. Systems under `src/ecs/` load data, route input, lay out the
window, draw the sidebar, tabs, transcript, composer, palette, Settings,
companion, artifacts, plugins, overlays, and accessibility tree. Factory
declarations in `system_units.h` keep those large systems in separate
translation units, so changing one surface doesn't make the launch file compile
the whole app again.

Shared state has a clear owner wherever disagreement would be visible.
`AppComponent` holds the catalog, panes, requests, and transient surface
state. `LayoutComponent` holds rectangles for the current frame. Settings owns
persisted choices, the disk cache owns backend namespaces and admission, and
the plugin host owns stores, installs, and plugin storage. Pure policy files
sit beside those owners when a decision can be tested without graphics: search
ranking, outbox retries, settings transfer, store wire validation, theme
contrast, and frame activity all follow that pattern.

The build follows the same seams. Three static libraries sit under a thin
app: `hanabi_core` for the shared, pure code in `src/core`, search and the
utilities that draw nothing; `hanabi_client` for `src/api` and the socket,
which talk to whatever server is configured and can't draw; and `hanabi_ui`
for the ECS units, fonts, plugins and native bridges. Dependencies point
one way, and `scripts/check_layers.py` refuses a file that reaches up a
layer. `make core`, `make client`, `make ui` and the matching `test-`
targets build and test one layer at a time; `docs/perf/BUILD_SPEED.md` has
the costs.

## Frame work and concurrency

The frame thread owns app state. Network, disk, search, and capture work that
could block runs elsewhere on copies, then hands a whole answer back through a
future or a queue. The loader is the largest example: catalog polls, transcript
fetches, live events, sends, companion reads, and account preferences each
have a generation or endpoint epoch where a late answer could otherwise land
in the wrong thread or backend. Native callbacks follow the same rule. A deep
link, notification reply, file drop, accessibility press, or plugin action
becomes queued state, and a system drains it in frame order.

Frames are earned rather than assumed. `src/frame_activity.h` names the signals
that can wake the app, from pointer input and streaming text to a completed
future or a caret. Idle gates check that thinking indicators, decorative
backdrops, timers, and plugin jobs don't quietly turn into a permanent render
loop. A store fetch in flight earns periodic checks, and its completion earns
the frame that shows the result.

Rendering work is bounded by what's visible. Sidebar rows and transcript items
virtualize, long messages virtualize internally, and search reads a bounded
number of conversations a frame into an index with a byte ceiling. Catalog
history can stay packed until a surface needs a row. These aren't general
aspirations; viewport, scaling, memory, idle, click, and screenshot gates in
`build.zig` measure them against large fixtures.

## Backends

Everything conversation-shaped goes through `api::Client` in
`src/api/client.h`. The interface is wider than any one transport, and its
defaults are deliberately honest: a client that can't send, steer, stream,
read memory, or use web routes says so instead of returning empty success.

| Client | Role |
|---|---|
| Mock | Deterministic in-process conversations, failures, and live shapes. It's the zero-configuration default and the basis for most UI evidence |
| HTTP | A configurable REST adapter with server-sent events for replies and live activity. Paths and field names come from local configuration |
| Journal | The durable socket protocol with sequence-numbered session events, catalog and attach snapshots, asks, elements, uploads, memory, and companion reads |

`src/api/backend_endpoints.*` parses named endpoints from gitignored local
configuration. It validates the whole shape before constructing a client and
keeps values out of error text, because errors are exactly what somebody pastes
into a bug report. Environment configuration still works when there's no file.
Selecting a named backend that fails doesn't fall back to mock data; showing
invented conversations under a real endpoint's name would be worse than an
error.

Wire parsing degrades by field where that's safe. Unknown keys are ignored,
unknown journal events become a muted unsupported row, and optional companion
reads fail their own page rather than the whole card. Guessing stops where it
could change meaning: unreadable privacy modes refuse storage, a companion
answer must name the entity that was requested, and a capability this build
doesn't know doesn't enable a verb.

## Local state

Settings, backend data, and plugin data have different lifetimes, so they don't
share one store just because JSON is convenient.

`Settings` keeps window and layout state, appearance, shortcuts, notification
choices, saved views, store URLs added in the app, plugin install snapshots,
and plugin storage. Saves coalesce during bursts, then write atomically.
Settings import and export pass through an allow list in
`src/ui/settings_transfer.h`; credentials, backend endpoints, plugin installs,
and plugin storage aren't transferable settings.

The disk cache is namespaced by an endpoint identity that includes where the
endpoint points, not only what somebody named it. It holds the catalog,
transcripts, search digests, creation times, drafts, queued messages, the send
outbox, retained attachments, fetched artifacts, and the known-sensitive id
latch. Background writers coalesce transcript and draft writes while preserving
read-after-write behavior. Cache caps evict or trim transcript data without
treating the catalog spine as disposable.

Privacy admission sits at the cache door. An authoritative empty control-mode
set is standard; any non-empty or unreadable set refuses transcript and search
storage, erases older copies, and updates an id-only latch when the evidence is
readable. Drafts, the outbox, and fetched artifact bytes are separate stores
with different reasons to exist, and the code says so rather than claiming a
blanket guarantee it doesn't enforce.

Search uses what the Mac holds. A whole held transcript outranks a backfill
digest or a transcript tail, and a catalog preview is only a fallback. Refused
sessions stay out of the queue and get erased if a later catalog refuses them.
Spotlight receives an even smaller catalog: bounded titles and dates, with no
preview field for conversation content to travel in.

## Interface design

Layout comes before drawing. `LayoutSystem` computes the sidebar, workspace,
tab strips, composer, and plugin rectangles from the current window, including
the sidebar fold tween and the floors that keep panes usable. Surfaces consume
those rectangles instead of negotiating with each other while they draw. A
plugin panel or sidebar placement therefore takes real room; it doesn't cover
the conversation, and a narrow window gives the room back without switching the
placement off.

Design tokens keep geometry and color rules apart. `src/ui/design_tokens.h`
names spacing, radii, control heights, shell measurements, and opacities.
`src/ui/theme.h` and `color_math.h` resolve themes from contrast and surface
rules rather than treating one theme's hex values as the system. Settings can
change fonts, text sizes, accent families, backgrounds, and density-related
choices without individual surfaces inventing their own scale.

The transcript uses one height model for measuring and drawing. That's the
central invariant behind virtualization: a row can't reserve one height and
paint another without moving everything below it. Structured content gets
native renderers, while unknown or incomplete data gets a smaller honest row.
Display-only secret redaction happens at render time, so the underlying message,
copy, and export aren't rewritten by a shoulder-surfing defense.

Accessibility is published from the rendered tree. Systems name controls and
roles where labels alone aren't enough, then `PublishAccessibilitySystem`
fingerprints visible nodes and updates AppKit only when something changed.
Keyboard focus, visible focus rings, rebindable shortcuts, and Reduce Motion are
part of the same surface code rather than a test-only interpretation of it.

## Companion, artifacts, and plugins

Three kinds of outside content get three different treatments, and keeping them
apart is a design decision.

The companion reads structured diffs, tasks, and projects through the backend's
configured routes, checks identity and caps in `companion_wire.h`, and draws them
natively. Artifact previews parse bounded local bytes into documents Hanabi can
draw; HTML, PDF, and video receive exits instead of being handed to a general
web view. Plugins are web pages somebody deliberately installed, so only they
get `WKWebView`.

The plugin system has four layers:

1. `src/api/store_wire.h` validates store documents, manifests, catalogs,
   install records, versions, search, and sync merges as pure values.
2. `src/plugins/plugin_host.*` owns configured stores, one network job at a
   time, installs, consent state, placement conflicts, and private storage.
3. `src/ecs/plugin_system.h` and `settings_store_unit.cpp` draw placement chrome
   and the Store pane, then drain actions without giving a page core objects.
4. `src/plugins/native_plugins.mm` owns web views, the picture-in-picture
   panel, navigation policy, and bridge enforcement.

No store is configured by default, so an ordinary launch creates no plugin
socket or web view. Store API requests don't follow redirects, remote stores and
plugin pages require HTTPS, and loopback HTTP exists for local development. An
installed manifest snapshot lets a plugin mount after restart or while its store
is down. Sync records use newer-wins timestamps with tombstones winning ties,
and expanded permissions pause a plugin until somebody consents again.

Each mount is its own non-persistent web view. The bridge is injected only into
the main frame, context is filtered by the consented grant, and every bridge
method names its permission in one table. Docked views hide while a modal overlay
is up because an AppKit subview would otherwise sit over the Metal palette. The
real-window proof captures the window server's pixels for the same reason:
Hanabi's Metal screenshot path can't honestly include a native web view.

## Native seams and packaging

Objective-C++ files expose C or small C++ interfaces; AppKit types don't spread
through the core. `native_extras.mm` handles notifications, deep links,
Spotlight, hotkeys, drops, capture, and external links. `native_menu.mm`,
`menubar.mm`, `a11y_bridge.mm`, `resize_drive.mm`, and `ws_socket.mm` own their
respective system objects. Scripted runs replace or disable the parts that would
touch a real desktop, issue tracker, login item, clipboard, or notification
center.

Zig builds the app and test executables, checks the afterhours pin, and defines
the gate order. The bundle script copies resources, fixes library paths, applies
a local ad-hoc signature, and verifies the result. That signature proves local
consistency only. The app isn't Developer ID signed or notarized, and the bundle
documentation doesn't pretend otherwise.

## Testing as part of the design

Pure policy gets unit tests. Wire clients get local servers and fake transports.
Surfaces get deterministic scripted UI tests and screenshot baselines. Restart
claims use two processes and one home; window claims use real windows when a
headless render couldn't prove focus, resize, presented pixels, or a plugin web
view. Performance gates use counts and ceilings that say what grew, rather than
one wall-clock number that only says the machine was busy.

Source checks protect architectural rules that tests can't see easily: vocabulary,
settings parity and readers, e2e source boundaries, header state, build graph,
gap references, and composer parity among them. The full gate runs sequentially
because several members measure the machine or open windows. Running them at once
would make them measure each other.

## Tradeoffs

Native immediate-mode UI buys control and speed, but Hanabi owns text layout,
accessibility publication, menus, focus, and many behaviors AppKit would supply
in another architecture. The gates exist because that ownership is real.

Local-first behavior buys fast launches and offline reading, but it creates
privacy and invalidation work. Namespaces, admission, latches, generations, and
cache caps are the price of painting before the network answers.

Plugins buy extensibility without native add-ons, but a web page is still code
from a store somebody chose to trust. The bridge narrows what Hanabi reveals and
does; it doesn't review the page, stop its ordinary web networking, or make its
claims true. [`SECURITY.md`](SECURITY.md) keeps that distinction explicit.
