# The transcript under a long thread

**Why this file exists.** The reported symptom was an app that got "slower and
slower every second until it freezes". That was a per-frame Metal leak, and it
is fixed. What the leak was hiding is that the transcript's cost was
proportional to the number of messages in the thread — not to the number on
screen — so a long conversation was permanently expensive rather than
progressively so, and nothing in the project could see it.

Written the way `docs/visual-parity/FRICTION_LOG.md` is: what was wanted, what
happened, what it cost, numbers inline. Gaps that turned out to be the
library's are `#135`–`#138` in `afterhours_gaps.md`.

**All timings here are CPU time** (`CLOCK_THREAD_CPUTIME_ID`), not wall clock.
See entry 0 for why that is not a detail.

---

## 0. Before any of it: the instrument was coarser than the bug

- **What I wanted** — to confirm the fixture comment's claim that this shape
  "made the per-frame rebuild ~15-20ms", then improve it.
- **What happened** — `HANABI_SOAK` reports one number per bucket, whole-frame
  wall-clock ms. Six consecutive buckets of *identical* work on the
  160-message fixture:

  ```
  6.748  7.546  5.160  6.662  6.561  4.990   ms/frame
  ```

  A 2.5 ms spread on a 6 ms frame. Every per-frame cost in the transcript is
  smaller than that spread, so removing one entirely would land inside the
  noise and read as a fast bucket.

  Worse, the machine was not idle: load average 29, a virus scanner at 199%
  CPU, two Xcode builds, the reference app, and Spotlight indexing. An A/B of the pre-fix
  and post-fix binaries over 12 buckets each came out with the **post-fix one
  50% slower** on the 480-message fixture (median 8.0 ms vs 10.6, best bucket
  6.8 vs 4.5) while every phase counter said its work had fallen tenfold. Wall
  clock there is not a noisy measurement of frame cost; it is a measurement of
  a different thing, and repetitions do not converge on the value you wanted.
- **Cost** — a day's worth of conclusions would have been backwards. Built
  `src/util/prof.h` first: named phase timers on `CLOCK_THREAD_CPUTIME_ID`
  (cycles this thread was actually given, so being descheduled costs nothing),
  pure counters, and a global `operator new` counter. `HANABI_BIG_TURNS=<n>`
  sizes the fixture so everything can be plotted against length rather than
  asserted at one point.
- **The rule that came out of it** — **prefer a count to a time.** Counts are
  identical to three decimals across runs on any machine at any load; the slope
  gate gates counts for exactly this reason.

---

## 1. Frame time against transcript length

`HANABI_STRESS=idle`, 1180x949, mock backend, 900 measured frames after a
120-frame settle. `before` is `ea71cbe` (instrumentation only); `after` is the
head of `perf/transcript`.

### Whole frame (CPU ms)

| messages | before | after | change |
|---:|---:|---:|---:|
| 12 | 2.82 | 2.67 | −5% |
| 48 | 4.51 | 3.45 | −24% |
| 120 | 6.00 | 3.34 | **−44%** |
| 240 | 5.67 | 3.47 | −39% |
| 480 | 8.90 | 3.71 | **−58%** |

### The transcript's own phases (CPU ms/frame)

| messages | pass1 measure | | pass2 build | | minimap | |
|---:|---:|---:|---:|---:|---:|---:|
| | before | after | before | after | before | after |
| 12 | 0.157 | **0.011** | 0.58 | 0.47 | — | 0.017 |
| 48 | 0.762 | **0.040** | 0.79 | 0.58 | — | 0.059 |
| 120 | 2.009 | **0.083** | 0.96 | 0.53 | — | 0.126 |
| 240 | 2.846 | **0.147** | 0.75 | 0.48 | — | 0.221 |
| 480 | 5.786 | **0.274** | 0.99 | 0.44 | — | 0.413 |

**Slope of the measure pass: 12.0 µs per message before, 0.56 µs after — 21×
flatter.** The `before` minimap column is empty because before this branch the
minimap was inside pass 2's timer; see entry 5.

