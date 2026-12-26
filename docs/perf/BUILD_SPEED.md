# How long the build takes

`TEST_SPEED.md` ended with a ceiling it couldn't go under: `src/main.cpp`
was one translation unit holding 83,000 lines of app systems over a
header-only UI layer, and clang spent 73 of its 92 seconds in the LLVM
backend. This is what happened when that unit got split, what the split
actually bought, and why the honest answer to "make it a hundred times
faster" depends entirely on which build you mean.

The short version is that a clean build can't be a hundred times faster,
because clang has minutes of genuine optimising to do and a 16-core machine
can only overlap so much of it. A one-line edit is a different question.
That build was never paying for the line; it was paying for everything
around it, so it had a lot more to give back.

## The numbers

the laptop, an Apple M4 Max with 16 cores, Apple clang 21.0.0 and zig 0.16.0, at
`87327539` for the baseline. The machine wasn't idle for any of this and the
file won't pretend otherwise. An earlier baseline run under load averages of
56 to 108 put a clean build at 596 seconds, which says something true about
shared laptops and nothing useful about the build, so the table below comes
from a quieter window with the baseline and the finished tree measured back
to back. The baseline started at load 4.6 and the finished tree at 6.4 to
13.2, which makes these numbers conservative rather than flattering if it
makes them anything. Where the finished tree ran twice, the table gives the
range.

| Build | Before | After, `-O2` | After, `zig build dev` |
|---|---:|---:|---:|
| Clean app, no cache and no `output/` | 91.2 s | 72.8–78.2 s | 33.1–35.4 s |
| One changed padding constant in the tooltip | 71.1 s | 10.2 s | 4.2 s |
| The same in the sidebar | 71.0 s | 16.0–16.1 s | 7.3–7.7 s |
| The same in the main pane | 77.3 s | 28.9 s | 10.6 s |
| Scripted-UI twin on top of a built app | 133.8 s | 66.3–76.2 s | 31.0 s |
| Every test executable, cold | 82.7 s | 66.1–86.0 s | — |
| No-op app / uitest / tests | 0.8 / 0.9 / 1.4 s | 1.1–1.4 / 1.2 / 1.5 s | 1.1 s |

So a clean optimised build got about a fifth faster, the scripted twin
roughly halved, and an ordinary edit went from over a minute to a few
seconds in the dev build — seventeen times faster for a small system, ten
for the sidebar, seven for the transcript itself. The test executables are
the one row where wall clock wouldn't settle: the two finished runs straddle
the baseline because load spiked through the second one, and the steadier
measure is compiler CPU, which fell from 512 to 474 seconds for the same
cold set. A no-op build got a few tenths slower, which is the graph having
more nodes to prove cached. That's a fair trade, and it's worth saying out
loud rather than rounding it away.

## What bought it

The systems compile apart now. `main.cpp` registers them through factories
in `ecs/system_units.h`, and each unit file includes the headers it owns —
the main pane alone, the sidebar and settings and loader and tab bar alone,
the smaller systems grouped by the state they already share. The scripted
commands went the same way, into a unit that's empty in a shipping build,
because 6,000 lines of test vocabulary had no business in the app's biggest
file. Element cards split out of the transcript too, since the renderer
already had a one-call seam and the main pane is still the longest unit
without them.

Splitting alone wasn't enough, and `TEST_SPEED.md` had already said why: the
shared floor costs about seven seconds of frontend per unit, so ten units
pay it ten times. An empty file including nothing but `ecs/ui_imports.h`
traced at 8.0 seconds, 7.3 of them frontend, with 2.6 seconds in pending
template instantiations and 4.7 in parsing. The build precompiles that floor
once per flag set now, templates instantiated, and hands it to the units and
to `main.cpp`. Nothing goes into the prelude that a system doesn't already
read, because a header in there that only two units need would rebuild the
other eight whenever it changed.

Two smaller couplings were worth cutting on the way through. The library's
UI registration lived as inline functions in `ui_context.h`, and an inline
function that calls a template instantiates it in every unit that merely
includes the header, so every unit was building the render and layout
bridges whether it registered anything or not. Those definitions live in
`ui_context.cpp` now. And a few headers were included for one small thing:
the sidebar compiled the whole settings sheet for a pane list and a width,
the frame loop compiled the tooltip system for one bool, and `main.cpp`
compiled the mock fixture to print two counters.

