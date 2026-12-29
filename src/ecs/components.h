#pragma once
#include "../api/create_title.h"
#include "../api/generated_title_wait.h"

#include <tuple>

#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <array>
#include <atomic>
#include <unordered_set>
#include <unordered_map>
#include <deque>
#include <chrono>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <afterhours/src/core/base_component.h>
#include "../util/text_hash.h"
#include "../util/update_ready.h"
#include "../ui/image_markup.h"
#include "tab_find_state.h"
#include "../api/auth.h"
#include "../api/drafts_wire.h"
#include "../api/session_catalog.h"
#include "../api/backend_endpoints.h"
#include "../core/chat_provider_id.h"
#include "../api/client.h"
#include "../api/side_chats.h"
#include "../api/cold_catalog.h"
#include "memory_page.h"
#include "companion_container.h"
#include "companion_state.h"
#include "../api/issue_reporter.h"
#include "../api/outbox.h"
#include "../api/wire_clock.h"
#include "../settings.h"
#include "../search/find_memo.h"
#include "../native_menu.h"
#include "../ui/bulk_select.h"
#include "../ui/composer_queue.h"
#include "../ui/fold_menu.h"
#include "../ui/send_chords.h"
#include "../ui/menu_keys.h"
#include "ask_card.h"
#include "composer_escape.h"
#include "focus_routing.h"
#include "pane_layout.h"
#include "../core/tab_groups.h"
#include "../core/layout_tree.h"
#include "pane_zoom.h"
#include "inbox_sync_driver.h"
#include "../ui/snooze_custom_flow.h"
#include "../ui/artifact_library.h"
#include "../ui/catalog_boards.h"
#include "../ui/scroll_memory.h"
#include "transcript_cache.h"
#include "search_index_state.h"
#include "warm_state.h"
#include "transcript_ledger.h"
#include "sticky_prompt.h"
#include "stream_queue.h"
#include "send_routing.h"

#include "../core/surface_tabs.h"
#include "workspace_switcher.h"
#include "model_menu_cache.h"

namespace ecs {

// Which pane the transcript view is showing.
enum class LoadState {
    Idle,
    Loading,
    Loaded,
    Error,
};

// Which smart view / main pane is active. Home/Blocked/Review/Starred are
// digest-style views over the thread set; Chat means a session tab is open
// and the transcript is showing.
enum class SmartView {
    Home,
    Blocked,
    Review,
    Starred,
    Archived,
    Chat,
};

// What Esc means on THIS frame. Four systems used to poll the key
// independently, so one press closed the overlay AND dropped the transcript
// selection AND wiped the composer draft. EscapeSystem reads the key once and
// resolves it to a single intent (topmost thing wins); every other site reads
// the intent instead of the key.
enum class EscapeIntent {
    None,
    CloseArtifactViewer,
    ClosePalette,
    CloseBoardPanel,
    SidebarSearch,
    CloseContextMenu,
    CloseRename,
    CloseSpaceSettings,
    CloseConnectService,
    CancelShortcutRecording,
    CloseShortcuts,
    CloseBugReport,
    CloseMarkup,
    CloseCaptureHelper,
    CloseCompanion,
    CloseSettings,
    CloseFind,
    CloseSlashMenu,
    CloseModelPicker,
    ClosePlanPicker,
    CloseChangesPanel,
    CloseContextPopover,
    CloseFoldPicker,
    CloseNodePicker,
    CloseLaunchPicker,
    CloseDraftsPicker,
    DeclineAsk,
    StopTurn,
    ZoomOut,
    ClearTranscript,
};

enum class ActivateIntent {
    None,
    Palette,
    SidebarSearch,
    Settings,
    Ask,
    ListCursor,
    ContextMenu,
    BoardPanel,
};

// What Up/Down mean on THIS frame. Read once by ArrowSystem (arrow_system.h)
// and resolved by what owns the keyboard, so one keystroke moves one thing:
// the caret/history in a focused field, the transcript's scroll, or a list's
// selection. None = nothing may move (an overlay is up, or no arrow).
enum class ArrowIntent {
    None,
    Palette,
    SidebarSearch,
    TextField,
    Transcript,
    List,
    Ask,
    ContextMenu,
};

// The `collapsedFolders` sentinel under which a group's "Show N more" opt-in
// is recorded. Presence = the user asked for the whole list.
//
// It lives next to the set it is a key of, and not in the sidebar that builds
// it, because two things now write it: the sidebar's expander row, and the
// stress driver's `scrollall` scenario, which exists precisely to measure what
// that expander costs. A second spelling of the same string in the driver
// would be a scenario that silently stops expanding anything the day the
// sentinel changes -- the failure #147 describes, one field over.
//
// Written into a caller-owned buffer rather than returned by value: the
// sidebar asks this on the render path of every frame, and a std::set lookup
// that allocates its key first is a malloc per frame for a string that is the
// same string it was last frame.
inline const std::string& more_key(std::string_view key, std::string& scratch) {
    scratch.assign("__more_").append(key).append("__");
    return scratch;
}

// One transcript view: everything a pane knows about the thread it is showing.
//
// WHAT THIS REPLACES. Every field below used to sit directly on AppComponent,
// written as if there could only ever be one of it -- because for most of this
// app's life there could. Split view then arrived as a SECOND transcript
// rendered from the SAME fields, by moving `openSession` out to a local,
// moving `splitSession` in, rendering, and moving both back
// (main_pane_system.h, "SWAP app.openSession<->app.splitSession"). That worked
// only for as long as the second pane wanted nothing of its own: one find bar,
// one scroll-to-bottom latch, one load-older anchor, one in-flight fetch,
// shared between two panes looking at two different places.
//
// So the state is a VALUE, and a pane owns one. The single-pane app is
// `panes[0]` and nothing about it changed; the second pane is a second value,
// not a second code path. The swap is gone, and with it the class of bug where
// the pane you were not looking at wrote into the pane you were.
//
// WHAT IS NOT HERE, AND WHY. Three kinds of state stayed on AppComponent:
//
//   * The session LIST, the tab strip, the sidebar, the overlays. One of each
//     exists, and the tab strip is deliberately global -- one strip, and it
//     opens into the focused pane.
//   * Fold state (`expandedPiles`, `expandedMsgs`, `thinkingRows`). Keyed
//     by MESSAGE id, not by pane: "I opened this tool call" is a fact about
//     the message, and two panes showing one thread agreeing about it is the
//     behaviour you want rather than a bug.
//   * The composer's draft, its history and the scroll/follow latches. Already
//     per THREAD, in the bounded LRU at ecs/pane_state.h -- which is keyed by
//     pane AND thread, so two panes on one thread keep their own.
struct Pane {
    std::string layoutTabs;  // the strip node this pane draws, when it has one
    // The thread this pane is showing, and its transcript.
    std::string selectedId;
    // Where Escape goes back to when the new-thread surface is showing over a
    // thread and the box is empty. Empty means there is nothing behind it, and
    // an empty-box Escape then hands the keyboard back instead of closing
    // something that was never opened.
    std::string newThreadReturnId;
    int welcomePage = 0;  // this pane's place in the welcome tour
    std::optional<api::Session> openSession;
    model::TranscriptMutation transcriptMutation;
    // The same notes, kept in order for the layout ledger: several in one
    // frame (a streamed token is an append and an update) are applied as
    // steps rather than read as a lost base revision.
    model::TranscriptMutationLog transcriptMutationLog;

    void note_transcript_mutation(model::TranscriptMutationKind kind,
                                  std::size_t first, std::size_t count) {
        const std::uint64_t base = transcriptMutation.revision;
        transcriptMutation = {base, base + 1, kind, first, count};
        transcriptMutationLog.push(transcriptMutation);
        ++transcriptVersion;
        if (transcriptVersion == 0) transcriptVersion = 1;
    }

    void note_transcript_reset() {
        note_transcript_mutation(model::TranscriptMutationKind::Reset, 0,
                                 openSession ? openSession->messages.size() : 0);
    }

    void note_transcript_append(std::size_t first, std::size_t count) {
        note_transcript_mutation(model::TranscriptMutationKind::Append, first,
                                 count);
    }

    void note_transcript_prepend(std::size_t count) {
        note_transcript_mutation(model::TranscriptMutationKind::Prepend, 0,
                                 count);
    }

    void note_transcript_update(std::size_t first, std::size_t count = 1) {
        note_transcript_mutation(model::TranscriptMutationKind::Update, first,
                                 count);
    }
    LoadState transcriptState = LoadState::Idle;
    bool transcriptFromCache = false;
    int nextAutocompactPct = 0;
    std::string transcriptError;

    // Set by the tab system (or a split-open request) when a transcript
    // needs fetching; consumed by the loader.
    std::string requestOpenId;
    // Retry after a failed transcript fetch. An ordinary open may answer
    // from the memory cache, which is the very copy the banner is already
    // showing; this ask goes to the backend and keeps that copy on screen
    // while it waits.
    bool requestOpenBypassesCache = false;

    // Set to a session id ONLY when a thread is opened for the FIRST time (a
    // new tab) — NOT when switching to an already-open tab. The transcript
    // render pins the scroll to the bottom (newest message) while this matches
    // the open thread, then clears it once the content is laid out and pinned,
    // so a freshly-opened thread lands at the bottom exactly once. Switching
    // back to an existing tab leaves this empty, and that tab's parked
    // anchor (PaneState) is what preserves its scroll position.
    std::string scrollBottomPending;
    bool scrollTopPending = false;

    std::future<api::Result<api::Session>> transcriptFuture;
    bool transcriptPending = false;
    std::string transcriptPendingId;
    std::uint64_t transcriptPendingSince = 0;
    bool transcriptFetchWaitsForDisk = false;
    std::vector<std::future<api::Result<api::Session>>>
        supersededTranscriptFutures;

    // ==== Feature #1: never-beachball thread switch ======================
    // Per pane: two panes can each be mid-switch, and one spinner flag
    // between them showed the wrong pane's spinner.
    // The id of the thread whose transcript is CURRENTLY loading (async fetch
    // and/or async disk-cache read in flight), or empty when nothing is
    // loading. The RENDER side reads this to show a per-thread spinner: show
    // the spinner when transcriptState == Loading (already the signal) AND/OR
    // when transcriptLoadingId == the tab's session id. It is set IMMEDIATELY
    // (synchronously, ~0 cost) the instant a switch is requested, BEFORE any
    // heavy work, so the pane can paint a spinner on the very next frame while
    // the worker thread does the disk read + JSON parse + windowing off the UI
    // thread. Cleared when the fetch/disk result is applied (or dropped because
    // the user switched away again).
    std::string transcriptLoadingId;

    // A worker-thread disk-cache read of a transcript, polled like
    // transcriptFuture. On a MISS the loader USED to call
    // disk_cache::load_transcript() synchronously on the UI thread — opening +
    // JSON-parsing an up-to-690-message file, the exact beachball the owner hit.
    // Now that read runs on this future's worker thread; the loader polls it
    // (non-blocking wait_for(0)) and paints the stale copy when it lands, still
    // ahead of (or alongside) the network revalidate. std::optional inside the
    // Result: nullopt == cache miss (no stale copy to paint).
    std::future<std::optional<api::Session>> diskReadFuture;
    bool diskReadPending = false;
    std::string diskReadId;  // the thread the disk read targets
    std::uint64_t diskReadEpoch = 0;
    std::uint64_t askLoadStamp = 0;
    std::vector<std::future<std::optional<api::Session>>>
        supersededDiskReadFutures;

    bool accepts_disk_read(const std::string& id,
                           std::uint64_t completedEpoch,
                           std::uint64_t currentEpoch) const {
        return selectedId == id && completedEpoch == currentEpoch;
    }

    void supersede_disk_read() {
        if (diskReadFuture.valid())
            supersededDiskReadFutures.push_back(std::move(diskReadFuture));
        diskReadPending = false;
        diskReadId.clear();
        diskReadEpoch = 0;
    }

    void supersede_transcript_loads() {
        if (transcriptFuture.valid())
            supersededTranscriptFutures.push_back(std::move(transcriptFuture));
        supersede_disk_read();
        if (loadOlderFuture.valid())
            supersededLoadOlderFutures.push_back(std::move(loadOlderFuture));
        transcriptPending = false;
        transcriptPendingId.clear();
        transcriptPendingSince = 0;
        transcriptFetchWaitsForDisk = false;
        requestLoadOlder = false;
        loadingOlder = false;
        loadOlderPendingId.clear();
        emptyTailHistoryId.clear();
        anchorPending.clear();
        anchorPrevMsgCount = 0;
        stickyScrollPending.reset();
    }

    template<typename T>
    static void reap_ready(std::vector<std::future<T>>& futures) {
        futures.erase(
            std::remove_if(futures.begin(), futures.end(),
                           [](auto& future) {
                               if (!future.valid()) return true;
                               if (future.wait_for(std::chrono::seconds(0)) !=
                                   std::future_status::ready)
                                   return false;
                               (void) future.get();
                               return true;
                           }),
            futures.end());
    }

    void reap_superseded_loads() {
        reap_ready(supersededTranscriptFutures);
        reap_ready(supersededDiskReadFutures);
        reap_ready(supersededLoadOlderFutures);
    }

    // --- Memory-light transcript window (newest-N) ------------------------
    // Opening a thread fetches only the NEWEST N messages (see LoaderSystem's
    // kMessagesWindow) so you land at the bottom and the memory footprint stays
    // small; older messages load on demand. hasMoreOlder mirrors the loaded
    // Session's has_more_older so the RENDER side can show a "load older"
    // affordance at the top of the transcript. requestLoadOlder is a one-shot
    // flag the render side sets when the user scrolls to the top: the loader
    // services it by re-fetching the FULL transcript (no limit) and replacing
    // openSession->messages, preserving the open session. The socket
    // client reaches that transcript by paging backward; the loader
    // doesn't keep a cursor of its own (documented in loader_system.h).
    bool hasMoreOlder = false;
    bool requestLoadOlder = false;
    // The session this pane already paged backward for on its own,
    // because the opening window folded to no rows. One automatic ask
    // per open: the read is bounded, so a failure leaves its banner and
    // Retry on screen, and a history with nothing drawable leaves the
    // reader's control, instead of asking the same question every frame.
    // Switching the pane clears
    // it through supersede_transcript_loads, so a reopen asks again.
    std::string emptyTailHistoryId;
    // True while a full-transcript ("load older") fetch is in flight, so the
    // render side can show a spinner and the loader doesn't double-fire.
    bool loadingOlder = false;
    std::string loadOlderPendingId;
    std::future<api::Result<api::Session>> loadOlderFuture;
    std::vector<std::future<api::Result<api::Session>>>
        supersededLoadOlderFutures;
    // Scroll-anchor preservation for load-older: when older messages are
    // prepended, the content grows ABOVE the viewport, so the scroll offset
    // must be bumped by the added-above height to keep the user's view on the
    // same message (instead of snapping to the newly-loaded oldest). The loader
    // records the message COUNT + total content height at request time; the
    // render side, on the frame the new (larger) content is laid out, adds the
    // height delta to scroll_offset.y once, then clears the pending anchor.
    // anchorPending is the session id awaiting the offset bump (empty = none).
    std::string anchorPending;
    size_t anchorPrevMsgCount = 0;  // message count before the older load

    // ==== Find in conversation (Cmd+F) ===================================
    // A long thread is unsearchable without this: the sidebar's search finds
    // THREADS, and nothing finds a line inside the one you are reading.
    bool findOpen = false;
    //
    // Per pane, not per app: the two panes are two places in (possibly) two
    // conversations, and one tally counting both would name a match the reader
    // cannot see.
    std::string findQuery;
    int findIndex = 0;    // which match is current, 0-based
    hanabi::tab_find::MatchKey findCurrent;
    std::string findSyncedId;
    hanabi::tab_find::Entry findSynced;
    bool findFocusPending = false;
    int findCount = 0;    // matches on the last rendered frame (for "3 of 12")
    // Set when the current match changes; the transcript scrolls it into view
    // on the next frame it lays out, then clears this.
    bool findScrollPending = false;
    // The scroll entity and thread this pane last built a transcript into.
    // Pane structs travel with their strip when a layout materialises, so
    // this is the record that can tell a shifted cell from a settled one;
    // the reader's place itself parks in the view's PaneState.
    long long lastTranscriptEntity = -1;
    std::string lastTranscriptThread;
    std::uint64_t transcriptVersion = 1;
    hanabi::find_memo::Memo findMemo;
    // Pin prompt at top, per pane for the same reason find is: two panes
    // are two places in possibly two conversations, and each strip has to
    // name the turn under its own viewport. The pending jump carries the
    // row and id the reader pressed, so a mutation between the press and
    // the next layout can't send them to whatever took that index.
    model::StickyPromptMemo stickyPromptMemo;
    std::optional<model::StickyPrompt> stickyScrollPending;

    void note_transcript_change() { note_transcript_reset(); }

    // Is this pane showing a thread at all?
    bool has_thread() const { return openSession.has_value(); }
};

// Singleton: owns the API client and the whole app's data + view state.
struct AppComponent : public afterhours::BaseComponent {
    std::shared_ptr<api::Client> client;
    // Whose capabilities one conversation answers to (Client::client_for).
    // Null only when there's no client at all.
    [[nodiscard]] const api::Client* client_for(std::string_view id) const {
        return client ? client->client_for(id) : nullptr;
    }
    std::string backend_label;
    // The local endpoint file (or the one endpoint the environment
    // describes), which of them is live, and a switch the reader asked for.
    // The loader never sees a half-switched app: TabFlowSystem consumes the
    // request at the top of a frame, before anything reads the catalog.
    api::BackendSettings backendSettings;
    api::Config backendBaseConfig;
    std::string backendEndpointId = api::kMockEndpointId;
    std::string backendError;
    std::optional<std::string> requestBackendSwitch;
    // Butterfly gained or re-read a service, so discovery is stale. The
    // backend switch consumes this and rebuilds clients in place; the
    // sheet that saved the service never rebuilds anything itself.
    bool butterflyReloadRequested = false;
    // The Connect Service sheet (ecs/connect_service.h) and the one
    // Butterfly round trip it may have in flight. Reload lives here too,
    // because the Settings row can ask for it with no sheet up, and two
    // in-flight writes to one Butterfly would race its state either way.
    struct ConnectService {
        bool open = false;
        int kind = 2;  // templates in contract order; a local server is the usual ask
        // One draft per template, so looking at Muse doesn't cost the
        // reader the local address they already typed.
        std::array<std::string, 4> names{"Pelican", "Muse", "", ""};
        std::array<std::string, 4> urls{"", "http://127.0.0.1:18610/v1", "", ""};
        std::array<std::string, 4> models{"", "muse-spark", "", ""};
        std::string keyEnv, tokenEnv;
        std::string host, mintHost, verifier, appId;
        std::string proxyHost = "127.0.0.1", proxyPort = "10054";
        // The sheet's last answer, kept in the sheet rather than a toast:
        // a test that failed is only useful beside the fields that caused it.
        std::string status;
        bool statusOk = false;
        std::string notice;  // the Settings row's reload failure, if any
        int focusFrames = 0;
        int work = 0;  // 0 none, 1 test, 2 save, 3 reload
        std::future<std::pair<bool, std::string>> pending;
        void close() {
            // An async future blocks in its destructor, so a round trip
            // still in flight crosses the reset rather than freezing the
            // window on it.
            const std::string keptNotice = notice;
            const int keptWork = work;
            auto keptPending = std::move(pending);
            *this = ConnectService{};
            notice = keptNotice;
            work = keptWork;
            pending = std::move(keptPending);
        }
    };
    ConnectService connectService;
    std::string webBaseUrl;
    // Where a work-tracker id in a message points (from config
    // tracker_base_url / env HANABI_TRACKER_BASE_URL). Empty => ids in the
    // transcript are prose, not links.
    std::string trackerBaseUrl;
    std::string codeBaseUrl;

