# Hanabi

Hanabi is a native macOS client for long-running AI conversations. It keeps
threads, tabs, search, and the composer in one fast window, with replies
streaming in as they arrive and tool work shown where it happened.

![Tuning a water shader in Hanabi](docs/images/shader.png)

The app is written in C++23 with the
[afterhours](https://github.com/gabeochoa/afterhours) ECS and UI framework.
Sokol renders it through Metal. Conversation content stays native; web views
exist only for plugins somebody deliberately installed.

## What it feels like

The sidebar groups work by what needs you, what's running, and what's done.
Threads open in tabs or splits, drafts stay with the thread you wrote them
in, and local search can find a half-remembered phrase without asking a
server. Code, tables, artifacts, questions from an agent, and long tool runs
all have proper shapes instead of arriving as walls of text.

![Debugging a Rust save file](docs/images/rust.png)

Light and dark themes ship together, along with customizable shortcuts,
native menus, notifications, a menu-bar extra, and settings for the parts of
the interface people actually argue about.

| Coffee notes | A hike plan |
|---|---|
| ![Espresso notes in a light theme](docs/images/coffee.png) | ![Planning a ridge hike](docs/images/hike.png) |

The screenshots use the invented conversations from the local mock server.

[`docs/PRODUCT.md`](docs/PRODUCT.md) explains who Hanabi is for and what it
isn't. [`docs/DESIGN.md`](docs/DESIGN.md) maps the architecture, and
[`docs/SECURITY.md`](docs/SECURITY.md) names the trust boundaries, including
the threats Hanabi explicitly doesn't solve.

## Run it

You need Zig 0.16, Apple's command-line tools, and optionally Homebrew
OpenSSL for HTTPS.

```bash
git clone --recurse-submodules <this-repo>
cd hanabi
zig build run-mock
```

That launches the offline mock, so you can explore the app without a backend
or an account. For a packaged app:

```bash
zig build app
zig build install-app
```

The bundle is ad-hoc signed and isn't notarized. See
[`docs/macos-bundle.md`](docs/macos-bundle.md) for identity and install
options. The app also carries a small command line — `hanabi app <path>`
opens a folder in a new thread, `hanabi doctor` checks local data, and
`hanabi thread` reads and drives threads in JSON for scripts — which
Settings can put on your PATH. [`docs/COMMAND_LINE.md`](docs/COMMAND_LINE.md)
covers it.

## Connect a backend

Hanabi doesn't know about any particular service. It can talk to a generic
HTTP and SSE backend, or to a server that speaks its journal protocol over a
socket. Hosts, credentials, wire names, tracker addresses, and issue commands
all come from local configuration.

Start with [`docs/SERVER_API.md`](docs/SERVER_API.md). It describes the
smallest server that boots the app, both transports, the optional web
companion, and a conformance checklist. The local mock server in
[`tools/mock_server/`](tools/mock_server/) is a useful first target because it
exercises the real HTTP adapter offline.

[Butterfly](docs/BUTTERFLY.md) holds the services themselves. It's a small
separate process that the launches start for you, and it keeps the addresses
and keys outside the client, whether a service is a journal backend, Muse, a
model server on this Mac, or a second Butterfly on a studio machine whose
models fold into the same sidebar. Settings > Connection connects a new one
without editing JSON, and [chat providers](docs/CHAT_PROVIDERS.md) covers what
those conversations do once they're open.

## Plugins and stores

Hanabi ships with no store and no plugins of its own. Point Settings → Store
at a store you trust and it can browse that catalog, show you what a plugin
asks for before anything installs, and mount the plugin in the sidebar, in a
panel, or in picture in picture. A plugin is a web page with a small bridge
to the app, and it can only use what you granted.

The local reference store in [`tools/reference_store/`](tools/reference_store/)
runs the whole thing offline, Thread Notes included.
[`docs/STORE_API.md`](docs/STORE_API.md) is the contract for serving a store,
and [`docs/PLUGIN_API.md`](docs/PLUGIN_API.md) covers the page side: manifest,
placements, bridge, permissions, and lifecycle.

## Develop

```bash
zig build              # optimized app
zig build dev          # unoptimized app for editing
zig build unit         # unit, e2e, and perf executables
zig build core         # one library: core, client, or ui
zig build test-client  # one layer's tests: test-core, test-client, test-ui
zig build uitest       # scripted UI suite
zig build tab-fuzz     # randomized tab and pane moves
zig build gate         # full tests plus screenshot baselines
zig build --help       # every step
```

There's no CI, so the local gate matters. After a pull, run
`git submodule update --init --recursive`; the build checks the afterhours pin
before compiling and will stop with that command if the checkout is stale.

The deterministic screenshot set lives in `docs/screenshots/baselines/`, with
notes in its README. Performance measurements are under `docs/perf/`, and
[`docs/mock-knobs.md`](docs/mock-knobs.md) lists the fixtures and failure
injection the mock understands.

## License

MIT. Third-party libraries under `vendor/` keep their own licenses.
