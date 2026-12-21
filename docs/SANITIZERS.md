# Sanitizers, and the tab fuzz

A segfault while moving tabs around is what this page is for. The app had
no sanitized build, so a heap-use-after-free that fired on ordinary frames
could sit in the tree indefinitely, reading whatever the allocator had
done next, until enough churn unmapped the page and the window went away
with no crash report worth reading.

## Building sanitized

```bash
scripts/build_sanitized.py                     # the app and the harness
scripts/build_sanitized.py uitest-build
scripts/build_sanitized.py test_agentcloud -Dtls=false
```

`-Dsanitize=true` is the underlying build option. It puts
`-fsanitize=address,undefined -fno-sanitize-recover=all
-fsanitize-address-use-after-scope -fno-omit-frame-pointer` on every
compile and every link — the app, the scripted-UI twin, and each test
executable, because half a sanitized program blames whoever touches the
wreckage next. An app built this way defaults to `-O1` with full debug
info; an explicit `-Dopt` still wins, since asking for `-O2` reports is
asking what the shipped optimisation does.

Use the script rather than the flag on its own. The Xcode this Mac has
selected cannot run its own sanitizer runtime: its linker refuses the
Command Line Tools SDK's `.tbd` files, and with `SDKROOT` pointed at its
own SDK it produces a binary that spins at 100% CPU before `main`, on a
program consisting of `int main() {}`. Newer Xcodes beside it are fine,
and no version number says so reliably, so the script compiles and runs a
tiny program that faults on purpose under each candidate and takes the
first toolchain that reports the fault promptly. Point `DEVELOPER_DIR`
somewhere yourself to probe that one only.

Two runtime notes are worth knowing before you read a report:

- The sanitizer's own symbolizer was measured hanging for minutes on this
  binary's debug map. Run with `ASAN_OPTIONS=symbolize=0` (the fuzz runner
  does) and symbolize the module offsets afterwards with `dsymutil` plus
  `atos`, which answer in seconds.
- LeakSanitizer isn't supported on macOS, so `detect_leaks` isn't part of
  this. What you get is addressability, use-after-scope, and the whole of
  UBSan with recovery off, so the first undefined behaviour is the last
  thing the process does rather than a line above a PASS.

Sanitized objects are separate build-graph nodes, so switching back to a
normal build doesn't rebuild the world, and the reverse holds too.

## The tab fuzz

```bash
scripts/tab_fuzz.py --seeds 1..300 --steps 32 --jobs 6
scripts/tab_fuzz.py --seeds 137 --steps 32       # replay one failure
```

Mock backend only, headless only, one isolated home per seed. Each seed
starts from a `layout-document.json` shaped the way a relaunch leaves one
— dozens of tabs, nested splits, a Multiplex that isn't the tab its strip
is showing, a grid of cells, closed entries still on the stack, windows
past thirty panes — because a fuzz that only builds layouts by clicking
can't reach the state a relaunch starts in, and that state is where the
crash lived. The harness's own `tab_fuzz <seed> <steps>` command then
drives the real app: mouse drags of rendered tabs onto strips, pane
quarters, centres and mini cells, clicks on tabs and close marks, and the
menu operations called the way the menu calls them. Refusals count as
steps. Splitting a lone tab and reopening onto a pane that went away are
exactly where a stale id used to be able to hide.

After every step the command checks what the sanitizers can't see for
themselves: the document validates, the focused pane exists, and the
panes are the document's leaves with selected cells included, in order.
`std::deque::operator[]` past the end reads mapped memory often enough
that AddressSanitizer stays quiet while the app carries a focused pane
that isn't there, so the invariant is stated rather than hoped for.

A failure prints the seed, the shape, the replay command and the
symbolized stack, and it leaves that seed's home and log on disk. The
generator is splitmix64 over the seed alone, so the same seed against the
same starting layout makes the same choices.

## What it found first

- The accessibility fingerprint kept a `string_view` into
  `UIComponentDebug::name()`, which returns a string by value. The caller
  hashed freed memory on every frame a clickable widget had a long name
  and no label. ASan caught it on the first tab drag.
- The smoke hash wrapped in signed arithmetic, which is undefined
  behaviour from the sixth cell out. UBSan's first catch.
- Showing a Multiplex brought its cells on screen without materialising
  their panes, because the per-frame repair counted top-level panes and
  returned early on one. Clicking a cell then set the focus past the end
  of the panes.
- The composer's per-pane memory was fixed at 32 panes, and nothing caps
  the document there.

## The interactive soak

```bash
scripts/interactive_soak_gate.py
scripts/interactive_soak_gate.py --threads 40 --arms-only   # while developing
```

This is the gate a push goes through, after `zig build gate`. Two arms start
from the reference's measured layout shape at the measured catalog's scale,
with its cached search digests beside them, one with the sidebar collapsed
and one expanded. Each arm cycles Settings, drags the window and every
divider continuously, folds the sidebar, drags and scrolls tabs, types in
the inputs it can reach, drops files, walks every theme and backdrop, then
opens every thread and special tab, switches through all of them rendering
real frames, and closes everything down to zero. The click sweep's scenes
run beside them under the same sanitizers, so every reachable button and
filter is clicked in the same run.

Quarantine is off on purpose. It kept a stale transcript readable long
enough to hide the Settings-close crash in most runs; with it off, freed
memory gets reused the way the shipping allocator reuses it, and the gate's
memory comparison means something again. Resident memory at zero tabs has
to come back near the baseline taken after the index finished reading, and
a single absurd allocation stops the run with its size and caller
(`HANABI_ALLOC_TRAP_BYTES`, in `src/util/prof.h`) instead of leaving a
`bad_alloc` nobody can tell from exhaustion.

The harness commands live in `src/ecs/soak_commands.h`, because only the
harness knows where a tab or an input is this frame. `zig build
interactive-soak-gate` is the same gate as a step; run it through
`scripts/build_sanitized.py`, since the script refuses a harness that is
not sanitized.