### Text wrapping, per frame

| messages | wrap calls before | after | KB wrapped before | after |
|---:|---:|---:|---:|---:|
| 12 | 89.7 | 61.3 | 5.5 | 3.1 |
| 120 | 242.9 | 61.8 | 18.7 | 3.1 |
| 240 | 413.0 | 62.3 | 33.5 | 3.2 |
| 480 | 753.4 | **63.3** | 63.0 | **3.3** |

Before: linear. After: **flat** — the transcript wraps text for what is on
screen, which is what it should always have done.

### Allocations, per frame

| messages | before | after |
|---:|---:|---:|
| 12 | 12,221 | 9,046 |
| 120 | 30,015 | 9,565 |
| 480 | 90,023 | 11,954 |

Before is ~167 allocations **per message per frame**: a 480-message thread
allocated ninety thousand times per frame — 5.4 million times a second — to
render four visible messages.

### Scrolling (`HANABI_STRESS=read`)

Everything above is `idle` — the transcript standing still. The report was
about *scrolling*, and until this branch the harness's only scroll scenario
drove the **sidebar**; the transcript had none (entry 7).

| messages | | frame CPU | pass1 | pass2 | wrap/frame | allocs/frame | cache hit |
|---:|---|---:|---:|---:|---:|---:|---:|
| 120 | before | 6.90 | 1.640 | 1.825 | 367.6 | 40,172 | 33.7% |
| 120 | after | **4.29** | **0.074** | 1.117 | **157.5** | **17,753** | **99.9%** |
| 480 | before | 10.34 | 5.700 | 1.887 | 877.4 | 96,615 | 33.4% |
| 480 | after | **4.99** | **0.276** | 1.086 | **158.5** | **19,758** | **99.9%** |

Scrolling a 480-message thread: **10.34 → 4.99 ms CPU per frame (−52%), and
96,615 → 19,758 allocations per frame (−80%).**

Two things to read out of this table beyond the headline. **The hit rate holds
at 99.9% with the window moving** — the memo is not defeated by scrolling,
which was the assumption most worth checking and least safe to make. And pass 2
improved too (1.89 → 1.09 at 480) without being touched: the render path calls
`measured()` and `user_box()` as well, so it was paying the same ping-pong.

Scrolling roughly doubles the transcript's cost against idle even after the
fix, and that is correct: the virtualization window is one viewport of margin
each side plus a velocity-aware extension in the direction of travel, so a
moving view deliberately builds more than a still one rather than showing blank
gaps on a fling.

---

## 2. Is the transcript virtualized? Yes for the build, no for the measure

- **What I wanted** — to know whether the culling (`cull`, `winTop`, `winBot`)
  skips the *layout* of off-screen messages or only their *draw*.
- **What happened** — neither, exactly, and the honest answer needed the
  timers fixed first (entry 5). The pane is two passes:

  - **Pass 1** walks *every* message and computes its height, because it
    cannot place message 61 without knowing the height of messages 1–60.
  - **Pass 2** walks the item list, accumulates off-screen items into a single
    spacer div, and builds widgets only for the visible ones.

  Pass 2 is genuinely virtualized, and measurably so: **0.47 ms/frame at 12
  messages and 0.44 at 480**, and 5,456 allocations per frame at 120 messages
  against 5,534 at 480. Flat. There is also intra-message culling inside
  `render_rich_body`, so a 260-line message off the top of the viewport builds
  a spacer, not 260 text entities.

  So the answer to "does it skip layout or only draw" is: **it skips the widget
  build entirely, which is the expensive half.** The failure was one level up.
  Pass 1 *has* to visit every message — but visiting was supposed to be a hash
  lookup, and instead it was a full re-measure, because the memo in front of it
  had a 34% hit rate.
- **Cost** — 2.0 ms/frame at 120 messages, 5.8 at 480, for work whose answer
  had not changed since the thread was opened.
