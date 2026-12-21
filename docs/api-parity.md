# hanabi — real-backend API parity (the HTTP backend + The journal backend)

Companion detail for **Phase API** in docs/phased-plan.md. This file documents how
hanabi's HTTP adapter maps onto two real backends, the client-side thread-state
derivation, and the successor (The journal backend) adaptation. Everything here is GENERIC:
no real endpoints, keys, tokens, schemas, internal URLs, or company names. The mock
backend stays the zero-config default; the real API is selected only at runtime via
`HANABI_BACKEND` / `HANABI_API_BASE_URL` / `HANABI_TOKEN` and is never hardcoded.

## The seam
- `src/api/client.h` — the backend-agnostic interface (list, transcript, kickoff/
  continue, search, mutate, folders, auth, optional stream, optional cancel).
- `src/api/mock_client.h` — zero-config default; needs no network, no revalidation.
- `src/api/http_client.h` — the real adapter, behind runtime config only.
- `src/api/config.cpp` — reads env config + an optional untracked
  `~/.config/hanabi/config.json` for a field-name map. No real values committed.

## Backend 1 — the HTTP API (proven by a Rust TUI client)
The adapter must map cleanly onto these capabilities with NO backend work:

| hanabi need        | HTTP API shape                                                            |
|--------------------|---------------------------------------------------------------------------|
| session list       | GET sessions list, with `has_more` pagination                             |
| transcript         | GET per-session messages: roles user/assistant/system + block types,      |
|                    | including tool-call and tool-result blocks                                 |
| stream             | user-scoped SSE realtime channel; client filters by session_id;           |
|                    | event kinds: text / thinking / tool-call / done / title-update / etc.     |
| kickoff / continue | POST chat; omit the session id for a NEW session; response over SSE        |
| search             | hybrid vector + keyword search                                            |
| pin / archive /    | PATCH session (title, status:archived, isPinned)                          |
| title-edit         |                                                                           |
| folders            | session-folders CRUD + reorder                                            |
| workspaces         | workspaces endpoints                                                       |
| auth               | device-code flow: request code -> user enters userCode at the auth URL -> |
|                    | poll -> receive token (+ a session id); refresh via the refresh endpoint  |

Extras available (note, not required for MVP): export / share / fork / skills /
schedules / nodes / preferences.

**Verdict:** the adapter interface maps onto every one of these via config field-name
overrides; no server-side change is needed for the HTTP API. Prove each with a LOCAL,
UNCOMMITTED, sanitized fixture per response shape (generic sample data only).

## Backend 2 — The journal backend (the successor orchestration service)
Same session / message / stream / event concept-shape, with three adaptations:

1. **OpenAPI-spec-driven.** `openapi.json` is the capability source of truth —
   including default-model and harness enums the client should READ from the spec
   rather than hardcode. Targeting The journal backend = generate/consume the client from
   `openapi.json`.
2. **`sessionOptions` + a session-options patch model** for per-session config
   (structured options object; patch to change per-session settings).
3. **Durable typed-event journal** for streaming (a recap/journal event wire-shape),
   consumed in place of / alongside the raw SSE event kinds.

All three sit behind the SAME adapter seam — no second bespoke client.

### Durations read off the journal — 2026-10-16
A tool row's `tool_duration_ms` is `tool_result.created − tool_intent.created`
(completedAt − startedAt), the tool's own span. A thinking row's
`thinking_duration_ms` is the thinking block's frame time minus the previous
DRAWN row's: a block is journaled when it finishes, so that difference is how
long the model thought — with one caveat: frames that push no row (a
`tool_result` folded into its intent, `run_started`, `model_call_started`) are
skipped, so a thought that follows a long tool can over-count by the tool's
settle time. The two fields are separate on purpose; the tool pile's "Worked
for" sums `tool_duration_ms` only, never reasoning time.

### Session options (spec 115) — wired 2026-09-13

