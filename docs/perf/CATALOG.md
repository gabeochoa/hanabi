# Catalog scale and liveness

Hanabi holds one decoded catalog, roots and children together. A bounded
paged walk fills it, a live feed moves rows between polls, and speculative
transcript reads use the route that doesn't activate a session. This is the
reference's shape, including the limits that keep it polite.

## The measured shape

The primary account had 499 sessions active in 24 hours, about 2,900 archived
sessions, about 1,100 pin-overlay entries, and one parent with more than 2,000
children. Pin entries aren't catalog rows, so the wire bench doesn't invent
them as sessions. It serves 5,407 rows — 499 active roots, 2,900 archived
roots, and 2,008 children of one parent — in 500-row pages through the real
client and a local socket.

`zig build bench-catalog -j4`, five runs on the laptop after the build warmed:

| read | time | pages | wire rows | decoded | held |
|---|---:|---:|---:|---:|---:|
| cold whole walk | 57.2–58.5 ms | 11 | 5,407 | 5,407 | 5,407 |
| children from same walk | 0.3 ms | 0 | 0 | 0 | 2,008 children |
| unchanged head | 8.0–8.6 ms | 1 | 500 | 0 | 5,407 |
| one changed row | 10.5–11.6 ms | 2 | 1,000 | 1 | 5,407 |

The bench process started at 5 MiB resident and peaked at 38–40 MiB. Most of
that delta isn't the retained summaries: `SessionSummary` is 520 bytes, so all
5,407 inline summaries are about 2.8 MB before strings and maps, while JSON
pages and allocator retention dominate the process reading. The app also holds
root and child vectors copied from the client, so I wouldn't call 2.8 MB the
whole catalog cost. It's still the right scale for the cold-record call.

**Cold archived records stay unbuilt for now.** The audit deliberately put
them after this measurement. At 2,900 archived roots they'd save a few
megabytes of summary storage, not the tens of megabytes the parser touches,
and they'd add a second representation every search, open, overlay, and delta
path has to understand. Revisit them when archived roots reach roughly 20,000,
when retained catalog memory becomes visible in the app's own RSS, or when a
real whole walk shows summary retention rather than parsing as the cost.

The old child cap didn't survive the measurement. The app held at most 2,000
children in total, which one measured parent already exceeds. It now holds
20,000, requested in catalog recency order, so a still larger account loses
old children before live ones. That's a bound, not completeness.

Three headless UI tests carry the same shapes:

- `five_hundred_recent_sessions_open_and_scroll` builds 27 sidebar rows of
  500 at index 473, then opens the last row in five frames.
- `automation_churn_does_not_steal_focus` fires 50 hidden live events beside
  a 500-row catalog; scroll offset, focus, caret, and draft don't move, and
  the hidden thread isn't fetched.
- `a_parent_with_two_thousand_children` expands 2,000 finished and eight
  running children. The rollup appeared in three frames, sidebar expansion
  in five, and the sidebar built 27 rows at both index 0 and index 2,001.

## What a walk may ask

The client asks for 5,000 rows a page, but accepts whatever smaller page the
server caps it to. A walk stops at 200,000 rows or 1,000 trips, an empty page
with a cursor, a caught-up head, or the server closing the cursor. Each page
gets 90 seconds. Two fleet asks with no reply trip a ten-minute breaker; the
paged `list` fallback runs on a fresh socket, then one fleet probe is allowed
again. A partial read merges into what the client holds. Only a whole walk or
an explicit snapshot may prove that an omitted row left.

A whole walk vouches for head walks for ten minutes of reader presence, or
while the feed delivers, with an hour of wall clock as the outside limit.
Fingerprints decide what decodes on every walk. Under a live feed, or while
the reader is away, a row's recency clock may prove the head caught up because
volatile leaves move too often to be useful there. Pushes that land during a
walk win over stale pages, removals included.

## Sockets, and where the line sits

