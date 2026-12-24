# Click latency at catalog scale

The sweep clicks the reachable sidebar, tab, split, Multiplex, Settings,
backend, composer-popover, palette and search controls in the mock app and
times the whole UI step. Before the fixes, 31 of 114 controls took more than
16 ms of thread CPU in their worst step. Afterwards, none did; the slowest
was `sidebar_row_open_cold` at 8.21 ms.

## What the clock covers

`scripts/click_sweep_gate.py` drives the scenes in
`tests/perf/click_sweep/` through the scripted-UI harness. A step starts after
the harness injects input and ends after the app's systems, `end_drawing`, and
the shipping `post_frame_work()` in `src/main.cpp`. That last part matters:
catalog counts, Spotlight handling, notification transitions, auth polling,
native-menu pumping and snooze prompts can all land after the frame a profiler
usually reports.

The headline is the median run's worst complete step over three runs, in
thread CPU. A click includes press, release and nearby loader work, and an
average would hide the stall a person feels. Wall time stays in the gate
output because it reveals blocking, but the shared Mac was shared and loaded during
these runs, so wall time also measures everybody else's work and doesn't gate.

The fixture has 3,606 sessions, with 499 active and 3,107 archived, plus a
1,088-entry pin overlay, ten pins, eight user saved views, a custom
hidden-title pattern, populated read/archive/mute/tool-fold state, folders,
automation-born rows, long transcripts and a 1709x1050 window. It always uses
the mock or a refusing dummy endpoint on `127.0.0.1:9`, with a private home
for each scene.

Two headless artifacts needed correction before the baseline meant anything.
The sweep asks for user-interactive QoS, which a windowed UI thread already
has; without it, identical frames moved from roughly 10 ms to 30 ms when the
scheduler parked the process on an efficiency core. Smoke also takes the
windowed asynchronous path during the sweep. Deterministic captures still
generate it synchronously, but charging a tab switch for work the real app
cooks off-thread would have measured the harness.

## What was slow

The filter menu itself wasn't the main cost. Opening it was inside the bar,
while choosing grouping, sorting, panels or a query rebuilt the catalog at
around 50 ms. `title_is_hidden()` compiled a custom `std::regex` for every
question, and the carve asked about the same row several times. One panel
click allocated about 1.64 million times. Compiling once helps, but a compiled
libc++ search still costs about 3 µs a title in a small control program, so
the app now remembers the verdict by title for the current pattern. Changing
or breaking the pattern drops the cache, and an invalid pattern still hides
nothing.

A second bug sat beside every click near a long transcript. The search index
received both the pane's copy and the transcript cache's older copy of the
same thread. Their signatures alternated each frame, so it reindexed 3,842
messages every frame, at about 4.3 ms in the sidebar scene. It now receives
one copy a thread, with the pane winning.

The remaining fixes are ordinary revision caching:

- an ordinary panel carve no longer builds query facts it throws away, and a
  query builds facts once a row;
- versioned query and saved-view carves reuse their answer until the catalog,
  content index, Spaces, children, read state, options or calendar day moves;
- badge counts cache on catalog revision, snoozes and visibility rules;
- Saved views and Home view sections enrich each row once for all views, then
  cache the whole answer against the revisions and the complete shelf list;
- saved-view queries stay parsed by reference, with `in:` filters removed
  once and the local day cached;
- summary lookup uses a revision-keyed index, and drawn search IDs use a set
  instead of a linear search for every hit.

No vendor code changed. The largest unzoned remainder in the slowest steps is
roughly 1.1–2.6 ms inside `SystemManager::run` outside the app-system zones,
plus about 0.8–1.1 ms in frame ending. That remainder includes library layout
and rendering, but the library doesn't publish zones here, so this sweep can't
split it cleanly from unzoned app callbacks. It's worth filing upstream as an
instrumentation gap before calling it a library regression: the reproduction
is this gate, and `split_tab_switch`, `settings_close_tab` and the broad
search rows show the shape.

## What remains