`patch_session_options` rides the session websocket as
`{"sub":1,"payload":{"cmd":"patch_session_options","patch":{"llm":{...}}}}`,
RFC 7386 per knob (absent = untouched, `null` = unset, value = set); the
server journals the merged result and every attached client receives an
`options_changed` frame whose `options` is the COMPLETE new session layer;
refusals are a typed `error` frame (empty patch, unknown effort token, a model
the harness does not serve, a concurrent change that won). `api::Client::
patch_session_options` implements it over a fresh attach, like `rename`, and
the composer's model panel is its only caller. The attach snapshot
(`hello.state.options.llm.{model,effort}`, `option_defaults`) is folded into
`Session::ServingModel` (`requested`, `model_pinned`, `requested_effort`).

Still open against the reference's panel, because the CONTRACT is not there
yet (not because a wrapper is missing):
- **Per-model effort lists** — served by the `models` command
  (`WireModel.effort {default, supported}`), wired 2026-09-13: the panel's
  effort rows are the current model's own menu when the server gave one.
- **Harness section** — drawn 2026-09-13, read-only, from `hello.state.harness`
  (WireState.harness): the session's harness as a checked row with the Locked
  capsule; no pick list, as in the reference (a harness cannot change after
  the first message).
- **Served model list** — wired 2026-09-13: `Client::model_menu()` issues the
  pre-attach `models` control command (`{"cmd":"models"}` on the control sub;
  reply `harnesses: [{harness, models: [{model_key, friendly_name, default?,
  effort: {default, supported}, sensitive_compatible?}]}]`, advisory, a
  snapshot the client re-issues to refresh). hanabi asks when the model panel
  opens and its snapshot is missing or older than two hours (the reference's
  rule), off the frame loop, and keeps the last good snapshot on a failed
  refresh. Until the server has answered the panel shows the catalog it knows
  WITH a line saying so -- never an empty list as an authoritative answer --
  and refuses nothing on the catalog's basis: only the server's typed refusal
  does. The mock's HANABI_MOCK_MODELS is a capture fixture.

- **Per-model effort lists** — the reference draws the efforts of the current
  model (`models.first{key}.efforts`); the OpenAPI spec exposes no per-model
  effort catalog, so hanabi lists the flat ladder (`hanabi::effort::all`).
- **Harness section** — the reference lists harnesses and marks the session's
  as Locked; no harness catalog is served to clients today.
- **Compact now** — wired 2026-09-14: ClientCmd `compact` on the session sub
  (spec 155/314; `apply` after_tool_round|end_of_turn|now, `instructions`,
  `idempotency_key`), issued over a fresh attach like rename. The command
  has NO direct acknowledgement: a successful send proves SENT and nothing
  more; the receipt is the attach's `state.pending_compaction` slot (queued),
  then the stream's `compact_applied` (taken up), the compacting signal and
  the durable `compacted` marker hanabi already folds. hanabi mints ONE
  idempotency key per gesture and reuses it for a retry of that gesture --
  never a fresh key after an unknown outcome. A typed `error` inside a short
  window is shown as a refusal; a closed socket or deadline as "sent, but
  not confirmed"; a backend without the verb keeps the button disabled with
  the reason and sends nothing. Never refused for busyness: a running
  session queues.
- **Correlation** — the protocol carries no request id: an `options_changed`
  settles the oldest outstanding patch (the reference's rule too). hanabi
  keeps ONE change in flight per session and refuses a second locally until
  the echo lands, so the rule is never ambiguous here.

## The two real gaps (present on BOTH backends)

### Gap 1 — no explicit thread-STATE field
Neither backend exposes a high-signal state (blocked / needs-you / review / done).
They expose only:
- `status` (active / archived)
- an is-processing flag
- a sub-session status

hanabi **derives** its high-signal states client-side (recommended near-term). Derive
rules (client-side, from the primitives above):

- **needs-you / blocked** — the turn is waiting on the user (not processing, and the
  last block indicates the assistant handed control back / asked something).
- **review** — a turn finished and is awaiting the user's look (done processing, output
  present, not yet acknowledged).
