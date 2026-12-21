# How long the tests take

This file records what the suite cost before anybody tried to make it
faster, and then what each change actually bought. The baseline came
first, on an untouched tree, because a speedup measured against a
number remembered afterwards isn't evidence.

## The baseline, 2026-12-20

Tree: `5dd1a4f8` (v0.2.0, commit 1890), a fresh clone, with the pinned
afterhours at `cc889090`. Machine: the laptop, an Apple M4 Max with 16
cores (12 performance, 4 efficiency), macOS 27.3, Apple clang
21.0.0, and zig 0.16.0 driving the build.

the laptop wasn't idle, and no honest reading of these numbers should
pretend it was. Load averaged about 4 to 6 through the build, the
unit run and the UI run; most of that was security daemons
(CrashPlan, Microsoft Defender, Santa, Cyberhaven), WindowServer,
and the reference app, with one other lane's `grep` and later its `clang++`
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
the same way), `test_perf.cpp` at 14 s, `journal_client.cpp` at
13 s in its heaviest flag set, `config.cpp` at 10 s and
`test_e2e.cpp` at 9 s. The same source appears under several flag
sets — unit `-O0`, perf `-O2`, app, with and without ARC, with and
without the e2e define — so `journal_client.cpp`,
`journal_auth.cpp`, `disk_cache.cpp` and `ws_socket.mm` each
compile four times. Links were cheap individually (the slowest was
453 ms) and there are just a lot of them.

One file didn't compile at all, and it still doesn't on this tree:
`tests/e2e/test_journal_real.cpp` has a `switch` that doesn't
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
| test-journal-local | 41.24 | [0] |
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
| faces-idle-gate | 0.40 | [1] |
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
its row says nothing about its real cost. `test-journal-local`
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

## After

100x wasn't reachable honestly, and the arithmetic in the baseline
already said why: the UI binary alone spent 164 s of serial work,
and a GPU doesn't scale the way cores do. What the suite got instead
is roughly ten times faster at the thing a person waits for, with
the same scripts deciding it.

the laptop got busier as the day went on, which makes these numbers
conservative rather than flattering. The baseline ran at load 4 to
6 with no other checkout compiling. The final runs happened at load
8 to 18, usually with another checkout's zig and clang in flight
beside CrashPlan, Defender and the rest of the security stack, and
waiting didn't produce a quiet window. The table gives the range
across repeated runs, and the multiplier uses the run closest to
baseline conditions.

| Phase | Baseline | After | |
|---|---:|---:|---:|
| Cold compile and link | 298.09 s | 169–196 s | 1.8x |
| No-op build check | 20.69 s | 1.87 s | 11x |
| Unit execution, 201/201 | 40.56 s | 3.38–5.53 s | 12x |
| Headless UI, 663/663 | 539.26 s | 46–56 s | 12x |
| Tab fuzz, 60/60 | 13.04 s | 7.87–14.3 s | 1.7x |
| The other 37 gates | 400.37 s | 211.30 s | 1.9x |

Unit, UI and fuzz together went from 592.9 s to about 57 s on the
best comparable runs, which is a little over ten times faster. The
final gate on the finished tree, under the heaviest load of the
day, was unit 201/201 in 4.91 s of execution, UI 663/663 in 56.10 s
of wall, and fuzz 60/60 in 13.28 s. The fuzz number shows what load
does here: the same command ran in 7.87 s earlier, because every
one of its frames renders on purpose and the GPU is shared.

### What bought it

The depfile filter was the build. Identifying the source from the
`-c` argument instead of trusting clang's first depfile entry cut
the depfiles from 251,671 lines to 6,999, and zig's workers stopped
queueing on an allocator mutex to hash the macOS SDK after every
compile. That's also why a no-op build went from 20.69 s to 1.87 s,
helped by fixing the real-backend test that hadn't compiled at all.
Cold builds didn't improve as much, because once the hashing went
away the compilers became the work again.