Nothing measured is over 16 ms, but two costs are still visible. The
settings setter that serialized and wrote the whole populated file in about
1.4–1.7 ms of CPU now asks for a coalesced save instead. The loader makes
one write after a burst goes quiet, with the oldest change still bounding
the delay, while quit, a backend switch and every read of the file flush
first. A focused `-O2` harness over this sweep's populated settings file
measured a setter at 0.72–1.72 ms of thread CPU a call before, over five
interleaved runs on a shared machine, and under a tenth of a microsecond
after. A burst of 300 setters plus its one flush fell from 216–517 ms to
0.8–1.6 ms, which is the flush itself; the write didn't get cheaper, it
stopped riding the click. The palette rebuilds and ranks 3,525
candidates for each new query, at about 3.9 ms in its system zone. Search-panel
typing still runs two carves, Home and Archived, for about 3.5 ms of collect
time. Returning to the mock also spends about 2.3 ms syncing the search index
and about 1.1 ms after the frame.

The first catalog after launch still has to judge each unique title against a
custom pattern once. The sweep's settle frames warm that cache, as launch does
before a person clicks, but this gate doesn't claim a cold catalog landing is
inside one frame.

## Gate and coverage limits

`zig build click-sweep-gate` runs the known-bad first, then three sweep runs.
The known-bad plants 24 ms of CPU after the frame; it put all 37 sidebar
controls over the bar, with 24.1 ms in the post-frame column. The ordinary
ceiling is 16 ms for every control, with no exceptions.

This is a headless gate, so it uses drawn menus and doesn't measure AppKit
`NSMenu` tracking or presentation. Spotlight and native notifications no-op
for the mock and unbundled test build, even though their shipping catalog code
runs. The dummy backend refuses immediately, which means the scene doesn't
measure network fetches or a slow server. The private search cache doesn't
reproduce thousands of real transcript files being read eight a frame, and the
child catalog is much smaller than an account where one parent has thousands
of sub-agents. Individual Settings toggles, destructive row-menu actions,
sending messages, companion content and layout import aren't in these scenes;
other lanes own several of those surfaces right now.

One baseline tabs run crashed with `std::length_error` while switching back to
the long transcript, and a rerun of that scene crashed twice more. The fixed
tabs scene passed ten straight runs, but the sweep treats any crash as a gate
failure rather than hiding it. The baseline table therefore has two complete
tabs runs and one partial run; every other scene completed three runs.

## Before and after


### backend

| Control | Before | After | After post-frame | Allocations before → after |
|---|---:|---:|---:|---:|
| `backend_to_dummy` | 3.59 ms | 4.37 ms | 0.14 ms | 12,452 → 12,432 |
| `backend_to_mock` | 20.24 ms | 6.79 ms | 1.18 ms | 658,721 → 76,900 |

### multiplex

| Control | Before | After | After post-frame | Allocations before → after |
|---|---:|---:|---:|---:|
| `multiplex_frame` | 5.37 ms | 1.74 ms | 0.00 ms | 84,144 → 2,776 |
| `multiplex_grid_menu` | 6.31 ms | 2.03 ms | 0.00 ms | 84,206 → 2,161 |
| `multiplex_grid_3x2` | 6.47 ms | 2.01 ms | 0.00 ms | 84,695 → 2,619 |
| `multiplex_grid_2x2` | 6.09 ms | 1.87 ms | 0.00 ms | 84,330 → 2,105 |
| `multiplex_ungroup` | 7.19 ms | 3.57 ms | 0.00 ms | 87,177 → 5,132 |

### popovers

