# Interaction latency

`GATE-0` measures 14 interaction directions from the input event's queue-entry timestamp to the first GPU-rendered ink caused by that interaction.

## Contract

`t0` is captured immediately after the E2E runner queues the synthetic input event and before any input handler runs. It is a monotonic `steady_clock` timestamp. The old mark taken after a command was consumed is gone.

`first ink` is confirmed after `graphics::end_frame()` by reading the headless Metal render target through `metal_capture_render_texture_to_memory`. The probe converts RGBA to luma and compares the committed frame with the frame presented immediately before it, so the count is the paint that frame made rather than everything that has changed since the event; the pre-event baseline is still captured and is what `ink_before` reports. Every outcome requires at least 40 changed pixels on the counted frame. Each frame also estimates its own background from modal luma and classifies changed pixels as newly gained or removed ink for the reading, but that direction can't carry the gate: under a backdrop, an opaque surface arriving over the smoke reads as ink lost and one leaving reads as ink gained, and a press repaints ink that was already there. `src/util/latency.h` carries the measured case. The 40-pixel floor is above the composer's source-derived 2x16.8 caret (about 34 pixels): `main_pane_system.h:701,7003` supplies the 21-pixel line height and Afterhours `text_area.h:323,340,350` applies 80% height and 2-pixel width. A caret therefore cannot qualify by itself. A flat frame, failed readback, an unread preceding frame, mismatched shape, missing event timestamp, missing ink, or missing semantic outcome is a failure rather than a number.

The reading is frozen only on a frame that carries qualifying changed paint of its own and whose declared outcome is reached within the bounded render lag of that same frame. Ink and outcome are associated in time rather than merely both having occurred, so an outcome banked on a frame that painted nothing cannot be settled later by unrelated paint arriving after the target is already gone. They are associated in space as well: the ink term is what that frame painted, so pixels that changed earlier for reasons that have nothing to do with the named target sit in the comparison basis and satisfy nothing, and a frame that paints nothing new settles nothing however much unrelated paint was banked before it. The basis is the preceding presented frame, so a watch probes every frame it is live for, and a frame whose predecessor went unread is refused rather than measured against a stale one. Key commands account for Afterhours' one-frame synthetic key-delivery boundary without moving `t0`.

`kRenderLagFrames` in `src/util/latency.h` is that bounded render lag, and its value is `0`: paint is credited to an outcome only when the outcome is observed within zero presented frames of the ink, which is the same frame. Zero is what this pipeline supports rather than a tolerance to spend. The outcome predicate reads what the render pass produced — the visible-text registry is cleared and refilled by the draw calls, and a widget query requires `was_rendered_to_screen` — and the pixel probe and the predicate are both evaluated after the same `graphics::end_frame()`, so the semantic half cannot lead the pixels. The one frame of lag this instrument does model is on the input side, in `effect_lag_frames`, and allowing it again here would double-count it. Any positive value would re-admit the case the window exists to reject, whose unrelated ink arrives on the very next presented frame. `tests/unit/test_latency.cpp` pins the value and both sides of the window boundary.

Each row reports:

- `event_to_ink_us`: queue entry to GPU-readback confirmation, including the current probe cost.
- `frames`: presented frames from queue entry to the first qualifying ink.
- `changed`, `ink_gained`, and `ink_lost`: full-resolution changed-pixel classifications.
- `required_ink`: the qualifying count, which is the counted frame's changed pixels.
- `ink_before` and `ink_after`: absolute full-frame ink, retained to expose net-removal traps.
- `probe_us`: the readback cost, kept visible instead of hidden in the headline.
- `budget_frames`: the enforced budget.

Only `frames` is budgeted. The microsecond reading is report-only because this shared machine's load moves wall time by multiples; the audit requires deterministic frame/count gates rather than absolute-millisecond gates.

## Added 2026-10-18: the surfaces the owner feels first

Five more arms in `tests/ui/interaction_latency_budgets.e2e`: `row_menu_open`
(right-click a list row → `row_menu` present), `row_menu_close` (Esc →
gone), `palette_open` (⌘K → `palette_panel`), `palette_close` (Esc), and
`tooltip_close` (Esc on a shown tooltip → gone). A tooltip's OPEN is its
hover delay by design (`a_tooltip_waits_for_the_pointer.e2e`), so it is not
a latency arm. Budgets started at 3 frames like the other popups.

Measured 2026-10-19 (the shared Mac, main 1919a88a then perf-feel 1af4b204, three
runs each, frames identical across runs at loads 10–39):

| arm | main 1919a88a | perf-feel 1af4b204 | budget now | what moved |
|---|---:|---:|---:|---|
| `row_menu_open` | 3 | **1** | 1 | the sidebar's menus open on the right button's PRESS (NSMenu does); release was a frame later on a Mac and one more under the injector's one-frame hold |
| `row_menu_close` | 3 | **2** | 2 | the drawn menu applied its keys after building itself, so the Escape frame painted it once more; it now returns cancelled before building |
| `palette_open` | 2 | 2 | 2 | — |
| `palette_close` | 2 | 2 | 2 | — |
| `tooltip_close` | 2 | 2 | 2 | — |
| `popup_open` | 1 | 1 | 1 | budget tightened to the measurement |
| `popup_close` | 2 | 2 | 2 | budget tightened to the measurement |
| `focus_gain` / `focus_loss` | 1 / 1 | 1 / 1 | 1 / 1 | budget tightened to the measurement |

