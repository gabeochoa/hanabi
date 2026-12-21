# hanabi

A small, fast **native desktop client** for AI assistant conversations.
A single collapsible sidebar (smart views + folders) on the left, VS Code-style
tabs across the top, and the full transcript — with an inline composer — in the
main pane. Browse your threads, kick off new tasks, and reply inline with a live
token-by-token stream.

Built with **C++23**, the [afterhours](https://github.com/gabeochoa/afterhours)
ECS + immediate-mode UI framework, and **Sokol** (Metal on macOS) for rendering.

<!-- screenshot goes here -->

## Features

- **Collapsible single sidebar.** One sidebar with two states: a folded thin
  rail (icon-only smart views + collapse/expand toggle) and an unfolded full
  state (brand + search + New task + Settings + collapse; smart-view list with
  counts; folders; recent; a low-signal collapsed Archived section). The width
  animates with a smoothstep ease. Toggle via the header button **or Cmd+B**.
- **Tabbed chat panels.** Clicking a thread opens it in a tab (or focuses the
  existing one); an active-tab accent underline, per-tab close (×), and **Cmd+W**
  to close the active tab. Switching tabs swaps the transcript.
- **Tab persistence.** The open tab set and the active tab are saved and
  restored across launches.
- **One interactive composer.** A persistent composer at the bottom of the
  transcript, and the same one on the New Thread landing page — every entry
  point (`+` / Cmd+N / the sidebar / `/new` / the global hotkey) opens that one
  surface, so there is no second composer to fall behind the first. Type a
  reply and **Send** to continue an open thread, or start a new one from the
  landing page. Escape protects a draft in two steps, and a create the server
  refuses hands the exact text and files back with a Retry. Replies stream back **live,
  token-by-token** — the assistant bubble appears immediately and fills in as
  tokens arrive, with a *thinking… / streaming…* affordance. Works fully offline
  against the mock; a config-driven SSE adapter drives it against a real backend.
- **In-app device-code login.** Point hanabi at a real backend without pasting a
  token: an in-app device-code flow shows a short code + a verification URL,
  polls until you approve in your browser, then persists the token (mode 0600,
  git-ignored). Entirely opt-in and config-driven — the zero-config mock needs
  no auth.
- **Menu-bar extra.** A native `NSStatusItem` shows the blocked-on-you count
  (`✦ N`) with a dropdown: Show hanabi, New task…, Quit — ambient presence
  without opening the window.
- **High-signal rows.** A row shows a status glyph + bold title **only** when
  it's blocked, needs you, review, or done — with a dedicated *shape* per state
  (red triangle blocked, green diamond review, dot done). Self-running threads
  are dimmed and calm; parked/archived are greyed; scheduled/cron rows are muted
  with a distinct repeat glyph. The status bar shows the blocked-on-you count.
- **Starred threads.** Star any thread from its sidebar row; stars persist across
  launches and surface in the Starred smart view.
- **Smart views.** Home (a digest grouped waiting-on-you → finished →
  self-running, each header color-coded by state), Blocked, Review, and Starred —
  each swaps the main pane. Plus user folders + Archived.
- **Native icons.** A single Lucide (ISC) spritesheet — one replaceable
  `resources/icons/icons.png` atlas, tinted per theme at draw time.
- **Native macOS menus and customizable shortcuts.** Bundled builds install real
  File, Edit, View, Window, and Help menus. Settings includes a keyboard recorder
  for safe application commands; it rejects reserved or conflicting chords with
  an explanation, persists overrides, restores defaults, and updates menu key
  equivalents and command-palette hints immediately.
- **Light / dark theming.** All colors flow from a single swappable token set
  (`src/ui/theme.h`), switchable at runtime and persisted. Dark by default.

## Design

Hanabi talks to a data source through a small, backend-agnostic `Client`
interface (`src/api/client.h`). Two implementations ship:

- **`mock`** *(default)* — deterministic, in-memory sample data (a spread of
  thread states so smart views / folders / high-signal rows all have real
  content to render). The app builds and runs standalone with **no
  configuration and no network access** — including interactive replies and
  live streaming, simulated locally.
- **`http`** — a generic REST adapter. It has **no service baked in**: the base
  URL, auth token, request/chat/stream/auth paths, and even the JSON field names
  it reads are **all supplied at runtime** via a config file or environment
  variables. Nothing about any particular backend is compiled into this
  repository. The high-signal attention model degrades to a calm/unknown state
  when the backend doesn't supply one.

Every capability sits behind that one seam: browse (`list_sessions` /
`get_session`), kick off (`create_session`), reply (`send_message`), stream
(`send_message_streaming`), and authenticate (device-code flow) all have a
zero-config mock implementation and a config-driven http one. This keeps the app
useful out of the box and lets you point it at whatever backend you like without
touching the code.

[`docs/SERVER_API.md`](docs/SERVER_API.md) is the contract for building that
backend: the smallest server that boots the app, the generic HTTP adapter,
the full journal protocol behind the socket backend, and a conformance
checklist. No particular service is named there either.

## Build

Requires [Zig](https://ziglang.org) 0.16 (`brew install zig`) as the build
driver, Apple's `clang++` from the Xcode command-line tools as the compiler
(the same compiler and libc++ every screenshot baseline was captured against;
`build.zig` says why zig's own clang is not used), the Metal frameworks that
come with it, and, for https backends, Homebrew OpenSSL (`brew install
openssl@3`, detected automatically).

```bash
git clone --recurse-submodules <this-repo>
cd hanabi
zig build              # ./output/hanabi.exe + output/resources, optimised
zig build dev          # the app unoptimised in output/dev/, for editing and looking
zig build dev-uitest   # the scripted harness unoptimised, in output/dev/ too
zig build run          # build the dev app + launch it (.settings.json, then .env; mock without either)
zig build run-mock     # build the dev app + launch it against the offline mock
make live               # build the dev app + launch it against the live socket backend
zig build app          # a self-contained TLS-enabled output/Hanabi.app
zig build verify-app   # validate identity, signature, resources, runtime libraries
zig build install-app  # install/update ~/Applications/Hanabi.app + register it
zig build uninstall-app
zig build test         # unit + e2e + perf, the scripted-UI suite, every gate,
                       # the fast screenshot subset, source checks -- in order
zig build --help       # every step, with what it does
scripts/build_sanitized.py  # ASan+UBSan app and harness (docs/SANITIZERS.md)
scripts/tab_fuzz.py    # randomized tab moves against the harness, by seed
scripts/pane_zoom_restart.sh  # two processes: a zoomed cell reopens zoomed
scripts/interactive_soak_gate.py  # the pre-push ASan+UBSan soak at real scale
```

The optimised outputs land under `output/` at the paths the gate scripts
read (`output/hanabi.exe`, `output/hanabi_uitest.exe`, `output/tests/<name>`).
Interactive builds -- `run`, `run-mock`, `live`, `dev` -- are unoptimised and
land in `output/dev/` instead, so a gate script run by hand can't measure the
dev binary by accident; gates reached through zig also check the mode stamped
into the binary and refuse anything that isn't `-O2` (or sanitized, when the
whole build is). `make live OPT=2` is there for when speed itself is the thing
being looked at.

`make live` is `run` for a real review, where sample data would waste the
session: it takes a socket endpoint from your gitignored `.settings.json`,
with no exports to remember, and falls back to the `HANABI_JOURNAL_*` environment
only when there's no file ([`docs/SERVER_API.md`](docs/SERVER_API.md) section
5.1 is the contract). It doesn't read `.env`, and it selects that endpoint
outright so a stored token, a remembered Mock choice, or a config file can't
quietly pick another one. A malformed file or anything required that's
missing or unusable stops it before the build, with the field named —
there's no mock fallback in this path, because the mock renders a plausible
spread of threads and an afternoon spent reviewing it looks exactly like the
real thing. `run` keeps the opposite behaviour on purpose, since the
zero-config default has to launch something.

The same `.settings.json` can name a `"layout_file"` to open at startup —
another client's windows, splits and tabs, read-only, with everything Hanabi
saves going to its own store. A layout carries no appearance, so the same
file also takes the look -- theme, backdrop and shader preset, text scale,
icons, and a theme per thread -- and an unchanged file can't undo a change
you later make in Settings. [`docs/layout-import.md`](docs/layout-import.md)
has the path rules, the keys, and what's approximate.

**Scripted-UI launch policy.** `scripts/run_ui_tests.sh` decides once, before
any fixture is read, what it may launch, from `HANABI_UI_POLICY`:
`headless-only` (the default) runs every script against the headless backend
and **skips** a script that declares a windowed run (`# env:
HANABI_E2E_WINDOWED=1`) with that reason -- never runs it headless in its
place, never opens a window; `all` is **unrestricted execution and includes
the windowed/native scripts**, which open real windows and post real input,
so it is for an explicit grant only. A script's mode comes from its own
`# env:` line and nothing else: an inherited `HANABI_E2E_WINDOWED` or
`HANABI_E2E_HEADLESS_ONLY` in the invoking shell, a fixture that names a
policy key, two `# env:` lines or a key declared twice are configuration
errors -- refused, recorded, and the run exits non-zero. Under
`headless-only` the binary is launched with `HANABI_E2E_HEADLESS_ONLY=1`,
and `src/launch_policy.h` refuses inside the process, right after argv is
parsed, every entry but `--e2e <script>` without `HANABI_E2E_WINDOWED` -- a
windowed e2e, `--screenshot`, a bare launch -- and once more at the one call
that creates the window. Every run writes a manifest (one JSON record per
script: declared and effective mode, decision and reason, rc and result, the
`Gfx init:` cross-check, the executable's and the script's hashes, the source
head) to `/tmp/hanabi_uitest_manifest.jsonl` (`HANABI_UI_MANIFEST=`), and the
totals it prints are counted from those records. Every launch runs under
`scripts/lib/supervise.py`: the binary starts in its own session (its group id
is its pid), is held unreaped until every teardown signal has gone to the
GROUP -- so the kernel keeps the pid and group id reserved for the whole
teardown and no stranger can be reached by a recycled number -- and is then
waited exactly once. The supervisor's record (signals sent, group members
observed at each step, processes left in the group, descendants observed to
have left the session) rides each script's manifest line and the run ends
with a `cleanup` record; any non-empty leftover list prints `CLEANUP
UNCERTAIN`. A clean cleanup means *nothing observed* in one census after the
final signal -- a descendant that left the session and was reparented to init
is untraceable and unreported, by design -- never "no processes left". `scripts/run_ui_policy_tests.sh`
proves the policy against a stub executable that opens nothing;
`tests/runner_policy/launch_policy_check.cpp` is the in-process predicate's
standalone check.
Every object is its own node with a depfile, cached by content, and every
executable that links the same command shares that one node: an edit to a
header rebuilds exactly the objects that include it, a new commit rebuilds
only `build_stamp.cpp` (three lines) and relinks, and a no-op build compiles
nothing. The depfiles name the headers this project owns -- the repo, the
generated branding header, OpenSSL -- and not the macOS SDK's, which were
97% of their entries and most of what zig spent a build opening and hashing
(`scripts/compile_object.py` says why `-MMD` is not the answer here). An
Xcode or SDK update therefore does not by itself recompile the tree, just as
it never changed the cache key of the compiler doing the compiling: run
`make clean` once after one. Everything that RUNS -- a test,
a gate, a capture -- runs every time it is asked for; nothing is served from
the cache.

