# Allocations: what the frame asks malloc for, and how often

**Why this file exists.** `docs/perf/MEMORY.md` is about memory the app KEEPS.
This one is about memory it borrows and gives back — four thousand times a
frame, sixty times a second, forever. Every gate in the repo was green while it
did, and they were right to be: nothing leaked. The app allocated 3,535 times
per frame sitting still on the Home view and returned every one of them before
the next frame, so the soak gate's slope was flat, RSS was flat, and the live
block count moved by −0.6 KB per thousand frames.

The reported symptom was "gets slower and slower until it freezes". A leak
produces that. So does malloc traffic, and the two are indistinguishable from
the outside.

Everything below was measured on `the laptop` on 2026-08-25,
against `main` at `ddb391c`, on a box running four other agents' builds with
load averages between 10 and 34. `main` moved four times during the work
(`perf/scroll`, `perf/text`, `perf/retire`, `perf/stress`, `perf/gpu`) and
every number here was re-taken after each rebase; the three arms read
identically at `cc9fae1`, `9ba8bb2` and `ddb391c`, which is worth saying
rather than chasing — none of those branches touched what this one is about,
and the counter is exact enough to prove it.

---

## The headline

| arm | before | after | |
| --- | ---: | ---: | --- |
| 20 sessions, Home | 2,550.0 | **827.0** | −68% |
| 2000 sessions, Home | 3,535.0 | **1,197.0** | −66% |
| 2000 sessions, 480-message thread | 6,687.0 | **2,740.0** | −59% |

Operator-new calls per frame, steady state. At 60 fps the 2000-session Home
view went from 212,100 mallocs a second to 71,820.

---

## The instrument, and why the obvious one does not work

`MallocStackLogging=1` plus `malloc_history <pid> -allBySize` is the tool that
found the Metal autorelease leak in a single run, and `docs/perf/GATES.md`
points at it. **It cannot see any of this.** `-allBySize` walks the blocks that
are LIVE at the moment it attaches; the frame frees everything it allocates, so
against this app mid-soak the top ten rows are Metal device init, the sokol
buffers and the mock catalog — every one of them one-time — and not a single
frame allocation. That was verified on a real run before it was believed, and
it is a property of the tool rather than of this app: it is a leak finder, and
this is not a leak. (`malloc_history -allEvents` is not blind, and emits every
malloc and free in order: ~250,000 records for a 60-frame run.)

What works is three things, in this order.

### 1. How many? — `HANABI_PROF=1`

`src/util/prof.h` counts every `operator new`. `src/util/soak.h` now reports it
per bucket and as a steady-state figure in the verdict:

```
[soak] frame    400  ... live 55907 blocks / 43641 KB  allocs    1197.0 /f
[soak]   allocs/frame  1197.0  operator new calls, steady state   1450  ok  83% of ceiling
```

**This number is deterministic.** Not "stable", not "low-variance" — the same
build on the same fixture reports the same value on every run and in every
bucket of a run, to within one allocation, while the same binary's wall-clock
frame time moved between 1.6 ms and 6.5 ms with the box's load during these
very measurements. That is the property the ratio gates in `GATES.md` were
reaching for, and an allocation count gets it for nothing.

### 2. Where? — `HANABI_PROF_SITES=1` and `scripts/alloc_sites.sh`

Hashes the top eight return addresses at every allocation into a fixed table
and prints the busiest forty. The recorder allocates nothing — an allocating
profiler of allocations recurses on its first call — and walks the frame
pointer chain with bounds checks rather than `__builtin_return_address(1+)`,
which is documented to be allowed to fault.

```bash
scripts/alloc_sites.sh 2000 300             # Home, big catalog
HANABI_SITES_BIG=1 scripts/alloc_sites.sh   # with a 480-message thread open
```

Two details are what make it usable, and both were added after the first
version was useless:

