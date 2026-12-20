# How long the tests take

This file records what the suite cost before anybody tried to make it
faster, and then what each change actually bought. The baseline came
first, on an untouched tree, because a speedup measured against a
number remembered afterwards isn't evidence.

## The baseline, 2026-12-20

Tree: `5dd1a4f8` (v0.2.0, commit 1890), a fresh clone, with the pinned
afterhours at `cc889090`. Machine: Aspen, an Apple M4 Max with 16
cores (12 performance, 4 efficiency), macOS 27.3, Apple clang
21.0.0, and zig 0.16.0 driving the build.

Aspen wasn't idle, and no honest reading of these numbers should
pretend it was. Load averaged about 4 to 6 through the build, the
unit run and the UI run; most of that was security daemons
(CrashPlan, Microsoft Defender, Santa, Cyberhaven), WindowServer,
and Puffin, with one other lane's `grep` and later its `clang++`
compiles taking a core or three. No other checkout was compiling
during the cold build or the UI run. The picture changed during the
remaining gates: another checkout started a full build, load spiked
past 30, and the memory-scaling gate was killed outright. Those gate
times are therefore an inventory with rough sizes, not a precision
measurement, and the file says so where it matters. For the headline
phases — cold build, unit, UI, fuzz — the load was steady enough
that a repeat shouldn't move the answer by more than a few percent,
which is all the precision a 100x question needs.

### The headline numbers

| Phase | Wall | What ran |
|---|---:|---|
| Cold compile and link | 298.09 s | `zig build uitest-build tests-build` from no `.zig-cache` and no `output/` |
| The app on top of that | 87.03 s | `zig build`, sharing most objects with the UI twin |
| No-op `uitest-build` | 4.17 s | nothing to compile; zig proving it |
| No-op `tests-build` | 20.69 s | the same, plus one known-broken file failing again |
| Unit execution | 40.56 s | all 201 executables `run_by_default` names, in order, 201/201 passed |
| Headless UI | 539.26 s | 698 scripts = 663 selected + 35 windowed skipped; 663/663 passed |
| Tab fuzz | 13.04 s | 60 seeds × 28 steps at `--jobs 6`; 60/60 clean, 1,680 moves |
| Everything else `zig build test` runs | 400.37 s | 37 gates and checkers, under rising load; see below |

So the correctness suite a person waits for — unit, UI and fuzz,
with binaries already built — took **592.9 seconds**, just under ten
minutes. A cold tree added about five minutes of building before
that. Getting 100x would mean running the whole thing in about six
seconds, and the rest of this file is mostly about where that
arithmetic breaks.

### Compile and link

The cold build compiled 259 objects and linked 207 executables.
Zig's own summary put 433.8 s into compile steps and 17.4 s into
links, and the whole thing took 298 s of wall on 16 cores, which is
the first clue: a build system running clang in parallel should
have finished the compiles in well under a minute apart from its
critical path. Sampling the build runner showed why it didn't. One
clang was alive at a time while zig's worker threads queued on the
mutex of its debug allocator, capturing stack traces for allocations
made while hashing depfiles after each compile.

The depfiles were the size they were because `scripts/compile_object.py`
wasn't filtering any of them. That script exists to drop the macOS
SDK from clang's `-MD` output, and its header explains that the SDK
was 97% of the entries and most of a no-op build. But the filter
refuses to touch a depfile whose first entry isn't a kept file, on
the stated assumption that the source itself comes first. On this
toolchain clang puts `SDKSettings.json` first, through
`-fdepfile-entry`, so the check failed every time and the filter
quietly left clang's depfile alone — exactly the safe failure it was
designed to have, happening on every object. The result was 260
depfiles carrying 251,671 lines: 547 lines for a small unit test,
711 for `test_ui_clock` (which owns three files of its own), 2,232
for `sokol_impl.mm`. The unit test for the filter passed throughout,
because its fixture put the source first, the way the comment said
clang did.

