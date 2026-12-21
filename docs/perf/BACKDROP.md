# The backdrop at the display's cadence

the owner, 2026-12-20: "the shader background performance needs to be 100x
faster its very choppy like 0.5fps", and then, separately, closing the
sidebar was very bad too. Both were the frame policy, and neither was
the arithmetic the reports pointed at first.

## What was actually happening

The backdrop had no frame signal at all. Nothing in `collect_app_frame_signals`
or `collect_ui_frame_signals` mentioned it, so an animated scene rode the
2 fps idle pulse, and its texture stepped on a half-second clock
(`floor(now * 2) / 2`) behind those frames. Measured in the real windowed
loop at 1709x1050 with lava and the measured catalog -- 3,606 sessions,
long transcripts, a private HOME -- the app presented **1.90 fps** with a
508 ms median gap, installing one backdrop texture a frame. Forcing every
callback to render presented 111 fps with the texture still installing
twice a second, which is the whole defect in one pair of numbers: the
frames were never slow, and a fast frame showing a field that hasn't
moved is still a slideshow.

Compute was a second, real problem that cadence alone couldn't fix. At a
blanket 3-point texel the shipped evaluator cost about 150 ms of CPU for
one deep-current field, 97 for the flock, 46 for fogline and 30 for the
smoke, against 2.8 for lava. Lava was choppy purely because nobody woke
for it; half the other scenes couldn't have moved at the display's
cadence however the frames were scheduled.

The sidebar fold had the same shape in miniature. The toggle flips the
state inside the sidebar's system, which runs after the layout system, so
on the next callback the tween was still at 1 and the only signal --
the tween's own progress -- said nothing was due. A fold at idle sat
still for **501 ms**, jumped to 56% of the tween in its first frame
(dt is capped at a tenth of a second), and finished in five frames. The
other suspects were innocent: the field doesn't regenerate for a fold,
because the window doesn't move and the texture installed twice a second
throughout; the settings write inside the flip cost 1.5-2.0 ms of CPU at
this catalog's scale; and the transcript's rewrap frames cost about
2.5 ms, which the natural-width and fit-interval rules already paid for.

## The fix