The tests had a quieter version of the same problem. `-fobjc-arc` went across
a whole test link, where clang ignores it entirely on a C++ file but the
build graph can't know that, so the cache and settings objects each compiled
twice at `-O0` depending on whether the test beside them needed a socket.
Test include paths differed from the app's by one directory, which was enough
to recompile the whole API for `test_real`. Both are said the app's way now,
and the standard library is precompiled for the unit tests, where it measured
at about a tenth of a typical test's compile.

## The dev build

`zig build dev` and `zig build dev-uitest` build the same binaries to the
same paths at `-O0` with line tables. The default stays `-O2` on purpose.
The perf gates and the screenshot baselines measure and photograph the
installed binary, and `docs/SANITIZERS.md` already records what `-O0` does
to the harness, so making it the default would trade a compile somebody
waits for against numbers everybody trusts. Someone editing a constant and
looking at the result isn't measuring anything, though, and they shouldn't
pay the optimizer for it. The gates can't accidentally measure a dev binary
either, since they depend on the install steps and those reinstall `-O2`.

`-Dopt=0` already existed and wasn't this. It restates the whole graph and
implies full DWARF, because asking for an unoptimised app that way usually
means sitting in it with a debugger. Debug info turned out not to be much of
the bill in any case: the app already carried line tables rather than full
DWARF, and dropping to `-g0` saved about five percent on the units measured.
The unit tests keep full `-g`, where a debugger can use it.

An inline-threshold experiment didn't make the cut, and it's worth recording
so nobody repeats it under load and believes the first number. Lowering
`-inlinehint-threshold` looked like a third off the main pane when the
machine was busy, and 3 to 10 percent when it wasn't, with frame cost
unchanged to within 0.3 percent either way. A few percent of compile isn't
worth a shipped codegen flag that only this project carries.

## What the split nearly broke

The audit that `TEST_SPEED.md` asked for found shared state in good shape and
one real bug hiding behind it.