    // Session list. `sessions` is the hot half -- everything that isn't
    // archived, plus the archived rows something still reads every frame
    // (pins, attention Home still shows, a question parked, a brake,
    // a refusal, a row storage
    // refuses). The rest of the archive lives in `coldSessions`, packed
    // in a mapped file (api/cold_catalog.h), and surfaces hydrate the
    // rows they draw: Archived's page, a search's matches, one thread
    // somebody opened. At live scale the archive is about 98% of the
    // roots, so every per-delta walk -- counts, boards, notifications,
    // the search sync -- now costs the hot catalog rather than history.
    std::vector<api::SessionSummary> sessions;
    api::ColdCatalog coldSessions;
    // Side chats (api/side_chats.h): forks the reader keeps out of the
    // thread list. Their catalog rows live here instead of in
    // `sessions`, so every surface that lists, counts, searches or
    // searches-for threads leaves them out by construction rather than
    // by remembering to ask -- while a tab that names one, and the bar
    // on its parent, can still read its title and whether it's working.
    std::vector<api::side_chats::Record> sideChats;
    std::unordered_map<std::string, api::SessionSummary> sideChatRows;
    bool sideChatsLoaded = false;
    [[nodiscard]] const api::side_chats::Record* side_chat(
        const std::string& id) const {
        return api::side_chats::find(sideChats, id);
    }
    // Take side-chat rows out of a catalog on its way in, keeping the
    // newest copy of each. Called by both catalog doors -- a whole list
    // and a feed delta -- because a child that stayed hidden until the
    // next delta would be a worse surprise than one that never hid.
    void set_aside_side_chats(std::vector<api::SessionSummary>& rows) {
        if (sideChats.empty()) return;
        std::vector<api::SessionSummary> kept;
        kept.reserve(rows.size());
        for (api::SessionSummary& row : rows) {
            if (api::side_chats::holds(sideChats, row.id))
                sideChatRows[row.id] = row;
            else
                kept.push_back(std::move(row));
        }
        rows = std::move(kept);
    }
    // The reader changed their mind about filing one. The row this
    // client set aside goes straight back, and the loader's refresh
    // behind it settles where the catalog wants it.
    void keep_side_chat(const std::string& id) {
        api::side_chats::forget(sideChats, id);
        if (const auto held = sideChatRows.find(id); held != sideChatRows.end()) {
            if (std::none_of(sessions.begin(), sessions.end(),
                             [&](const api::SessionSummary& s) {
                                 return s.id == id;
                             }))
                sessions.push_back(held->second);
            sideChatRows.erase(held);
        }
        mark_session_catalog_changed();
    }
    [[nodiscard]] std::size_t catalog_size() const {
        return sessions.size() + coldSessions.size();
    }
    static bool row_is_archived(const api::SessionSummary& s) {
        return s.archive_override.value_or(s.state ==
                                               api::ThreadState::Archived ||
                                           s.server_archived_at_ms > 0);
    }
    // Archived and quiet. Anything a frame reads for its own sake stays
    // hot -- a pin, attention, work still running, a parked question
    // (the row's word or an attach's, whichever arrived), a brake, a
    // refusal, a row storage refuses -- and the rest is history a
    // surface can hydrate when somebody actually opens it.
    [[nodiscard]] bool row_is_cold_eligible(
        const api::SessionSummary& s) const {
        const auto asks = attachAsks.find(s.id);
        return row_is_archived(s) && !s.starred &&
               s.state != api::ThreadState::Running &&
               s.state != api::ThreadState::Attention && !s.asking &&
               (asks == attachAsks.end() || asks->second.empty()) &&
               !s.frozen && !api::session_modes_refuse_storage(s) &&
               attachRefusals.count(s.id) == 0;
    }
    [[nodiscard]] bool row_goes_cold(const api::SessionSummary& s) const {
        return s.parent_id.empty() && row_is_cold_eligible(s);
    }
    [[nodiscard]] bool child_goes_cold(const api::SessionSummary& s) const {
        // A child with no parent belongs to no fold and no roster, so
        // the file's parent index couldn't hand it back to anyone.
        return !s.parent_id.empty() && row_is_cold_eligible(s);
    }
    // A cold row as the app knows it now: the file holds the catalog's
    // answer, and filing and creation times learned since ride on top,
    // the way they ride on the hot rows when those answers land.
    void dress_cold(api::SessionSummary& s) const {
        const auto sp = sessionSpace.find(s.id);
        s.space_group =
            sp == sessionSpace.end() ? std::string() : "space:" + sp->second;
        const auto fo = webFolders.membership.find(s.id);
        s.web_folder = fo == webFolders.membership.end()
                           ? std::string()
                           : "folder:" + fo->second;
        if (const auto at = createdAt.find(s.id); at != createdAt.end())
            s.created_at = at->second;
        if (attachPausedIds.count(s.id) != 0) s.replies_paused = true;
    }
    template<typename Fn>
    void scan_cold(Fn&& fn) const {
        // By value: the file half unpacks each row for this scan alone,
        // and copying that summary again to dress it doubled the string
        // allocations of every archive walk that still takes summaries.
        coldSessions.scan([&](api::ColdCatalog::Entry e) {
            dress_cold(e.row);
            fn(e.row);
        });
    }
    // Move one archived row into its hot list, for a mutation or a
    // gesture that means somebody is looking at it. It stays hot until
    // the next whole catalog sorts it again. Both catalogs, because a
    // child the root catalog also names carries the mutation in both
    // copies or the two disagree.
    bool promote_cold(const std::string& id) {
        bool moved = false;
        if (std::none_of(sessions.begin(), sessions.end(),
                         [&](const auto& s) { return s.id == id; }))
            if (auto row = coldSessions.find(id)) {
                dress_cold(*row);
                coldSessions.erase(id);
                if (sessions.size() == sessions.capacity())
                    sessions.reserve(sessions.size() + 256);
                sessions.push_back(std::move(*row));
                ++sessionCatalogRevision;
                moved = true;
            }
        if (std::none_of(subagentSessions.begin(), subagentSessions.end(),
                         [&](const auto& s) { return s.id == id; }))
            if (auto row = coldChildren.find(id)) {
                coldChildren.erase(id);
                insert_hot_child(std::move(*row));
                bump_subagent_catalog_revision();
                moved = true;
            }
        return moved;
    }
    // A hot child joins the vector where the catalog put it, so the hot
    // half stays in catalog order and a fold only has to merge.
    void insert_hot_child(api::SessionSummary row) {
        if (subagentSessions.size() == subagentSessions.capacity())
            subagentSessions.reserve(subagentSessions.size() + 256);
        const auto at = std::upper_bound(
            subagentSessions.begin(), subagentSessions.end(),
            row.catalog_order,
            [](int order, const api::SessionSummary& s) {
                return order < s.catalog_order;
            });
        subagentSessions.insert(at, std::move(row));
    }
    LoadState listState = LoadState::Idle;
    std::string listError;
    // The list refresh has failed since it last succeeded, and the reader has
    // been told once (loader_system.h): one notice per failure streak, not
    // one per retry.
    bool listFailureNoticed = false;
    // Whether a LIVE list has ever landed this run. Rows shown before then
    // came from the disk, and a folder header says so.
    bool liveListSeen = false;

    // ==== The panes ========================================================
    // One transcript view per pane. `panes[0]` is the one that has always
    // existed; the rest are live only while `splitOpen`, which holds exactly
    // when `groupCount` is more than one. `focusedPane` is the one the
    // keyboard, the composer and the tab strip act on -- exactly one, always a
    // valid index.
    //
    // A SEQUENCE rather than two named members, so every site that services a
    // pane is a loop and cannot service one and forget the other. That
    // asymmetry is exactly what the old split block was: a second, simpler,
    // subtly different copy of the first pane's plumbing.
    std::deque<Pane> panes = std::deque<Pane>(2);
    // The document is the layout; the panes, the group count and the tab
    // entities are its visible leaves, rebuilt whenever it changes
    // (tab_model.h). It holds more than this client can draw -- columns,
    // groups, other windows, kinds from a newer build -- and drawing panes in
    // a row does not flatten any of it away.
    model::LayoutDocument layoutDocument = model::empty_layout_document();
    // Loaded but not drawn yet, which lasts only until tab flow's first
    // frame: until then the empty strip must not be read back into the
    // tree as though the reader closed everything.
    bool layoutDocumentPending = false;
    // The reader closed the last tab themselves. Only that empty document
    // may replace tabs on disk (layout_json.h); an empty one the app
    // arrived at on its own -- a switch, a launch that couldn't use the
    // saved layout -- is not an instruction to forget it.
    bool layoutEmptyIsReaders = false;
    int groupCount = 1;
    int visiblePaneCount = 1;  // top leaves plus selected Multiplex cells
    // Where the reader is standing in the layout (pane_zoom.h). The document
    // doesn't move when this does: the shell roots its frame at the semantic
    // node instead, so every pane, transcript and draft keeps its place.
    model::PaneZoomState paneZoom;
    // Either zoom switch, as the zoom system last read it. The tab model
    // stays free of the settings store -- headless tests link it alone --
    // so the answer lives here rather than being asked for where it's used.
    bool paneZoomEnabled = false;
    // The focused composer's draft, as Escape's ladder needs it. Written by
    // the composer that drew last frame, because the draft itself lives in
    // the pane-state store under a key only that composer knows.
    bool composerHasContent = false;
    int groupCountGrown = 1;
    model::SplitAxis splitAxis = model::SplitAxis::Horizontal;
    int focusedPane = 0;
    // Is more than one pane showing? Panes past the first are released when
    // they close (tab_model.h release_pane).
    bool splitOpen = false;
    // Where the divider sits, as the LEFT pane's share of the pane width.
    // Clamped to [kSplitMinRatio, kSplitMaxRatio] wherever it is written.
    float splitRatio = 0.5f;
    std::vector<float> paneShares;
    // A divider drag in flight. On the app rather than in a render-local static
    // for the reason every gesture in this app is: the widget is rebuilt every
    // frame, so the gesture cannot live in it.
    bool splitDragging = false;
    // A file drag hovering over the window: the pane it would land in, and
    // whether anything in it could stage (attachment_intake_system.h reads
    // AppKit's hover each frame; the main pane draws the highlight).
    int fileDropHoverPane = -1;
    bool fileDropHoverSupported = true;

    // One-shot: open this thread in a new pane beside the focused one (an open
    // thread is just shown). Empty = nothing asked.
    std::string requestSplitOpen;
    bool requestSplitOpenKeepsFocus = false;
    // One-shot: close the split (every pane merged back into one).
    bool requestSplitClose = false;
    // One-shot: toggle the split. The chord, the palette row and the menu item
    // all set this rather than each deciding for itself what a toggle means.
    bool requestSplitToggle = false;
    model::TileRequest requestTile = model::TileRequest::None;

    // The divider's limits live in settings.h next to clamp_split_ratio: the
    // drag clamps as it writes and the restore clamps as it reads, and two
    // copies of a limit drift.

    // Clamped, because focusedPane is written by clicks against a shell
    // frame and the panes are rebuilt from the document: the two agree
    // after TabFlowSystem's repair, and a reader that runs before it must
    // not be able to turn a stale index into a read past the deque. The
    // tab fuzz checks the raw index, so the clamp cannot hide the bug it
    // protects against.
    Pane& pane() { return panes[static_cast<size_t>(clamp_pane(focusedPane))]; }
    const Pane& pane() const {
        return panes[static_cast<size_t>(clamp_pane(focusedPane))];
    }
    [[nodiscard]] int clamp_pane(int index) const {
        return std::clamp(index, 0, static_cast<int>(panes.size()) - 1);
    }
    [[nodiscard]] bool any_find_open() const {
        for (const Pane& p : panes)
            if (p.findOpen) return true;
        return false;
    }
    // How many panes are actually showing: one, or all of them when split.
    size_t active_pane_count() const {
        // Cells of a selected Multiplex are live panes too: they load,
        // stream and take composers exactly as a top-level pane does.
        return std::min(panes.size(), static_cast<size_t>(std::max({visiblePaneCount, groupCount, splitOpen ? 2 : 1})));
    }

    // Which main-pane view is showing.
    SmartView view = SmartView::Home;

    // Async fetches in flight (polled by the loader system).
    std::future<api::Result<std::vector<api::SessionSummary>>> listFuture;
    bool listPending = false;
    // Creation times for the sidebar's Oldest-first order (created_at_walk.h).
    // `createdAt` is every answer learned, loaded once from disk on a real
    // backend; `createdAtRefused` is what the server could not answer this
    // run (not retried until relaunch); the revision moves whenever a row's
    // creation time does, so the sidebar's cached order re-sorts.
    std::unordered_map<std::string, std::int64_t, hanabi::TextHash, std::equal_to<>> createdAt;
    bool createdAtLoaded = false;
    std::unordered_set<std::string> createdAtRefused;
    std::uint64_t createdAtRevision = 1;
    using CreatedAtAnswers = std::vector<std::pair<std::string, std::int64_t>>;
    std::future<CreatedAtAnswers> createdAtFuture;
    bool createdAtPending = false;

    // --- Live events (SSE) — MULTI-thread background subscriptions --------
    // When the backend supports_events(), the loader keeps a POOL of live
    // subscriptions — one per thread in the transcript LRU hot set, with visible
    // panes admitted first — so inactive tabs do not keep one worker/socket each.
    // Fresh transcript data is written straight to the disk cache; switching to
    // a cold tab starts the existing async disk/network reload. Each pool entry owns its subscription handle + its own atomic
    // dirty flag (flipped by that thread's SSE worker) + last-event stamp; the
    // loader polls the flags on the UI thread, debounces, and refetches the
    // dirty thread(s) on worker futures. Orchards are opened when a tab
    // appears and reaped (off the UI thread) when its tab closes.
    // One open tab's live subscription. What its events cost depends on
    // whether a reader can SEE the thread:
    //   * on a pane: refetch what arrived since the newest row held, at most
    //     once a second while events keep coming;
    //   * behind another tab: events only mark it stale -- no fetch, no
    //     frame. It catches up (incrementally, from the cached copy) every
    //     15 s, and at once when it comes on screen.
    // It used to refetch a full 40-row window for every hidden tab every
    // second a run was live, persist it, and wake a frame on every display
    // callback while the debounce ran (cpu_audit `live5`).
    struct LiveSub {
        static constexpr std::chrono::milliseconds kShownDebounce{1000};
        static constexpr std::chrono::seconds kHiddenCatchUp{15};
        std::unique_ptr<api::EventSubscription> sub;
        std::shared_ptr<std::atomic<bool>> dirty =
            std::make_shared<std::atomic<bool>>(false);
        // Read by the event worker: only a shown thread's events wake a frame.
        std::shared_ptr<std::atomic<bool>> shownFlag =
            std::make_shared<std::atomic<bool>>(false);
        // The socket gave up inside its budget, or the server refused the
        // session for good. The live dot must not keep claiming it.
        std::shared_ptr<std::atomic<bool>> dead =
            std::make_shared<std::atomic<bool>>(false);
        // The terminal refusal itself, handed from the socket worker to
        // the loader. `dead` alone could only stop the live dot; it threw
        // away the server's reason, so a cached pane had nothing to show.
        std::shared_ptr<std::mutex> refusalMu = std::make_shared<std::mutex>();
        std::shared_ptr<std::string> refusal = std::make_shared<std::string>();
        bool refusalSeen = false;
        std::chrono::steady_clock::time_point lastRefetch{};
        std::chrono::steady_clock::time_point subscribedAt{};
        bool pending = false;  // a background refetch for this id is in flight
        bool shown = false, wasShown = false;
        std::future<api::Result<api::Session>> future;
        std::uint64_t askLoadStamp = 0;
        // Whether a refetch should start now -- also what wakes a frame for
        // it, so nothing redraws while a debounce or a catch-up waits.
        [[nodiscard]] bool refetch_due(std::chrono::steady_clock::time_point now) const {
            if (pending || !dirty->load()) return false;
            if (shown && !wasShown) return true;  // it just came on screen
            if (shown) return now - lastRefetch >= kShownDebounce;
            return now - std::max(lastRefetch, subscribedAt) >= kHiddenCatchUp;
        }
    };
    std::map<std::string, LiveSub> liveSubs;  // session id -> live subscription
    // Steady-clock ms of the last live event across ANY subscription (0=none),
    // set thread-safely by every sink; the status bar flashes a "live" dot from
    // it. Atomic so workers can write it.
    std::atomic<long long> lastEventMs{0};
    // Whether the OPEN thread currently has a live subscription (drives the
    // "live" status indicator's connected state). Recomputed each frame.
    bool openThreadLive = false;

    // The catalog's own liveness (ecs/warm_state.h): one feed while the app
    // is active, a poll that becomes a reconcile while it delivers, and
    // the speculative readers a landed catalog sets going.
    std::shared_ptr<model::CatalogFeedState> catalogFeed =
        std::make_shared<model::CatalogFeedState>();
    std::unique_ptr<api::EventSubscription> catalogFeedSub;
    const api::Client* catalogFeedClient = nullptr;
    std::shared_ptr<model::WarmState> warmState = std::make_shared<model::WarmState>();
    bool appWasActive = false;
    bool appActiveKnown = false;
    double lastCatalogReadBegan = 0;  // steady seconds, 0 = none yet
    double lastLocalStoreCheck = 0;   // steady seconds; see drive_local_store
    double lastEventRefresh = 0;
    // What search says about its own coverage, written by the loader.
    std::string searchIndexingLine;

    // Phase X: the LRU transcript cache, sized by the reader. On a cache
    // HIT the loader sets openSession synchronously (no fetch, no Loading
    // flash); on a MISS it takes the async get_session path and inserts the
    // result. The two counts are the only growth point.
    model::TranscriptCache transcriptCache;
    bool cacheWipeReported = false;
    std::uint64_t cacheWipeReclaimedBytes = 0;

    // The one road from the stored counts to the cache that holds the
    // transcripts. Setup calls it before the warm open, and the loader
    // calls it each frame, so a change in Settings shrinks the cache the
    // reader already has instead of waiting for the next launch.
    void sync_transcript_cache_limits() {
        transcriptCache.set_limits(
            Settings::get().get_transcript_cache_threads(),
            Settings::get().get_transcript_cache_messages());
    }

    // The same road for the message index ceiling. Setup calls it
    // before the first drive, and the shared drive calls it each frame,
    // so Settings, an import and a reload all reach the live index
    // without any of them owning the feeder.
    void sync_message_index_limit() {
        searchIndex.set_byte_budget(static_cast<std::size_t>(
            Settings::get().get_message_index_bytes()));
    }

    void clear_transcript_cache() {
        transcriptCache.clear();
        for (auto& pane : panes) pane.supersede_disk_read();
    }

    // Set by the list system to request a (re)load; consumed by loader.
    bool requestListRefresh = true;
    // Set by the sidebar when a row is clicked (a thread to open in a tab);
    // consumed by TabFlowSystem which opens/focuses the tab.
    std::string requestOpenTab;
    // A shortcode link's read (api/shortcode.h): the code, the web page to
    // fall back to, the resolver's answer; and what this run already learned.
    std::string shortcodeCode;
    std::string shortcodeUrl;
    std::future<std::string> shortcodeFuture;
    std::map<std::string, std::string> shortcodeResolved;
    int requestOpenTabPane = -1;
    // One-shot: the + on a chat provider's sidebar section, and the
    // Delete chat row in one of its chats' menus. The loader owns both,
    // because the catalog and the tabs have to move in the same pass as
    // the store.
    std::string requestNewChatProvider;
    std::string requestDeleteChat;
    bool requestOpenTabKeep = false;
    bool requestOpenTabPin = false;
    bool subagentSidebarOpen = false;
    bool subagentSidebarSeeded = false;
    bool requestSubagentRefresh = false;
    bool subagentListPending = false;
    LoadState subagentListState = LoadState::Idle;
    std::string subagentListError;
    // Children split the way roots split. About half the twenty
    // thousand the cap admits were archived at live scale, and every
    // per-delta walk paid for them -- boards, counts, notifications,
    // the search sync, the summary index -- even though an archived
    // child is silent in all of them. What actually reads one hydrates
    // it: a fold somebody opened (the file's parent index answers the
    // count without that), a roster walking through it to live work
    // below, the sub-agent list while it's open, search, the palette,
    // the Nodes pane, or one thread somebody named.
    std::vector<api::SessionSummary> subagentSessions;
    api::ColdCatalog coldChildren;
    int childOrderHead = 0;  // a delta's new child joins the head
    [[nodiscard]] std::size_t child_catalog_size() const {
        return subagentSessions.size() + coldChildren.size();
    }
    std::uint64_t subagentCatalogRevision = 1;
    std::future<api::Result<std::vector<api::SessionSummary>>>
        subagentListFuture;
    // The measured account has one parent with more than 2,000 children,
    // before every other parent is counted. Twenty thousand summaries is
    // still a hard resident bound, and the client asks in recency order so
    // a larger account loses its oldest children rather than its live ones.
    static constexpr std::size_t kMaxSubagentSessions = 20000;

    void replace_subagent_sessions(
        std::vector<api::SessionSummary> replacement) {
        set_aside_side_chats(replacement);
        childOrderHead = 0;
        std::vector<api::SessionSummary> hot, cold;
        // Exact capacities, counted first: a hot vector that doubles
        // past the live children keeps the archive's worth of empty
        // summaries, which is most of what this split was for.
        std::size_t coldCount = 0;
        int order = 0;
        for (auto& row : replacement) {
            row.catalog_order = order++;
            coldCount += child_goes_cold(row);
        }
        cold.reserve(coldCount);
        hot.reserve(replacement.size() - coldCount);
        for (auto& row : replacement)
            (child_goes_cold(row) ? cold : hot).push_back(std::move(row));
        replacement.clear();
        replacement.shrink_to_fit();
        coldChildren.replace_rows(std::move(cold));
        subagentSessions = std::move(hot);
        bump_subagent_catalog_revision();
    }

    void clear_subagent_sessions() {
        if (subagentSessions.empty() && coldChildren.empty()) return;
        subagentSessions.clear();
        coldChildren.clear();
        bump_subagent_catalog_revision();
    }
    // Look up a summary by id (for tab labels, row rendering).
    const api::SessionSummary* find_summary(const std::string& id) const {
        // A side chat somebody named -- its tab, its parent's bar -- reads
        // the row the catalog set aside. Listing surfaces walk `sessions`
        // and never come through here, so this can't put it back in one.
        if (const auto side = sideChatRows.find(id);
            side != sideChatRows.end() && side_chat(id) != nullptr)
            return &side->second;
        // Search hits, rail dots, tabs and palette parents all ask this;
        // a linear scan made a broad cached search quadratic. Revisions
        // cover replacement, while pointers stay valid for in-place edits.
        if (summaryIndexSessionRevision_ != sessionCatalogRevision ||
            summaryIndexChildRevision_ != subagentCatalogRevision) {
            summaryIndex_.clear();
            summaryIndex_.reserve(sessions.size() + subagentSessions.size());
            for (const auto& s : subagentSessions) summaryIndex_[s.id] = &s;
            for (const auto& s : sessions) summaryIndex_[s.id] = &s;
            summaryIndexSessionRevision_ = sessionCatalogRevision;
            summaryIndexChildRevision_ = subagentCatalogRevision;
        }
        const auto it = summaryIndex_.find(id);
        if (it != summaryIndex_.end()) return it->second;
        // One archived thread somebody named -- a tab, a link, a search
        // hit -- hydrates into a small cache. The cache empties whenever
        // the catalog moves, so it can never answer with a stale row,
        // and a frame that names a handful of tabs pays for a handful.
        if (coldHydratedRevision_ != sessionCatalogRevision ||
            coldHydratedChildRevision_ != subagentCatalogRevision ||
            coldHydratedGeneration_ != coldSessions.generation() ||
            coldHydratedChildGeneration_ != coldChildren.generation()) {
            coldHydratedRevision_ = sessionCatalogRevision;
            coldHydratedChildRevision_ = subagentCatalogRevision;
            coldHydratedGeneration_ = coldSessions.generation();
            coldHydratedChildGeneration_ = coldChildren.generation();
            coldHydrated_.clear();
            coldHydratedIndex_.clear();
        }
        if (const auto held = coldHydratedIndex_.find(id);
            held != coldHydratedIndex_.end())
            return held->second;
        auto row = coldSessions.find(id);
        if (row) dress_cold(*row);
        // A child wears no dressing: the hot catalog doesn't file
        // children in Spaces or folders either, and a hydrated copy
        // that did would disagree with the vector it came from.
        if (!row) row = coldChildren.find(id);
        if (!row) return nullptr;
        coldHydrated_.push_back(std::move(*row));
        const api::SessionSummary* out = &coldHydrated_.back();
        coldHydratedIndex_[id] = out;
        return out;
    }
    mutable std::deque<api::SessionSummary> coldHydrated_;
    mutable std::unordered_map<std::string, const api::SessionSummary*>
        coldHydratedIndex_;
    mutable std::uint64_t coldHydratedRevision_ = 0;
    mutable std::uint64_t coldHydratedChildRevision_ = 0;
    mutable std::uint64_t coldHydratedGeneration_ = 0;
    mutable std::uint64_t coldHydratedChildGeneration_ = 0;
    mutable std::unordered_map<std::string_view, const api::SessionSummary*>
        summaryIndex_;
    mutable std::uint64_t summaryIndexSessionRevision_ = 0;
    mutable std::uint64_t summaryIndexChildRevision_ = 0;