Warnings are errors (`-Dwerror=true` is the default). The project's own
sources are held to `-Wall -Wextra -Wpedantic` with the six named
suppressions the makefile always carried for patterns in the vendored headers
(`app_warnings` in `build.zig`: deprecated-volatile, missing-field-initializers,
c99-extensions, unused-function, sign-conversion,
deprecated-literal-operator); the tests to `-Wall -Wextra` with two
(deprecated-literal-operator, sign-conversion). Vendored
headers come in through `-isystem` and are not diagnosed (the one vendored
`.cpp` is compiled through `src/afterhours_files.cpp` for the same reason;
the library defect that made it necessary is `afterhours_gaps.md` #593, with
a proof patch). `-Dwerror=false` shows a warning instead of stopping on it --
a compile's stderr is printed either way -- while you work on it; the suite
does not accept it.

**After a `git pull`, run `git submodule update --init --recursive`.** A pull
moves hanabi without moving `vendor/afterhours`, and hanabi is written
against the commit it pins, so a stale vendor is missing whatever the new
code calls. The build checks the pin before it compiles anything and stops
with that command if the two disagree, rather than reporting it as a C++
error in whichever header happens to want the new API first. Working on the
library on purpose is not blocked: a dirty vendor at the pin builds with a
warning, a staged pin bump (`git add vendor/afterhours`) is the new pin, and
`-Dallow-vendor-mismatch=true` (or `HANABI_ALLOW_VENDOR_MISMATCH=1`) builds
against whatever is checked out. A tarball or export with no git metadata
has no pin to check and builds as it is. `zig build check-vendor` runs just
the check.

