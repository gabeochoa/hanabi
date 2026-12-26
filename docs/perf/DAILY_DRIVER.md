# The app a person actually ran

Every gate in this directory measured `-O2`, and `make run` launched `-O0`.
That's the whole story of the slow app, and it's worth saying plainly before
the numbers: the frames were fine, and nobody was being served them.

The dev default came from `BUILD_SPEED.md`, where it was a reasonable trade
stated in the open. Launching Hanabi to look at an edit shouldn't pay the
optimizer. What that reasoning missed is that `make run`, `make live` and
`make muse` are also how a person uses Hanabi all day, against a real catalog
and real chats. At `-O0` an ordinary frame missed a 120 Hz budget outright, so
scrolling, typing and streaming all stuttered in an app whose measured frame
sat near a millisecond and a half.

## What a frame costs now

`scripts/common_jobs_bench.py`, thread CPU, the same fixtures on both sides:
3,606 sessions for the clicks, 2,000 sessions and a 500-turn transcript for
the soaks, and repeated launches. The machine was shared throughout, which is
why these are thread-CPU numbers rather than wall clock.

| Job | Before (`make run`, `-O0`) | After |
|---|---:|---:|
| Sidebar hover, pointer sweeping rows, p95 frame | 11.9 ms | 1.5 ms |
| Transcript scroll, p95 frame | 13.66 ms | 1.72 ms |
| Sidebar scroll, p95 frame | 16.82 ms | 1.49 ms |
| Split scroll, p95 frame | 16.32 ms | 2.01 ms |
| Resize, p95 frame | 12.17 ms | 1.52 ms |
| Typing, short draft, p95 | 13.10 ms | 1.49 ms |
| Typing, long draft, p95 | 14.05 ms | 1.71 ms |
| Streaming tokens, p95 | 17.66 ms | 1.78 ms |
| Chat switch, cold and long, worst step | 18.01 ms | 2.38 ms |
| Chat switch, warm, worst step | 14.14 ms | 1.71 ms |
| Sidebar row open, worst step | 13.42 ms | 1.56 ms |
| Palette open, cold | 34.84 ms | 3.26 ms |
| Broad search keystroke | 33.88 ms | 2.84 ms |
| First frame, big fixture | 318 ms | 68 ms |
| First frame, small | 143 ms | 42 ms |
| Idle thread CPU | 13.30 ms/s | 1.22 ms/s |
| Binary | 63 MB | 26 MB |

The hover is worth its own paragraph, because it's the symptom a person
reported: moving the mouse down the sidebar, the highlight didn't keep up.
Frame admission wasn't the defect. Mouse motion is an immediate wake, so it
never waits for a cadence, and the bench scene that sweeps the pointer across
rows a frame at a time put that frame at 11.9 ms p95 before and 1.5 ms after,
at 3,606 sessions with a long transcript open. Before, the CPU alone missed
an 8.3 ms ProMotion callback before vsync had any say, so the highlight
landed a callback or two late every time. There's no catalog, layout or text
work peculiar to a hover hiding in there either: the carve is cached, and the
zones say the frame is the ordinary immediate-mode rebuild.

One real lag did sit beside it. The row's wash is baked into its base fill
from last frame's hot, so the star can't flash the row, and on its own that
left the row the pointer had just left lit for one more frame. The wash now
also asks whether the pointer still stands in the rect. I checked the ink as
well as the clock: one frame after a move, the sidebar differs from the
unhovered picture by 5,717 pixels in exactly the row under the pointer, and
that's the same 5,717 the settled picture has.

Frames got eight to eleven times cheaper, not a hundred. A hundred is what
the jobs below gave back, because those weren't frames at all. They were
whole transcripts being parsed to learn a title.

## The chat store

`tools/bench_chat_providers.cpp` builds twenty-three chats at about 8.8 MB —
one thousand-message main chat and twenty-two of two hundred — and runs the
jobs the app really runs.

| Job | Before | After |
|---|---:|---:|
| Catalog read, again (a poll, a snapshot) | 384.9 ms | 0.10 ms |
| Model picker, one frame of it standing open | 70.1 ms | 0.003 ms |
| New Chat, on the frame thread | 383.2 ms | 0.64 ms |
| Open the thousand-message chat | 72.8 ms | 4.3 ms |
| Catalog, first read | 384.6 ms | 25 ms |
| Local change check | — | 0.11 ms |

Three defects sat under those numbers, and they'd have been felt at any
optimisation level. The catalog read and parsed every transcript whole on
every poll and every catalog snapshot, then kept a title and a preview. The
model picker re-read the open chat's whole file on every frame it stood open,
to learn one model name. Minting a chat name parsed the store to learn names
that were sitting in the filenames, and it did that on the frame thread.

A row is parsed once per version of its file now, keyed by size and write
time, and the cache keeps the row rather than the conversation. Validation
didn't loosen: the first sight of each version takes the full read's rules,
and a refusal is cached beside its stamp so a corrupt megabyte isn't
re-parsed forever. Hanabi's own writes record the stamp they landed with.

## Launching Muse

`make muse` couldn't show a window until Muse's machine had woken, answered
every history page for the main chat and every side chat, and merged them.
The wait had a three-minute deadline on it, and a bridge that was already
running got a two-minute one. All of it stood in front of chats that were
already on this Mac.

The bridge opens its loopback server first now and imports behind it, so
`/health` means Hanabi can talk to it. Spawning it to healthy measured 282 to
367 ms, which is mostly Python starting. `/refresh` answers when an import
has started rather than when it finishes, and the fetch half of a sync no
longer holds a chat's turn lock, so a send during an import doesn't queue
behind every history page. Only the merge waits for the turn, because merging
over a reply Hanabi is streaming would take the reader's words back out of
the file. An import that found nothing new writes nothing.

None of that helps if the app doesn't notice. The catalog feed speaks only
for the primary backend, and behind a live feed the poll that would have
caught an import stands ten minutes out, so the loader stats the store once a
second — 0.11 ms over twenty-three chats, reading no transcript. A moved chat
asks for one catalog read, and a moved chat somebody has on screen takes the
ordinary live-refetch path, preview tabs included. The chat providers proof
plays the bridge itself: it waits until the old main chat is open, writes a
longer one and a chat that wasn't there, and requires both to appear without
a relaunch.

`make run` and `make muse` also stopped spending about half a second on
`zig build --help` to prove a name the makefile spells still exists. Zig still
does its own no-op check, about 1.2 seconds on this Mac, and I didn't replace
that with a timestamp guess. A launch that's occasionally stale is worse than
one that's a second slower, and it's much harder to forgive.

## What this costs

Touching a UI unit and typing `make run` pays the optimizer for that unit.
That's tens of seconds where the dev loop is a few, and there's no version of
this where both defaults win. `make run-dev` is that loop said out loud, and
`zig build dev` and `dev-uitest` didn't move. A launch with nothing edited
costs the same no-op either way. A pull pays for the units it moved, once.

The gates didn't need a second lock. They already read the mode stamped into
the binary and refuse anything that isn't `-O2`, and the dev app still lands
in `output/dev/`. An explicit `OPT=0` still installs an unoptimised app where
somebody asked for a debugger build, and the gates still say so.

I didn't reach for `-O3`, LTO or `NDEBUG`. The baselines were captured against
`-O2`, the mode checker means exactly `-O2` by "optimized", and none of those
three was where the time was. What's left in a frame is the immediate-mode
rebuild itself, which `COMMON_JOBS.md` already describes honestly: about
three quarters of a scroll frame is library layout and rendering, and halving
it means changing that model rather than tuning this one.