    // Legacy tab fields, cleared when tab flow materialises the document
    // on its first frame. No catalog state gates that restore.
    std::vector<std::string> restoreTabIds;
    std::string restoreTabLayout;
    // What each pane was showing at quit, for the legacy record above.
    int restoreFocusedPane = 0;
    std::vector<std::string> restorePinnedIds;
    std::string restoreActiveId;
    bool restoreDone = false;

    // ---- Interaction state (Phases I/J/K) — pre-staged here so each system
    // owns only its own file and never races on this shared component. ----

    // Phase I (sidebar): per-folder collapse state (folder key -> collapsed),
    // a global fold-all flag, and the live search query. The sidebar system
    // reads/writes these; empty query = show everything.
    std::set<std::string> collapsedFolders;
    // Parents whose children are showing beneath them in the list, by the
    // PARENT'S id -- the list reorders on every message, so a position would
    // fold a different thread than the one the reader opened.
    std::vector<std::string> expandedParents;
    // Bumped whenever expandedParents changes, so the drawn-row sequence
    // (parents plus unfolded children) is rebuilt only then.
    std::uint64_t expandedRevision = 1;
    // The saved view the shelf has lit, by the store's id ("" = home). The
    // five built-in views map onto SmartView; a user-saved view is only
    // reachable through this.
    std::string savedViewId;
    // The built-in panel carving the list, by registry id. A saved view
    // stands on the panel it was saved from, so this stays set under one.
    std::string sidebarPanel = "home";
    // The workspace folder a saved view is made against ("" = any). hanabi
    // has no workspace picker yet, so this is empty until one exists; kept
    // as the seam the saved-view model expects.
    std::string currentWorkspace;
    // Section folds come from Settings and go straight back there; nothing
    // starts collapsed just for being new.
    bool foldersDefaultCollapsedSeeded = true;
    // The list options menu's Automations switch (the reference's
    // showAutomation): whether threads an automation started are listed.
    // Off by default and never persisted.
    bool showAutomation = false;
    // How many unpinned automation-born threads that switch governs; the
    // sidebar's bucket pass writes it, the menu reads it.
    int automationCount = 0;
    bool foldAllFolders = false;
    std::string searchQuery;
    std::string sidebarGroupingOverride;  // Go to Space, unwritten

    // Phase I: request to toggle a thread's starred flag (set by sidebar row,
    // consumed by whichever system owns the summary mutation).
    std::string requestToggleStar;
    std::string requestSetStarId;
    bool requestSetStarTo = false;

    // Request to flip a thread's machine-local archive overlay, set by the row
    // menu and applied by the sidebar — the same one-writer arrangement the
    // star toggle uses, so the sessions vector still has exactly one mutator.
    std::string requestToggleArchive;
    struct Bulk {
        bool selecting = false;
        hanabi::bulk::Selected selected;
        std::string anchor;
        std::string lastOpened;
        hanabi::bulk::Outcomes outcomes;
        hanabi::bulk::Phase phase = hanabi::bulk::Phase::Idle;
        std::optional<hanabi::bulk::Action> action;
        std::deque<std::string> pending;
        struct InFlight {
            std::string id;
            std::future<hanabi::bulk::Outcome> future;
        };
        std::vector<InFlight> inflight;
        std::vector<std::string> undoIds;
        std::optional<hanabi::bulk::Action> request;
        bool requestRecheck = false;
        bool requestEnd = false;
        const char* endReason = "";
        bool moveMenuOpen = false;
        static constexpr int kWidth = 4;
    } bulk;
    std::vector<std::string> bulkVisibleOrder;
    std::vector<std::string> bulkVisibleOrderShown;
    std::string requestSetArchiveId;
    bool requestSetArchiveTo = false;
    // Request to silence (or un-silence) a thread on this machine. Same
    // one-writer arrangement as the star: the sidebar owns the sessions vector.
    std::string requestToggleMute;
    int requestTonePreview = 0;
    bool requestSettingsReapply = false;

    hanabi::inbox_sync::Driver inbox;
    std::string requestSnoozeCustom;
    std::optional<hanabi::snooze_custom::Pending> snoozeCustomPending;

    void on_client_replaced() {
        inbox.on_client_replaced();
        requestSnoozeCustom.clear();
    }
    [[nodiscard]] bool snooze_available() const { return inbox.available(client.get()); }
    [[nodiscard]] bool snooze_busy(const std::string& id) const { return inbox.busy(id); }
    [[nodiscard]] std::optional<hanabi::inbox_sync::Entry> snooze_of(const std::string& id) const {
        return inbox.store.get(id);
    }

    // ==== Sidebar manual row order (drag-to-reorder) ======================
    // Folder key -> that folder's PINNED PREFIX of session ids. What the order
    // MEANS, and why it is not a re-sort, is written up on
    // ecs::model::apply_row_order. Seeded from Settings on the first render and
    // written straight back on every drop, so it is machine-local and durable
    // in the same way mute and star are.
    std::map<std::string, std::vector<std::string>> rowOrder;
    bool rowOrderSeeded = false;
    // Bumped whenever rowOrder changes, so the drawn-row sequence (which
    // follows the manual order) is rebuilt then and only then.
    std::uint64_t rowOrderRevision = 1;
    // One-shot: forget a folder's manual order (the row menu's "Reset order").
    std::string requestResetRowOrder;

    // The row drag in flight. Written only by the sidebar.
    struct RowDrag {
        std::string sessionId;   // empty == nothing is being dragged
        std::string folderKey;   // a drag never leaves its own folder
        size_t fromIndex = 0;    // where the row sits in the rendered band
        size_t dropIndex = 0;    // where it would land, recomputed each frame
        // Screen y of the drop line, taken from the rendered band's geometry
        // so the line the user sees and the slot they get are one number.
        float lineY = 0.0f;
        bool live = false;       // past the press-drag threshold
        // The group's rows in rendered order, captured while they render; the
        // drop rewrites this list rather than re-deriving it. Bounded by the
        // group's render cap, not by the folder's size.
        std::vector<std::string> visibleIds;
    };
    RowDrag rowDrag;

    // Transcript: which TOOL PILES are expanded. Consecutive tool-role messages
    // collapse into one "N tool calls" summary row (like the website); the
    // set holds the pile keys (first tool msg id) the user has expanded. Default
    // collapsed — keeps a tool-heavy thread scannable and bounds render cost.
    std::set<std::string> expandedPiles;
    std::set<std::string> expandedStretches;
    unsigned stretchEpoch = 1;

    // Transcript: which tool rows the reader has explicitly CLOSED, against a
    // fold mode that would otherwise open them. The two sets are overrides on
    // top of the per-session mode (src/ui/fold_menu.h): closed wins, then
    // opened, then the mode's own answer. Picking a mode clears both, so
    // "Expand all" means all and not "all except the four I closed".
    std::set<std::string> collapsedPiles;

    // Transcript: which long assistant messages the user has expanded. A very
    // tall body is capped at a fold height with a "Show N more lines" toggle
    // (keeps a huge pasted log/diff from dominating the pane AND bounds the
    // rendered vertex/entity count — a long message no longer blows up RAM).
    // The set holds the message ids that are expanded; default folded.
    std::set<std::string> expandedMsgs;
    std::uint64_t findFoldVersion = 1;

    // Transcript: the reader's own answers for thinking and delivery rows,
    // over each kind's standing default. They used to share an expanded-only
    // set, which couldn't say "closed" once a default opened a kind, and
    // let a delivery key collide with a thinking message id.
    hanabi::fold::RowOverrides thinkingRows;
    hanabi::fold::RowOverrides deliveryRows;
    // Messages showing their markdown source instead of the drawn reply,
    // keyed by session and message. A reading choice for this showing,
    // never a setting.
    std::set<std::string> rawMsgs;
    // Notices and ask records the reader opened.
    std::set<std::string> expandedNotices;
    // Transcript: which compaction dividers the reader has opened to read the
    // summary standing in for the earlier messages. Same key rule.
    std::set<std::string> expandedCompaction;

    // Home: which shelves are folded shut, by shelf KEY (not label). Seeded
    // from settings at startup and written back on every toggle, so a folded
    // shelf survives relaunch.
    std::set<std::string> collapsedShelves;

    // Phase K (settings/composer): settings overlay visibility + the theme
    // currently selected in the panel ("dark"/"light"/"system"); composer
    // open state + its draft text for kicking off a new task.
    // Settings is a TAB (surface_tabs.h): this is the derived fact "the
    // focused pane is showing it", recomputed every frame from the pane's
    // selected id, and the rect it was given to draw in. Every reader that
    // used to toggle the sheet now opens or closes the tab instead.
    bool showSettings = false;
    float settingsHostX = 0.0f;
    float settingsHostY = 0.0f;
    float settingsHostW = 0.0f;
    float settingsHostH = 0.0f;
    // The Browser panes the shell actually drew this frame, and the room
    // each one left under its navigation row. The shell records them for
    // the reason it records the Settings host: it knows the exact card it
    // gave a leaf, mini cells included, so a native view can't disagree
    // with the card around it. The mount pass later in the frame adds
    // every other open Browser tab at zero size, which is what keeps a
    // background page loaded instead of reloading it on every tab switch.
    struct WebHost {
        std::string tabId;
        // The shell's pane number, mini cells included. A press in the
        // page names its mount, and this is how that becomes pane focus.
        int pane = -1;
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    };
    std::vector<WebHost> webHosts;
    // What the native host said about each mounted page at the top of this
    // frame, by mount key, read once rather than once per pane. The address
    // is the host's redacted one: scheme, host and path, never a query.
    struct WebMountState {
        std::string url;
        std::string error;
        bool canBack = false;
        bool canForward = false;
    };
    std::map<std::string, WebMountState> webMountStates;
    // The Multiplex grid picker drew this frame. Its state belongs to the
    // tab bar, but a native page would stand over it, so the mount pass
    // that runs afterwards needs the one fact.
    bool gridMenuOpen = false;
    // What the mount pass asked the native host for last frame, and how
    // many of those pages had a drawn pane to stand in. -1 means the pass
    // took its ordinary-launch shortcut. A headless run has no window for a
    // view to load in, so this is the only honest thing a script can say
    // about background tabs staying mounted.
    int webMountsRequested = -1;
    int webMountsHosted = 0;
    // The native views actually standing in the main window this frame:
    // pages and plugin placements with room, once the visibility rule and
    // the toast have had their say. Picture in picture isn't here, since
    // it's another window and can't cover anything this one draws. The
    // toast reads these to stand where no subview does.
    struct NativeViewRect {
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    };
    std::vector<NativeViewRect> nativeViewRects;
    // Views the mount pass gave up because the toast fit nowhere clear of
    // them, and where the toast itself last drew. Both are frame state a
    // script has to be able to ask about: a bar under a page looks exactly
    // like a bar that isn't there.
    int toastHiddenNativeViews = 0;
    NativeViewRect toastRect;
    std::string settingsPane;
    std::string settingsRoute;
    std::string settingsQuery;
    // Settings > Commands > Saved templates: the two fields of a template
    // being written, and why the last Save was refused ("" = it was not).
    std::string templateNameDraft;
    std::string templateTextDraft;
    std::string templateNotice;
    // Settings > Memory (memory_page.h): the folder, the open file, requests.
    MemoryPage memory;
    // The viewer's Sensitive-mode rollout gate (read once, memory_system.h)
    // and the New Thread choice it unlocks: let the agent ASK to switch the
    // thread to the sensitive policy (the reference's 0.8.3).
    enum class Gate { Unknown, Admitted, Denied };
    Gate sensitiveGate = Gate::Unknown;
    bool sensitiveGateAsked = false;
    std::future<api::Result<nlohmann::json>> sensitiveGateFuture;
    bool newThreadSensitiveAsk = false;
    // The New Thread choice to be born Sensitive (the reference's
    // pendingSensitiveBirth): the first message runs under the policy.
    // Exclusive with the reserve above -- a born thread has nothing to add.
    bool newThreadBornSensitive = false;
    // The New Thread page's optional "Thread name" (Issues iss-xxxx). It rides
    // the next create and is cleared only when that create made a thread, so
    // a refused create keeps what was typed for the retry.
    std::string newThreadName;
    // The New Chat Space pill's staged choice ("" = Personal), and its
    // searchable panel. One panel at a time, in the pane that opened it.
    std::string newThreadSpaceId;
    bool newChatSpacePickerOpen = false;
    int newChatSpacePickerPane = -1;
    std::string newChatSpaceQuery;
    std::string newThreadHarness;
    std::string newThreadSelection;
    bool newThreadFast = false;
    std::string newThreadFolderId;
    bool folderPopoverOpen = false;
    bool optionsPopoverOpen = false;
    // The transcript selection the composer's "Add to chat" chip would add
    // (iss-xxxx): a copy, because the press on the chip drops the selection.
    std::string chatSelection;
    int chatSelectionGrace = 0;
    // Pins and archives on their way to the server (iss-xxxx). The local
    // overlay has already moved; this only carries the act to the web app
    // and the session, off the frame. A refusal leaves the local mark and
    // says the server did not take it.
    struct OverlayWrite {
        bool pin = true;  // false = archive
        std::string id;
        bool on = false;
        std::optional<bool> prior;  // archive: the overlay before the gesture
        std::future<api::Result<bool>> future;
    };
    // Archive writes, one per session in flight (the reference's D123456789):
    // a newer intent waits here, REPLACING an older waiting one, so Archive
    // then Unarchive cannot land the stale archive last.
    std::map<std::string, std::pair<bool, std::optional<bool>>> archiveWaiting;
    std::vector<OverlayWrite> overlayWrites;
    std::vector<std::tuple<bool, std::string, bool>> overlayWriteQueue;
    // Pins read back from the web (api/pins_wire.h; iss-xxxx): polled every
    // minute. `serverKnown` is what the server has demonstrably seen,
    // `unlanded` the pins this Mac asked for that have not landed (they
    // outrank an answer computed before the gesture, and are retried), and
    // the arranged order -- written only once it has been READ.
    struct PinSync {
        std::set<std::string> serverKnown;
        std::map<std::string, bool> unlanded;
        std::set<std::string> failToasted;
        std::vector<std::string> order;
        bool orderRead = false;
        double at = -1.0;
        std::set<std::string> asked;
        std::future<api::pins::Read> future;
        std::size_t localOnly = 0;
        api::pins::Reach reach = api::pins::Reach::Unknown;
        int reachStatus = 0;
        // The one-shot carry in progress: ids written, and whether any was
        // refused (then it is not marked done, and runs again next launch).
        std::set<std::string> migrating;
        bool migrationAsked = false, migrationFailed = false;
        [[nodiscard]] std::optional<std::string> note() const {
            return api::pins::sync_note(reach, reachStatus, localOnly);
        }
        std::optional<std::vector<std::string>> orderPending;
        std::future<api::Result<bool>> orderFuture;
    } pinSync;
    void queue_pin_write(const std::string& id, bool pinned) {
        // A provider chat's pin and archive are this Mac's own. Queuing
        // one here wouldn't send it anywhere -- the router intercepts
        // the write -- but the pin sync would then count it as known to
        // the server, and its next reconcile would drop a pin the
        // server never named.
        if (api::chat_provider::is_id(id)) return;
        overlayWriteQueue.emplace_back(true, id, pinned);
        pinSync.unlanded[id] = pinned;
        // The arranged order follows a pin made here (the web's after_pin /
        // after_unpin) -- only once it has been read and only when one exists.
        if (pinSync.orderRead && !pinSync.order.empty()) {
            pinSync.order = pinned ? api::pins::after_pin(pinSync.order, id)
                                   : api::pins::after_unpin(pinSync.order, id);
            pinSync.orderPending = pinSync.order;
        }
    }
    // A drag in the PINNED section: the new arrangement goes to the web too,
    // once the stored one has been read.
    void note_pin_arrangement(const std::vector<std::string>& ids) {
        if (!pinSync.orderRead) return;
        // The arranged order goes to the web app in a JSON body, so
        // local chats standing in Pinned don't ride along in it.
        std::vector<std::string> served;
        for (const std::string& id : ids)
            if (!api::chat_provider::is_id(id)) served.push_back(id);
        pinSync.order = api::pins::normalize(served);
        pinSync.orderPending = pinSync.order;
    }
    void queue_archive_write(const std::string& id, bool archived) {
        if (api::chat_provider::is_id(id)) return;  // see queue_pin_write
        overlayWriteQueue.emplace_back(false, id, archived);
    }
    // The overlay before an archive gesture, so a refused write can put it
    // back (set by the single archive writer, read when the write is queued).
    std::map<std::string, std::optional<bool>> archivePrior;
    // The viewer's web-app folders (api/folders_wire.h): the carve, read on
    // launch and every ten minutes, and stamped on the catalogue as
    // `web_folder`. Writes (create / rename / delete / file) are queued as
    // WebFolderOps and carried off the frame; each one re-reads the carve
    // when it lands, so the sidebar shows the server's answer.
    api::folders::Carve webFolders;
    double webFoldersAt = -1.0;
    std::future<api::Result<api::folders::Carve>> webFoldersFuture;
    struct WebFolderOp {
        enum class Kind { Create, Rename, Delete, File } kind = Kind::File;
        std::string id;       // folder id (Rename/Delete/File target; "" = out)
        std::string name;     // Create/Rename; Delete: the name, for the undo
        std::string session;  // File, or Create-then-file
        // Create: threads to file into it once it exists (the undo of a
        // delete); Delete: who was in it, for that undo.
        std::vector<std::string> members;
    };
    // The last folder deleted, for the toast's Undo (ten seconds, like every
    // undo here): its name and members. Undo makes a NEW folder of that name
    // and files the members back -- the server nulls a deleted folder's
    // placements, so there is no id to reinstate. A member filed somewhere
    // else since is left where it is: undo must not overwrite newer work.
    struct DeletedFolder {
        std::string name;
        std::vector<std::string> members;
    };
    std::optional<DeletedFolder> folderUndo;
    std::vector<WebFolderOp> webFolderQueue;
    struct WebFolderInFlight {
        WebFolderOp op;
        std::future<api::Result<std::string>> future;  // "" or the server's refusal
    };
    std::vector<WebFolderInFlight> webFolderOps;
    void apply_web_folders(std::vector<api::SessionSummary>& rows) const {
        for (auto& s : rows) {
            const auto it = webFolders.membership.find(s.id);
            s.web_folder = it == webFolders.membership.end() ? std::string() : "folder:" + it->second;
        }
    }
    // Link-preview cards (api/link_preview.h; reference_gaps.md D53): what each
    // diff / task / issue reference resolved to, the fetches out, and which
    // message strips are showing every card. `revision` moves when a card
    // that is drawn changes, so the transcript re-measures.
    struct LinkPreviews {
        std::map<std::string, api::link_preview::Entry> entries;
        struct Pending {
            api::link_preview::Ref ref;
            std::future<std::pair<api::Result<std::optional<api::link_preview::Card>>, int>> f;
        };
        std::vector<Pending> pending;
        std::vector<api::link_preview::Ref> wanted;
        std::map<std::string, std::string> scanned;  // pane -> what was scanned
        double rescanAt = 0.0;
        std::uint64_t revision = 0;
        std::set<std::string> expanded;
    };
    LinkPreviews linkPreviews;
    // The cards a message's text earns, in the order written (a dictionary
    // read per reference; nothing is fetched here).
    std::vector<api::link_preview::Card> link_cards(const std::string& text) const {
        std::vector<api::link_preview::Card> out;
        if (linkPreviews.entries.empty()) return out;
        for (const auto& r : api::link_preview::refs_in(text))
            if (const auto it = linkPreviews.entries.find(r.id);
                it != linkPreviews.entries.end() && it->second.card)
                out.push_back(*it->second.card);
        return out;
    }
    // A newer build waiting on a restart (util/update_ready.h; D44): the
    // watch, when it was last checked, and whether the strip is up.
    hanabi::update_ready::Watch updateWatch;
    double updateCheckedAt = -1.0;
    bool updatePending = false;
    bool requestUpdateBanner = false;
    bool updateRestartRequested = false;  // scripted builds record it, never act
    // A thread being moved between Spaces (row menu > Move to Space, the
    // reference's refile): the request, and the move in flight. On success
    // the local filing moves at once; the next index walk confirms it.
    std::string requestRefileId;
    std::string requestRefileSpace;  // "" = out of every Space
    struct RefileInFlight {
        std::string id, space;
        std::future<api::Result<bool>> future;
    };
    std::vector<RefileInFlight> refiles;
    // Which Space each session is filed in (spaces_wire.h's index walk, in
    // memory_system.h), applied to the catalogue as `space_group` so the
    // sidebar can section by Space. Re-walked every ten minutes.
    std::unordered_map<std::string, std::string, hanabi::TextHash, std::equal_to<>> sessionSpace;
    std::future<api::Result<std::vector<std::pair<std::string, std::string>>>> spaceIndexFuture;
    double spaceIndexAt = -1.0;
    void apply_space_filing(std::vector<api::SessionSummary>& rows) const {
        for (auto& s : rows) {
            const auto it = sessionSpace.find(s.id);
            s.space_group = it == sessionSpace.end() ? std::string() : "space:" + it->second;
        }
    }
    // Space settings (api/space_manage.h; ecs/space_settings_system.h;
    // reference_gaps.md D10): one Space's sheet -- name, icon, visibility, the
    // roster with role and remove, add by name, leave, archive.
    struct SpaceSettings {
        bool open = false;
        std::string spaceId;
        std::string name, emoji;  // the fields as typed
        std::string visibility;   // what the control shows
        api::space_manage::Roster roster;
        bool rosterLoaded = false, rosterFailed = false, rosterAsked = false;
        std::string viewerPersonId;
        bool viewerAsked = false;
        std::string query, searchedFor;
        std::vector<api::space_manage::Person> people;
        bool peopleFailed = false, searching = false;
        int sinceTyped = 0;  // frames since the query last changed (the search's debounce)
        std::string busy;     // the write in flight ("" = none)
        std::string failure;  // the last refusal, in the server's words
        bool confirmLeave = false, confirmArchive = false;
        int focusFrames = 0;  // autofocus window, as the rename prompt does
        std::future<api::Result<nlohmann::json>> rosterFuture, viewerFuture, peopleFuture;
        struct Pending {
            api::space_manage::Write kind;
            std::string arg;  // the visibility asked for, the previous one, ...
            std::future<api::Result<nlohmann::json>> f;
        };
        std::optional<Pending> write;
        void reset() { *this = SpaceSettings{}; }
    };
    SpaceSettings spaceSettings;
    // Screenshot to composer (ui/screen_capture.h): a press waiting, the
    // capture in flight, and whether a refusal has already pulled the reader
    // to the front this launch.
    struct CapturePress {
        int pid = -1;
        std::string app;
    };
    std::optional<CapturePress> requestCapture;
    struct CaptureOutcome {
        int code = 0;       // native_capture_window's
        std::string detail;
        int textCode = -1;  // -1 text wasn't asked for; else native_capture_app_text's
        std::string text;   // the app-text file's contents, on success
    };
    std::future<CaptureOutcome> captureFuture;
    std::string capturePath, captureTextPath, captureApp;
    bool captureRefusedOnce = false;
    bool captureTextRefusedOnce = false;
    // The guided permission helper (ecs/capture_helper_system.h): opened by a
    // refusal granting can fix, by switching app text on without its grant,
    // or from Settings > Permissions.
    bool captureHelperOpen = false;
    // People's photos (person_id -> a local file, or none), asked for by whoever
    // draws a person: at most four in flight, each asked once a launch.
    struct PeoplePhotos {
        std::map<std::string, std::string> ready;  // person_id -> path
        std::set<std::string> none;                // asked; no picture (or it failed)
        std::map<std::string, std::future<api::Result<std::string>>> pending;
        std::vector<std::string> wanted;
        [[nodiscard]] const std::string* path_for(const std::string& person_id) const {
            const auto it = ready.find(person_id);
            return it == ready.end() ? nullptr : &it->second;
        }
        void want(const std::string& person_id) {
            if (person_id.empty() || ready.count(person_id) || none.count(person_id) || pending.count(person_id)) return;
            if (std::find(wanted.begin(), wanted.end(), person_id) == wanted.end()) wanted.push_back(person_id);
        }
    };
    PeoplePhotos peoplePhotos;
    void open_space_settings(const std::string& id) {
        spaceSettings.reset();
        spaceSettings.open = true;
        spaceSettings.focusFrames = 3;
        spaceSettings.spaceId = id;
        for (const auto& s : spaces)
            if (s.id == id) {
                spaceSettings.name = s.name;
                spaceSettings.emoji = s.emoji;
                spaceSettings.visibility = s.visibility;
            }
    }
    const api::spaces::Space* find_space(std::string_view id) const {
        for (const auto& s : spaces)
            if (s.id == id) return &s;
        return nullptr;
    }
    // The viewer's Spaces for the @ picker, read once (memory_system.h).
    std::vector<api::spaces::Space> spaces;
    std::uint64_t spacesRevision = 0;
    bool spacesRequested = false;
    // Answered, as against not asked or refused: only an answered list may
    // say a Space left it or that there are no Spaces at all.
    bool spacesLoaded = false;
    std::string spacesError;
    std::future<api::Result<std::vector<api::spaces::Space>>> spacesFuture;
    std::string memoryNewKeyDraft;
    int settingsFocusZone = 0;  // 0 search, 1 nav/results, 2 content
    int settingsFocusIndex = 0;
    std::string settingsRevealRow;
    int settingsRevealFrames = 0;
    int settingsReturnFocus = 0;
    // The keyboard-shortcut reference (Cmd+/). Every binding in this app is
    // otherwise invisible.
    bool showShortcuts = false;
    int shortcutRecording = -1;
    bool shortcutResetArmed = false;
    int globalRecording = -1;
    std::string globalMessage;
    std::string shortcutMessage;
    std::string shortcutsFilter;
    int triageRecording = -1;
    std::string triageRecordingFirst;
    float triageRecordingWait = 0.0f;
    std::string triageMessage;
    // A pane resize a chord asked for, serviced where the shell frame and
    // its dividers are computed. Axis and direction in points.
    struct PaneNudge { bool row = true; float points = 0.0f; };
    std::optional<PaneNudge> requestPaneNudge;
    // The per-pane journey Back and Forward walk, and the day jump a chord
    // asked the transcript for.
    std::map<int, std::vector<std::string>> paneJourney;
    std::map<int, int> paneJourneyAt;
    int requestDayStep = 0;
    int requestTurnStep = 0;

