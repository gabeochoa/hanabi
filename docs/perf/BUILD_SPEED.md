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

Aspen, an Apple M4 Max with 16 cores, Apple clang 21.0.0 and zig 0.16.0, at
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
(afterhours_gaps.md #649).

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
numbers as afterhours_gaps.md #650, next to #648, which asked for a compiled
core in the first place. This work is the workaround that entry said might
not be an obvious win. It was, but only with the prelude precompiled; without
that, the units would mostly have been a way to pay the same floor ten times.
