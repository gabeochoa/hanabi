#pragma once
#include "../api/list_failure.h"
#include <unordered_map>

// Drives async data loading. Reads request flags on AppComponent, launches
// std::async fetches against the Client, and polls the futures each frame,
// writing results back into AppComponent. Keeps the UI thread responsive.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <future>

#include "../settings.h"
#include "../util/send_diag.h"
#include "../util/prof.h"
#include "../api/attachments.h"
#include "../api/compaction.h"
#include "../api/tool_kinds.h"
#include "../api/session_changes.h"
#include "../api/create_outcome.h"
#include "../api/disk_cache.h"
#include "../ui/open_fetch.h"
#include "../ui/transcript_chrome.h"
#include "../util/switch_probe.h"
#include "../ui/slash_extras.h"
#include "load_older_model.h"
#include "created_at_walk.h"
#include "../test_hooks.h"
#include "../util/capture_clock.h"
#include "../native_snooze_prompt.h"
#include "../core/surface_tabs.h"
#include "transcript_reconcile.h"
#include "pane_state.h"
#include "tab_model.h"  // model::merge_panes
#include "ui_imports.h"
#include "../native_extras.h"
#include <thread>
#include "synced_preferences_driver.h"

namespace ecs {

// Large methods are defined in loader_unit.cpp and
// loader_drive_unit.cpp; the small helpers stayed here.
struct LoaderSystem : afterhours::System<AppComponent> {
    // MEMORY-LIGHT window: opening a thread fetches only the newest N messages
    // (you land at the bottom; older ones load on demand). ~40 keeps the
    // transcript's RAM/vertex cost bounded while still showing plenty of recent
    // context. Passed to get_session(id, N); the mock + http adapter both honor
    // it (http appends "?limit=N", mock returns the last N).
    static constexpr int kMessagesWindow = 40;
    static constexpr int kAskRefreshWindow = 1;

    // Debounce for LIVE (SSE) refetches: coalesce a burst of events into at
    // most one newest-N refetch per interval so we don't hammer the backend.
    static constexpr std::chrono::milliseconds kEventDebounce{1000};

    // The on-disk cache is ONLY for a real (network) backend. The mock is
    // already instant + deterministic, and its sample data must never be
    // polluted by — or leak into — a real backend's cache (or vice-versa). So
    // every disk-cache read/write is gated on the http backend being active.
    // Any real backend, not a named list -- the mock is synthetic and
    // regenerated each run, so persisting it would cache fiction.
    // The mock never touches the disk cache -- except under
    // HANABI_MOCK_DISK_CACHE=1, which audits use to measure what persisting
    // costs (scripts/cpu_audit.sh `persist*`).
    static bool disk_cache_enabled(const AppComponent& app) {
        static const bool mockDisk = [] {
            const char* v = std::getenv("HANABI_MOCK_DISK_CACHE");
            return v != nullptr && *v == '1';
        }();
        return app.backend_label != "mock" || mockDisk;
    }

    // Lay the user's machine-local per-session state back over a freshly
    // fetched (or cached) list. Settings is the durable source of truth for
    // both: a backend seeds its own starred flags on every list fetch and
    // knows nothing at all about this client's archive overlay, so without
    // this a star or an archive flipped in a prior launch is simply lost.
    static void apply_local_overlay(api::SessionSummary& s) {
        if (Settings::get().is_starred(s.id)) s.starred = true;
        if (Settings::get().is_muted(s.id)) s.muted = true;
        s.archive_override = Settings::get().get_archived(s.id);
    }

    static void apply_local_overlays(std::vector<api::SessionSummary>& out) {
        for (auto& s : out) apply_local_overlay(s);
    }

    // Creation times learned in earlier launches and this one, laid over a
    // catalog that arrives without them (created_at_walk.h).
    static void apply_created_at(AppComponent& app,
                                 std::vector<api::SessionSummary>& out) {
        if (!app.createdAtLoaded) {
            app.createdAtLoaded = true;
            if (disk_cache_enabled(app))
                for (auto& [id, secs] : api::disk_cache::load_created_at())
                    app.createdAt.emplace(id, secs);
        }
        hanabi::created_at::apply(app.createdAt, out);
    }

    // The walk that learns them: while the sidebar is sorted Oldest first,
    // ask about the next few sessions with no known creation time, one step
    // at a time, until every row has one or the server has said it cannot
    // answer. Choosing Recent activity stops it; nothing it learned is lost.
    static void walk_created_at(AppComponent& app);

    // Every route a transcript reaches a pane by -- LRU hit, cached disk read,
    // network attach -- runs through here, so the attach-learned brakes reach
    // the CATALOG summary whichever one wins the race. That matters because
    // everything deciding what the UI does reads `find_summary`, not the
    // pane's own copy.
    //
    // An attach is AUTHORITATIVE: a thaw or a resume sends the key absent and
    // the brake must lift. A CACHED restore is not -- it is a copy that
    // predates the answer -- so it may only speak for `replies_paused`, which
    // no catalog row can contradict. Its FREEZE is dropped: the live row
    // beside it is fresher, and a row with no `frozen` key is the server
    // saying the thread is not frozen.
    // The model and the file changes a sidebar row can show, learned from
    // a transcript that just reached a pane. Neither rides the catalog
    // row -- the model comes with an attach, and the files are folded from
    // applied edits the way the composer chip folds them -- so a thread
    // nobody has opened here simply doesn't have them yet.
    //
    // A transcript arrives as a window, so a later refetch can hold fewer
    // edits than an earlier read did. Applied edits don't un-happen, so
    // the counts only ever grow toward what this Mac has actually seen;
    // taking the window at face value would shrink a row because the
    // reader scrolled.
    static void learn_thread_row_facts(const api::Session& s) {
        if (api::session_modes_refuse_storage(s.summary)) {
            Settings::get().forget_thread_row_facts(s.summary.id);
            return;
        }
        hanabi::thread_rows::Learned facts;
        facts.model = !s.model.serving.empty() ? s.model.serving
                                                : s.model.requested;
        facts.effort = s.model.requested_effort;
        std::vector<api::changes::Call> calls;
        for (const api::Message& m : s.messages)
            if (!m.tool_input.empty())
                calls.push_back({m.subtitle, m.tool_input,
                                 m.tool_status == "completed", m.tool_node});
        const auto changed = api::changes::summary(api::changes::fold(calls));
        facts.files = changed.files;
        facts.additions = changed.additions;
        facts.deletions = changed.deletions;
        if (const auto* known =
                Settings::get().get_thread_row_facts(s.summary.id)) {
            facts.files = std::max(facts.files, known->files);
            facts.additions = std::max(facts.additions, known->additions);
            facts.deletions = std::max(facts.deletions, known->deletions);
            if (facts.model.empty()) {
                facts.model = known->model;
                facts.effort = known->effort;
            }
        }
        facts.learned_at = capture_clock::inbox_now();
        Settings::get().remember_thread_row_facts(s.summary.id, std::move(facts));
    }