    // The command palette (Cmd+K): a query and a cursor over the rows it
    // ranks. Its state lives here rather than in the system's own locals
    // because Esc and the arrows each have exactly one owner, and both have
    // to rank the palette against everything else that is open.
    bool paletteOpen = false;
    std::string paletteQuery;
    int paletteIndex = 0;
    std::string paletteNotice;     // a failed pick, above the field
    std::string paletteCursorId;   // selection follows identity, not place

    std::string viewerImagePath;
    std::string viewerImageName;
    std::string viewerPreviewKind;  // "" a picture; "document" the file at viewerImagePath
    std::uint64_t viewerPreviewBytes = 0;
    // Which artifact the viewer holds, so its exits can ask for the whole
    // file and its web door can point at the right page. Empty for a picture
    // that came from a message's own Markdown, which has no artifact behind
    // it and keeps the exits a local file has.
    std::string viewerSessionId;
    api::ArtifactRef viewerArtifact;
    std::string viewerWebUrl;
    bool viewerTruncated = false;
    // Rows a reader has asked for (artifact_policy.h). The Companion's
    // showing tab is what opens when the bytes land.
    std::set<std::string> artifactWanted;
    // Find in the open artifact, independent of transcript find. The query
    // and its matches live with the viewer; these are the parts the command
    // and Escape systems have to reach.
    bool viewerFindOpen = false;
    bool viewerFindFocusPending = false;
    int viewerFindStep = 0;
    long long viewerFocusBefore = -1;
    long long viewerOpenerEntity = -1;
    long long viewerBackdropEntity = -1;
    bool artifactFetchPending = false;
    long long focusAtFrameStart = -1;
    long long focusBeforeLastPress = -1;
    bool menuOpenAtFrameStart = false;

    // The one message index every search surface reads, and the sidebar
    // field's own keyboard state: an id cursor over drawn result rows, the
    // suggestion the reader has arrowed to (-1 = none), and the exact text
    // Escape closed suggestions for.
    model::SearchIndexState searchIndex;
    bool searchFieldFocused = false;
    bool requestFocusSidebarSearch = false;
    std::string searchCursorId;
    int searchSuggestionIndex = -1;
    std::string searchSuggestionsClosedFor;
    std::vector<std::string> searchDrawnIds;
    // Search panel tabs, keyed by the tab id that carries the query they
    // were opened with. Editing changes the draft, never the identity, so
    // restoring a tab brings its original query back.
    struct SearchPanel {
        std::string draft;
        bool seeded = false;
        int kind = 0;  // 0 All, 1 Sessions, 2 Messages
        bool recent = false;
        bool showAllSessions = false;
        bool showAllMessages = false;
        std::set<std::string> expanded;
        std::vector<std::string> frozenIds;
        std::string frozenFor;
        std::uint64_t frozenRevision = 0;
        bool funnelOpen = false;
        // The carve is cached, not redone a frame, and asking whether it
        // still stands shouldn't build a string to find out.
        struct HitsKey {
            std::string draft;
            std::uint64_t sessions = 0, children = 0, index = 0, spaces = 0;
            std::string grouping;
            bool operator==(const HitsKey&) const = default;
        };
        std::optional<HitsKey> hitsKey;
        std::vector<std::string> hitIds;
    };
    std::map<std::string, SearchPanel> searchPanels;
    // The catalog boards (ui/catalog_boards.h). One cached derivation for
    // every board, keyed by everything it read, because the menu asks
    // whether Catch Up and Live Agents hold anything on every frame and a
    // catalog of thousands isn't a per-frame scan. The rows inside are
    // pointers into the catalogs, safe for exactly as long as the revisions
    // in the key stand.
    struct CatalogBoards {
        struct Key {
            std::uint64_t sessions = 0, children = 0, spaces = 0, nodes = 0;
            std::uint64_t reads = 0;
            bool notifySubagents = false, showHidden = false;
            bool showAutomation = false;
            std::string hidePattern;
            std::string asks;
            std::set<std::string> snoozed;
            bool operator==(const Key&) const = default;
        };
        std::optional<Key> key;
        hanabi::boards::Options options;
        std::vector<hanabi::boards::Stop> catchQueue;
        std::vector<hanabi::boards::LiveRow> live;
        std::vector<hanabi::boards::SpaceCard> spaces;
        std::vector<hanabi::boards::NodeRow> nodes;
        std::optional<Key> nodesKey;
        std::deque<api::SessionSummary> coldNodeRows;
        std::uint64_t coldAttachedGeneration = 0;
        std::uint64_t coldChildAttachedGeneration = 0;
        bool coldAttached = false;
        // The two floating panels. Neither is modal: catching up happens
        // in the thread the walk opens, so opening one hands the keyboard
        // to the thread and leaves the panel exactly where it was.
        bool catchOpen = false;
        bool liveOpen = false;
        bool catchKeyboard = false;
        bool liveKeyboard = false;
        hanabi::boards::Walk walk;
        struct RosterState {
            std::optional<Key> key;
            hanabi::boards::Roster roster;
            bool finishedOpen = false;
        };
        std::map<std::string, RosterState> rosters;  // by conversation
        hanabi::ui::ScrollMemory spacesScroll;
        hanabi::ui::ScrollMemory spaceScroll;
        hanabi::ui::ScrollMemory nodesScroll;
        hanabi::ui::ScrollMemory rosterScroll;
    };
    CatalogBoards boards;
    // The Artifacts pane (ecs/artifacts_pane.h). Held transcripts fold on
    // the frame the pane draws; the cached walk runs on a worker, a bounded
    // step at a time, and only once the reader asks for this Mac's scope.
    // `epoch` is the disk cache's, so a walk that started under another
    // backend can't land its rows here.
    struct ArtifactsPane {
        std::string query;
        bool sortOpen = false;
        bool walkStarted = false;
        std::uint64_t epoch = 0;
        std::vector<std::string> candidates;  // cached ids, newest first
        std::size_t next = 0;                 // how many the walk has read
        std::vector<hanabi::artifact_library::Entry> cached;
        std::future<std::pair<std::vector<std::string>,
                              std::vector<hanabi::artifact_library::Entry>>>
            pending;
        bool pendingFirst = false;
        hanabi::ui::ScrollMemory scroll;
    };
    ArtifactsPane artifactsPane;
    // The custom view editor sheet. The query text is the one state: chips
    // and filter rows are a view of it, never separate state that can drift.
    struct ViewEditor {
        bool open = false;
        std::string id;  // "" = creating
        std::string name;
        bool nameTouched = false;
        std::string query;
        std::string glyph = "filter";
        std::string placement = "views";
        std::string badge = "off";
        std::string sort;      // "" follows the sidebar
        std::string grouping;
        bool needsYouFirst = false;
        bool alsoFilters = true;
        std::string error;
        int focusFrames = 0;
    };
    ViewEditor viewEditor;

    // One-shot: put the caret back in the composer next frame. The find bar
    // owns a text field of its own, so closing it left focus on an element
    // that no longer exists and the composer's own keys (Esc to clear, the
    // history walk) did nothing until you clicked back in.
    bool refocusComposer = false;
    // Resolved by EscapeSystem at the top of the frame; read by whichever site
    // owns that intent. Reset to None every frame.
    EscapeIntent escape = EscapeIntent::None;
    ActivateIntent activate = ActivateIntent::None;
    hanabi::menu::Cursor menuCursor;
    int menuLateral = 0;
    // This frame's arrow intent + its direction (-1 up, +1 down, 0 none).
    ArrowIntent arrow = ArrowIntent::None;
    int arrowDelta = 0;
    // The list row the keyboard is on (a session id), for the digest lists in
    // Home and the smart views. Empty = no cursor; the first arrow press puts
    // one on the nearest end of the list.
    std::string listCursorId;
    // Where that row sat on screen last frame, published by the card
    // that drew it. Shift+F10 opens the row's menu from the row
    // itself, the way a right-click opens it from the pointer; a
    // width of zero means no frame has drawn the cursor row yet.
    float listCursorRectX = 0.0f;
    float listCursorRectY = 0.0f;
    float listCursorRectW = 0.0f;
    float listCursorRectH = 0.0f;
    // Test/screenshot only: a run of text to pre-select in the transcript, so
    // the selection band can be captured without a live drag. Empty normally.
    std::string selectDemo;
    std::string themeChoice = "dark";
    // NEW THREAD -- one surface, one path.
    //
    // There used to be two composers: this flag opened a modal sheet with its
    // own field, its own draft, its own attachment summary and its own Start
    // button, and the in-pane composer had every affordance the sheet lacked.
    // Two implementations of one thing drift, and they had: twelve affordances
    // apart by the time anyone counted.
    //
    // So there is one composer, and "new thread" is a SURFACE the pane shows,
    // not a second widget tree. Every entry point -- Cmd+N, the sidebar +, the
    // tab strip +, /new, the global hotkey, the menu bar, the test overlay --
    // sets requestNewThread and nothing else; new_thread.h is the only thing
    // that services it.
    bool requestNewThread = false;
    bool requestCloseNewThread = false;
    // A COUNTER, not a flag. Asking twice has to focus twice -- a second Cmd+N
    // on an open new-thread surface puts the caret back in the field -- and a
    // bool cannot say "again".
    unsigned composerFocusRequest = 0;
    unsigned composerFocusServed = 0;
    void request_composer_focus() { ++composerFocusRequest; }
    [[nodiscard]] bool composer_focus_wanted() const {
        return composerFocusServed != composerFocusRequest;
    }
    // A pane the mouse just focused, waiting one frame before its composer is
    // offered the caret. The frame is what makes it safe: by the time it is
    // read, a click that landed IN a field of that pane has already focused
    // that field, so the offer can be withdrawn instead of stealing it.
    int paneFocusPending = -1;
    // Characters typed while the transcript owned the keyboard, waiting for
    // the focused pane's composer to adopt them.
    std::string typedSeed;
    model::KeyboardClaim keyboardClaim;
    // Two-step Escape's arm, held across frames. The rule itself is pure and
    // lives in ecs/composer_escape.h.
    model::ComposerEscapeState composerEscape;
    // What a failed create handed back. The loader sets it from the create
    // verdict (api/create_outcome.h); the composer adopts it once, restoring
    // the surface, the focus and -- only when a repeat is provably safe -- a
    // Retry.
    struct ComposerRestore {
        api::OutgoingTarget target;
        std::string notice;
        bool offerRetry = false;
        // Not yet adopted: the surface still has to be selected and focused.
        bool pending = false;
        // The restored text still has to be pushed into the widget's OWN
        // storage. Writing the draft string alone leaves the visible field
        // exactly as it was, which is how a restore can be perfectly correct
        // and completely invisible.
        bool adopted = false;

        [[nodiscard]] bool live() const { return !notice.empty(); }
        void clear() {
            target = {};
            notice.clear();
            offerRetry = false;
            pending = false;
            adopted = false;
        }
    };
    ComposerRestore composerRestore;
    // One-shot: the Retry affordance presses the composer's own Send rather
    // than carrying a second copy of the submit path.
    bool requestComposerRetry = false;
    // One-shot: dismiss whichever notice slot is showing.
    bool requestComposerNoticeDismiss = false;
    // Set once a frame by MainPaneSystem: this frame's Escape already had
    // transient UI to dismiss (a transcript selection), so the composer's
    // two-step rule must treat it as step one rather than arming the draft.
    bool escapeDismissedTransient = false;
    hanabi::ask::RescuedDrafts askRescued;

    // Phase G (menu-bar): set by the frame loop when the menu-bar "New task…"
    // action fires; serviced there by opening the composer. A one-shot request
    // flag (mirrors requestOpenTab/requestToggleStar) — cleared on consume.
    bool requestNewTask = false;
    bool requestCloseActiveTab = false;
    bool requestCloseKeptTab = false;
    bool requestReopenClosedTab = false;
    // 1..9 while a Cmd digit is waiting to be resolved against the strip, 0
    // otherwise. Resolved by TabBarSystem, which is the only thing that knows
    // the tab order.
    int requestSelectTabSlot = 0;
    int requestSelectWorkspaceSlot = 0;
    // Named workspaces (iss-xxxx Station layout). Synced with the tab strip
    // by TabBarSystem; persisted as opaque JSON via Settings.
    model::WorkspaceSwitcher workspaces;
    bool workspacesSeeded = false;
    // A relative tab move waiting for the strip: -1 / +1, 0 when none.
    // Wraps for the two Cycle pairs, stops at the ends for Show Previous /
    // Show Next. Resolved by TabBarSystem beside the slot above.
    int requestTabStep = 0;
    bool requestTabStepWraps = false;
    // Closed tabs live in the layout document, node and origin together, so
    // there is no second stack here to disagree with it.
    int requestFindStep = 0;
    hanabi::tab_find::Store findStates;
    // Optional text a welcome-screen suggestion chip seeds into the new-task
    // composer draft (consumed once by render_composer). Empty = no seed.
    std::string welcomeSeed;

    // Phase SEND: two one-shot send request flags (mirror requestNewTask),
    // serviced by LoaderSystem via the same std::async + poll pattern as
    // list/transcript. Set by the composer (kickoff) / transcript composer
    // (reply); cleared on consume.
    // A kickoff (create) request. Set ONLY through request_kickoff(): that is
    // the action boundary where the person's stored launch defaults -- the
    // Settings pane's "default for new tasks" model and effort -- are read
    // once and stamped on the request, so the worker never reads mutable
    // Settings and a default changed mid-flight cannot retune a create that
    // was already asked for. A caller that already chose launch values on the
    // message (a non-empty knob) keeps them: the default fills only what is
    // empty. The reference reads its stored launch choice at the same point
    // (SessionList.createSession -> socket.create(model:effort:)).
    std::optional<api::OutgoingMessage> requestKickoff;
    void request_kickoff(api::OutgoingMessage message, bool spendStaged = true) {
        const Settings& s = Settings::get();
        if (message.launch.model.empty()) {
            const std::string m = s.get_default_model();
            if (m != "default") message.launch.model = m;
        }
        if (message.launch.effort.empty()) message.launch.effort = s.get_default_effort();
        // The compaction boundary the person set on the web, so this thread
        // compacts where theirs do on the web (the reference's iss-xxxx).
        if (message.launch.autocompactPct == 0) message.launch.autocompactPct = s.get_account_autocompact();
        // The New Thread's Sensitive choice rides this create only, and only
        // while the gate admits; the next New Thread starts Standard again.
        // Born Sensitive wins over the reserve (the reference's
        // createTimeControl): a born thread has nothing left to reserve.
        if (spendStaged && newThreadBornSensitive && sensitiveGate == Gate::Admitted)
            message.launch.bornSensitive = true;
        else if (spendStaged && newThreadSensitiveAsk && sensitiveGate == Gate::Admitted)
            message.launch.allowSensitiveSwitch = true;
        if (spendStaged) {
            newThreadSensitiveAsk = false;
            newThreadBornSensitive = false;
            message.title = api::create_title::explicit_title(newThreadName);
        }
        // Only a compose surface spends its Space choice. Home, voice and
        // launcher creates neither take it nor clear it. An unknown Space
        // falls back to Personal rather than filing into a stale id.
        if (spendStaged) {
            message.launch.harness = newThreadHarness;
            message.launch.selection = newThreadSelection;
            message.launch.fast = newThreadFast;
            message.node_ids = pendingNodeIds;
            if (message.node_ids.empty() && !pendingNodeId.empty())
                message.node_ids.push_back(pendingNodeId);
            if (!message.node_ids.empty()) message.node_id = message.node_ids.front();
        }
        if (spendStaged && view == SmartView::Chat) {
            for (const auto& sp : spaces)
                if (sp.id == newThreadSpaceId) message.space_id = sp.id;
            for (const auto& f : webFolders.folders)
                if (f.id == newThreadFolderId) message.folder_id = f.id;
        }
        // The automatic-naming choice, stamped here with the other launch
        // defaults so a change mid-flight cannot retune a create already
        // asked for (iss-xxxx).
        message.auto_name_threads = s.get_auto_name_threads();
        requestKickoff = std::move(message);
    }
    std::optional<api::OutgoingMessage> requestSend;
    std::string requestRetrySessionId;
    std::optional<api::OutgoingMessage> requestRetryMessage;
    // What Enter in the composer submitted, before it has been routed. The
    // text-input listener is attached once and lives for the entity's whole
    // life, so it cannot be the thing that decides between kickoff and reply —
    // it would decide with whatever was true on the frame it was attached.
    // It parks the text here and the composer, which recomputes the mode every
    // frame, routes it exactly as the Send button does.
    using SendChord = hanabi::send_chords::Chord;
    struct ComposerSubmission {
        api::OutgoingMessage message;
        bool withCmd = false;
        // Every modifier Return arrived with, not just Cmd: the router
        // applies enter_sends to these, and a submission that dropped
        // Shift on the way there would send what should have broken
        // the line.
        bool withShift = false;
        bool withOption = false;
        SendChord chord = SendChord::None;
    };
    std::optional<ComposerSubmission> composerSubmit;
    // Each pane's composer field entity, filed by the build that made
    // it, so the send router can find the caret before anything builds.
    std::vector<long long> composerFieldEntities;
    // Return already spent by the early router this frame; the field's
    // listener clears it rather than submitting the empty box.
    bool enterConsumedBySend = false;

    // The composer of a GIVEN pane: what a send from it targets. Each split
    // pane draws its own composer (the reference draws one per pane), so the
    // target is the pane's, never "whichever pane is focused when the send
    // lands".
    [[nodiscard]] api::OutgoingTarget composer_target_for(int paneIndex) const {
        api::OutgoingTarget target;
        target.pane_index = clamp_pane(paneIndex);
        const Pane& owner = panes[static_cast<std::size_t>(target.pane_index)];
        // A surface tab (Settings) is NOT a thread: it has no session to
        // reply to, and treating its reserved id as one would post
        // "hanabi:surface/settings" to the backend as a session id. The
        // composer is not drawn over a surface, but the target is read by
        // the brake, the steer and Stop as well, so the refusal belongs
        // here rather than at the one call site that happens to be visible.
        const bool reply = view == SmartView::Chat &&
                           !owner.selectedId.empty() &&
                           !model::is_surface_tab(owner.selectedId);
        target.session_id = reply ? owner.selectedId : std::string();
        target.draft_key = reply ? target.session_id
                                 : model::is_new_panel(owner.selectedId)
                                       ? owner.selectedId
                                 : model::is_new_panel(requestOpenTab)
                                       ? requestOpenTab
                                       : std::string("__kickoff__");
        return target;
    }
    [[nodiscard]] api::OutgoingTarget current_composer_target() const {
        return composer_target_for(focusedPane);
    }
    // The prompt currently being sent, for a "sending…" hint while in flight.
    api::OutgoingMessage sendingMessage;

    // Composer history (Up/Down walk) and the half-typed draft now live
    // TOGETHER in ecs::model::pane_states() — one bounded LRU keyed by session
    // id, instead of this map plus four function-local statics in
    // main_pane_system.h, none of which was ever pruned. See ecs/pane_state.h
    // for what the bound is and what it costs.