- **Every loaded image is printed with its load address**, so `atos` can be
  pointed at the right one per frame. Without it the largest allocation source
  in the whole app rendered as `0x18561dce8` for a full afternoon, because
  `atos -o hanabi.exe` cannot resolve an address inside libc++.
- **Costs are rolled up to the innermost frame that is hanabi's own code.** The
  raw table is nineteen rows of `string::__init_copy_ctor_external` and one of
  `ComponentConfig::ComponentConfig` — true, and useless. One app function
  reaches the allocator down a dozen different vendor paths and only shows its
  real size once they are collapsed. Every fix after the first was found in the
  rolled-up table.

### 3. Did it stay fixed? — `make alloc-gate`

`scripts/alloc_gate.sh`, in `make test`. Three fixtures, an absolute ceiling on
each, ~20% of headroom. See `docs/perf/GATES.md`.

---

## What was actually costing it

Ordered by what they were worth. Every number is allocations per frame.

### 1. The widget identity hash: 2,164/frame, 64% of everything

`afterhours::ui::imm::mk()` is called once per widget per frame — that is what
gives an immediate-mode widget a stable entity. It derived its key by streaming
the parent id, the absolute source path, the line, the column and the fully
expanded function signature into a `std::stringstream` and hashing the
resulting `std::string`. In this app that string is routinely 200 to 400
characters, built a character at a time through `stringbuf::overflow`.

Worked around with hanabi's own `mk` (retired at pin 9ff9079, once upstream
`hash_call_site` landed in `5996464`) hashing the same five
facts with no string at all — file and function by POINTER, which is stable for
the life of the process and is the only property a key that is never persisted
needs. Upstream ask: `afterhours_gaps.md` **upstream 5996464**.

It stacks with `src/ui/widget_epoch.h`, which was already wrapping `mk` for a
different reason (stamping the frame that built each widget, for retirement).
Two seams on the same function: one makes the key cheap, the other records when
it was used.

### 2. `ComponentConfig` is copied four times per widget; one of the four was ours

```
div(ctx, ep, ComponentConfig config)                     # BY VALUE  -> copy  <- ours
  init_component(ctx, ep, config, ...)                   # by reference
    config = overwrite_defaults(ctx, config, ...)        # BY VALUE  -> copy
      config = merge_with_defaults(...)                  #   result = config -> copy
    add_missing_components(ctx, e, p, config, ...)       # BY VALUE  -> copy
```

Every `std::string`, `std::vector<TextSpan>` and `std::function` the config
carries is re-allocated per copy. A 40-character card title costs 4.28
allocations a frame, and the label is the content — it cannot be shortened
under libc++'s 22-character small-string buffer without changing what is on
screen.

**The first copy was hanabi's own, and it was invisible.** afterhours takes the
config by value precisely so a caller can move into it — but the fluent builder
returns `ComponentConfig&`, so an inline `ComponentConfig{}.with_label(...)`
chain is an LVALUE and the parameter is copy-constructed. `src/ui/div.h` moves
instead; `src/ecs/ui_imports.h` binds every ECS call site to it and not one of
the 326 call sites changed. Measured against a frozen base binary built at
`97c567e`, 600-frame runs, reproduced to the unit:

| arm | before | after | |
| --- | ---: | ---: | --- |
| 20 sessions, Home | 829.0 | **740.0** | −10.7% |
| 2000 sessions, Home | 1,181.0 | **1,034.0** | −12.4% |
| 20 tabs in overflow | 680.0 | **640.0** | −5.9% |
| 2000 sessions, 480-message thread | 2,707.0 | **2,599.0** | −4.0% |
| six-line draft in the composer | 1,044.0 | **955.0** | −8.5% |

`tests/unit/test_div_move.cpp` pins it at exactly one allocation per widget
through the real `imm::div` path, and shows the same loop with a small-string
label saving nothing — which is why a sub-line that is just an age was never
worth touching. It also pins what a NAMED config costs: `div` moves one too, so
the variable is consumed and a second `div` with it renders blank.
`scripts/check_div_routing.py` guards all of that — the one `using` that binds
the wrapper, an unqualified `div()` in a file that does not include
`src/ecs/ui_imports.h` (ADL finds the library's `div` with no error and no pixel
changed), and any of the 12 named-config call sites growing a second use or
hoisting its config out of the block that hands it over.