The UI runner was most of the rest. It imports the same supervisor
and classifier the bash runner spawned six interpreters per script
to reach, and it overlaps headless scripts across eight jobs.
Windowed scripts still run one at a time with nothing beside them,
since they open real windows and post real input. Inside the
harness, a wait frame now runs its full update and defers only its
Metal pass into the next rendered frame, which receives the
accumulated time. A pending or running command, a fresh screenshot,
a latency pixel probe and the click sweep all still render. A
typical script renders about 26 of its 114 frames now.

Unit tests overlap their executables, except `test_perf`, which
asserts CPU ceilings and therefore runs alone. The settings test
stopped rewriting a growing file 5,000 times while asserting
nothing about the intermediate writes, and `zig build unit` no
longer builds the shipping app first. In the broader gates, source
checkers overlap, screenshot-shaped gates poll every 20 ms instead
of every second, and the local round-trip shortens a retry window
it used to sleep out in full. Its five-second close bound stays
five seconds, because that bound is what the test is for.

### What didn't move

`src/main.cpp` is still the compile's critical path. Clang's time
trace puts 73 of its 92 seconds in the LLVM backend, most of that
optimising and inlining one module built from 83,000 lines of app
systems. A standard-library precompiled header barely moved a
heavy unit, `-O1` saved about a quarter and would mean testing
different codegen than the app ships, and Apple clang offers no
parallel backend for a single unit. Splitting the systems up may
still be worth doing, but each new unit pays the header-only UI
layer again, so it isn't the obvious win it looks like
(afterhours_gaps.md #648).

The UI suite's floor is now work nobody should remove casually. The
library dispatches one command per frame, so 12,172 commands plus
settles and retries mean on the order of 87,000 full update passes
(#646). Per script there's also about 22 ms of exec and dynamic
linking, graphics device creation that costs 20 ms alone and
roughly 130 ms when twelve processes ask at once, fonts, and a
`ps -ax` census that proves cleanup. Raising the pool from eight
jobs to twelve moved 47.4 s of runner wall to 46.0 s while the
median script got 43% slower, which is what a shared GPU and
security-daemon process scanning look like. Reusing processes
would need a world the library can tear down, and it doesn't have
one (#647), so the runner keeps one process per script on purpose.

The remaining gates are mostly measurement. The click sweep takes
37 s because it measures frame cost three times, source checks
take 39 s largely because the attachment gate runs the local
round-trip three times including its five-second bound, and the
bounds gate fell from 49.34 s to 13.80 s once it stopped sleeping
a second per scene. Fast screenshots went from 13.06 s to 4.41 s
the same way. The memory-scaling gate segfaulted in one second on
the final tree where load had killed it after 112 s in the
baseline, so neither row describes its real cost, and it wants
its own investigation.

### The checking didn't get weaker

The UI scripts weren't touched at all, which is the strongest form
of the argument: `git diff` over `tests/ui/` is empty, so the same
698 scripts, 12,172 commands and roughly 5,389 assertions run,
with the same 663 selected and the same 35 windowed scripts skipped
by headless-only policy. The unit suite runs the same 201
executables, and the one test that changed kept every assertion and
gained one. The fuzz runs the same 60 seeds and 1,680 moves.

Failure controls still fail. The harness gate now plants a leak as
well as checking for one: a fixture leaves a kept outbox record on
disk, the next script in the same suite asserts nothing was restored
for it, and then the gate runs that reader inside the writer's kept
home, where it has to fail naming the toast. The runner policy suite
passed in full, including hung scripts, grandchildren, double forks
and an unrelated bystander. The attachment gate rejected its
early-success mutant and recovered on revert, the click sweep went
red on 37 of 37 planted post-frame controls, the viewport gate
caught its planted full pass, and the source checkers caught all
eleven of their planted defects.

Two things were already red and stay red for the same reasons. The
resize-drive selftest's planted regression passed its gate in the
baseline and passes it now. Stale screenshots, bounds, allocations,
source parity and vocabulary, saved-view restart, ask contrast,
perf text, viewport bound, latency sweep, idle, digest, sidebar
scan, events and composer chrome all carried findings before any
of this work, and none of them changed character because of it.