Every close measures 2: the frame that takes the key no longer builds the
surface, and the frame after presents without it. Every open that measures
1 builds the surface on the input frame. `palette_open` at 2 is not the app:
the harness delivers a `key` (and `enter`, `escape`, `tab`) one frame after
it queues it (`latency_input_effect_lag` in `ecs/e2e_commands.h`), so a
key-driven arm cannot read below 2 -- the same floor `popup_close`,
`palette_close`, `row_menu_close` and `tooltip_close` sit on, which are all
Escape. The probe's first candidate frame for ⌘K is queue + 2, and the
palette is built in it (`HANABI_LATENCY_TRACE=1`: `palette_open frame +2:
gained=7124 outcome=1`; no frame +1 is probed). The same palette opened by a
click, which the harness delivers with no lag, also reads 2: frame +1 changes
678 px (the footer button's own press feedback) and the panel is there at
+2, because `button()` takes its press from the hot widget of the frame
before and the injector moves the pointer and presses in one frame. A real
pointer has hovered the button for frames by then; the row menu avoids it by
hit-testing the row itself, which is why `row_menu_open` reads 1. `HANABI_LATENCY_TRACE=1` prints each probed
frame's ink delta per arm, and the row menu says when it was built and
closed by presented frame, which is how the two row-menu frames were
placed.

## Measurements

the shared Mac `the shared Mac`, 1100x760, mock backend, pinned clock and UTC fixtures:

| arm | direction / outcome | event-to-ink | gained / lost | required | frames / budget | result |
|---|---|---:|---:|---:|---:|---|
| `click_feedback` | sidebar click → opened transcript | 17,573 us | 1,506 / 0 px | gained 1,506 px | 2 / 4 | pass |
| `focus_gain` | unfocused composer → focused | 16,178 us | 1,542 / 479 px | gained 1,542 px | 2 / 3 | pass |
| `focus_loss` | focused composer → unfocused | 35,040 us | 8,117 / 11,438 px | lost 11,438 px | 2 / 3 | pass |
| `popup_open` | slash input → popup present | 11,804 us | 29,760 / 394 px | gained 29,760 px | 1 / 3 | pass |
| `popup_close` | Escape → popup absent | 23,298 us | 0 / 29,760 px | lost 29,760 px | 2 / 3 | pass |
| `sheet_open` | Rename action → sheet present | 30,725 us | 10,440 / 43,863 px | gained 10,440 px | 2 / 4 | pass |
| `sheet_close` | Escape → sheet absent | 8,537 us | 45,705 / 14,474 px | lost 14,474 px | 2 / 4 | pass |
| `typing_search` | first search key → clear affordance present | 5,009 us | 11,756 / 9,176 px | gained 11,756 px | 1 / 4 | pass |
| `scroll_away` | wheel away from end → jump affordance present | 17,187 us | 26,685 / 26,753 px | gained 26,685 px | 2 / 5 | pass |
| `scroll_back` | reverse wheel → jump affordance absent | 28,537 us | 29,962 / 35,251 px | lost 35,251 px | 2 / 5 | pass |
| `submit` | Enter → first gained ink; acknowledgement required | 32,609 us | 415 / 877 px | gained 415 px | 3 / 4 | pass |
| `attachment_stage` | picker acceptance → chip present | 115,432 us | 4,773 / 2,042 px | gained 4,773 px | 5 / 7 | pass |
| `session_switch_forward` | t2 → t9 | 3,757 us | 6,537 / 0 px | gained 6,537 px | 1 / 4 | pass |
| `session_switch_back` | t9 → t2 | 4,412 us | 6,273 / 6,448 px | gained 6,273 px | 1 / 4 | pass |

The corrected directional gate moves `submit` from the false frame-2 caret removal to frame 3 with 415 gained pixels, and moves `focus_gain` from the false frame-1 30-pixel removal to frame 2 with 1,542 gained pixels.

The fixtures live in `tests/ui/interaction_latency_budgets.e2e`, `interaction_latency_budgets_two.e2e`, and `interaction_latency_scroll.e2e`.

## Controls

`scripts/latency_delay_sweep.sh` owns the exact 14-label vocabulary and cardinality. It runs all arms normally and with `HANABI_LATENCY_APP_DELAY_FRAMES=7`. The delay holds the queued input before the production input handlers; it does not delay observation. Every arm must move by exactly seven presented frames.

The same gate proves these failure paths return nonzero and carry the expected diagnostic:

1. A real submit arm with budget zero fails over budget.
2. Changed pixels without the declared outcome fail as no outcome.
3. A no-op input with neither ink nor outcome fails as no first ink.
4. A positive arm aimed at an already-present target is refused.
5. Reusing a label is refused as a duplicate arm.
6. Missing, duplicate, and extra measurement rows are each rejected by the exact-set check.
7. The normal shipping binary contains none of the latency command, delay, report strings, or `hanabi::latency` symbols.

`tests/unit/test_latency.cpp` covers luma conversion, per-frame background estimates, a source-derived 2x17 caret, the 40-pixel floor, gained/lost classification as diagnostics, paint against the modal background settling every outcome, shape mismatch, queue timestamp arithmetic, delivery ordering, duplicate labels, preexisting targets, no ink, no outcome, and unreadable frames. Its paired protocol proves neither caret blink can settle any arm by itself, and that paint before or after the outcome's own frame settles nothing.

## Threading and shipping

The event stamp, delay, ECS/input handling, layout, rendering, pixel readback, outcome check, and result adoption all run on the frame thread. No worker reads or writes Afterhours state; the pinned Afterhours contract only guarantees that Sokol callbacks share one thread and provides no shared-ECS safety contract. The suite's process timeout is the out-of-process watchdog for a wedged frame thread.

The implementation is included only below `AFTER_HOURS_ENABLE_E2E_TESTING`. The shipping build has no watcher, event hook, pixel readback, delay branch, environment lookup, or reporting path.