There is no custom-shader path through afterhours to do this on the GPU.
#616 and #617 were re-read at cc889090 and nothing has moved, so the
honest version is the one those gaps named: a low-resolution field on
worker threads, bilinear-upscaled, with the texture rewritten in place
now that updates exist (#618).

- **A signal of its own.** `FrameSignals::backdrop` gets the active
  cadence while the window is visible and the app is active.
  `backdrop_activity.h` is the one answer the policy and the shell both
  read, because the two disagreeing is the defect. Reduced motion, a
  hidden window, an inactive app and a pinned headless clock all hold the
  field still, and a still backdrop costs what it always did: Off still
  presents the 2 fps idle pulse at 13 ms of main-thread CPU a second.
- **A texel size per scene.** Lava, glow, aurora and the gradient take
  12-point texels, tidal and silk 8, smoke, northlight and fogline 6,
  and the scenes with a few-point features keep the 3 they always had.
  Captures of every scene at four sizes picked the table; at 8 points the
  flock's birds are orange dots and the beach's palm breaks into dashes.
- **An evaluator that only does pixel work per pixel.** `prepare()` files
  each scene's frame constants once and its x-only terms once a column,
  the lattice hash is the smoke's integer hash rather than a sine, and
  exponentials stop at e^-12. The procedural patterns landed in
  different places when the hash changed -- clouds, stars and dots moved
  -- and nothing else about the maths changed.
- **Workers, newest request winning.** Four persistent threads render
  rows in parallel. A request that arrives mid-field replaces whatever
  was waiting, so a machine that can't keep up loses backdrop frames and
  never UI frames, and a field that lands for a preset or theme the
  window has left is dropped rather than shown.
- **One texture, rewritten.** `update_texture_rgba` keeps the ids, so
  nothing cycles the image or sampler pools at the display's cadence.
  The upload costs 0.10 ms of frame CPU for lava and 0.65 for the flock,
  most of it the mip chain the API rebuilds for a field that never
  minifies.
- **A fold counts before it starts**, from the disagreement between the
  two flags, in both directions.
- **The active interval has headroom.** It was exactly two 120 Hz display
  periods, so ordinary callback jitter pushed about half the frames to
  the third callback: 46 presented fps with a 25 ms median gap. That
  ceiling sat over scrolling and folds too, not just the backdrop.

A live window resize still pauses the field and stretches the existing
texture until the size settles, for the reason RESIZE.md measured. A
sidebar fold doesn't move the window, so the field keeps moving through
one.

## Numbers

the shared Mac, load averages between 20 and 160 across these runs, which is
why the field costs are minima of thread-CPU readings and the presented
counts are what they are. The fixture is the click sweep's: 1709x1050,
3,606 sessions, ten pins, eight saved views, long transcripts, text scale
0.9. Presented means the drawable's presented handler fired
(`HANABI_IDLE_DIAG_SECS`, which borrows the resize driver's probe), not
that the app rendered a frame and hoped.

| | before | after |
|---|---:|---:|
| lava presented, 10 s | 1.90 fps, gap p50 508 ms | 59.0-60.1 fps, gap p50 16.7 ms |
| lava texture installs | 19 in 10 s | 588 in 10 s, one a frame |
| lava frame CPU, mean | about 2.7 ms forced | 2.0-2.3 ms |
| every other scene presented, 6 s | 2.0 fps | 59.3-60.3 fps, texture a frame |
| fold, first frame | 501 ms, already 56% in | 19 ms, 9% in |
| fold, frames and total | 5 frames, 592 ms | 11 frames, 184 ms |
| expand, first frame | 511 ms, 56% in | 26 ms, 9% in |
| Off, presented | 2.0 fps | 2.0 fps |

One flock run read 29 fps and one aurora run 55, both with a 16.7 ms
median gap and a half-second maximum: another lane's window took focus
and the backdrop correctly stopped. Reruns read 60.

Field CPU on one thread, before at a blanket 3-point texel and after at
each scene's own. The pool renders on four threads, so wall time is
roughly a quarter of the second column.

| scene | texel | before | after |
|---|---:|---:|---:|
| smoke | 6pt | 30.2 ms | 10.4 ms |
| gradient | 12pt | 2.3 | 0.2 |
| glow | 12pt | 2.0 | 0.2 |
| aurora | 12pt | 4.5 | 0.4 |
| lava | 12pt | 2.8 | 0.2 |
| embers | 3pt | 6.1 | 6.0 |
| flock | 3pt | 96.6 | 22.9 |
| beach | 3pt | 42.2 | 14.3 |
| orbit | 3pt | 18.2 | 6.6 |
| northlight | 6pt | 29.6 | 3.4 |
| deep-current | 3pt | 149.6 | 17.5 |
| fogline | 6pt | 46.0 | 4.9 |
| tidal-reef | 8pt | 22.8 | 2.5 |
| silk-loom | 8pt | 23.5 | 2.0 |
| test-card | 3pt | 2.1 | 2.3 |

## What it costs, honestly

An animated backdrop now keeps the whole immediate-mode UI redrawing at
60 fps, because there are no layers to composite a moving field under.
The main thread reads about 140-190 ms of CPU a second at this catalog's
scale, against 13 with the backdrop off, and the worker pool adds the
field's own cost sixty times a second -- nothing for lava, about
0.6 of a core for the smoke and well over a core for the flock. That's
the price of the missing shader API, and #616 now carries it as a
measured number rather than a missing feature. It only runs while the
window is visible and the app is active, and reduced motion turns it off
entirely.

The still image didn't get worse. Before-and-after captures of all
fifteen scenes at 1709x1050, looked at side by side: lava, smoke and the
soft scenes are indistinguishable in the app under the veil, the detailed
scenes kept their birds, palm, stars and dots, and the procedural
patterns moved to new places when the hash changed. The screenshot
baselines weren't touched here -- they were already flat pre-theme images
and the fast subset was red at about 100% differing before this work.

## Gates

`test_background_budget` (in `zig build unit`) holds every animated
scene to a field ceiling at 1709x1050, pins the detailed scenes to their
3-point texel so a future speed pass can't buy its numbers with the
birds, proves the pool makes the picture one thread makes, and proves a
burst of sixty requests collapses to the newest field. The shipped
evaluator fails the ceiling by a lot on six scenes.

`test_frame_activity` drives the backdrop cadence, both folds and the
jittered 120 Hz callback stream in counts, each with the shipped signal
as the control beside it. The windowed numbers aren't gated: presented
fps on a shared box measures the box, and the diagnostics that produced
them (`HANABI_IDLE_DIAG_SECS`, `HANABI_IDLE_DIAG_TOGGLE_AT`) are how
anyone re-measures them.

## The lamp moved to the GPU, 2026-12-21

the owner said the lava looked very low resolution, and he was right in a
way the numbers above didn't catch. Linear filtering was on -- the
backend's sampler hardcodes it, and a scanline through a rim ramps
rather than stepping in plateaus -- but the lamp's texel had only come
down to six points, which is twelve backing pixels on a Retina panel.
A blob's rim spans ten to twenty points. Two or three bilinear samples
across a rim draw a polygon with soft corners, and the crop proved it.

Afterhours still won't take shader text or a uniform block (#616,
#617). Hanabi owns the sokol translation unit and every frame loop,
though, so `src/sokol_impl.mm` now runs an offscreen sokol pass before
the UI's pass opens and evaluates the lamp once per backing pixel. The
direct draw inside a callback isn't available: sokol_gl uploads its
vertices once a frame, so flushing it mid-frame strands everything
recorded after. Rendering ahead of the frame into a texture keeps the
draw order, the corner patches and the per-palette surfaces intact,
and the CPU field stays as the fallback and the arithmetic the shader
is held to. The blobs are still prepared on the CPU, because the lamp's
hash is a sine of a large argument and a GPU that re-derived them would
land them somewhere else.

What this buys beyond the picture is the workers: a lava window no
longer evaluates a field on four threads and rebuilds a mip chain on
the frame thread sixty times a second. The other scenes still do, and
#616's measured core is still theirs.

## The backdrop stops costing a core, 2026-12-21

The honest cost above turned out to be the whole story for an idle window.
Measured frontmost and untouched, default smoke, a 24-session HTTP catalog:
32 seconds of CPU in 35 seconds, about 910 ms a second, against roughly 1%
inactive. The doc's own numbers account for it without a new suspect. A smoke
field is about 10.4 ms of worker CPU at 1709x1050 and the shell asked for one
on every frame the clock had moved, so the workers alone were about 620 ms a
second; the full immediate-mode rebuild that a moving field forces was
140-190 ms a second of main thread at a much larger catalog, and the texture
upload, AppKit and the 120 Hz callbacks make up most of the rest. I didn't
re-run `HANABI_IDLE_DIAG_SECS` in a real window for this -- the laptop was at a load
average over 30 with other lanes building, and a window would have measured
the box and stolen somebody's focus -- but the budget test's field readings
on that loaded box came back dearer than the table above, not cheaper, so
620 isn't an overestimate of the workers' share. The idle gates couldn't see
any of it and still can't: a headless run's clock is pinned, so
`backdrop_moving()` is false there by design and the gates measure a window
whose backdrop never moves.

### Fifteen fields a second, from the scenes' own arithmetic

the owner's complaint was a 0.5 fps slideshow, and fixing it didn't require 60.
Nothing in any scene moves fast, because they're wallpapers:

| fastest thing in the scene | points/s | texel | step at 15/s |
|---|---:|---:|---:|
| flock birds, crossing (wing tips peak higher) | 42 | 3pt | 2.8pt |
| smoke glow centres, 180pt of falloff around them | 33 | 6pt | 2.2pt |
| orbit satellites | 33 | 3pt | 2.2pt |
| embers rising | 25 | 3pt | 1.7pt |
| lava blobs (on the GPU) | 23 | backing px | 1.5pt |
| aurora drift, test card | 17, 16 | 12pt, 3pt | 1.1pt |
| beach walkers, deep-current dots | 13, 9 | 3pt | 0.9pt |
| tidal crests, silk, northlight, fogline | 8 down to 3 | 6-8pt | 0.5pt |

At fifteen fields a second no body moves more than one of its own texels a
field, and bilinear filtering has already blurred anything smaller than a
texel, so 60 was buying steps of a quarter of a texel that the texture
can't show. The one periodic motion, a bird's 1.1 Hz wing flap, gets thirteen
samples a period; its wing tip is the only thing that peaks a little over a
texel a field. Fifteen also divides both displays -- eight 120 Hz callbacks,
four at 60 Hz -- and `kBackdropIntervalUs` keeps the same headroom under that
as Active does, because an interval of exactly eight callbacks would
alternate 67 and 75 ms, which is the judder a slow cadence can least afford.

Three pieces, because the cadence alone only bounds the frames the backdrop
asks for itself:

- **`FrameCadence::Backdrop`.** A backdrop on its own gets 15 fps, above
  Periodic so a caret beside it isn't later than on a still window, and below
  everything real. Scrolling, streaming, folds and drags still get Active.
- **The field keeps its own rate in the shell** (`backdrop_field_due`, 60 ms).
  Without this a scroll or a streaming turn would hand the workers their sixty
  CPU fields a second back for exactly as long as the reader is doing
  something. A first texture, an identity change and a headless run bypass it,
  since those are a picture that's wrong rather than late. The lamp's GPU pass
  isn't capped at all: it still advances on every frame the window draws,
  because a fragment shader isn't the core this was burning.
- **Ninety seconds without input anywhere stops it.** `backdrop_moving()` now
  reads the HID clock through `os_reader_idle`, cached with the AppKit answers
  it already had, so the policy and the shell can't disagree about the pause
  either. The transcript warmer's 30 seconds is a pause in typing; ninety
  without a key, a scroll or a pointer move in any app is reading something
  long or being away from the desk. The field freezes where it stands, the
  window falls back to the 2 fps pulse, and the next input resumes it -- to
  the shared wall clock, so the scene does jump to where the clock got to,
  the way waking a display into an animated wallpaper looks. The process gets
  the threshold before the HID clock counts, or a diagnostic launched from a
  script on a machine nobody has sat at would measure a still backdrop and
  call it fast.

A themed window still pays a field per palette in use, so the worker numbers
below are per palette. That multiplier didn't change; what it multiplies did.

### What to expect

From the table above rather than from a window, for the reasons given:

| | before | now |
|---|---:|---:|
| smoke, frontmost idle, recently touched | about 910 ms/s measured | about 230 ms/s -- 156 workers, the rest main thread and callbacks |
| smoke, untouched for 90 s | about 910 ms/s | the 2 fps pulse, roughly 1-2% |
| flock, recently touched | well over a core | about 390 ms/s |
| scrolling or streaming, any scene | 60 frames, 60 fields | 60 frames, 15 fields |
| Off, reduced motion, hidden, inactive | 2 fps | 2 fps, unchanged |

The gates now multiply the two factors that used to be checked separately.
`test_background_budget` runs ten seconds of 120 Hz callbacks through the real
policy and asks the shell's field rate on every admitted frame -- 151 frames
and 151 fields moving, 601 and 151 while scrolling, 20 still -- then holds the
dearest scene under half a core of worker CPU per palette at that measured
rate. The shipped cadence reads about 600 fields there and fails by a lot.
`test_frame_activity` pins the pacing on both displays and under jitter, the
field count under Active and under input on every callback, and the two
shipped defects as controls beside them. `check_frame_signal_merge.py` covers
the producers the unit tests can't link, including the shell actually asking
`backdrop_field_due`.

One neighbouring hole closed with it, because a still backdrop is now a state
a frontmost window reaches on its own. A pending click wasn't a frame signal:
`HandleClicks` runs after layout and sets `HasClickListener.down`, the
UI-building systems read it on the next rendered frame, and with the backdrop
off, occluded or reduced that frame could wait out the 500 ms idle pulse.
`pending_click` is an immediate wake now -- it's an edge, since `HandleClicks`
clears `down` on every entity it visits, so it buys exactly the one frame that
consumes it. A drag listener is the same shape with different semantics, a
level for as long as the button is held, so it goes in `dragging` and gets
Active rather than a frame on every callback for a hand that's holding still.

## The smoke moved to the GPU, 2026-12-21

Fifteen fields a second was the right cadence and the wrong processor.
QA measured a frontmost idle window still burning about 60% of a core,
and a real window on the laptop agreed: the default smoke at 1400x900, mock
catalog, twelve measured seconds after warmup, read about 57% in `ps`
while `HANABI_IDLE_DIAG_SECS` reported the main thread at a few percent.
The diagnostic couldn't see the problem it was asked about, because
`cpu_nanos()` is `CLOCK_THREAD_CPUTIME_ID` and the smoke was made by
four workers. It reports `process_cpu_ms_per_sec` now, beside the
thread number rather than instead of it.

The smoke is a fragment shader in the lamp's pass. The body is
`smoke::field` term for term in floats, the turn arrives in the uniform
block in doubles' precision, and the target keeps the CPU field's own
texel grid instead of the backing size. That last choice is deliberate:
the lamp moved because its picture was too coarse, and this one moved
because of the core, so changing the resolution would have been a
second change nobody asked for. A headless capture against
`HANABI_SMOKE_GPU=0` differs by at most five least-significant bits in
any channel, with a mean absolute difference of 0.006 -- floats where
the CPU had doubles, and nothing a person can see. The smoke also keeps
its field rate while a scroll holds Active, because sixty passes a
second for a quarter of a texel isn't worth buying on any processor.

Same window, same binary, the control being `HANABI_SMOKE_GPU=0`, with
other lanes building on the box throughout (which is why the main
thread reads high in both arms):

| | CPU workers | GPU pass |
|---|---:|---:|
| process CPU | 512 ms/s | 64 ms/s |
| main thread | 48 ms/s | 47 ms/s |
| presented | 15.00 fps | 14.92 fps |
| async fields in 12 s | 179 | 0 |

The other CPU scenes haven't moved. The flock is now the dearest field
the pool makes, at about 10 ms a field on this box, so a flock window
at rest still costs real worker CPU; it isn't the default, and it
should get the same treatment when somebody measures it the way QA
measured this one. `the_smoke_is_a_fragment_shader.e2e` gates the pass
-- it fails under `HANABI_SMOKE_GPU=0`, since no smoke pass ever runs --
and the budget test still holds the CPU evaluator, which stays as the
fallback and the arithmetic the shader is held to.
