# Graphics: what the ledger actually held

The catalog rounds left one number standing. Phys footprint was 566 MB
on the measured layout and the graphics ledger was 314 MB of it, with
`docs/perf/RAM.md` already showing that a program which draws one
triangle pays most of a driver floor like that. Nobody could say which
part was ours, because `currentAllocatedSize` answers "graphics" and
nothing else. The census in `src/sokol_impl.mm` can: it reads Metal's
own `allocatedSize` for every Sokol buffer and image, the uniform
rings, the window's depth texture and the layer's drawables, and the
idle diagnostic prints it beside the totals.

## The census, before

A 1710x1074 window on a Retina panel, 3420x2148 backing, smoke moving
over four panes. The device held 155.5 MB:

| | MB |
| --- | ---: |
| three drawables | about 89 |
| depth-stencil texture | 38.6 |
| Sokol vertex buffer, two slots | 14.7 |
| uniform rings | 8.4 |
| every texture the app owns | 3.4 |
| the rest of the driver | about 1 |

The textures were the surprise, in the good direction. The font atlas
is 1024x1024 in two slots, the icon atlas small, and three smoke
palettes a few hundred kilobytes each; there was no atlas or render
target worth chasing in the steady window. What stood there instead
was defaults. MTKView makes a Depth32Float_Stencil8 texture the size
of the drawable for an interface whose pipelines all test depth with
ALWAYS, CAMetalLayer keeps three drawables although Sokol admits two
frames in flight, and the library fixes the immediate-mode buffers at
262,144 vertices and 65,536 commands with an 18 MB CPU copy beside
them. None of that has a run config field (`afterhours_gaps.md` #674,
and #652 for the buffers), so Hanabi's Sokol translation unit takes
the three setup calls first and gives them its own numbers. Vendor
doesn't change.

## What changed

The window declines its depth texture. Draw order and scissors do the
work in this interface, and the headless render targets keep their
own depth because that context names its format itself, so only the
swapchain and the default context lose it, together.

The layer keeps two drawables, and borrows the third for a live
resize. That split came from measuring it rather than from taste: with
two throughout, the resize gate painted 182 of 362 applied sizes and
its presented drawables lagged the window by 5 points, because the
synchronous draws outside the display link waited on a drawable the
compositor still held. Raising the count before the first synchronous
draw and lowering it on the first ordinary frame matched the
three-drawable gate, and the device total shows the spare released
within seconds of the drag ending.

The draw buffers follow the window. A smaller constant would have
been the wrong cut, and the fixture proved it before anything shipped:
the densest measured layout draws 105,651 vertices and 3,058 commands
at 1710x1074, which Sokol's own offscreen default of 65,536 vertices
already overran in every headless capture of it. At 1890x3360 the same
layout draws 145,003 vertices and 8,640 commands, and at 3008x1692 it
draws 169,679 and 5,640. Text columns cap their width, so a tall
display runs out of commands first. `src/util/draw_budget.h` therefore
holds a floor of 163,840 vertices and 8,192 commands plus an area
rate, `metal_ensure_draw_buffers` reallocates at a frame boundary
before the backdrop passes, and a frame that overruns anyway grows
the buffers by half for the next one. Uniform rings a resize retires
stay alive past the frames in flight, because Sokol's command buffers
don't retain their references.

Two textures that only appear after a gesture went the same way. The
pane-zoom snapshot stood until the next zoom, uploaded dynamic, which
is two slots of a whole Retina window plus a mip chain -- about 78 MB
after a single pinch, for the rest of the process. It's immutable now
and released when the transition ends. A lava palette's target is the
window's backing size, about 29 MB a palette with twelve allowed, and
nothing let one go while its entry stood; a large target nobody has
drawn for ten seconds goes now, while the small texel grids stay.

## Measured live

The same layout as the catalog rounds, 60 seconds of warmup and 20
measured, three runs a side in one sitting. The before arm is the same
binary with the planted controls restoring the library's buffers, the
depth texture and three drawables, because the live catalog had moved
since the morning readings and comparing across the day would have
credited this change with whatever the backfill happened to be doing.

| | before | after |
| --- | ---: | ---: |
| phys footprint | 691-762 MB | 618-630 MB |
| graphics ledger | 310-314 MB | 263-267 MB |
| device allocated | 155.5 MB | 78.5 MB |
| live heap | 112.1-112.4 MB | 98.8-100.5 MB |
| mean frame | 7.0-7.9 ms | 7.1-8.0 ms |
| process CPU | 280-290 ms/s | 262-283 ms/s |
| panels | 4 panes, 2 groups, 4 visible | the same |

The device and heap columns are the exact part: 77 MB off the device
and about 12 MB of CPU buffers, every run. Phys moves by roughly
70 MB once the first baseline run's transient is set aside, and it
doesn't move by the full sum, because some of these pages were shared
or already counted where the system charges them. Internal pages were
far above the morning's in both arms, with the heap where it had been,
so something about the live state that evening -- backfill transients
are the obvious suspect -- sits in both readings and in neither
change. CPU didn't move outside the noise, which is the expected
answer: smoke still redraws the whole immediate-mode interface, and
these buffers were memory, not work.

What's left in the ledger is mostly the floor `RAM.md` measured, plus
two drawables the window genuinely needs and about 18 MB of buffers
and textures. The census stays in the diagnostic so the next person
doesn't have to guess which part is ours.

## Gates

The windowed smoke gate reads the census after eight real resizes and
fails on a depth texture, a spare drawable the layer didn't give back,
or buffers that aren't the sizes Hanabi asked for; its tall scroll
still fails on any overrun frame. A headless script resizes to
1890x3360 and back, asserting the context's real caps at each size,
and `test_gpu_mem` pins the area policy against the measured frames.
