# Delete session: the contract that's owed

Hanabi doesn't offer session deletion, and the reason isn't the surface. This
repo knows the server has a name for the verb and almost nothing about how to
say it, and a destructive call is the wrong place to fill a gap by analogy.
This note is the exact list of answers a client needs before it can send one.

## What the repo actually knows

Three facts, all from the 2026-12-19 wire-vocabulary refresh:

- `delete_v1` is a capability token the server can advertise.
  `src/api/wire_vocabulary.h` names it, which the file itself is careful
  about: naming a token "claims only that this build knows the token exists."
- Two notes record a command spelling, `cmd:"delete_session"`, in
  `todo.md` and `docs/session-lifecycle-next.md`. Neither records a frame.
- `session_deleted` is a journal event tag. It sits on the server's silent
  bookkeeping lane in `src/api/journal_client.cpp`, beside `session_restored`,
  so this build draws nothing for either and reads no fields from them.

`docs/SERVER_API.md` doesn't mention the command at all. Section 11 documents
rename, options, nodes, fork, compaction, halt, archive and refile, and
section 16.1 lists `delete_v1` only among tokens the client knows and doesn't
read. There's no fixture, no loopback server arm and no mock behaviour to
learn the shape from.

## Why the neighbouring verbs don't settle it

The verbs Hanabi does send fall into two shapes that disagree on every point
delete would have to pick.

| | Attached verbs | Control-lane verbs |
|---|---|---|
| Examples | `rename`, `set_archived`, `halt`, `refile`, `patch_session_options` | `fork`, `fork_with_prompt`, `create`, `list` |
| Lane | subscription 1, after an `attach` | subscription 0, no attach |
| Which session | implied by the attach; the command names none | named in the command, and fork spells it `source_session_id`, not the `session_id` an attach uses |
| Credential | on the attach only | inside the command itself |
| Capability | read off that session's hello | fork-with-prompt attaches first purely to check |

The `_session` suffix doesn't break the tie, because `patch_session_options`
carries it and rides an attach. Acknowledgements disagree just as much, and
that matters more:

- Rename waits for the durable `session_renamed` echo, which is the answer.
- Archive is the one verb with a correlated reply, `archive_result`.
- Halt wants a durable frame past the attach boundary, and silence reads as
  unconfirmed rather than failed.
- Compaction has no direct acknowledgement at all. Two seconds of silence on
  an open socket is "sent", and the receipts arrive later.
- Fork waits for a `created` reply on the control lane.

Delete could plausibly be any of those, plus one none of them has: the
subscription ending, since the session it was attached to is gone. Guessing
wrong here isn't a cosmetic bug. A client that treats a timeout as failure
keeps showing a session the server deleted, and one that treats silence as
success drops the transcript, draft and tabs for a session that's still
there. Neither is recoverable from the client's side, because the local state
a successful delete has to clear is exactly what a wrong guess destroys.

## The questions

1. **Which lane?** Subscription 0 with the credential in the command, or
   subscription 1 after an attach?
2. **How is the session named?** If it's named at all, is the field
   `session_id`, or something else the way fork uses `source_session_id`?
3. **Where does `delete_v1` ride?** Some tokens appear only on the connection
   hello and no attach reply, and the client deliberately keeps the two lists
   apart. Does the token's presence also mean this connection may delete this
   session, the way `halt_v1` doubles as permission? A destructive verb gets
   the strict reading; the client still has to know which hello to read it
   from, or a strict gate simply never opens.
4. **What fields does the command require?** An idempotency key, a subtree or
   children flag, a confirmation, anything else that a bare command would be
   refused for lacking?
5. **What settles it?** A correlated reply (and its type and fields), the
   durable `session_deleted` frame on the deleting connection, a `detached`,
   or nothing? If it's the frame, is the deleting connection guaranteed to
   receive it before its subscription ends, and what fields does the event
   carry?
6. **What does a refusal look like?** A typed `error` is the established
   shape, but on which subscription, and can it arrive after a detach? The
   client wants to show the server's own words.
7. **What gets refused?** A session that's running, one with live children, a
   child session itself, one this principal doesn't own, one under a
   restrictive control mode? Does deleting a parent cascade to its children,
   orphan them, or refuse until they're gone?
8. **Is a second delete an error?** A retry after an unconfirmed first
   attempt is the ordinary case, not an exotic one, so "already deleted" has
   to be distinguishable from "no such session" and from a real refusal.
9. **Is it reversible?** `session_restored` exists, which suggests a soft
   delete with a restore window. The confirmation copy depends on the answer:
   "this can't be undone" is a lie if it can, and a restore affordance is a
   surface of its own.
10. **What does the catalog do?** Does the next `list` simply omit the row, or
    carry a deleted flag this build would have to learn? The same question
    applies to the fleet read, since a stale delta that resurrects a deleted
    row is the failure the client has to defend against.

Redacted example frames would answer most of this in a page: one success, one
refusal, one already-deleted, and the catalog row's absence or new shape.

## What happens when they're answered

The client work is understood and doesn't need redesigning. The row and tab
menus get the item only when the backend advertises the verb, with
confirmation by default and a persisted setting to turn it off. Cancelling
does nothing. A refusal keeps everything and shows the server's words. Success
closes the tabs and panes showing the session and drops the catalog row, the
disk and transcript caches, the draft and the search state it owns, with a
tombstone so a stale refresh can't bring it back. The generic HTTP adapter
has no documented delete route, so it would offer nothing either way.

Until then the Settings row stays a gap row that says sessions can't be
deleted here. Building the "Confirm session deletion" toggle on its own would
be a setting that governs nothing, and a mock-only delete would be worse: the
loopback test would pin a command this repo invented, and it would pass.
