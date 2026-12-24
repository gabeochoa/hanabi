# The common jobs, measured again

Most jobs didn't get twice as fast as whole frames, and this file won't
pretend they did. The named work often did: archive selection fell by about
five times, a streaming reply stopped being measured three times a frame, and
accessibility publishing fell by about three times while scrolling. What's
left around that work is mostly the immediate-mode frame itself — library
layout, rendering, and rebuilding the visible UI — which this pass didn't
change.

## How this was measured

`scripts/common_jobs_bench.py` runs the click sweep's 3,606-session fixture,
generated streaming and typing scenes, 1,200-frame soak arms over 2,000
sessions and a long transcript, and repeated launches. The final comparison
interleaved the baseline and finished binaries for three rounds under the
machine's all-cores lock, with builds limited to four jobs. Thread CPU is the
headline except for launch and builds. The machine was still busy outside that lock,
and identical rounds drifted, so the tables use medians and the soak discussion
uses paired rounds where the drift matters.

A zone isn't a frame. Where a job halves but its frame doesn't, both numbers
appear, because the zone says whether the algorithm moved and the frame says
what a person waits for.

## Jobs that moved

| Job | Whole step or frame | The job itself |
|---|---:|---:|
| Sort oldest | 3.41 → 1.91 ms worst | cold scan 1.43 → 0.21 ms; allocations 31,281 → 3,493 |
| Automations on | 3.40 → 2.12 ms | cold scan 1.15 → 0.25 ms |
| Archived panel | 3.50 → 2.39 ms | cold scan 1.14 → 0.26 ms |
| Home panel | 2.31 → 1.20 ms | cold scan 1.15 → 0.26 ms |
| Search, more text | 3.63 → 2.37 ms | collect 1.89 → 0.79 ms; cold scan 1.53 → 0.66 ms |
| Search, broad | 4.52 → 3.22 ms | collect 2.72 → 1.56 ms; cold scan 1.66 → 0.92 ms |
| Search operator | 3.03 → 2.21 ms | collect 1.75 → 0.97 ms |
| Saved-view pick | 3.70 → 2.98 ms | cold scan 1.22 → 0.74 ms; allocations 24,291 → 5,711 |
| Saved views open | 3.74 → 2.87 ms | allocations 21,928 → 3,301 |
| Palette open | 4.24 → 3.66 ms | corpus 1.94 → 1.51 ms; allocations 45,518 → 13,351 |
| Palette, broad keystroke | 2.47 → 2.11 ms | rank 0.55 → 0.40 ms |
| Palette, narrower keystroke | 2.24 → 1.77 ms | rank 0.37 → 0.12 ms |
| Streaming tokens | 3.65 → 2.54 ms worst; p50 2.08 → 1.44 ms | live measure 0.82 → 0.48 ms on a token |
| Between tokens | p50 1.89 → 1.42 ms | live measure 0.52 → 0.04 ms |

The archive was the clearest defect. Its packed file already had probes, but
sidebar filters, panels, search, saved views, mentions, palette construction,
and search-index preview sync still unpacked summaries — sometimes copying
each one again to dress it. Selection now reads views into the mapped file,
keeps only candidates, and hydrates what the surface will hold. Plain text
doesn't build query facts, operators build them only for text hits, and
enrichment follows what the filters actually ask. A probe oracle holds pages,
totals, order, and hits identical to the summary path across shapes and
queries. At a real archive much larger than this fixture, avoiding summaries
matters more than these 3,107 rows suggest, although the retained palette
corpus still owns a title and a folded title for every visible row while it's
open.

Streaming had a smaller version of the same shape. The live reply bypassed
the render cache and the hug-width memo, so a long reply was measured three
times in a frame even when no token had arrived. The cache key now says that
the body is live, and whether a tool row contributes to its height. A token is
still a real miss, as it should be. Held-transcript reindexing also coalesces
a burst to once per 750 ms per thread after the first change; that bounded
staleness is the trade, and the idle pulse gives deferred work a regular
chance to run.

Accessibility elements now live as long as their controls do. The bridge used
to make a new native element for every control in every publish, which put
about 0.19 ms a frame into scrolling and more into split and resize. Paired
soak rounds put post-frame work at 0.192 → 0.056 ms a frame for a long scroll,
0.185 → 0.033 ms for resize, and 0.221 → 0.065 ms for a split scroll. That's
real, but it wasn't most of the frame.

