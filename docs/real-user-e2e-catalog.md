# Real-user E2E test catalog for Hanabi

Measured 2026-12-19 from the primary user's actual reference-client state on two
machines (read-only) plus the live session roster. All identifiers, titles,
URLs, hostnames, and model names are scrubbed; only counts and shapes remain,
so this document is safe for the public repo. Every test below is written
against the existing `tests/ui/*.e2e` format (`# settings:` / `# env:` headers,
one isolated process per script via `scripts/run_ui_tests.sh`) and names the
verbs it needs. Where a verb doesn't exist yet, the test says so — that's a
harness gap to file, not a reason to drop the test.

## What the measurement actually showed

The surprise first, because it should change where the effort goes: **the
layout is small and the catalog is enormous.** The persisted layouts top out
at 11 tabs in one pane and 6 tabs across 2 panes (4+2); the live window on
one machine held 7 tabs, on the other just 1. Meanwhile the account had 499
sessions active in the previous 24 hours, ~2,900 archived sessions known to
the client, ~1,100 entries in the pin overlay, and one parent session with
more than 2,000 children over its life. A test suite that proves 16 tiles
render but never opens a list of 500 rows is testing the wrong risk.

| Measured fact | Value |
|---|---|
| Sessions active in 24 h | 499 (a handful running at any instant; dozens are automation runs that churn all day) |
| Archived sessions known | 2,299 / 2,900 on the two machines |
| Pin-overlay entries | 1,088 / 1,053; actually pinned in the sidebar: 10 |
| Largest persisted layout | 11 tabs, 1 pane, 6 pinned (second: 6 tabs, 2 panes as 4+2, 2 pinned) |
| Live windows | 1 window each; 7 tabs (2 sessions + 5 system surfaces) and 1 tab |
| Layout items | 19 known: sessions, 2 chat rooms, calendar, settings, spaces, welcome, new-thread composer; closed list empty, cap 50 |
| Layout rules | `maxDepth: 4`, `minFraction: 0.1`, `allowDuplicateItems: false` |
| Sidebar | 324 px, pinned / groups / recents, grouping by status, chats mixed in, subagent active+total shown, finished subagents hidden |
| Window / displays | 1100×760 and 1062×860; 3-display desk with two portrait panels (1080×1920, 1890×3360) beside 1512×982 |
| Reading | dark theme, per-thread themes on 12 threads, shader background, text 0.9, chrome 100%, timestamps on, minimap off, autonomous work compressed |
| Composer | rich text, 9 chips hidden, terminals on, floating companion |
| Habits in settings | restore-all, hidden-name pattern in use, search includes subagents, Cmd+Shift+Space hotkey, notifications mostly off |

Caveats: neither machine is the daily driver, and a persisted layout is a
snapshot at quit, not the workday peak — so layout tests size at ~2× observed
and at the document's caps, while the catalog sizes at the real numbers. The
user's stated model (2026-12-15) is one recursive panel tree where a multiplex
is a named subtree and zoom moves a root pointer; tests marked **needs tree**
are acceptance tests for that work, since flat groups (`docs/tiling.md`) can't
express them yet. The reference client also logs no interaction events today
(no tab/pane/drag/zoom counts in its logs), so cadence numbers below are
inferred from state, not measured — a structural, content-free logging spec
has been requested separately, and these fixtures should be re-sized once a
week of that data exists.

## How to run these

Seed scale with `HANABI_MOCK_SCALE` / `HANABI_STRESS_SESSIONS`; keep the pinned
clock and per-script isolation. Composites are the point — the existing 651
scripts cover singles, so nothing below duplicates one at the same size.
**P0** breaks the day, **P1** is weekly pain, **P2** is edge correctness.

## A. Catalog scale (P0)