    // Slash-command menu (the dropdown a "/" draft raises over the composer).
    // Its open state lives on the app rather than in the composer's own
    // locals because Esc has exactly one owner, and that owner has to rank
    // this menu against every other dismissable thing (escape_system.h).
    bool slashMenuOpen = false;
    // A paste landed in a composer this frame (text_edit_chords_system.h).
    bool composerPastePending = false;
    // The menu over the composer is offering THREAD MENTIONS (ui/thread_mention.h),
    // in this pane: Enter picks the highlighted thread instead of sending.
    bool mentionMenuOpen = false;
    int mentionMenuPane = -1;
    int slashMenuIndex = 0;
    // Which pane's composer the notice row's `command` slot (slashNotice)
    // belongs to. Two composers, one notice: it shows under the pane whose
    // command raised it, and only THAT pane's draft changing clears it.
    int slashNoticePane = 0;
    // The draft Esc dismissed the menu for. The menu stays shut until the
    // draft changes, so Esc is not undone by the very next frame re-deriving
    // "this text starts with a slash".
    std::string slashDismissedFor;
    // What the router said about the last command it was handed — shown in
    // the composer strip. Cleared when the field is typed in again.
    std::string slashNotice;
    // The composer strip's model picker. One flag: the popover is a list of
    // models and a click, with no request in flight behind it (choosing
    // writes the default-model preference the settings sheet also writes).
    bool modelPopoverOpen = false;
    // Where the drilled model menu stands: "" is the top menu, otherwise a
    // family name, "Effort", or "Harness". Reset whenever it closes.
    std::string modelMenuPage;
    bool modelMenuStayOpen = false;
    long long modelMenuPanelId = -1;
    // The composer strip's effort picker. One flag: the popover is a list of
    // levels and a click, with nothing in flight behind it.
    bool planPopoverOpen = false;
    // The files-changed panel (api/session_changes.h): open, which file it is
    // showing ("" = the list), and whether that file shows whole or as diffs.
    bool changesPopoverOpen = false;
    std::string changesFileKey;
    bool changesShowWhole = false;
    // A press INSIDE the panel (a file, Back, Whole file) is a step within
    // it, not a dismissal: imm::popover dismisses on the frame after any press
    // because the press leaves focus at ROOT (afterhours_gaps #599), so the
    // row's listener sets this and the panel reopens itself.
    bool changesStayOpen = false;
    // The context meter's popover (the reference's ContextPopover): how full
    // the window is, and -- with Appearance's Full context detail on, or the
    // Details disclosure opened for this showing -- the ledger the attach
    // reported. `contextDetailsExpanded` is the disclosure's state for ONE
    // showing; the setting is the durable default.
    bool contextPopoverOpen = false;
    bool contextDetailsExpanded = false;
    std::string contextPopoverSession;  // whose popover is up; a pane switch closes it
    // The composer strip's tool-fold picker (Fold all / Expand all / Auto).
    bool foldPopoverOpen = false;
    // The composer strip's node picker: the roster it lists, the node a NEW
    // thread will be born with, and the attach in flight on an open thread.
    bool nodePopoverOpen = false;
    struct ServerDraftsPick {
        bool open = false;
        bool pending = false;
        int pane = 0;
        std::vector<api::drafts::ServerDraft> rows;
        std::string note;
        std::optional<std::string> picked;
        std::future<api::Result<api::Client::WebReply>> future;
    };
    ServerDraftsPick serverDrafts;
    std::string pendingNodeId;
    std::vector<std::string> pendingNodeIds;
    std::vector<std::pair<std::string, std::string>> nodeAttachQueue;
    std::vector<api::NodeInfo> nodeRoster;
    bool nodeRosterLoaded = false;
    std::string nodeRosterError;
    std::uint64_t nodeRosterRevision = 0;
    std::int64_t nodeRosterReadAt = 0;  // unix seconds; 0 = never answered
    std::future<api::Result<std::vector<api::NodeInfo>>> nodeRosterFuture;
    // The deployment's model menu (the `models` command): see model_menu_cache.h.
    model::ModelMenuCache modelMenu;
    std::future<api::Result<std::string>> nodeAttachFuture;
    std::string nodeAttachSession;
    std::string nodeAttachError;

    std::map<std::string, std::vector<api::PendingAsk>> attachAsks;
    hanabi::ask::State askState;
    bool askFocused = false;
    // A card is DRAWN, whether or not it holds the keyboard. The agent asking
    // outranks starting a message: a keystroke belongs to the card that is
    // waiting for one, not to the composer behind it.
    bool askOnScreen = false;
    static float ask_refresh_seconds() {
        if (const char* v = std::getenv("HANABI_ASK_REFRESH_SECS");
            v != nullptr && *v != '\0') {
            const float secs = static_cast<float>(std::atof(v));
            if (secs > 0.0f) return secs;
        }
        return 20.0f;
    }
    float askRefreshDue = ask_refresh_seconds();
    struct AskRefresh {
        std::future<api::Result<api::Session>> future;
        std::uint64_t stamp = 0;
    };
    std::map<std::string, AskRefresh> askRefreshes;
    float lastComposerPaneW = 0.0f;
    float lastPaneContentH = 0.0f;
    float lastComposerChromeH = 0.0f;

    [[nodiscard]] bool ask_is_stale(const std::string& askId,
                                    std::uint64_t stamp) const {
        return askState.ask_is_stale(askId, stamp);
    }

    // Drop from a landing load only the asks it is too old to speak for.
    //
    // The predecessor of this vetoed the WHOLE load when anything in the
    // session had been resolved since it was requested. That is the common
    // case during a live turn, and the load it threw away was the one holding
    // the ask raised after the one just answered.
    [[nodiscard]] std::vector<api::PendingAsk> without_dropped_asks(
        std::vector<api::PendingAsk> fresh, std::uint64_t stamp) const {
        std::vector<api::PendingAsk> kept;
        kept.reserve(fresh.size());
        for (auto& a : fresh)
            if (!ask_is_stale(a.id(), stamp)) kept.push_back(std::move(a));
        return kept;
    }

    // `stamp` is the load that carried `asks` -- it is what each ask's born
    // stamp is recorded as, so keep_newer_asks() can tell an ask apart from
    // the loads too old to speak for it.
    void apply_attach_asks(const std::string& id,
                           const std::vector<api::PendingAsk>& asks,
                           std::uint64_t stamp) {
        const auto known = attachAsks.find(id);
        static const std::vector<api::PendingAsk> kNone;
        const auto& before = known == attachAsks.end() ? kNone : known->second;
        std::set<std::string> live;
        for (const auto& a : asks) live.insert(a.id());
        for (const auto& a : before) {
            if (live.count(a.id()) != 0) continue;
            const auto at = askState.answers.find(a.id());
            if (at == askState.answers.end()) continue;
            askRescued.keep(id, hanabi::ask::draft_text_of(a, at->second));
        }
        askState.adopt(asks, before, stamp);
        // An empty snapshot retires the asks it replaces -- and nothing else.
        //
        // It used to also erase the session and stamp it, and the stamp was
        // the cost: it vetoed every in-flight load for the thread, so a
        // snapshot that was merely EARLY (the server had not listed the new
        // ask yet) silenced the one that would have carried it. Drop
        // authority is keyed by ask id now, so a resolved ask speaks only for
        // itself.
        //
        // The entry stays, emptied, so attachAsks records that this thread has
        // had asks. It is NOT what keeps the thread on the periodic sweep --
        // the sweep visits every open thread whether or not asks_for() has
        // anything for it -- and asks_for() reads an emptied entry and a
        // missing one the same way, so the card closes either way.
        if (asks.empty()) {
            for (const auto& a : before) askState.note_drop(a.id());
            attachAsks[id].clear();
        } else {
            attachAsks[id] = asks;
        }
        stamp_asking(id);
    }

    // Whether a question is parked in this thread, written through to
    // every row and pane that draws its mark. Without this the sidebar
    // could only read the run's testimony, so a thread holding a question
    // wore whatever that happened to say.
    void stamp_asking(const std::string& id) {
        const auto it = attachAsks.find(id);
        if (it == attachAsks.end()) return;
        const bool asking = !it->second.empty();
        if (asking) promote_cold(id);
        bool changed = false;
        for (auto& s : sessions)
            if (s.id == id) { changed = s.asking != asking; s.asking = asking; }
        bool childChanged = false;
        for (auto& s : subagentSessions)
            if (s.id == id && s.asking != asking) {
                s.asking = asking;
                childChanged = true;
            }
        if (childChanged) bump_subagent_catalog_revision();
        for (Pane& pane : panes)
            if (pane.openSession && pane.openSession->summary.id == id)
                pane.openSession->summary.asking = asking;
        if (changed) mark_session_catalog_changed();
    }

    [[nodiscard]] std::string ask_session_of(const std::string& askId) const {
        const auto at = askId.find('/');
        return at == std::string::npos ? std::string() : askId.substr(0, at);
    }

    std::uint64_t next_ask_load_stamp() {
        return askState.next_load_stamp();
    }

    void drop_attach_ask(const std::string& id, const std::string& askId) {
        askState.note_drop(askId);
        const auto it = attachAsks.find(id);
        if (it == attachAsks.end()) return;
        std::vector<api::PendingAsk> kept;
        for (const auto& a : it->second)
            if (a.id() != askId) kept.push_back(a);
        // Keep the entry even when it empties. Answering the last ask of a
        // turn is the moment the next one is most likely to arrive, and the
        // sweep only watches threads it has an entry for.
        it->second = std::move(kept);
        askState.forget(askId);
        stamp_asking(id);
    }

    std::string requestAskSessionId;
    api::PendingAsk requestAsk;
    api::AskAction requestAskAction = api::AskAction::Accept;
    std::string askInFlightSession;
    api::AskAction askInFlightAction = api::AskAction::Accept;
    std::future<api::Result<std::string>> askFuture;

    [[nodiscard]] const std::vector<api::PendingAsk>* asks_for(
        const std::string& id) const {
        const auto it = attachAsks.find(id);
        if (it == attachAsks.end() || it->second.empty()) return nullptr;
        return &it->second;
    }

    // Kickoff async state (create_session).
    std::future<api::Result<api::CreateOutcome>> kickoffFuture;
    bool kickoffPending = false;
    api::OutgoingMessage kickoffMessage;
    int kickoffPaneIndex = 0;

    // ==== Agent steering (Phase STEER) ====================================
    // When a message is sent into the OPEN thread while that thread's agent is
    // CURRENTLY RUNNING, it should STEER (interrupt/redirect) the in-flight
    // turn instead of starting a fresh one. This is the single decision point
    // the loader (and the composer's Send-vs-Steer relabel) reads: true iff
    //   (a) the backend can steer (client->supports_steer()), AND
    //   (b) the open thread's state is Running.
    // When false the loader takes the normal send/stream path (no behavior
    // change). Kept as a method (not a stored flag) so it always reflects the
    // live client + open-session state with no staleness.
    bool should_steer(const api::OutgoingTarget& target) const {
        const api::Client* sending =
            target.session_id.empty() ? nullptr : client_for(target.session_id);
        if (!sending || !sending->supports_steer() || !target.valid() ||
            target.session_id.empty())
            return false;
        const int paneIndex = clamp_pane(target.pane_index);
        const Pane& owner = panes[static_cast<std::size_t>(paneIndex)];
        return owner.openSession &&
               owner.openSession->summary.id == target.session_id &&
               owner.openSession->summary.state == api::ThreadState::Running;
    }

    bool should_steer_open() const {
        return should_steer(current_composer_target());
    }

    // Steer async state (steer() into selectedId). Parallels the reply
    // (send_message) path: one future + a pending flag + the target id.
    std::future<api::Result<api::Message>> steerFuture;
    bool steerPending = false;
    std::string steerSessionId;  // which session the in-flight steer targets

    // Reply async state (send_message into selectedId).
    std::future<api::Result<api::Message>> sendFuture;
    bool sendPending = false;
    std::string sendSessionId;  // which session the in-flight reply targets
    // The id of the OPTIMISTIC user bubble appended at send-dispatch (with
    // sync=Persisting). The resolver flips its SyncState to Synced/Failed by
    // matching this id. Empty when no optimistic send is in flight.
    std::string optimisticSendId;

    // ==== The local-first OUTBOX's read side =============================
    // Every send is written to disk before it goes out (disk_cache::outbox_add)
    // so a crash cannot lose the user's words. For a long time nothing read
    // that back: outbox_list had no caller, so a failed send stayed on disk
    // forever and a crash mid-send restored nothing (docs/COMMIT_AUDIT.md CB3).
    //
    // This is the state the loader's drive_outbox() needs. The POLICY -- which
    // entry next, how long to wait -- is api::outbox::Retry, which is pure and
    // unit-tested; what lives here is only which retry is currently occupying
    // the one send slot, and the flag that stops a retry writing a SECOND copy
    // of the same prompt into the store it came out of.
    api::outbox::Retry outboxRetry;
    bool outboxRestored = false;      // the startup enumeration has run
    bool outboxSuppressAdd = false;   // this dispatch came FROM the outbox
    std::string outboxRetryId;
    api::OutgoingMessage outboxRetryMessage;

    // Phase STREAM: live token-by-token replies. When the active backend
    // supports_stream(), the transcript composer routes Send through here
    // instead of the synchronous sendFuture path above (the two are mutually
    // exclusive per turn). One-shot request flag (mirrors requestSendPrompt),
    // serviced by LoaderSystem. The loader appends the reader's bubble and an
    // empty live bubble before it launches the worker, so the thinking row is
    // on screen while nothing has arrived; the worker's sink pushes deltas
    // and activity into streamQueue as it hears them, and each frame the
    // loader drains that queue into the live row. On done it settles the rows
    // and asks for the authoritative refetch.
    enum class StreamPhase { Idle, Thinking, Streaming, Done };
    std::optional<api::OutgoingMessage> requestStream;
    bool streamActive = false;         // a stream is in flight.
    std::string streamSessionId;       // which session the stream targets.
    int streamPaneIndex = 0;
    StreamPhase streamPhase = StreamPhase::Idle;
    // Wall-clock (seconds) when the current stream/thinking turn began, so the
    // live "thinking" indicator can show an elapsed timer ("Thinking… · 32s").
    // 0 = not started. Set when a stream/steer kicks off; cleared on Done/Idle.
    int64_t streamStartedAt = 0;
    // Test-only: hold the live turn in whatever phase it was put in, instead
    // of letting the loader complete it. A demo stream has no chunks, so the
    // loader declares it Done on the very next tick -- which is why the
    // "thinking" state was unphotographable and unscriptable for months. Set
    // only by the headless knob in main.cpp; false in every real run.
    bool streamDemoHold = false;
    std::string streamBuffer;  // the in-progress assistant text so far.
    // Deltas and activity the worker has heard and the frame has not taken
    // yet (ecs/stream_queue.h). Shared, because the sink outlives any one
    // frame and a backend swap must not leave the worker writing into state
    // the app has thrown away.
    std::shared_ptr<model::StreamQueue> streamQueue;
    std::size_t streamTextDrained = 0;  // text deltas taken; the demo cap's count
    bool streamHasText = false;
    // The server has answered somehow -- an acceptance, thinking, a
    // tool call or words -- so the reader's message is no longer
    // sending, whatever durable id a later frame may still owe it.
    bool streamAccepted = false;
    // What the turn is doing between text deltas: empty while it is thinking,
    // otherwise the tool label the sink last reported. The live bubble draws
    // it, so a long tool call does not look like a stalled reply.
    std::string streamActivity;
    // Index of the live (in-progress) Assistant message inside
    // openSession->messages, for the renderer. The loader re-finds the row by
    // streamLiveId every frame before it trusts this: a refetch, a prepend
    // or a pruned queue row can all move an index, and none of them can move
    // an id.
    size_t streamMsgIndex = 0;
    std::string streamLiveId;  // the live bubble's row id, synthetic until settled
    std::string streamUserId;  // the optimistic user bubble's row id
    // The row the transcript ended on when the send went out, in the pane
    // that sent it. Settlement looks for the server's copy of this turn
    // after it, so an older message with the same words cannot stand in for
    // this one.
    std::string streamBaseTailId;
    // The worker still runs off the UI thread, so a slow-network send never
    // beach-balls the app. Its future yields what only the end of the turn
    // knows -- the final message, the failure, the asks and modes it
    // reported. The reply itself does not wait for it: that rides
    // streamQueue. Mirrors the sendFuture/transcriptFuture async pattern.
    struct StreamCollected {
        api::Message finalMsg;
        std::string error;
        api::SendFailureKind failureKind = api::SendFailureKind::Retryable;
        std::uint64_t acceptedInput = 0;
        std::string asksJson;
        std::optional<std::string> servingModel;
        bool servingFallback = false;
        std::optional<bool> ownHalted;
        // The modes this turn's hello or a live mode change reported, when
        // either did. A switch during the turn has to reach the catalog
        // before the transcript it produced can be searched or indexed.
        std::optional<std::vector<std::string>> controlModes;
        bool controlModesUnreadable = false;
        bool controlModesSeen = false;
        // compact_requested keys seen on this stream (with the seq each
        // named): the gesture they answer is settled when the collection
        // lands on the main thread.
        std::vector<std::pair<std::string, std::int64_t>> compactRequestKeys;
        std::vector<std::int64_t> compactAppliedRequests;  // each compact_applied.request
    };
    // Read on the main frame, written by the collect worker: the one channel
    // a worker has to the screen while a reply is still being gathered. The
    // compaction trio is the summarizer's liveness signal -- the anchor and
    // the reading are the server's, `compacting` says whether the lane is
    // live -- so the divider can count up while the collect is still open.
    struct TransferShared {
        std::atomic<int> phase{-1};
        std::atomic<std::size_t> fileIndex{0};
        std::atomic<std::size_t> fileCount{0};
        std::atomic<std::uint64_t> sentBytes{0};
        std::atomic<std::uint64_t> totalBytes{0};
        std::atomic<bool> cancel{false};
        std::atomic<bool> compacting{false};
        std::atomic<std::int64_t> compactStartedAtMs{0};   // 0 = no anchor
        std::atomic<std::int64_t> compactOutputTokens{-1}; // -1 = no reading
        // The stream's compact_requested / compact_applied (spec 314): a
        // compaction QUEUED for the streaming session, cleared when a
        // boundary takes it up -- the same fact the attach's pending slot
        // carries, seen live.
        std::atomic<bool> compactQueued{false};
    };
    std::shared_ptr<TransferShared> transfer;
    std::future<StreamCollected> streamCollectFuture;
    bool streamCollecting = false;  // the worker has not finished the turn yet.
    // What the worker handed back, held until the queue in front of it has
    // drained. A demo cap can hold the drain long after the turn ends, and
    // settling early would photograph a finished reply under a live caret.
    std::optional<StreamCollected> streamCollected;
    api::OutgoingMessage streamPendingMessage;
    std::string streamPendingSession;   // session the collection targets.
    // A settled turn whose rows are still synthetic, waiting for the
    // refetch that carries the server's own. The live socket does not always
    // name the rows it streamed, so reconcile cannot find them by id and
    // would append the durable turn under its own preview. The first
    // refetch that actually contains this turn takes the synthetic pair out
    // before it lands; until then they are the only copy the reader has.
    struct StreamSettle {
        std::string sessionId;
        std::string userId;
        std::string liveId;
        std::string userText;
        std::string baseTailId;
    };
    std::vector<StreamSettle> streamSettles;

    // Phase AUTH (device-code login). The flow lives here as an optional so
    // the whole app is unchanged when auth is not configured (authFlow stays
    // empty, showAuth false, no overlay appears). main.cpp constructs the flow
    // with the real transport when cfg.auth_ready() && no persisted token,
    // drives poll_step each frame, and on Success persists + rebuilds the
    // client to the http backend. The overlay (auth_system.h) only renders
    // while showAuth is true.
    std::shared_ptr<api::DeviceCodeFlow> authFlow;
    bool showAuth = false;
    // The Config the flow was started with, remembered so main.cpp can rebuild
    // the live client (with the freshly-acquired token) on Success.
    api::Config authConfig;
    // Set by the overlay's "Use offline (mock)" / Cancel escape; main.cpp
    // consumes it to dismiss the overlay and keep the current (mock) client.
    bool requestAuthCancel = false;
    // Launch-perf: DeviceCodeFlow::begin() does a BLOCKING network POST (device
    // code request). Calling it in setup_app_state (pre-first-frame) put a full
    // auth-server round-trip on the windowed launch critical path — the single
    // biggest OURS cost when auth is configured but no token exists (a real
    // https server adds ~hundreds of ms to ~1s; an unreachable one blocks for
    // the whole connect timeout, ~5s). We now DEFER begin(): setup_app_state
    // sets authNeedsBegin=true (window paints immediately, overlay shows a
    // "requesting code…" state) and LoaderSystem kicks begin() on a worker via
    // authBeginFuture, exactly like the async list fetch. Nothing about the
    // flow's behavior changes — only WHEN the first request fires (off the
    // launch path).
    bool authNeedsBegin = false;
    std::future<void> authBeginFuture;
    bool authBeginPending = false;