    static void adopt_attach_brakes(AppComponent& app, const api::Session& s,
                                    bool authoritative) {
        learn_thread_row_facts(s);
        AppComponent::AttachBrakes brakes;
        brakes.replies_paused = s.summary.replies_paused;
        if (authoritative) {
            brakes.frozen = s.summary.frozen;
            brakes.frozen_by = s.summary.frozen_by;
            brakes.frozen_reason = s.summary.frozen_reason;
            app.apply_attach_brakes(s.summary.id, brakes);
            app.apply_control_modes(
                s.summary.id, {s.summary.control_modes, s.summary.control_modes_unreadable});
            app.halt_observed(s.summary.id,
                              hanabi::halt::Observation::from_state(
                                  s.summary.id, s.halted, s.halted_by, s.halted_reason));
            return;
        }
        if (!brakes.replies_paused) return;
        // Keep whatever the live catalog already says about the freeze rather
        // than clearing it with a stale copy's silence.
        if (const auto* known = app.find_summary(s.summary.id)) {
            brakes.frozen = known->frozen;
            brakes.frozen_by = known->frozen_by;
            brakes.frozen_reason = known->frozen_reason;
        }
        app.apply_attach_brakes(s.summary.id, brakes);
    }

    // A refetched transcript lands on the pane's rows rather than over them:
    // the tail is appended, changed rows are refreshed in place, and the
    // reader's anchor holds. Only a history with no row in common resets.
    // Returns false when the pane is not showing this thread.
    static void start_transcript_fetch(AppComponent& app, Pane& pane, const std::string& id,
                                       std::uint64_t since) {
        pane.transcriptPending = true;
        pane.transcriptPendingId = id;
        pane.transcriptPendingSince = since;
        pane.askLoadStamp = app.next_ask_load_stamp();
        std::shared_ptr<api::Client> c = app.client;
        pane.transcriptFuture = std::async(std::launch::async, [c, id, since] {
            return since == 0 ? c->get_session(id, kMessagesWindow)
                              : c->get_session_since(id, since, kMessagesWindow);
        });
    }

    static bool land_refetch(Pane& pane, api::Session fresh);

    static void drive_snooze_custom(AppComponent& app);

    static void drive_inbox_state(AppComponent& app) {
        drive_snooze_custom(app);
        app.inbox.drain(app.client, capture_clock::inbox_now(), [&app](const std::string& text) {
            app.raise_toast(text, "", AppComponent::ToastUndo::None);
        });
    }

    static void request_ask_refresh(AppComponent& app, const std::string& id) {
        if (id.empty() || !app.client) return;
        // A local chat parks no questions, so there's nothing to poll.
        if (api::chat_provider::is_id(id)) return;
        if (app.askRefreshes.count(id) != 0) return;
        auto& entry = app.askRefreshes[id];
        entry.stamp = app.next_ask_load_stamp();
        std::shared_ptr<api::Client> c = app.client;
        entry.future = std::async(std::launch::async, [c, id] {
            return c->get_session(id, kAskRefreshWindow);
        });
    }

    static void drain_ask_refresh(AppComponent& app) {
        for (auto it = app.askRefreshes.begin();
             it != app.askRefreshes.end();) {
            if (!it->second.future.valid()) {
                it = app.askRefreshes.erase(it);
                continue;
            }
            if (it->second.future.wait_for(std::chrono::seconds(0)) !=
                std::future_status::ready) {
                ++it;
                continue;
            }
            auto r = it->second.future.get();
            const std::string id = it->first;
            const std::uint64_t stamp = it->second.stamp;
            it = app.askRefreshes.erase(it);
            if (!r.ok) {
                app.note_transcript_fetch_failure(id, r.error, r.refused);
                continue;
            }
            if (r.value.summary.id == id) {
                // The attach answered, so the row isn't refused any more.
                // The fetch failure stays: this one-row read didn't land a
                // transcript, and clearing it could dress an empty cached
                // copy up as an empty conversation.
                app.clear_attach_refusal(id);
                adopt_attach_asks(app, r.value, /*authoritative=*/true, stamp);
                adopt_pending_compaction(app, r.value);
            }
        }
    }
    static bool park_ask_draft(AppComponent& app, const std::string& kept,
                               const std::string& session) {
        if (kept.empty() || session.empty()) return false;
        app.askRescued.keep(session, kept);
        return true;
    }

    static std::string ask_draft_text(const AppComponent& app,
                                      const std::string& askId) {
        const auto at = app.askState.answers.find(askId);
        if (at == app.askState.answers.end()) return {};
        for (const auto& [sid, asks] : app.attachAsks)
            for (const auto& a : asks)
                if (a.id() == askId)
                    return hanabi::ask::draft_text_of(a, at->second);
        return {};
    }

    static void adopt_turn_asks(AppComponent& app, const std::string& id,
                                const std::string& asksJson,
                                std::uint64_t stamp) {
        if (asksJson.empty()) return;
        const auto state = nlohmann::json::parse(asksJson, nullptr, false);
        if (state.is_discarded() || !state.is_object()) return;
        app.apply_attach_asks(
            id,
            app.without_dropped_asks(
                keep_newer_asks(
                    app, id,
                    keep_busy_ask(app, id,
                                  keep_probed_child_questions(
                                      app, id,
                                      api::elicitation::asks_from_state(state,
                                                                        id))),
                    stamp),
                stamp),
            stamp);
    }

    // The attach's pending-compaction slot onto every pane showing this
    // session: filled = the gesture was queued (its receipt ends); empty
    // after it was filled = a boundary took it up.
    // A snapshot is at least as NEW as what a pane holds when its compact_keys
    // knows every key the pane knows: the server's key map only grows (spec
    // 314 FR2), so a snapshot missing a known key was fetched BEFORE that
    // request was journaled -- an older refetch landing late. MEASURED
    // (probe_sending on d9153a7, FAIL runs): the pane read paneSlot=1 (queued
    // text drawn), then paneSlot=0 with the app still in flight -- a refetch
    // issued before the release landed after one issued after it and
    // cleared the slot. Keyed ordering, not arrival order, decides.
    static void adopt_pending_compaction(AppComponent& app, const api::Session& s) {
        const auto adopt = [&s](api::Session& into) {
            // One shared rule (AppComponent::adopt_slot_facts, unit-tested):
            // access follows every attach; the compaction slot and keys only
            // a snapshot that is not older than what the pane knows.
            AppComponent::adopt_slot_facts(into, s);
        };
        for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
            auto& pane = app.panes[i];
            if (!pane.openSession || pane.openSession->summary.id != s.summary.id) continue;
            adopt(*pane.openSession);
        }
        // MEASURED (probe_pane on 065d51a): after a tab round-trip the popover
        // was open and owned by t2 (flags right) yet showed no queued line --
        // the re-select restores the pane from transcriptCache, a snapshot
        // taken BEFORE the receipt landed, so the slot the pane had adopted
        // was gone. The cached copy carries the same facts now.
        app.transcriptCache.amend(s.summary.id, adopt);
        // Settled by the KEY (compact_keys), never by the slot alone: a
        // foreign or superseded slot confirms nothing of ours, and a keyed
        // retry the server deduped with no frame settles from the map.
        app.settle_compaction_if_known(s.summary.id, s);
    }

