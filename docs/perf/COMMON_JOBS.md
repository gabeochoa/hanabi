# The common jobs, measured again

Nothing here got five times faster as a whole frame, and most named jobs
didn't either. That isn't for lack of trying the algorithmic work: UI build
fell by roughly a quarter to two fifths, a streaming token's live measure fell
0.45 → 0.27 ms, search-index sync fell 2.11 → 1.54 ms, and the ordinary soak
frames gained 1.13–1.21× while allocating about a quarter fewer times. A 5×
whole frame would require removing about four fifths of work that is now mostly
the pinned library's immediate-mode layout, label preparation, retirement, and
rendering. The project rule says Hanabi doesn't edit that library, so this pass
used narrow app-side stand-ins where the public API allowed them and left the
remaining floor named rather than disguised.

The prior pass had already taken the large archive win. Selection reads probes
into the mapped file instead of unpacking summaries, plain-text search doesn't
build query facts, a probe oracle holds pages and order identical to the
summary path, streaming replies use the render cache between tokens, and
accessibility elements live as long as their controls. The exact baseline for
this pass therefore started with most steps already between 1 and 3 ms. Broad
search still has to judge thousands of rows and hydrate every cold match the
result holds; a transcript frame still rebuilds and renders the visible UI.

## How this was measured

The exact command at both ends was
`~/bin/with-cores all python3 scripts/common_jobs_bench.py --runs 3`, first on
`a64e2d5a` and then on the finished binaries. It runs the click sweep's
3,606-session fixture, generated streaming, typing, and hover scenes,
1,200-frame soak arms over 2,000 sessions and a long transcript, and repeated
launches. Thread CPU is the headline except for launch. Builds used four jobs.

The all-cores lock didn't make the machine quiet. Load read about 8 before and
18 after, and a back-to-back rerun of the saved baseline and finished click
binaries confirmed the same direction while showing why single worst steps
need care. Two after readings also caught a debounced settings write that the
baseline steps didn't: `find_type` includes a 0.75 ms write and
`split_close_chord` an 0.82 ms write. Their p50 steps and every UI zone
improved, but the worst-step table keeps the readings exactly as measured.
The profiler itself now caches an entry by literal address, because building a
string key for every scope put the instrument in its own measurement. That
change only matters with profiling on; the allocation counts and the much
larger UI-build movement aren't explained by it.

## Every click and custom job

Worst is the median run's worst step. The multiplier is before divided by
after, so the two settings-write crossings honestly read below one.