    // ==== Feature #3: composer message queue =============================
    // When the user sends a message into a session that ALREADY has a reply /
    // stream in flight, we QUEUE it (FIFO) instead of dropping or interleaving.
    // The loader drains ONE queued send per session as soon as that session's
    // current send/stream completes, preserving order. The composer (render)
    // side: (a) pushes onto this via enqueue_send() instead of setting
    // requestSendPrompt directly when a send is already pending for the target;
    // (b) reads pending_send_count(id) to show "N queued" + sending_for(id) for
    // a per-session "sending…" indicator. Keyed by session id so each thread's
    // queue is independent and drafts-per-session are unaffected.
    struct PendingSend {
        std::string sessionId;
        std::string prompt;
        api::OutgoingMessage message;
        std::uint64_t qid = 0;  // this Mac's handle while it travels
        // True while the message is on its way to the server's queue,
        // and for the short stretch after confirmation while it waits
        // for a snapshot that started late enough to know about it.
        bool outgoing = false;
        bool closesEdit = false;
        bool confirmed = false;
        std::uint64_t confirmedInput = 0;
    };
    std::vector<PendingSend> pendingSendQueue;
    std::uint64_t nextQueuedId = 1;
    // A queued message being edited in a composer (the reference's queued
    // edit, 0.8.4, and D123456789: it is not consumed mid-edit). Mirrored each
    // frame from each pane's composer state; while a qid is here, that
    // thread's queue holds -- the message, and everything behind it, waits.
    // A vector, grown on demand: nothing caps the document at the 32
    // panes a fixed array here used to assume. Splitting a long strip
    // down a few dozen times, or restoring one somebody else split, gets
    // there without any exotic input.
    std::vector<std::uint64_t> queuedEditing;
    std::uint64_t& queued_editing(int paneIndex) {
        const std::size_t at = static_cast<std::size_t>(std::max(0, paneIndex));
        if (queuedEditing.size() <= at) queuedEditing.resize(at + 1, 0);
        return queuedEditing[at];
    }
    // The server queue's local companions: the edit held off it, the
    // rows a reader expanded, and the work that changes it. Jobs run one
    // at a time, because editing is a removal and then a send, and those
    // two must not race each other or a delete pressed beside them.
    std::map<std::string, api::HeldQueuedEdit> heldEdits;
    std::set<std::string> heldEditsLoaded;
    std::set<std::uint64_t> expandedQueued;
    struct QueueJob {
        enum class Kind { SendInput, Op, ExecClear, SwitchSensitive } kind = Kind::Op;
        std::string sessionId;
        int pane = 0;
        api::OutgoingMessage message;
        api::QueueOpKind op = api::QueueOpKind::Remove;
        std::uint64_t input = 0;
        std::uint64_t local = 0;  // the outgoing row this send confirms
        std::string text;
        // What settling this job means beyond the wire: an edit opening,
        // or a held edit finally let go.
        bool opensEdit = false;
        bool closesEdit = false;
    };
    std::deque<QueueJob> queueJobs;
    std::optional<QueueJob> queueJobInFlight;
    std::future<api::Result<std::string>> queueJobFuture;
    // Sessions whose snapshot this Mac owes itself after a queue change.
    // A set, because a refetch already in flight when the change landed
    // can't be the answer to it.
    std::set<std::string> queueRefreshOwed;
    // Empty Return pressed while a queued send was still travelling.
    // The press meant "deliver what I can see", so it's remembered
    // until those sends settle rather than dropped -- interrupting
    // straight away would deliver a queue the travelling row hadn't
    // joined yet, and doing nothing read as Return being broken.
    // `hadQueue` says a delivery is still owed once they settle: the
    // snapshot already held rows, or a travelling send confirmed. A
    // send that failed doesn't set it, so a press whose whole queue
    // failed doesn't turn into a Stop.
    struct DeferredDeliver {
        int pane = 0;
        bool hadQueue = false;
    };
    std::map<std::string, DeferredDeliver> deliverWhenQueued;
    std::map<std::string, std::future<api::Result<api::Session>>> queueRefreshes;
    // Confirmed local rows each in-flight refresh is late enough to
    // settle. A refresh that started before a confirmation can't retire
    // that row, however fresh its answer looks when it lands.
    std::map<std::string, std::vector<std::uint64_t>> queueRefreshCovers;
    // /clear, per session: first the confirming strip, then armed until
    // the next message seeds the new life.
    std::set<std::string> clearConfirming;
    std::set<std::string> clearArmed;
    // Each session's own skill catalog. Pending and failed both offer
    // nothing; only a ready snapshot puts rows in the menu, and it
    // replaces the legacy rows whole.
    struct SkillCatalog {
        enum class State { Unknown, Pending, Ready, Failed, Absent } state = State::Unknown;
        std::vector<api::SkillCatalogEntry> rows;
        std::future<api::Result<std::vector<api::SkillCatalogEntry>>> future;
    };
    std::map<std::string, SkillCatalog> skillCatalogs;
    // A title set on New Chat by /title, with the message that followed it.
    std::string slashTitle;

    const api::HeldQueuedEdit* held_edit(const std::string& id) const {
        const auto it = heldEdits.find(id);
        return it == heldEdits.end() ? nullptr : &it->second;
    }
    // What the queue cards draw for one pane's session.
    std::vector<hanabi::composer_queue::Row> queue_rows(const std::string& id,
                                                         const api::Session* session) const {
        std::vector<hanabi::composer_queue::Outgoing> outgoing;
        for (const auto& q : pendingSendQueue)
            if (q.sessionId == id) outgoing.push_back({q.qid, q.message, q.closesEdit, q.confirmedInput});
        static const std::vector<api::QueuedInput> kNone;
        return hanabi::composer_queue::rows(
            session != nullptr && session->summary.id == id ? session->queue : kNone,
            outgoing, held_edit(id));
    }
    std::set<std::string> expandedTables;
    std::map<std::string, std::pair<int, int>> tableSorts;  // key -> (column, +1/-1)
    bool wrapCodeLines = true;
    std::vector<std::vector<std::string>> menuTableRows;
    std::string requestReadWrite;
    std::map<std::string, std::int64_t> readMirrored;
    std::future<api::Result<api::InboxStateWrite>> readWriteFuture;
    [[nodiscard]] bool queue_held(const std::string& id) const {
        for (std::uint64_t q : queuedEditing) {
            if (q == 0) continue;
            for (const auto& p : pendingSendQueue)
                if (p.qid == q && p.sessionId == id) return true;
        }
        return false;
    }
    PendingSend* queued_by_id(std::uint64_t qid) {
        for (auto& p : pendingSendQueue)
            if (p.qid == qid) return &p;
        return nullptr;
    }
    // The queued messages for `id`, oldest first.
    std::vector<const PendingSend*> queued_for(const std::string& id) const {
        std::vector<const PendingSend*> out;
        for (const auto& p : pendingSendQueue)
            if (p.sessionId == id) out.push_back(&p);
        return out;
    }

    // True while ANY send/stream is in flight for `id` (so the composer can
    // disable/queue and show a spinner). Covers the synchronous reply path
    // (sendPending), the collect+drain stream path (streamCollecting /
    // streamActive), all scoped to the matching session id.
    bool sending_for(const std::string& id) const {
        return (sendPending && sendSessionId == id) ||
               (steerPending && steerSessionId == id) ||
               (streamCollecting && streamPendingSession == id) ||
               (streamActive && streamSessionId == id);
    }

    model::SendSlots send_slots() const {
        return {streamActive, streamCollecting, sendPending, steerPending};
    }

    // Whether `id` can take the loader's one slot for this kind of send
    // right now. Another conversation holding the slot blocks it just as
    // surely as its own turn does; the request itself is no place to wait.
    bool send_blocked(model::SendSlot slot, const std::string& id) const {
        return model::send_blocked(send_slots(), slot, sending_for(id));
    }

    model::SendSlot send_slot_for(const std::string& id) const {
        return client_for(id) && client_for(id)->supports_stream()
                   ? model::SendSlot::Stream
                   : model::SendSlot::Reply;
    }

    model::SendRoute send_route(model::SendSlot slot, const std::string& id,
                                bool requestOccupied = false) const {
        return model::route_send(
            send_slots(), slot, sending_for(id), requestOccupied,
            client_for(id) && client_for(id)->supports_server_queue());
    }

    // How many messages are queued (not yet sent) for `id`.
    size_t pending_send_count(const std::string& id) const {
        size_t n = 0;
        for (const auto& p : pendingSendQueue)
            if (p.sessionId == id) ++n;
        return n;
    }

    // Enqueue a user send for `id`. The composer calls this for EVERY send; the
    // loader decides whether to dispatch immediately (nothing in flight) or
    // hold it in the queue. Ordered per session (push_back = FIFO).
    void enqueue_send(const std::string& id, api::OutgoingMessage message) {
        if (!message.target.valid()) {
            message.target.session_id = id;
            message.target.draft_key = id;
            message.target.pane_index = 0;
        }
        const std::string prompt = message.text;
        pendingSendQueue.push_back(
            PendingSend{id, prompt, std::move(message), nextQueuedId++});
    }

    // A message for the server's queue: drawn as outgoing until a
    // snapshot started after its confirmation owns it.
    void send_to_queue(api::OutgoingMessage message, bool closesEdit = false) {
        const std::string id = message.target.session_id;
        api::disk_cache::outbox_add_async(id, message);
        const std::uint64_t local = nextQueuedId++;
        pendingSendQueue.push_back(
            PendingSend{id, message.text, message, local, true, closesEdit});
        QueueJob job;
        job.kind = QueueJob::Kind::SendInput;
        job.sessionId = id;
        job.pane = clamp_pane(message.target.pane_index);
        job.message = std::move(message);
        job.local = local;
        job.closesEdit = closesEdit;
        queueJobs.push_back(std::move(job));
    }

    // A send that can't start now, put somewhere the reader can see it.
    // A backend that holds its own queue gets the input immediately --
    // the journal command is the same one a streamed turn opens with,
    // attachments included, so an idle thread starts its run there and
    // the live subscription brings the reply back. The outgoing card
    // stands until the snapshot the confirmation owes replaces it with
    // whatever the server made of it. Only a backend with no queue
    // keeps the local list, on disk as well as on screen.
    void queue_blocked_send(api::OutgoingMessage message,
                            model::SendRoute route) {
        const std::string id = message.target.session_id;
        if (route == model::SendRoute::ServerQueue) {
            send_to_queue(std::move(message));
        } else {
            api::disk_cache::outbox_add_async(id, message);
            enqueue_send(id, std::move(message));
        }
    }

    void enqueue_send(const std::string& id, const std::string& prompt) {
        api::OutgoingMessage message;
        message.text = prompt;
        message.target = api::OutgoingTarget{0, id, id};
        pendingSendQueue.push_back(PendingSend{id, prompt, std::move(message), nextQueuedId++});
    }

    // ==== Session rename (durable echo, never local optimism) =============
    // A right-click on a sidebar row opens rowMenu at the cursor; picking
    // "Rename…" opens the modal on renameSessionId with the current title in
    // renameDraft. Confirming parks the one-shot request for the loader, which
    // sends it and waits for the server's `session_renamed` echo — the title in
    // the sidebar and on the tab changes only when that echo lands. A refusal
    // comes back in renameError and the modal stays open with the text intact.
    bool rowMenuOpen = false;
    std::string rowMenuSessionId;
    // A right-click on a SHELF row (a built-in or a saved view) opens the same
    // menu surface on the view's store id instead: Rename / Delete / Save
    // Current Filter As / Restore Default Views. One open flag for both, so
    // Escape, the arrow keys, the activation gate and the transient-UI census
    // treat a view menu exactly as they treat a conversation menu. The two
    // ids are never both set.
    std::string rowMenuViewId;
    float rowMenuX = 0.0f;
    float rowMenuY = 0.0f;
    // The native arm's state for the row/view menu: whether this opening has
    // asked AppKit yet (once per opening), and the snapshot + generation of
    // the NSMenu if it did. Cleared with the menu; a close while AppKit still
    // tracks cancels the NSMenu.
    bool rowMenuNativeTried = false;
    long long rowMenuFocusBefore = -1;
    std::string rowMenuNativeScope;  // the opening the native state belongs to
    hanabi::native_menu::Open nativeRowMenu;
    void open_view_menu(std::string viewId, float x, float y) {
        rowMenuOpen = true;
        rowMenuSessionId.clear();
        rowMenuViewId = std::move(viewId);
        rowMenuX = x;
        rowMenuY = y;
        menuCursor = {};
        rowMenuNativeTried = false;
        rowMenuNativeScope.clear();
        nativeRowMenu.clear();
    }
    bool messageMenuOpen = false;
    std::string messageMenuSessionId;
    std::string messageMenuMessageId;
    std::string messageMenuLinkId;
    std::string messageMenuLinkUrl;
    float messageMenuX = 0.0f;
    float messageMenuY = 0.0f;
    bool messageMenuNativeTried = false;
    std::string messageMenuNativeScope;
    hanabi::native_menu::Open nativeMessageMenu;
    void open_message_menu(std::string sessionId, std::string messageId, float x, float y) {
        close_row_menu();
        messageMenuOpen = true;
        messageMenuSessionId = std::move(sessionId);
        messageMenuMessageId = std::move(messageId);
        messageMenuLinkId.clear();
        messageMenuLinkUrl.clear();
        messageMenuX = x;
        messageMenuY = y;
        menuCursor = {};
        messageMenuNativeTried = false;
        messageMenuNativeScope.clear();
        nativeMessageMenu.clear();
    }
    void close_message_menu() {
        messageMenuOpen = false;
        messageMenuSessionId.clear();
        messageMenuMessageId.clear();
        menuTableRows.clear();
        messageMenuLinkId.clear();
        messageMenuLinkUrl.clear();
        menuCursor = {};
        if (nativeMessageMenu.open()) hanabi::native_menu::cancel(nativeMessageMenu.generation);
        messageMenuNativeTried = false;
        messageMenuNativeScope.clear();
        nativeMessageMenu.clear();
    }
    const api::Session* session_with_messages(const std::string& id) const {
        for (std::size_t i = 0; i < active_pane_count(); ++i)
            if (panes[i].openSession && panes[i].openSession->summary.id == id)
                return &*panes[i].openSession;
        return nullptr;
    }
    void close_row_menu() {
        rowMenuOpen = false;
        rowMenuFocusBefore = -1;
        rowMenuSessionId.clear();
        rowMenuViewId.clear();
        menuCursor = {};
        if (nativeRowMenu.open()) {
            if (std::getenv("HANABI_NATIVE_MENU_LOG"))
                std::fprintf(stderr, "[native-menu] close_row_menu while native %s tracks: cancelling\n",
                             nativeRowMenu.scope.c_str());
            hanabi::native_menu::cancel(nativeRowMenu.generation);
        }
        rowMenuNativeTried = false;
        rowMenuNativeScope.clear();
        nativeRowMenu.clear();
    }

    // ==== Toast (a transient bar with one action) ==========================
    // A bulk archive raises one so the action can be taken back without
    // retracing every row; one thread doesn't, because its row leaving the
    // list is receipt enough. Never persisted — a toast that outlived the launch that raised
    // it would offer to undo something already forgotten.
    //
    // Star and mute raise one for the same reason from the other direction:
    // both are one small click on a hovered row, neither moves the thread
    // anywhere the eye would notice, and a mute in particular is invisible
    // until the notification it swallowed never arrives.
    //
    // Which toggle Undo re-runs is carried HERE rather than inferred from the
    // message text: the bar knew only how to unarchive, so a mute toast wired
    // to the same button would have archived the thread instead of unmuting it.
    enum class ToastUndo { None, Mute, Star, CopyText, FolderDelete, BulkArchive, RetryArchive };
    static constexpr float kToastSeconds = 10.0f;
    std::string toastMessage;
    std::string toastUndoSessionId;  // empty = no Undo affordance
    ToastUndo toastUndoKind = ToastUndo::None;
    bool toastRetryArchived = false;
    float toastSecondsLeft = 0.0f;
    void raise_toast(std::string message, std::string undoSessionId,
                     ToastUndo kind, bool retryArchived = false) {
        toastRetryArchived = retryArchived;
        // An acknowledgement ("Archived", "Muted") must not erase the one
        // notice holding words the person cannot otherwise reach. The held
        // notice wins; the acknowledgement is dropped, which is the right
        // way round -- its action is already done and undoable from the row.
        if (toastHolds) return;
        toastMessage = std::move(message);
        toastUndoSessionId = std::move(undoSessionId);
        // An id with no action behind it would paint an Undo button that does
        // nothing, so the two travel together or not at all.
        toastUndoKind = toastUndoSessionId.empty() ? ToastUndo::None : kind;
        if (toastUndoKind == ToastUndo::None) toastUndoSessionId.clear();
        toastSecondsLeft = kToastSeconds;
    }
    // The text a Copy toast puts on the clipboard, plus the names of any
    // files that were staged with it, so a message that could not be sent
    // can be taken back by the person who wrote it rather than sitting in a
    // file they will never look in. Held here, not on disk, because it is
    // what the one visible affordance copies.
    std::string toastCopyText;
    // A Copy toast does NOT time out. Every other toast is an
    // acknowledgement -- archived, muted -- and ten seconds is right for
    // those. This one holds the only words the person can still get back,
    // and a notice that expires is not access: it stays until they copy it
    // or dismiss it, and it is raised again from the retained record after
    // a restart.
    bool toastHolds = false;
    // The outbox record this notice speaks for, so copying it can retire the
    // record and dismissing it cannot.
    std::string toastCopySessionId;
    std::string toastCopyLocalId;
    // Whether files rode with the message. Copy takes their NAMES, never
    // their bytes, so the button says "Copy text" when that distinction
    // matters and the record is never retired on a copy.
    bool toastCopyHasFiles = false;
    // Acknowledging a blocked-unsent record: by the message's own local_id
    // (stable, unique per composed message -- keying on text would merge
    // two messages that say the same thing), persisted in Settings so it
    // survives a restart. The record itself is never removed by this: Copy
    // cannot take file bytes, so the text and its attachments stay in the
    // outbox either way. This is only "do not raise that one at me again".
    [[nodiscard]] bool blocked_seen(const std::string& localId) const {
        return Settings::get().is_blocked_acknowledged(localId);
    }
    // Set when a blocked notice is retired, so the loader raises the next
    // unseen record on its own next pass -- the queue, without a queue.
    bool requestNextBlockedNotice = false;
    void note_blocked_seen(const std::string& localId) {
        Settings::get().set_blocked_acknowledged(localId);
    }
    void raise_copy_toast(std::string message, std::string copyText,
                          std::string recordId = {}, std::string recordLocalId = {},
                          bool hasFiles = false) {
        toastCopyHasFiles = hasFiles;
        toastMessage = std::move(message);
        toastCopyText = std::move(copyText);
        toastCopySessionId = std::move(recordId);
        toastCopyLocalId = std::move(recordLocalId);
        toastUndoSessionId.clear();
        toastUndoKind = ToastUndo::CopyText;
        toastHolds = true;
        toastSecondsLeft = kToastSeconds;
    }
    void dismiss_toast() {
        toastCopyText.clear();
        toastCopySessionId.clear();
        toastCopyLocalId.clear();
        toastCopyHasFiles = false;
        toastHolds = false;
        toastMessage.clear();
        toastUndoSessionId.clear();
        toastUndoKind = ToastUndo::None;
        toastSecondsLeft = 0.0f;
    }

    bool renameOpen = false;
    std::string renameSessionId;
    std::string renameDraft;
    std::string renameError;
    // Counts refused names in the prompt, so the modal can hand the caret
    // back on EVERY refusal even when the message repeats.
    std::uint32_t renameRefusals = 0;
    // Set by Return in the field (the listener cannot decide anything — see the
    // composerSubmit note above); routed by the modal on the next frame.
    bool renameSubmit = false;
    // The composer's Stop: one-shot session id for the loader, then the
    // future it waits on. `interruptPending` keeps the button's slot showing
    // a spinner until the server has taken it (the reference: ProgressView in the
    // send slot); a refusal lands in the notice row's command slot.
    // Which pane's composer owns the open strip popover (model / effort /
    // plan / nodes / fold): the flags above are one set, the composers are
    // two, and a picker belongs to the chip that was pressed.
    int composerPopoverPane = 0;
    std::string requestInterruptId;
    // Whose interrupt the future is carrying. Its own field, because
    // interruptSettlingId is the list refresh's debt and a list that
    // already shows the thread stopped clears it -- sometimes in the
    // very pass before this future is handled, which owed the queue
    // refresh to an empty id and left the delivered row on screen.
    std::string interruptInFlightId;
    std::future<api::Result<std::string>> interruptFuture;
    bool interruptPending = false;
    struct HaltWrite {
        std::string sessionId;
        hanabi::halt::Intent intent = hanabi::halt::Intent::Halt;
        std::uint64_t ticket = 0;
        int pane = 0;
    };
    std::unordered_map<std::string, hanabi::halt::Serializer> haltSerializers;
    std::deque<HaltWrite> haltWrites;
    std::optional<HaltWrite> haltInFlight;
    std::future<hanabi::halt::Outcome> haltFuture;
    std::unordered_set<std::string> haltAwaitingObservation;
    std::unordered_set<std::string> haltMarkUnconfirmed;
    static bool halt_log_on() { return std::getenv("HANABI_HALT_LOG") != nullptr; }
    std::unordered_set<std::string> captionLogArm;
    std::string halt_confirmation_note(const std::string& id) const {
        std::string note;
        if (haltAwaitingObservation.count(id)) note = "sent, not confirmed";
        else if (haltMarkUnconfirmed.count(id)) note = "sub-agent containment not yet confirmed";
        if (halt_log_on() && !note.empty()) {
            static std::string lastLogged;
            const std::string key = id + "|" + note;
            if (key != lastLogged || captionLogArm.count(id)) {
                lastLogged = key;
                std::fprintf(stderr, "[halt] caption %s note='%s' awaiting=%zu markUnconfirmed=%zu (this=%p)\n",
                             id.c_str(), note.c_str(), haltAwaitingObservation.count(id),
                             haltMarkUnconfirmed.count(id), static_cast<const void*>(this));
            }
        }
        return note;
    }
    std::unordered_map<std::string, hanabi::halt::Intent> haltRetryable;

    void request_halt(const std::string& id, hanabi::halt::Intent intent, int pane) {
        auto& sz = haltSerializers[id];
        if (const auto w = sz.raise(intent))
            haltWrites.push_back(HaltWrite{id, w->intent, w->ticket, pane});
    }
    void retry_halt(const std::string& id, int pane) {
        const auto it = haltRetryable.find(id);
        if (it == haltRetryable.end()) return;
        auto& sz = haltSerializers[id];
        if (const auto w = sz.retry(it->second))
            haltWrites.push_back(HaltWrite{id, w->intent, w->ticket, pane});
    }
    void halt_observed(const std::string& id, const hanabi::halt::Observation& now,
                       hanabi::halt::Serializer::Source source =
                           hanabi::halt::Serializer::Source::Hello) {
        const auto it = haltSerializers.find(id);
        if (halt_log_on())
            std::fprintf(stderr,
                         "[halt] observed %s src=%s own=%d mark=%d contained=%s serializer=%s awaiting=%zu\n",
                         id.c_str(), source == hanabi::halt::Serializer::Source::Hello ? "hello" : "frame",
                         now.own_halted ? 1 : 0, now.own_mark ? 1 : 0, now.contained_by.c_str(),
                         it == haltSerializers.end() ? "none" : "yes", haltAwaitingObservation.count(id));
        if (it == haltSerializers.end()) return;
        if (source == hanabi::halt::Serializer::Source::Hello) {
            const auto a = haltAwaitingObservation.erase(id);
            const auto m = haltMarkUnconfirmed.erase(id);
            if (halt_log_on()) {
                std::fprintf(stderr, "[halt] cleared %s awaiting-=%zu mark-=%zu (this=%p)\n", id.c_str(),
                             a, m, static_cast<const void*>(this));
                captionLogArm.insert(id);
            }
        }
        if (const auto w = it->second.observed(now, source))
            haltWrites.push_back(HaltWrite{id, w->intent, w->ticket, 0});
        if (source == hanabi::halt::Serializer::Source::Hello)
            if (const auto r = haltRetryable.find(id);
                r != haltRetryable.end() && hanabi::halt::satisfied(r->second, now))
                haltRetryable.erase(r);
    }
    bool halt_in_flight_for(const std::string& id) const {
        if (haltAwaitingObservation.count(id) || haltMarkUnconfirmed.count(id)) return true;
        const auto it = haltSerializers.find(id);
        return it != haltSerializers.end() && it->second.in_flight();
    }
    // The session whose stop the server took; the next list refresh that
    // shows it no longer running is adopted into the open transcript's
    // summary (one shot). Nothing is applied before the server says so.
    std::string interruptSettlingId;
    // The pane whose composer pressed Stop, so a refusal's notice shows there.
    int requestInterruptPane = 0;
    int interruptPane = 0;
    std::string requestRenameId;     // one-shot: what the loader should send
    std::string requestRenameTitle;
    int requestRenamePane = -1;
    bool renamePending = false;      // in flight; the modal shows a spinner
    std::string renameInFlightId;
    std::future<api::Result<std::string>> renameFuture;