    static void adopt_attach_asks(AppComponent& app, const api::Session& s,
                                  bool authoritative, std::uint64_t stamp) {
        if (!authoritative) return;
        app.apply_attach_asks(
            s.summary.id,
            app.without_dropped_asks(
                keep_newer_asks(
                    app, s.summary.id,
                    keep_busy_ask(app, s.summary.id, s.pending_asks), stamp),
                stamp),
            stamp);
    }
    static std::vector<api::PendingAsk> keep_newer_asks(
        const AppComponent& app, const std::string& id,
        std::vector<api::PendingAsk> fresh, std::uint64_t stamp) {
        const auto* known = app.asks_for(id);
        if (known == nullptr) return fresh;
        for (const auto& a : *known) {
            if (!app.askState.born_after(a.id(), stamp)) continue;
            bool present = false;
            for (const auto& f : fresh)
                if (f.id() == a.id()) present = true;
            if (!present) fresh.push_back(a);
        }
        return fresh;
    }

    static std::vector<api::PendingAsk> keep_busy_ask(
        const AppComponent& app, const std::string& id,
        std::vector<api::PendingAsk> fresh) {
        if (app.askState.busyId.empty()) return fresh;
        if (app.ask_session_of(app.askState.busyId) != id) return fresh;
        const std::string busy = app.askState.busyId;
        for (const auto& a : fresh)
            if (a.id() == busy) return fresh;
        if (const auto* known = app.asks_for(id))
            for (const auto& a : *known)
                if (a.id() == busy) fresh.push_back(a);
        return fresh;
    }

    static std::vector<api::PendingAsk> keep_probed_child_questions(
        const AppComponent& app, const std::string& id,
        std::vector<api::PendingAsk> fresh) {
        const auto* known = app.asks_for(id);
        if (known == nullptr) return fresh;
        for (api::PendingAsk& f : fresh) {
            if (f.child_session.empty()) continue;
            for (const auto& a : *known)
                if (a.id() == f.id() && !a.child_keys_unknown &&
                    a.answerable_questions() > 0) {
                    f.questions = a.questions;
                    break;
                }
        }
        return fresh;
    }

    // Persist a freshly-fetched transcript AND enforce the user's cache cap.
    // Trimming right after a save is the natural "cache grew" trigger; the cap
    // comes from Settings (0 = Unlimited => trim_to_cap is a no-op). Archived +
    // least-recently-opened threads are evicted first (see disk_cache).
    // Every transcript write a refetch asks for -- counted before the mock's
    // no-disk rule, so an audit run says what a real backend would write.
    static std::atomic<long>& persist_requests() {
        static std::atomic<long> n{0};
        return n;
    }
    // What persisting costs THIS thread (the frame thread): wall time per
    // call, summed and worst (audit counters; HANABI_IDLE_TIMING prints them).
    struct PersistCost {
        long calls = 0;
        double totalMs = 0.0, maxMs = 0.0;
    };
    static PersistCost& persist_cost() {
        static PersistCost c;
        return c;
    }
    static void save_and_trim(const AppComponent& app, const api::Session& s) {
        persist_requests().fetch_add(1);
        if (!disk_cache_enabled(app)) return;
        const auto t0 = std::chrono::steady_clock::now();
        // A snapshot to the background writer (api/disk_cache.h): the JSON
        // build, the write and the cap check leave the frame thread. It used
        // to do all three here -- up to 13-16 ms in one frame.
        api::disk_cache::save_transcript_async(s, Settings::get().get_cache_cap_bytes());
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        auto& c = persist_cost();
        ++c.calls;
        c.totalMs += ms;
        c.maxMs = std::max(c.maxMs, ms);
    }

    // Flip the optimistic user bubble's sync badge (LocalOnly/Persisting ->
    // Synced/Failed). Finds it by app.optimisticSendId in the open transcript;
    // no-op if the id is empty or the thread was switched away.
    static Pane* target_pane(AppComponent& app,
                             const api::OutgoingTarget& target) {
        if (target.pane_index < 0 || target.pane_index >= 2) return nullptr;
        return &app.panes[static_cast<std::size_t>(target.pane_index)];
    }

    static Pane* target_transcript(AppComponent& app,
                                   const api::OutgoingMessage& message) {
        Pane* pane = target_pane(app, message.target);
        if (pane == nullptr || !pane->openSession ||
            pane->openSession->summary.id != message.target.session_id)
            return nullptr;
        return pane;
    }

    static void mark_optimistic(Pane* pane, const std::string& optimisticId,
                                api::SyncState st) {
        if (pane == nullptr || optimisticId.empty() || !pane->openSession) return;
        for (auto it = pane->openSession->messages.rbegin();
             it != pane->openSession->messages.rend(); ++it) {
            if (it->id == optimisticId) {
                it->sync = st;
                const std::size_t index =
                    pane->openSession->messages.size() - 1 -
                    static_cast<std::size_t>(std::distance(
                        pane->openSession->messages.rbegin(), it));
                pane->note_transcript_update(index);
                return;
            }
        }
    }