1. **P0 `five_hundred_recent_sessions_open_and_scroll`** — ≥500 recent rows in status groups; cold open, `scroll_wheel` to bottom, click last row; `expect_open`, `expect_latency`, no full-catalog draw.
2. **P0 `automation_churn_does_not_steal_focus`** — 50 `mock_live_event` list updates while reading mid-transcript; scroll, focus, selection unchanged.
3. **P0 `search_finds_one_row_among_five_hundred`** — search incl. subagents, third hit, Enter; right thread in focused pane, Esc returns keyboard.
4. **P0 `hidden_pattern_hides_at_scale`** — pattern matching ~10% of 500; group counts right, show-hidden restores exact order.
5. **P0 `a_parent_with_two_thousand_children`** — 2,000+ finished + 8 running children, finished hidden; expand/toggle/scroll/collapse under `expect_latency`. Most likely real hang.
6. **P1 `archived_three_thousand_search_only`** — 2,900 archived never enter recents; find, open, unarchive once.
7. **P1 `pin_overlay_thousand_entries_ten_pins`** — ~1,100 overlay entries → 10 pins; startup latency, order, no stale resurrection.
8. **P1 `status_groups_reorder_under_the_pointer`** — live events move rows while hovering; click opens the row seen.
9. **P1 `bulk_archive_a_day_of_automations`** — ~80 rows, one injected failure (`HANABI_MOCK_BULK_FAIL`); partial success reported.
10. **P2 `duplicate_titles_everywhere`** — dozens sharing a title; disambiguate by time/status, never title.

## B. Layout: panes, multiplexes, rearrange

11. **P0 `eleven_pinned_and_unpinned_tabs_survive_restart`** — real maximum exactly (11 tabs, 6 pinned, mid-transcript anchors), restart pair; order/pins/selection/anchors, cold tabs paint first.
12. **P0 `four_plus_two_panes_work_independently`** — 4+2 tabs, drafts both sides, send from each, approve in one while other streams.
13. **P0 `drag_tab_across_panes_then_back`** — real pointer drag strip→strip, then right-half split, then back; draft/attachments/find/scroll follow the thread.
14. **P0 `reorder_eleven_tabs_by_drag`** — last→position 2; pinned-run rule asserted either way; persists.
15. **P1 `split_four_ways_at_the_floor`** — 480 px floor on 1512-wide window; growth stops at screen, composers usable.
16. **P1 `divider_drag_to_min_fraction`** — 0.1/0.9 and past; clamp, reflow, restart restores fractions not equal shares.
17. **P1 `close_the_pane_youre_typing_in`** — focus lands predictably with caret in a composer.
18. **P1 needs tree `multiplex_is_a_named_subtree`** — name a 2×2 subtree, sidebar entry, rename, open into a pane, unname keeps panels.
19. **P1 needs tree `multiplex_inside_a_multiplex_depth_four`** — nest to depth 4; fifth split refused visibly.
20. **P1 needs tree `zoom_down_to_a_leaf_and_back`** — zoom root→subtree→leaf (tab bar stays)→out; siblings untouched. Gap: zoom verb/chord.
21. **P1 needs tree `drag_a_whole_subtree`** — named 2-pane subtree moves; fractions/name/entry follow.
22. **P2 `duplicate_session_is_never_two_panels`** — open via search/sidebar/link/notification; existing panel focuses each time.
23. **P2 `closed_list_caps_at_fifty`** — close 60, reopen 50 LIFO, 51st gone not wrong.
24. **P2 `system_surfaces_are_real_tabs`** — real 7-tab mix (welcome/settings/spaces/calendar/2 chats/sessions) split, dragged, closed, reopened as one composite.

## C. Windows, displays, resize

25. **P0 `portrait_display_layout`** — 1080×1920, 2 panes, 324 sidebar; no clipped composer, strip scrolls.
26. **P0 `resize_storm_while_streaming`** — 60 resizes 1500×900→700×1200→back while streaming; no lost rows, bottom pinned, frame budget.
27. **P1 `narrow_window_keeps_the_focused_pane`** — 3 panes below floors; focused wins, widening restores exact fractions.
28. **P1 `text_scale_and_chrome_scale_together`** — real 0.9/100%, zoom text twice in a split.
29. **P2 `window_frame_offscreen_after_display_unplug`** — saved frame on a gone display lands on-screen. Gap: displays fixture.
30. **P2 `second_window_same_account`** — pop pane to new window, both live, close one. Gap: multi-window driver.