There are no namespace-scope statics and no anonymous namespaces in `src/`
headers. Shared state sits in inline functions and class methods, which keep
one definition however many units include them, and the objects agree: across
the finished unit objects, the only duplicated internal-linkage data symbol
is the library's `imm::default_component_size`, which nothing ever writes
(afterhours_gaps.md #650).

Initialization order was the bug. The theme's token sets are inline
variables, and one of them was reached through a pair of inline references
while the active palette copied `kDark` outright. Within one unit those
initializers run in the order they're written, so it all looked fine for as
long as the systems lived in `main.cpp`. Across units there is no order, the
linker chose a different sequence, and the app segfaulted before main on
`--version`. Those values are asked for by name now, through function-local
statics that are built by whoever asks first, and
`scripts/check_header_state.py` holds both rules in source checks with its
defects planted in a selftest. Registration order didn't move either, which
matters because component ids are handed out on first use.

## The checking didn't change

Reorganizing files shouldn't move behaviour, so the proof is the suite rather
than an argument about linkage. On the finished tree, unit tests pass 202/202,
the headless UI suite passes 670/670 of its 705 scripts with the same 35
windowed ones skipped, and the tab fuzz is 60/60 clean over 1,680 moves.

Screenshots needed a direct comparison, since the committed baselines were
already stale and both trees fail them the same way. The same ten fast scenes
captured from the baseline and from this tree are pixel-identical except for
the version string in the corner, which carries the commit count and hash:
387 differing pixels in a scene, all of them inside that one line, and two
scenes identical outright. Nothing about the baselines changed because files
moved.

## What's left

The main pane is still 20,000 lines and still the critical path, at about 29
seconds alone at `-O2` in quiet conditions, with roughly three quarters of it
in the backend and the inliner the largest single pass. Splitting it further
means moving methods out of the class rather than finding another seam like
the element cards, and that's a refactor somebody should do because the file
is too big, not as a build trick. The socket client and the config unit are
the next largest, on header-only HTTP and JSON and the mock fixture
respectively. What the library itself charges every unit — the UI layer, the
input system, autolayout, the drawing helpers — is filed with its time-trace
numbers as afterhours_gaps.md #651, next to #648, which asked for a compiled
core in the first place. This work is the workaround that entry said might
not be an obvious win. It was, but only with the prelude precompiled; without
that, the units would mostly have been a way to pay the same floor ten times.

## The interactive build, December 2026

The section above left `-O2` as the default on purpose, and that was the
right call for `zig build` and the wrong one for `make live`. Launching the
app against the live backend to look at an edit depended on the install
step, so it paid the optimizer for a binary nobody was measuring, every
time. The dev steps existed; they just weren't what anyone's fingers typed.

`run`, `run-mock` and `live` build the `-O0` app now, and it lands in
`output/dev/` rather than sharing `output/hanabi.exe`. That separation is
what makes the change safe, and it's worth saying which accidents it closes.
A gate reached through zig was already honest — zig notices the installed
file changed under it and reinstalls the optimised binary from cache, which
I checked by copying the dev binary over the optimised path and watching a
gate restore it. A gate script run by hand had no such luck, and the docs
spell several of them that way. Now it finds the `-O2` binary or refuses
because there isn't one yet. An explicit `-Dopt=0` still puts an
unoptimised app at the optimised path, since somebody asked for a debugger
build, so gates also read the mode stamped into the binary and refuse
anything that isn't `-O2`, or sanitized when the whole build is. The
latency gate turned out not to depend on the harness it measures at all; it
does now.

### What it costs now

the laptop again, and the machine wasn't quiet for any of this either — other
lanes were compiling and rendering throughout, with load averages between
11 and 47 depending on the run. The table gives the load at the start of
each build rather than pretending these are laboratory numbers, and it
gives compiler CPU beside wall clock because CPU is the steadier of the two
when neighbours are involved. The baseline is `9be96642` in its own clone. Its clean `make live` number is
the clean `zig build` it depended on, since the old script would have
launched the real window; the newer one is a literal clean `make live` with
the launch stubbed through `HANABI_EXE`.

| Build | Before | After |
|---|---:|---:|
| One padding line in the composer, the `make live` path | 88.4 s wall, 67 CPU-s (load 23) | 5.9 s, 6.5 CPU-s (load 12) |
| The same edit, dev build both times | 11.3 s, 11.5 CPU-s (load 24) | 5.9 s, 6.5 CPU-s (load 12) |
| One line in a sidebar row, dev | — | 11.4 s, 10.8 CPU-s (load 33) |
| Clean `make live`, no cache and no `output/` | 119.3 s, 594 CPU-s (load 18) | 44.5 s, 334 CPU-s (load 11) |
| Clean dev build alone | 50.1 s, 272 CPU-s (load 21) | 44.5 s, 334 CPU-s (load 11) |
| Clean `zig build` at `-O2` | 119.3 s, 594 CPU-s (load 18) | 110.0 s, 778 CPU-s (load 11) |
| No-op dev build | — | 5.2 s (load 27) |

The honest reading is that the interactive path got dramatically faster and
a clean build didn't, much. Clean wall clock improved a little while clean
compiler CPU went up by roughly a quarter, because more units and more
preludes mean the same headers get read more times in total, just by more
cores at once. The loads also favour the newer numbers, so I wouldn't
defend the clean wall-clock difference as more than "not worse, and the
critical path is much flatter." What changed for real is that no single
unit dominates any more, and an edit rebuilds the thing you edited.

The five slowest translation units at `-O2`, measured by recompiling each
command from the build with four jobs running, are
`main_pane_rows_unit.cpp` at 22.5 CPU-seconds, `sidebar_unit.cpp` at 18.2,
`journal_client.cpp` at 15.8, and then the two big preludes at 15.7 and
15.2. The main pane used to be roughly twice the next unit; now the whole
top of the list sits within about 50% of each other. The socket client is
the one heavy unit left intact, because its anonymous-namespace helpers are
shared across the file and splitting it properly means designing an
internal header, not moving methods.

### Where the units came from

The main pane's large render methods live in five units grouped by what
they draw, with the composer alone because it's 3,600 lines of one
function. The sidebar, settings, loader and tab bar got the same treatment,
the artifact viewer and memory page stopped riding along with the companion
pane, and the mock fixture stopped being compiled by `config.cpp`. Helpers
under about forty lines stayed in their headers throughout. There's no LTO
here, so moving a helper that's called per line would trade inlining in the
shipped binary for a build saving nobody could feel.

Splitting alone would have been a trade rather than a saving, for the reason
the first half of this file gives: every new unit parses the floor again.
The depfiles showed ten of eleven system units parsing afterhours'
text-input plugin on top of their prelude, so that's in the system prelude
now, along with the icons, clipboard and UI clock. Preload, the UI
registration and the font system had no prelude at all and each parsed Sokol
from scratch; nine units parsed nlohmann/json separately and three of them
cpp-httplib with OpenSSL behind it. Each group has its own prelude rather
than one bigger one, and `tab_model.h` stays out of all of them despite
reaching nine units, because hanabi edits it constantly and a header in a
prelude rebuilds the prelude before its users instead of letting them
rebuild side by side. The main pane's own header is precompiled for its five
units, which took the composer from 13.8 to 7.8 CPU-seconds; editing that
header does rebuild the prelude first, so the file says so where someone
would look.

### Does the cache hit across pulls

Yes, in the same clone, and I checked the shapes that matter rather than
assuming. Touching files without changing them hits everything, because zig
hashes contents. A commit that only moves HEAD recompiles the three-line
build stamp and relinks. A simulated pull changing one leaf unit compiled
two things — that unit and the stamp — with 54 clang steps cached. A comment
in `components.h` rebuilt 25 and cached 31, which is the honest price of a
header half the app includes; the API, native and library units didn't move.

Two limits are worth knowing. Switching branches back and forth recompiles
the changed files every time, because zig keeps one manifest per step and
the returning contents aren't remembered. And a shared cache directory
doesn't help a second clone, since the compile commands carry absolute
paths for the checkout, its vendor tree and the force-included config, so
the preludes recompile immediately. Fixing that means relative paths
throughout the graph plus a shared cache the lanes agree on, which is a
bigger change than this one and shouldn't be smuggled into it.

One cost isn't the compiler's. The dev app starts slower than the optimised
one — a headless mock capture took 2.2 s against 0.45 s, with
byte-identical pixels — so `make live OPT=2` is there for when speed itself
is the thing being looked at.

On the finished tree the unit tests pass 210/210, the scripted-UI suite
passes 792 of its 835 scripts with the 43 windowed ones skipped under the
headless policy, and the tab fuzz is 60/60 clean over 1,680 moves. All three
ran against binaries the mode checker confirmed were `-O2`. Source checks
still fail on debt that predates this work — stale gap citations, an
unclassified settings key, the palette's create path, missing Pillow — and
the checkers the move itself affected were taught to read the units rather
than left reading headers that no longer hold the code.

### That default didn't survive being used

`run`, `run-mock` and `live` launch the optimised app again. The section above
priced the dev default in build seconds and got that part right; what it
didn't price is that those targets are also how a person uses Hanabi all day,
where an unoptimised frame missed a 120 Hz budget outright. `make run-dev`
keeps the fast edit loop for somebody who asks for it by name, and
`DAILY_DRIVER.md` has the paired frame numbers.

## A cache every checkout shares, December 2026

The ask was twenty times faster, with `make run` staying at `-O2` because
the frames are the point. The honest result is that no single build got
twenty times faster, and the builds people actually repeat got most of
the way there. A clean app whose objects this machine has made before
takes about eight seconds instead of fifty, reverting a header edit that
touched half the app takes under four instead of recompiling it, and a
genuinely new edit to a message bubble takes ten seconds instead of
twenty-one. A tree nobody has ever compiled still costs a minute of
clang. That last number is a floor, not a lack of effort, and the end of
this section says exactly what it's made of.

### The numbers

An Apple M4 Max with 16 cores, Apple clang 21.0.0 and zig 0.16.0, the
baseline at `a64e2d5a` in its own worktree and everything measured while
holding every core, because the first pass timed the queue for cores
rather than the build and produced a 200-second no-op. Neighbours still
show up in the load average, so treat a second either way as noise. The
baseline clean build ran at 50.1, 49.6 and 56.0 seconds across three
windows; the table uses the first window throughout, where the
incremental rows came from too.

| Build | Before | After |
|---|---:|---:|
| Clean app, objects never compiled on this machine | 50.1 s | 62.7 s |
| Clean app, fresh worktree, objects compiled before | 50.1 s | 8.1 s |
| Reverting edits to `components.h` and five more files | about a clean build | 3.9 s |
| Clean test executables (232), compiled before | 57.4 s | 15.4 s |
| Clean test executables, never compiled | 57.4 s | 60.4 s |
| One novel line in the sidebar rows | 10.4 s | 8.5 s |
| One novel line in a message bubble | 20.6 s | 9.9 s |
| One novel line in `render_transcript` itself | 20.6 s | 17.9 s |
| One novel line in `chat_providers.cpp` | 4.9 s | 5.3 s |
| One novel line in `main_pane_system.h` | 33.2 s | 31.3 s |
| One novel line in `components.h` | 46.9 s | 52.5 s |
| No-op app / tests | 0.9 / 2.1 s | 1.1 / 1.7 s |

Two rows got worse and they deserve naming rather than burying. Splitting
units means each new one re-optimises the shared UI inlines it uses, so a
cold-cache clean build and a `components.h` edit both pay more compiler
CPU than before. That's the trade the first half of this file already
described, taken again on purpose: edits and reverts are what a person
does all day, and a tree nobody has compiled happens once per commit at
most, after which every checkout on the machine shares the result.

### The cache

Zig's cache is per checkout and keeps one manifest per step, which this
file noted as a known limit: a second clone recompiled everything, and
flipping branches back and forth recompiled the changed files every time.
`scripts/compile_object.py` now keeps a content-addressed cache in
`~/Library/Caches/hanabi/compile-v1`, shared by every checkout, in the
shape ccache calls direct mode. A manifest keyed by the compiler, the
normalised command and the source's contents lists the exact headers the
last compile read, and a hit re-hashes those files before handing back
anything. Several entries live under one manifest, so flipping between
branches finds each branch's objects rather than whichever one ran last.
`HANABI_COMPILE_CACHE=0` turns it off, and a size ceiling prunes the
oldest objects at most hourly, because preludes are big and a laptop disk
isn't.

Three details make an object safe to move. `-ffile-prefix-map` takes the
checkout path out of the debug info and out of `source_location` — widget
identity hashes the call site's file, so until now the same widget had a
different id in every checkout, and mixing cached objects would have
given one binary two answers for one call site. The manifest records the
names of every header in the tree, since a new header that shadows an
include changes a compile without changing any file the old compile read.
And warnings are stored and replayed, so a hit under `-Dwerror=false`
says what a compile would have said.

Preludes are never restored, and finding out why cost the most interesting
hour of this work. Apple clang records absolute input paths in a PCH, and
`-relocatable-pch` doesn't change that: a prelude from one worktree
redefines every enumerator in another. Even in one checkout, a restored
prelude breaks `#pragma once` as soon as a header's mtime moves, content
validation notwithstanding — the exact shape of reverting a header edit.
`-fpch-codegen` looked like the bigger prize and isn't usable either; it
cut the transcript unit from 20.2 to 13.4 seconds and its object from
14.6 MB to 1.7 MB, and then clang couldn't compile the PCH object itself,
losing `initializer_list` on the way. So when the cache knows a prelude's
exact inputs, the prelude step writes a small placeholder carrying the
command that would build it, and the first unit that actually misses
builds the real prelude under a lock. A build whose units all hit never
pays for a prelude at all, which was most of what a clean build had left.

### The units, and what didn't help

`-ftime-trace` said where a novel edit goes, and it isn't parsing. The
main pane rows unit spent 18.6 of 21.9 seconds in the backend, 8.9 of
those in the inliner, with the frontend at about three seconds because
the prelude already does its job. Linking the app takes 0.13 seconds.
Dropping debug info saved a tenth, `-O1` saved a fifth and would have
broken the mode checker's promise that gates measure `-O2`, and
visibility, warning and vectorisation flags were all noise. What remains
is smaller units, so the transcript, bubbles, tool rows and notices
compile apart now, as do Home, the shell and the find bar, and the
sidebar's rows, search, chat row and menus. A wider split was measured
and trimmed back: taking the text, popover, settings, command and overlay
units apart too pushed a cold clean build further out for edits people
make less often.

The tests didn't need consolidating. Linking 232 executables costs about
14 CPU-seconds in total, and the objects behind them were already shared
through the graph; the cold cost was always compiling, which is what the
cache removes. Caching the links themselves was rejected because a linked
executable records the absolute paths of its objects for the debugger, so
a restored test would point lldb at another checkout's cache.

### Checking it

Unit tests pass 223/223, and the mode checker confirms both binaries are
`-O2`. The scripted-UI suite passes 846 of 850 selected scripts; the four
failures are queue scripts that fail identically on a plain `a64e2d5a`
build, which I checked by building one rather than assuming, because
widget ids moved in this change and that was exactly the kind of breakage
to rule out. The real window passes its smoke scenes except the ones that
need an Accessibility grant this machine doesn't give the process.
Runtime didn't move: hovering the sidebar is 1.80 ms p95, typing 1.87 and
2.00, scrolling a long transcript 1.80, all under a load average of 13.
`tests/test_compile_object.py` covers the cache itself — a fresh checkout
hitting, a header edit missing, flipping back hitting again, a new header
missing, and a lazy prelude turning real only when a novel unit needs it.

What's left is zig and clang. A fresh `.zig-cache` spends about 3.3
seconds compiling `build.zig` before the graph exists, which an empty
`build.zig` does too, and each cache hit still costs zig roughly a quarter
second of hashing. Together they're most of the eight seconds a warm clean
build takes. Sharing zig's own cache directory across checkouts would
remove the first part — I checked that the build runner hits — but it also
means an unbounded cache that `make clean` no longer cleans, and that
deserves its own decision rather than a ride-along here.

## Three libraries, December 2026

Hanabi compiles as three static libraries now, with the app thin on top of
them. Hanabi is the client — whatever it talks to is the server — so they're
`libhanabi_core.a`, `libhanabi_client.a` and `libhanabi_ui.a`, and the
dependencies point one way: the client needs core, the UI needs both, and
nothing below reaches up.

The honest headline isn't that the app builds faster. Depfiles already made
an edit rebuild the thing you edited, and an archive step adds a fraction of
a second to that. What changed is that you can ask for one layer at all, and
that the boundary is checked rather than remembered. `make core`,
`make client` and `make ui` build each archive, and `make test-core`,
`make test-client` and `make test-ui` run its tests.

Core is small as an archive, and that's the shape of this codebase rather
than a shortfall in the split. The layout document, the query grammar,
search, palette ranking and most utilities are headers on purpose, because
there's no LTO here and a helper called per line shouldn't trade inlining
for a build saving. Those headers live in `src/core` now when both sides need
them, so the client no longer reaches into `src/ui` for a model list or a
palette table, and `test-core` is where they get proved with no socket and
no window anywhere in the build. Two files people might expect in core
stayed UI on purpose: `tab_model.h` and `components.h` both include
Afterhours, so calling them core would have been a label.

### The numbers

Measured with four cores on a machine other work was using throughout, at
load averages between 6 and 12, so treat a second either way as noise. The
clean rows are a fresh `.zig-cache` and `output/` with the shared compile
cache warm, which is the build a person actually repeats. The cold rows
turn that cache off as well.

| Build | Before | After |
|---|---:|---:|
| Core alone | the whole app | 5.6 s clean, 4.6 s cold |
| Core tests, 22 of them | every test | 2.7 s clean, 7.2 s cold |
| Client alone, after core | the whole app | 4.0 s clean, 41.3 s cold |
| Client tests, 44 of them | every test | 17.5 s clean, 67.3 s cold |
| UI library, after the client | — | 23.6 s clean |
| App on top of the three | — | 2.5 s |
| One line in `chat_providers.cpp`, app | one compile, by depfile | 5.8 s, one compile |
| One line in `sidebar_rows_unit.cpp`, app | one compile, by depfile | 9.8 s, one compile |
| No-op app | about a second | 1.1 s |

The compile counts come from the cache's own hit and miss lines rather than
from reading the graph and hoping. A client edit compiled
`chat_providers.cpp` and nothing else — no UI unit moved — and a sidebar
edit compiled the sidebar rows and nothing else. Reverting either took
about a second, because the shared cache still had the object.

Tests link the libraries below them instead of naming client sources into
each executable. A row still says which client sources it's about, and the
linker pulls those members out of the archive and no others, so 44 client
tests share one archive. A UI test that names a native bridge still compiles
that bridge rather than linking the whole UI archive: at a test's flags that
archive would mean every ECS unit with no graphics backend declared, and at
the app's flags it would mean a cold unit run building the app before
running a menubar test.

### What holds it, and what didn't change

`scripts/check_layers.py` runs in source checks with a selftest that plants
six defects. Every file under `src/` has a layer, and the checker refuses a
core file that names a socket, a client file that names anything that draws,
a source no library compiles, and a core or client test whose whole include
closure has quietly grown a UI header. Most tests do name a UI header. The
checker doesn't argue with that; it holds the 66 that claim otherwise to
their claim.

The app forces all three archives in whole, because a macOS linker drops an
archive member nothing references yet and some members exist for their side
effects. That keeps the binary exactly the objects it linked before, which
the allocation counts confirm better than an argument would: every arm
matches the untouched baseline, including the four arms that were already
over their ceilings. Unit tests pass 223/223, the scroll gate passes, and
the real-window pane identity and chat provider proofs both pass at `-O2`,
with the mode checker confirming the binary.