    // A model / effort change for ONE session (spec 115), captured at the
    // press: the session id and the pane it was pressed in travel with the
    // request, so a pane switch or a tab close between press and echo cannot
    // redirect it, and the outcome lands on the pane it came from. The panel
    // draws "current" from the session's FOLDED tuning (ServingModel), never
    // from the click; `tuningInFlight` is the ask the footnote is waiting on,
    // `tuningOutcome` what the last one came to.
    struct SessionOptionsAsk {
        std::string sessionId;
        int pane = 0;
        api::SessionOptionsPatch patch;
    };
    std::optional<SessionOptionsAsk> requestSessionOptions;  // one-shot
    std::optional<SessionOptionsAsk> tuningInFlight;
    std::future<api::Result<api::SessionOptionsEcho>> tuningFuture;
    // The last change's outcome, for the panel's footnote, typed: Refused is
    // the server's typed no (nothing journaled; the rows may act again);
    // Unconfirmed is "sent, no confirmation" -- the outcome is UNKNOWN, so
    // the rows stay closed for that session until a fresh open of it (a new
    // attach) re-reads what the server actually holds. Never retried blind.
    enum class TuningOutcome { None, Refused, Unconfirmed };
    TuningOutcome tuningOutcome = TuningOutcome::None;
    std::string tuningOutcomeText;       // the server's words / the dry note
    std::string tuningOutcomeSessionId;  // whose it is
    void note_tuning_outcome(TuningOutcome o, std::string text, std::string sid) {
        tuningOutcome = o;
        tuningOutcomeText = std::move(text);
        tuningOutcomeSessionId = std::move(sid);
    }
    void clear_tuning_outcome() {
        tuningOutcome = TuningOutcome::None;
        tuningOutcomeText.clear();
        tuningOutcomeSessionId.clear();
    }

    // "Compact now" (ClientCmd `compact`, spec 155/314). One ask per gesture,
    // owned by the session and pane it was pressed in. The KEY is minted at
    // the press and kept on the gesture: a retry of that gesture reuses it,
    // and no new key is ever minted for an unknown outcome -- a keyed retry
    // is answered with the original request, an unkeyed one would queue a
    // second compaction. What the button shows comes from the FOLDS
    // (Session::pending_compaction from the attach; the stream's compacting /
    // compacted), never from the send: a send that returned "ok" proves
    // SENT, and the panel says "Sent, waiting for the server to queue it"
    // until the attach shows the pending slot filled.
    struct CompactionAsk {
        std::string sessionId;
        int pane = 0;
        api::CompactionRequest request;
    };
    std::optional<CompactionAsk> requestCompaction;  // one-shot
    std::optional<CompactionAsk> compactionInFlight;
    std::future<api::Result<std::string>> compactionFuture;
    enum class CompactionOutcome { None, Sending, Sent, Refused, Unconfirmed, Unsupported };
    struct CompactionGesture {
        CompactionOutcome outcome = CompactionOutcome::None;
        std::string text;             // the server's words / the dry note
        api::CompactionRequest last;  // the gesture's request, key included
    };
    std::map<std::string, CompactionGesture> compactionBySession;
    const CompactionGesture* compaction_gesture(const std::string& sid) const {
        auto it = compactionBySession.find(sid);
        return it == compactionBySession.end() ? nullptr : &it->second;
    }
    void note_compaction_outcome(const std::string& sid, CompactionOutcome o,
                                 std::string text) {
        auto& g = compactionBySession[sid];
        g.outcome = o;
        g.text = std::move(text);
    }
    // The gesture is answered -- its receipt ends -- when the server shows
    // it knows the KEY: the attach's compact_keys carries it (a keyed retry
    // deduped with no frame settles here too, and keys persist after the
    // slot is consumed), or a stream compact_requested carried it. A bare
    // pending slot is never proof by itself: another key's slot settles
    // nothing of ours. Both entry points are the production rule the tests
    // drive.
    bool settle_compaction_if_known(const std::string& sid, const api::Session& fresh) {
        const auto it = compactionBySession.find(sid);
        if (it == compactionBySession.end()) return false;
        const std::string& key = it->second.last.idempotency_key;
        if (key.empty()) return false;
        if (fresh.compact_keys.find(key) == fresh.compact_keys.end()) return false;
        compactionBySession.erase(it);
        return true;
    }
    bool settle_compaction_if_key(const std::string& sid, const std::string& key) {
        const auto it = compactionBySession.find(sid);
        if (it == compactionBySession.end() || key.empty()) return false;
        if (it->second.last.idempotency_key != key) return false;
        compactionBySession.erase(it);
        return true;
    }
    // Whether a session's pending slot is OUR gesture's: compact_keys maps
    // our key to the slot's request seq. A slot with another request is a
    // queued compaction (the panel shows it) but not our receipt.
    // compact_applied names the request it consumed: the slot is cleared only
    // when it IS that request. An applied event for an older request (out of
    // order, replayed) leaves a newer queued request in place; a slot whose
    // request is unknown (0, pre-seq) is cleared only by an applied 0.
    // A snapshot is at least as new as what a pane holds when its compact_keys
    // knows every key the pane knows. Contract (the journal server's session code
    // projection.rs, `compact_keys`): folds from durables, "an entry here is
    // never removed" (the input_keys discipline it mirrors); the one reset is
    // ForkBoundary at a forked journal's genesis, which precedes any attach
    // to that session. So a snapshot missing a known key was fetched BEFORE
    // that request was journaled -- an older refetch landing late, which
    // must not roll the slot back. Orders COMPACTION state only; access and
    // every other attach fact are adopted regardless.
    static bool compaction_snapshot_not_older(const api::Session& have,
                                              const api::Session& fresh) {
        for (const auto& [key, seq] : have.compact_keys)
            if (fresh.compact_keys.find(key) == fresh.compact_keys.end()) return false;
        return true;
    }
    // What one attach's greeting teaches a cached Session about its slot:
    // access follows EVERY attach (a permission change is authoritative
    // whenever it arrives); the compaction slot and its keys follow only a
    // snapshot that is not older than what the pane already knows (the
    // server's compact_keys only grow, so a snapshot missing a known key was
    // fetched earlier and cannot roll the slot back).
    static void adopt_slot_facts(api::Session& into, const api::Session& fresh) {
        into.access = fresh.access;
        if (!compaction_snapshot_not_older(into, fresh)) return;
        into.pending_compaction = fresh.pending_compaction;
        into.compact_keys = fresh.compact_keys;
    }
    static bool clear_pending_slot_if_applied(api::Session& s, std::int64_t appliedRequest) {
        if (!s.pending_compaction) return false;
        if (s.pending_compaction->request != appliedRequest) return false;
        s.pending_compaction.reset();
        return true;
    }
    bool pending_slot_is_ours(const std::string& sid, const api::Session& s) const {
        if (!s.pending_compaction) return false;
        const auto it = compactionBySession.find(sid);
        if (it == compactionBySession.end()) return false;
        const auto k = s.compact_keys.find(it->second.last.idempotency_key);
        return k != s.compact_keys.end() && k->second == s.pending_compaction->request;
    }

    std::string requestForkSourceId;
    std::optional<api::OutgoingMessage> requestForkMessage;
    std::string requestForkTitle;
    int requestForkPane = 0;
    // The fork in flight is a side chat: the loader files the child
    // under its parent and opens it beside the parent instead of
    // leaving a new thread in the list. Held until the future settles.
    bool requestForkSideChat = false;
    bool forkPending = false;
    api::OutgoingMessage forkMessage;
    std::string forkError;
    std::string forkRestoreDraft;
    std::string forkRestoreSessionId;
    std::future<api::Result<api::CreateOutcome>> forkFuture;
    // `/issue <what needs doing>` (issue_system.h): the request, the filing in
    // flight, and -- on a refusal -- the command handed back to its composer.
    std::string requestIssueText;
    std::string requestIssueSession;
    int requestIssuePane = 0;
    bool issuePending = false;
    std::string issueText;
    std::string issueSession;
    int issuePane = 0;
    std::future<api::Result<api::issues::Filed>> issueFuture;
    std::string issueRestoreDraft;
    std::string issueRestoreSessionId;
    std::string issueError;
    std::string lastIssueUrl;  // the last issue filed, for scripted tests
    // Help > Report a Bug (bug_report_system.h): the sheet, its text, which
    // board, the window capture taken as it opened, and the filing.
    bool showBugReport = false;
    // The markup sheet over a staged picture (ecs/markup_system.h): which
    // staged attachment (composer target, index, and its path when opened --
    // a different path there means it changed and the sheet closes), the
    // marks so far, the tool, and the drag in flight (canvas points).
    bool markupOpen = false;
    api::OutgoingTarget markupTarget;
    std::size_t markupIndex = 0;
    std::string markupPath;
    hanabi::markup::Markup markup;
    hanabi::markup::Tool markupTool = hanabi::markup::Tool::Arrow;
    bool markupDragging = false;
    hanabi::markup::Point markupDragStart, markupDragNow;
    std::string markupError;
    int markupSerial = 0;
    void open_markup(const api::OutgoingTarget& t, std::size_t index, const std::string& path) {
        markupOpen = true;
        markupTarget = t;
        markupIndex = index;
        markupPath = path;
        markup = {};
        markupTool = hanabi::markup::Tool::Arrow;
        markupDragging = false;
        markupError.clear();
    }
    // The Companion (companion_system.h): a diff or a task, read in-app.
    CompanionState companion;
    // The Companions themselves, one per conversation
    // (companion_container.h). Only the focused conversation's is drawn,
    // and only its showing tab has a view; the rest is records.
    companion_container::Records companions;
    bool companionsLoaded = false;
    std::string companionLoadedKey;  // session + tab the content states hold
    bool companionRosterOpen = false;
    // A docked Companion doesn't cover the app; an overlay one does. The
    // container keeps this current so key owners don't have to know
    // postures.
    bool companionCovers = false;
    struct CompanionHost {
        bool valid = false;
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
        std::string session;
        int pane = -1;
    };
    CompanionHost companionHost;  // carved by the shell each frame
    CompanionHost companionContent;  // below the container's chrome
    std::string bugReportText;
    bool bugReportBackend = false;  // false = this app's board
    bool bugReportAttach = true;
    std::string bugReportCapture;   // "" = none taken
    std::string bugReportSurface = "menu";
    std::string bugReportError;
    bool bugReportPending = false;
    int bugReportFocusFrames = 0;
    std::future<api::Result<api::issues::Filed>> bugReportFuture;

    std::uint64_t sessionCatalogRevision = 1;

    void mark_session_catalog_changed() {
        ++sessionCatalogRevision;
        if (sessionCatalogRevision == 0) sessionCatalogRevision = 1;
    }

    // Bumps when a thread's title (or the set of threads) changes, so the
    // transcript re-measures rows that draw a thread reference by title.
    unsigned threadTitlesEpoch = 1;
    std::size_t threadTitlesHash_ = 0;
    void note_titles(const std::vector<api::SessionSummary>& rows) {
        std::size_t h = rows.size();
        const std::hash<std::string> hs;
        for (const auto& s : rows) h = h * 1000003u ^ (hs(s.id) * 31u + hs(s.title));
        if (h != threadTitlesHash_) {
            threadTitlesHash_ = h;
            ++threadTitlesEpoch;
        }
    }

    // Threads this client created untitled and the server may still be
    // naming (api/generated_title_wait.h; the reference's
    // GeneratedTitleWait). Noted by the loader when an unnamed create
    // lands, settled here when a catalog row arrives with a real name.
    api::generated_title_wait::Tracker generatedTitleWait;

    void replace_sessions(std::vector<api::SessionSummary> replacement) {
        // One conversation, one row, in the sidebar and in search alike
        // (api/session_catalog.h): every list surface reads this catalogue.
        api::catalog::keep_one_row_per_id(replacement);
        set_aside_side_chats(replacement);
        for (const auto& s : replacement)
            if (!s.title.empty() && s.title != "(untitled)" &&
                !api::create_title::is_placeholder(s.title))
                generatedTitleWait.settle(s.id);
        carry_held_clocks(replacement, sessions);
        // A fresh row with no event clock keeps a cold row's clock too.
        for (auto& row : replacement)
            if (!row.last_event_unix_ms)
                if (auto held = coldSessions.find(row.id))
                    row.last_event_unix_ms = held->last_event_unix_ms;
        apply_space_filing(replacement);
        apply_web_folders(replacement);
        note_titles(replacement);
        std::vector<api::SessionSummary> hot, cold;
        hot.reserve(std::min<std::size_t>(replacement.size(), 4096));
        for (auto& row : replacement)
            (row_goes_cold(row) ? cold : hot).push_back(std::move(row));
        replacement.clear();
        replacement.shrink_to_fit();
        coldSessions.replace_rows(std::move(cold));
        sessions = std::move(hot);
        mark_session_catalog_changed();
    }

    static void carry_held_clocks(std::vector<api::SessionSummary>& fresh,
                                  const std::vector<api::SessionSummary>& held) {
        api::wire_clock::carry_held_rows(fresh, held);
    }

    // Apply a settled title everywhere it shows: the session list (sidebar
    // rows) and the open transcript. Tab captions are derived from the summary
    // every frame, so they follow with no work here.
    void apply_renamed_title(const std::string& id, const std::string& title) {
        generatedTitleWait.settle(id);
        promote_cold(id);
        bool changed = false;
        bool subagentChanged = false;
        for (auto& s : sessions)
            if (s.id == id && s.title != title) {
                s.title = title;
                changed = true;
            }
        if (changed) note_titles(sessions);
        for (auto& s : subagentSessions)
            if (s.id == id && s.title != title) {
                s.title = title;
                subagentChanged = true;
            }
        if (const auto side = sideChatRows.find(id); side != sideChatRows.end())
            side->second.title = title;
        for (Pane& p : panes)
            if (p.openSession && p.openSession->summary.id == id)
                p.openSession->summary.title = title;
        if (changed) mark_session_catalog_changed();
        if (subagentChanged) {
            ++subagentCatalogRevision;
            if (subagentCatalogRevision == 0) subagentCatalogRevision = 1;
        }
    }

    // The echo of a session-options change (the merged layer) REPLACES the
    // folded tuning of that session wherever it is open. Bound to the
    // session id the ask carried, never to a pane index: a pane that has
    // moved on to another thread is left alone, and an echo for a session no
    // pane shows any more changes nothing. Returns how many panes took it.
    int apply_session_tuning(const std::string& id, const api::SessionOptionsEcho& echo) {
        int applied = 0;
        for (Pane& p : panes) {
            if (!p.openSession || p.openSession->summary.id != id) continue;
            auto& m = p.openSession->model;
            m.model_pinned = !echo.model.empty();
            m.requested = m.model_pinned ? echo.model : m.harness_default;
            m.requested_effort = echo.effort;
            m.autocompact_pct = echo.autocompact_pct;
            m.serving = m.requested;
            m.fallback = false;
            ++applied;
        }
        return applied;
    }

    void apply_starred(const std::string& id, bool starred) {
        promote_cold(id);
        bool changed = false;
        for (auto& s : sessions)
            if (s.id == id && s.starred != starred) {
                s.starred = starred;
                changed = true;
            }
        bool childChanged = false;
        for (auto& s : subagentSessions)
            if (s.id == id && s.starred != starred) {
                s.starred = starred;
                childChanged = true;
            }
        for (Pane& p : panes)
            if (p.openSession && p.openSession->summary.id == id)
                p.openSession->summary.starred = starred;
        if (changed) mark_session_catalog_changed();
        if (childChanged) bump_subagent_catalog_revision();
    }

    // Set (or clear, nullopt) the archive overlay itself.
    void apply_archived_override(const std::string& id, std::optional<bool> v) {
        promote_cold(id);
        bool changed = false;
        for (auto& s : sessions)
            if (s.id == id && s.archive_override != v) {
                s.archive_override = v;
                changed = true;
            }
        bool childChanged = false;
        for (auto& s : subagentSessions)
            if (s.id == id && s.archive_override != v) {
                s.archive_override = v;
                childChanged = true;
            }
        for (Pane& p : panes)
            if (p.openSession && p.openSession->summary.id == id)
                p.openSession->summary.archive_override = v;
        mark_session_catalog_changed();
        if (childChanged) bump_subagent_catalog_revision();
        (void)changed;
    }

    void apply_archived(const std::string& id, bool archived) {
        promote_cold(id);
        bool changed = false;
        for (auto& s : sessions)
            if (s.id == id && s.archive_override != archived) {
                s.archive_override = archived;
                changed = true;
            }
        bool childChanged = false;
        for (auto& s : subagentSessions)
            if (s.id == id && s.archive_override != archived) {
                s.archive_override = archived;
                childChanged = true;
            }
        for (Pane& p : panes)
            if (p.openSession && p.openSession->summary.id == id)
                p.openSession->summary.archive_override = archived;
        if (changed) mark_session_catalog_changed();
        if (childChanged) bump_subagent_catalog_revision();
    }

    // --- Attach-learned brakes, carried to the catalog --------------------
    //
    // Two brakes can be known to a thread that has been ATTACHED and not to
    // the catalog row beside it, and they differ in ONE decisive way:
    //
    //   replies_paused — a `WireState` key with NO summary-row equivalent. The
    //                    catalog can never carry it, so a fetched row saying
    //                    nothing says nothing at all. It must be remembered
    //                    and re-applied to every catalog that arrives, or the
    //                    next poll erases a fact the server never contradicted.
    //   frozen         — a summary-row key TOO. A row that arrives without it
    //                    is the server AFFIRMING the thread is not frozen, so
    //                    re-applying a remembered freeze over it would outvote
    //                    the server and pin a thaw the user can never clear.
    //
    // So the write-through is shared and the STICKINESS is not: an attach
    // publishes both to the catalog immediately (which is the whole point --
    // everything deciding what the UI does reads `find_summary`, not the
    // pane's copy), and only `replies_paused` survives the next catalog
    // replacement. A freeze lives exactly as long as a source keeps reporting
    // it, and a reattach that omits it clears it on the spot.
    struct AttachBrakes {
        bool replies_paused = false;
        bool frozen = false;
        std::string frozen_by;
        std::string frozen_reason;

        [[nodiscard]] bool any() const { return replies_paused || frozen; }
    };

    // The sticky set is paused ONLY, for the reason above. Ids, not brakes:
    // there is nothing else about a pause to remember.
    std::set<std::string> attachPausedIds;

    // Control modes are sticky for the pause's reason, only more so: a
    // catalog row may carry no set at all, and a poll that erased what an
    // attach learned would put a sensitive title back in Spotlight and its
    // body back in search. A row that DOES carry a set is the server
    // answering again, so it replaces what is remembered.
    struct ControlModeFact {
        std::optional<std::vector<std::string>> modes;
        bool unreadable = false;
    };
    std::map<std::string, ControlModeFact> knownControlModes;
    // Only a refusal needs remembering. Every live row carries an empty
    // Standard set, and storing that fact a row built a map the size of
    // the catalog to say nothing was refused; a Standard answer's job is
    // to erase a refusal remembered earlier, which this still does.
    void remember_control_modes(const std::string& id, ControlModeFact fact) {
        if (fact.unreadable || (fact.modes && !fact.modes->empty()))
            knownControlModes[id] = std::move(fact);
        else if (fact.modes)
            knownControlModes.erase(id);
    }

    void apply_control_modes(const std::string& id, ControlModeFact fact) {
        if (!fact.modes && !fact.unreadable) return;
        promote_cold(id);
        remember_control_modes(id, fact);
        const auto write = [&](api::SessionSummary& s) {
            s.control_modes = fact.modes;
            s.control_modes_unreadable = fact.unreadable;
        };
        bool changed = false;
        for (auto& s : sessions)
            if (s.id == id) {
                changed = s.control_modes != fact.modes ||
                          s.control_modes_unreadable != fact.unreadable;
                write(s);
            }
        for (auto& s : subagentSessions)
            if (s.id == id) write(s);
        for (Pane& pane : panes)
            if (pane.openSession && pane.openSession->summary.id == id)
                write(pane.openSession->summary);
        if (changed) mark_session_catalog_changed();
    }

    void remember_attach_brakes(const std::string& id,
                                const AttachBrakes& brakes) {
        if (brakes.replies_paused) attachPausedIds.insert(id);
        else attachPausedIds.erase(id);
    }

    // Seed from anything that already carries the flag -- the cached catalog
    // and cached transcripts on a cold start. Without this the first refresh
    // after a restart arrives key-absent, replaces the cached row, and the
    // pause mark is gone until the thread is opened again.
    //
    // A cached FREEZE is deliberately not seeded: the first live poll is a
    // fresher answer than the disk, and if the thread thawed while the app was
    // closed a seeded freeze would survive the poll that lifted it.
    void seed_attach_brakes_from(
        const std::vector<api::SessionSummary>& rows) {
        for (const auto& s : rows) {
            if (s.replies_paused) attachPausedIds.insert(s.id);
            if (s.control_modes || s.control_modes_unreadable)
                remember_control_modes(s.id, {s.control_modes, s.control_modes_unreadable});
        }
    }

    void overlay_attach_brakes(std::vector<api::SessionSummary>& rows) {
        for (auto& s : rows) {
            if (attachPausedIds.count(s.id) != 0) s.replies_paused = true;
            // An attach that listed this thread's asks outranks a catalog
            // row that couldn't know about them, empty list included.
            if (const auto asks = attachAsks.find(s.id);
                asks != attachAsks.end())
                s.asking = !asks->second.empty();
            if (s.control_modes || s.control_modes_unreadable) {
                remember_control_modes(s.id, {s.control_modes, s.control_modes_unreadable});
            } else if (const auto known = knownControlModes.find(s.id);
                       known != knownControlModes.end()) {
                s.control_modes = known->second.modes;
                s.control_modes_unreadable = known->second.unreadable;
            }
        }
    }