- **done** — completed and acknowledged.
- **working** — is-processing is true (or a sub-session is processing) — shown as the
  running/dimmed row, no attention glyph.
- **archived / parked** — `status == archived` (or user-parked) — low-signal.

If a backend later adds a real `state` field, the adapter reads it when PRESENT
(optional, config-driven field name) and falls back to the derive rules when ABSENT.

**DELIVERED 2026-08-06 (the HTTP API change).** The HTTP API now returns
`attentionState: needs_user | running | done` on the session object — on
`GET /api/v1/sessions` (list) and `GET /api/v1/sessions/{id}` (detail; the
detail endpoint additionally reports `needs_user` for an explicitly blocked
thread goal, which the list strips). hanabi reads it via
`field_attention_state` / `field_attention_needs_user` / `field_attention_running`
(see `derive_state()` in `src/api/http_client.cpp`).

One asymmetry to keep in mind: **their `done` is not our Done.** It is that
API's default row for every idle/paused/archived session, whereas hanabi's
Attention/Done means "this finished since you last looked" — a nudge. So we
map only the two actionable values and treat `done` exactly like an absent
field: fall through to the heuristics. "Finished since you looked" stays a
client-side notion until a backend can express it (it needs a per-viewer
last-seen watermark, which no backend has).

### Gap 2 — no hard cancel/abort of a running turn
Steering / queueing works; a true cancel would need a small NEW backend endpoint.
hanabi keeps a `cancel` / abort method in the adapter interface (no-op on mock, gated
by config) so it is ready if a backend exposes it — but does not block on it.

## Constraints (hard)
- The real API is NEVER hardcoded; selected only via runtime env config.
- The mock backend stays the zero-config default (CI + default build never touch a
  real backend).
- A real-backend smoke test is env-gated (`HANABI_BACKEND=http` + base URL + token)
  and SKIPPED BY DEFAULT.
- No real endpoint / key / token / schema / internal URL / company name in the repo.
- No vendor edits.

## Live verification (real backend, done)
The generic adapter was exercised end-to-end against a real, running backend (config
supplied entirely at runtime via env — nothing committed). Results:
- LIST: fetched the full session list (100+ sessions) — the `{ sessions:[...],
  hasMore }` wrapper is handled; camelCase timestamps map via
  `HANABI_FIELD_UPDATED_AT=updatedAt` / `HANABI_FIELD_CREATED_AT=createdAt`.
- TRANSCRIPT: fetched a 100+ message transcript; roles (user/assistant/system/tool)
  parse correctly.

Two concrete things this live test surfaced and FIXED in the generic adapter:
1. **HTTPS transport was missing from ordinary builds.** `HANABI_ENABLE_TLS`
   adds OpenSSL and platform certificate support. A plain `zig build` now enables it
   whenever Homebrew OpenSSL is present; `zig build -Dtls=false` is the explicit
   dependency-free portability lane.
2. **Block-array transcripts.** Some backends carry message content in a
   `blocks:[{type,content}]` array instead of a flat text field, so transcript text
   came back empty. The adapter now concatenates text-type blocks (configurable via
   `HANABI_FIELD_BLOCKS` / `_BLOCK_TYPE` / `_BLOCK_CONTENT` / `_BLOCK_TEXT_TYPE`) and
   notes the first non-text block type as a subtitle hint, falling back to the flat
   `field_text` when no blocks array is present. Both behaviors are generic — no
   backend-specific shape is baked in.

Still open (not blocking a read-only load): SSE streaming, search/mutate/folders as
adapter methods, and the device-code auth exchange (a static bearer token works for a
read; the interactive code→poll→token flow is future work). The derive-state rules
above are not yet applied in the http path (it currently leaves rows calm) — that is
the next adapter increment.
