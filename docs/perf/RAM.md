# RAM at the measured window

The app's heap fell from 382.3 MiB to about 75 MiB at the measured shape,
and search coverage went from 1,381 conversations to all 3,592 while it
did. Phys footprint fell less, from 673.8 to about 360 MiB, because most
of what remains isn't the app's: the Metal driver charges any process
that draws once about 270 MiB of graphics ledger on this Mac. A twenty
line program that clears one texture and draws one triangle reads
245 MiB phys, 236 of it graphics, with 8 MiB actually allocated on the
device. Read the heap and the accounted columns for the app, and phys
for what the system charges it.

## The fixture

`scripts/ram_gate.py` reuses the interactive soak's measured shape
rather than inventing a second one: 3,606 sessions plus 731 children,
3,592 search digests totalling about 246 MB on disk, and the reference's
nested layout at 1710x1074, a row split with a selected Multiplex whose
cells carry four and five tabs, twenty panels in the tree and fifty in
the closed stack. The backdrop is lava. The three transcripts the layout
shows are long ones, and the script loads their older messages the way
scrolling to the top does, so the panes hold 4,332 messages rather than
the forty-row windows a launch lands on. Then it waits for the index to
drain its queue and runs a broad content search, because an index nobody
has queried hasn't paid for its snippets.

It's headless on purpose. The offscreen target is the window's size and
the lava field, catalog, transcripts and index are the app's own. A real
window would add the window server's drawables, which aren't this app's
to cut and would make the ceiling depend on the display. `/usr/bin/vmmap`
didn't answer on this Mac, for this process or for a `sleep`, so the
harness walks its own VM regions through the same Mach call and prints
dirty plus swapped pages by region kind.

## Before and after

| | before | after | ceiling |
| --- | ---: | ---: | ---: |
| phys footprint | 673.8 MiB | 360 MiB | 395 |
| RSS | 431.9 | 120 | 150 |
| live heap | 382.3 | 75 | 88 |
| GPU device allocated | 53.5 | 47.3 | 56 |
| search, accounted | 256.0 | 26.1 | 32 |
| search coverage | 1,381 conversations | 3,592 | at least 3,500 |
| catalog rows | 2.1 | 1.9 | 3 |
| child catalog | 0.5 | 0.5 | — |
| visible transcripts | 2.6 | 2.5 | 4 |
| transcript cache | 2.1 | 0.04 | 1 |
| mock seed, RSS delta | 120.0 | about 17 | — |
| live malloc blocks | 2,579,971 | about 98,000 | — |
| VM dirty, malloc | 390.8 | 86 | — |
| VM dirty, IOAccelerator | 27.8 | 21.6 | — |

Catalog, transcripts and cache are accounted bytes: capacity times the
struct, plus string storage past the small-string buffer. The search
number charges the dictionary, the postings and whatever lines stayed
resident. Allocator rounding, the UI tree, text memos, settings and the
graphics library's CPU buffers live in the gap between those columns and
the heap, which is why the gate prints both.

That's 5.1x on heap and about 10x on search. It isn't 10x on phys, and
no app change can make it so while the driver floor stands: subtracting
the roughly 270 MiB floor from both readings gives about 404 MiB before
and 90 after.

## What held the memory

Search was most of it, and it was holding the wrong half. A digest sits
on disk in exactly the tagged form a snippet needs, yet the index kept a
second copy of every retained line in RAM beside a hash set of token
strings a conversation, so "the" had a string and a hash node in
thousands of docs. The accounted 256 MiB ceiling kept that from running
away by admitting only about a third of the catalog, which meant the app
paid the memory and didn't get the coverage.

What stays resident now is the part a query walks for every row: one
shared token dictionary, an arena of word bytes with an open-addressing
table, and a sorted run of 32-bit token ids a conversation. Two bits of
each posting say whether the word stood at a word start and ended
cleanly, which lets a one-word query rank from the postings alone.
That detail matters more than it sounds. The first spilled version read
thousands of digests to rank a broad query and sidebar collect went from
5.6 ms to 626 ms; with the flags and a prefix view of the vocabulary
it's 5.7 ms at full coverage. Multi-word phrases stream the digest and
stop at the line that answers, and snippets bring a few conversations'
lines back into a small cache. Previews and transcripts a pane already
holds stay resident, because they're small and the mock has no disk copy
to spill to.

The mock was the second holder, and it's worth being plain about what
that means. Its seed built every synthetic transcript up front, about
120 MiB of RSS at this catalog, so every RAM measurement of the app was
partly a measurement of its fixture. A real backend never sends inactive
transcripts. The turns are deterministic from the row's index, so the
mock now builds a transcript when somebody opens the row and the scale
fixture, whose clones are made of messages, still builds them up front.
This cut doesn't help a live backend directly. It makes the fixture tell
the truth about one.

## The smaller cuts

The transcript cache capped three long transcripts to sixty messages and
kept capacity for all 4,332, because erasing from a vector keeps its
room. It shrinks now. The render cache held a third copy of each message
beside the pane's text and its own display body, only to notice edits; a
hash and a size notice them as well. `SessionSummary` went from 528 bytes
to 488 and `Message` from 504 to 480 by putting the small facts together
instead of scattering them between strings, where each one cost its own
padding.

On the GPU side, the glyph atlas starts at 1024 rather than 2048 and the
backend doubles it when a glyph doesn't fit, which was worth about 6 MiB
of device allocation here. The inline-image budget fell from 32 MB to
16: images arrive decode-to-fit now, so a Retina grab is about 8 MB
resident rather than 31, and the protection window still keeps a frame's
working set whatever the budget says. Lava itself is nearly free. Its
field is a low-resolution texture a palette, a few hundred kilobytes, and
turning the backdrop off moved the heap by nothing measurable.

## What was already right

Only the panels the tree shows are hydrated, and the fixture proves it
rather than assuming it: twenty panels, three transcripts held, fifty
closed entries holding no messages at all. Inactive tabs keep no
transcript, the transcript LRU keeps five threads by twenty messages,
live subscriptions follow that same hot set, and the warmer writes
recents to disk instead of keeping them. None of that needed changing,
and releasing panes a zoom hides would have traded a few megabytes for
losing the reader's place and their loaded history every time they zoom
back out.

## The reference

There's no honest comparison number here. The reference can launch with
state isolation, in a sandbox home with its mock backend, but that mock
is a fixed handful of fixture sessions with no way to seed a 3,500 row
catalog, its search cache or this layout's long transcripts. Panels
seeded past its mock ids would just be unattachable, so the reading
would compare an empty shell against a used app. The other route is the
real state, which isn't ours to measure from a lane. If its mock learns
a scale knob, this gate's shape is the one to point it at.

## The gate

`zig build ram-gate` runs the fixture and fails on strict MiB ceilings
for phys, RSS, heap, GPU, search, catalog, visible transcripts and the
cache. It checks the shape first — sessions, panels, held transcripts,
message count and search coverage — because a gate that quietly measured
a small catalog would pass every ceiling for free. `--report` prints the
numbers without a verdict, and `--selftest` proves a ceiling can go red.
