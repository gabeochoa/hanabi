# Session lifecycle next

## Verified product outcomes

- `/btw <question>` uses The journal backend's pre-attach `fork_with_prompt` command with the legacy text-only `prompt` field, required title, and `source_session_id`. Hanabi checks `fork_with_prompt_v1` on the source session before sending. It never falls through to a normal parent input.
- Bare **Fork session** uses the existing pre-attach `fork` command with no guessed endpoint or invented verb.
- The mock preserves the source transcript, creates an independent destination, and exposes fork lineage. The UI opens the destination as a kept tab.
- The sidebar sub-agent toggle is persisted. Its data request runs only while open, the adapter caps the response at 2,000 child sessions, and rows open the child transcript.
- Muted rows retain the quiet crossed-ring affordance and click-to-unmute behavior. The native notification decision now has a single tested gate that returns no event for muted transitions.
- **Close all tabs** (model `close_all`, no longer on the tab menu: the reference tab menu has Close Tab / Close Other Tabs / Close Tabs to the Right and no close-all) closes pinned and unpinned tabs, clears both panes, closes split view, and persists the empty tab set through the existing persistence path.
- Star, archive, and mute mutations update every open pane copy of the session summary. Rename already used the same all-pane rule.

## Server limitations

1. Forking is supported only by the The journal backend adapter and the offline mock. The generic configurable HTTP adapter has no documented fork endpoint and remains unsupported.
2. The journal backend `/btw` sends text atomically with `fork_with_prompt`; when files are staged, Hanabi creates the bare fork and sends the first attachment-bearing message through `POST /sessions/{id}/messages`. The generic configurable HTTP adapter remains text-only.
3. The journal backend exposes fork lineage on summaries, but Hanabi does not yet render a return-to-source affordance or lineage grouping.
4. Archive, star, and mute remain machine-local overlays because this client has no reachable per-viewer overlay write route. Rename and fork are server-durable.
5. Delete is unbuilt here, not unavailable: the server advertises `delete_v1`
   and serves `cmd:"delete_session"`.
6. The The journal backend adapter does not maintain a live attached subscription for a newly forked destination; the initial view comes from the normal transcript fetch and later updates follow the existing refresh behavior.

## Cost and bounds

- Closed sub-agent panel: no catalog request and no child scan or child-row build; the persistent header toggle adds six steady-state allocations per frame (`home20` 811 → 817).
- Open sub-agent panel: one bounded list request, at most 2,000 retained child summaries, and 29 of 410 matching child rows built in the 2,000-session stress fixture.
- Fork: one source capability attach/page and one control-lane fork request. Bare fork uses one control-lane request.
- Close all: one pass over open tabs and two pane resets.

## Evidence

- Wire and loopback server: `tests/unit/test_journal.cpp`, `tests/e2e/test_journal_local.cpp`, `tests/harness/journal_local_server.py`
- Mock fork/source isolation: `tests/unit/test_data.cpp`
- Settings relaunch: `tests/unit/test_settings.cpp`
- Native notification suppression: `tests/unit/test_notify_events.cpp`
- Two-pane lifecycle, child-session hot-set admission, mute independence from lazy subscriptions, and close-all: `tests/e2e/test_e2e.cpp`
- Live UI flows and screenshots: `tests/ui/session_btw_fork.e2e`, `tests/ui/session_fork_menu.e2e`, `tests/ui/sidebar_subagents.e2e`, `tests/ui/tab_menu_closes_to_the_right_and_keeps_the_rest.e2e`