## Scroll, resize, split, tabs, and typing

The long scroll's paired p50 improved 11–14% and its p95 11–19%. Resize
improved 11–21% at p50, and split scrolling about 9–11%. In the median round,
a long scroll still spent 0.79 ms building UI, 0.63 ms rendering, and 0.26 ms
in post-layout; resize and split had the same floor with more visible work.
Halving those frames would mean changing the library's layout/render model or
not rebuilding the visible transcript each frame. Earlier notes already warn
that caching rich spans may only trade parsing for copying with the current
library config, so this pass didn't claim that win without evidence.

Tab switches were already close to that floor. Cold long switches moved
2.71 → 2.61 ms at the worst step, warm big switches 1.87 → 1.73 ms, and warm
switches 2.06 → 1.97 ms. Accessibility reuse explains most of it. The
transcript is virtualized and its measurements are cached; a switch now pays
mainly to build and render the screen it reveals.

Typing didn't double either. Short-draft worst steps moved 2.74 → 2.49 ms and
long-draft steps 2.17 → 1.99 ms. The settings write that lands after a burst
fell from about 1.09 to 0.91 ms because the large per-thread maps no longer
become a JSON tree before they become bytes, and its allocations fell by
roughly six thousand. The remaining keystroke frame includes the library text
area rebuilding its layout for changed text, plus the transcript and sidebar
around it. Draft saving was already asynchronous.

## Launch

Headless first frame didn't move in a way the noise supports. Small medians
were 55/51/50 ms before and 58/52/50 ms after; the big fixture was
90/75/80 ms before and 84/86/80 ms after. Graphics initialization stayed
around 18–19 ms, mock seeding around 3.2 ms, and the settle and capture pumps
are harness work rather than a window a person sees. This isn't evidence that
real cold launch is unchanged to the millisecond. It is evidence that this
pass didn't find a launch doubling, and the fixture's archive work wasn't
large enough to show through startup and pump variance.

## Incremental build

Each unit's depfile used to name a few hundred headers its precompiled prelude
already covered. The prelude is a file input and rebuilds when any of those
headers changes, so naming them in every unit only made Zig hash the same
headers again and again. Main-pane depfiles fell from about 435 entries to two
or three, sidebar units from about 410 to about 95, and the filter leaves
Clang's depfile alone if it can't read the prelude's.

Wall-clock build ratios aren't honest from this session. A no-op `uitest-build`
read 8.0–11.1 s before and 2.6–3.2 s immediately after, then 4.9 s later as
load changed; a leaf comment edit took 51.2 s under heavy load, almost all of
it compiling and linking. The depfile change removes a repeated hashing cost.
It can't halve a leaf edit whose bill is Clang doing genuine optimized work.

## Live window, footprint, and gates

The real window presented 825 drawables in 12.446 s, completed eight resizes
with zero assertions, and passed the tall-scroll, pinch, metadata, tab-drag,
Multiplex-drag, and titlebar scripts. The live resize painted every applied
size in its own step (380 of 380 on the 3,672-message fixture, CPU p50
1.89 ms). One windowed script didn't pass: AppKit's other-process file drag
never ended its source session in either run, so the file-drag part of that
gate isn't verified here.

The RAM gate passed at 369.9 MiB phys footprint, 124.4 MiB RSS, and 65.7 MiB
heap for 3,606 sessions, twenty panels, three held transcripts, lava, and a
broad search. Idle stayed at 1.230 ms of thread CPU a second with 20 full
frames over 1,200 callbacks.

Unit tests passed 219/219 in the full gate, scripted UI passed 844/844, and
244/244 screenshots stayed within threshold before the generated screenshots
were deleted. The chained gate then stopped at a resize selftest that's broken
at the baseline: its planted-control environment variable isn't read anywhere
in the app or vendor code, so the control can't fail. I ran the remaining
gates individually. Allocation, events, and memory-scaling ceilings fail on
the baseline binary at nearly identical counts; chrome and parts of source
checks need Pillow, which this Python doesn't have. The settings-parity failure
was mine — the checker didn't know about direct maps — and it's fixed.