There are three lifetimes:

1. A catalog poll dials, walks, and hangs up.
2. One control socket stays open while the app is active. Its 200-row opening
   window doesn't stream a backfill behind it, deltas coalesce for one second,
   and eight failures give up until the next activation. The poll remains the
   floor: 60 seconds without a delivering feed, 600 seconds with one.
3. Admitted open sessions each hold one socket. Admission is the existing
   five-thread transcript hot set, visible panes first, so 11 restored tabs
   don't become 11 sockets. Shown threads catch up with a one-second debounce;
   hidden ones only become stale, catch up every 15 seconds, and fetch at once
   when shown.

A held session socket doesn't carry commands or transcript catch-up yet.
Durable frames signal the loader, which uses the existing incremental
attach-and-page path on a short-lived socket; verbs do the same. Matching the
reference's liveness doesn't require pretending that correlation rewrite is
done. The cost is an extra dial when a durable frame causes a catch-up, bounded
by the hot set and the debounce. The benefit is that a thread somebody else is
driving moves without polling every open transcript.

Reconnects use the reference's settled budget. Eight attempts is the ladder,
but a rolling 120-second window also permits only 12 charged redials, with two
free and a growing floor capped at 30 seconds. Eight planned moves in that
window aren't charged, so a redeploy redials immediately. A process-wide pacer
spaces zero-delay starts, terminal access and retired-journal refusals stop at
once, and a closed tab is checked again after every wait. Nothing here redials
a session the reader closed.

## Warming and search don't attach

Speculative reads use `GET /sessions/{id}/events` with `cursor`, a limit
clamped to 1–500, `next_cursor`, and `has_more`. They never attach, so they
don't claim residency or rebind a harness.

The warmer reads at most three alerted threads, plus the 20 most recent at
idle, 200 history rows each, through one pump with a 250 ms pause. It lays a
fresh slice over a longer cached transcript and checks openness again before
saving. Three consecutive failures pause it with bounded backoff.

The search sweep covers 28 days with two workers, at most 4,000 events a
session in a round. A capped harvest records only the cursor it reached.
Ten consecutive route failures abandon the round, one credential re-mint is
allowed, and a 404 or coded refusal doesn't count as evidence about the route.
Digests live under the transcript cache's storage-admission rules; learning
that a session is sensitive erases its words with its transcript.

The digest follows the reference's searchable fields, including tool words.
That means cross-session search can find a tool term that find-in-conversation
can't paint yet. I left that boundary visible for the search lane rather than
quietly narrowing the corpus here.

## What wasn't verified live

This clone had no `.env` and no `HANABI_JOURNAL_*` configuration, and the test app
ID isn't allowlisted. I didn't borrow an identity or fetch the real catalog.
The local harness verifies paged fleet walks, head catch-up, feed deltas,
planned-move reconnect, and paginated non-activating reads, but it can't verify
production page caps, proxy behavior, real delta cadence, credential expiry,
or whether the events route's production limits match the reference client.
Those need an allowlisted identity and the smallest probe on the reader's own
sessions.

## The live catalog, measured

The audit above guessed 5,407 rows. The real one answered with about
127,000 -- 77,000 roots, most of them archived, and the rest children --
in 255 pages of 500, and that scale broke assumptions the fixture never
touched. Holding every page's JSON until the cursor closed put live heap
past a gigabyte; the walk now decodes each page into the client's packed
rows and lets the page die before asking for the next. The disk cache
streams its catalog file a row at a time in both directions for the same
reason, summaries box the facts almost no row carries (488 bytes became
328), and the search backfill keeps lean candidates rather than whole
summaries for the life of a round.

A delta also isn't cheap just because it's small. The feed coalesces to
about a batch a second while anything anywhere is working, and each one
used to rebuild the child tally and the recency order, re-sort a second
summary index, hash the catalog three times for the boards, scan the
cache directory against every id for search, and copy every id into sets
for the badge counts and the notification gather. Those paths share one
row set, keep their tallies incrementally, or cache what only the corpus
generation can change now.