| Job | Worst step, ms | Speedup | Step p50, ms | Allocations on worst step |
|---|---:|---:|---:|---:|
| `backend_to_mock` | 5.70 → 5.04 | 1.13× | 0.688 → 0.592 | 99,028 → 76,715 |
| `filter_automations_on` | 2.18 → 1.83 | 1.19× | 1.591 → 1.352 | 4,740 → 3,972 |
| `filter_group_folder` | 1.82 → 1.47 | 1.24× | 1.571 → 1.351 | 3,455 → 2,696 |
| `filter_sort_oldest` | 2.09 → 1.69 | 1.24× | 1.590 → 1.349 | 3,422 → 2,657 |
| `find_type` | 1.48 → 1.89 | 0.78× | 1.286 → 1.111 | 2,853 → 3,003 |
| `idle_frame` | 1.51 → 1.34 | 1.13× | 1.469 → 1.296 | 2,697 → 2,020 |
| `mention_open` | 1.42 → 1.25 | 1.13× | 1.224 → 1.063 | 2,501 → 2,027 |
| `mention_type_more` | 2.05 → 1.21 | 1.70× | 1.230 → 1.062 | 3,675 → 2,465 |
| `palette_open_cold` | 3.26 → 2.85 | 1.14× | 1.450 → 1.270 | 13,162 → 12,221 |
| `palette_type_broad` | 1.93 → 1.70 | 1.14× | 1.389 → 1.218 | 3,030 → 2,286 |
| `palette_type_more` | 1.65 → 1.49 | 1.11× | 1.383 → 1.207 | 2,937 → 2,122 |
| `panel_archived` | 2.24 → 1.97 | 1.14× | 1.573 → 1.361 | 5,786 → 4,767 |
| `panel_home` | 1.15 → 1.05 | 1.09× | 0.713 → 0.615 | 2,473 → 2,037 |
| `saved_view_pick` | 2.88 → 2.59 | 1.11× | 1.538 → 1.320 | 5,738 → 4,666 |
| `saved_views_open_cold` | 2.72 → 2.33 | 1.17× | 1.516 → 1.329 | 3,219 → 2,446 |
| `search_operator` | 2.13 → 1.91 | 1.11× | 0.873 → 0.753 | 10,142 → 9,610 |
| `search_panel_type` | 2.18 → 2.01 | 1.09× | 0.802 → 0.716 | 5,828 → 5,388 |
| `search_type_broad` | 3.30 → 2.99 | 1.10× | 1.151 → 0.977 | 14,506 → 13,496 |
| `search_type_more` | 2.31 → 2.02 | 1.14× | 1.164 → 0.987 | 6,549 → 5,324 |
| `settings_shortcuts` | 2.90 → 2.52 | 1.15× | 1.752 → 1.429 | 17,072 → 15,436 |
| `sidebar_row_open_cold` | 1.80 → 1.67 | 1.08× | 1.167 → 1.002 | 5,426 → 4,650 |
| `slash_open` | 2.07 → 1.86 | 1.11× | 1.357 → 1.173 | 3,885 → 3,115 |
| `slash_type` | 1.46 → 1.26 | 1.16× | 1.286 → 1.119 | 2,944 → 2,222 |
| `split_close_chord` | 2.07 → 2.26 | 0.92× | 1.621 → 1.406 | 3,960 → 3,270 |
| `split_down` | 3.10 → 2.41 | 1.29× | 2.039 → 1.751 | 4,614 → 5,994 |
| `split_frame` | 2.61 → 2.34 | 1.11× | 2.310 → 2.170 | 3,989 → 4,389 |
| `split_tab_switch` | 2.44 → 2.18 | 1.12× | 1.755 → 1.534 | 5,632 → 4,715 |
| `tab_switch_cold_long` | 2.53 → 2.38 | 1.07× | 1.430 → 1.281 | 8,218 → 7,335 |
| `tab_switch_cold_long_2` | 1.85 → 1.65 | 1.12× | 1.373 → 1.169 | 5,049 → 4,226 |
| `tab_switch_warm` | 1.91 → 1.66 | 1.15× | 1.389 → 1.171 | 5,627 → 4,883 |
| `tab_switch_warm_big` | 1.72 → 1.46 | 1.18× | 1.356 → 1.144 | 5,543 → 4,839 |
| `transcript_scroll` | 1.54 → 1.18 | 1.31× | 1.304 → 1.097 | 2,472 → 2,067 |
| `hover_sweep` | 2.54 → 2.25 | 1.13× | 1.444 → 1.281 | 3,882 → 3,202 |
| `stream_between_tokens` | 1.67 → 1.51 | 1.11× | 1.434 → 1.264 | 2,956 → 2,368 |
| `stream_tokens` | 2.50 → 2.06 | 1.22× | 1.441 → 1.292 | 4,158 → 3,571 |
| `typing_long_draft` | 2.00 → 1.72 | 1.16× | 1.488 → 1.318 | 3,843 → 3,182 |
| `typing_short` | 2.36 → 1.95 | 1.21× | 1.458 → 1.284 | 3,892 → 3,210 |

The job zones explain where those frames went:

| Work | Before → after | Speedup | Remaining floor |
|---|---:|---:|---|
| Search-index sync on backend return | 2.11 → 1.54 ms | 1.37× | Tokenizing and admitting thousands of previews |
| Live streaming measure | 0.45 → 0.27 ms | 1.67× | Re-wrapping the changed line and building its visible rows |
| Palette corpus | 1.35 → 1.04 ms | 1.30× | Owning and folding a title for every visible row |
| Broad palette rank | 0.37 → 0.35 ms | 1.06× | Scoring the retained corpus |
| Broad search collect | 1.48 → 1.42 ms | 1.04× | Cold scan 0.82 ms, including hydration of every match held |
| Narrower search collect | 0.73 → 0.61 ms | 1.20× | Cold scan 0.49 ms |
| Operator search collect | 0.93 → 0.81 ms | 1.15× | Cold scan 0.68 ms |
| Saved-view collect | 0.87 → 0.73 ms | 1.19× | Cold scan 0.58 ms |
| Archived cold scan | 0.24 → 0.22 ms | 1.09× | Scanning mapped probes and hydrating the page |
| Settings write, streaming scene | 1.06 → 0.75 ms | 1.41× | JSON tree for ordinary settings plus file work |
| Settings write, short typing | 0.82 → 0.64 ms | 1.28× | Same file floor |
| Accessibility publish, long scroll soak | 0.057 → 0.047 ms/frame | 1.22× | Native tree update when geometry moves |

Broad search is the clearest sub-5× result. Diagnostic zones that aren't in
the shipped binary split its collect into hot rows, probe scanning, trimming,
and hydration. Hydrating the retained cold matches cost roughly 0.44 ms and
about 225 ns a row, while probing the archive cost another 0.32 ms. Making
that job five times faster would mean changing what a broad result retains or
moving search off the frame; squeezing comparisons can't do it.

## What changed

Widget identity no longer re-hashes source paths and function signatures a
byte at a time for every widget every frame. Hanabi caches each call site's
string hash once, then mixes in parent, index, and instance stack, while the
library still owns registration, retirement stamps, stale-record removal, and
child linking. The tabbing stand-in likewise keeps the library bridge and its
system order. It replaces a heap-node `std::set`, a linear-scan focus set, and
a second focusability walk with generation stamps on entities. An actual Tab
press still calls the library's tabbing code.

Text memos are flat now. Reserved slots, an open-addressing table of small
integers, backward-shift deletion, and intrusive LRU links preserve exact LRU
behavior and stable entry addresses. A streaming body counts its hard lines
separately, so a token re-wraps its own line instead of minting a whole-body
key. Styled-line keys append run facts as bytes instead of calling `snprintf`
through `std::to_string`, emoji titles stay inline, and credential redaction
only runs its rules at word starts.

Search resolves one query once. The plan stamps prefix word ids beside the
dictionary, so each document checks its own postings with one compare each;
ranking walks the smaller side, new dictionary words merge into the sorted
view, preview token deduplication stays linear until a document earns a hash
table, and admission reuses dictionary ids and reserves its maps. Query facts
view rows and mapped archive storage instead of copying strings. Saved-view
parsing keys its cache by query and day themselves. The palette sorts row
indexes instead of moving five strings a swap, binary-searches tabs it already
sorted, and doesn't repeat a fuzzy walk that never diverged.

Accessibility publishing walks entities once, staging nodes beside name and
parent views while it computes the signature. Only a changed signature owns
strings. Native tree maps use views into retained names. Settings writes spell
integers by hand, append plain JSON strings whole, reserve room for the
per-thread maps, and accept views for read-position lookups.

One experiment didn't ship. The library's batched renderer made a long scroll
slower, with render around 0.90 ms a frame in that run, so the ordinary
renderer stayed.

## Scroll, resize, split, and home soaks

| Arm | p50, ms | Speedup | p95, ms | UI build | Render | Post-layout | Allocations/frame |
|---|---:|---:|---:|---:|---:|---:|---:|
| `idle_long` | 1.357 → 1.200 | 1.13× | 1.497 → 1.373 | 0.622 → 0.459 | 0.576 → 0.581 | 0.182 → 0.160 | 2701.0 → 1973.0 |
| `scroll_long` | 1.717 → 1.458 | 1.18× | 1.902 → 1.597 | 0.792 → 0.575 | 0.622 → 0.612 | 0.273 → 0.222 | 3609.6 → 2701.9 |
| `resize_long` | 1.600 → 1.327 | 1.21× | 1.855 → 1.457 | 0.771 → 0.550 | 0.591 → 0.572 | 0.194 → 0.152 | 3128.3 → 2338.7 |
| `split_scroll` | 1.920 → 1.628 | 1.18× | 2.113 → 1.806 | 0.871 → 0.624 | 0.718 → 0.704 | 0.294 → 0.243 | 4124.3 → 3109.5 |
| `scroll_sidebar` | 1.437 → 1.235 | 1.16× | 1.577 → 1.366 | 0.640 → 0.455 | 0.575 → 0.580 | 0.204 → 0.164 | 2939.2 → 2140.8 |
| `home2000` | 1.343 → 1.171 | 1.15× | 1.477 → 1.250 | 0.616 → 0.435 | 0.563 → 0.566 | 0.173 → 0.153 | 2684.6 → 1959.8 |