The dev steps are the ones to iterate with. A one-line edit rebuilds the
unit that owns it rather than the whole app, so it's seconds rather than a
minute, and the gates still build and measure the optimised binary however
the last build left `output/` ([`docs/perf/BUILD_SPEED.md`](docs/perf/BUILD_SPEED.md)
has the numbers and what wouldn't move).

Options: `-Dtls=false` for an HTTP-only build with no OpenSSL dependency
(`-Dtls=true` requires it), `-Dopt=0` for an unoptimised app,
`-Dfull-debug=true` for full DWARF in the optimised app (the default line
tables still resolve inlined code through `atos`; variables need this, and
`-Dopt=0` already implies it), `-Dapp-name=`
`-Dbundle-id=` `-Dexecutable-name=` `-Durl-scheme=` for an alternate identity.
`make <target>` still works: the makefile is a forwarder to the step of the
same name (`zig build test` runs `zig build test`).

## macOS app bundle

`zig build app` produces `output/Hanabi.app` with the default bundle identifier
`io.github.gabeochoa.hanabi`. The four defaults live only in
`resources/macos/branding.json`; `zig build app -Dapp-name=Ember
-Dbundle-id=io.github.gabeochoa.ember -Dexecutable-name=ember -Durl-scheme=ember`
builds an isolated alternate identity. It includes resources plus the OpenSSL
dylibs used by the TLS build, uses macOS Keychain roots for certificate
verification, and is ad-hoc signed so its local bundle seal and identifier can
be verified. It is not Developer ID signed or notarized.

Building does not install or register anything. `zig build install-app` copies
the verified app to `~/Applications/<app_name>.app` and registers it with
LaunchServices; `zig build uninstall-app` unregisters and removes only an app at
that path with the resolved display name and bundle identifier.
`APP_INSTALL_DIR=/path/Name.app` in the environment overrides the destination.
`zig build register-app` / `zig build unregister-app` manage the build output
directly for local verification.

The bundled app requests notification permission on its first windowed launch.
The developer executable and every headless screenshot/test path remain
non-bundled no-ops for notifications and Spotlight. See
[`docs/macos-bundle.md`](docs/macos-bundle.md) for diagnostics and verification.

## Before you push

There is no CI for this repo — the remote is a plain GitHub repo with no
workflows, so nothing runs the tests when a commit lands. The gate is local:

```bash
zig build gate          # tests + screenshot baselines; a few minutes
zig build install-hooks # optional: run the gate automatically on git push
```

`zig build gate` runs both halves even if the first one fails, so one run tells you
everything that is wrong. When a screen has drifted from its committed
baseline, the evidence is written to `test-failures/`: the baseline, the fresh
capture, a diff image with the changed pixels in red, and `summary.json`. See
`docs/screenshots/baselines/README.md` for what to do with it.

## Configuration (optional)

By default the app runs on the zero-config `mock` backend (offline sample data,
no network). To point it at a real REST backend you have two options — a **config
file** (easiest) or **environment variables**. If both are present, env vars
override the file.

### Option A — config file (recommended)

Copy the template and fill in your values:

```bash
mkdir -p ~/.config/hanabi
cp docs/config.example.json ~/.config/hanabi/config.json
$EDITOR ~/.config/hanabi/config.json    # set api_base_url + token
```

That's it — no environment variables needed. The app reads
`~/.config/hanabi/config.json` (or `$XDG_CONFIG_HOME/hanabi/config.json`, or a
path given by `$HANABI_CONFIG`) at startup. A real `config.json` is git-ignored
so a token can never be committed. Delete the file (or set `"backend": "mock"`)
to go back to offline sample data. See `docs/config.example.json` for every key.

### Option B — environment variables

Every config key also has an env var, which overrides the file:

| Variable | Meaning | Default |
|---|---|---|
| `HANABI_CONFIG` | path to a config JSON (overrides the default location) | *(auto)* |
| `HANABI_BACKEND` | `mock` or `http` | `mock` |
| `HANABI_API_BASE_URL` | base URL, e.g. `https://example.test/api` | *(none)* |
| `HANABI_TOKEN` | bearer token (never logged or stored) | *(none)* |
| `HANABI_SESSIONS_PATH` | path for the session list | `/sessions` |
| `HANABI_MESSAGES_PATH` | transcript path template (`{id}` placeholder) | `/sessions/{id}/messages` |
| `HANABI_CHAT_PATH` | POST path for kickoff/reply (`{id}` for reply) | *(opt-in)* |
| `HANABI_STREAM_PATH` | SSE path for a live streamed reply (`{id}`) | *(opt-in)* |
| `HANABI_AUTH_*` | device-code endpoints/fields (`DEVICE_PATH`, `TOKEN_PATH`, `CLIENT_ID`, `SCOPE`, …) | *(opt-in)* |
| `HANABI_FIELD_*` | JSON field-name overrides (`ID`, `TITLE`, `UPDATED_AT`, `STATUS`, `PREVIEW`, `MESSAGES`, `ROLE`, `TEXT`, `CREATED_AT`, `BLOCKS`, `BLOCK_TYPE`, `BLOCK_CONTENT`, `BLOCK_TEXT_TYPE`, `PROMPT`, `EVENT_*`) | generic names |

If `http` is selected but no base URL is set, the app cleanly falls back to the
`mock` backend.

The mock's own knobs (fixture seeds, failure injection, holds, the send
journal) are listed in `docs/mock-knobs.md`, generated from the source by
`scripts/mock_knobs_table.py`.