What's left is honest retention, and it's still large: the app holds every
root and 20,000 children as live summaries, the client holds the catalog
packed beside it, and a Retina window's drawables and driver ledger sit
under both. Cold archived records are past the 20,000-row revisit line
this file set by a wide margin, and they're the next real cut.

## Cold records, finally

The archive is almost the whole catalog, which the first live reading
didn't say plainly enough: 76,459 of 77,382 roots were archived, and
the client held all 127,000 rows packed in a hash map beside the app's
live summaries, its id index, the sidebar carve and the notification
snapshot. Archiving a thread moved it between sections. It freed
nothing.

Archived roots now live in a packed file the process maps read-only
(`src/api/cold_catalog.h`), with an id index at the end and a small
in-memory overlay for everything a delta changes after the last whole
catalog. The journal client holds its whole catalog the same way,
fingerprints included, because its copy exists to answer for rows
beyond a head walk rather than to draw them. Mapped clean pages aren't
footprint, so a scan costs time rather than residency.

The app keeps an archived row hot only where something reads it every
frame: a pin, attention Home still shows, a parked question, a brake,
an attach refusal, or a row storage refuses. That last one matters
most. A title is content, and this is a file, so refused rows ride in
memory whoever hands them over. Everything else hydrates where the
reader asks for it. Archived gets its open pages and a true header
count, a search gets its matches and the total it searched, the
palette and mentions scan titles while they're open, the Archived
digest and the Nodes pane hydrate while they're on screen, and one
named thread comes back through `find_summary`. A gesture promotes its
row first, which is what keeps archive, pin, mute, rename and bulk
writes on the single writers they already had.

Measured live on the same layout as the 762 MB reading -- 1710x1074,
four visible panes, smoke moving, search backfill running, 60 seconds
of warmup and 20 measured:

| | before | after |
| --- | ---: | ---: |
| phys footprint | 762 MB | 566 MB |
| live heap | 268 MB, 1.55M blocks | 119 MB, 0.46M blocks |
| internal | 354 MB | 143 MB |
| hot roots | 77,380 | 3,673, with 73,723 cold in 23 MB |

The reference read 599 MB on this layout, so Hanabi is under it now,
though not by enough to stop caring. What remains is mostly not the
catalog. The graphics ledger is 314 MB of the 566, with 156 MB
device-allocated for a Retina window's three drawables, the font
atlas and fixed Sokol buffers that hold 262,144 vertices and 65,536
commands for a frame that used 52,637 and 1,734. Those sizes are the
vendor's, and docs/perf/RAM.md already measured most of the ledger as
a driver floor any process that draws once pays. In the heap, the two
largest allocations are those same Sokol buffers at 22 and 11 MB,
then 20,000 child summaries and the search index. Children are the
next real cut if one is needed: 10,442 of them are archived, but their
surfaces are more entangled than the roots' were, since folds, rosters
that traverse through archived children and the sub-agent list all
read them differently.

Idle CPU needed separating before it meant anything. The main thread's
catalog work per delta fell from about 63 ms to about 8 -- search sync
24.5 to 1.7 ms, boards 15.8 to 6.2, notifications 15.7 to 3.7, counts
6.8 to 1.7 -- because a digest landing no longer rescans every preview
and the search queue starts from the hundred files on disk instead of
asking six figures of rows whether one exists. The process still
reads about a quarter of a core in this state, and that number is now
honest work: smoke holds the whole immediate-mode UI at 15 fps with
frames around 8 ms, three GPU field passes for three palettes ride
along, and two backfill workers read journals behind their politeness
pause. Nothing in that list is the archive any more. The allocator
also returns transient pages after a catalog lands and after each
journal read, so a long backfill doesn't size footprint by the largest
thread it happened to read.