| Control | Before | After | After post-frame | Allocations before → after |
|---|---:|---:|---:|---:|
| `model_open_cold` | 12.53 ms | 4.15 ms | 0.00 ms | 97,701 → 3,921 |
| `model_family` | 11.33 ms | 3.08 ms | 0.00 ms | 96,933 → 3,431 |
| `model_open_warm` | 11.55 ms | 2.84 ms | 0.00 ms | 96,932 → 3,152 |
| `effort_section` | 11.56 ms | 2.68 ms | 0.00 ms | 96,932 → 3,441 |
| `effort_pick` | 12.04 ms | 3.13 ms | 0.00 ms | 97,514 → 3,733 |
| `harness_section` | 12.08 ms | 3.31 ms | 0.00 ms | 97,197 → 3,417 |
| `context_meter_open` | 6.54 ms | 2.49 ms | 0.00 ms | 84,782 → 2,735 |
| `slash_open` | 8.35 ms | 4.40 ms | 0.00 ms | 86,139 → 4,091 |
| `slash_type` | 8.09 ms | 4.62 ms | 0.01 ms | 85,169 → 3,121 |
| `mention_open` | 7.18 ms | 2.86 ms | 0.00 ms | 84,831 → 2,784 |
| `mention_type_more` | 7.33 ms | 3.28 ms | 0.00 ms | 84,844 → 2,797 |
| `palette_open_cold` | 22.04 ms | 4.99 ms | 0.01 ms | 598,017 → 8,348 |
| `palette_type_broad` | 24.31 ms | 7.60 ms | 0.01 ms | 624,644 → 34,975 |
| `palette_type_more` | 23.52 ms | 6.59 ms | 0.00 ms | 623,546 → 33,877 |
| `palette_close` | 6.45 ms | 2.43 ms | 0.00 ms | 84,782 → 3,080 |
| `palette_open_warm` | 20.84 ms | 4.12 ms | 0.01 ms | 596,960 → 7,291 |
| `search_panel_open` | 7.08 ms | 2.40 ms | 0.00 ms | 85,321 → 3,273 |
| `search_panel_type` | 94.39 ms | 6.70 ms | 0.00 ms | 3,386,346 → 23,034 |
| `search_panel_filter` | 10.83 ms | 2.51 ms | 0.00 ms | 84,821 → 2,779 |
| `search_panel_live` | 9.98 ms | 3.53 ms | 0.00 ms | 91,236 → 9,194 |
| `search_panel_refresh` | 8.93 ms | 1.60 ms | 0.00 ms | 84,148 → 2,106 |
| `search_panel_sort` | 9.13 ms | 2.36 ms | 0.00 ms | 84,170 → 2,128 |

### settings

| Control | Before | After | After post-frame | Allocations before → after |
|---|---:|---:|---:|---:|
| `settings_open_cold` | 11.21 ms | 4.80 ms | 0.00 ms | 97,049 → 9,397 |
| `settings_general` | 3.35 ms | 1.35 ms | 0.00 ms | 77,145 → 1,786 |
| `settings_appearance` | 6.74 ms | 5.27 ms | 0.01 ms | 87,561 → 11,990 |
| `settings_composer` | 6.08 ms | 4.38 ms | 0.00 ms | 84,687 → 9,116 |
| `settings_chat` | 6.51 ms | 5.31 ms | 0.01 ms | 86,867 → 11,296 |
| `settings_sidebar` | 5.98 ms | 4.54 ms | 0.01 ms | 85,359 → 9,788 |
| `settings_custom_views` | 5.87 ms | 4.05 ms | 0.00 ms | 84,312 → 8,741 |
| `settings_search` | 4.83 ms | 3.06 ms | 0.00 ms | 84,342 → 8,771 |
| `settings_storage` | 5.39 ms | 3.89 ms | 0.00 ms | 84,859 → 9,288 |
| `settings_notifications` | 6.50 ms | 4.77 ms | 0.01 ms | 86,487 → 10,916 |
| `settings_permissions` | 6.21 ms | 4.72 ms | 0.01 ms | 84,884 → 9,313 |
| `settings_bug_reporting` | 5.53 ms | 3.66 ms | 0.01 ms | 84,198 → 8,627 |
| `settings_companion` | 4.90 ms | 3.01 ms | 0.00 ms | 84,429 → 8,858 |
| `settings_connection` | 5.37 ms | 4.01 ms | 0.00 ms | 84,328 → 8,757 |
| `settings_model` | 6.20 ms | 4.37 ms | 0.01 ms | 85,428 → 9,857 |
| `settings_memory` | 4.91 ms | 3.02 ms | 0.00 ms | 84,448 → 8,877 |
| `settings_shortcuts` | 7.40 ms | 6.15 ms | 0.01 ms | 92,165 → 16,594 |
| `settings_commands` | 6.02 ms | 4.27 ms | 0.01 ms | 84,953 → 9,382 |
| `settings_labs` | 5.99 ms | 4.32 ms | 0.01 ms | 84,757 → 9,186 |
| `settings_debug` | 5.71 ms | 4.06 ms | 0.00 ms | 84,626 → 9,055 |
| `settings_about` | 5.07 ms | 2.87 ms | 0.00 ms | 84,298 → 8,727 |
| `settings_sync` | 5.73 ms | 3.83 ms | 0.00 ms | 84,471 → 8,900 |
| `settings_search_type` | 3.67 ms | 1.40 ms | 0.00 ms | 77,247 → 1,675 |
| `settings_close_tab` | 11.00 ms | 7.64 ms | 0.01 ms | 105,227 → 23,178 |
| `settings_open_warm` | 6.73 ms | 2.62 ms | 0.00 ms | 85,075 → 2,732 |