By zig's step times, which include hashing what each compile
produced, the slowest objects were `src/main.cpp` at about 60 s for
the e2e variant (the app's own variant dominates the 87 s app build
the same way), `test_perf.cpp` at 14 s, `agentcloud_client.cpp` at
13 s in its heaviest flag set, `config.cpp` at 10 s and
`test_e2e.cpp` at 9 s. The same source appears under several flag
sets — unit `-O0`, perf `-O2`, app, with and without ARC, with and
without the e2e define — so `agentcloud_client.cpp`,
`agentcloud_auth.cpp`, `disk_cache.cpp` and `ws_socket.mm` each
compile four times. Links were cheap individually (the slowest was
453 ms) and there are just a lot of them.

One file didn't compile at all, and it still doesn't on this tree:
`tests/e2e/test_agentcloud_real.cpp` has a `switch` that doesn't
handle a new `Ask` enumerator, so `tests-build` exits non-zero even
though the 206 other executables link. Nothing in `run_by_default`
needs it, which is presumably why it's been allowed to rot, but it
means every no-op `tests-build` pays to fail that compile again.

### Unit tests

201 executables passed in 40.56 s, carrying about 1,020 `test_`
functions and 10,657 `CHECK`-like assertion sites in their first
sources alone. Two executables were most of it:

| Executable | Wall |
|---|---:|
| `test_settings` | 22.45 s |
| `test_wrap_count` | 2.26 s |
| `test_perf` | 0.48 s |
| everything else | ≤ 0.29 s each |

`test_settings` is 55% of the unit suite on its own. Its
`test_last_read_is_bounded` calls `set_last_read` 5,000 times, and
with auto-save enabled every call rewrites the whole settings file —
a file that grows to 73 KB — at `-O0`. The assertions are about the
bound and about which end survives; the 4,999 intermediate file
writes assert nothing. The rest of the suite is process startup and
small amounts of `-O0` work, run one executable at a time by a bash
loop on a 16-core machine. `zig build unit` also depends on the app
install, so a cold unit run builds the shipping app, main.cpp and
all, even though no unit test reads it.

### Headless UI

663 scripts passed in 539.26 s, and the app wasn't the problem.
Timing the test binary itself, with a tiny compiled wrapper in place
of `HANABI_UI_EXE` so the official runner stayed official, showed
163.56 s inside the binary and 373.09 s in the gaps between scripts.
The median script spent 212 ms running the app and then waited
537 ms for the runner to get to the next one.

That gap is process startup, repeated. For each script the bash
runner hashes the script, parses its `# env:` line with `sed` and
`xargs`, starts a Python supervisor, and afterwards starts
`classify_record.py` five separate times to read five fields out of
one JSON record. The supervisor polls `ps` for its child every
100 ms and takes a full `ps -ax` census when the child exits. Every
piece of that is defensible on its own — the supervisor's ownership
rules are careful and worth keeping — but none of it needs six
Python interpreters per script, and none of it stops scripts from
running at the same time.

Inside the binary, the slowest scripts were the ones that drive a
lot of frames or open big fixtures:

| Script | App wall |
|---|---:|
| `palette_lists_close_kept_tab_only_while_the_active_tab_is_pinned` | 1.43 s |
| `option_left_collapses_a_selection_to_its_start` | 1.09 s |
| `interaction_latency_budgets` | 0.91 s |
| `new_thread_gate0_latency` | 0.90 s |
| `pane_split` | 0.88 s |

The selected scripts carry 12,172 commands, about 5,389 of them
assertions, and 44,869 explicit `wait_frames` frames between them.
The harness adds a settle of at least 46 frames per script before
the first command, and the library's runner dispatches one command
per frame, so the suite runs on the order of 87,000 full frames —
update, layout, and a real Metal render of an 1100×760 surface —
before counting pending-command retries. Most of those frames are
waits, and during a plain wait nothing reads the pixels. A few
scripts do check pixels (`watch_ink`, `screenshot`), and those
frames have to stay real renders; the rest is where the time is.

