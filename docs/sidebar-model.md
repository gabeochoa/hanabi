# Hanabi — thread organization model

Core principle: **surface what needs the user; keep what's self-running quiet.**
"Unread"/attention means a thread is DONE or WAITING ON THE USER. Nothing else.

## Smart views (top of sidebar)
1. **Home** — a digest, not a dashboard: a numbered list of open decisions,
   ordered (a) Waiting on you → (b) Finished since you last looked → (c) Self-running (collapsed).
   No-change updates are suppressed. Goal: rarely need to open individual threads.
2. **Blocked** — only threads where the sole remaining gate is a human action only the user
   can take: a decision, an approval (publish/land/send), or a review the user must give.
   HIGH bar. Transient failures, retries, and self-recoverable states never appear here.
3. **Ready to test** — flips only when checks pass, review comments are addressed, and real
   before/after evidence exists. Includes a live test link + steps when applicable.
4. **Starred** — user-pinned, pinned to top.

## Attention / signal rules
- A row shows an unread dot + **bold** title only when DONE or WAITING-ON-YOU.
- Self-running threads are dimmed and quiet: no dot, no bold, no "still running" nudge.
- Tags: BLOCKED, DONE, READY — one per row, only when relevant.
- The rail attention badge counts BLOCKED only.
- **Parked/muted** state: never nudges, never counts.

## Folders
- User-defined grouping. A thread can be starred AND filed in a folder.
- Folders are collapsible and show a plain count.

## Voice for any surfaced text
- Terse, one thought per line, no filler.

## What this Mac remembers

The sidebar keeps recent searches, hidden machines and hand-arranged
sections in its own settings. Searches and machines don't travel: a
query can name private work, and the right machines to show depend on
where you're sitting. A recognised key never enters search history.

Pinned order already belongs to the account, and the live account
answer wins over any file. No server field carries the order of an
ordinary section, so Hanabi doesn't claim that part syncs by itself.
Exporting settings carries it in the file, the preview names it, and
importing puts the rows back in the same window.