    // Carry still-PENDING local messages forward when a server transcript
    // replaces the open session. A just-sent optimistic user bubble
    // (sync == LocalOnly/Persisting/Failed) can vanish if the server refetch
    // lands before the backend has materialized that turn — the swap would
    // replace the transcript with a version that doesn't contain it yet (the owner:
    // "shows two checkmarks then disappears until the server responds"). Before
    // swapping, collect any pending-local messages from the CURRENT open
    // session that the incoming `fresh` transcript does NOT already contain (by
    // id AND by text, since the server may assign a new id), and append them so
    // they stay visible until a later refetch includes the real turn.
    static void reconcile_optimistic(const Pane& pane, api::Session& fresh) {
        // Only the same conversation. A pane keeps showing its old
        // session while the next one loads, and the fetch that lands
        // the new one would otherwise carry the old session's local
        // bubbles into it -- a reply from the chat somebody just left,
        // standing at the top of the chat they opened, and cached there.
        if (!pane.openSession ||
            pane.openSession->summary.id != fresh.summary.id)
            return;
        for (const auto& m : pane.openSession->messages) {
            // Any LOCALLY-ORIGINATED message (sync != None) is a candidate: a
            // just-sent bubble is LocalOnly/Persisting/Failed, and even after
            // the server ACKs it (flipped to Synced) the backend may take up to
            // ~30s to include the turn in a refetch — dropping it here made it
            // vanish for that whole window (the owner: "disappears after 30 seconds
            // before the server sends it back"). Carry it forward until the
            // server transcript ACTUALLY contains it (matched by id OR
            // role+text).
            if (m.sync == api::SyncState::None) continue;
            bool already = false;
            for (auto& f : fresh.messages) {
                if ((!m.id.empty() && f.id == m.id) ||
                    (f.role == m.role && !m.text.empty() && f.text == m.text)) {
                    for (auto& incoming : f.attachments) {
                        for (const auto& local : m.attachments) {
                            if (incoming.name != local.name ||
                                incoming.media_type != local.media_type)
                                continue;
                            if (incoming.path.empty()) incoming.path = local.path;
                            if (incoming.size_bytes == 0)
                                incoming.size_bytes = local.size_bytes;
                            break;
                        }
                    }
                    if (f.local_id.empty()) f.local_id = m.local_id;
                    already = true;
                    break;
                }
            }
            if (!already) fresh.messages.push_back(m);
        }
    }

    // Take a settled stream's synthetic rows out of this pane when `fresh`
    // finally carries the server's own turn. The socket does not always name
    // the rows it streamed, so reconcile cannot match them by id: without
    // this it appends the durable user, thinking, tool and reply rows under
    // the preview of themselves. A refetch that has not caught up changes
    // nothing, because the synthetic pair is still the only copy on screen.
    static void prune_settled_stream(AppComponent& app, Pane& pane,
                                     const api::Session& fresh);

    // ---- One pane's transcript, from request to painted ---------------------
    // Everything a pane needs done for it each frame: service its open
    // request, poll its disk read, poll its network fetch. It takes the PANE,
    // so the second pane is this same code with a different value rather than
    // a second, simpler, subtly different copy of it.
    //
    // That copy existed. The split pane used to be serviced by a forty-line
    // block below this one that had a cache hit and a network fetch and
    // nothing else: no disk-cache read, so a thread that was only on disk
    // opened blank in the right pane; no stale-while-revalidate, so it never
    // showed anything while it fetched; no error state, so a failed fetch was
    // a permanent "Loading...". Every one of those is a thing this function
    // does and that one did not.
    void service_pane(AppComponent& app, Pane& pane);

    void for_each_with(Entity&, AppComponent& app, float dt) override;

  private:
    int kickoffHeldFrames_ = 0;
    static void release_sent_attachments(api::OutgoingMessage& message,
                                         Pane* pane = nullptr) {
        for (auto& attachment : message.attachments) {
            api::disk_cache::remove_retained_attachment(attachment);
            attachment.path.clear();
        }
        if (pane == nullptr || !pane->openSession) return;
        for (auto& local : pane->openSession->messages) {
            if (local.local_id != message.local_id) continue;
            for (auto& attachment : local.attachments) attachment.path.clear();
        }
    }

    // Puts a refused message's text and files back in the composer that sent
    // it. It no longer carries the REASON: that used to be parked in
    // attachmentNotice, which now feeds the attachment slot of the one notice
    // row (ecs/composer_notice.h) -- so a create failure appeared in the send
    // slot AND again underneath it, and dismissing the top one revealed the
    // same sentence. A failure's reason belongs to the send slot alone.
    static void restore_to_composer(int paneIndex,
                                    const std::string& id,
                                    const api::OutgoingMessage& message,
                                    const std::string& notice) {
        (void)notice;
        auto& state = model::pane_states().touch(model::pane_key(paneIndex, id));
        if (state.replyDraft.empty()) state.replyDraft = message.text;
        else if (state.replyDraft.find(message.text) == std::string::npos)
            state.replyDraft = message.text + "\n\n" + state.replyDraft;
        for (const auto& attachment : message.attachments) {
            if (state.attachments.size() >= api::attachments::kMaxCount) break;
            if (std::find(state.attachments.begin(), state.attachments.end(),
                          attachment) == state.attachments.end())
                state.attachments.push_back(attachment);
        }
        state.replyDraftLoaded = true;
        state.persistedReplyDraft = state.replyDraft;
        state.persistedAttachments = state.attachments;
        api::disk_cache::save_draft_state_async(
            model::persisted_reply_key(paneIndex, id),
            api::disk_cache::Draft{state.replyDraft, state.attachments});
    }

    // ---- Settings-sync state (see drive_settings_sync) -------------------
    // Debounce window: coalesce a burst of preference clicks into one push.
    static constexpr std::chrono::milliseconds kSyncDebounce{1500};
    bool settings_sync_armed_ = false;   // debounce timer running
    bool settings_sync_pending_ = false; // a push is in flight
    std::chrono::steady_clock::time_point settings_sync_deadline_{};
    std::future<bool> settings_sync_future_;

    // ---- Message-send queue (FEATURE #3) ---------------------------------
    //
    // When a send can't take the loader's one stream or plain-reply slot
    // -- its own conversation's turn holds it, or another conversation's
    // does -- a backend with no queue of its own keeps it here, ordered.
    // This loader dispatches the first send whose slot is actually free.
    // Skipping a blocked stream for a plain reply behind it can't
    // reorder a conversation, because a conversation's owner always
    // asks for the same slot, so each one still drains FIFO.
    // ---- The outbox's READ side (api/outbox.h holds the policy) ----------
    //
    // Every prompt is written to disk before it is sent. Nothing read it back:
    // `disk_cache::outbox_list` had no caller in src, tests or tools, so a send
    // that failed left its entry on disk forever and a crash mid-send restored
    // nothing. The design note that specified the feature says so itself --
    // "HONEST GAP: there is no reconnect-DRAIN yet ... the user must re-send"
    // (LOCAL_FIRST_DESIGN.md) -- and docs/COMMIT_AUDIT.md CB3 found the same
    // hole from the code. These four functions are that drain.
    //
    // Three rules shape it and each one is a bug that would otherwise exist:
    //
    //   * A retry must not re-ADD its own prompt to the store it came from,
    //     or one failed send becomes two entries, then four.
    //   * A retry must not paint a SECOND bubble for a turn already on screen.
    //   * The user's own queued sends go first. A retry is old work; a
    //     keystroke is not.

