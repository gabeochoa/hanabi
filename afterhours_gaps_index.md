# afterhours gaps — index

## For the maintainers: what blocks the shell today

Hanabi mirrors an existing client, called the reference throughout these
files. The shell is built — cards, tabs, backdrop, settings — so what's left
isn't layout. Three of the items below blanked, aborted or exhausted a real window on
2026-12-20 and 2026-12-21, which is why they now come before the things the library can't
draw, each one visible in a side-by-side capture. This section is the whole ask; you
shouldn't need the rest of the index to work from it. Every claim here was
re-read in `vendor/afterhours` at `cc889090`, and the linked entry carries
the file and line evidence plus what Hanabi does instead.

1. **A frame can lose its tail in silence —
   [#652](afterhours_gaps.md#gap-652),
   [#653](afterhours_gaps.md#gap-653).** *Needs:* a long message in a split,
   with the chrome still on screen. *Why not:* a label that touches its clip
   draws every line it holds, because the clip is only a scissor, and
   `end_drawing` never reads `sgl_error()`, so one tall turn spent all
   262,144 vertices and the tab bars, headers and docks that draw later
   simply didn't appear. *Today:* blocks past 32 lines become thousands of
   entities so the entity cull can do the text loop's job, and the app reads
   sokol's error call itself. *Ask:* lines culled to the clip the renderer
   already computed, frame draw stats with a warn-once, and a flush that
   submits and continues rather than dropping the rest.

2. **A zoom can open a pass inside a pass —
   [#654](afterhours_gaps.md#gap-654).** *Needs:* a double-click on the drag
   band. *Why not:* the live-resize draw's guard only stops it re-entering
   itself, and `begin_drawing` doesn't check the pass flag the backend
   already keeps, so AppKit's nested run loop called the frame callback back
   with the swapchain open and sokol asserted. *Today:* the app refuses
   nested draws in its own callback and defers the zoom, gated by a real
   window that aborts with the fix reverted. *Ask:* that refusal in
   `sokol_frame_cb`, with a count, since every consumer who draws in a live
   resize has this crash waiting.

3. **A blurred label can spend Sokol's whole image pool —
   [#672](afterhours_gaps.md#gap-672). P0.** *Needs:* bare metadata over a
   backdrop in a Multiplex, scrolling. *Why not:* every distinct line with a
   blurred shadow becomes a mask and a blur, the cache holds 64 lines beside
   an unbounded retired list that only drains next pass, and the stroke
   cache's retired textures have no caller to drain them at all. *Today:* the
   halo is a hard canvas copy from the shared atlas, and a checker keeps
   rasterised text out of the app. *Ask:* one handle allowance shared by the
   text caches, retired handles counted as spent, a plain-copy fallback when
   a frame runs out, and the stroke retirement actually called.

4. **Colour emoji — [#627](afterhours_gaps.md#gap-627).** *Needs:* an emoji
   a person typed, drawn in colour, in messages, names and icons. *Why
   not:* outline fallback, the replacement glyph and system script faces
   all work now, and the app can rebuild a collection member as bytes,
   but loading goes through stb_truetype and a single R8 atlas, so
   there's no `sbix`/`CBDT`/`COLR` path and nowhere to put colour.
   Registering the emoji face anyway would be worse: its cmap covers
   emoji and its outlines are empty, so a diamond becomes blank space.
   *Today:* one replacement per cluster, and name-only headers where
   Hanabi knows an emoji is coming. *Ask:* a colour face as a link in
   the fallback chain — strikes decoded into an RGBA atlas beside the R8
   one, measured at its own advance, one lookup per cluster — or a
   platform provider that rasterises what the loaded faces lack.

5. **User fragment shaders and their uniforms —
   [#616](afterhours_gaps.md#gap-616),
   [#617](afterhours_gaps.md#gap-617).** *Needs:* the window backdrop as a
   fragment program, plus an in-app editor where a person writes one.
   *Why not:* the sokol backend accepts two programs by file name and no
   user text, and `set_shader_value` knows two uniform names, so neither
   the program nor its twenty-odd uniforms can cross to the GPU. *Today:*
   the same fields evaluated on the CPU at a texel size each scene can
   afford, on a worker pool at the display's cadence -- up to about
   23 ms of CPU a field for the flock at 1709x1050, plus a full UI redraw
   to show it move; user-written backgrounds don't exist. *Ask:*
   `load_shader_source` (or `load_shader` compiling what it reads), a fixed
   vertex stage, the compiler's message on failure, and a uniform block as
   bytes.

6. **Backdrop blur behind translucent cards —
   [#628](afterhours_gaps.md#gap-628).** *Needs:* glass — the backdrop
   blurred where a card, popover or composer capsule covers it, radius 1 to
   40. *Why not:* `BlurPass` exists and its kernel is fine, but a windowed
   frame is a swapchain, `copy_screen_to_render_texture` is unimplemented
   on sokol, and nothing in the UI layer can declare a material. *Today:*
   sharp smoke under a translucent ground, and a glass composer that draws
   as a card. *Ask:* `with_backdrop_blur(radius, tint)` in the renderer,
   which is the only party that knows the layer order and the clip; failing
   that, a readable windowed frame and the radius clamp lifted.

7. **Corners: clip, curve and radius per corner —
   [#630](afterhours_gaps.md#gap-630),
   [#631](afterhours_gaps.md#gap-631).** *Needs:* content clipped to a
   card's 13pt continuous corner, and a flush tab that's 13 on the outside
   and 10 on the inside. *Why not:* clipping is an intersected rectangle
   turned into a scissor, and `HasRoundedCorners` holds one circular
   radius for whichever corners are on. *Today:* an overlay repaints the
   backdrop over each corner square a point at a time, which only works
   where the caller can name what's underneath and erases the shadow
   there. *Ask:* `with_clip_children` honouring the declared corners,
   `CornerRadii{tl, tr, br, bl}`, and a continuous-curve option in the
   geometry fills, borders and shadows already share.

8. **A second window — [#620](afterhours_gaps.md#gap-620).** *Needs:* a tab
   torn off into its own window, and tabs dragged between windows. *Why
   not:* one `sapp` window, process-global size, DPI, fontstash context and
   frame callbacks, and one entity collection and `UIContext` above it.
   *Today:* the layout document holds windows as values and keeps the ones
   it can't draw unharmed, so an upstream fix won't force a rewrite here;
   floating panels and the Companion are the postures one window can hold.
   *Ask:* per-window layer, drawable size, DPI and input queue hosting its
   own UI root, and a nonactivating panel if that's the smaller first step.
   It's the largest item here. Two neighbours belong with it:
   [#662](afterhours_gaps.md#gap-662), nowhere to put a native view in the
   tree, so a web page or a terminal can't be a pane, and #60, whose flag
   landed while the drag destination didn't — bare paths, no point, no
   hover, no types, so the app still writes AppKit's half itself.

9. **Gaussian shadows — [#629](afterhours_gaps.md#gap-629).** *Needs:* the
   reference's shadow tokens passed through as numbers: blur 11 at 32% for
   a card, out to blur 70 for a hover plate. *Why not:* `with_soft_shadow`
   draws three to eight flat rectangles whose total spread is the number
   you gave it, so `blur_radius` doesn't mean blur, and there's no separate
   spread. The library already has a real Gaussian for text. *Today:* two
   shadow implementations in one app that fall off at different rates.
   *Ask:* `Shadow{offset, blur_sigma, spread, color}`, cached as an alpha
   texture the way text effects already are.

10. **Controls and shapes the presets can't reach —
   [#632](afterhours_gaps.md#gap-632),
   [#633](afterhours_gaps.md#gap-633),
   [#634](afterhours_gaps.md#gap-634), [#664](afterhours_gaps.md#gap-664).** *Needs:* a 38x24 switch, segmented rows that wrap, a concave
   fillet where a tab meets its pane, and a 24pt hit box on a 20pt button.
   *Why not:* `toggle_switch` hard-codes a 52x28 track, its own grey and a
   white knob, so a smaller box is one the track overflows; splines stroke
   and fans fill triangles, but nothing fills a path of segments; and
   `HasHitExpand` exists with no config door. *Today:* oversized settings
   switches recoloured by walking their children, a hand-drawn second
   switch, fillet maths copied per shape. *Ask:* a `ToggleStyle` on the
   config, `Path` with filled and stroked (dashed) verbs plus render
   commands, and `with_hit_expand`.

11. **Per-frame allocations — [#622](afterhours_gaps.md#gap-622), with [#613](afterhours_gaps.md#gap-613)
   still live under it.** *Needs:* an idle frame that doesn't allocate for
   every label. *Why not:* `contains_arabic` heap-decodes a label to learn
   it isn't Arabic, `build_tab_order` builds a `std::set` of the whole tree
   every frame, and `apply_label` still copies long labels twice with
   pseudo-localization off. *Today:* no app-side route to any of the three,
   and Hanabi's allocation gate sits knowingly red rather than raising its
   ceilings. *Ask:* an in-place byte scan, a frame stamp instead of a set,
   and an early return when the pseudo-locale mode is `None`.

12. **Small correctness items, most of them a condition — [#619](afterhours_gaps.md#gap-619),
   [#626](afterhours_gaps.md#gap-626).** A styled label's self-clip drops a
   whole line whose bottom falls half a pixel past its box, where clipping
   would have shaved a pixel; Hanabi's prose sites are safe now and every
   other tight label is a hazard an ink check has to catch one at a time.
   And same-step live-resize drawing has no opt-out, so the resize gate
   can't plant the negative control that proves it can still go red.
   [#661](afterhours_gaps.md#gap-661) counts a margin twice, so a negative
   margin makes a child that fits look like it doesn't while real overflow
   passes. [#663](afterhours_gaps.md#gap-663) couples disabled to its paint,
   which makes an app with filed opacities lie about the state.
   [#670](afterhours_gaps.md#gap-670) spends the first press on activation,
   [#669](afterhours_gaps.md#gap-669) still takes a fraction where a radius
   belongs, and [#668](afterhours_gaps.md#gap-668) rebuilds mips for a
   texture that only magnifies, sixty times a second.

13. **Input and the harness can't see the real window —
    [#655](afterhours_gaps.md#gap-655),
    [#656](afterhours_gaps.md#gap-656),
    [#666](afterhours_gaps.md#gap-666),
    [#667](afterhours_gaps.md#gap-667).** A press loses its point, nobody
    owns a wheel event, a pinch has no anchor
    ([#657](afterhours_gaps.md#gap-657)), and injected input never meets
    AppKit, so drags, drops and the shipping frame cadence stay outside the
    suite while nothing can read back what the window presented. Today's
    two window defects were invisible to every other instrument for exactly
    that reason. *Ask:* edges as a queue with points, wheel routing with
    chaining, presented pixels from the backend, and a native input driver
    behind the harness. [#665](afterhours_gaps.md#gap-665) and
    [#671](afterhours_gaps.md#gap-671) are the script half: geometry across
    time, and a caret a script can name.

Texture updates aren't on this list. [#618](afterhours_gaps.md#gap-618) is
fixed at `cc889090` — dynamic images, `update_texture_rgba`, mips — and the
backdrop rewrites one texture in place at the display's cadence now. The
2026-12-20 pass also found several older entries overtaken and said so in
place rather than refiling them: the file-drop flag (#60), Shift on the
wheel and precise deltas (#446, #405), `request_frame()` (#542), the
Option/Command split (#264), and pinch itself, which exists as a bare delta
nobody installs (#657). Occlusion-blind visible text, the caret origin and
the harness's frame floor were already filed as #638, #644 and #645-#647,
and each gained today's measurements instead of a second number.

`afterhours_gaps.md` is about 15,600 lines and 345 parsed entries, written by dozens of
hands over several months. As a record it is good. As a work queue it is
unusable: you cannot see what matters, what is one change, what is the same
finding filed four times, and what has already been fixed under it.

Built against `afterhours_gaps.md` at this branch's head. The file grows while
you read it — it gained thirteen entries from three other branches during the
two hours this took — so the counts below are a snapshot and the *shape* is the
durable part.

This file is the front matter. It changes no entry's number — **source code and
eight commit messages cite these numbers, so nothing is renumbered here** — it
only sorts, weighs, groups and corrects them.

Each detailed entry that records a shipped workaround, proof patch, negative
result, or Hanabi-owned performance finding has a `**Hanabi reference.**`
subsection. References use stable repository paths plus symbols, test names, or
grep-able strings instead of line numbers; `None — no app-side workaround is
implemented` is explicit when the prose might otherwise imply code exists.
`scripts/check_gap_references.py` enforces coverage and rejects referenced files
that do not exist, and `make source-checks` runs it.

**Maintainers: read the section above and stop.** Section 1 ranks the older ledger by pain per line of upstream change; the rest is reference.

| | |
|---|---|
| Numbered headings parsed by the reference checker | **345** (288 through #615, then #616–#672; the number 604 is unused) |
| Distinct numeric gap numbers | **340** (283 through #615, then #616–#672; several numbers are used twice, #31 three times - §5) |
| Plus the `AN-8`…`AN-12` animation sub-series | **5** |
| **Rows in the triage table (§6)** | **346** rows, **346** unique identifiers - includes index-only ids with no detailed entry |
| Standalone live asks | not recounted; see §6 verdicts |
| **Live with NO app-side workaround** (status pass 2026-10-02) | **6** — #36 #54 #92 #155 #212 #336, each judged not app-fixable (migration risk / library seam / vendor renderer / library-level); every other live row's status now names what Hanabi does instead (app workaround, proof patch, negative result, or perf finding) |
| Live but subsumed into a family canonical | **56** (§3) |
| Already fixed upstream | **37** (24 closed at pin 9ff9079 and REMOVED; 13 more at 1ac6db2 — #137 #103 #575 #573 #72 #275 #277 #340 #435 #436 #210 #255 #85 — fixed and kept IN PLACE, see the second closure table) |
| Deliberate NEGATIVE results — do not promote | **24** (§4) |
| hanabi/platform-owned, not afterhours' | **26** |
| **Rows explicitly marked wrong** | **5** (§2) |

Everything in §2 was checked by reading `vendor/afterhours` at the pinned
submodule **9ff9079**; the 1ac6db2 closures and re-tests above were read at that pin. Nothing here was verified by running the library; each
correction says so.

### Closed and removed at pin 9ff9079

Twenty-four entries whose defects are fixed in the pinned library are DELETED
rather than annotated: a closed gap left in a work queue is read as work. Each
was verified against `vendor/afterhours` at 9ff9079 -- the fixing commit is an
ancestor of the pin, or the fixed behaviour was read in the pinned source --
not taken from a postscript.

| gap | fixed by | what closed it |
|---|---|---|
| #28b | verified in pinned source | a 2nd child of a custom-background div renders; `on_draw_fg` on a bg div fires (69 live uses in hanabi) |
| #29a | `5b15bab` | hover resolves through the subtree, so a hoverable child no longer steals the parent row's fill |
| #29b | `1b568f9` | `text_input` placeholder text and colour |
| #31c | `209f80e` | the sokol macOS backend filters control codes (DEL, U+007F) out of the CHAR queue |
| #32b | verified in pinned source | the caret is placed by `position_text_ex` measurement rather than inside the last glyph |
| #17 | `817d00e`, `1b568f9` | `text_input` honours an explicit font size and a caller's background; placeholder text and colour |
| #22 | `a1b9a4b` | styled `TextSpan` runs word-wrap |
| #24 | `a1b9a4b` | hard newlines honoured in labels |
| #26 | `a1b9a4b` | `HasScrollView` draws a real scrollbar |
| #42 | `2b207d4` | label measurement exposed |
| #43 | `5161dbf` | component lookup off `dynamic_cast` |
| #47 | `2d6f23d` | quoted `expect_no_text` can fail (control-tested here) |
| #55 | `ca1736f` | `right_click_text` / `right_click_ui` |
| #113 | `2caf525` | retry-timeout names its command |
| #115 | `2393fe3`, `c682382` | widget retirement preserves survivor order |
| #161 | `2caf525` | full tree dump, no 200-character cap |
| #180 | `5996464` | `hash_call_site` replaces the app's `mk()` |
| #192 | `2caf525` | `dump_ui` registered |
| #200 | `1ad3360` | render-pipeline leak per resize |
| #211 | `bdea3b9` | atlas exhaustion reported |
| #220 | `2ccc38e` | `viewport_size` optional on an unmeasured frame |
| #231 | `f607faa` | `wait_frames` counts ticks |
| #351 | `bdea3b9` | `fonsSetErrorCallback` registered |
| #352 | `bdea3b9` | `AFTERHOURS_FONT_ATLAS_SIZE` |

At pin **d90db15** (2026-09-13, range 1ac6db2..d90db15, 26 commits): **#593** closed
(`f923254`); the pointer entry **#597** is app-side and stays as filed (the library
still refreshes nothing on its own; hanabi registers `CollectCurrentResolution`);
**#265** / **#266** / **#46** / **#83** re-read against `a738f48`'s rewritten focus
paint and still open (no contrast-edge switch, one global offset, no
`:focus-visible`); **#326/#420** unchanged (`virtual_list` still rebuilds its prefix
per build). Behaviour the range changes that hanabi had to meet, each established
by a run at the pin against the same script at 1ac6db2:
1. Theme default corners: 0.5 fraction -> 8 px radius (`c6345e2`). `src/preload.cpp`
   resets `theme.corner_radius` so hanabi's square default survives.
2. A scroll view's own padding is part of its content and scroll range
   (`a738f48`, `measure_scroll_content`); at 1ac6db2 only children counted. The
   transcript view (12 px above, 10 below) reaches 22 px further at the bottom:
   the layout ledger's origin and clamp count the same padding
   (`ledgerOriginY`, `slack_below`), and the bottom-pad pins in four scroll
   scripts moved by 22 -- the first turn after HOME and the per-notch wheel
   distance are unchanged. The Home digest (6 + 6 px) clamps 12 px lower, so the
   bottom window's first card moves; `digest_is_windowed` pins the new index.
3. `imm::popover` decides dismissal BEFORE running its body (`fc0fd04`,
   `menu.h:301-311`); an imm button's click reaches the body one frame after the
   press, so a row press that ends its frame with focus outside the panel was
   lost (#599, frame log in the entry). hanabi's four popover row families act
   in the click listener instead (`src/ui/act_on_press.h`).
Observed, no pin needed: `RevealKeyboardFocus` (`a738f48`, registered by the
standard set) scrolls a keyboard-focused child into view unless the focus came
from the pointer; no script in `tests/ui` changed under it. `Modal` (`e876803`)
is unused by hanabi; nothing else in the range moved a pin.

Ten more at pin **1ac6db2** (2026-09-12, range 9ff9079..1ac6db2, 68 commits), each
read in the pinned source and, where hanabi could see it, measured. These are
closed IN PLACE (the heading reads `FIXED at 1ac6db2`, the filed text stays under
`As filed`) rather than deleted: 55 lines across `src/`, `docs/` and these two
files cite the numbers, and the reference checker refuses a citation of a removed
id.

| gap | fixed by | what closed it |
|---|---|---|
| #137 | `82145f9` | sokol `measure_text` returns the advance, so the shared cache and the app's own measure agree; measured here as a 1px shift of every centred label and one more glyph per row in the narrow approval card (six scripts re-pinned, 162 baselines re-captured) |
| #103 | `82145f9` | the same: ink box → advance |
| #575 | `30c6ad6` + `82145f9` | `measure_text_internal` is gone; one measure, one answer |
| #573 | `1586a17` | `get_active_font`/`get_font` fall back instead of `.at()`-throwing on a missing face |
| #72 | `7736594` | `has_interacted` keeps `visual_focus_id` at ROOT until a deliberate focus move or click; `tab_walks_the_focus_ring.e2e` reads `ring off` with nothing named at rest |
| #275 | `0c67090` | `assert_within_parents` — the content-box containment walk beside the viewport one; adopted in `settings_segments_fit_their_row.e2e` and `a_compaction_divider_opens_its_summary.e2e` |
| #277 | `cc26cbc` | the inset is `ui::kTextInset` with `text_inset_for(rect)`; hanabi's three copies are bound to it |
| #340 | `b9844c2` | the draw-pass wrap is memoised (LRU keyed on runs and width, both draw paths) |
| #435 | `b9844c2` | same memo, plain wrapped labels |
| #436 | `b9844c2` | same memo, styled runs |

Also fixed and rewritten in place: **#210** (`865c4e6`,
sampler check + `AFTERHOURS_SG_SAMPLER_POOL_SIZE`), **#255** (`7208d0c`/`6daa71b`,
`has_editing_action` + the once-per-run report), **#85** (`cc26cbc`, the warn-once).
Narrowed, not closed: **#83** (ring off at rest, but the rule is "after any
interaction"), **#136/#87/#69** (`with_fit_content` exists; the bubble memo is not
migrated), **#420/#326/#455** (`height_of(index)` exists; no retained index), **#112**
(`with_tooltip` exists; no accessible name), **#223** (fixed timestep, deadline still
`dt`). Re-tested and still open: **#591**, **#592**, **#265**, **#266** (both proof
patches still red-before/green-after at 1ac6db2), **#350/#353** (`3f264ca` is the
raylib atlas packer; sokol's fontstash path is unchanged).

Three left a residue, and that is what survives: `1ad3360` exposed the mid-pass
render-target teardown (**#374**), `bdea3b9` reports that the atlas filled but
still cannot say WHICH measurement was short (**#350**) or draw a substitute
glyph (**#353**), and `aad267f` clips a focused field's top edge (**#375**).
#223, #181, #48 and #210 are rewritten to the scope that is still live rather
than kept whole.

---

## 1. The top ten

If ten things get fixed in afterhours, these ten, in this order.

The ordering rule is *pain per line of upstream change*, with two thumbs on the
scale: a defect that **fails silently and corrupts something downstream** beats
a defect that is merely painful, and a gap that **every app vendoring afterhours
must work around** beats one only hanabi hits.

---

### 1. #350 + #353 — the atlas reports that it filled, but not WHICH measurement it broke

**Upstream now warns.** `bdea3b9` registers `fonsSetErrorCallback` and warns
once when the atlas fills, and `AFTERHOURS_FONT_ATLAS_SIZE` sets the ceiling.
The three entries that described those absences are closed and removed (see
the closure table above).

**What is left is the dangerous half.** A warning says the atlas filled; it does
not say that the width a layout just used was short. That is #350 — return
whether the call that just measured dropped a glyph; `fonsTextBounds` already
knows, it gets NULL back from `fons__getGlyph` per refused codepoint and
discards it. And #353: a dropped glyph is not DRAWN either, so the string is
invisible as well as unmeasurable. Draw codepoint 0 instead of skipping the
quad and an invisible failure becomes the oldest visible one in typography.

The evidence is unchanged and still the best in this file, because the
condition was reached and watched rather than reasoned about
(`hanabi.exe --atlas-stress`, printable ASCII at climbing sizes):

```
  pt          width   detector
  64         2644.0   ok
  120        4836.0   FULL   <- the atlas can take no new rect
  124         622.0   fault  <- the app's own measurement is now WRONG
  136         231.0   fault
```

622.0 where the truth is ~5,000 is the dangerous number, not the 0.0 further
down: a zero is catchable, a plausible-but-wrong width is not.

hanabi carries `src/util/atlas_guard.h` for exactly this — a probe that asks
for a glyph the atlas has never held at a size it has never held, which is
exact rather than heuristic — and gates it with `scripts/atlas_gate.sh`. That
stand-in stays until #350 and #353 land.

### 2. #210 — CLOSED at 1ac6db2 (`865c4e6`): the sampler is checked and its pool is sized

**Upstream sized three of the four.** `11e7338` added
`AFTERHOURS_SG_PIPELINE_POOL_SIZE` (128), `AFTERHOURS_SG_IMAGE_POOL_SIZE` (256)
and `AFTERHOURS_SG_BUFFER_POOL_SIZE` (256), applied at both the windowed and
headless setup (`backend.h:227-234`). The "default `sg_desc`, no way to raise
them" complaint is closed for pipelines, images and buffers.

**The sampler pool was not sized, and sampler creation is still unchecked.**
It keeps sokol's `_SG_DEFAULT_SAMPLER_POOL_SIZE = 64` while its three
neighbours became tunable, so it is now the pool that runs out FIRST.
`load_texture` makes an image, a view **and a sampler** per texture; it checks
the first two and not the third. Past the 64th sampler it returns a struct with
a real width, a real height, valid ids and `sampler_id = 0` — which every "did
this load?" test a consumer can write reads as success.

Two small changes: add `AFTERHOURS_SG_SAMPLER_POOL_SIZE` beside the other
three, and check `sg_query_sampler_state` before returning the texture.

**Proof patch:** `vendor_patches/210-reject-unsamplable-textures.patch`
implements and verifies the correctness half, and `make verify-vendor-patches`
proves it is still absent from the pin — which is what keeps this entry honest
rather than asserted.

### 3. #136 + #116 + #135 — text: `with_fit_content` landed (partial), the cheap overloads did not; #137 and #340 are CLOSED at 1ac6db2

Text metrics have been called the number-one papercut in this file since day
one, and three weeks later they still are — the newest entry in the family
(#340) was filed today. Five entries, one subsystem, and the fix splits into a
correctness decision, a sizing feature, a cache and three overloads:

* **The decision (#137, ~1 line, and it is a correctness bug).** There are two
  measure functions and they disagree. `measure_text_internal` returns the pen
  **advance**; `measure_text` — the one the shared `TextMeasureCache` and the
  layout pass go through — returns the **ink bounding box**. Measured on the same
  string, same font, same frame: a consistent 2 px apart. The consequence is that
  the one cache the library ships for exactly this purpose is *unusable* by the
  app that needs it most, because adopting it moves every bubble 2 px. Pick one,
  use it in both, document which. **Proof-patch decision:** rejected in
  `vendor_patches/README.md`; the edit is one line but is not pixel-safe without
  an upstream choice between advance and ink semantics.
* **The feature (#136).** `ComponentSize{fit_content(max), ...}`. Nothing sizes a
  box to its own text, so the universal chat-bubble layout costs a wrap plus a
  measure per line in app code, and forces every memo of it to hold two widths.
  AutoLayout already has the text, the font and the width, and is already
  wrapping. One sizing mode deletes both memos and a whole class of bug.
* **The render-path re-wrap (#340), newly measured and the biggest single
  allocation site in the app.** `draw_runs_in_rect` calls
  `detail::wrap_runs_to_width` on the DRAW pass, per frame, for text that has
  not changed at a width that has not changed — building a fresh
  `vector<vector<TextSpan>>` and a fresh `std::string` per span each time. On a
  480-message transcript that one library call site is **~10% of every
  allocation the app makes**, and it doubles with a second pane. The app cannot
  reach it: it is a free function on the draw side with no state parameter, and
  hanabi's own memo is on the measure path. Cache the wrap on `HasLabel` keyed
  by (rect width, font size, spacing) — the same shape as the `TextMeasureCache`
  that already exists, invalidated by the same edits that rewrite `spans`.
* **The same defect in `text_area`, and this one has a PROVEN patch (#305).**
  `state.layout_cache.rebuild(...)` is called unconditionally every frame
  (`text_area.h:228`) and its probe reaches past `TextMeasureCache` to the raw
  backend `measure_text`, building a `std::string` per probe. The guard is
  already written and never called: `HasTextAreaState::needs_layout_rebuild()`
  has no call site anywhere in the tree. Measured in hanabi's composer standing
  still: **+196 `operator new` per frame for a 130-character draft that does
  not even wrap**, forever, at 60Hz.
  `vendor_patches/305-text-area-wraps-every-frame.patch` holds the inputs
  `rebuild` reads and switches the probe to `measure_text_line`; applied to the
  pinned 428047e -- a HISTORICAL measurement at that revision -- it takes that
  arm from 1007 to 824 allocations a frame, and a
  six-line draft from 1030 to 847 — below what the same string cost in a
  single-line `text_input`. Unlike #340 the app has NO reach at all here:
  `with_word_wrap(false)` does not take the cheap path, because
  `text_layout.h:51` turns a zero wrap width into `1e9f` rather than into the
  `max_width <= 0` early-out `wrap_text_to_width` itself provides.
* **The cheap overloads (#116, #135, #191).** "How much of this string fits in W"
  and "how many lines is this" — the two questions a list UI and a transcript ask
  constantly — can only be answered today by materialising every wrapped line
  and throwing it away. Hanabi measured **3,456 cache lookups per frame** to
  produce one integer per message. Three overloads beside the existing ones,
  sharing the same break loop so they cannot disagree with it.

### 4. #275 — CLOSED at 1ac6db2 (`0c67090`): `assert_within_parents`

**A few lines, in a walk that already runs.** Three things look like they answer
"is this drawing outside its box" and none of them does: the layout warning is
main-axis-only and goes to a log nobody reads, and `assert_no_overflow` — the one
assertion — measures each element against the **viewport**, not against its
parent's content box. Confirmed in the source. On a report of *"many buttons are
going outside the bounds"* it named **1 of 55**. `assert_no_overflow` already
walks every laid-out element with its parent one hop away; adding the
parent-box comparison beside the viewport one turns the only containment
assertion in the toolkit into one that answers the question it is named for.

### 5. #326 + #170 + #224 — virtualization only handles uniform row heights, which is not what a list is

`imm::virtual_list` exists and is good, and it divides by **one** `row_height`.
Every list in a real app has measured, differing heights: bubbles, tool piles,
cards that wrap to two lines. So hanabi hand-rolled the same window **three
times** — sidebar, digest, transcript — and each copy re-derives the same
prefix-sum-over-measured-heights. Three copies of one algorithm is where the
fourth gets it wrong; a 2,000-row sidebar built 2,000 rows to show nineteen,
at 17.2 ms a frame.

A second entry point taking a `std::function<float(size_t)>` height accessor and
binary-searching the prefix sum covers it, with the uniform case unchanged as the
fast path. #224 is the same ask one level up: `measure_config(config,
available_w)` — how tall would this child be, without minting an entity — is
what turns every hand-rolled window in this file into a call.

### 6. #75 + #100 + #84 + #91 + #109 — the label inset is NAMED now (`ui::kTextInset`, `cc26cbc`; #277 closed, #85's warn-once landed) but still cannot be set per single-line label

**Seven entries. One literal.** `rendering.h` positions every label at
`Vector2Type{5.f, 5.f}` (verified at the call site), and padding on a label-only
element is *silently ignored* — proven twice over, by building at `pixels(12)`
and `pixels(40)` and getting byte-identical frames. The cost is written down in
the file: **#109 cost a whole region, #85 cost a day**, and the app now carries
two different constants for the one number because a text child and a drawn
child of the same parent land on different columns. It is in device pixels too,
so every label slides leading-ward as `ui_scale` rises (#100).

Two changes, either of which helps: name the constant and expose
`text_origin_for(entity)` so an app can put a drawn thing on the text's column;
and make padding on a label-only element a **warn-once** instead of silence.
Honouring the padding is the wrong fix — it would silently move nine live labels
in this app alone. Silence is what made this cost days.

**Proof-patch decision:** rejected in `vendor_patches/README.md`. The same 5px
contract is coupled to multiple 5px/10px calculations across plain, wrapped,
styled, immediate, batched, ellipsis, and text-input paths; a partial patch
would create divergent pixels.

### 7. #255 — CLOSED at 1ac6db2 (`7208d0c`): `has_editing_action` + the once-per-run report; hanabi static_asserts its four

`if constexpr (magic_enum::enum_contains<InputAction>("TextWordLeft"))` — verified,
eleven of them in `text_input/component.h` alone. Word motion, word delete, undo,
redo, cut, copy, paste and select-extend all exist in the library and all
compile out to nothing if the consumer's enum happens not to carry a name
nobody wrote down. **No error, no warning, nothing to grep.** This cost hanabi
word editing *for its whole life* — "alt-backspace never landed" was never a
bug, it was a name that was never typed.

This is the discoverability failure that costs a consumer features permanently
and invisibly, and any of three cheap fixes closes it: a documented list of the
names, a startup warning naming each action that resolved to nothing, or a
`static_assert`-able trait so the consumer opts out on purpose.

**Proof patch:** `vendor_patches/255-word-editing-capability.patch` (+7) exposes
that trait; `tests/vendor_probes/word_editing_capability_probe.cpp` is a compile
failure before and classifies complete/incomplete enums after.

### 8. #83 + #265 + #266 + #267 + #46 — the focus ring (#72 CLOSED at 1ac6db2: no ring at rest; the `:focus-visible` rule is still hanabi's)

Six entries, one widget. A ring is painted **at rest**, on whatever happened to
be focusable first, so the app opens with a blue box around a row nobody
touched — in every screenshot the harness has ever taken. There is no
`:focus-visible`, and `FocusSource` cannot be used to build one because it is
reset to `Grab` at the top of every frame, so it answers "who claimed focus this
frame", not "how did this come to be focused". Hanabi now ships a hand-rolled
`src/ui/focus_visible.h` to fake it.

Under that: the ring is **three** outlines, and the two you did not ask for take
their colour from the ring's own luminance rather than from the backdrop, so a
requested 1px hairline measured as a 3px white-blue-white band; its offset is one
global number for the whole app, so a UI with both full-bleed rows and inset
chips cannot have a correct ring on either; and it is drawn from focus state with
no reference to whether focus can move at all, so an input map missing one
binding paints a ring that is a lie.

Fix in order of cheapness: a sticky `focus_visible` bool on the context (~10
lines, and the distinction already exists on `FocusSource`); gate the two
contrast edges independently; let a widget carry its own ring offset the way
`HasRoundedCorners` already overrides its radius.

**Proof patch:** `vendor_patches/265-focus-ring-contrast-toggle.patch`
(+17/-12) implements the independent edge gate while preserving the three-line
default in both renderers; `tests/vendor_probes/focus_ring_contrast_probe.cpp`
proves three outlines by default and one with contrast disabled.

### 9. #374 — a resize tears down the render target mid-pass and aborts the process

`window_manager::set_window_size` destroys and recreates the headless render
target inline, and every caller reaches it from inside an open pass, so a
pass's attachments are freed with its own draw commands still recorded against
them. Sokol aborts: `VALIDATE_APIP_ATTACHMENTS_ALIVE`. Exactly the seven
`tests/ui` scripts containing a `resize` abort at this pin; 32 scripts at the
same window sizes are unaffected.

It was survivable by accident until `1ad3360` — every render texture owned an
sgl context, and unload destroyed the recorded commands with it. That commit
correctly stopped leaking five render pipelines per resize, and uncovered this.

**Two lines upstream:** end the pass before recreating the target. Until then
hanabi defers the swap to a frame boundary (`src/util/gfx_resize.h`), gated by
`scripts/stress_resize_gate.sh` and `scripts/check_resize_deferral.py`.

### 10. #375 — a focused field's border loses its top edge

`text_input` sets `Border::all(ctx.theme.accent, 2px)` on focus, and the top
row does not render: measured 8 accent pixels on `18d_palette_empty_dark` y=160
where 506 belong, with the bottom row and both verticals intact.

It is a CLIP, not an overpaint — four candidate painters were removed and the
screen re-rendered for each (hanabi's own border, the theme ring, the field's
fill, a foreground stroke) and the edge stayed missing every time. Nothing an
app draws at the field's own top edge renders at all.

Hanabi's workaround is a wrapper that owns its own rect
(`src/ui/edged_field.h`), gated by `scripts/focus_edge_gate.py`. Upstream: emit
the focus border outside the field's clip, or inset children by the border
width.

## 2. Corrections — entries that are WRONG, or right when written and overtaken since

An entry claiming the library cannot do something it can is worse than no entry.
Four were already known. **Nine more are recorded here**, each verified against
`vendor/afterhours` at 428047e (HISTORICAL; this index's current-source
assertions are at 9ff9079) and each postscripted in place in
`afterhours_gaps.md` rather than deleted.

### Already known before this pass

| # | What was wrong |
|---|---|
| **upstream 2393fe3** | Claimed the app was structurally stuck. `existing_ui_elements` is a **public inline global**, and `mk` can be shadowed through the single using-declaration — one word, and the workaround is fifty lines. The gap stands; the "impossible" framing did not. Retracted in place. |
| **#117** | The **commit** blamed a vendored constant. The gate the gesture goes through is hanabi's own — `src/ui/text_select.h:56`, `kMultiClickMs = 400`; `MULTI_CLICK_TIME` lives in the text-input widgets and is not on that path. Same failure as upstream 2393fe3, one file over. The entry has since been rewritten; the commit stands as written. |
| **#27** | The "~8.6 ms idle-frame floor" was mostly hanabi's own missing `-O2`, not the per-frame rebuild. Retracted in place. The design observation stands; the number was wrong. |
| **#49** | Corrected by **#256**: `CMD+` in a script parses as Ctrl and `SUPER+` is dropped, so a Cmd chord IS scriptable if the app binds the Ctrl twin. #49's "the whole shortcut surface is unreachable" is too strong. |

### Found in this pass

| # | Verdict | What the source actually says |
|---|---|---|
| **#79** | **The ask has landed** | "A label cannot be told to fit a width" — `TextOverflow::Ellipsis` exists on `ComponentConfig` (`component_config.h:428`) and the renderer binary-searches the longest fitting prefix at `rendering.h:737-782`, which is this entry's own proposed fix, in its own proposed place. hanabi already uses it twice. Two caveats keep a much smaller ask alive: the ellipsis measures with the ink box (#103/#137) and hardcodes `rect.width - 10.f` (#75/#277). |
| **upstream a1b9a4b** | **Resolved upstream** | "Wrapped text ignores hard line breaks." It does not. `rendering.h:629` computes `has_hard_break` and the branch below reads "Only soft-wrap when asked; otherwise break on `'\n'` alone"; `ui::wrap_text`'s doc comment says "Honors hard `'\n'`". |
| **upstream a1b9a4b** | **Resolved upstream** | "`HasScrollView` has no built-in scrollbar." It has all of it: `show_scrollbar` (defaults **true**), `scrollbar_thickness`, `scrollbar_min_thumb`, `scrollbar_geometry()` which auto-hides when content fits, and `HandleScrollbarDrag` mapping a thumb drag back into `scroll_offset`. What is left is *overlay* behaviour — **#94**, written against these fields. |
| **#23** | **Overtaken** | "No list virtualization for scroll views." `imm::virtual_list` exists (`imm_components.h:159`) with spacers and a 4-row overscan. What it cannot do is non-uniform heights — the live entry is **#326**. |
| **gap upstream a1b9a4b follow-up** (line ~1099) | **Wrong** | "Styled spans are COLOR-only (no per-run weight)." `TextSpan` is `{text, color, weight}` (`ui_core_components.h:457`), and its own comment documents the fallback when the app registered no bold face. Per-run **weight** is first-class; per-run **font/slant** is not. hanabi's bold renders as colour because hanabi bundles no bold face (**#77**), which is a resource decision, not a library one. |
| **#326** | **Wrong symbol** | The function is `imm::virtual_list`, not `imm::vlist` — nothing named `vlist` exists outside three debug-name literals. The entry as written is not greppable, and it is the entry a reader lands on when hunting the primitive. Everything else in it checks out. |
| **#265** | **Partly overtaken** | "Nothing in the theme turns the contrast edges off." `focus_ring_thickness = 0` now returns early before any outline is emitted (`rendering.h:220-223`), and the comment above it names this exact finding as the reason. That total off switch is what makes hanabi's `focus_visible.h` possible. The entry's real ask — keep the coloured ring, drop the two edges — is still impossible. |
| **#117** | **Stale evidence, third time** | The entry quotes `double_click 415 225`; the tree at `2fd9e84` reads `415 252`. Master moved it in `7f15b253444b` while the entry was written on a branch that never picked the fix up. Separately, `click_text` — half of this entry's proposed fix — is already a runner command and three hanabi scripts use it. The remaining ask narrows to `double_click_text` / `triple_click_text`. |
| **upstream 2ccc38e** | **Narrower than stated** | "A virtualizing consumer must build the WHOLE list once." Not inside `virtual_list`, which renders a fixed 61-row initial window when `viewport_size` is still zero (`imm_components.h:189-191`). True only of a consumer windowing by hand, which is what hanabi does *because of* #326. |

### One entry I expected to be wrong and is not

**#38** ("a container cannot report hover unless it is clickable") looks
superseded by `ctx.mouse_in_subtree()`, and the entry itself already credits
that primitive and marks **#29 resolved** on the strength of it. But #38's
residual ask is different and still live: the child's own hover *fill* still
paints, and `with_skip_hover_override()` — a one-line setter for a field that
already exists — is not there. Left alone. Recorded because the near miss is
the same shape as the two entries that went wrong.

---

## 3. Duplicates and families

**Fourteen families cover 135 of the 248 indexed headings.** Fix the canonical one and the
rest either close or shrink to a footnote — 51 of them are subsumed outright
(the `dup→` rows in §6) and the remainder get smaller. Where the members were
filed by different agents from different features, that is noted: it is the
strongest evidence that the underlying mechanism, not the symptom, is the thing
to fix.

| Family | Canonical | Also filed as | The one mechanism |
|---|---|---|---|
| **Widget lifetime** | **#171** | #162, #163, #146, #160, AN-9 | Retirement itself landed upstream (`2393fe3`, `c682382`) and hanabi uses the library sweep. What remains: the library's own entities are invisible to a consumer, a scroll view clamps against children that are not there, and an exit animation has nothing to animate. #160 is the *cost* of the sweep; #146 is how you would gate it. |
| **Text measurement and wrap** | **#136** | #135, #116, #137, #191, #103, #82, #190, #69, #87, #79, #340, #435, #436, #437, #450, #570, #574, #575, #576, #579 | No content sizing and no reusable draw-layout artifact, plus no point-size contract or font generation. Apps otherwise re-derive metrics and can measure the backend-global face after drawing another. |
| **The 5px label inset** | **#85** | #75, #277, #84, #91, #100, #109 | One literal `Vector2Type{5.f, 5.f}` in `rendering.h`, unexposed and unqueryable, that also swallows the element's own padding in silence. #91 is the fuller statement, #85 carries the byte-identical-frames proof, #109 is the second time it cost a region. |
| **Focus ring** | **#83** | #46, #72, #265, #266, #267, #263, (#592 sideways: where a click PUTS focus) | One `focus_ring_for`, and no `:focus-visible`, no per-widget offset, no independent contrast edges, no check that focus can move. #263 (`text_area` draws no ring at all) is the same code path from the other end. |
| **Virtualization** | **#326 / #420** | #23, #170, #31a, #224, #147, #455 | `virtual_list` divides by one row height and has no retained prefix-height index or range invalidation. Everything else here is a consumer working around that: windowing by hand against state the library writes after the build. #455 carries the current busy-event CPU and allocation measurements; #420 carries the retained index workaround and range-invalidation ask. |
| **Alpha and antialiasing** | **#92** | #13, #15, #106, #96, #481 | `sample_count` is pinned at 1 and the sokol_gl default pipeline has blending off, so nothing small or translucent can be drawn correctly. #96 is the **negative** result that limits the family (see §4); #481 is the status-pill instance and current measured workaround. |
| **Text input vs text area** | **#67** | #29b, #33b, #34b, #35b, #57, #65, #105, #261, #262, #263, #260, #258, #644 | Multi-line is a different widget, not a mode, so every property `text_input` grew has to be grown again on `text_area`: placeholder, background, focus ring, selection-collapsing word motion, the harness assertion that can see it, and where the caret sits against the glyphs (#644, where the two miss in opposite directions). Fourteen entries; most of them are four lines each. |
| **Scripted-test addressing** | **#51** | #61, #73, #59, #104, #117, #232, #285, #86, #147, #308, #337, #437, #456, #457, #483 | A script can address a named element or a raw coordinate, and nothing in between — no text run, no colour, no absence, no scope, no gesture-by-name. #337 is #147 with a second pane: a debug name stops naming ONE widget the moment the app renders the same code twice. #483 measures the screenshot tax of the missing colour properties. |
| **Accessibility semantics** | **#112** | #458 | Icon-only controls have debug names and pixels but no platform role, accessible name, description, or value. #458 is the message/tool proof and downstream visible-label cost. |
| **Per-frame allocation** | **#181** | #183, #221, #325, #138, #44, #438 | Strings and node allocations minted per widget per frame in code that already has the data: a hashed rendering of a source location, three config copies, a `std::set` rebuilt every frame, `const std::string&` where a view would do. #438 records the visible rich-text remainder after find collection stopped scaling with the thread. |
| **OS integration** | **#33a** | #1, #5, #16, #28a, #31b, #32a, #34a, #35a, #36, #60, #465–#474, #571, #572 | afterhours is a game framework; hanabi is a native desktop app, so appearance, menus, notifications, hotkeys, deep links, bundling, resource paths, installed-font discovery and collection-face selection are app-side `.mm`. |
| **GPU accounting** | **#210** | #126, #125, #212, #145, #374 | Fixed pools nobody can size or query, no byte accounting, deferred frees, no frame scope. Every one of them fails quietly. |
| **Glyph atlas** | **#350** | #353 | Upstream `bdea3b9` reports that the atlas filled, and `AFTERHOURS_FONT_ATLAS_SIZE` sets the ceiling. What survives: no per-measurement completeness (#350), so `measure_text` still returns a plausible wrong number, and no substitute glyph (#353), so the character is simply absent from the screen. |
| **e2e runner determinism** | **#223** | #39, #40, #259, #380, #381, #457 | The SCRIPT deadline is still seconds fed by the host's `dt` (#223), the verdict is not observed on the last command, custom commands lose quoted arguments (#457), a handler cannot own its own timeout message (#380), and the directory mode runs a whole suite in one process with no reset between scripts (#381). The truncated-evidence and unregistered-`dump_ui` members landed upstream in `2caf525`; `wait_frames`-in-seconds landed in `f607faa`. |
| **Pointer buttons and scroll axes** | **#405** | #30b, #406, #407, #408, #445, #446 | The facade has a two-axis wheel but a horizontal-only view accepts X only; wheel lifetime, scroll assertions, nested hit-testing, and middle-button state each diverge between real input and the scripted model. #445 is the button form, #446 the axis-policy form. |
| **Drag interaction** | **#287** | AN-12, #447, #448, #449 | A raw drag primitive exists, but there is no candidate threshold or nested-control exclusion, scrolled/clipped hit tests use raw rects, and the overlay can copy only a flat label/color. Hanabi carries the complete composite-tab gesture outside the primitive. |

**Exact duplicates**, as opposed to families — the same finding written twice:

* **#223** — the e2e timeout family. The `wait_frames`-in-seconds half was
  filed twice, by two agents four hours apart, and BOTH are closed: upstream
  `f607faa` made `wait_frames` count ticks, and the second filing was removed
  with the other resolved entries. #223 survives rewritten to the only part
  still live — the SCRIPT deadline, `set_timeout(seconds)` fed by the host's
  `dt`.
* **#85 ≡ #91** — padding ignored on a label-only element. Keep **#85** (it
  carries the proof); #91 is the better-written statement of it and says so.
* **#72 ≡ #83** — focus ring at rest. Keep **#83**; #72 was filed one theme
  earlier and #83 supersedes it with the `FocusSource` analysis.
* **#92 ≡ #106** — no antialiasing. #106 is #92 plus the failed escape hatch.
* **#44 ≡ #181** — `ComponentConfig` copies. #181 has the measurement.
* **#1 ≡ #16** — OS appearance query, filed twice on the same day.
* **#33a ⊇ #5** — the menu-bar extra is one bullet of the platform-shim ask.

---

## 4. Negative results — keep them, and do NOT promote them

These are entries that say **"this is NOT a gap"**. They are among the most
valuable things in the file, because each one records a wrong conclusion that
was about to cost real work, and each one stays wrong the same way for the next
reader. They must never be quietly folded into the ask list.

| # | What it establishes |
|---|---|
| **#240** | **A capability that exists but is undiscoverable.** `with_styled_label(std::vector<TextSpan>)` makes a two-colour row ONE widget with normal layout, measurement and overflow. The obvious reading of the API — `with_label` takes one string, `with_custom_text_color` takes one colour — points the other way, and acting on it means a Row of two children, one of which needs a hand-computed width because nothing hugs (#136). The gap here is documentation, not capability. |
| **#241** | **A collision the library makes unrepresentable.** `imm::mk` hashes the SOURCE LOCATION, so two row kinds built at two call sites cannot collide however the app numbers them — and hanabi's hand-allocated id bases in the transcript protect against nothing. The entry is careful to say what it does *not* retire: **#171 stands untouched**, because identity keyed on the SLOT is a different problem from identity keyed on the call site. |
| **#89** | Right-aligning a child needs no spacer sibling. `JustifyContent::FlexEnd` does it, with no phantom child. Written down because the reference client uses a real `Spacer` view and copying that shape would have added an entity per row. |
| **#96** | A translucent **shape** blends correctly inside `on_draw_fg`; only the **texture** path needs its own pipeline. This one is load-bearing: it bounds family #92 above, and the evidence in front of you points the other way, so acting on the wrong reading costs every call site a manual pipeline dance. |
| **#338** | **Two subtrees built from the same call sites get DISJOINT widget identities**, and the text measure cache is width-independent — so a split pane needed neither an id-namespacing scheme nor a per-pane cache. The natural fear about splitting a view is the one thing the library already handles. |
| **#307** | **A stale `LineIndex` in a text area is unobservable.** `HasTextAreaState` maintains a source-line index at six sites and rebuilds it only when told, so an outside write to `storage` leaves it describing the previous string — an obvious latent bug with a one-line fix. Nothing reads it: `text_area` navigates by VISUAL rows off `layout_cache` (`text_area.h:597-600`) and the `line_index` consumers in `utils.h` have no call site in `text_area.h` at all. The one-line fix was written, and a scripted test for it passed WITHOUT the fix, twice. |
| **#339** | **`imm::divider` and `hsplit` already exist**, and the hand-rolled version had exactly the bug the library's own doc comment warns about. The cost of not looking was a defect the library had already written down. |
| **#475** | Arbitrary source-rectangle sprites already support an app-owned Lucide archive icon; a library icon catalogue would be the wrong layer. |
| **#477** | The generic click system correctly focuses the clicked widget; choosing an application pane is host policy. |
| **#478** | Smart-view row consistency is one application renderer and one mode choice, not a missing primitive. |
| **#480** | A custom foreground glyph and adjacent label can already carry independent colors. |
| **#482** | `JustifyContent::FlexEnd` already anchors an empty-state column without absolute positioning. |
| **#459** | **Conditional immediate-mode construction already makes a hidden hover subtree free.** Returning before `imm::div` creates the overlay yields zero hidden action entities; no library feature is missing. |
| **#4** | The status-glyph primitives are real and reachable — `draw_triangle`, etc. — so a shape-per-status glyph needed no gap at all. |
| **#8** | Windowed launch cost is dominated by OS/graphics init, not by anything hanabi or afterhours does. **Log-only, deliberately.** Do not turn this into a performance ask. |
| **#7** | RAM knobs: a *watch* item, recorded so that IF a ceiling is hit the exact knob is already written down. Not a request. |

Two more that read as gaps and are not, and belong on the same shelf:

* **#52** — selection across elements needs a document order, and the author
  chose **not** to build it and argues an app should not. That is a design
  position, not a backlog item.
* **#38**'s credit paragraph — `mouse_was_in_subtree()` is called out by name as
  the right primitive, correctly built. The residual ask is one line
  (`with_skip_hover_override()`), and the entry should not be read as
  criticism of the fix.

And the entries that are **hanabi/platform-owned**, not afterhours': **#19**, **#20** (icon
atlas resources), **#21** (the app's own screenshot harness), **#27b**
(`spawn_status` overflows `spawn_card` — the app's width math), **#108** and
**#114** (`gen_icons.py`), the bundle/LaunchServices/UserNotifications/
CoreSpotlight findings **#465–#474**, **#479** (the four-state sidebar vocabulary),
and **#484** (proof that changing that callback moved no entity or allocation
counts). They sit in the same numbered series as library gaps and read as asks;
they are not.

---

## 5. Colliding numbers — do not renumber, but know which is which

**Nine numbers are used twice in the file and one is used three times.** This
predates the current work and is not fixable by renumbering, because source code
and commit messages cite these numbers. The map below is the fix: it says which
entry each ambiguous citation means.

Line numbers are deliberately **not** given: several agents append to this file
concurrently and every number here went stale twice while the index was being
written. The entry's title is the durable handle. To list all nineteen colliding
headings with their current lines:

```sh
grep -nE '^#{2,4} #(2[789]|3[0-5])\b' afterhours_gaps.md
```

| # | Entry A (the first one in the file) | Entry B | Entry C |
|---|---|---|---|
| **27** | immediate-mode rebuild / idle-frame floor | `spawn_status` overflows `spawn_card` (app-side) | |
| **28** | no OS window-focus / frontmost query | **2nd child of a custom-bg div** (RESOLVED 2026-08-03) | |
| **29** | single `hot_id` steals the parent's hover (FIXED) | **`text_input` has no placeholder** (RESOLVED) | |
| **30** | no scroll-anchor on prepend | raw wheel-delta, no smoothing | |
| **31** | virtualization window from a stale offset | no macOS `.app` bundle packaging | **sokol pushes U+007F into the CHAR queue** (FIXED) |
| **32** | `get_resource_path` resolves from CWD | caret draws inside the last glyph (FIXED) | |
| **33** | no menu bar / notifications / hotkey / Spotlight | no Shift+Enter newline | |
| **34** | no URL-scheme handling | `text_input` does not wrap or clip | |
| **35** | no system-font enumeration | no Escape-to-clear | |

**Which one does a live citation mean?** Every citation in the working tree
resolves, and they resolve to the *second* entry in three of the four cases —
which is the opposite of what a reader assumes:

Find them all with `grep -rn 'gaps\? #[0-9]' src/ tests/ scripts/`.

| Citation | Means |
|---|---|
| `src/ecs/main_pane_system.h` ×4 — "gap #28 now fixed" | **#28 = entry B** (nested custom-bg child + `on_draw_fg`) |
| `tests/ui/sidebar_collapses_to_a_rail.e2e` — "no native placeholder, gap #29" | **#29 = entry B** (`text_input` placeholder) |
| `tests/unit/test_textinput.cpp` — "FIXED UPSTREAM (afterhours gap #31)" | **#31 = entry C** (control codes in the CHAR queue) |
| (removed at pin 9ff9079 with the upstream 5161dbf probe it described) | — | — |

No source file cites #27, #30, #32, #33, #34 or #35 bare, so those collisions
are dormant. Commit messages citing #27 (`61c1700c6551`, `e391f61aa35d`, and 16
earlier) mean **entry A**, the perf entry, from context.

**Separately, eight commits cite gap numbers that renumbering has since broken**
— a branch picked a provisional number and the merge renumbered the entry. The
full table is in `docs/COMMIT_AUDIT.md` L1; the mapping is
#98→#101, #99→#102, #99→#97, #120→#105, #130/#131/#132→#110/#111/#112,
#140→#109. Note the **#99 collision**: two agents assigned #99 to two entirely
different gaps, so an older checkout resolves the same citation two ways. Those
commits are immutable; the mapping above is the only fix.

---

## 6. Full triage table

Every entry, by number. **CLASS** is the file's own where it carries one.

**IMPACT** — how much pain this causes a consumer:
`CRIT` silently produces a wrong result · `HIGH` blocks or badly distorts real
work · `MED` costs a workaround that stays · `LOW` an annoyance · `—` not an ask.

**SIZE** — how big the upstream change looks:
`XS` under ~10 lines · `S` one function or one signature · `M` a new component,
field or pass · `L` a subsystem · `XL` a design change.

**STATUS** — `live` · `fixed` (landed upstream) · `wrong` (see §2) ·
`app` (hanabi's, not afterhours') · `neg` (deliberate negative result) ·
`dup→#N` (subsumed).

Two things the STATUS column does *not* mean. A **`dup→#N` row is still a live
ask** — it is subsumed, not closed, and if the canonical is fixed in a way that
misses it, it comes back. And the nine corrections in §2 land here under three
different labels, because "wrong as written" and "right when written, since
fixed upstream" are different facts: `wrong` for #23, #49, #79, #117 and upstream 2ccc38e;
`fixed` for upstream a1b9a4b, upstream a1b9a4b and upstream a1b9a4b; and #326 and #265 stay `live` / `dup` because the
correction narrows them rather than closing them.

| # | One line | CLASS | IMPACT | SIZE | STATUS |
|---|---|---|---|---|---|
| 1 | No OS appearance (light/dark) query | — | MED | S | dup→#16 |
| 2 | No property tween / animation helper | — | LOW | M | live |
| 3 | Absolute `button()` click vs manual hit-test | — | LOW | S | live |
| 4 | Status-glyph shapes are reachable | — | — | — | neg |
| 5 | macOS menu-bar extra (NSStatusItem) | — | MED | L | dup→#33a |
| 6 | Headless capture cannot supersample | — | MED | M | dup→#101 |
| 7 | RAM knobs — watch item only | — | — | — | neg |
| 8 | Launch cost is OS/graphics-init dominated | — | — | — | neg |
| AN-8 | No per-item stagger / delay | — | LOW | S | live |
| AN-9 | No exit / leaving animation | MISSING | MED | L | live — needs a retired widget to survive a frame, which `2393fe3`'s sweep does not provide |
| AN-10 | No one-shot state-change trigger | — | LOW | S | live |
| AN-11 | No shimmer / gradient-mask primitive | — | LOW | M | live |
| AN-12 | No drag gesture + spring-to-slot | — | LOW | L | dup→#287 |
| 13 | `draw_texture_pro` has no alpha blending | — | HIGH | S | live · app workaround (see Hanabi reference) |
| 14 | `load_texture` sampler has no mipmaps | — | MED | S | live · app workaround (see Hanabi reference) |
| 15 | Low-alpha `with_custom_background` renders opaque | — | HIGH | S | live · app workaround (see Hanabi reference) |
| 16 | No OS appearance query | — | MED | S | live · app workaround (see Hanabi reference) |
| 18 | No flex-grow: cannot pin a trailing element right | — | HIGH | M | live · app workaround (see Hanabi reference) |
| 19 | Icon atlas has no waiting/attention glyph | — | — | — | app |
| 20 | Icon atlas has no automated/scheduled glyph | — | — | — | app |
| 21 | `--screenshot` waits on list, not transcript | — | — | — | app |
| 23 | No off-screen culling / list virtualization | — | HIGH | M | wrong |
| 25 | Degenerate triangle on mixed round/sharp corners | — | MED | XS | live · app workaround (see Hanabi reference) |
| 27a | Immediate mode rebuilds the tree every admitted frame | — | MED | XL | app fixed→#540; upstream live |
| 27b | `spawn_status` overflows `spawn_card` | — | — | — | app |
| 28a | No OS window-focus / frontmost query | — | MED | M | live |
| 30a | No scroll-anchor / preserve-position-on-prepend | — | HIGH | M | live |
| 30b | Scroll is a raw wheel-delta add, no smoothing | — | MED | S | live |
| 31a | Virtualization window built from a STALE offset | — | MED | S | dup→#326 |
| 31b | No macOS `.app` bundle packaging | — | LOW | M | dup→#33a |
| 32a | `get_resource_path` resolves from CWD, not the exe | — | HIGH | XS | live |
| 33a | No menu bar, notifications, hotkey, Spotlight | — | MED | L | live |
| 33b | No Shift+Enter newline in `text_input` | — | MED | M | dup→#67 |
| 34a | No URL-scheme / deep-link handling | — | LOW | M | dup→#33a |
| 34b | `text_input` does not wrap or clip long text | — | MED | M | dup→#67 |
| 35a | No "list installed system fonts" primitive | WORKAROUND | LOW | S | dup→#571 |
| 35b | No Escape-to-clear on `text_input` | — | LOW | XS | dup→#57 |
| 36 | No app cache dir distinct from config dir | — | LOW | XS | live · no app-side workaround |
| 37 | No text selection on read-only text | — | HIGH | L | live · app workaround (see Hanabi reference) |
| 38 | A container cannot report hover unless clickable | — | MED | XS | live · app workaround (see Hanabi reference) |
| 39 | The e2e runner never fails a single-script run | — | HIGH | S | live · app workaround (see Hanabi reference) |
| 40 | The last command's result is never observed | — | HIGH | XS | live · app workaround (see Hanabi reference) |
| 41 | No worked example of an e2e host loop | — | MED | S | live · proof patch, not shipped |
| 44 | The imm builder copies its config a lot | — | MED | S | dup→#181 |
| 45 | Widget callbacks outlive their frame; no imm `on_submit` | — | MED | S | live · app workaround (see Hanabi reference) |
| 46 | The focus ring fans out at the corners | — | MED | S | dup→#83; `ffd62d8` squares the ring on a square element |
| 48 | A missing codepoint draws nothing, with no query | — | HIGH | S | live · app workaround (see Hanabi reference) |
| 49 | A script cannot press Cmd | — | — | — | fixed at c1d0e0b (`be4c507` real Super injection; C35 chord fixtures green); entry kept in place |
| 50 | Graphics-layer key reads bypass the injector | — | MED | S | live · app workaround (see Hanabi reference) |
| 51 | No way to ask where a piece of text landed | — | HIGH | M | live · app workaround (see Hanabi reference) |
| 52 | Selection across elements needs a document order | — | — | — | neg |
| 53 | A wrong layout is corrected silently, warned forever | — | MED | S | live · negative result recorded |
| 54 | `check_single_action_impl` ignores the injected reader | — | MED | XS | live · no app-side workaround |
| 56 | A new `text_input` cannot be focused programmatically | — | MED | S | live · app workaround (see Hanabi reference) |
| 57 | `text_input` blurs itself on Escape | — | MED | S | live · app workaround (see Hanabi reference) |
| 58 | No colour input of any kind | — | LOW | L | live · app workaround (see Hanabi reference) |
| 59 | `assert_ui` cannot assert a value containing a space | — | MED | XS | live · app workaround (see Hanabi reference) |
| 60 | sokol's drag-and-drop cannot be turned on | — | MED | XS | live · app workaround (see Hanabi reference) |
| 61 | A script can assert a rect and a string, never a colour | — | HIGH | S | live · app workaround (see Hanabi reference) |
| 62 | Styled spans lose a monospace block's columns | — | MED | S | live · app workaround (see Hanabi reference) |
| 63 | A container cannot draw over its own children | — | MED | S | live · app workaround (see Hanabi reference) |
| 64 | No window-level chrome / render layers | — | MED | M | live · app workaround (see Hanabi reference) |
| 65 | `text_input` padding derives from field HEIGHT | — | MED | S | live · app workaround (see Hanabi reference) |
| 66 | A placeholder is a string, so an undrawable hint is blank | — | LOW | S | dup→#48 |
| 67 | Multi-line is a different widget, not a mode | — | HIGH | M | live · app workaround (see Hanabi reference) |
| 68 | Nothing reports the height an element came out at | — | HIGH | M | live · app workaround (see Hanabi reference) |
| 69 | A wrapped label cannot size itself to its text | — | MED | M | dup→#136 (partial) |
| 70 | An entity created this frame is not findable by id | — | MED | S | live · app workaround (see Hanabi reference) |
| 71 | Grid snapping quantizes child POSITIONS | FOOTGUN | HIGH | XS | live · app workaround (see Hanabi reference) |
| 72 | A focus ring is painted at rest | — | — | — | fixed at 1ac6db2 (`7736594`); entry kept in place |
| 73 | `assert_ui_text` matches ANY element with that label | — | HIGH | S | live · app workaround (see Hanabi reference) |
| 74 | The resolved layout tree cannot be walked | — | HIGH | M | live · app workaround (see Hanabi reference) |
| 75 | Text is inset by a hardcoded 5px margin that no caller can turn off | WORKAROUND | HIGH | S | partial→#590 |
| 76 | An unpadded element silently gets a fraction of the SCREEN | FOOTGUN | HIGH | XS | live · app workaround (see Hanabi reference) |
| 77 | No bold face bundled; installed faces now unblock Hanabi | WORKAROUND | MED | S | app fixed |
| 78 | `draw_circle_v` truncates its centre to whole pixels | — | MED | XS | live · app workaround (see Hanabi reference) |
| 79 | A label cannot be told to fit a width | — | — | — | wrong |
| 80 | Every box rasterizes 1px bigger and 1px up-left | WORKAROUND | HIGH | S | live · app workaround (see Hanabi reference) |
| 81 | Per-corner rounding bits are named for the OPPOSITE corner | FOOTGUN | HIGH | XS | names fixed upstream at 62bc429 (helper updated at the 65d5292 pin); `top_round()` still also rounds BOTTOM_RIGHT |
| 82 | Renderer measurement is weight-aware; global app measure is not | FOOTGUN | HIGH | XS | wrong→#574 |
| 83 | No `:focus-visible`; the library's rule since 1ac6db2 is "after any interaction" | WORKAROUND | MED | S | **partial — top 10**; #72 half closed |
| 84 | Right-aligned text can never sit flush to its box | — | MED | XS | partial→#590 |
| 85 | Padding on a label-only element is silently ignored | — | — | — | fixed at 1ac6db2 (`cc26cbc` warns once); the inset asks live in #75/#91 |
| 86 | A capture emits pixels and no geometry | TEDIOUS | HIGH | S | live · app workaround (see Hanabi reference) |
| 87 | `Dim::Text` measures unwrapped; `max_width` clamps nothing | WORKAROUND | — | — | fixed at 1ac6db2 (`c1c1eac`) with #136's `with_fit_content` |
| 88 | A row cannot baseline-align its children | FOOTGUN | MED | M | live · app workaround (see Hanabi reference) |
| 89 | Right-aligning needs no spacer | TEDIOUS | — | — | neg |
| 90 | `ctx.theme` is one global read at RENDER time | FOOTGUN | HIGH | M | live · app workaround (see Hanabi reference) |
| 91 | A label is not a layout participant | — | HIGH | S | live (canonical now; #85 closed) · app workaround (see Hanabi reference) |
| 92 | Primitives are not antialiased (MSAA hardcoded off) | WORKAROUND | HIGH | S | live · no app-side workaround |
| 93 | An absolute child can only be placed from the LEADING edge | WORKAROUND | MED | S | live · app workaround (see Hanabi reference) |
| 94 | The scrollbar is a bare on/off bool; no overlay mode | WORKAROUND | MED | S | live · app workaround (see Hanabi reference) |
| 95 | `clipboard.h` declares none of the symbols it calls | WORKAROUND | MED | XS | live · app workaround (see Hanabi reference) |
| 96 | A translucent shape blends correctly in `on_draw_fg` | NOT A GAP | — | — | neg |
| 97 | An absolute child cannot be `percent()`-sized | WORKAROUND | MED | XS | live · app workaround (see Hanabi reference) |
| 100 | The private 5px margin is in DEVICE pixels | WORKAROUND | MED | XS | dup→#91 |
| 101 | No supersampled capture; `ui_scale` is a layout zoom | IMPOSSIBLE | MED | M | live · proof patch, not shipped |
| 102 | `on_draw_fg` gets a SCALED rect and no scale | WORKAROUND | HIGH | XS | live · app workaround (see Hanabi reference) |
| 103 | `measure_text` returns the ink BOX, not the advance | — | — | — | fixed at 1ac6db2 (`82145f9`); entry kept in place |
| 104 | A script cannot assert an element is ABSENT | TEDIOUS | HIGH | S | live; absence asserted app-side (`expect_no_ui`), borders still not |
| 105 | A field's placeholder colour is a frame-wide global | TEDIOUS | MED | XS | live · app workaround (see Hanabi reference) |
| 106 | No AA, and the one escape needs a flat, known background | WORKAROUND | HIGH | S | dup→#92 |
| 107 | A selected row's fill IS the row's own background box | MISSING | MED | S | live · app workaround (see Hanabi reference) |
| 108 | Icon stroke weight is baked into the atlas | MISSING | — | — | app |
| 109 | #85 again, live 2,200 lines down, cost a whole region | FOOTGUN | — | — | fixed with #85 at 1ac6db2 (the warn-once) |
| 110 | Nothing rounds a widget's ORIGIN | SURPRISING | HIGH | S | live · app workaround (see Hanabi reference) |
| 111 | A hover highlight IS the hit rectangle | MISSING | MED | XS | live; footer chip drawn app-side (on_draw_bg) 2026-10-02 |
| 112 | No accessible name (tooltip landed at 1ac6db2) | MISSING | MED | M | partial |
| 114 | A sprite's rendered INK extent is not derivable | TEDIOUS | — | — | app; ink table generated from the atlas 2026-10-02 |
| 116 | No way to ask how much of a string fits in a width | WORKAROUND | HIGH | S | **live — top 10** · app workaround (see Hanabi reference) |
| 117 | A script pins coordinates and goes stale silently | TEDIOUS | MED | S | wrong |
| 125 | `load_texture` has no max dimension | WORKAROUND | MED | XS | live · app workaround (see Hanabi reference) |
| 126 | Nothing says how many GPU bytes are held | IMPOSSIBLE | MED | XS | live · app workaround (see Hanabi reference) |
| 135 | `wrap_text` is O(words) measures and O(words) strings | PERFORMANCE | HIGH | S | **live — top 10** · app workaround (see Hanabi reference) |
| 136 | Nothing sizes a box to its own text | PERFORMANCE | MED | M | **partial** — `with_fit_content` at 1ac6db2; bubble memo not migrated |
| 137 | The cached measure and the app's measure disagree | — | — | — | fixed at 1ac6db2 (`82145f9` measures text by advance); entry kept in place |
| 138 | ~4.6 heap allocations per widget per frame | PERFORMANCE | HIGH | M | dup→#181 |
| 145 | No frame SCOPE, so Metal autoreleases have no drain | FOOTGUN | HIGH | XS | live · app workaround (see Hanabi reference) |
| 146 | Nothing reports the size of the tree just built | WORKAROUND | MED | XS | live · app workaround (see Hanabi reference) |
| 147 | A scroll view is addressable only by DEBUG NAME | — | MED | S | live · app workaround (see Hanabi reference) |
| 155 | The first draws cost 5-8x and there is no pre-warm | PERFORMANCE | MED | S | live · no app-side workaround |
| 160 | A component is two cache misses to write four bytes | TEDIOUS | MED | S | live — the *cost* of the sweep that landed in `2393fe3` · Hanabi-owned perf finding |
| 162 | An app cannot see the widgets the LIBRARY built | TEDIOUS | MED | XS | live — dup→#171 · app workaround (see Hanabi reference) |
| 163 | A scroll view clamps against children that are not there | WORKAROUND | HIGH | XS | live; Home, digests, Settings panes restored app-side 2026-10-02 |
| 170 | `Overflow::Scroll` clips; there is no way to build less | MISSING | HIGH | M | **live — top 10** · app workaround (see Hanabi reference) |
| 171 | Identity is the SLOT, so state re-points at another row | MISSING | HIGH | M | **live — family canonical** · app workaround (see Hanabi reference) |
| 172 | Input injection needs the e2e plugin compiled in | MISSING | MED | S | live · app workaround (see Hanabi reference) |
| 181 | A `ComponentConfig` is copied three times on the way in | PERFORMANCE | HIGH | S | live · app workaround (see Hanabi reference) |
| 183 | The focusable set is a `std::set` rebuilt every frame | PERFORMANCE | MED | XS | live · app workaround (see Hanabi reference) |
| 190 | `TextMeasureCache` is keyed by a font's NAME | FOOTGUN | HIGH | XS | dup→#579 |
| 191 | `wrap_text` gives the LINES or nothing | PERFORMANCE | HIGH | S | dup→#136 |
| 210 | Fixed GPU pools; the sampler pool exhausts at 64, silently | — | — | — | fixed at 1ac6db2 (`865c4e6`); entry kept, source cites it |
| 350 | Nothing can be asked of the atlas, not even "was that measure complete" | MISSING | CRIT | XS | **live — top 10** · app workaround (see Hanabi reference) |
| 353 | A dropped glyph is not drawn either, and neither failure is reported | FOOTGUN | HIGH | XS | **live — top 10** · app workaround (see Hanabi reference) |
| 365 | Find-in-conversation normalized every loaded message every frame | PERFORMANCE | HIGH | M | app (fixed) |
| 212 | Destroying a GPU object does not free it until next frame | SURPRISING | MED | XS | live · no app-side workaround |
| 221 | `with_label` takes `const std::string&` | TEDIOUS | MED | XS | dup→#181 |
| 222 | An absolute child is still counted in its parent's flow | SHARP EDGE | MED | XS | live · app workaround (see Hanabi reference) |
| 223 | The script deadline is seconds fed by the host's `dt` (fixed timestep landed at 1ac6db2) | SHARP EDGE | MED | XS | live · #591 is the wall-clock half · app workaround (see Hanabi reference) |
| 224 | Nothing says how tall a child WOULD be | — | HIGH | M | **live — top 10** · app workaround (see Hanabi reference) |
| 230 | `mouse.pos` is NaN until the first mouse event | FOOTGUN | MED | XS | live · negative result recorded |
| 232 | A coordinate test cannot state its own precondition | TEDIOUS | MED | S | live · app workaround (see Hanabi reference) |
| 240 | Coloured runs are first-class | NOT A GAP | — | — | neg |
| 241 | `imm::mk` hashes the SOURCE LOCATION | NOT A GAP | — | — | neg |
| 255 | A feature is opted into by ENUMERATOR NAME, silently | FOOTGUN | — | — | fixed at 1ac6db2 (`7208d0c`); hanabi static_asserts its names |
| 256 | Correction to #49: `CMD+` means Ctrl, `SUPER+` is dropped | FOOTGUN | MED | XS | fixed at c1d0e0b (`be4c507`); entry kept in place |
| 257 | No action for delete-to-line-start | MISSING | MED | S | live · app workaround (see Hanabi reference) |
| 258 | `expect_input_text` cannot see a multiline field | WORKAROUND | HIGH | XS | live · app workaround (see Hanabi reference) |
| 259 | The script parser is line-based; no `\n` escape | TEDIOUS | MED | XS | live · app workaround (see Hanabi reference) |
| 260 | `text_area`'s word motion does not collapse a selection | SHARP EDGE | MED | XS | dup→#67; app workaround 2026-10-02 (caret aimed before the step) |
| 261 | `text_area` has no placeholder | MISSING | MED | XS | dup→#67 |
| 262 | `text_area` hardcodes its field background | MISSING | MED | XS | dup→#67 |
| 263 | `text_area` draws no focus ring | MISSING | MED | XS | dup→#67 |
| 264 | `default_keymap()` is not macOS-correct | FOOTGUN | HIGH | S | live · app workaround (see Hanabi reference) |
| 265 | The ring is three outlines, not one | — | HIGH | XS | **proof patch — contrast toggle** |
| 266 | The ring's offset is one number for the whole app | — | MED | S | dup→#83 |
| 267 | The ring is drawn with no reference to whether focus moves | — | MED | XS | dup→#83 |
| 275 | Nothing asks whether a widget is inside its PARENT | — | — | — | fixed at 1ac6db2 (`0c67090`); entry kept in place |
| 276 | `Dim::Percent` ignores the child's own margin | FOOTGUN | HIGH | XS | live · app workaround (see Hanabi reference) |
| 277 | The 5px label inset is hard-coded and unqueryable | — | — | — | fixed at 1ac6db2 (`cc26cbc`); entry kept in place |
| 285 | Every element-addressed input command is a CLICK | TEDIOUS | MED | S | live · app workaround (see Hanabi reference) |
| 286 | A widget cannot know its own position on the frame built | — | MED | M | live · app workaround (see Hanabi reference) |
| 287 | There IS a drag primitive, unreachable from the config | — | HIGH | XS | live · app workaround (see Hanabi reference) |
| 325 | `with_debug_name` takes a `std::string` | PERF | MED | XS | dup→#181 |
| 326 | `virtual_list` handles UNIFORM row heights only | MISSING | — | — | fixed at 1ac6db2 (`4a439b4`); see #420 for what is left |
| 327 | No draw-only element; a decorative mark costs an Entity | MISSING | HIGH | M | live |
| 305 | `text_area` re-wraps EVERY FRAME and bypasses `TextMeasureCache` | PERF | HIGH | XS | **live — patch proven; re-read at c1d0e0b: not landed, patch no longer applies** · proof patch, not shipped |
| 306 | `with_auto_grow` knows the row count and will not return it | MISSING | MED | XS | live · app workaround (see Hanabi reference) |
| 307 | `HasTextAreaState::line_index` moves no caret; a stale one is invisible | NOT A GAP | — | — | neg |
| 308 | `assert_ui` can assert geometry and text, nothing about colour | MISSING | HIGH | S | live · app workaround (see Hanabi reference) |
| 335 | Two view trees in one window is not a notion the library has | MISSING | HIGH | L | live · app workaround (see Hanabi reference) |
| 336 | Tab order cannot be scoped, so Tab walks out of a split pane | MISSING | HIGH | S | live · no app-side workaround |
| 337 | With two panes a debug name stops naming ONE widget | FOOTGUN | HIGH | S | dup→#51 |
| 338 | Two subtrees from the same call sites get disjoint identities | NOT A GAP | — | — | neg |
| 339 | `imm::divider` and `hsplit` already exist | NOT A GAP | — | — | neg |
| 340 | Styled text re-wraps and re-allocates on the RENDER path, per frame | — | — | — | fixed at 1ac6db2 (`b9844c2`); entry kept in place |
| 341 | What a second pane costs (hanabi's own accounting) | PERF | — | — | app |
| 374 | `set_window_size` tears down the render target mid-pass, aborting the process | BLOCKING | HIGH | XS | **live — top 10** · app workaround (see Hanabi reference) |
| 375 | A focused `text_input`'s border loses its top edge to the field's own clip | VISUAL | MED | S | **live — top 10** · app workaround (see Hanabi reference) |
| 380 | A custom command cannot own its timeout message | TEDIOUS | MED | XS | dup→#223 |
| 381 | The directory mode runs a suite in one process with no reset | MISSING | HIGH | S | dup→#223 |
| 405 | Trackpad and wheel arrive as the same float; one `scroll_speed` cannot serve both conventions | MISSING | HIGH | S | **live** · app workaround (see Hanabi reference) |
| 406 | `HandleScrollInput` skips the ancestor-scroll correction its sibling `HandleScrollbarDrag` applies | TEDIOUS | LOW | XS | neg (latent) |
| 407 | An injected wheel event is delivered on TWO frames, so a script cannot spell one notch | MISSING | MED | XS | **live** · app workaround (see Hanabi reference) |
| 408 | `assert_ui` cannot see a scroll offset, though `dump_ui_node` prints one | TEDIOUS | MED | XS | **live**; app-side `expect_scroll_y` 2026-10-02 |
| 409 | An OS preference read inside the per-frame widget build, 333 ns a panel a frame | PERF | LOW | S | app (fixed) |
| 410 | The only handle on a widget from outside is a linear walk of every entity | MISSING | LOW | S | **live** · Hanabi-owned perf finding |
| 420 | `virtual_list` has no RETAINED variable-height index (`height_of` landed at 1ac6db2) | MISSING / PERF | MED | M | partial · extends #326 |
| 455 | Variable-height transcript virtualization still scans every item | PERFORMANCE | MED | M | dup→#420/#224; measured |
| 456 | E2E has no clipboard assertion despite exposing clipboard reads | MISSING | MED | S | **live** · app workaround (see Hanabi reference) |
| 457 | Custom E2E commands lose quoted arguments | FOOTGUN | HIGH | S | **live** · app workaround (see Hanabi reference) |
| 458 | Icon controls have no semantic accessible name or role | MISSING | HIGH | M | dup→#112 |
| 459 | Conditional construction gives zero hidden hover entities | NOT A GAP | — | — | neg |
| 435 | Plain wrapped labels rebuild their line vectors on every draw | — | — | — | fixed at 1ac6db2 (`b9844c2`); entry kept in place |
| 436 | Styled labels independently rebuild nested wrapped runs on every draw | — | — | — | fixed at 1ac6db2 (`b9844c2`); entry kept in place |
| 437 | The renderer exposes no byte-to-rectangle layout map for find bands | MISSING | HIGH | M | dup→#51 |
| 438 | Visible rich text still reparses markdown and copies configs every frame | PERFORMANCE | — | — | app |
| 465 | Bundle identity comes from Info.plist, not the executable path | FIXED | HIGH | S | app (fixed) |
| 466 | TLS bundle retained absolute Homebrew dylib paths; self-containment costs 5,628 KB | FIXED | HIGH | S | app (fixed) |
| 467 | The linker's ad-hoc signature did not seal the assembled app/resources | FIXED | HIGH | XS | app (fixed) |
| 468 | A declared URL scheme is inert until explicit LaunchServices registration | FIXED | HIGH | S | app (fixed) |
| 469 | Notification authorization is user-controlled; the laptop reports denied | PLATFORM-GATED | — | — | platform |
| 470 | Async first-run authorization can race and drop the first event | FIXED | MED | S | app (fixed) |
| 471 | Foreground presentation and request sound are separate switches | FIXED | MED | XS | app (fixed) |
| 472 | Default CoreSpotlight cannot persist batch state or enumerate prior ids | FIXED | HIGH | M | app (fixed) |
| 473 | CoreSpotlight accepted the item; three mdquery predicates still returned 0 | PLATFORM-GATED | LOW | — | platform |
| 474 | A bundled headless executable still has the real bundle id | FIXED | CRIT | XS | app (fixed) |
| 475 | App-owned atlas already supports the real archive icon | NOT A GAP | — | — | neg |
| 476 | No atomic scroll-to-end operation for the smoothing state | MISSING | MED | XS | live · app workaround (see Hanabi reference) |
| 477 | Pane focus after a child click is application policy | NOT A GAP | — | — | neg |
| 478 | Smart-view row consistency is one app renderer | NOT A GAP | — | — | neg |
| 479 | Four-state sidebar glyph vocabulary is Hanabi policy | PERF PROOF | — | — | app |
| 480 | Foreground glyph and label can have independent colors | NOT A GAP | — | — | neg |
| 481 | Status-pill alpha needs app pre-compositing | WORKAROUND | HIGH | S | dup→#15 |
| 482 | FlexEnd already anchors an empty-state column | NOT A GAP | — | — | neg |
| 483 | Color assertions still require screenshot processes | MISSING | HIGH | S | dup→#308 |
| 484 | One draw-callback branch adds zero entities/allocations | PERF PROOF | — | — | app |
| 525 | Closed popovers still resolve and retain a UI entity | PERFORMANCE | MED | XS | live · app workaround (see Hanabi reference) |
| 526 | Synthetic right-click misses direct button polling | MISSING | MED | XS | live · app workaround (see Hanabi reference) |
| 527 | Secondary controls lack native accessibility semantics | MISSING | HIGH | M | dup→#112/#458 |
| 540 | Host can retain the last Metal frame above the framework | NOT A GAP | — | — | app fix / #27 correction |
| 541 | Metal ignores `RunConfig::target_fps` | MISSING / PERF | HIGH | S | live · app workaround (see Hanabi reference) |
| 542 | No event-triggered request-frame primitive | MISSING / PERF | CRIT | M | live · app workaround (see Hanabi reference) |
| 543 | Clear, emit, layout, input, and draw are indivisible | MISSING | HIGH | L | live · app workaround (see Hanabi reference) |
| 544 | No public non-consuming input-activity snapshot | MISSING | HIGH | S | live · app workaround (see Hanabi reference) |
| 545 | Window exposure/backing changes are hidden from the host | MISSING | HIGH | S | live · app workaround (see Hanabi reference) |
| 546 | Futures and SSE have no frame-wake contract | MISSING / PERF | CRIT | M | live · app workaround (see Hanabi reference) |
| 547 | Timers cannot publish their next visual deadline | MISSING / PERF | HIGH | M | live · app workaround (see Hanabi reference) |
| 548 | `dt` is callback time, not admitted-frame time | SHARP EDGE | HIGH | S | live · app workaround (see Hanabi reference) |
| 549 | No headless cadence harness for the production host loop | TESTING / MISSING | HIGH | M | live · app workaround (see Hanabi reference) |
| 560 | Native application menus are outside afterhours' host contract | NOT A GAP | — | — | host |
| 561 | AppKit consumes menu key equivalents before afterhours sees them | PLATFORM | HIGH | S | app workaround |
| 562 | E2E parses SUPER but never holds it | MISSING | HIGH | XS | live · app workaround (see Hanabi reference) |
| 563 | `CMD+` means Ctrl rather than Command in scripts | FOOTGUN | HIGH | XS | dup→#256 |
| 564 | Synthetic input is intentionally absent from shipping builds | NOT A GAP | — | — | security boundary |
| 565 | Text editing has no imperative native-responder command surface | MISSING | HIGH | M | live · app-owned verbs applied at the field binding as an ordered per-entity batch (e4fa44c + a169823; verified C22 b89f8888); key replay withdrawn · app workaround (see Hanabi reference) |
| 566 | Native Edit capabilities depend on magic enum names | FOOTGUN | HIGH | S | dup→#255 |
| 567 | Headless UI assertions cannot observe AppKit menus | PLATFORM | MED | — | dup→#308 |
| 568 | Modifier release state has no Super slot | MISSING | HIGH | XS | live · app workaround (see Hanabi reference) |
| 569 | Non-layered input mapping has no remapping method | TEDIOUS | MED | XS | app workaround |
| 570 | Fontstash size is not native point size | WORKAROUND | HIGH | S | app fixed |
| 571 | No installed-font catalog | MISSING | MED | S | app workaround |
| 572 | Path-only font loading cannot select collection faces | FOOTGUN | HIGH | S | app workaround |
| 573 | Font load failure is stored as an invalid handle | — | — | — | fixed at 1ac6db2 (`1586a17`); entry kept in place |
| 574 | `measure_text_internal` ignores `FontManager::active_font` | FOOTGUN | CRIT | S | app fixed |
| 575 | Advance and ink bounds are different APIs | — | — | — | fixed at 1ac6db2 (`30c6ad6` + `82145f9`); entry kept in place |
| 576 | Weighted renderer measurement already works | NOT A GAP | — | — | neg; corrects #82 |
| 577 | Loaded font IDs cannot be unloaded and cap at sixteen | FOOTGUN | HIGH | S | cap gone inside cc889090 (fonts live in a vector; the app static_assert went with it), unload still absent |
| 578 | Headless 2x zoom is not Retina rasterization | IMPOSSIBLE | HIGH | M | dup→#101 |
| 579 | Font replacement has no cache generation | FOOTGUN | CRIT | XS | dup→#190 |
| 580 | No cancellable background-job primitive | MISSING | HIGH | M | live · app workaround (see Hanabi reference) |
| 581 | No deactivate hook for conditional systems | MISSING | HIGH | S | live · app workaround (see Hanabi reference) |
| 582 | Transcript payload ownership belongs above the ECS | NOT A GAP | — | — | neg |
| 583 | Entity pool exposes its retained high-water count | NOT A GAP | — | — | neg |
| 584 | Text-measure cache is bounded and observable | DUPLICATE | — | — | dup→#340 |
| 585 | No retained-byte attribution by system/component | MISSING | MED | M | live · app workaround (see Hanabi reference) |
| 586 | No memory-pressure/cache-purge event | MISSING | MED | M | live · app workaround (see Hanabi reference) |
| 587 | No frame-safe mailbox for background completions | MISSING | HIGH | M | live · app workaround (see Hanabi reference) |
| 588 | Skeleton and stale metadata are app UI state | NOT A GAP | — | — | neg |
| 589 | No per-system CPU accounting seam | MISSING | MED | S | live · app workaround (see Hanabi reference) |
| 590 | Button variants drop per-widget text inset | FOOTGUN | HIGH | XS | app workaround |
| 591 | The e2e runner has no wall-clock wait; a worker holding real seconds cannot be awaited — and (extended d90db15) the cleanup's 30-frame lifetime overrides a handler's retries, and dispatch never waits for a retrying command | MISSING | MED | S | live (re-tested 1ac6db2; extended d90db15) · extends #223; app workaround: latch + `release_compaction`; `within=` fixed deadline pre-handler + dispatch barrier + watchdog + terminal `skip_current_script()` (3 controls) |
| 592 | Every click on a `HasClickListener` moves keyboard focus to it; no activate-without-focus | FOOTGUN | HIGH | XS | live (re-tested 1ac6db2) · app workaround (refocus) |
| 593 | `System<>`'s six overrides lack `override`; a consumer compiling the library as user code gets 18 warnings per TU | SHARP EDGE | LOW | XS | fixed at d90db15 (`f923254`, proven on pristine headers); proposal retired |
| 594 | No way to drive a LIVE window resize (AppKit's tracking loop) from the library or its e2e runner | MISSING | HIGH | S | live · app driver (`HANABI_RESIZE_DRIVE`) + gate |
| 595 | The macOS backend paints a live-resize step on the next display-link tick, so applied sizes go unpainted | SHARP EDGE | HIGH | XS | fixed upstream inside cc889090 (`window_macos.h` owns the same-step draw and the count); app copy deleted, no opt-out is #626 |
| 596 | An imm subtree built twice from one call site collides on its ids unless the caller salts `otherID` | SHARP EDGE | MEDIUM | XS | live · app workaround (salted root `mk`) |
| 597 | The Metal pointer is letterboxed against an app-owned resolution the library never refreshes; the draw path is not letterboxed | SHARP EDGE | HIGH | XS | live · app registers `CollectCurrentResolution` ahead of the UI bridge + `pointer_gate.sh` |
| 599 | `imm::popover` dismisses before its body runs on the frame focus leaves the panel, but an imm button's click reaches the body a frame after the press: a row press is lost (fc0fd04, d90db15) | SHARP EDGE | HIGH | XS | live · app acts in the click listener, not the return value |
| 598 | A Cmd chord never becomes a key event: the macOS view answers `performKeyEquivalent:` only for Tab, so an app without a main menu cannot see Command shortcuts at all | SHARP EDGE | HIGH | S | live · app workaround (see Hanabi reference) |
| 600 | `imm::popover` drops the caller's debug name: the panel is always "popover_panel" | SHARP EDGE | MED | XS | fixed upstream inside cc889090; scripts name `model_popover` now |
| 601 | The UI plugin has no notion of an external tracker owning the pointer: while a native menu (NSMenu) tracks, hot/active are last frame's and a press underneath still registers | MISSING | HIGH | M | live · app-side adapter (`surface::native_menu_frame`) |
| 602 | `core/system.h` in-class explicit specializations of `HasAllComponents<>` / `CallWithComponents<>` / `CallWithChildComponents<>` do not compile under GCC (clang extension; conforming `if constexpr` arm exists only under `_WIN32`) | PORTABILITY | MED | XS | live · no workaround admitted (Mac build against the pin) |
| 603 | `find_component_center` returns the centre of a clipped or scrolled-out target; a by-name native click cannot be trusted until the target is revealed (C16 palette capture) | TESTING / MISSING | HIGH | S | fixed upstream inside cc889090 (clickable lookups require a visible clipped centre)
| 605 | The label wrap memo's key (`wrap_memo::key_for`) hashes runs and width but not the font, so a label re-drawn at another size keeps the old line breaks and its ink overflows (C28 zoom 1.3 capture; C29 wraps inside) | UI / WRONG | MED | XS | fixed upstream at 158003b (inside the 65d5292 pin); entry kept in place |
| 606 | A wrapped label has no line-height or leading control: only `text_area` takes `with_line_height`; label rows advance by the `"Ag"` measure (batch 2 line-spacing port, c1d0e0b) | UI / MISSING | MED | S | fixed upstream at 4502f9f (inside the 65d5292 pin); entry kept in place |
| 607 | Upstream main does not compile for a Metal consumer: four unqualified `begin`/`end_shader_mode` calls in the ui plugin are ambiguous under `AFTER_HOURS_USE_METAL` (809bdd1..c1d0e0b; build30); `graphics::` breaks the none backend (build31); the `afterhours::` wrapper form is portable (60b0b92) | BUILD / WRONG | HIGH | XS | fixed upstream at 62bc429 (`::afterhours::` qualification); vendor repinned to upstream main 65d5292, local 60b0b92 dropped; entry kept in place |
| 608 | A binding cannot say "exactly these modifiers": a bare key matches under any modifiers and an explicit chord matches any superset, so Ctrl Tab also fires the bare-Tab focus ring and Cmd Opt Left also fires Cmd Left (tab-chord port, c1d0e0b) | INPUT / MISSING | MED | S | live - Tab guarded app-side (`TabChordGuard`); superset case unguarded |
| 609 | The character queue outlives the frame: characters typed at a disabled field are neither read nor dropped and land in the next live field (paged ask card port, c1d0e0b) | INPUT / FOOTGUN | MED | S | live - worked around app-side (`CharBacklogSystem` drains while a sheet owns the keyboard) |
| 610 | A scripted click cannot carry a modifier: no e2e command holds Ctrl/Shift/Alt across a click (Cmd+click artifact port, c1d0e0b) | TESTING / MISSING | LOW | S | live - worked around app-side (`hold_modifier` / `release_modifier` e2e commands) |
| 611 | A coordinate command with no coordinates aborts the whole run: empty args reach `coord_arg`, `stof` throws, no line is reported (markup drag fixture, c1d0e0b) | TESTING / FOOTGUN | MED | XS | live - worked around app-side (`HandleCoordArgsCheckCommand`, registered after the entity merge) |
| 612 | A chart needs bars, a categorical axis and dashed lines: `imm::line_chart` plots numeric x with solid lines (and copies its series every frame), and no stroke takes a dash pattern (chart fence port, iss-xxxx) | UI / MISSING | MED | M | live - worked around app-side (`chart_spec.h` + `draw_chart_plot` / `draw_dashed` from primitives) |
| 613 | Every label of 23+ characters costs two heap allocations per frame with pseudo-locale off: `apply_label` builds `pseudo_localize(label, None)` twice and `None` returns a copy (79c87ec; repin to 65d5292) | PERF / WRONG | HIGH | XS | live - no app-side workaround; Hanabi's allocation gate is KNOWINGLY RED on main since the 65d5292 push, owner OK 2026-10-10 (home20 743/670, 5 arms over) |
| 614 | A grid's column tracks are declared, never measured: `GridConfig::col_widths` takes caller `Size`s and `grid_track` hands them back, so a table cannot size a column to its widest cell (grid.h :42/:90/:140/:174 at d1d7f0e) | UI / MISSING | MED | M | live - worked around app-side (equal columns, ellipsized cells, horizontal scroll when the content estimate `md_table_ops::natural_width` exceeds the lane) |
| 615 | Upstream 2f224a87 keeps the caret on an external text replacement (`replace_text_externally`, min(cursor, size)), so a host rebind of a non-empty draft into a caret-0 field inserts the next keystroke at the start (text_area.h :138, component.h :118 at d1d7f0e) | UI / WRONG | HIGH | XS | live - worked around app-side (composer sets the caret to the end before the widget runs when the host rebound the draft) |
| 616 | `load_shader` on sokol accepts two fragment programs by file name and no user text, so a window background can't be a shader | GRAPHICS / MISSING | HIGH | M | live, re-read at cc889090 - app evaluates every scene on the CPU (0.2-23 ms a field) into a texture it rewrites in place |
| 617 | `set_shader_value` knows two uniform names; an app can't hand a shader its own uniform block | GRAPHICS / MISSING | HIGH | S | live, re-read at cc889090 - the uniform block exists app-side and stops at the CPU |
| 618 | A texture was immutable once made, with no update path for a per-frame pixel buffer | GRAPHICS / MISSING | HIGH | S | fixed at cc889090 (dynamic images, `update_texture_rgba`); Hanabi's backdrop rewrites one texture in place |
| 619 | A label's self-clip drops a whole line whose bottom falls half a pixel past its box, instead of clipping it | UI / WRONG | HIGH | XS | live - app prose sites take no vertical inset and pass their own line height |
| 620 | One window per process: one `sapp` window, one collection, one `UIContext`, so a tab can't tear off | PLATFORM / MISSING | HIGH | XL | live - the layout document keeps undrawn windows unharmed |
| 621 | The none backend's `font_has_glyph` and `is_font_loaded` answer false for every face, so headless coverage reads as nothing covered | GRAPHICS / WRONG | MED | S | live - app reads the cmap itself |
| 622 | Every label pays a heap decode in `contains_arabic`, and `build_tab_order` builds a `std::set` of the whole tree every frame | PERF / WRONG | HIGH | XS | live - no app workaround; alloc gate roughly doubled at cc889090 (home20 796 → 1480) |
| 623 | A TU declaring no backend silently becomes a raylib consumer (`config.h:77`) | BUILD / FOOTGUN | MED | XS | live - unit compiles pass `-DAFTER_HOURS_USE_NONE` |
| 624 | `under=` cannot follow quoted text, and input lookups match widgets retired in grace | TESTING / WRONG | MED | S | live - app `expect_live_input_text` |
| 625 | Ambiguity refusal runs before property checks; kind names have no assertion form | TESTING / MISSING | MED | S | live - app `assert_all_ui`/`assert_any_ui`/topmost clicks |
| 626 | Same-step live-resize drawing has no opt-out, so the resize gate cannot plant its negative control | PLATFORM / TESTING | MED | XS | live - windowed selftest needs redesigning |
| 627 | Colour emoji can't be loaded: no colour-glyph table and no RGBA glyph atlas, though scripts, collections and the replacement glyph all reach the app now | TEXT / MISSING | HIGH | M | live - one replacement per cluster, pinned; name-only headers where Hanabi knows |
| 628 | No backdrop blur in a real window: `BlurPass` exists, but the windowed frame is a swapchain and `copy_screen_to_render_texture` is unimplemented on sokol | GRAPHICS / MISSING | HIGH | M | live - sharp backdrop under a translucent ground; glass draws as a card |
| 629 | `with_soft_shadow` is 3-8 flat rectangles and `blur_radius` means total spread, so shadow tokens can't be passed through | GRAPHICS / FIDELITY | MED | M | live - two app shadow implementations that disagree |
| 630 | Clipping is a rectangle, so a card can't clip content to its own corners | GRAPHICS / MISSING | HIGH | M | live - an overlay repaints the backdrop over the corner squares |
| 631 | One circular radius for every rounded corner: no continuous corners, no per-corner radius | GRAPHICS / FIDELITY | MED | S | live - circles everywhere; a flush tab picks one radius for two corners |
| 632 | `toggle_switch` hard-codes a 52x28 track, its own grey and a white knob; a smaller box is one the track overflows | UI / MISSING | MED | S | live - oversized settings switches recoloured by child-walking, plus a hand-drawn switch |
| 633 | No filled path: splines stroke and fans fill triangles, so a concave quadratic fillet is hand-tessellated | GRAPHICS / MISSING | MED | M | live - curve maths copied per shape, outside the renderer's clip |
| 634 | `HasHitExpand` exists but no config can ask for it, so a preset can't give a 20pt button a 24pt hit box | UI / FOOTGUN | LOW | XS | live - every caller owes the component |
| 635 | Live-resize drawing presents asynchronously: nothing sets `presentsWithTransaction` and no command buffer is exposed, so the window frame and its content land in different transactions | GRAPHICS / WINDOWING | HIGH | S | live - app drives Apple's transaction sequence through a private sokol field |
| 636 | End-of-frame cleanup returns early when nothing is focused, so a press on a disabled widget keeps the pointer and every later click is a no-op | UI / WRONG | HIGH | XS | live - app runs the skipped cleanup itself at `ROOT`/`FAKE` |
| 637 | Click edges come from the button's level on rendered frames, not the backend's edges, so a tap between frames isn't a click | INPUT / WRONG | HIGH | S | live - app latch queues transitions and presents one per frame |
| 638 | Visible text knows clipping but not occlusion: no layer or occluder on an entry, so `expect_text` passes on words a popover covers | TESTING / WRONG | MED | S | live - no assertion workaround; scripts prove the covering surface closed another way |
| 639 | A scrollbar's track and thumb aren't configuration, and the geometry has one shape: full-extent track flush with the edge, thumb at the track's thickness | UI / FOOTGUN | MED | S | live - every scroll site pokes the component after building it |
| 640 | A dashed border can't follow a rounded corner or state its pattern: `BorderStyle` is solid/dotted and both render paths draw four straight runs | GRAPHICS / FIDELITY | MED | S | live - two app dash implementations, outside the renderer's clip |
| 641 | `UIComponentDebug::name()` returns a string by value, so a view into it dangles and every name lookup copies | UI / FOOTGUN | HIGH | XS | live - ASan caught the fingerprint hashing freed heap; it reads the field now |
| 642 | `gen_image_value_noise` hashes in signed arithmetic and overflows at x=6, so ordinary images abort under UBSan | GRAPHICS / WRONG | MED | XS | live - nothing here calls it; the app's own hash went unsigned |
| 643 | Profiling zones are wall clock, and the library places none of its own inside a frame, so layout and text stay one remainder | PERF / MISSING | MED | M | live - app profiler on thread CPU time |
| 644 | Neither text widget puts its caret where its glyphs are: `text_input` drops the renderer's text inset, `text_area` counts the field padding twice and drops the inset too, clicks are out by the inset, and resolved pixels go back through `pixels()` | UI / WRONG | HIGH | S | live - app places the caret and bands itself and wraps the listeners (`field_caret.h`), measured off the draw calls |
| 645 | `is_idle_waiting` doesn't recognise `wait_frames`, so a host can't tell which frames nothing will read | E2E / PERF | MED | XS | live - app derives the condition itself |
| 646 | The runner dispatches one command per frame, so a script's floor is its command count in full update passes | E2E / PERF | HIGH | M | live - none available; it's most of the UI suite's wall clock |
| 647 | No way to tear a world down in one process, so every script pays a fresh process, graphics context and font load | E2E / PERF | HIGH | M | live - one process per script, on purpose |
| 648 | The UI layer is header-only in a way that puts the whole widget set in every unit that draws anything | BUILD / PERF | HIGH | L | live - systems split up with a precompiled prelude; the backend still inlines it everywhere |
| 649 | A library default text chord doesn't claim its key, so the host's bare binding fires beside it and Cmd+Backspace eats a newline too | INPUT / FOOTGUN | HIGH | S | live - app names all four actions itself |
| 650 | `imm::default_component_size` is a namespace-scope static, so each unit owns a copy and the first writer will be ignored elsewhere | BUILD / FOOTGUN | MED | XS | live - nobody writes it; the app checks its own headers for the same shape |
| 651 | The shared floor a unit pays before its first line, priced by time-trace: 7.3 s of frontend for a file that draws nothing | BUILD / PERF | HIGH | L | live - app-maintained precompiled prelude, about 190 MB a flag set |
| 652 | A frame that overruns sokol_gl loses everything drawn after it: `end_drawing` never reads `sgl_error()`, and the batch-limit check has no caller | GRAPHICS / WRONG | CRIT | S | live - app reads the error itself and gates presented pixels |
| 653 | A label that touches its clip draws every line it holds, because the clip is only a scissor and the text loops test the label's own box | UI / PERF | CRIT | S | live - blocks past 32 lines become one label per line |
| 654 | A window zoom opens a second pass inside the first: the resize draw's guard only knows about itself, and `begin_drawing` ignores the pass flag | GRAPHICS / WRONG | CRIT | XS | live - app refuses nested draws and defers the zoom |
| 655 | The backend keeps button flags beside one pointer position, so a press during a slow frame is hit-tested where the hand ended up (extends #637) | INPUT / WRONG | HIGH | S | live - app monitor reads each event's own location |
| 656 | Nobody owns a wheel event: every scroll view under the pointer moves, the text area reads it again, and there's no chaining at a limit | INPUT / MISSING | HIGH | M | live - pointer checks at call sites; nested same-axis scrolling isn't offered |
| 657 | A pinch is a bare drained delta with no anchor, phase or window, behind an opt-in macro nobody installs | INPUT / MISSING | MED | S | live - app-side monitor shipped, CG fields measured |
| 658 | `text_area` overwrites the caller's padding, hard-codes caret and selection colours, and publishes no glyph origin or row count | UI / FOOTGUN | HIGH | S | live - app mirrors the padding arithmetic and its staleness |
| 659 | A font family is a naming convention: exact `@semibold` aliases, five steps, no nearest weight, no slant on a run | TEXT / MISSING | HIGH | M | live - app catalog, ladder and italic bases; inline code still isn't mono |
| 660 | The Option/Command split landed (#264) and the rest of Cocoa didn't, in two tables that can drift | INPUT / MISSING | MED | S | live - app writes the keymap out and reads raw keys for vertical chords |
| 661 | The overflow warning counts a margin twice, so a negative margin flags a child that fits and a positive one hides real overflow | UI / WRONG | MED | XS | live - app keeps its own containment audit |
| 662 | There's nowhere to put a native view in the tree, so a web page, video or terminal can't be a pane | PLATFORM / MISSING | HIGH | L | live - what the app can't draw goes to the browser |
| 663 | Disabled couples meaning to paint: label text darkens by half whatever the caller stated, backgrounds use another number | UI / FOOTGUN | MED | S | live - app leaves the control enabled and refuses the press |
| 664 | `segmented_control` makes equal segments in one row and paints them itself, so settings rows measure and wrap their own | UI / MISSING | MED | S | live - hand-rolled track, wrapping and keyboard stepping |
| 665 | Assertions retry to the settled state, with no marks or traces, so a one-frame jump passes | TESTING / MISSING | MED | S | live - app `mark_ui`, `trace_ui_gap`, `trace_scroll` |
| 666 | Nothing reads back what the window presented: `capture_screen_to_memory` warns, and `screenshot_presented` needs a host callback | TESTING / MISSING | HIGH | S | live - app blits the drawable between frames |
| 667 | Injected input never meets AppKit, so drags, drops, menus and the shipping cadence stay outside the harness (extends #594) | TESTING / MISSING | HIGH | M | live - CGEvent drags and a real-cadence switch in the app |
| 668 | Every texture gets a full mip chain on creation and on every update, including one that only magnifies | GRAPHICS / PERF | MED | S | live - 0.65 ms a frame of mips nobody samples |
| 669 | `draw_rectangle_rounded` takes a fraction where a radius belongs, so a capsule is 1 and a 6pt corner is inline arithmetic | GRAPHICS / FOOTGUN | LOW | XS | live - comments explaining constants |
| 670 | The canvas doesn't take the first press, so returning from another app spends a click on activation | PLATFORM / FOOTGUN | MED | XS | live - one method in a category on sokol's view |
| 671 | A script can't name the caret, the end of a selection it's on, or a byte to click in a field | TESTING / MISSING | MED | S | live - app caret probe reading draw calls |
| 672 | A blurred label is two GPU images and neither text cache bounds one frame: retired effect handles wait for the next pass, stroke handles wait forever | GRAPHICS / WRONG | CRIT | S | live - P0; app halo is a hard canvas copy and a checker bans rasterised text |
| 673 | Mixed-direction text isn't ordered: Arabic shaping reverses every word in the label, Hebrew gets nothing | TEXT / WRONG | HIGH | M | live - app orders preview sub-lines only; the transcript still takes the library's answer |
| 674 | A two-dimensional window can't decline its depth texture or third drawable, and can't size the draw buffers | GRAPHICS / PERF | HIGH | S | live - app interposes Sokol's setup calls and reallocates at frame boundaries |
| 680 | A text area gives its caller no say in a keystroke and no way to claim Tab, and `with_max_lines` caps the text where it reads like the rows on screen | INPUT / MISSING | MED | M | live - app recognises the ordinary edit and answers for it; Tab traverses before the caret comes back |
| 550–559 | Session-lifecycle audit: no new framework gaps; existing #112/#458 and #326/#420 apply | NOT A GAP | — | — | unassigned |
---

## How to keep this useful

1. **Never renumber.** Source code and commit messages cite these numbers, and
   `docs/COMMIT_AUDIT.md` L1 records eight commits already broken by a renumber
   at merge. New entries take the next free number in the range you were given.
2. **New entries go in `afterhours_gaps.md`, and add a row here.** One line in
   §6 and, if it belongs to one, a mention in its family row in §3.
3. **Read the vendored source before you file.** Two entries went wrong because
   nobody did, and nine more here were right when written and are not any more.
   A one-line `grep` in `vendor/afterhours/src/` is the whole of the diligence
   this needs.
4. **A negative result is a result.** If you go looking for a gap and find a
   capability, file that with the same care (§4). It is the cheapest thing in
   this file to write and the most expensive thing to rediscover.