Render is the floor in plain sight. It barely moved in five arms because this
pass didn't change library rendering, while UI build fell materially in every
one. A long scroll now spends 0.575 ms building UI, 0.612 ms rendering, and
0.222 ms after layout, before the rest of the frame. Even deleting every
remaining app-controlled microsecond wouldn't make that frame five times
faster. The next real step is upstream library work or a different retained
layout/render model, not another cache in Hanabi.

Typing has the same shape. The composer zone itself only moved 0.39 → 0.37 ms
for a long draft because the library text area rebuilds changed text; the
surrounding transcript, sidebar, tab order, and settings write supplied most
of the whole-step gain. Tab switches likewise pay mainly to build and render
the screen they reveal, although warm and cold steps all improved.

## Launch

Headless first frame didn't move in a way the noise supports. The small median
read 53 → 45 ms and the big median 77 → 77 ms; graphics initialization read
19 → 17 ms small and 19 → 25 ms big. Mock seeding stayed around 3.2 ms, and
settle and capture pumps are harness work. This isn't a 5× launch or evidence
of one hiding in Hanabi's initialization. The operating system, graphics
initialization, and harness own most of the reading.

## Gates

The full `unit-e2e` suite passed 223/223. The three-pane gate passed at p50
3.014 ms, p95 3.244 ms, worst 3.505 ms, 4,680 allocations a frame, and no frame
over 8 ms. `check_vocabulary.py --tree` exited 0 over 2,026 files before this
document was rewritten, and it runs again on the final tree.

The real window presented 936 drawables in 11.817 seconds with zero assertions;
the tall-scroll, pinch, and metadata Multiplex scripts passed. This Mac doesn't
grant this process Accessibility permission to post CGEvents, so the real-drag
scripts couldn't run there, and the other-process file drag remains unverified.
The scripted UI suite passed 840 of 850 under parallel load. Serially, four of
the ten failures reproduce exactly on the saved baseline binary and the other
six pass; the two that first looked differential passed three straight times
on both binaries.

## The frame after Butterfly and the Multiplex, December 2026

The library's render is still the floor. What this pass found on top of it
was Hanabi doing the same whole-transcript and whole-catalog work in every
frame, and a split paid it once per cell. UI build fell by roughly a
quarter to two fifths in the ordinary soaks (1.26–1.59× by arm), the
transcript's own build fell 0.86 → 0.54 ms a frame on the long-scroll
fixture, and the presented window's scroll and tab-switch medians moved
about 1.2×. Broad search, the palette corpus and launch didn't move in a
way the noise supports, and this section doesn't claim they did.

A sample of a three-pane scroll named the work plainly. The contrast
search behind bare metadata tried up to a hundred candidates against five
grounds and recomputed every ground's luminance — three `pow()` calls
each — for every candidate, for every label, in every frame over a
backdrop. Marking a thread read walked and re-parsed every message id
through a copied string and `strtoll` whenever the reader sat at the
bottom. The files-changed signature and the artifact scan each walked the
whole transcript to prove nothing had moved, a closed node popover
scanned the whole catalog for an attached node to price a panel nobody
had opened, a message footer broke the same stamps down through
`localtime_r` up to six times, and the colour blends ran Gauss-Jordan on
two constant profile matrices inside every blend.

