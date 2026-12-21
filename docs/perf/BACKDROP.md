# The backdrop at the display's cadence

Gabe, 2026-12-20: "the shader background performance needs to be 100x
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

Boulder, load averages between 20 and 160 across these runs, which is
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

Gabe said the lava looked very low resolution, and he was right in a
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