**The other three copies are upstream's**, and there is no app-side lever on
them: they are made inside `init_component`, from whatever it is handed.
`afterhours_gaps.md` **#181**.

### 3. A disabled probe's ARGUMENTS: 153/frame, and 0.34 ms

```cpp
hanabi::mprobe::compare("richbody", rich_body_h(shown, textW), y - probeStartY);
```

`compare` returns immediately unless `HANABI_PROBE_MEASURE=1`. Its arguments do
not: `rich_body_h` is a complete second measure pass over the message body, and
it ran for every visible bubble on every frame in every build anyone has run,
to produce a float that was discarded. One `if`.

The general form is worth remembering: **a guard inside the callee does nothing
for the cost of the arguments.** Anything expensive handed to a diagnostic
needs the guard at the CALL site.

### 4. `std::function` captures that do not fit: ~340/frame

libc++'s `std::function` holds 24 bytes inline. A lambda capturing two
`std::string`s and a `shared_ptr` is a malloc for the function plus one per
string — and then the ComponentConfig copies above clone all of it, three more
times. Nine allocations per transcript line per frame.

Fixed by parking the state on the line's ENTITY (`ecs::LineDrawState`) — which
is the stable thing across frames, that being the whole point of `mk()` — and
capturing one pointer to it. Assigning into the component's existing strings
reuses their capacity, so a steady frame allocates nothing.

**The rule this gives:** in a per-widget draw callback, capture ≤ 24 bytes or
capture a pointer to somewhere that outlives the frame. Never capture a string
by value.

### 5. `std::set` nodes for the focusable set: 391/frame

`UIContext::focused_ids` is a `std::set<EntityID>` cleared and refilled every
frame, so every focusable widget costs a red-black-tree node malloc. Widgets
count as focusable if they carry a click listener — which in hanabi included
every transcript LINE (an empty listener, attached only to get hover and press
plumbing for drag-select) and, before the rail became one painted control,
every minimap MARK.