## The children, and the frame beside them

Children took the same split the roots took, and the surfaces turned
out to be the whole job. About ten thousand of the twenty thousand the
cap admits are archived and quiet, so they live in their own mapped
file now, while work that's running, attention, a parked question, a
brake, a refusal, a refused set, and a child with no parent stay hot.

What each reader got instead:

- A fold's count comes from a parent index in the file, binary
  searched, with the overlay keeping a running adjustment for the
  parents a delta touched. Opening the fold hydrates that parent
  alone and merges both halves in catalog order, which every child
  now carries on the row.
- A roster walks through archived children to live work below them, so
  it collects its own subtree through the parent index and nothing
  more of the archive. The archived rows die with the derivation,
  because the roster never lists one.
- The sub-agent list is the one screen that lists every child, so it's
  the one that hydrates the archived half, once a revision, and lets
  it go when the mode closes. Search reads archived children only
  when somebody asked for children, the palette only while that list
  is open (an open tab comes back by name), the Nodes pane and the
  Artifacts walk probe or look up what they named, and the backfill
  still sweeps them when children are turned on.
- A mutation promotes its row in both catalogs and writes both copies.
  The second half of that is new: brakes, pins, mutes and archive
  overrides used to reach the root copy of a child and leave the child
  copy stale.
- The cap drops the oldest child whichever half holds it. Dropping the
  hot vector's tail unconditionally would have kept old archive and
  thrown away live work, since the hot half is mostly the young half.

Catch Up, Live Agents, the badge and the notifications needed nothing.
An archived row was already silent in every one of them, which is
exactly why paying for ten thousand of them a delta was waste. One
edge does move, the same one cold roots moved: a child that unarchives
and blocks in the same delta reads as a first sighting to the
notification snapshot, so it doesn't banner.

The idle frame got its own reading with markers between the system
groups, because the named system scopes summed to about half of it and
the rest was autolayout, draw, and systems nobody had timed. The
markers stay. UI build is about 2.4 ms, the vendor's render 1.7,
postlayout 0.6, and everything before the sidebar a few tenths. The
find was after the frame, though. Spotlight rebuilt its catalog on
every root delta by unpacking all 73,000 archived summaries, dressing
included, to keep two thousand: 31 ms a rebuild, and the worst frame
of the idle window with it. The archive is read through a packed probe
now -- an id, a title, a clock and the exclusions, straight off the
bytes -- and the candidates are cached by the cold catalog's
generation, because most deltas move a live root and leave the archive
as it was. A newly latched sensitive id invalidates that cache, or a
retraction wouldn't reach the archive. Cold scans also stopped
allocating an id string a row to ask the overlay about it.

Measured live on the same layout as before, 60 seconds of warmup and
20 measured, three runs a side on a laptop whose load moved around
under both:

| | before | after |
| --- | ---: | ---: |
| phys footprint | 553-576 MB | 549-564 MB |
| live heap | 118-119 MB, 0.46-0.47M blocks | 113-117 MB, 0.38-0.39M blocks |
| internal | 145-154 MB | 127-142 MB |
| children | 20,000 hot | 9,855 hot, 10,145 cold in 3.5 MB |
| worst frame in the window | 73-81 ms | 38-48 ms |
| post-frame work | 0.79 ms/frame | 0.13-0.32 ms/frame |
| Spotlight a rebuild | 31 ms | about 2 ms |

The footprint reading deserves the honest version: the graphics
ledger is still about 314 MB of it and it doesn't sit still, so the
phys ranges overlap while the heap, the block count and the internal
pages all move the same way. The mean frame didn't move outside the
noise either -- smoke still redraws the whole immediate-mode UI at 15
fps, and that redraw is the frame. What changed is the tail. A catalog
delta no longer spends 31 ms in Spotlight plus a boards, counts and
notifications walk over ten thousand archived children, so the frame
a delta lands in stopped being two or three frames late.