### HTTPS backends use TLS by default

When Homebrew OpenSSL is installed, a plain `zig build` builds HTTPS support.
Use `-Dtls=false` only for a dependency-free portability or offline build:

```bash
zig build               # TLS on when OpenSSL is present
zig build -Dtls=false   # explicit HTTP-only build
zig build -Dtls=true    # require an explicit TLS build (refuses without OpenSSL)
```

The two modes are separate cache entries, so switching recompiles only what the
define reaches and switching back is free. Without
OpenSSL, the default remains an HTTP-only build and an HTTPS configuration
reports a clean error instead of connecting or crashing.

Nothing about any endpoint or credential lives in this repository — real values
stay in your local (git-ignored) `config.json` or your shell.

## Layout

```
src/
├── api/          # backend-agnostic client interface + mock/http adapters
│   ├── client.h            # the Client seam (list/get/create/send/stream/auth)
│   ├── mock_client.h       # zero-config offline sample data (+ mock stream)
│   ├── http_client.*       # generic REST adapter (config-driven; SSE parser)
│   ├── auth.*              # device-code login state machine (pure, testable)
│   ├── token_store.*       # persist the acquired token (mode 0600, ignored)
│   └── config.*            # file + env config (nothing baked in)
├── ecs/          # entities, components, and per-frame systems
│   ├── loader_system.h     # async data loading + streamed-reply token drain
│   ├── layout_system.h     # panel geometry + sidebar collapse animation
│   ├── sidebar_system.h    # collapsible sidebar (smart views, folders, rows)
│   ├── tab_bar_system.h    # VS Code-style closable tabs + tab flow/restore
│   ├── main_pane_system.h  # smart-view digests + transcript + composer
│   ├── new_thread.h        # the one New Thread surface every entry point opens
│   ├── settings_system.h   # settings overlay (theme toggle)
│   ├── auth_system.h       # device-code login overlay
│   └── status_bar_system.h # bottom bar (backend + blocked count)
├── ui/           # theme (swappable light/dark tokens) + presets + icon atlas
├── util/         # small helpers (formatting, process)
├── menubar.*     # native NSStatusItem menu-bar extra (Obj-C++)
└── settings.*    # persisted window/tabs/theme/starred state
```

## License

MIT. Third-party libraries under `vendor/` retain their own licenses.