    // Is this (id, prompt) the dispatch drive_outbox() just issued? Consumes
    // the flag, so the answer is true exactly once per retry.
    static bool claim_outbox_dispatch(AppComponent& app, const std::string& id,
                                      const api::OutgoingMessage& message) {
        if (!app.outboxSuppressAdd) return false;
        if (app.outboxRetryId != id ||
            app.outboxRetryMessage.local_id != message.local_id)
            return false;
        app.outboxSuppressAdd = false;
        app.outboxRetryMessage = {};
        return true;
    }

    // Find the locally-originated bubble already holding `prompt` and take it
    // over as the optimistic bubble for this attempt, rather than appending a
    // duplicate. True if one was adopted.
    static bool adopt_local_bubble(Pane& pane,
                                   const api::OutgoingMessage& message,
                                   std::string& optimisticId) {
        if (!pane.openSession) return false;
        for (auto it = pane.openSession->messages.rbegin();
             it != pane.openSession->messages.rend(); ++it) {
            if (it->role != api::Role::User) continue;
            // An exact local id is identity, whatever the sync mark says:
            // a local store's row carries no mark, and it's still the
            // bubble this retry owns.
            if (it->sync == api::SyncState::None &&
                (message.local_id.empty() || it->local_id != message.local_id))
                continue;
            if (!message.local_id.empty() && !it->local_id.empty()
                    ? it->local_id != message.local_id
                    : it->text != message.text)
                continue;
            it->sync = api::SyncState::Persisting;
            it->local_id = message.local_id;
            it->attachments = message.attachments;
            optimisticId = it->id;
            const std::size_t index =
                pane.openSession->messages.size() - 1 -
                static_cast<std::size_t>(std::distance(
                    pane.openSession->messages.rbegin(), it));
            pane.note_transcript_update(index);
            return true;
        }
        return false;
    }

    static bool same_local_message(const api::Message& row,
                                   const api::OutgoingMessage& message) {
        if (!message.local_id.empty() && !row.local_id.empty())
            return row.local_id == message.local_id;
        return row.text == message.text;
    }

    static void mark_local_prompt(Pane& pane,
                                  const api::OutgoingMessage& message,
                                  api::SyncState st) {
        if (!pane.openSession) return;
        for (auto it = pane.openSession->messages.rbegin();
             it != pane.openSession->messages.rend(); ++it) {
            if (it->role != api::Role::User) continue;
            if (it->sync == api::SyncState::None) continue;
            if (!same_local_message(*it, message)) continue;
            it->sync = st;
            it->local_id = message.local_id;
            it->attachments = message.attachments;
            const std::size_t index =
                pane.openSession->messages.size() - 1 -
                static_cast<std::size_t>(
                    std::distance(pane.openSession->messages.rbegin(), it));
            pane.note_transcript_update(index);
            return;
        }
    }

    static void drop_local_prompt(Pane& pane,
                                  const api::OutgoingMessage& message) {
        if (!pane.openSession) return;
        auto& msgs = pane.openSession->messages;
        for (auto it = msgs.begin(); it != msgs.end(); ++it) {
            if (it->role != api::Role::User) continue;
            if (it->sync == api::SyncState::None) continue;
            if (!same_local_message(*it, message)) continue;
            msgs.erase(it);
            pane.note_transcript_reset();
            return;
        }
    }

