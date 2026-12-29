#pragma once

// On-disk cache for the session list and transcripts (stale-while-revalidate).
//
// WHY: on a slow / flaky network every launch and every uncached thread-open
// would otherwise block on the network showing "Loading…". This cache persists
// the last-known session list and the transcripts the user has opened to
// ~/.config/hanabi/cache/ as JSON, so a relaunch can paint the list + a recent
// transcript INSTANTLY from disk, then refresh from the network in the
// background and swap in fresh data when it arrives. The network is never on
// the UI's critical path for a repeat view.
//
// Scope: read/write JSON only — no graphics, no threading, no network. The
// loader owns the policy (when to read/write, background revalidate); this is
// just durable storage behind a tiny API. Safe to unit-test headlessly.
//
// Privacy: the cache lives under the same per-user config dir as settings and
// is NOT git-tracked, and it never stores tokens or credentials. Session
// content goes through the admission check below first: a sensitive or
// protected transcript does not reach this directory at all.

#include <cstdint>
#include <functional>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../util/text_hash.h"

#include "cold_catalog.h"
#include "types.h"

namespace api::disk_cache {

// Scope the cache to a particular backend so two different backends (e.g. two
// real servers with different base URLs) never read each other's stale data —
// the exact class of bug where switching servers shows the wrong server's
// sessions. Pass a stable key (the http adapter passes its base_url); the cache
// files then live under …/hanabi/cache/<sanitized-key-hash>/. An empty key
// (the default) keeps the flat …/hanabi/cache/ layout. A live switch calls
// this too: queued writes flush in the old namespace first, and the epoch
// moves so late readers and writers can tell their backend is gone.
// `migrate_flat` is only for the old HTTP startup path, where the flat
// cache is known to be that backend's. A named endpoint must never adopt a
// flat cache whose backend nobody recorded.
void set_namespace(const std::string& key, bool migrate_flat = true);

// Directory that holds the cache files (…/hanabi/cache[/<ns>]). Created on
// demand. Empty if no HOME/XDG config dir is resolvable (then all ops no-op).
std::string cache_dir();

// --- Admission: what may reach this cache at all -------------------------
//
// One Standard allow-list path for session content. A transcript or a
// catalog row whose modes are an authoritative empty set is Standard; any
// non-empty set -- sensitive, create-only protected, a mode this build does
// not know -- is refused, and so is a set that arrived unreadable. A write
// with no set at all is structurally unclassified and stays admitted, which
// is a stated caveat rather than a guess: refusing those would kill the
// catalog on no evidence. The known-sensitive latch is what stops them when
// there IS evidence, and it has to outlive the attach that taught it and the
// launch too, because the next catalog row for that id may carry no set.
//
// A refusal is not only a skipped write. It erases the transcript an older
// build already wrote, drops anything queued for it, and drops the row from
// a catalog being written, since a title is content. The latch itself holds
// ids and nothing else.
//
// What this does not claim, matching the reference's own admission path:
// drafts, the send outbox, and fetched artifact bytes are separate stores
// with their own reasons to exist, and they are not admitted through here.
enum class Admission { Standard, Unclassified, Refused };

// The verdict for one summary, learning a sensitive set into the latch on
// the way. An authoritative set that is not sensitive releases the latch,
// because the server has answered the question again; absence never does.
Admission session_admission(const SessionSummary& session);
bool known_sensitive(const std::string& id);
std::unordered_set<std::string> known_sensitive_ids();
// Learn what an attach or a live mode change just said, and erase what a
// refusal finds. Absence (no set, readable) teaches nothing.
void note_control_modes(const std::string& id,
                        const std::optional<std::vector<std::string>>& modes,
                        bool unreadable = false);
void erase_cached_transcript(const std::string& id);

// --- Session list -------------------------------------------------------
// Persist / load the session list (the sidebar + Home digest source). Best
// effort: a write failure is silently ignored (the cache is an optimization,
// never a correctness dependency); a missing/corrupt file loads as nullopt.
void save_sessions(const std::vector<SessionSummary>& sessions);
std::optional<std::vector<SessionSummary>> load_sessions();

// --- Creation times (id -> unix seconds) ----------------------------------
// The sidebar's Oldest-first order learns these one session at a time; they
// never change, so they are kept across launches. Best effort like the rest.
void save_created_at(const std::unordered_map<std::string, std::int64_t, hanabi::TextHash, std::equal_to<>>& times);
// The catalog written off the frame thread: the JSON build, the dump and the
// write run on one background writer, latest snapshot wins. load_sessions
// answers from a queued or in-flight snapshot first, wipe_all drops the queue,
// set_namespace and the quit flush it (bounded).
void save_sessions_async(std::vector<SessionSummary> sessions);
// The same write with the archive still on disk: the writer scans the
// mapped cold catalog a row at a time, so persisting a poll doesn't
// materialise the history the app just parked.
void save_sessions_async(std::vector<SessionSummary> sessions,
                         ColdCatalog cold);
bool flush_session_writes(std::chrono::milliseconds limit = std::chrono::milliseconds(3000));
std::unordered_map<std::string, std::int64_t> load_created_at();

// --- Transcripts (one file per session id) ------------------------------
void save_transcript(const Session& session);
std::optional<Session> load_transcript(const std::string& id);

// --- Transcript writes off the frame thread -----------------------------
// save_transcript_async hands a snapshot to ONE background writer and
// returns: the JSON build, the file write and the cap check (trim_to_cap)
// run there, not in the frame that landed a fetch.
//   * Coalesced: a thread's snapshots queued before its write starts
//     collapse into the newest; a burst is written once, at most
//     kTranscriptCoalesce after its first snapshot.
//   * Ordered per thread: one writer, so a thread's files land in the order
//     their snapshots were taken (a newer snapshot queued during a write is
//     written after it).
//   * Read-through: load_transcript answers from a queued or in-flight
//     snapshot before the file, so nothing reads an older copy than was
//     handed over.
//   * Clear-safe: wipe_all_report drops the queue and waits out the write
//     in flight before deleting -- a queued write can never resurrect a
//     cleared cache. set_namespace flushes first (queued snapshots belong to
//     the namespace they were taken in).
//   * Flushed on quit: flush_transcript_writes (app_cleanup; an atexit hook
//     covers the other exits), bounded so a stalled disk cannot hang a quit.
inline constexpr std::chrono::milliseconds kTranscriptCoalesce{150};
void save_transcript_async(Session session, std::uint64_t cap_bytes);
// Waits until every queued write (and the cap check after them) is done, or
// `limit` passes; true when done.
bool flush_transcript_writes(std::chrono::milliseconds limit = std::chrono::milliseconds(3000));
struct TranscriptWriterStats {
    std::uint64_t enqueued = 0, written = 0, coalesced = 0, discarded = 0;
    double workerMs = 0.0, maxWriteMs = 0.0;  // the writer thread's wall time
};
TranscriptWriterStats transcript_writer_stats();
// Test seam: hold the writer (nothing is written until released).
void transcript_writer_pause(bool paused);

// --- Owned durable export (local-first idea #4) -------------------------
// Write every cached transcript as human-readable Markdown into a USER-OWNED
// directory (~/hanabi/threads/<safe-title>.md), so the user's conversations
// survive even if the backend is sunset ("the Long Now"). Returns the number
// of transcripts written; the destination dir is created if needed. Reads only
// the local cache (never the network). export_dir() returns the path used.
std::string export_dir();
int export_all_markdown();
// Same, into a destination the USER chose (Settings -> Data -> Export ->
// Choose…). The no-argument form is this one with export_dir(); the split
// exists because a destination the user picked has to be honoured over the
// default, and neither should have to know about the other.
int export_all_markdown(const std::string& dst);
struct ExportTally {
    int markdown = 0;
    int structured = 0;
    int refused_seq = 0;
    int incomplete = 0;
};
ExportTally last_export_tally();

// --- Local full-text search (local-first idea #3) -----------------------
// content_matches(id, lowerQuery): true if the CACHED transcript for `id`
// contains `lowerQuery` (case-insensitive) in any message body. Lets the
// sidebar search match on conversation CONTENT (not just titles) using only
// the local cache — instant, offline, no server round-trip. Cheap: reads the
// one tx_*.json and scans the VALUES of its `text` fields — not the document,
// which is why typing `state` or a session id no longer matches every cached
// thread (docs/SEARCH.md S3). Returns false if not cached / no match.
//
// Message BODIES only. Tool output is not in the corpus because it is not in
// the file: to_json(const Message&) never writes tool_result.
//
// The answer is MEMOIZED per (id, query) -- the sidebar asks it for every
// non-title-matching session on every frame a query is live, which at a
// realistic catalog was two thousand file opens a frame. See the long note at
// the definition.
bool content_matches(const std::string& id, const std::string& lowerQuery);

// Drop that memo. Call this from anywhere that changes what a transcript file
// says; content_matches cannot see a write and will otherwise answer from
// before it. Every writer in this file already does.
void invalidate_content_index();
std::uint64_t content_generation();

// --- Search digests: words without the transcript ------------------------
//
// The backfill reads conversations this Mac never opened so search can
// find them, and almost none of a journal is worth keeping: tool stdout,
// images and framing are most of it. What lands here is the searchable
// text and the cursor it was read through, one small file a session plus
// an append-only manifest, under the same admission check as a transcript.
// A session somebody opens still gets the real transcript; this never
// writes one, because a full copy of a conversation nobody read is disk
// spent on a screen that may never be drawn.
struct SearchDigestMark {
    std::uint64_t cursor = 0;
    std::int64_t head_seq = 0;
};
// Every mark this cache holds, loaded once and kept current in memory.
std::unordered_map<std::string, SearchDigestMark> search_digest_marks();
// Whether the digest already covers `id` through `head_seq`.
bool search_digest_current(const std::string& id, std::int64_t head_seq);
std::uint64_t search_digest_cursor(const std::string& id);
// Append the words read since the cursor and record how far the read got.
// An empty harvest still advances the mark, or a session of pure tool
// noise is re-fetched on every launch forever. False when storage refuses.
bool record_search_digest(const SessionSummary& session, const std::string& text,
                          std::uint64_t cursor, std::int64_t head_seq);
std::optional<std::string> load_search_digest(const std::string& id);
// Visit a digest's raw lines until the visitor says stop. Ranking a broad
// query asks thousands of conversations whether one phrase occurs, and
// the answer is usually in the first line; reading every digest whole to
// learn that is how a keystroke stalls. False when there's no digest.
bool scan_search_digest(const std::string& id,
                        const std::function<bool(const std::string&)>& visit);
// Which of these ids have a cached transcript, from ONE directory walk.
// The search index asks on every catalog change, and a stat a row at a
// 20,000-row catalog is 20,000 syscalls to learn what one readdir says.
std::unordered_set<std::string> transcripts_present(
    const std::vector<std::string>& ids);
std::unordered_set<std::string> transcripts_present(
    const std::vector<std::string_view>& ids);
// The transcript files themselves, by the id in each name. The search
// queue starts from what's on disk now, because scanning a six-figure
// catalog to find the hundred conversations a digest exists for was
// most of what a catalog delta cost.
std::unordered_set<std::string> transcript_ids();
void erase_search_digest(const std::string& id);

// --- Introspection / maintenance (for the settings screen) --------------
// total_bytes(): sum of the byte sizes of every cache file under cache_dir()
// (sessions.json + every tx_*.json in the ACTIVE namespace). Cheap stat walk,
// no parsing. 0 when the dir doesn't exist. The settings UI shows this so the
// user can see how much disk the on-disk transcript cache is using (feature #2).
struct WipeResult {
    std::size_t files_removed = 0;
    std::uint64_t bytes_reclaimed = 0;
    std::uint64_t bytes_remaining = 0;
};

std::uint64_t total_bytes();
WipeResult wipe_all_report();
std::size_t wipe_all();
std::uint64_t epoch();

// --- Crash-safe draft / queue persistence (local-first) -----------------
// WHY: while the user is drafting a prompt (or has queued unsent prompts) a
// crash/restart would otherwise lose that in-progress work. These persist the
// composer draft text and any queued-but-unsent prompts to a single small JSON
// file under the ACTIVE namespaced cache dir (drafts.json), so a relaunch can
// restore exactly what was being typed. Everything is LOCAL-first: it lives on
// disk beside the transcript cache and NEVER touches the network.
//
// Keying: pass a session id, or the stable key "new" for the not-yet-created
// "New task" composer draft (which has no session id yet). Each key's draft +
// queue are stored independently so per-session drafts don't collide.
//
// Cost: drafts are small; these are tiny synchronous JSON read/writes (the
// whole drafts.json is rewritten atomically on each change — a few hundred
// bytes typical). The composer calls save_draft on each text change; that is
// acceptable at this size (no debounce needed) and mirrors the atomic temp+
// rename write the rest of this cache uses, so a crash mid-write never corrupts
// the file. Best-effort: a write failure is silently ignored; a missing/corrupt
// file loads as an empty string / empty vector.

// The stable key for the "New task" composer draft (no session id yet).
inline const char* new_draft_key() { return "new"; }

struct Draft {
    std::string text;
    std::vector<Attachment> attachments;
};

std::string artifact_path(const std::string& id, const std::string& version,
                          const std::string& file, const std::string& extension);
inline constexpr std::uint64_t kArtifactMaxBytes = 32ull * 1024 * 1024;
bool store_artifact(const std::string& path, const std::string& bytes);

Result<Attachment> retain_attachment(const Attachment& attachment);
void remove_retained_attachment(const Attachment& attachment);

void save_draft_state(const std::string& key, const Draft& draft);
// The same writes on a writer thread, in the order they were asked
// for, with a draft's own saves coalesced to its newest. Every one of
// these rewrites the whole drafts.json, and the composer asked for one
// on every text change and two more on a send -- all of it on the frame
// thread, where a reader can feel it. Reads flush the queue first, so
// nothing can read a file older than a write it already made, and a
// network worker flushes it before a message goes out: the outbox is
// still on disk before the wire, just not on the UI thread's clock.
void save_draft_state_async(const std::string& key, const Draft& draft);
void outbox_add_async(const std::string& id, const OutgoingMessage& message);
void outbox_begin_delivery_async(const std::string& id,
                                 OutgoingMessage& message);
void outbox_remove_message_async(const std::string& id,
                                 const std::string& local_id);
void flush_draft_writes();
Draft load_draft_state(const std::string& key);

// Persist / restore the composer draft TEXT for `key`. Saving an empty string
// is equivalent to clear_draft(key) (an empty draft is nothing to preserve).
void save_draft(const std::string& key, const std::string& text);
std::string load_draft(const std::string& key);

// Persist / restore the queued-but-unsent prompts for `key` (FIFO order).
// Saving an empty vector clears the persisted queue for that key.
void save_queue(const std::string& key, const std::vector<std::string>& prompts);
// The held queued edit for a session, beside the drafts and for the same
// reason: it's work in progress, and a relaunch should reopen it.
void save_held_edit(const HeldQueuedEdit& edit);
std::optional<HeldQueuedEdit> load_held_edit(const std::string& session_id);
void clear_held_edit(const std::string& session_id);
std::vector<std::string> load_queue(const std::string& key);

// Drop the persisted draft AND queue for `key` — call once a draft is
// sent/cleared so its saved copy doesn't linger. No-op if nothing was stored.
void clear_draft(const std::string& key);

// --- Local-first OUTBOX (crash-safe sent-message log) -------------------
// A message is written to the outbox BEFORE it goes to the network, so a crash
// mid-send never loses the user's words; it's removed once the server confirms
// (Synced). A Failed send stays in the outbox to retry. Backed by the same
// per-key store as the queue (survives restart). outbox_add appends `prompt`
// under session `id`; outbox_remove drops the first matching `prompt`;
// outbox_list returns the still-unconfirmed prompts for `id` (FIFO).
// outbox_sessions returns every session id that HAS an unconfirmed prompt --
// the enumeration a relaunch needs, because after a restart nothing in memory
// remembers which threads were mid-send. Without it `outbox_list` can only be
// asked about a thread somebody already thought to ask about, which is why the
// read side sat unused for as long as it did (docs/COMMIT_AUDIT.md CB3).
void outbox_add(const std::string& id, const std::string& prompt);
void outbox_remove(const std::string& id, const std::string& prompt);
std::vector<std::string> outbox_list(const std::string& id);
void outbox_add(const std::string& id, const OutgoingMessage& message);
void outbox_begin_delivery(const std::string& id, OutgoingMessage& message);
void outbox_remove_message(const std::string& id,
                           const std::string& local_id);
std::vector<OutgoingMessage> outbox_messages(const std::string& id);
std::vector<std::string> outbox_sessions();

// --- Cache cap / eviction (feature #C) ----------------------------------
// touch_transcript(id): bump the on-disk transcript file's modified-time to
// "now" WITHOUT rewriting it. This is how a thread's LAST-OPENED time is
// tracked for LRU eviction: the loader should call this whenever the user
// opens a thread (a save already sets a fresh mtime, so an unopened-but-saved
// thread and a just-opened one are distinguished only if open touches it).
// No-op if the file doesn't exist. Cheap (a single utime()-style call).
//
// NOTE FOR THE PARENT AGENT: wiring this into "on thread open" lives in
// loader_system.h, which THIS agent does not own. Until it's wired, eviction
// still works correctly but orders purely by file mtime (= last SAVE time),
// which is a reasonable recency proxy; opening a thread just won't refresh its
// recency. See REPORT.
void touch_transcript(const std::string& id);
bool has_transcript(const std::string& id);

// trim_to_cap(cap_bytes, keep_tail): if the ACTIVE namespace's total_bytes()
// exceeds cap_bytes, evict oldest transcript data until back under the cap.
// cap_bytes == 0 means "unlimited" → a no-op. Eviction policy (oldest-first):
//   1. ARCHIVED threads are evicted before non-archived ones (they're unlikely
//      to be reopened soon), each group ordered least-recently-opened first
//      (by file mtime — see touch_transcript).
//   2. Eviction TRIMS a transcript to its newest `keep_tail` messages (tail of
//      the cached transcript) and rewrites it smaller, rather than deleting it
//      outright — a relaunch can still paint the last few messages instantly.
//      A transcript already at/under keep_tail messages is deleted entirely
//      (nothing left to trim; its whole file is the eviction unit).
//   3. sessions.json is never evicted (it's tiny and the list is the app's
//      spine); only tx_*.json transcripts are trimmed/removed.
// Runs after a transcript save (the point the cache grows). Best-effort; any
// per-file error is skipped. Returns the number of BYTES reclaimed (approx,
// pre/post total_bytes delta). Safe to call with cap_bytes==0 (no-op).
std::uint64_t trim_to_cap(std::uint64_t cap_bytes, std::size_t keep_tail = 10);

// --- Retention for downloaded artifacts and logs --------------------------
//
// The size cap above answers "how much may this cache hold?" and it has
// to misbehave at the edges: a cache under the cap keeps a two-year-old
// report forever, and nothing bounds the logs at all. Retention is the
// age rule beside it, and the two rules cover different ground on
// purpose.
//
// What the age rule may touch is an allow-list, because this directory
// also holds work nobody can fetch again:
//
//   * Artifacts and pictures Hanabi downloaded into every backend
//     namespace on this Mac (`artifacts/` and `people/`). Opening one
//     again fetches it again, so an old copy is only disk.
//   * Logs Hanabi and its helpers write, by exact name, plus their
//     numbered rotations. A current log is cleared in place rather
//     than unlinked: a helper that's still running holds that file
//     open, and unlinking it would send every later line into a file
//     nobody can see while reclaiming nothing.
//
// Conversations, search digests, drafts, the send outbox and the files
// attached to them are never candidates, however old they are. A
// symlink isn't either, either as a file or as a directory on the way
// to one. Host-side copies belong to the backend and this never asks
// it for anything.
//
// Zero days means never delete, and that's the default for both rules:
// a reader picks an age, or nothing deletes itself. The rules run once
// at launch, off the frame thread. In Settings, Preview is a dry run
// over the same scan and Delete now won't run without one for the
// rules on screen. A real run scans again rather than trusting the
// preview's list, and it revalidates each file just before removing
// it, so a file that changed in between stays.
struct RetentionRules {
    int artifact_days = 0;  // 0 == keep downloaded artifacts forever
    int log_days = 0;       // 0 == keep logs forever
    bool operator==(const RetentionRules&) const = default;
};
struct RetentionTally {
    std::size_t files = 0;
    std::uint64_t bytes = 0;
    std::size_t failed = 0;  // old enough, but the removal didn't happen
};
struct RetentionReport {
    std::int64_t ran_at = 0;  // unix seconds; the preview's scan time too
    bool automatic = false;   // the launch run, rather than Delete now
    RetentionRules rules;
    RetentionTally artifacts;
    RetentionTally logs;
    std::size_t files() const { return artifacts.files + logs.files; }
    std::uint64_t bytes() const { return artifacts.bytes + logs.bytes; }
    std::size_t failed() const { return artifacts.failed + logs.failed; }
};

// The dry run: what the rules would remove right now, changing nothing
// and recording nothing. `now_seconds` is the wall clock unless a test
// names its own instant.
RetentionReport preview_retention(RetentionRules rules,
                                  std::int64_t now_seconds = 0);
// The real run. It records itself as the last run even when it found
// nothing, because "ran this morning, nothing was old enough" is the
// answer a reader checking the rule wants.
RetentionReport run_retention(RetentionRules rules, bool automatic,
                              std::int64_t now_seconds = 0);
// The last real run on this Mac, across launches. Empty when none has
// run, or when the record can't be read.
std::optional<RetentionReport> last_retention_report();
// The launch run, on its own thread, once. Both rules off means no
// thread and no scan, so the default launch doesn't touch the disk.
void run_retention_at_launch(RetentionRules rules);

}  // namespace api::disk_cache