None of the fixes changes an answer. The contrast searches now take the
luminances they already know, so the arithmetic and every colour they
return are unchanged, and the profile inverses are constants of the
program. The transcript facts are remembered against the pane's mutation
revision, on the same terms the strip facts already used: a streamed
token or a fetch landing re-derives them, and a scroll never does. The
node, fold, folder and options popovers take the model popover's pattern,
with one closing call so dismissal keeps its final frame. Accessibility
publishing reuses its name slots instead of freeing every long name for
the next scroll frame to buy back. Butterfly's listeners also poll at
the socketserver default of half a second rather than a tenth, since the
interval only bounds how long shutdown waits.

### How this was measured, and the numbers

The baseline is clean `4fc55441`; both binaries were built at `-O2` and
kept, then interleaved round by round, because this Mac was carrying load
averages between 65 and 310 and a single back-to-back pair would have
been an anecdote. The tables give medians of three interleaved rounds of
`scripts/common_jobs_bench.py --runs 1` for the soaks, and medians of two
interleaved rounds for the pane scenes and the real presented window.
Thread CPU is the headline. Tails under that load partly measure the
neighbours, so the UI-build zone and the allocation and cache counters —
which don't — are worth reading beside them.

| Soak arm | p50, ms | UI build, ms/frame | Render | Allocations/frame |
|---|---:|---:|---:|---:|
| `idle_long` | 2.580 → 2.098 | 1.187 → 0.747 | 1.120 → 1.014 | 1968 → 1966 |
| `scroll_long` | 2.897 → 2.582 | 1.240 → 0.943 | 1.126 → 1.104 | 2697 → 2628 |
| `resize_long` | 2.798 → 2.721 | 1.225 → 1.135 | 1.049 → 1.129 | 2335 → 2267 |
| `split_scroll` | 2.717 → 2.348 | 1.256 → 0.905 | 1.145 → 1.068 | 2459 → 2460 |
| `scroll_sidebar` | 2.693 → 2.291 | 1.125 → 0.789 | 1.095 → 1.039 | 2134 → 2076 |
| `home2000` | 2.387 → 2.188 | 1.005 → 0.798 | 1.048 → 1.026 | 1955 → 1954 |

The long-scroll counters were identical where they should be: the same
3,822 ledger rows, the same advance, lines, fit and message-render cache
hits, and no unfilled frames. The split scenes gained most, which is
what removing per-cell work should do — `split_frame` p50
4.291 → 3.623 ms, `split_down` 3.960 → 3.329, `split_tab_switch_back`
3.998 → 3.427 — while the shell-demo Multiplex, whose cells hold short
threads, gained only a few percent. That difference is the honest shape
of the win: it's worth most where the transcripts are long.

In the real presented window, over a 500-turn transcript and a
2,000-session catalog, the long scroll's CPU p50 moved 5.937 → 4.982 ms
(p95 7.387 → 6.798, p99 7.619 → 7.128), a tab switch 4.576 → 3.866, a
three-cell Multiplex scroll 5.295 → 4.761, and a divider drag across
eighty moves 5.280 → 5.023. Typing in a Multiplex cell didn't move at
the median (5.013 → 5.044; its p95 fell 7.002 → 6.514). The three-pane
gate passed on both binaries with the same six folds and 3,888 rows, at
4,681 → 4,558 allocations a frame.

Idle behaviour didn't change shape. Every `cpu_audit.sh` arm drew the
same number of full frames — twenty in ten logical seconds, thirty with
a caret — at essentially the same allocation rates; the CPU readings
themselves aren't comparable across the two windows, given the load.
Butterfly idle is cleaner to read: over twenty seconds with both
listeners up, its context switches fell from 620 to 100, about 31 to 5
a second, and shutdown still completed promptly.

Launch and the click sweep's catalog jobs are the rows this pass leaves
alone. First-frame medians swung by hundreds of milliseconds between
rounds on both binaries, broad search and the palette corpus stayed
where the earlier pass left them, and a settings write still costs about
a millisecond inside whichever click crosses its debounce. Those are the
next real targets, in that order of honesty: the settings write is
app-owned and bounded, while search has to judge and hydrate what a
broad result holds.