### sidebar

| Control | Before | After | After post-frame | Allocations before → after |
|---|---:|---:|---:|---:|
| `idle_frame` | 11.20 ms | 2.10 ms | 0.00 ms | 96,778 → 2,998 |
| `filter_open_cold` | 12.57 ms | 3.86 ms | 0.00 ms | 98,526 → 4,745 |
| `filter_close_escape` | 11.54 ms | 2.76 ms | 0.00 ms | 97,104 → 3,277 |
| `filter_open_warm` | 11.29 ms | 3.18 ms | 0.00 ms | 97,367 → 3,586 |
| `filter_group_submenu` | 11.73 ms | 2.96 ms | 0.00 ms | 97,106 → 3,768 |
| `filter_group_folder` | 52.47 ms | 5.18 ms | 0.01 ms | 1,642,182 → 10,899 |
| `filter_group_status` | 50.62 ms | 4.84 ms | 0.00 ms | 1,641,546 → 10,876 |
| `filter_sort_oldest` | 49.09 ms | 4.83 ms | 0.00 ms | 1,641,747 → 10,845 |
| `filter_show_only_unread` | 50.01 ms | 5.05 ms | 0.00 ms | 1,666,042 → 13,988 |
| `filter_clear_query` | 51.52 ms | 3.50 ms | 0.00 ms | 1,642,874 → 5,123 |
| `filter_last_active_today` | 49.75 ms | 5.11 ms | 0.00 ms | 1,665,708 → 13,223 |
| `filter_needs_you_first` | 50.88 ms | 4.89 ms | 0.00 ms | 1,641,545 → 10,812 |
| `filter_automations_on` | 50.57 ms | 3.10 ms | 0.00 ms | 1,641,870 → 3,909 |
| `filter_include_archived_off` | 50.87 ms | 4.83 ms | 0.00 ms | 1,641,475 → 10,814 |
| `filter_show_hidden` | 12.99 ms | 4.67 ms | 0.07 ms | 104,594 → 10,813 |
| `saved_views_open_cold` | 34.60 ms | 5.46 ms | 0.00 ms | 150,621 → 8,993 |
| `saved_views_open_warm` | 33.98 ms | 2.63 ms | 0.00 ms | 150,497 → 3,386 |
| `saved_view_pick` | 50.13 ms | 4.68 ms | 0.00 ms | 1,638,327 → 15,089 |
| `panel_blocked` | 50.40 ms | 4.82 ms | 0.00 ms | 1,633,727 → 11,002 |
| `panel_review` | 50.13 ms | 4.88 ms | 0.01 ms | 1,634,259 → 11,389 |
| `panel_pinned` | 48.00 ms | 4.63 ms | 0.00 ms | 1,632,519 → 10,086 |
| `panel_archived` | 51.42 ms | 5.62 ms | 0.00 ms | 1,643,527 → 13,345 |
| `panel_snoozed` | 36.93 ms | 4.98 ms | 0.01 ms | 1,124,675 → 9,836 |
| `panel_automations` | 37.37 ms | 5.30 ms | 0.00 ms | 1,128,260 → 13,203 |
| `panel_spaces` | 50.98 ms | 5.27 ms | 0.00 ms | 1,643,977 → 12,701 |
| `panel_home` | 53.42 ms | 5.43 ms | 0.01 ms | 1,649,002 → 11,251 |
| `panel_blocked_warm` | 50.01 ms | 5.12 ms | 0.00 ms | 1,635,409 → 12,684 |
| `search_type_broad` | 57.27 ms | 7.61 ms | 0.01 ms | 1,674,209 → 23,549 |
| `search_type_more` | 56.32 ms | 7.60 ms | 0.01 ms | 1,670,348 → 18,121 |
| `search_clear` | 52.07 ms | 4.19 ms | 0.00 ms | 1,642,700 → 5,532 |
| `search_operator` | 54.70 ms | 5.56 ms | 0.00 ms | 1,669,393 → 18,537 |
| `sidebar_collapse` | 12.85 ms | 4.66 ms | 0.00 ms | 104,034 → 10,254 |
| `rail_frame` | 8.76 ms | 2.22 ms | 0.00 ms | 89,582 → 2,276 |
| `sidebar_expand` | 11.88 ms | 4.07 ms | 0.00 ms | 97,422 → 9,791 |
| `row_menu_open` | 12.48 ms | 3.91 ms | 0.01 ms | 97,659 → 3,879 |
| `subagent_sidebar_on` | 13.06 ms | 6.01 ms | 0.01 ms | 104,593 → 13,937 |
| `subagent_sidebar_off` | 11.48 ms | 5.17 ms | 0.00 ms | 97,387 → 10,979 |