    static void sync_stream_transcript(AppComponent& app, int ownerIndex) {
        Pane& owner = app.panes[static_cast<std::size_t>(ownerIndex)];
        if (!owner.openSession) return;
        for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
            if (static_cast<int>(i) == ownerIndex) continue;
            Pane& pane = app.panes[i];
            if (!pane.openSession || pane.selectedId != owner.selectedId) continue;
            pane.openSession->messages = owner.openSession->messages;
            pane.note_transcript_reset();
        }
    }

    static void sync_stream_message(AppComponent& app, int ownerIndex,
                                    std::size_t messageIndex) {
        Pane& owner = app.panes[static_cast<std::size_t>(ownerIndex)];
        if (!owner.openSession || messageIndex >= owner.openSession->messages.size())
            return;
        for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
            if (static_cast<int>(i) == ownerIndex) continue;
            Pane& pane = app.panes[i];
            if (!pane.openSession || pane.selectedId != owner.selectedId) continue;
            if (pane.openSession->messages.size() !=
                owner.openSession->messages.size()) {
                pane.openSession->messages = owner.openSession->messages;
                pane.note_transcript_reset();
                continue;
            }
            pane.openSession->messages[messageIndex] =
                owner.openSession->messages[messageIndex];
            pane.note_transcript_update(messageIndex);
        }
    }

    static void note_outbox_failure(AppComponent& app, const std::string& id,
                                    api::OutgoingMessage message,
                                    api::SendFailureKind kind) {
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        message.auto_retry = kind == api::SendFailureKind::Retryable;
        api::disk_cache::outbox_remove_message_async(id, message.local_id);
        api::disk_cache::outbox_add_async(id, message);
        app.outboxRetry.adopt(id, message);
        app.outboxRetry.failed(id, message, now);
        fprintf(stderr,
                "[outbox] send failed for %s; %zu prompt(s) held on disk, "
                "%s (attempt %d)\n",
                id.c_str(), app.outboxRetry.count_for(id),
                message.auto_retry ? "retrying" : "waiting for a manual retry",
                app.outboxRetry.attempts_for(id, message));
    }

    // Paint any unconfirmed prompt for the OPEN thread that the transcript
    // does not already contain. This is what makes a crash mid-send visible
    // after a relaunch: the server never heard the prompt, so no refetch will
    // ever produce it, and without this the user's words are on disk and
    // nowhere else.
    // The next blocked-unsent record the person has not already quieted,
    // raised as the notice that offers its words back. One at a time, each
    // with its own dismiss; nothing is ever removed here.
    static bool raise_next_blocked_notice(AppComponent& app) {
        for (const auto& id : api::disk_cache::outbox_sessions()) {
            if (!model::is_surface_tab(id)) continue;
            for (const auto& kept : api::disk_cache::outbox_messages(id)) {
                if (app.blocked_seen(kept.local_id)) continue;
                std::string copy = kept.text;
                if (!kept.attachments.empty()) {
                    copy += "\n\n[attachments kept: ";
                    for (std::size_t k = 0; k < kept.attachments.size(); ++k) {
                        if (k) copy += ", ";
                        copy += kept.attachments[k].name;
                    }
                    copy += "]";
                }
                app.raise_copy_toast(
                    "A message had no conversation to go to. It was never "
                    "sent; its text can be copied here, and it is kept.",
                    std::move(copy), id, kept.local_id,
                    !kept.attachments.empty());
                return true;
            }
        }
        return false;
    }

    static void restore_outbox_bubbles(AppComponent& app, Pane& pane) {
        if (!pane.openSession) return;
        const std::string id = pane.openSession->summary.id;
        if (app.outboxRetry.count_for(id) == 0) return;
        const std::size_t firstAdded = pane.openSession->messages.size();
        for (const auto& e : app.outboxRetry.entries()) {
            if (e.sessionId != id) continue;
            api::OutgoingMessage message = e.message;
            if (message.local_id.empty()) {
                message.local_id = "legacy-" + id + "-" +
                                   std::to_string(firstAdded);
                message.text = e.prompt;
            }
            bool present = false;
            for (const auto& m : pane.openSession->messages) {
                if (m.role != api::Role::User) continue;
                if ((!message.local_id.empty() && m.local_id == message.local_id) ||
                    (m.local_id.empty() && m.text == message.text)) {
                    present = true;
                    break;
                }
            }
            if (present) continue;
            api::Message um;
            um.role = api::Role::User;
            um.id = id + "-ob" +
                    std::to_string(pane.openSession->messages.size());
            um.local_id = message.local_id;
            um.text = message.text;
            um.attachments = message.attachments;
            um.created_at = static_cast<int64_t>(std::time(nullptr));
            um.sync = api::SyncState::LocalOnly;
            pane.openSession->messages.push_back(std::move(um));
            pane.scrollBottomPending = id;
        }
        const std::size_t added = pane.openSession->messages.size() - firstAdded;
        if (added != 0) pane.note_transcript_append(firstAdded, added);
    }

    void drive_outbox(AppComponent& app);

    // The server queue's work, one job at a time. A confirmed send
    // keeps its outgoing row until a later snapshot settles it, an op
    // waits for its durable echo, and every settlement owes the pane a fresh snapshot -- the snapshot, not this
    // client, says what the queue holds now.
    void drive_queue_jobs(AppComponent& app);

    void drive_send_queue(AppComponent& app) {
        if (app.pendingSendQueue.empty() || !app.client || std::getenv("HANABI_QUEUE_DEMO")) return;
        if (app.requestSend || app.requestStream) return;
        // The first queued send that can start. Dispatching one into a
        // taken slot would only have the intercept queue it again, a
        // frame later and no nearer sent.
        for (auto it = app.pendingSendQueue.begin();
             it != app.pendingSendQueue.end(); ++it) {
            if (it->outgoing) continue;  // the server's, once it lands
            const std::string id = it->sessionId;
            const model::SendSlot slot = app.send_slot_for(id);
            if (app.send_blocked(slot, id)) continue;
            // A queued message open for editing holds its thread's queue: it
            // is not sent mid-edit, and nothing behind it overtakes it.
            if (app.queue_held(id)) continue;
            api::OutgoingMessage message = std::move(it->message);
            app.pendingSendQueue.erase(it);
            app.outboxRetryId = id;
            app.outboxRetryMessage = message;
            app.outboxSuppressAdd = true;
            if (slot == model::SendSlot::Stream)
                app.requestStream = std::move(message);
            else
                app.requestSend = std::move(message);
            return;
        }
    }

    // ---- Settings read (FEATURE #4) --------------------------------------
    //
    // On requestSettings, fetch user/account settings from the backend on a
    // WORKER THREAD (never the UI thread) and store the result on AppComponent
    // so the settings screen can verify setup. Same async + poll pattern as the
    // transcript/list fetches.
    void drive_settings(AppComponent& app) {
        // Once a backend is up, its identity read runs on its own: the
        // reader's name belongs to every transcript, not only to the
        // settings screen that used to be the one place asking for it.
        if (app.client && app.settingsState == LoadState::Idle &&
            !app.settingsPending && app.client->supports_settings())
            app.requestSettings = true;
        if (app.requestSettings && !app.settingsPending && app.client) {
            app.requestSettings = false;
            if (!app.client->supports_settings()) {
                app.settingsState = LoadState::Error;
                app.settingsError = "backend does not expose settings";
            } else {
                app.settingsPending = true;
                app.settingsState = LoadState::Loading;
                std::shared_ptr<api::Client> c = app.client;
                app.settingsFuture = std::async(
                    std::launch::async, [c] { return c->get_settings(); });
            }
        }
        if (app.settingsPending && app.settingsFuture.valid() &&
            app.settingsFuture.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready) {
            auto r = app.settingsFuture.get();
            app.settingsPending = false;
            if (r.ok) {
                app.settings = std::move(r.value);
                app.settingsState = LoadState::Loaded;
                app.settingsError.clear();
            } else {
                app.settingsState = LoadState::Error;
                app.settingsError = r.error;
            }
        }
    }

    // ---- Settings SYNC (web-matches-local) -------------------------------
    //
    // The settings modal persists every preference change LOCALLY first (the
    // Settings singleton auto-saves to disk) and flips Settings::mark_dirty().
    // This tick DEBOUNCES those changes and pushes a snapshot to the backend so
    // the web app matches — best-effort, non-blocking (std::async, like the
    // read path). When the backend has no write path configured (the zero-config
    // mock is the default) the push is a no-op that still clears the dirty flag,
    // so local-only persistence works and NO error is surfaced.
    //
    // Debounce: after the last change, wait kSyncDebounce before pushing (so a
    // burst of clicks coalesces into one push). The modal-close path can force
    // an immediate flush by leaving the flag set; the next tick with the timer
    // elapsed sends it. One in-flight push at a time; the future is polled and
    // reaped here.
    void drive_settings_sync(AppComponent& app);

    // Serialize the client-syncable preference slots to a compact JSON object
    // matching the web PUT-preferences field names. Built by hand (no json dep
    // in this header) — the values come straight from the local Settings.
    static std::string build_settings_payload(Settings& s) {
        auto esc = [](const std::string& in) {
            std::string o;
            o.reserve(in.size() + 2);
            for (char ch : in) {
                if (ch == '"' || ch == '\\') o.push_back('\\');
                o.push_back(ch);
            }
            return o;
        };
        std::string j = "{";
        j += "\"yapLevel\":" + std::to_string(s.get_yap_level());
        j += ",\"autoArchiveDays\":" +
             std::to_string(s.get_auto_archive_days());
        j += ",\"notificationSound\":";
        j += (s.get_notification_sound() ? "true" : "false");
        j += ",\"memoryBackend\":\"" + esc(s.get_memory_backend()) + "\"";
        j += ",\"defaultModelId\":\"" + esc(s.get_default_model()) + "\"";
        j += "}";
        return j;
    }

    // ---- Load OLDER (full transcript on demand) --------------------------
    //
    // Each visible pane owns its own request, future and completion id. Focus
    // changes therefore cannot redirect a fetch or make one pane wait behind
    // the other. "Load older" asks for the full transcript once (limit=0);
    // the socket client pages backward to reach it, bounded, and the
    // loader keeps no cursor beside the pane's own hasMoreOlder.
    void drive_load_older(AppComponent& app) {
        if (!app.client) return;
        for (size_t i = 0; i < app.active_pane_count(); ++i) {
            Pane& pane = app.panes[i];
            // The pane asks for itself when the opening window gave it
            // metadata and no rows (ui/transcript_chrome.h). Here rather
            // than in the render, because every road into the pane --
            // the memory cache, a disk copy, an attach, a refetch --
            // passes this point, and the render's prefetch sits below
            // the empty-transcript return that used to swallow it.
            if (pane.openSession &&
                pane.openSession->summary.id == pane.selectedId &&
                hanabi::transcript_chrome::empty_tail_should_page(
                    pane.openSession->messages.empty(), pane.hasMoreOlder,
                    pane.loadingOlder, pane.requestLoadOlder,
                    pane.transcriptPending || pane.diskReadPending ||
                        pane.transcriptFetchWaitsForDisk ||
                        !pane.requestOpenId.empty(),
                    pane.emptyTailHistoryId == pane.selectedId)) {
                pane.emptyTailHistoryId = pane.selectedId;
                pane.requestLoadOlder = true;
            }
            if (pane.requestLoadOlder && !pane.loadingOlder &&
                !pane.selectedId.empty()) {
                pane.requestLoadOlder = false;
                pane.loadingOlder = true;
                pane.anchorPrevMsgCount =
                    pane.openSession ? pane.openSession->messages.size() : 0;
                pane.loadOlderPendingId = pane.selectedId;
                std::shared_ptr<api::Client> client = app.client;
                const std::string id = pane.selectedId;
                pane.loadOlderFuture = std::async(
                    std::launch::async,
                    [client, id] { return client->get_session(id, 0); });
            }
            service_load_older(app, pane);
        }
    }

    static void service_load_older(AppComponent& app, Pane& pane) {
        auto completion = model::take_load_older_completion(pane);
        if (!completion) return;
        if (!completion->result.ok) {
            app.note_transcript_fetch_failure(
                completion->sessionId, completion->result.error,
                completion->result.refused, /*history=*/true);
            if (pane.selectedId == completion->sessionId)
                pane.transcriptError = completion->result.error;
            return;
        }

        if (!model::load_older_completion_matches(pane, *completion)) return;
        app.clear_transcript_fetch_failure(completion->sessionId);
        prune_settled_stream(app, pane, completion->result.value);
        reconcile_optimistic(pane, completion->result.value);
        app.transcriptCache.put(completion->result.value);
        save_and_trim(app, completion->result.value);
        (void) model::apply_load_older_completion(pane, *completion);
    }

    // ---- Live events (SSE) -----------------------------------------------
    //
    // Poll the atomic refetch flag the subscription worker flips, debounce it,
    // and re-fetch the OPEN session's newest-N + refresh the session list so
    // the transcript AND sidebar update live. Never blocks the UI thread: the
    // refetch is a std::async future polled here (same pattern as
    // transcriptFuture). The subscription itself is opened/torn-down by
    // ensure_subscription() on thread open/switch.
    // Poll EVERY open thread's live subscription. For each subscription whose
    // SSE worker flagged activity (debounced), kick a BACKGROUND refetch of
    // that thread's newest-N and write the fresh transcript straight to the
    // disk cache — even for threads that aren't currently focused — so
    // switching to any open tab shows already-fresh content instantly. If the
    // dirty thread IS the focused one, ALSO swap the result into openSession
    // (the visible transcript updates live). Never blocks the UI thread
    // (futures polled here). Orchards themselves are opened/reaped by
    // sync_subscriptions().
    // ---- Catalog liveness, warming and the backfill ------------------------
    //
    // The feed carries rows between polls; the poll stays the floor, at a
    // minute without the feed and ten with it, because a silent feed and a
    // fleet that has not changed are the same bytes. The feed stops when
    // the app resigns -- a hidden hour of deltas is more traffic than the
    // poll it sits in front of -- while the poll keeps running for the
    // notifications that read the catalog for a reader who is elsewhere.
    // A landed catalog then sets the speculative readers going, each
    // behind its own gates and neither on this thread.

    static double steady_now() {
        return std::chrono::duration<double>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    std::unordered_set<std::string> open_tab_ids(AppComponent& app) {
        std::unordered_set<std::string> open;
        if (auto* strip = find_singleton<TabStripComponent>())
            for (auto tabId : strip->tabOrder) {
                auto opt = afterhours::EntityHelper::getEntityForID(tabId);
                if (opt.valid() && opt->has<Tab>() &&
                    !opt->get<Tab>().sessionId.empty())
                    open.insert(opt->get<Tab>().sessionId);
            }
        for (std::size_t i = 0; i < app.active_pane_count(); ++i)
            if (!app.panes[i].selectedId.empty()) open.insert(app.panes[i].selectedId);
        return open;
    }

    void drive_catalog_liveness(AppComponent& app);
    void drive_local_store(AppComponent& app);

    void apply_catalog_update(AppComponent& app, api::CatalogUpdate update);

    void queue_alert_warms(AppComponent& app,
                           std::vector<api::SessionSummary> alerted) {
        if (!app.client->supports_transcript_reads() || !disk_cache_enabled(app))
            return;
        std::sort(alerted.begin(), alerted.end(),
                  [](const auto& a, const auto& b) { return a.last_seq > b.last_seq; });
        {
            std::lock_guard<std::mutex> lock(app.warmState->mu);
            model::WarmState& w = *app.warmState;
            if (w.paused_until && steady_now() < *w.paused_until) return;
            std::unordered_set<std::string> queued;
            for (const auto& s : w.alerts) queued.insert(s.id);
            if (!w.current.empty()) queued.insert(w.current);
            auto wanted = api::warm::warm_queue(
                std::move(alerted), w.open, w.warm, queued, {}, steady_now(),
                api::warm::kMaxAlertWarm);
            if (wanted.empty()) return;
            // An alert outranks the sweep: a thread waiting there moves up.
            std::erase_if(w.recents, [&](const auto& s) {
                return std::any_of(wanted.begin(), wanted.end(),
                                   [&](const auto& x) { return x.id == s.id; });
            });
            for (auto& s : wanted) w.alerts.push_back(std::move(s));
        }
        start_warm_pump(app);
    }

    void on_catalog_landed(AppComponent& app);

    void start_warm_pump(AppComponent& app);

    void start_backfill(AppComponent& app);

    void drive_ask_refresh(AppComponent& app, float dt) {
        drain_ask_refresh(app);
        if (!app.askState.busyId.empty()) return;
        app.askRefreshDue -= dt;
        if (app.askRefreshDue > 0.0f) return;
        app.askRefreshDue = AppComponent::ask_refresh_seconds();
        for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
            const Pane& pane = app.panes[i];
            if (pane.selectedId.empty()) continue;
            request_ask_refresh(app, pane.selectedId);
        }
    }

    void drive_live_events(AppComponent& app);

    // Open a live (SSE) subscription bound to `id`, tearing down any previous
    // one first (so switching threads never leaks a worker/socket). No-op when
    // the backend doesn't support events (mock / unconfigured http) or when
    // already bound to this id. The subscription's worker callback ONLY flips
    // the atomic eventRefetch flag — it never touches the ECS, so it's safe to
    // fire from another thread; the loader services it on the UI-poll thread.
    // Keep the live-subscription pool in sync with the existing transcript LRU.
    // Visible panes are admitted first, then recently used open tabs. Cold tabs
    // stay durable on disk and take the existing async reload path when opened.
    // The same thread bound therefore owns transcript RAM and live workers;
    // there is no second recency policy to drift.
    void sync_subscriptions(AppComponent& app);

    // Reap the whole pool off the UI thread (backend swap / shutdown).
    void reap_all(AppComponent& app) {
        for (auto& [id, ls] : app.liveSubs) {
            if (ls.sub) {
                std::thread([sub = std::move(ls.sub)]() mutable {
                    sub->stop();
                    sub.reset();
                }).detach();
            }
        }
        app.liveSubs.clear();
    }

    // ---- Streaming reply (Phase STREAM) ----------------------------------
    //
    // The live bubble exists from the moment the reader sends, and the reply
    // fills it as the socket delivers it.
    //
    // That was not what this code did for a long time. The worker collected
    // the whole turn into a vector only its future could hand back,
    // streamActive turned on after the collect, and the loader then drained
    // two chunks a frame -- so a real turn showed nothing in the transcript
    // while it ran and replayed itself once it was over. The thinking phase
    // could not render at all outside the demos, because the drain ran in
    // the same call that set it, and the sink dropped thinking and tool
    // events on the floor.
    //
    // START: append the reader's bubble and an empty live bubble, then launch
    // the worker. Its sink pushes every delta and activity event into a
    // shared queue (ecs/stream_queue.h) as it hears it.
    //
    // DRAIN (every frame): take everything the queue holds and fold it into
    // the live row. A real frame takes the whole queue; pacing the drain
    // would put the replay back. Only the demo token cap holds any of it.
    //
    // FINISH: the future yields what only the end of the turn knows. It is
    // held until the queue in front of it has drained, then the synthetic
    // rows settle and the thread owes itself the authoritative refetch --
    // which is where thinking and tool rows land in their real places, and
    // where a synthetic pair the socket never named is pruned
    // (prune_settled_stream).
    static std::optional<std::size_t> find_stream_row(const Pane& pane,
                                                      const std::string& id) {
        if (!pane.openSession || id.empty()) return std::nullopt;
        const auto& msgs = pane.openSession->messages;
        for (std::size_t i = msgs.size(); i > 0; --i)
            if (msgs[i - 1].id == id) return i - 1;
        return std::nullopt;
    }

    static void erase_stream_row(Pane& pane, const std::string& id) {
        const auto at = find_stream_row(pane, id);
        if (!at) return;
        pane.openSession->messages.erase(pane.openSession->messages.begin() +
                                         static_cast<std::ptrdiff_t>(*at));
        pane.note_transcript_reset();
    }

    // The reader's bubble and the live bubble, in this pane, whatever the
    // transcript has been through since the send. A reader who switched away
    // and back gets them again with the text so far, because the buffer --
    // not the pane -- is where the reply lives while it arrives.
    static bool ensure_stream_rows(AppComponent& app, Pane& pane) {
        if (!pane.openSession ||
            pane.openSession->summary.id != app.streamSessionId)
            return false;
        const std::size_t first = pane.openSession->messages.size();
        if (!find_stream_row(pane, app.streamUserId)) {
            api::Message user;
            user.role = api::Role::User;
            user.id = app.streamUserId;
            user.local_id = app.streamPendingMessage.local_id;
            user.text = app.streamPendingMessage.text;
            user.attachments = app.streamPendingMessage.attachments;
            user.created_at = app.streamStartedAt;
            user.sync = app.streamAccepted ? api::SyncState::Synced
                                           : api::SyncState::Persisting;
            pane.openSession->messages.push_back(std::move(user));
        }
        if (!find_stream_row(pane, app.streamLiveId)) {
            api::Message live;
            live.role = api::Role::Assistant;
            live.id = app.streamLiveId;
            live.text = app.streamBuffer;
            live.created_at = app.streamStartedAt;
            // Locally minted, like the bubble above it: the seq cursor skips
            // it, and a refetch that has not caught up carries it forward
            // instead of dropping the reply the reader is watching.
            live.sync = api::SyncState::Persisting;
            pane.openSession->messages.push_back(std::move(live));
        }
        if (pane.openSession->messages.size() != first)
            pane.note_transcript_append(
                first, pane.openSession->messages.size() - first);
        app.streamMsgIndex = find_stream_row(pane, app.streamLiveId).value_or(0);
        return true;
    }

    // What a tool call reads as in the live bubble. The real socket names the
    // tool, an http endpoint may send a whole label, and neither spelling
    // belongs on screen untouched.
    static std::string stream_tool_label(const std::string& payload) {
        if (payload.empty()) return "Working\xe2\x80\xa6";
        if (payload.find(' ') != std::string::npos) return payload;
        return "Running " + api::tool_kinds::display_name(payload) +
               "\xe2\x80\xa6";
    }

    void drive_stream(AppComponent& app);

    // The turn is over and everything it said is on screen. Settle the rows
    // the send minted, answer for the outbox, and owe the thread the refetch
    // that carries the server's own version of the turn.
    void finish_stream(AppComponent& app);

    // Clear the transient stream fields. keepPhase leaves streamPhase alone so
    // a just-completed stream can stay Done for the render this frame.
    void reset_stream(AppComponent& app, bool keepPhase = false) {
        app.streamActive = false;
        app.streamCollecting = false;
        app.streamSessionId.clear();
        app.streamPendingSession.clear();
        app.streamPendingMessage = {};
        app.streamQueue.reset();
        app.streamCollected.reset();
        app.transfer.reset();
        app.streamTextDrained = 0;
        app.streamHasText = false;
        app.streamAccepted = false;
        app.streamActivity.clear();
        app.streamBuffer.clear();
        app.streamMsgIndex = 0;
        app.streamLiveId.clear();
        app.streamUserId.clear();
        app.streamBaseTailId.clear();
        if (!keepPhase) app.streamPhase = AppComponent::StreamPhase::Idle;
    }
};

}  // namespace ecs