### Tab fuzz

The fuzz was already the healthiest part of the suite: 60 sequences
at `--jobs 6` finished in 13.04 s, with 55 s of user CPU behind
them. Six jobs was a choice, not a limit anyone measured, and each
sequence still pays a fresh process, graphics init, fonts and the
46-frame settle before its first move.

### Everything else the gate runs

`zig build test` chains a lot more than the three suites above, in
order, on the stated grounds that the gates measure the machine and
two at once would measure each other. Run one at a time directly,
so zig's graph check wasn't paid 37 times, they took 400.37 s
together. Load rose sharply partway through, so treat the later
rows as sizes rather than measurements. Several were already red
on this tree for reasons that have nothing to do with speed: the
screenshot baselines are stale, the bounds and allocation gates
have real findings, source checks have parity and vocabulary
failures, and the latency sweep expects 24 arms where the suite now
measures 29.

| Gate | Wall (s) | Exit codes |
|---|---:|---|
| test-agentcloud-local | 41.24 | [0] |
| harness-gate | 2.16 | [0] |
| tab-persistence-gate | 1.08 | [0] |
| saved-view-restart-gate | 0.56 | [1] |
| verify-vendor-patches | 0.07 | [0] |
| chime-gate | 0.82 | [0] |
| ask-contrast-gate | 0.95 | [1] |
| measure-launch | 0.34 | [0] |
| launch-big-catalog-gate | 1.32 | [0] |
| perf-transcript-slope | 1.49 | [0] |
| perf-text-gate | 2.37 | [1] |
| find-gate | 2.16 | [0] |
| soak-gate | 1.40 | [0] |
| stress-resize-gate | 4.38 | [0] |
| pointer-gate | 7.31 | [0] |
| resize-drive-gate | 15.96 | [1, 1] |
| viewport-bound-gate | 5.68 | [0, 1] |
| latency-delay-sweep | 13.25 | [1] |
| alloc-gate | 6.71 | [1] |
| idle-gate | 0.35 | [1] |
| mm3-idle-gate | 0.40 | [1] |
| thinking-idle-gate | 0.49 | [0] |
| scaling-gate | 1.17 | [0] |
| memory-scaling-gate | 111.81 | [137] |
| scroll-gate | 4.22 | [0] |
| retire-gate | 1.79 | [0] |
| digest-gate | 3.81 | [0, 1] |
| home-scan-gate | 3.58 | [0, 0, 0] |
| subagent-index-gate | 0.80 | [0] |
| sidebar-scan-gate | 3.70 | [0, 1] |
| click-sweep-gate | 34.40 | [0, 0] |
| bounds-gate | 49.34 | [1] |
| validate-screenshots-fast | 13.06 | [1] |
| events-gate | 1.82 | [1] |
| atlas-gate | 0.37 | [0] |
| chrome-gate | 2.34 | [1] |
| source-checks | 57.66 | [1] |

Three of these deserve a note before anyone optimizes them. The
memory-scaling gate was killed after 112 s under the load spike, so
its row says nothing about its real cost. `test-agentcloud-local`
passed in 41 s, most of it apparently waiting on a socket callback
that the log says was still running after 5 s, more than once. And
source checks took 58 s partly because two checkers invoke
`zig build` themselves, which meant paying the depfile hashing
again inside a source check.

The screenshot-shaped gates also poll for their app with `sleep 1`
in a loop. A capture that finishes in 200 ms still costs a second
of wall before the script notices, which is most of what the bounds
gate and the fast screenshots were spending per scene.

## What won't be traded away

Speed only counts here if the suite still catches what it caught.
The bar for every change in this file is the same: the same scripts,
executables and seeds run, the same assertions decide them, nothing
that ran before gets skipped, failure controls still fail, and
scripts still can't see each other's state. A suite that's fast
because it stopped checking would be worse than the slow one, and
it would also be hard to notice, which is the dangerous part.