### split

| Control | Before | After | After post-frame | Allocations before → after |
|---|---:|---:|---:|---:|
| `split_frame` | 12.57 ms | 3.24 ms | 0.00 ms | 99,107 → 5,113 |
| `split_focus_left` | 13.31 ms | 4.72 ms | 0.00 ms | 99,442 → 4,547 |
| `split_focus_right` | 12.55 ms | 3.63 ms | 0.00 ms | 99,441 → 4,211 |
| `split_tab_switch` | 15.12 ms | 7.78 ms | 0.01 ms | 105,903 → 17,792 |
| `split_tab_switch_back` | 13.61 ms | 5.10 ms | 0.01 ms | 100,224 → 6,445 |
| `split_new_tab_right` | 12.48 ms | 3.88 ms | 0.00 ms | 97,997 → 3,604 |
| `split_down` | 12.98 ms | 4.33 ms | 0.01 ms | 98,543 → 4,707 |
| `split_close_chord` | 12.33 ms | 3.75 ms | 0.00 ms | 97,591 → 4,501 |

### tabs

| Control | Before | After | After post-frame | Allocations before → after |
|---|---:|---:|---:|---:|
| `tab_switch_cold_long` | 11.46 ms | 7.19 ms | 0.00 ms | 97,190 → 12,092 |
| `tab_switch_cold_long_2` | 9.40 ms | 7.33 ms | 0.01 ms | 93,002 → 16,588 |
| `tab_switch_warm_big` | 7.18 ms | 4.13 ms | 0.00 ms | 85,988 → 10,064 |
| `tab_switch_warm` | 7.90 ms | 4.12 ms | 0.00 ms | 86,659 → 4,614 |
| `sidebar_row_open_cold` | 10.33 ms | 8.21 ms | 0.01 ms | 93,821 → 17,258 |
| `tab_menu_open` | 7.10 ms | 3.61 ms | 0.00 ms | 85,066 → 3,022 |
| `tab_new` | 6.87 ms | 2.66 ms | 0.00 ms | 84,006 → 1,964 |
| `new_chat_sidebar` | 6.30 ms | 1.97 ms | 0.00 ms | 84,220 → 2,374 |
| `tab_close` | 6.82 ms | 2.75 ms | 0.00 ms | 86,526 → 4,481 |
| `tab_reopen_closed` | 6.51 ms | 2.60 ms | 0.00 ms | 85,322 → 3,278 |
| `find_open` | 6.60 ms | 2.54 ms | 0.00 ms | 84,809 → 3,222 |
| `find_type` | 7.49 ms | 3.42 ms | 0.00 ms | 85,406 → 3,361 |
| `find_next` | 6.27 ms | 2.57 ms | 0.00 ms | 85,302 → 2,808 |
| `transcript_scroll` | 6.54 ms | 2.77 ms | 0.00 ms | 85,210 → 3,165 |
| `transcript_jump_bottom` | 6.40 ms | 2.26 ms | 0.00 ms | 84,883 → 2,839 |