`with_skip_tabbing(true)` takes them out, and tabbing out of a long thread no
longer walks several hundred stops to reach the composer — so the allocation
fix and the behaviour fix are the same change. The ~242 widgets that
legitimately are focusable still pay — 634 before (`afterhours_gaps.md` #183),
392 of them taken out by the skip. `afterhours_gaps.md` **#183**.

### 6. Pure derivations recomputed per row per frame: ~190/frame

`digest_card` rebuilt each card's displayed title from scratch every frame: a
copy to strip a leading `[P] `, a second string to collapse whitespace, a third
to ellipsize. The sidebar had solved this for its rows; the Home cards had not.
They now share `hanabi::text::TextKeyCache` (`src/util/text_cache.h`).

The pattern, and it is the one to reach for first: **key the memo on the whole
argument tuple of a pure function**, look it up heterogeneously so a
`string_view` can search the map, and return by reference. Then a changed input
is a different key rather than a stale entry, and a hit costs a hash and a
compare and no allocation at all.

---

### 7. A case-insensitive filter that copies its haystack: ~1/session/frame

`to_lower(haystack).find(needle)` is how every case-insensitive substring test
that runs PER CANDIDATE in a UI filter was spelled. (The two corpus scanners,
`hanabi::search::json_field_contains` and `search::session_index`, were never
spelled that way — they scan bytes that are already lowered.) It builds a
lowercased copy of the haystack and frees it, and a FILTER runs it once per
candidate — so a filter over the catalog pays one malloc per session per frame,
for as long as the filter is on screen.

Two filters do that, and both had gone unmeasured because every arm in
`alloc_gate.sh` had an EMPTY query, which is the one state of a filter that
costs nothing:

| arm | before | after | |
| --- | ---: | ---: | --- |
| sidebar search, 2,020 sessions | 3,190.0 | **1,380.1** | −57% |
| sidebar search, 20,020 sessions | 20,514.7 | **2,504.8** | −88% |
| palette, 2,020 sessions, no match | 2,658.0 | **643.0** | −76% |
| palette, 20,020 sessions, no match | 20,689.0 | **674.0** | −97% |

The palette rows are the shape of the whole entry: with the filter open over a
20,020-session catalog the frame allocated 20,689 times, and with it closed it
allocated 640. Opening a text field multiplied the app's malloc traffic by
thirty-two, and the two figures after it are 674 and 640.

`fmtutil::contains_lower` folds the haystack a byte at a time against an
already-lowered needle and never builds a string. The needle is lowered once
per frame by the caller rather than once per candidate, which is where
`PaletteSystem::build_rows`'s second `to_lower` went.

Frame CPU, thread clock, min-of-bucket over 600 frames, median of 5 to 7
interleaved runs on `the shared Mac`:

| | before | after | |
| --- | ---: | ---: | --- |
| `sidebar.collect`, search @ 2,020 | 0.2401 ms/f | **0.1572 ms/f** | 1.53x |
| `sidebar.collect`, search @ 20,020 | 2.4351 ms/f | **1.6721 ms/f** | 1.46x |
| whole frame, search @ 20,020 | 3.255 ms/f | **2.652 ms/f** | 1.23x |
| whole frame, palette @ 20,020 | 1.854 ms/f | **1.421 ms/f** | 1.30x |

**A pre-lowercased title index was measured and rejected.** Keeping every
title's lowercased bytes in one packed buffer, rebuilt on
`sessionCatalogRevision`, so the scan could use libc++'s own `find`: 0.997x at
2,020 sessions and 1.033x at 20,020, for ~800 KB of duplicated titles and a
second index to invalidate. That is inside this box's spread, and the reason
is the useful part — what is left in `sidebar.collect` after the allocation
goes is the WALK over `SessionSummary`, not the case folding, and a title
index cannot make a catalog smaller.

Gated by `alloc_gate.sh`'s `search2000` and `palette2000` arms;
`scripts/gate_audit.py alloc.ci_copies_haystack` puts the copy back and reads
247% and 341% of ceiling with the other five arms green (the search figure is
against the tightened 1130 ceiling entry 8 sets; it read 192% against the 1660
this entry originally set). Pinned at unit level
by `tests/unit/test_contains_lower.cpp`, which is a differential against the
exact expression it replaced (432 pairs) plus an allocation count: 0 for
`contains_lower` over 512 titles against 512 for `to_lower().find()`.

**Still copying, deliberately:** `hanabi::snippet_text::extract` lowercases both
sides, because it needs the match OFFSET and not a yes/no. It is reached only
for a row whose transcript is already held in memory, and `snippet_for`
(`sidebar_system.h`) walks that transcript's messages until one hits — so a
single row on a long held thread can pay hundreds of copies, not one. It is
still two orders of magnitude off this entry, because the rows that enter that
loop are the handful on screen with a cached transcript rather than every
session in the catalog, and nothing in the repo measures it. Giving it an
offset-returning variant is a second primitive for a cost with no reading
behind it; the honest note is that the bound here is "few rows", not "few
calls".

---

### 8. The sidebar SNIPPET: a draw callback that captured two strings, and a cut that copied its line

Entry 4's rule — *in a per-widget draw callback, capture ≤ 24 bytes or capture a
pointer to somewhere that outlives the frame; never capture a string by value* —
was applied to the transcript and not to the sidebar. `render_snippet`'s
`on_draw_bg` captured `text` and `q`, so the function itself was a malloc, the
two strings inside it were two more, and afterhours cloned all of it with each
of its three `ComponentConfig` copies. It is the last by-value string capture in
a draw callback in the app; a grep over `src/` finds no other.

Entry 7 closed the two FILTERS and said so explicitly about what it left:
"Still copying, deliberately: `hanabi::snippet_text::extract` lowercases both
sides… nothing in the repo measures it." Something does now. Over a 2,020-session
catalog with a live query, `extract` is reached ~35 times a frame — once per
message of every held transcript the sidebar scans until one hits — and each
call built a lowercased copy of the whole message and returned a fresh string.

Both live on the SNIPPET path, which only a row carrying a search result builds,
so the other six `alloc_gate.sh` arms are untouched to the allocation.

| | before | after | |
| --- | ---: | ---: | --- |
| sidebar search, 2,020 sessions — draw state on the entity | 1,380.1 | **1,009.8** | −26.8% |
| …and the cut into a reused buffer | 1,009.8 | **943.0** | −6.6% |
| both, against `e26324e` | 1,380.1 | **943.0** | −31.7% |

Measured on `the shared Mac`, 2026-09-02, 800-frame runs at buckets of 200,
each figure the median of the last three buckets, 12 interleaved repetitions per
side. Every repetition read the same value to the tenth; the allocation counter
is exact, which is the property entry 1 relies on too.

**Frame CPU did not move, and the honest reason is that this instrument cannot
see a move that small.** A NULL CONTROL — the same binary A/B'd against itself,
12 balanced repetitions — reported −2.37% on the search arm's thread-clock
min-of-bucket. Every CPU delta measured for these two changes (−1.6% to +2.5%,
across arms whose allocation counts did not move at all) is inside that. What
these changes buy is malloc traffic, not milliseconds: at 60 fps the search
frame went from 82,806 mallocs a second to 56,580.

`ecs::LineDrawState` is reused rather than copied — it is what a line's draw
callbacks need parked on the line's entity, and a snippet is a line.
`fmtutil::find_lower` is `contains_lower`'s offset-returning sibling, and
`contains_lower` is now expressed in terms of it so there is one scan and not
two. `snippet_text::extract_into` writes into the caller's buffer;
`snippet_text::extract` is kept as the value-returning spelling the unit test
drives.

Gated two ways, because one ceiling could not bite both:
`alloc_gate.sh`'s `search2000` ceiling comes down 1660 → 1130, and a revert of
the capture (`gate_audit.py alloc.snippet_captures_strings`) then reads 1,313.4
— 116%, red. The tightening is what gates experiment 1 at all: that same
revert against the old 1660 ceiling is 79%, green. And `tests/unit/test_snippet_text.cpp`
gains a differential (3,584 (line, query) pairs agree with the copying
spelling) plus an allocation arm that reads 0 for `extract_into` against 1,413
for the body it replaced, over the same 512 lines. That second gate is not
decoration: reverting the cut ALONE reads 1,009.8 against the 1,130 ceiling —
89%, green — so no frame-level ceiling can hold it.
`gate_audit.py alloc.snippet_copies_line` puts the copying cut back and the
test goes red at 512 allocations against 0, with its differential still green,
which is the proof that the two defects are separable and both are held.

---

## Where the remaining 2,740 goes (480-message thread)

| | allocs/frame | whose |
| --- | ---: | --- |
| afterhours systems (`HandleTabbing`, `RenderImm`, layout) | ~1,900 | upstream |
| ComponentConfig label copies | ~470 | upstream (#181) |
| hanabi's own remaining build work | ~370 | ours |

**Two thirds of what is left is inside the library**, and the gap upstream fixed in `5996464`, #181 and #183
are the three asks that would move it. That is a different position from where
this started, where two thirds of it was hanabi's.

Since that table was taken, `src/ui/div.h` removed the one copy in the #181 row
that was ours. The two figures are on different bases and do not subtract: the
2,740 above is the 2026-08-25 measurement on `the laptop`, while on the frozen
base binary at `97c567e` this same arm reads 2,707. `src/ui/div.h` takes that
2,707 to **2,599** — 108 allocations a frame, all of them off the #181 row,
which leaves that row at **~360**.

---

## The December 2026 pass: the counters came back, and most of the rest is upstream

The ceilings didn't move. Thread and narrow ask now pass, and every other arm
is still red because the pinned library spends most of its frame before
Hanabi's own code gets a say. That's worth keeping visible. Raising a ceiling
to cover `contains_arabic` would also hide the next regression on this side.

Measured against main `2710cf12`, 600 frames an arm:

| arm | before | after | ceiling | verdict |
| --- | ---: | ---: | ---: | --- |
| home20 | 1,761.0 | 1,206.0 | 670 | red |
| home2000 | 1,880.0 | 1,304.0 | 730 | red |
| tabs20 | 1,723.0 | 1,048.0 | 770 | red |
| thread480 | 3,756.0 | 2,276.0 | 3,120 | green |
| draft6 | 1,828.0 | 1,269.0 | 920 | red |
| search2000 | 2,857.3 | 1,649.0 | 1,130 | red |
| palette2000 | 1,985.0 | 1,395.0 | 780 | red |
| askbig | 2,330.0 | 1,433.0 | 1,200 | red |
| asknarrow | 1,823.0 | 1,063.0 | 1,200 | green |

Start with the instrument, because it lied first. Site recording had been
collecting startup and all 120 settle frames, then dividing the lot by the
measured frames alone. A 300-frame Home profile read 3,007.8 allocations a
frame while the gate read 1,880, and one-time catalog work looked like frame
traffic. `prof::reset_sites()` now clears just the site table after settle.
Phase counters stay put, since the gate's floors need to know whether a
memoized catalog walk happened while settling.

What Hanabi stopped doing:

- Singleton reads use the entity collection's membership list instead of
  building an `EntityQuery`. That's 300-350 allocations a frame off every arm,
  and the unit test measures the lookup at zero over 500 calls against 2,500
  for the query.
- A pane wearing the chrome palette no longer restores a palette nothing
  changed. A differently themed pane shares one capture instead of copying a
  couple of kilobytes of tokens into every closure.
- Markdown blocks, numeric runs, wrapped ask lines, and ordinary transcript
  lines are views now. Settled search keeps its drawn ids and ranking instead
  of rebuilding hash nodes for hits nothing unfolded.
- Fluent `ComponentConfig` chains move into the widget. The routing checker
  rejects self-assignments and named chains that aren't wrapped in
  `built_config(...)`, because this one will otherwise creep back a call site
  at a time.
- Assistant hug widths sit in the render cache under the shown text itself.
  Paint-only widgets dropped their space labels — 125 static sites — after
  accessibility learned to read `IsDisabled` rather than inferring it from a
  label.
- Layout leaves, shares, and panes stay inline at ordinary sizes, workspace
  sync compacts in place, pane recency splices its list node, and the ask card
  reads its wrap memo by reference.

Here's what's left, from fresh steady-state site profiles:

| profile | total | Arabic decode | tab order | pseudo-localize | accessible name | other library | Hanabi/std at a Hanabi call |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Home, 2,000 | 1,304 | 548 | 365 | 106 | 53 | 86 | 146 |
| 480-message thread | 2,276 | 854 | 529 | 150 | 51 | 127 | 565 |
| Six-line draft | 1,269 | 558 | 357 | 80 | 40 | 83 | 151 |
| Palette, 2,000 | 1,395 | 580 | 399 | 106 | 53 | 88 | 169 |

Gaps #622 and #613 own the first three library columns: `contains_arabic`
heap-decodes every label, `build_tab_order` builds a `std::set` of the UI tree
every frame, and `apply_label` copies long labels through
`pseudo_localize(..., None)` twice. On Home those three alone are 1,019 of
1,304 allocations. Even a Hanabi that allocated nothing at all would miss the
730 ceiling by a wide margin.

The last column isn't pure ownership either. It counts allocations the public
API makes unavoidable, like copying a real label or styled spans into a config.
The thread's 565 is mostly that plus inline markdown parsing for visible rich
lines — the span reserve alone was 36 calls and about 41 KB a frame — resolved
runs, styled-label copies, and line hosts. Caching the parse doesn't obviously
help, since copying spans, styles, visible text, and run strings out of a memo
costs about what parsing costs. That needs a library config that can borrow or
share spans before it's worth another pass.

One trap for the next person: `reserve()` can cost more than it saves. Reserving
22 extra bytes for an ask id pushed short ids out of the small-string buffer,
and askbig went up 242 allocations a frame. Reserve only once you know the
string won't stay short.

---

## Traps this cost time to learn

**`git stash` is per-REPOSITORY, not per-worktree.** Eighty worktrees share one
stash stack. A `git stash` here and a `git stash pop` there popped another
agent's entry into this tree; it conflicted, which is the only reason their work
survived. Do not use `git stash` in this repo at all — commit to your branch, or
write a patch file.

**zsh does not word-split an unquoted expansion.** A measurement harness that
built `"HANABI_BIG_TRANSCRIPT=1 HANABI_BIG_TURNS=120"` as one string and passed
it as `$4` to `env` sets ONE variable named `HANABI_BIG_TRANSCRIPT` whose value
is `1 HANABI_BIG_TURNS=120`. It is truthy, so the big transcript switched on and
the turn count silently did not — a fixture half the intended size, reported
with the intended size's name, for an afternoon. Pass env assignments as
separate argv entries. Both scripts here do, with a comment saying why.

**A number that is the same twice is not necessarily the same number you meant.**
The above reproduced to the unit across runs, which is exactly what made it
convincing and wrong.

**Re-measure after a rebase.** `main` moved three times during this work
(`perf/scroll`, `perf/text`, `perf/retire`), and each merge changed the
baseline these numbers are against. One of the fixes here — a memo for the
wrapped-line count — was landed by `perf/text` first and better, and was
dropped from this branch rather than reported twice.

---

## How to check a change against this

```bash
make alloc-gate                             # the verdict, ~20 s
scripts/alloc_sites.sh 2000 300             # where, Home
HANABI_SITES_BIG=1 scripts/alloc_sites.sh   # where, with a thread open
```

If the gate goes red the failure text names the four causes this project has
actually had, in the order they turned up, and the command that lists the call
sites. They are, once more, in that order: a `std::string` over 22 characters
built per widget per frame; a pure derivation recomputed instead of memoized; a
`std::function` capture over 24 bytes; a container rebuilt by value or grown
without `reserve()`.

### The lists Hanabi still owned

A later pass profiled the same arms and took the heap lists that were still
ours, without touching the library. A parsed line's spans and styles live
inline at ordinary sizes, resolving or slicing a line makes its runs the
same way, and readers take a span so the draw state's copies keep their
reused capacity. Around the transcript, the shell frame table and pane
order, the board and search memo keys, the search index's few held
transcripts, and a chord's keycaps all stopped building heap containers
every frame; the command system also stopped copying every saved view to
count the shelves.

| arm | before | after |
| --- | ---: | ---: |
| home20 | 1,206.0 | 1,191.0 |
| home2000 | 1,304.0 | 1,290.0 |
| tabs20 | 1,047.0 | 1,024.0 |
| thread480 | 2,278.1 | 2,121.0 |
| draft6 | 1,269.0 | 1,254.0 |
| search2000 | 1,649.7 | 1,633.0 |
| palette2000 | 1,395.0 | 1,369.0 |
| askbig | 1,430.0 | 1,394.0 |
| asknarrow | 1,061.0 | 1,040.0 |

Every arm moved down, and the thread moved most because that's where the
lines are. The ceilings still fail where they failed before — #622 and
#613 still own most of the frame — so they didn't change. The RAM gate
passed at 374.2 MiB phys footprint, idle stayed at 20 full frames over
1,200 callbacks, and all 245 screenshots stayed within threshold before
the generated captures were deleted.