- **Class** — `WORKAROUND` (fixed in hanabi; the library halves are #135, #136)

---

## 3. The cache hit rates I found

`transcript_render_cache.h` memoizes (display body, line count, measured
height) per message. Measured hit rates, idle, static transcript:

| cache | before | after |
|---|---:|---:|
| `TranscriptRenderCache` @ 60 msgs | **34.6%** | 99.8% |
| `TranscriptRenderCache` @ 120 msgs | **34.0%** | 99.9% |
| `TranscriptRenderCache` @ 480 msgs | **33.4%** | 99.6% |
| hug memo (new) | — | 36.2 hits / 0.03 misses per frame |
| afterhours `TextMeasureCache` | 100.0% | 99.9% |

**34% on a transcript that never changed.** The number that explains it is not
the miss count but the miss *breakdown*, which nothing reported until I split
it: of 72.5 misses per frame at 120 messages, **99.8% were width-stale and
0.2% were genuinely cold**.

The mechanism, in full, because it is the whole finding:

A user bubble hugs its text. afterhours cannot size a box to its content
(#79 / #87 / #103), so hanabi derives the width by measuring — and that is
inherently two passes at two widths. `user_box()` asks for the message at the
bubble's **maximum** text width (630 px on a 1180 px window) so it can wrap the
body and find its longest line; `bubble_height()` then asks for the same
message again at the **hugged** width that fell out of it (458 px). The cache
held one entry per key. So:

```
frame N:    ask 630 -> miss -> compute -> store 630
            ask 458 -> miss -> compute -> store 458   (630 evicted)
frame N+1:  ask 630 -> miss -> compute -> store 630   (458 evicted)
            ask 458 -> miss -> compute -> store 458
            ... forever, every user message
```

A cache that misses because it is cold is working. A cache that misses because
it evicted itself is **worse than no cache**, because it pays the lookup and
the recompute both, and it looks like a cache in the code review.

`TextMeasureCache` was the surprise in the other direction: 100%, 463 entries.
I expected it to thrash, because `wrap_text` measures a growing *prefix* per
word and each prefix is a distinct key — a real thread of varied prose would
blow the 4096-entry LRU. It does not here only because the fixture's text is
templated and repeats. **Do not read that 100% as safe.** And at 100% it was
still 3,456 lookups per frame — 3,456 FNV hashes over strings that had to be
built in order to be hashed.

---

## 4. Text measurement: hanabi's own measuring goes *around* the library's cache

- **What I wanted** — the app measures text constantly. afterhours ships a
  `TextMeasureCache` (LRU, 4096 default) wired up as a singleton. Send hanabi's
  measuring through it.
- **What happened** — the cached function and the callable function answer
  different questions. `theme::text_px` → `measure_text_internal` →
  `fonsTextBounds(...)`'s **return value**, the pen advance. The cached path
  `ui::measure_text_line` → `measure_text` → `(bounds[2] - bounds[0])`, the
  **ink bounding box**. Probed in-app, same string, same font, same size, same
  frame:

  ```
  [probe] uncached=440.0000 cached=442.0000  delta=+2.0000  "Follow-up question #0: can you dig into th"
  [probe] uncached=435.0000 cached=437.0000  delta=+2.0000  "Follow-up question #1: can you dig into th"
  ```

  A consistent 2 px. Switching to the cache widens every user bubble by 2 px,
  which against a frozen pixel reference is a regression, not an optimisation.
- **Cost** — the one shared cache the library provides for exactly this is
  unusable by the app that needs it most. `theme::text_px` stays uncached, so
  the fix had to be *calling it less*: 106.8 uncached fontstash calls per frame
  → 70.6, and the remainder is outside the transcript entirely (sidebar, tabs,
  composer) and flat in thread length.
- **Class** — `FOOTGUN`
- **Gap filed?** — #137.

Note that hanabi's wrapping *does* go through the cache — `wrapped_lines` →
`ui::wrap_text` → `measure_text_line` → `TextMeasureCache` — which is why that
cache reads 100% rather than 0%. It is only the app's own one-shot measures
that go around it.

---

## 5. The timer that made a virtualized pass look linear

- **What I wanted** — to know whether pass 2 was really per-visible-message.
- **What happened** — it read 0.53 ms/frame at 120 messages and 1.02 at 480,
  which is the signature of *not* being virtualized, and would have sent me
  rewriting the wrong pass. The RAII scope object was declared just before the
  item loop, so it did not end with the loop — it ended with the enclosing
  **function**, swallowing the read-mark, the scroll pin, the jump-to-bottom
  button and `minimap_rail()`.
- **Cost** — one wrong conclusion, caught only because the allocation counter
  disagreed with the timer. Scoping it to the loop and giving the minimap its
  own timer separated a flat cost from a linear one that had been hiding inside
  it.
- **Class** — `FOOTGUN` (mine, not the library's)
- **The rule** — an RAII timer needs an explicit block. A scope that ends
  "somewhere below" is a scope that measures something else.

---

## 6. What is left, and what measured as noise

**Fixed:** the minimap no longer rebuilds one widget per mark. Its grouped slots
are cached with the transcript item index and painted by one rail control; click
selection uses the same slot geometry. On the 960-message / 729-item arm:

| metric | before | after |
| --- | ---: | ---: |
| frame CPU | 2.4395 ms | **2.0086 ms** |
| `transcript.minimap` | 0.1128 ms | **0.0025 ms** |
| allocated bytes/frame | 338,410 | **281,320** |

That removes 98% of the minimap phase and 17% of transient allocated bytes
without moving a pixel; the targeted screenshot comparison is byte-identical.

**What the fix itself cost.** The two-slot cache stores the display body twice
per message, because the body is built fresh on each cold miss and the slots do
not share it — even though it is width-independent and the two copies are
always identical. Measured at 480 messages, idle: RSS 42.4 MB -> 43.1 MB,
**+704 KB**. Live heap in use went the other way (29,253 -> 26,613 blocks,
31,448 -> 31,354 KB), so this is 0.7 MB of RSS for a 480-message thread —
larger than any real one — against 8.35 -> 3.71 ms/frame on the same run.
Deduplicating it means MsgRender holding a pointer into the pair rather than
its own string, which changes the shape every caller reads; not worth the churn
for 0.7 MB, but it is a real cost and it is the one thing this branch made
worse.

**Left, and flat:** pass 2 at ~0.45 ms/frame and ~5,500 allocations, of which
most is afterhours' per-widget rebuild cost (#138) for the visible turns. Real,
but it does not scale with the thread, so it is a constant to attack another
day.

**Measured as noise — be blunt about these:**

- **The fixture comment's "~15-20ms".** Not reproducible. The pre-fix binary on
  the 160-message shape reads ~6 ms whole-frame wall clock and ~5.4 ms CPU. The
  Metal leak fix is the likely reason, and the comment was not updated. The
  cost was real and worth fixing; the number in the file was stale.
- **Whole-frame wall clock, on this machine, entirely.** See entry 0. Every
  headline in this document is CPU time because the wall clock produced a
  confident backwards answer.
- **`TextMeasureCache` thrash.** I predicted the 4096-entry LRU would blow on a
  120-message thread, because the greedy wrapper makes a distinct cache key per
  word. It reads 100% with 463 entries. The prediction was wrong *for this
  fixture* — the text is templated and repeats — and I would not bet on it for
  real prose, but I did not measure real prose, so it goes here rather than in
  the findings.
- **`tool_out_lines` / the tool pile heights.** Suspected as per-frame string
  work over every tool message; measured at 0.008 ms/frame and 34 calls/frame,
  under a hundredth of the measure pass. Left alone.
- **`code_block_h`, the markdown scan, the syntax highlighter.** All inside
  `rich_body_h`, which is 0.21 ms/frame over 3.4 calls/frame — i.e. it runs for
  the *visible* messages only, which is correct. The scan was on the list of
  suspects and is not a problem.
- **Folding (`first_n_lines`, `is_folded`).** A live suspect on paper — it
  re-wraps a folded body every frame, uncached. It never fires on this fixture:
  `kFoldLines` is 40 and the fixture's assistant messages are ~15 lines. It
  remains a real per-frame cost for a thread of long pastes, and it is
  unmeasured because I had no fixture that triggered it. Named here so the next
  person does not have to rediscover the suspicion.

---

## 7. The scroll scenario that scrolled the wrong pane

- **What I wanted** — to measure the case the report was actually about.
- **What happened** — `HANABI_STRESS=scroll` drives `sidebar_scroll`, by debug
  name. There has never been a scenario for the transcript, so the pane with
  the large content in it had only ever been measured standing still.
- **Cost** — added `HANABI_STRESS=read`. Two false starts, both of which
  produced counters **byte-identical to an idle run** — `wrap_text` 55,584 in
  both, to the call — because the failure mode of a driver is silence:
  1. Writing `HasScrollView::scroll_target` is not enough. The pane pins itself
     to the bottom while its follow-latch is engaged and rewrites *both* offset
     and target every frame, so the target was clobbered before the offset ever
     moved. The driver moves the offset too now, which is what the pane's own
     jump-to-bottom and minimap-click paths do.
  2. 12 px/frame is inside the latch's own 24 px `nearEnd` band, so the pane
     re-armed follow and pinned back every frame. The transcript sweeps at
     40 px — one real wheel notch — and clears the band on the first frame. It
     sweeps up first, because a transcript opens at its bottom.
- **The rule** — `scroll_named` returns false when the view is not on screen
  and main ticks `stress.scroll_target_missing`, so "I scrolled nothing" is now
  distinguishable from "I scrolled and nothing moved". Without that the first
  version looked exactly like success.
- **Class** — `FOOTGUN` (hanabi's own harness)

---

## How to reproduce any of this

```bash
# One point on the curve, with the full phase + counter breakdown.
H=$(mktemp -d); mkdir -p "$H/Library/Application Support/hanabi"
echo '{"window_width":1180,"window_height":949,"open_tabs":["rbig"],"active_tab":"rbig","theme":"dark"}' \
  > "$H/Library/Application Support/hanabi/settings.json"
env HOME="$H" HANABI_WIN_W=1180 HANABI_WIN_H=949 HANABI_BACKEND=mock \
    HANABI_CONFIG=/tmp/none HANABI_BIG_TRANSCRIPT=1 HANABI_BIG_TURNS=30 \
    HANABI_PROF=1 HANABI_SOAK=900 HANABI_STRESS=idle \
    output/hanabi.exe --screenshot /tmp/o.png 2>&1 | grep '^\[prof\]'

# The scrolled case (the one the report was about).
#   HANABI_STRESS=read    sweeps the TRANSCRIPT
#   HANABI_STRESS=scroll  sweeps the SIDEBAR (what it has always meant)

# The gate: same work at 60 and 480 messages, gating the DIFFERENCE.
scripts/perf_transcript_slope.sh            # runs inside `make test`

# HANABI_BIG_TURNS=<n> is n turns = 4n messages (default 40 = 160).
```

---

## 8. The item list no longer walks the transcript on unchanged frames

The earlier cache made each message cheap to measure, but pass 1 still visited
all loaded messages on every frame. The measured curve that triggered this work
was 1.50 / 3.00 / 6.12 ms at 3,672 / 7,344 / 14,688 messages: linear, and 85%
of the largest frame.

`ecs::model::TranscriptItemIndex` now retains the item list and its total height
per `(pane, thread)`. Four LRU slots bound it to the two visible panes plus each
pane's previous thread. The cache key is the complete geometry contract: pane
width, date-divider setting, reasoning setting, long-message fold setting, tool
fold mode, unread boundary, find query, stream state and phase, font epoch, and
the pane's explicit message revision. Appends and message updates rebuild only
the affected suffix. Prepends and replacements rebuild the list because every
stored message index changes. Fold toggles invalidate the affected suffix in
both panes. Different-width panes never share a geometry slot.

Matched 300-frame runs on the same binary configuration and machine:

| loaded messages | pass 1 before | pass 1 after | CPU ratio | source visits/frame before | after | allocations/frame before | after | allocated bytes/frame before | after |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 3,672 | 1.896 ms | 0.122 ms | 0.064x | 3,672.3 | 12.4 | 3,074.4 | 3,087.2 | 467,951 | 397,212 |
| 7,344 | 3.857 ms | 0.244 ms | 0.063x | 7,344.3 | 24.6 | 3,625.3 | 3,647.6 | 634,850 | 491,727 |
| 14,688 | 9.329 ms | 0.730 ms | 0.078x | 14,688.3 | 49.1 | 4,517.6 | 4,560.9 | 940,055 | 657,208 |

The time column includes two cold index builds amortized over 300 frames. The
operation count is the stronger result: an unchanged frame visits zero source
messages, and the whole run visits only the cold build plus a short startup
suffix. Allocation call counts rise 0.4–1.0%; allocated bytes fall 15–30%.
That negative result matters: retaining the item vectors trades a few small
bookkeeping allocations for removing repeated large transient construction.

`scripts/perf_transcript_slope.sh` gates the ratio
`messages visited / (loaded messages × index calls)` at 0.02. The old path reads
1.0; the indexed 480-message fixture reads 0.0026. The gate was sabotaged by
forcing every lookup to rebuild and failed before the implementation was
restored. (`tests/unit/test_transcript_item_index.cpp` compared the incremental
result with a from-scratch reference across 3,000 randomized changes; section 9
replaces the index and the test.) `tests/unit/test_pane_memory.cpp` covers
same-ID content changes, unread changes, and two panes at different widths.

## 9. Layout work is bounded by the viewport, not by the thread

Section 8's index made an UNCHANGED frame cheap. It did not make a changed
one cheap: any global fact -- the pane width first among them -- rebuilt the
item list from message 0, so every applied size of a live resize visited every
message, summed every height, walked them again for the spacers and a third
time for the minimap. With every text measure a cache hit that was still four
O(N) passes per frame, and on a long thread that is the freeze the reader
reported ("the same freezing bug as the Swift version").

`src/ecs/transcript_ledger.h` replaces the item index. One scalar row per
message (`RowGeom`: a divider above, the body, an outcome line below, hidden
for a pile follower or a thinking row with reasoning off), heights in a Fenwick
tree (y of a row, row at a y, total: O(log N); a corrected height: one point
update), and the reader's place as an ANCHOR -- a message id, the row it was
at, and a pixel offset -- from which the scroll offset is DERIVED after the
rows around it are measured. A row is exact when it was measured under the
current epoch at a column width its own interval holds; otherwise its height
is an estimate that only positions content nobody can see. Nothing estimated
is ever built or hit-tested: `materialize` measures outward from the anchor
row until the viewport is covered by exact rows (edge clamps fill from the
edge), then half a viewport of overscan each side under a budget, and the
window it returns holds only exact rows. Width and font changes bump an epoch
or nothing; a mutation classifies only the rows it touched (grouping, author
rows and outcome lines are local facts of a row and its neighbour); reasoning
and date-divider toggles re-classify every row's metadata once, measuring
nothing. The minimap reads the rail at its own resolution: `railH / 2 px`
slices, each mapped to rows through the index and probed at up to six ranks.

What is O(N), by design, and counted under `ledger.reindexed`: the open
(newest 40), the one load-older that prepends the rest of the thread, a
reasoning/divider toggle, and -- on those same frames only -- rescaling the
never-measured rows' estimates by what the measured rows of their kind turned
out to be. Never a width step, a token, or a scroll.

### The bound, on the production path

`scripts/viewport_bound_gate.sh` (`zig build viewport-bound-gate`) runs
`tests/perf/viewport_bound_stimulus.e2e` -- HOME (the load-older prepend),
END, three PAGE_UPs, three resizes while scrolled up, a prompt whose reply the
mock streams while scrolled up, wheel both ways, END, a resize while following
-- on the heterogeneous fixture (`HANABI_BIG_EVENTS=1`: bubbles, thinking, tool
piles, sub-agents, deliveries, events) at three lengths, same window, and
reads the worst frame. Pasted from the run at bb8cf25:

| messages | rows visited, max/frame | rows measured, max/frame | rows built, max/frame | minimap probes, max/frame | reindexed | recalibrated | unfilled frames |
|---|---|---|---|---|---|---|---|
| 575 | 17 | 12 | 31 | 882 | 613 (open 38 + prepend 575) | 613 | 0 |
| 5,736 | 16 | 12 | 32 | 2,378 | 5,774 | 5,774 | 0 |
| 57,345 | 17 | 12 | 32 | 2,187 | 57,383 | 57,383 | 0 |

(`reindexed` is the structural metadata pass, `recalibrated` the estimate
rescale on those same frames; both are the open plus the one load-older and
nothing else. Index time is O(total text bytes) on those frames: the hint
counts each never-measured row's hard lines once.)

`--selftest` runs the same with `HANABI_LEDGER_EAGER=1`, which measures every
row every frame (the shape this replaced): 365 → 3,500 rows visited from 575
to 5,736 messages, and the gate fails its bound. The b6d82ef binary, which has
no ledger counters, fails closed.

The model alone, `tests/unit/test_transcript_ledger.cpp`: an identical 200-row
tail behind 100 / 2,800 / 29,800 rows of history reads exactly equal counts per
frame (settled 6 visited / 0 measured; scroll-up 36 / 35; width 12 / 9; tail
append while scrolled up 5 / 0; font 12 / 11); a 5,000-follower pile straddling
the window is crossed in under 80 visits; the anchor holds its row and pixel
through a prepend of 300, a 10× height correction above it, an edit of the
visible neighbour and a tail append while following; two notes a frame (a
streamed token is an append and an update) cost no rebuild across 30 tokens;
the index does not drift over a million point updates.

### What the reader sees

The same pixels as before where it matters: the wheel probes (one notch, three
notches from the bottom) and the first turn's position after HOME are identical
to b6d82ef; `tests/ui` passes with one pin changed -- the bottom pad's absolute
y after HOME, which depended on every row between being exact, now pins the
first turn's own y instead. What changed: the scrollbar and the rail proportion
unvisited history by estimate until it is visited, and a page or a jump into
unmeasured rows lands where the exact rows say, with the rows between measured
upward from there.

### Limitations, stated

- A single enormous EXPANDED message is one row: measured whole when it is in
  view, O(its lines) per new width, and painted by `render_rich_body`, which
  walks every segment each frame to place the ones in view.
  `tests/perf/giant_row_stimulus.e2e` with `HANABI_LONGMSG_LINES=5000`
  (expanded from the bottom, five resizes, two pages): measure
  `measure.bubble_h` 59.1 ms over 17 measures = 3.5 ms per width step; paint
  `text.count_lines` 1,110,446 memo hits over 292 frames = ~3,800 a frame,
  3.1 s total = ~10 ms a frame while its tail is in view. The paint cost is
  the renderer's and predates this change; neither is bounded by the
  viewport. Paragraph sub-rows are the follow-up, not this change.
- A tool pile is one row whose height is O(its run) to measure, once per
  width, when its lead is in view.
- Find stays whole-thread (its contract), and its memo re-collects on every
  streamed token while the find bar is open; unchanged here.
- Two panes on one thread at two widths keep two ledgers (~40 bytes a row
  each).