    // Write one attached session's brakes through to the catalog row and to
    // every pane showing it, so `find_summary` answers with them immediately
    // -- including the freeze, which is the point of doing this at all: a
    // freeze that landed after the last poll brakes the composer now rather
    // than at the next refresh.
    void apply_attach_brakes(const std::string& id,
                             const AttachBrakes& brakes) {
        promote_cold(id);
        remember_attach_brakes(id, brakes);
        const auto write = [&](api::SessionSummary& s) {
            s.replies_paused = brakes.replies_paused;
            s.frozen = brakes.frozen;
            s.frozen_by = brakes.frozen_by;
            s.frozen_reason = brakes.frozen_reason;
        };
        bool changed = false;
        for (auto& s : sessions)
            if (s.id == id) {
                if (s.replies_paused != brakes.replies_paused ||
                    s.frozen != brakes.frozen ||
                    s.frozen_by != brakes.frozen_by ||
                    s.frozen_reason != brakes.frozen_reason)
                    changed = true;
                write(s);
            }
        bool childChanged = false;
        for (auto& s : subagentSessions)
            if (s.id == id) {
                if (s.replies_paused != brakes.replies_paused ||
                    s.frozen != brakes.frozen ||
                    s.frozen_by != brakes.frozen_by ||
                    s.frozen_reason != brakes.frozen_reason)
                    childChanged = true;
                write(s);
            }
        for (Pane& p : panes)
            if (p.openSession && p.openSession->summary.id == id)
                write(p.openSession->summary);
        if (changed) mark_session_catalog_changed();
        if (childChanged) bump_subagent_catalog_revision();
    }

    // A thread the server REFUSED to attach. The refusal arrives on the pane
    // that tried to open it, but it is a fact about the thread, so it is
    // written through to the catalog row and every pane showing it, and it
    // outlives the next catalog replacement (the list poll knows nothing of
    // it). It lifts the moment an attach succeeds.
    struct AttachRefusal {
        std::string why;
        bool shadowed = false;
        api::ThreadTag tag = api::ThreadTag::None;
        api::ThreadState state = api::ThreadState::Unknown;
        std::string preview;
    };
    std::map<std::string, AttachRefusal> attachRefusals;

    // The last transcript fetch that failed for a session, whether it was
    // the open, a refresh, the backward history page, or the live attach.
    // This lives beside the refusal because it is also a fact about the
    // session rather than whichever pane happened to ask: a hidden tab's
    // failure still has to be on screen when somebody opens its cached
    // copy. `history` remembers which read Retry owes. Only a transcript
    // that actually lands clears it; an ask refresh answering, for
    // instance, doesn't turn an empty cached copy into an empty session.
    struct TranscriptFetchFailure {
        std::string why;
        bool history = false;
    };
    std::map<std::string, TranscriptFetchFailure> transcriptFetchFailures;

    static bool project_refusal(api::SessionSummary& s,
                                const std::string& why) {
        const bool changed = !wears_refusal(s, why);
        s.tag = api::ThreadTag::Failed;
        s.state = api::ThreadState::Attention;
        s.preview = why;
        return changed;
    }

    static bool wears_refusal(const api::SessionSummary& s,
                              const std::string& why) {
        return s.tag == api::ThreadTag::Failed &&
               s.state == api::ThreadState::Attention && s.preview == why;
    }

    static void shadow_row(AttachRefusal& refusal,
                           const api::SessionSummary& s) {
        refusal.shadowed = true;
        refusal.tag = s.tag;
        refusal.state = s.state;
        refusal.preview = s.preview;
    }

    static bool restore_row(const AttachRefusal& refusal,
                            api::SessionSummary& s) {
        if (!refusal.shadowed || !wears_refusal(s, refusal.why)) return false;
        s.tag = refusal.tag;
        s.state = refusal.state;
        s.preview = refusal.preview;
        return true;
    }

    void bump_subagent_catalog_revision() {
        ++subagentCatalogRevision;
        if (subagentCatalogRevision == 0) subagentCatalogRevision = 1;
    }

    void apply_attach_refusal(const std::string& id, const std::string& why) {
        // A refusal is always a failed transcript fetch too. Keeping the
        // history flag lets a refused backward page retry that page,
        // rather than asking for the window that already drew nothing.
        transcriptFetchFailures[id].why =
            why.empty() ? "The server refused this conversation." : why;
        promote_cold(id);
        AttachRefusal& refusal = attachRefusals[id];
        refusal.why = why;
        bool changed = false;
        bool subagentChanged = false;
        for (auto& s : sessions)
            if (s.id == id) {
                if (!refusal.shadowed) shadow_row(refusal, s);
                if (project_refusal(s, why)) changed = true;
            }
        for (auto& s : subagentSessions)
            if (s.id == id) {
                if (!refusal.shadowed) shadow_row(refusal, s);
                if (project_refusal(s, why)) subagentChanged = true;
            }
        for (Pane& p : panes)
            if (p.openSession && p.openSession->summary.id == id) {
                if (!refusal.shadowed) shadow_row(refusal, p.openSession->summary);
                project_refusal(p.openSession->summary, why);
            }
        if (changed) mark_session_catalog_changed();
        if (subagentChanged) bump_subagent_catalog_revision();
    }

    void clear_attach_refusal(const std::string& id) {
        auto it = attachRefusals.find(id);
        if (it == attachRefusals.end()) return;
        const AttachRefusal lifted = std::move(it->second);
        attachRefusals.erase(it);
        bool changed = false;
        bool subagentChanged = false;
        for (auto& s : sessions)
            if (s.id == id && restore_row(lifted, s)) changed = true;
        for (auto& s : subagentSessions)
            if (s.id == id && restore_row(lifted, s)) subagentChanged = true;
        for (Pane& p : panes)
            if (p.openSession && p.openSession->summary.id == id)
                restore_row(lifted, p.openSession->summary);
        if (changed) mark_session_catalog_changed();
        if (subagentChanged) bump_subagent_catalog_revision();
    }

    bool is_refused(const std::string& id) const {
        return attachRefusals.count(id) != 0;
    }

    const std::string* attach_refusal_reason(const std::string& id) const {
        auto it = attachRefusals.find(id);
        return it == attachRefusals.end() ? nullptr : &it->second.why;
    }

    void note_transcript_fetch_failure(const std::string& id,
                                       const std::string& why, bool refused,
                                       bool history = false) {
        if (id.empty()) return;
        transcriptFetchFailures[id] = {
            why.empty() ? "The conversation didn't load." : why, history};
        if (refused) apply_attach_refusal(id, transcriptFetchFailures[id].why);
    }

    void clear_transcript_fetch_failure(const std::string& id) {
        transcriptFetchFailures.erase(id);
        clear_attach_refusal(id);
    }

    const TranscriptFetchFailure* transcript_fetch_failure(
        const std::string& id) const {
        auto it = transcriptFetchFailures.find(id);
        return it == transcriptFetchFailures.end() ? nullptr : &it->second;
    }

    void overlay_attach_refusals(std::vector<api::SessionSummary>& rows) {
        if (attachRefusals.empty()) return;
        for (auto& s : rows) {
            auto it = attachRefusals.find(s.id);
            if (it == attachRefusals.end()) continue;
            if (!wears_refusal(s, it->second.why)) shadow_row(it->second, s);
            project_refusal(s, it->second.why);
        }
    }

    std::vector<api::SessionSummary> catalog_without_refusals(
        bool includeCold = true) const {
        std::vector<api::SessionSummary> rows = sessions;
        if (includeCold) {
            rows.reserve(catalog_size());
            scan_cold([&](const api::SessionSummary& s) { rows.push_back(s); });
        }
        if (attachRefusals.empty()) return rows;
        for (auto& s : rows) {
            auto it = attachRefusals.find(s.id);
            if (it != attachRefusals.end()) restore_row(it->second, s);
        }
        return rows;
    }

    void apply_muted(const std::string& id, bool muted) {
        promote_cold(id);
        bool changed = false;
        for (auto& s : sessions)
            if (s.id == id && s.muted != muted) {
                s.muted = muted;
                changed = true;
            }
        bool childChanged = false;
        for (auto& s : subagentSessions)
            if (s.id == id && s.muted != muted) {
                s.muted = muted;
                childChanged = true;
            }
        for (Pane& p : panes)
            if (p.openSession && p.openSession->summary.id == id)
                p.openSession->summary.muted = muted;
        if (changed) mark_session_catalog_changed();
        if (childChanged) bump_subagent_catalog_revision();
    }

    // ==== Feature #4: settings read from the API =========================
    // The user/account settings fetched from the backend so the app can verify
    // it is set up correctly. requestSettings kicks the async fetch (loader);
    // settings holds the last result; settingsState tracks the fetch. The
    // settings screen (render, separate stream) reads settings + settingsState.
    api::UserSettings settings;
    LoadState settingsState = LoadState::Idle;
    std::string settingsError;
    bool requestSettings = false;  // one-shot: set to trigger a fetch
    std::future<api::Result<api::UserSettings>> settingsFuture;
    bool settingsPending = false;

    // The declared compaction budget (api::Config::context_budget_tokens), for
    // a backend that reports none per session. Zero = undeclared, so the
    // composer shows a plain token figure instead of a bar.
    int64_t configuredContextBudget = 0;
};

// Layout rectangles recomputed each frame from the window size.
struct LayoutComponent : public afterhours::BaseComponent {
    struct Rect {
        float x = 0, y = 0, width = 0, height = 0;
    };
    Rect sidebar;
    Rect workspace;  // every card, below the 20pt drag band
    Rect tabStrip;  // the first strip's rect, for callers that need one
    float dragBandH = 20.0f;
    bool sidebarShown = true;
    Rect main;      // transcript / smart-view content (below the tab strip)
    Rect composer;  // chat input strip, pinned at the main pane's floor
    Rect composerCapsule;  // iss-xxxx: detached capsule inside `composer`
    // Room a plugin placement holds, carved out of the sidebar and the
    // workspace rather than painted over them. Zero when nothing is mounted
    // there, which is every window that never configured a store. Picture
    // in picture has no rect here: it is its own floating panel.
    Rect pluginSidebar;
    Rect pluginPanel;
    // Sidebar collapse model. `collapsed` picks the thin rail width; the
    // animated width is `sidebarAnimWidth`, tweened toward the target each
    // frame with a smoothstep ease (mirrors a sibling app's approach).
    bool sidebarCollapsed = false;
    float sidebarWidth = 280.0f;      // full, unfolded
    float sidebarRailWidth = 34.0f;   // folded thin rail
    float sidebarAnimWidth = 280.0f;  // current tweened width
    float sidebarAnimT = 1.0f;        // 0..1 progress of the current tween
    float sidebarAnimFrom = 280.0f;
    float sidebarAnimTarget = 280.0f;
    bool sidebarAnimCollapsed = false;  // the fold state the tween is for

    // The workspace starts 20pt down -- one fixed drag band over the tabs
    // only -- while the sidebar card keeps the full height and the lights
    // sit inside it. Over a backdrop the outer strip is 37, so content
    // starts at 57; a painted strip keeps 41 and content starts at 61.
    float tabStripHeight = 37.0f;
    float tabStripTabHeight = 37.0f;  // the selected tab; the rest are 33
    // Station layout (iss-xxxx): two extra rows above the tabs.
    static constexpr float kStationWorkspaceRowH = 26.0f;
    static constexpr float kStationChipRowH = 26.0f;
    static constexpr float kStationExtraH = kStationWorkspaceRowH + kStationChipRowH;
    bool stationLayout = false;
    float composerHeight = 98.0f;  // chat input strip height (0 hides it)
};

// ---- Tab components (VS Code-style closable content tabs) ----
// Each open thread is a Tab entity; the focused one has an ActiveTab marker.
struct Tab : public afterhours::BaseComponent {
    std::string sessionId;  // which thread this tab shows
    std::string label;      // display title
    // A KEPT tab is one the user committed to; a PREVIEW tab is a look. There
    // is at most one preview tab at a time — clicking another sidebar row
    // reuses it rather than piling a tab up per glance — and only a second
    // click on the same thread keeps it. A preview tab holds no live
    // subscription (so its transcript is frozen at the moment it was opened)
    // and is not restored on the next launch. Default true: anything that opens
    // a tab without saying otherwise is an explicit act, not a glance.
    bool keptOpen = true;
    // A PINNED tab survives "close others", restores on launch, and carries a
    // pin glyph before its title. Pinning is a deliberate act from the tab's
    // context menu; nothing pins a tab implicitly.
    bool pinned = false;
    std::string accessibleLabel;
    std::string closeAccessibleLabel;
    bool accessiblePinned = false;
    bool accessibleActive = false;
    int group = 0;
};

struct ActiveTab : public afterhours::BaseComponent {};

// Singleton: ordered list of open tab entities.
struct TabStripComponent : public afterhours::BaseComponent {
    std::vector<afterhours::EntityID> tabOrder;

    // ---- Drag-to-reorder state (set/read only by TabBarSystem) ------------
    // A press over a tab records it as a *candidate* drag (dragCandidate) with
    // the press-time cursor X and the tab's index; only once the cursor moves
    // past DRAG_THRESHOLD_PX do we promote it to an actual drag (dragging=true)
    // — so a plain click (no movement) still falls through to switch_to_tab.
    static constexpr float DRAG_THRESHOLD_PX = 4.0f;
    // invalid == "no candidate / not dragging". We use max() as the sentinel;
    // real EntityIDs start small so this never collides.
    afterhours::EntityID dragCandidate =
        std::numeric_limits<afterhours::EntityID>::max();
    bool dragging = false;      // promoted past the threshold this gesture
    float dragStartX = 0.0f;    // cursor X at press (for threshold + delta)
    float dragCurX = 0.0f;      // current cursor X while held
    float dragStartY = 0.0f;    // cursor Y at press: a drag DOWN into a pane
    float dragCurY = 0.0f;      // splits it (TabBarSystem, the reference's)
    size_t dragFromIndex = 0;   // tabOrder index of the tab being dragged
    // A Multiplex cell's tab has no entity: only the document knows it, so
    // tabOrder can't name the candidate and the drag carries the tab id
    // itself. Outer tabs fill it in too, which leaves the drop resolver one
    // spelling for both. The pane and the selection are the press's, because
    // a release that turns out to be a click has to focus and show what the
    // reader pressed, not wherever the pointer ended up.
    std::string dragTabId;
    bool dragMini = false;
    int dragSourcePane = -1;
    bool dragWasShown = false;
    // The last tab handle press, for the double-click that zooms. AppKit's
    // click count doesn't reach the immediate-mode pointer, so the strip
    // keeps the press it saw, the way the empty strip and the drag band do.
    std::string lastHandlePressId;
    double lastHandlePressAt = -1.0;

    bool has_drag_candidate() const {
        return dragMini ||
               dragCandidate != std::numeric_limits<afterhours::EntityID>::max();
    }
    void clear_drag() {
        dragCandidate = std::numeric_limits<afterhours::EntityID>::max();
        dragTabId.clear();
        dragMini = false;
        dragSourcePane = -1;
        dragWasShown = false;
        dragging = false;
        dragStartX = dragCurX = 0.0f;
        dragStartY = dragCurY = 0.0f;
        dragFromIndex = 0;
    }

    // ---- Chrome-style overflow scroll (set/read only by TabBarSystem) -----
    // When more tabs are open than fit at their min width, the strip stops
    // shrinking the tabs and scrolls instead. scrollX shifts every tab's
    // x-position left; it's clamped each frame to [0, maxScroll] by the
    // pure model (model::clamp_scroll / compute_max_scroll). A horizontal
    // wheel / shift+wheel over the strip adjusts it; selecting an off-screen
    // tab scrolls it into view (model::scroll_to_show).
    struct RunState {
        float scrollX = 0.0f;
        afterhours::EntityID visibleActive =
            std::numeric_limits<afterhours::EntityID>::max();
        size_t visibleActiveIndex = std::numeric_limits<size_t>::max();
        size_t visibleTabCount = 0;
        float visibleRunWidth = -1.0f;
        // Closing several tabs freezes the count the widths are computed
        // from until the pointer leaves, so the next close mark stays under
        // the cursor instead of the strip re-laying itself out each time.
        size_t frozenCount = 0;
        double lastEmptyPress = -1.0;
        float lastEmptyX = 0.0f;
    };
    std::vector<RunState> runStates;
    RunState& run_state(size_t index) {
        if (runStates.size() <= index) runStates.resize(index + 1);
        return runStates[index];
    }

    // ---- Right-click context menu state (set/read only by TabBarSystem) ---
    // A right-click on a tab opens a small overlay menu anchored at the cursor
    // with per-tab actions ("Copy Web URL", "Close others"). Dismissed on
    // click-away or after an action. menuTabId is the tab the menu acts on.
    bool menuOpen = false;
    afterhours::EntityID menuTabId =
        std::numeric_limits<afterhours::EntityID>::max();
    std::string menuSessionId;
    float menuX = 0.0f;         // cursor x at right-click (menu top-left)
    float menuY = 0.0f;         // cursor y at right-click
    // The native arm's state for this menu (see AppComponent::nativeRowMenu).
    bool menuNativeTried = false;
    long long menuFocusBefore = -1;
    hanabi::native_menu::Open nativeMenu;
    void close_menu() {
        menuOpen = false;
        menuFocusBefore = -1;
        menuTabId = std::numeric_limits<afterhours::EntityID>::max();
        menuSessionId.clear();
        if (nativeMenu.open()) {
            if (std::getenv("HANABI_NATIVE_MENU_LOG"))
                std::fprintf(stderr, "[native-menu] tab close_menu while native %s tracks: cancelling\n",
                             nativeMenu.scope.c_str());
            hanabi::native_menu::cancel(nativeMenu.generation);
        }
        menuNativeTried = false;
        nativeMenu.clear();
    }
};

// Is a modal sheet covering the app? Keyboard navigation behind one moves
// something the reader cannot see, so every key owner asks this first.
inline bool overlay_up(const AppComponent& app) {
    // Settings is NOT here any more: it is a tab, not a sheet over the app.
    // The sidebar beside it stays live -- reaching a conversation from
    // Settings is a click, the same as from any other tab -- and keyboard
    // owners behind it are not covering anything the reader cannot see.
    // The view editor and Space settings belong here too: Escape always
    // knew about them, but the copies of the ranking that feed composer
    // yield, typed seeding and the character backlog read this function,
    // so leaving them out kept the caret in the draft behind the scrim
    // (typing edited the message and Enter sent it).
    return app.renameOpen || app.viewEditor.open || app.spaceSettings.open ||
           app.connectService.open ||
           app.showShortcuts || app.showAuth || app.paletteOpen ||
           app.showBugReport || app.markupOpen || app.captureHelperOpen ||
           app.companionCovers;
}

inline bool composer_strip_surface_up(const AppComponent& app) {
    return app.slashMenuOpen || app.modelPopoverOpen || app.contextPopoverOpen ||
           app.planPopoverOpen || app.foldPopoverOpen || app.nodePopoverOpen ||
           app.changesPopoverOpen || app.serverDrafts.open || app.folderPopoverOpen ||
           app.optionsPopoverOpen || app.newChatSpacePickerOpen;
}

// Would a native web view stand over something this app drew? A subview
// always draws above the Metal in its rect, whatever layer the drawn thing
// asked for, and a page in a pane can't dodge the way the drawer could. So
// the pages hide -- they stay loaded, with their scroll and their sign-in --
// while a sheet, a drawn menu, a composer popover or a floating board is
// up. A native menu isn't here: AppKit puts that above every subview, and
// blinking a page away under one would be its own bug. A toast isn't here
// either, because this flag hides everything at once. The bar moves to
// room no view holds, and the mount pass gives up only the views under its
// ordinary place in the rare window where it fits nowhere clear.
inline bool web_views_hidden(const AppComponent& app,
                             const TabStripComponent* strip) {
    const bool drawnMenu =
        (app.rowMenuOpen && !app.nativeRowMenu.open()) ||
        (app.messageMenuOpen && !app.nativeMessageMenu.open()) ||
        (strip != nullptr && strip->menuOpen && !strip->nativeMenu.open()) ||
        app.gridMenuOpen;
    const bool suggestions = !app.searchQuery.empty() && app.searchFieldFocused &&
                             app.searchSuggestionsClosedFor != app.searchQuery;
    return overlay_up(app) || drawnMenu || composer_strip_surface_up(app) ||
           app.mentionMenuOpen || suggestions || app.boards.catchOpen ||
           app.boards.liveOpen || app.companionRosterOpen;
}

inline hanabi::ask::KeyOwnership key_ownership(const AppComponent& app,
                                               bool tabMenuOpen) {
    hanabi::ask::KeyOwnership own;
    own.modalSheet = overlay_up(app);
    own.recordingShortcut = app.shortcutRecording >= 0 || app.triageRecording >= 0 ||
                           app.globalRecording >= 0;
    own.transientUi = app.rowMenuOpen || app.messageMenuOpen ||
                      tabMenuOpen ||
                      app.any_find_open() || composer_strip_surface_up(app);
    return own;
}

inline unsigned keyboard_surfaces_up(const AppComponent& app,
                                     bool tabMenuOpen) {
    unsigned surfaces = 0;
    if (overlay_up(app)) surfaces |= model::kSurfaceModalSheet;
    if (app.shortcutRecording >= 0 || app.triageRecording >= 0 ||
        app.globalRecording >= 0)
        surfaces |= model::kSurfaceRecordingShortcut;
    if (app.rowMenuOpen) surfaces |= model::kSurfaceRowMenu;
    if (tabMenuOpen) surfaces |= model::kSurfaceTabMenu;
    if (app.any_find_open()) surfaces |= model::kSurfaceFind;
    if (app.askFocused) surfaces |= model::kSurfaceAskFocused;
    if (app.askOnScreen) surfaces |= model::kSurfaceAskWaiting;
    return surfaces;
}

inline bool ask_keys_live(const AppComponent& app, bool tabMenuOpen) {
    hanabi::ask::KeyOwnership own = key_ownership(app, tabMenuOpen);
    own.cardFocused = app.askFocused;
    return hanabi::ask::keys_live(own);
}

inline bool ask_input_live(const AppComponent& app, bool tabMenuOpen) {
    hanabi::ask::KeyOwnership own = key_ownership(app, tabMenuOpen);
    own.cardFocused = true;
    return hanabi::ask::input_live(own);
}

// Is the composer the thing a bare keystroke belongs to? Everything the escape
// ladder ranks above it -- a sheet, a menu, a popover, the find bar, a card
// holding the keyboard -- answers no, and so does a card merely WAITING for
// one: the letter typed at a pending question is the answer to it.
inline bool composer_typing_live(const AppComponent& app, bool tabMenuOpen) {
    return hanabi::ask::input_live(key_ownership(app, tabMenuOpen)) &&
           !app.askFocused && !app.askOnScreen;
}

}  // namespace ecs