## D. Workday loop

31. **P0 `morning_triage`** — 500 rows, ~15 decisions; keyboard digest walk, approve one, snooze one, archive one, cursor restored.
32. **P0 `approval_in_a_background_tab`** — marks agree tab+sidebar; approving clears each once.
33. **P0 `long_approval_at_real_widths`** — long command at 1100/700/480 px panes; live only when fully reachable.
34. **P1 `element_cards_in_a_long_transcript`** — table/chart/form cards, interact, live-update off-screen, return; no position shift.
35. **P1 `pinned_element_card_survives_tab_moves`** — split, drag, restart.
36. **P1 `quote_reply_from_an_old_message`** — quote deep history while rows stream; send carries quote to right thread.
37. **P1 `steer_a_running_agent`** — queue, edit queued, halt, resume; journal order exact.
38. **P1 `question_card_below_the_fold`** — scrolled up; jump advertises, keyboard answers, position recoverable.
39. **P2 `notifications_off_means_off`** — real settings, a day of events, only must-see errors toast.

## E. Composer and models

40. **P0 `drafts_everywhere`** — 6 tabs/2 panes, attachment + quote; restart; drafts/carets intact.
41. **P0 `rapid_tab_switching_while_typing`** — Cmd+digit through 11 tabs typing in three; journal proves no keystroke crossed.
42. **P1 `model_and_effort_switch_mid_thread`** — switch, send, switch back; `expect_backend_tuning`, other pane untouched.
43. **P1 `slash_and_mention_menus_in_a_split`** — menus stay in pane, hidden chips stay hidden.
44. **P1 `paste_a_huge_log`** — ~5,000 lines; responsive, folds as promised, no scroll jump.
45. **P2 `new_thread_from_every_door`** — hotkey/Cmd+N/button/empty pane; preview reuse never eats a draft.

## F. Transcripts at real size

46. **P0 `the_twenty_thousand_row_thread`** — open, top, find rare string, jump matches, bottom. Fixture row count, not sequence numbers.
47. **P0 `streaming_while_reading_history`** — up 2,000 rows, 200 stream in; position holds to the pixel.
48. **P1 `tool_rows_compressed_and_expanded`** — expand run, copy command, collapse; find counts only paintable.
49. **P1 `cold_tab_paints_its_last_frame`** — evict caches, switch to oldest of 11; immediate paint, no empty flash.
50. **P2 `per_thread_themes_twelve_deep`** — 12 themed threads, rapid split switching, frame budget with shader.

## G. Connection and recovery

51. **P0 `restore_all_after_a_crash`** — kill mid-stream, 4+2 + drafts; restore-all, no duplicate rows.
52. **P0 `offline_then_back`** — list/live fail, sends queue, reconnect drains in order, nothing lost or doubled.
53. **P1 `stale_layout_references`** — deleted sessions, unknown kind, future field; known restore, unknown fields round-trip.
54. **P1 `two_machines_same_account`** — sync arrives live; local drafts/focus win. Gap: sync injection.
55. **P2 `quit_with_an_approval_pending`** — confirm-quit truthful; relaunch shows approval + drafts.

## H. Keyboard-only

56. **P0 `a_full_hour_without_the_mouse`** — summon, search, open, split, pane-hop, approve, reply, archive, next unread; `expect_focused` every step.
57. **P1 `cmd_digits_count_the_focused_pane`** — at 4+2 and 11 tabs.
58. **P1 `escape_always_goes_somewhere_sane`** — find/menus/cards/search/settings/zoom; never a focus void.
59. **P2 `shortcut_sheet_matches_reality`** — every listed chord works in a split; disabled stay disabled.

## Harness gaps

Displays fixture (25, 29), tree/zoom verbs (18–21, 58), multi-window driver
(30), sync injection (54), and a per-parent child-count mock knob so test 5
doesn't distort everything via `HANABI_MOCK_SCALE`. The rest runs on existing
verbs. Start with 1, 2, 5, 11, 13, 31, 51 — if those pass at the measured
numbers, Hanabi supports how its primary user actually works.
