// Loading, and the layout it feeds.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "loader_system.h"
#include <malloc/malloc.h>

#include "layout_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_loader_system() {
    return std::make_unique<LoaderSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_layout_system() {
    return std::make_unique<LayoutSystem>();
}

LoaderPersistStats loader_persist_stats() {
    const auto& cost = LoaderSystem::persist_cost();
    return {LoaderSystem::persist_requests().load(), cost.calls, cost.totalMs,
            cost.maxMs};
}

void LoaderSystem::walk_created_at(AppComponent& app) {
    if (app.createdAtPending && app.createdAtFuture.valid() &&
        app.createdAtFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        const AppComponent::CreatedAtAnswers answers = app.createdAtFuture.get();
        app.createdAtPending = false;
        bool learned = false;
        for (const auto& [id, secs] : answers) {
            if (secs <= 0) {
                app.createdAtRefused.insert(id);
                continue;
            }
            app.createdAt[id] = secs;
            learned = true;
        }
        if (learned) {
            hanabi::created_at::apply(app.createdAt, app.sessions);
            ++app.createdAtRevision;
            if (disk_cache_enabled(app))
                api::disk_cache::save_created_at(app.createdAt);
        }
    }
    if (app.createdAtPending || !app.liveListSeen || !app.client) return;
    if (!Settings::get().sort_uses_created_at()) return;
    if (!app.client->supports_created_at()) return;
    std::vector<std::string> batch = hanabi::created_at::next_batch(
        app.sessions, app.createdAt, app.createdAtRefused);
    if (batch.size() < hanabi::created_at::kBatch)
        app.scan_cold([&](const api::SessionSummary& s) {
            if (batch.size() >= hanabi::created_at::kBatch || s.id.empty() ||
                s.created_at > 0 || app.createdAt.count(s.id) != 0 ||
                app.createdAtRefused.count(s.id) != 0)
                return;
            batch.push_back(s.id);
        });
    if (batch.empty()) return;
    std::shared_ptr<api::Client> c = app.client;
    app.createdAtPending = true;
    app.createdAtFuture = std::async(
        std::launch::async, [c, batch = std::move(batch)] {
            AppComponent::CreatedAtAnswers out;
            out.reserve(batch.size());
            for (const std::string& id : batch) {
                const auto r = c->session_created_at(id);
                out.emplace_back(id, r.ok ? r.value : 0);
            }
            return out;
        });
}

bool LoaderSystem::land_refetch(Pane& pane, api::Session fresh) {
    if (!pane.openSession || pane.openSession->summary.id != fresh.summary.id) {
        if (AppComponent::halt_log_on())
            std::fprintf(stderr, "[halt] land_replace %s halted=%d by='%s'\n",
                         fresh.summary.id.c_str(), fresh.halted ? 1 : 0, fresh.halted_by.c_str());
        pane.openSession = std::move(fresh);
        pane.note_transcript_reset();
        pane.transcriptFromCache = false;
        pane.hasMoreOlder = pane.openSession->has_more_older;
        return false;
    }
    api::Session& mine = *pane.openSession;
    if (fresh.snapshot_seq != 0 && mine.snapshot_seq != 0 &&
        fresh.snapshot_seq < mine.snapshot_seq)
        return true;  // an older snapshot landing late
    // A queued or dropped input leaves the transcript even when this
    // pane drew it as a bubble before the queue knew better. Full
    // words move onto the queue row first: a resume window may carry
    // only the snapshot's preview.
    for (auto& row : fresh.queue)
        if (!row.full_text)
            for (const auto& m : mine.messages)
                if (m.role == api::Role::User && m.id == std::to_string(row.input)) {
                    row.text = m.text;
                    row.full_text = true;
                    break;
                }
    if (fresh.queue_known || !fresh.dropped_inputs.empty()) {
        const std::size_t before = mine.messages.size();
        std::erase_if(mine.messages, [&](const api::Message& m) {
            if (m.role != api::Role::User) return false;
            for (const auto& row : fresh.queue)
                if (m.id == std::to_string(row.input)) return true;
            for (const auto id : fresh.dropped_inputs)
                if (m.id == std::to_string(id)) return true;
            return false;
        });
        if (mine.messages.size() != before) pane.note_transcript_reset();
    }
    const model::ReconcileOutcome out =
        model::reconcile_transcript(mine.messages, std::move(fresh.messages));
    if (fresh.queue_known) mine.queue = std::move(fresh.queue);
    mine.queue_known = mine.queue_known || fresh.queue_known;
    mine.dropped_inputs = std::move(fresh.dropped_inputs);
    mine.snapshot_seq = std::max(mine.snapshot_seq, fresh.snapshot_seq);
    if (!fresh.capabilities.empty() || fresh.capabilities_advertised) {
        mine.capabilities = std::move(fresh.capabilities);
        mine.capabilities_advertised = fresh.capabilities_advertised;
        mine.connection_capabilities = std::move(fresh.connection_capabilities);
        mine.model = std::move(fresh.model);
        mine.pending_compaction = std::move(fresh.pending_compaction);
        mine.compact_keys = std::move(fresh.compact_keys);
        mine.attached_nodes = std::move(fresh.attached_nodes);
    }
    mine.summary = std::move(fresh.summary);
    mine.context = fresh.context;
    mine.pending_asks = std::move(fresh.pending_asks);
    mine.plan = std::move(fresh.plan);
    mine.goal = std::move(fresh.goal);
    mine.sub_agents = std::move(fresh.sub_agents);
    if (AppComponent::halt_log_on())
        std::fprintf(stderr, "[halt] land_refetch %s halted %d->%d by='%s'->'%s' contained %d->%d\n",
                     mine.summary.id.c_str(), mine.halted ? 1 : 0, fresh.halted ? 1 : 0,
                     mine.halted_by.c_str(), fresh.halted_by.c_str(),
                     mine.halt_contained ? 1 : 0, fresh.halt_contained ? 1 : 0);
    mine.halted = fresh.halted;
    mine.halt_contained = fresh.halt_contained;
    mine.access = fresh.access;
    mine.can_halt = fresh.can_halt;
    mine.elements_advertised = fresh.elements_advertised;
    mine.element_sends = std::move(fresh.element_sends);
    mine.halted_by = std::move(fresh.halted_by);
    mine.halted_reason = std::move(fresh.halted_reason);
    switch (out.kind) {
        case model::ReconcileOutcome::Kind::Unchanged: break;
        case model::ReconcileOutcome::Kind::Appended:
            pane.note_transcript_append(out.first, out.count);
            break;
        case model::ReconcileOutcome::Kind::Updated:
            pane.note_transcript_update(out.first, out.count);
            break;
        case model::ReconcileOutcome::Kind::Reset:
            mine.has_more_older = fresh.has_more_older;
            pane.note_transcript_reset();
            pane.hasMoreOlder = mine.has_more_older;
            break;
    }
    return true;
}

void LoaderSystem::drive_snooze_custom(AppComponent& app) {
    if (!app.requestSnoozeCustom.empty()) {
        const std::string id = app.requestSnoozeCustom;
        app.requestSnoozeCustom.clear();
        if (!app.snoozeCustomPending && app.snooze_available() && !app.snooze_busy(id) &&
            app.find_summary(id) != nullptr && hanabi::native_snooze_prompt::available()) {
            hanabi::native_snooze_prompt::Request req;
            req.scope = hanabi::snooze_custom::scope_for(id);
            req.debug_name = "snooze_custom_prompt";
            const std::uint64_t gen = hanabi::native_snooze_prompt::request(std::move(req));
            if (gen != 0) {
                hanabi::snooze_custom::Pending pending;
                pending.prompt_generation = gen;
                pending.client_generation = app.inbox.client_generation;
                pending.session_id = id;
                app.snoozeCustomPending = pending;
            }
        }
    }
    if (!app.snoozeCustomPending) return;
    const hanabi::snooze_custom::Pending pending = *app.snoozeCustomPending;
    if (pending.client_generation != app.inbox.client_generation) {
        hanabi::native_snooze_prompt::cancel(pending.prompt_generation);
        app.snoozeCustomPending.reset();
        return;
    }
    hanabi::native_snooze_prompt::Result r;
    if (!hanabi::native_snooze_prompt::take_result(pending.prompt_generation, &r)) return;
    app.snoozeCustomPending.reset();
    hanabi::snooze_custom::Gates g;
    g.client_generation = app.inbox.client_generation;
    g.session_known = app.find_summary(pending.session_id) != nullptr;
    g.supports_inbox_state = app.client_for(pending.session_id) &&
                             app.client_for(pending.session_id)->supports_inbox_state();
    g.synced = app.inbox.store.synced();
    g.write_pending = app.snooze_busy(pending.session_id);
    g.now_unix_sec = capture_clock::inbox_now();
    const auto settled = hanabi::snooze_custom::settle(pending, r, g);
    if (settled.verdict == hanabi::snooze_custom::Verdict::Set) {
        hanabi::inbox_sync::SnoozeRequest set;
        set.session_id = settled.session_id;
        set.until = settled.until_unix_sec;
        app.inbox.request = set;
    } else if (settled.verdict == hanabi::snooze_custom::Verdict::Refused) {
        app.raise_toast(settled.reason, "", AppComponent::ToastUndo::None);
    }
}

void LoaderSystem::prune_settled_stream(AppComponent& app, Pane& pane,
                                 const api::Session& fresh) {
    if (!pane.openSession || pane.openSession->summary.id != fresh.summary.id)
        return;
    for (auto it = app.streamSettles.begin();
         it != app.streamSettles.end();) {
        if (it->sessionId != fresh.summary.id) { ++it; continue; }
        // This turn is the one after the row the transcript ended on at
        // send time. An older message with the same words is not it, and
        // a window that no longer reaches that row is searched whole: by
        // then the turn is the recent one.
        std::size_t from = 0;
        for (std::size_t i = 0; i < fresh.messages.size(); ++i)
            if (!it->baseTailId.empty() &&
                fresh.messages[i].id == it->baseTailId)
                from = i + 1;
        bool landed = false;
        for (std::size_t i = from; i < fresh.messages.size(); ++i)
            if (fresh.messages[i].role == api::Role::User &&
                fresh.messages[i].text == it->userText)
                landed = true;
        if (!landed) { ++it; continue; }
        auto& msgs = pane.openSession->messages;
        const std::size_t before = msgs.size();
        std::erase_if(msgs, [&](const api::Message& m) {
            return !m.id.empty() &&
                   (m.id == it->userId || m.id == it->liveId);
        });
        if (msgs.size() != before) pane.note_transcript_reset();
        // Another pane may hold its own copy of the same rows; the settle
        // stays until no pane does.
        bool held = false;
        for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
            const Pane& other = app.panes[i];
            if (!other.openSession) continue;
            for (const auto& m : other.openSession->messages)
                if (!m.id.empty() &&
                    (m.id == it->userId || m.id == it->liveId))
                    held = true;
        }
        it = held ? it + 1 : app.streamSettles.erase(it);
    }
}

void LoaderSystem::service_pane(AppComponent& app, Pane& pane) {
    // Panes now exist behind the sign-in sheet. Their opens stay queued
    // until there's a credential to make them with, rather than failing
    // once without one and needing the reader to retry every pane.
    if (app.showAuth) return;
    pane.reap_superseded_loads();
    // --- Transcript ---
    if (!pane.requestOpenId.empty() && !pane.transcriptPending) {
        std::string id = pane.requestOpenId;
        pane.requestOpenId.clear();
        const bool bypassesCache = pane.requestOpenBypassesCache;
        pane.requestOpenBypassesCache = false;
        pane.selectedId = id;
        // A surface tab (Settings) has no thread behind it: there is
        // nothing to fetch, nothing to cache, and the pane keeps the
        // session it was last showing so closing the surface returns to
        // it. Everything below is about a conversation.
        if (model::is_surface_tab(id)) {
            // And the pane holds NO conversation while it shows one.
            // Leaving the previous thread in `openSession` kept every
            // reader that asks "what is open here" -- the read-stamp
            // advance at the bottom, the follow latch, find, the ask
            // card, the stream-target check -- acting on a thread the
            // reader cannot see. "No session open" is a state they all
            // already handle: it is what Home is. The transcript cache
            // still holds it, so coming back is a cache hit.
            // Client-side only, and the same thing a tab switch already
            // does: `supersede_transcript_loads` drops THIS pane's
            // in-flight transcript reads and stream drain. Nothing is
            // cancelled on the backend -- the thread keeps running, and
            // coming back re-reads it.
            pane.openSession.reset();
            pane.supersede_transcript_loads();
            return;
        }
        // Refresh this thread's disk-cache recency (mtime) so the cache-cap
        // eviction's LRU ordering reflects OPENS, not just saves — the
        // least-recently-OPENED thread is trimmed first when over cap.
        if (disk_cache_enabled(app)) api::disk_cache::touch_transcript(id);

        // Phase X fast path: cache HIT -> render synchronously, no async
        // round-trip, no Loading flash. Marks the thread most-recently-used
        // so "last 5 interacted with" stays accurate on every open/switch.
        if (std::getenv("HANABI_DUMP"))
            fprintf(stderr, "[HANABI_DUMP] open %s: memory %s, disk %s, instant %d\n", id.c_str(),
                    app.transcriptCache.peek(id) ? "hit" : "miss",
                    disk_cache_enabled(app) ? (api::disk_cache::has_transcript(id) ? "held" : "absent") : "off",
                    hanabi::model::instant_threads_on() ? 1 : 0);
        if (bypassesCache) {
            // Retry keeps the copy already on screen and asks the
            // backend for a fresh window. The caches it could answer
            // from are the reason the reader is pressing the button.
            pane.supersede_disk_read();
            pane.transcriptState = LoadState::Loading;
            pane.transcriptLoadingId = id;
            pane.transcriptError.clear();
            start_transcript_fetch(app, pane, id, 0);
        } else if (auto hit = app.transcriptCache.get(id)) {
            apply_local_overlay(hit->summary);
            adopt_attach_brakes(app, *hit, /*authoritative=*/false);
            adopt_attach_asks(app, *hit, /*authoritative=*/false, 0);
            if (AppComponent::halt_log_on())
                std::fprintf(stderr, "[halt] cache_hit %s halted=%d (non-authoritative)\n",
                             hit->summary.id.c_str(), hit->halted ? 1 : 0);
            pane.openSession = std::move(*hit);
            pane.note_transcript_reset();
            pane.transcriptState = LoadState::Loaded;
            pane.transcriptFromCache = true;
            pane.transcriptError.clear();
            pane.transcriptLoadingId.clear();  // nothing loading now
            pane.hasMoreOlder = pane.openSession->has_more_older;
            // Mock is static -> cache is authoritative (no revalidation).
            // SEAM: a live backend would kick a background revalidate here
            // and swap in fresh data if it changed. Not built for the mock.
            // Live subscriptions are managed by sync_subscriptions()
            // each frame (one per open tab), so no per-open binding here.
        } else {
            // MISS in the in-memory LRU. FEATURE #1 (never beachball): the
            // disk-cache read USED to happen synchronously RIGHT HERE, on
            // the UI thread — open + JSON-parse of an up-to-690-message
            // transcript file. On a big thread that blocked the UI thread
            // for tens of ms (the beachball). Now we:
            //   (a) set transcriptState=Loading + transcriptLoadingId
            //       IMMEDIATELY (trivially cheap) so the pane can paint a
            //       spinner on the very next frame, and
            //   (b) launch the disk read on a WORKER THREAD
            //   (diskReadFuture)
            //       and the network revalidate on ANOTHER worker
            //       (transcriptFuture) — the UI thread does NEITHER the
            //       disk read/parse NOR the network. Whichever lands first
            //       (disk = stale paint, network = fresh) is applied by the
            //       pollers below.
            // The heavy parse/window work is entirely off the UI thread.
            pane.transcriptState = LoadState::Loading;
            pane.transcriptLoadingId = id;

            // (a) Disk-cache read on a worker (stale-while-revalidate).
            const bool diskOn = disk_cache_enabled(app);
            if (diskOn) {
                pane.diskReadPending = true;
                pane.diskReadId = id;
                pane.diskReadEpoch = api::disk_cache::epoch();
                pane.diskReadFuture = std::async(std::launch::async, [id] {
                    return api::disk_cache::load_transcript(id);
                });
            }
            // (b) Network: a first-ever load fetches the newest-N now; a
            //     thread the disk holds waits for that read and fetches
            //     only what is newer than the cached seq.
            const hanabi::model::OpenFetch plan = hanabi::model::open_fetch_plan(
                diskOn, diskOn && api::disk_cache::has_transcript(id),
                hanabi::model::instant_threads_on());
            pane.transcriptFetchWaitsForDisk = plan == hanabi::model::OpenFetch::WaitForDisk;
            if (plan == hanabi::model::OpenFetch::Full) start_transcript_fetch(app, pane, id, 0);
            // Live subscriptions are managed by sync_subscriptions()
            // each frame (one per open tab), so no per-open binding here.
        }
    }
    // Poll the worker-thread disk-cache read (stale paint). Lands ahead of
    // — or alongside — the network fetch; applied only if this is still the
    // thread the user wants AND the network hasn't already painted it.
    if (pane.diskReadPending && pane.diskReadFuture.valid() &&
        pane.diskReadFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        const std::string completedId = pane.diskReadId;
        auto disk = pane.diskReadFuture.get();
        pane.diskReadPending = false;
        pane.diskReadId.clear();
        const std::uint64_t completedEpoch = pane.diskReadEpoch;
        pane.diskReadEpoch = 0;
        const bool accepted = disk && pane.accepts_disk_read(
                                          completedId, completedEpoch,
                                          api::disk_cache::epoch()) &&
                              disk->summary.id == completedId &&
                              // Don't clobber a fresh network result that already landed.
                              pane.transcriptState != LoadState::Loaded;
        if (pane.transcriptFetchWaitsForDisk && pane.selectedId == completedId) {
            pane.transcriptFetchWaitsForDisk = false;
            const hanabi::model::DeltaPlan delta = hanabi::model::after_disk_read(
                accepted, accepted ? model::newest_seq(disk->messages) : 0);
            if (std::getenv("HANABI_DUMP"))
                fprintf(stderr, "[HANABI_DUMP] disk landed %s: accepted %d, fetch %s %llu\n",
                        completedId.c_str(), accepted ? 1 : 0, delta.delta ? "since" : "full",
                        static_cast<unsigned long long>(delta.delta ? delta.since : 0));
            start_transcript_fetch(app, pane, completedId, delta.delta ? delta.since : 0);
        }
        if (accepted) {
            app.transcriptCache.put(*disk);
            apply_local_overlay(disk->summary);
            adopt_attach_brakes(app, *disk, /*authoritative=*/false);
            adopt_attach_asks(app, *disk, /*authoritative=*/false, 0);
            pane.openSession = std::move(*disk);
            pane.note_transcript_reset();
            pane.transcriptState = LoadState::Loaded;  // show stale now
            pane.transcriptFromCache = true;
            pane.transcriptError.clear();
            pane.hasMoreOlder = pane.openSession->has_more_older;
            // A stale paint clears the spinner for THIS thread; the network
            // revalidate still runs in the background (no Loading flash).
            if (pane.transcriptLoadingId == completedId)
                pane.transcriptLoadingId.clear();
        }
    }
    if (pane.transcriptPending && pane.transcriptFuture.valid()) {
        if (pane.transcriptFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
            const std::string completedId = pane.transcriptPendingId;
            auto r = pane.transcriptFuture.get();
            pane.transcriptPending = false;
            pane.transcriptPendingId.clear();
            const std::uint64_t since = pane.transcriptPendingSince;
            pane.transcriptPendingSince = 0;
            if (std::getenv("HANABI_DUMP"))
                fprintf(stderr, "[HANABI_DUMP] fetch landed %s: ok %d, rows %zu, since %llu\n",
                        completedId.c_str(), r.ok ? 1 : 0, r.ok ? r.value.messages.size() : 0,
                        static_cast<unsigned long long>(since));
            if (r.ok && hanabi::switch_probe::enabled()) {
                const auto nowUs = static_cast<std::int64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
                if (const auto* o = hanabi::switch_probe::probe().fresh(
                        completedId, nowUs, static_cast<int>(r.value.messages.size()), since != 0))
                    hanabi::switch_probe::print_fresh(*o);
            }
            if (r.ok) {
                prune_settled_stream(app, pane, r.value);
                reconcile_optimistic(pane, r.value);
                // A fresh attach IS the reconciliation an unconfirmed
                // options change waits for: the server's own tuning
                // just landed in r.value.model, so the lock lifts.
                if (app.tuningOutcomeSessionId == completedId) app.clear_tuning_outcome();
                // Insert into the cache (capped to the last 20 msgs) and
                // mark most-recently-used, then render. Also persist to
                // disk for the next session's instant (stale) paint. A
                // delta answer is folded into the held copy first.
                const bool landsHere = pane.selectedId == completedId &&
                                       r.value.summary.id == completedId;
                if (since == 0) {
                    app.transcriptCache.put(r.value);
                    save_and_trim(app, r.value);
                } else if (!landsHere) {
                    if (const api::Session* held = app.transcriptCache.peek(completedId)) {
                        api::Session merged = *held;
                        api::Session fresh = r.value;
                        model::reconcile_transcript(merged.messages, std::move(fresh.messages));
                        merged.summary = fresh.summary;
                        merged.pending_asks = fresh.pending_asks;
                        merged.plan = fresh.plan;
                        merged.goal = fresh.goal;
                        merged.sub_agents = fresh.sub_agents;
                        merged.halted = fresh.halted;
                        merged.halted_by = fresh.halted_by;
                        merged.halted_reason = fresh.halted_reason;
                        app.transcriptCache.put(merged);
                        save_and_trim(app, merged);
                    }
                }
                app.clear_transcript_fetch_failure(completedId);
                // Only swap into the view if this is still the open thread
                // (the user may have switched tabs during a slow fetch).
                if (pane.selectedId == completedId &&
                    r.value.summary.id == completedId) {
                    apply_local_overlay(r.value.summary);
                    adopt_attach_brakes(app, r.value, /*authoritative=*/true);
                    adopt_attach_asks(app, r.value, /*authoritative=*/true,
                                      pane.askLoadStamp);
                    land_refetch(pane, std::move(r.value));
                    if (since != 0 && pane.openSession) {
                        app.transcriptCache.put(*pane.openSession);
                        save_and_trim(app, *pane.openSession);
                    }
                    pane.transcriptState = LoadState::Loaded;
                    pane.transcriptFromCache = false;
                    pane.transcriptError.clear();
                    // Fresh data landed — clear the "loading this thread"
                    // spinner flag for this id.
                    if (pane.transcriptLoadingId == completedId)
                        pane.transcriptLoadingId.clear();
                }
            } else {
                app.note_transcript_fetch_failure(completedId, r.error,
                                                  r.refused);
                if (pane.selectedId == completedId) {
                    pane.transcriptError = r.error;
                    if (pane.openSession &&
                        pane.openSession->summary.id == completedId) {
                        pane.transcriptState = LoadState::Loaded;
                    } else {
                        pane.openSession.reset();
                        pane.transcriptState = LoadState::Error;
                    }
                    if (pane.transcriptLoadingId == completedId &&
                        !pane.diskReadPending)
                        pane.transcriptLoadingId.clear();
                }
            }
        }
    }
}

void LoaderSystem::for_each_with(Entity&, AppComponent& app, float dt) {
    hanabi::prof::Scope _sys("system.loader");
    {
        const auto* strip = find_singleton<TabStripComponent>();
        app.menuOpenAtFrameStart = app.rowMenuOpen || (strip != nullptr && strip->menuOpen);
    }
    app.sync_transcript_cache_limits();
    // The one write a burst of settings changes makes, once the burst is
    // quiet. Here because every loop runs the loader, including the ones
    // that never reach post_frame_work, and before the client check
    // because a window with no client still has choices to keep.
    Settings::get().drive_settings_save();
    if (!app.client) return;

    // --- Auth: deferred device-code begin() (launch-perf) ---
    // begin() does a BLOCKING network POST; main.cpp deferred it off the
    // launch path by setting authNeedsBegin. Kick it on a worker exactly
    // like the list fetch so the window paints immediately. The flow is not
    // thread-safe, so while the begin() future is in flight nothing else
    // touches app.authFlow (app_frame's poll_step is guarded on
    // authBeginPending). When it resolves the flow is in
    // AwaitingUser/Failed and the normal frame-driven poll takes over.
    if (app.authNeedsBegin && !app.authBeginPending && app.authFlow) {
        app.authNeedsBegin = false;
        app.authBeginPending = true;
        auto flow = app.authFlow;
        const int64_t now =
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count();
        app.authBeginFuture = std::async(std::launch::async,
                                         [flow, now] { flow->begin(now); });
    }
    if (app.authBeginPending && app.authBeginFuture.valid()) {
        if (app.authBeginFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
            app.authBeginFuture.get();
            app.authBeginPending = false;  // flow is now safe to poll again
        }
    }

    // A provider chat starting or ending. Both are local store work, so
    // they run in this pass rather than on a worker: the catalog row, the
    // tab and the store have to move together, and a future would only
    // give the frame in between something stale to draw.
    if (!app.requestNewChatProvider.empty()) {
        const std::string provider = app.requestNewChatProvider;
        app.requestNewChatProvider.clear();
        auto made = app.client->create_provider_chat(provider);
        if (!made.ok) {
            app.raise_toast(made.error, "", AppComponent::ToastUndo::None);
        } else {
            apply_local_overlay(made.value);
            if (std::none_of(app.sessions.begin(), app.sessions.end(),
                             [&made](const api::SessionSummary& row) {
                                 return row.id == made.value.id;
                             }))
                app.sessions.push_back(made.value);
            app.mark_session_catalog_changed();
            app.requestOpenTab = made.value.id;
            app.requestOpenTabKeep = true;
            app.requestListRefresh = true;
            app.request_composer_focus();
        }
    }
    if (!app.requestDeleteChat.empty()) {
        const std::string id = app.requestDeleteChat;
        app.requestDeleteChat.clear();
        if (app.sending_for(id)) {
            app.raise_toast("That chat has a reply arriving. Stop it first.",
                            "", AppComponent::ToastUndo::None);
        } else if (auto done = app.client->delete_provider_chat(id); !done.ok) {
            app.raise_toast(done.error, "", AppComponent::ToastUndo::None);
        } else {
            // The chat goes whole: its tabs wherever they stand, the
            // catalog row, the copies this Mac cached, its draft and any
            // words still held for it. Leaving one behind would let a
            // deleted conversation come back through a side door.
            if (auto* strip = find_singleton<TabStripComponent>())
                (void)model::request_close(*strip, app, id,
                                           model::CloseIntent::Forced);
            const std::function<void(const model::LayoutNode&,
                                     std::vector<std::string>&)>
                items = [&](const model::LayoutNode& node,
                            std::vector<std::string>& out) {
                    if (node.kind == model::LayoutNode::Kind::Panel &&
                        !node.item.empty())
                        out.push_back(node.item);
                    for (const auto& child : node.children) items(child, out);
                };
            std::erase_if(app.layoutDocument.closed,
                          [&](const model::ClosedEntry& entry) {
                              std::vector<std::string> held;
                              items(entry.node, held);
                              return held.size() == 1 && held.front() == id;
                          });
            app.layoutDocument.items.erase(id);
            std::erase_if(app.sessions, [&id](const api::SessionSummary& row) {
                return row.id == id;
            });
            app.coldSessions.erase(id);
            app.mark_session_catalog_changed();
            app.transcriptCache.erase(id);
            api::disk_cache::erase_cached_transcript(id);
            for (const auto& held : api::disk_cache::outbox_messages(id))
                api::disk_cache::outbox_remove_message_async(id, held.local_id);
            app.outboxRetry.forget_session(id);
            std::erase_if(app.pendingSendQueue,
                          [&id](const AppComponent::PendingSend& q) {
                              return q.sessionId == id;
                          });
            api::disk_cache::clear_draft(model::persisted_reply_key(0, id));
            Settings::get().set_starred(id, false);
            Settings::get().set_muted(id, false);
            Settings::get().clear_archived(id);
            Settings::get().set_finish_watch(id, false);
            app.requestListRefresh = true;
        }
    }

    // The send intercept. There's one streamed turn and one plain reply
    // in this loader, whatever conversations they belong to, and a
    // request slot is no place for a message to wait: it draws nothing,
    // and the next send overwrites it. So a request whose slot is taken
    // -- by its own conversation's turn or by anyone else's -- moves at
    // once to the server's queue or the visible local one. A request that
    // can start falls through untouched, which keeps the common
    // single-send case exactly as it was. The composer makes the same
    // decision before it fills a request, because it runs after this
    // pass and shouldn't overwrite one; this stays the backstop for
    // every other writer.
    // Nothing outbound may ever carry a SURFACE id. composer_target_for
    // refuses to build one, and this is the backstop for every other
    // path that can fill a request (a restored outbox, a retry, a
    // steer): the id is a scheme, not a session, and the backend would
    // be asked about a thread that does not exist.
    // Nothing outbound may carry a SURFACE id, and nothing the person
    // wrote may be lost to that refusal. The text and its attachments go
    // back into the draft of the pane the message came from -- the same
    // restore a refused send uses -- and the notice row says why. Not a
    // kickoff: redirecting a message to a NEW thread because its target
    // was nonsense would start a conversation nobody asked for.
    const auto refuse_surface_target =
        [&](std::optional<api::OutgoingMessage>& request) {
            if (!request || !model::is_surface_tab(request->target.session_id))
                return;
            // Kept, not placed. There is no honest destination for it:
            // the target names a surface, and the thread that happens to
            // occupy that pane NOW is not the one it was written for --
            // dropping the text into that composer could overwrite a
            // draft the reader is in the middle of. So the message is
            // parked in the outbox under the id it carried, where it is
            // recoverable on disk and where the refusal above keeps it
            // from ever being sent, and the notice says exactly that
            // rather than claiming it is "back in the composer".
            api::disk_cache::outbox_add_async(request->target.session_id, *request);
            // And the words come BACK to the person, from the surface
            // they are already looking at: bytes on disk they cannot
            // reach are not recovery. Copy takes the text and the names
            // of anything staged with it; there is no Retry, because
            // there is no thread to retry to.
            std::string copy = request->text;
            if (!request->attachments.empty()) {
                copy += "\n\n[attachments kept: ";
                for (std::size_t i = 0; i < request->attachments.size(); ++i) {
                    if (i) copy += ", ";
                    copy += request->attachments[i].name;
                }
                copy += "]";
            }
            app.raise_copy_toast(
                "That message had no conversation to go to, so it was not "
                "sent and will not be retried. Its text (and the names of "
                "any files with it) can be copied; the message is kept.",
                std::move(copy), request->target.session_id,
                request->local_id, !request->attachments.empty());
            request.reset();
        };
    refuse_surface_target(app.requestSend);
    refuse_surface_target(app.requestStream);
    refuse_surface_target(app.requestKickoff);
    // An interrupt carries no text, so there is nothing to give back.
    if (model::is_surface_tab(app.requestInterruptId))
        app.requestInterruptId.clear();

    const auto queue_if_busy = [&](std::optional<api::OutgoingMessage>& request,
                                   model::SendSlot slot) {
        if (!request || request->target.session_id.empty()) return;
        const model::SendRoute route =
            app.send_route(slot, request->target.session_id);
        if (route == model::SendRoute::Start) return;
        app.queue_blocked_send(std::move(*request), route);
        request.reset();
    };
    queue_if_busy(app.requestStream, model::SendSlot::Stream);
    queue_if_busy(app.requestSend, model::SendSlot::Reply);

    drive_inbox_state(app);

    // --- Session list ---
    if (app.requestListRefresh && !app.listPending) {
        app.coldSessions.set_path(
            disk_cache_enabled(app) && !api::disk_cache::cache_dir().empty()
                ? api::disk_cache::cache_dir() + "/cold_catalog.bin"
                : std::string());
        app.coldChildren.set_path(
            disk_cache_enabled(app) && !api::disk_cache::cache_dir().empty()
                ? api::disk_cache::cache_dir() + "/cold_children.bin"
                : std::string());
        app.requestListRefresh = false;
        app.listPending = true;
        app.lastCatalogReadBegan = steady_now();
        app.inbox.launch_read(app.client);
        // STALE-WHILE-REVALIDATE: if we don't have a list yet, paint the
        // last-known list from disk IMMEDIATELY so a slow-network launch
        // shows the sidebar + Home instantly instead of a "Loading…" wall.
        // The async fetch below still runs and swaps in fresh data when it
        // arrives. Only prime once (when the in-memory list is empty).
        if (app.catalog_size() == 0) {
            if (auto cached = disk_cache_enabled(app)
                                  ? api::disk_cache::load_sessions()
                                  : std::nullopt;
                cached && !cached->empty()) {
                auto sessions = std::move(*cached);
                apply_local_overlays(sessions);
                apply_created_at(app, sessions);
                app.seed_attach_brakes_from(sessions);
                app.overlay_attach_brakes(sessions);
                app.overlay_attach_refusals(sessions);
                app.replace_sessions(std::move(sessions));
                app.listState = LoadState::Loaded;  // show stale now
                // Nothing auto-opens from the stale list either. Restore
                // already queued every pane the reader left; an empty
                // layout means Home, not the catalog's first row.
            } else {
                app.listState = LoadState::Loading;
            }
        }
        std::shared_ptr<api::Client> c = app.client;
        app.listFuture = std::async(std::launch::async,
                                    [c] { return c->list_sessions(); });
    }
    if (app.listPending && app.listFuture.valid()) {
        if (app.listFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
            auto r = app.listFuture.get();
            app.listPending = false;
            if (r.ok) {
                apply_local_overlays(r.value);
                apply_created_at(app, r.value);
                app.overlay_attach_brakes(r.value);
                app.overlay_attach_refusals(r.value);
                // An archived thread that started working again comes
                // out of the archive (iss-xxxx): read against the rows
                // this client already had, before they are replaced.
                std::vector<std::string> woken;
                if (app.catalog_size() != 0) {
                    std::unordered_map<std::string, const api::SessionSummary*> before;
                    before.reserve(app.sessions.size());
                    for (const auto& s : app.sessions) before.emplace(s.id, &s);
                    for (const auto& s : r.value) {
                        if (const auto b = before.find(s.id); b != before.end()) {
                            if (model::wakes_from_archive(*b->second, s))
                                woken.push_back(s.id);
                        } else if (model::is_archived(s) &&
                                   model::is_working_state(s.state)) {
                            if (const auto held = app.coldSessions.find(s.id);
                                held && model::wakes_from_archive(*held, s))
                                woken.push_back(s.id);
                        }
                    }
                }
                app.replace_sessions(std::move(r.value));
                // The same single writer a hand Unarchive goes through
                // (the overlay, Settings, and the server write), and no
                // toast: routine automatic activity is not announced.
                for (const auto& id : woken) {
                    app.promote_cold(id);
                    for (const auto& s : app.sessions)
                        if (s.id == id && app.archivePrior.count(id) == 0)
                            app.archivePrior[id] = s.archive_override;
                    app.apply_archived(id, false);
                    Settings::get().set_archived(id, false);
                    app.queue_archive_write(id, false);
                }
                // A stop the server took, settled by the list saying the
                // thread is no longer running: the open transcript's
                // summary adopts that state (the stream would carry a
                // run_finished frame for the same fact on a live backend).
                if (!app.interruptSettlingId.empty()) {
                    for (const api::SessionSummary& row : app.sessions) {
                        if (row.id != app.interruptSettlingId) continue;
                        if (row.state == api::ThreadState::Running ||
                            row.state == api::ThreadState::Working)
                            break;
                        for (Pane& p : app.panes)
                            if (p.openSession &&
                                p.openSession->summary.id == row.id)
                                p.openSession->summary.state = row.state;
                        app.interruptSettlingId.clear();
                        break;
                    }
                }
                app.listState = LoadState::Loaded;
                app.listError.clear();
                app.listFailureNoticed = false;
                app.liveListSeen = true;
                on_catalog_landed(app);
                // The walk's pages and the catalog vector they became are
                // free now, and the archive is in a file. Without this the
                // allocator sits on tens of megabytes of dirty pages for
                // the life of the process, which footprint charges as if
                // the app still held them.
                malloc_zone_pressure_relief(nullptr, 0);
                // Persist the fresh list for the next launch's instant paint.
                if (disk_cache_enabled(app))
                    api::disk_cache::save_sessions_async(
                        app.attachRefusals.empty()
                            ? app.sessions
                            : app.catalog_without_refusals(false),
                        app.coldSessions);
                // Nothing auto-opens here. The loader used to fetch the
                // first session whenever nothing was selected, so a
                // fresh launch drew Home under an empty strip while a
                // thread nobody chose sat open behind it -- selected,
                // subscribed, and the target of chords aimed at a tab
                // that didn't exist. Restore opens what the reader left;
                // Home is what's on screen until they pick something.
                // Screenshot affordance: with nothing restored,
                // HANABI_STREAM_DEMO forces the first thread OPEN in the
                // Chat transcript so a headless
                // capture has an openSession for the composer's stream demo
                // to fire into (main.cpp's wait/capture path doesn't open a
                // tab on its own). Mirrors HANABI_VIEW; ignored when unset;
                // no network (the mock resolves the transcript from cache).
                if (const char* d = std::getenv("HANABI_STREAM_DEMO");
                    d && *d && !app.sessions.empty() &&
                    app.pane().selectedId.empty()) {
                    app.view = SmartView::Chat;
                    app.pane().selectedId = app.sessions.front().id;
                    app.pane().requestOpenId = app.sessions.front().id;
                }
            } else {
                // The network fetch failed (e.g. slow-network timeout). If
                // we already painted a stale list from disk, KEEP it — a
                // transient failure shouldn't blank the sidebar. Only show
                // the error state when we have nothing to show.
                app.listError = r.error;
                if (app.catalog_size() == 0)
                    app.listState = LoadState::Error;
                else
                    app.listState = LoadState::Loaded;  // keep stale data
                // A failure behind a list that stays on screen still has
                // to be SAID (the reference's 0.8.3: sign-in
                // failures explain themselves and keep the list): the
                // list being there is not the reader being told it is
                // the saved one. Once per failure streak, with the
                // server's own words; an empty list already shows the
                // error in place of the rows.
                if (app.catalog_size() != 0 && !app.listFailureNoticed) {
                    app.listFailureNoticed = true;
                    // Signed out reads as signed out, never as a status
                    // code (iss-xxxx); other failures keep their words.
                    app.raise_toast(api::list_failure::stale_notice(r.error), "",
                                    AppComponent::ToastUndo::None);
                }
            }
        }
    }

    // The sub-agent catalog feeds TWO views now: the sub-agent mode,
    // and the children folded under their parents in the main list. So
    // it is fetched once the main catalog has loaded, whether or not
    // the mode is on, and it is no longer thrown away when the mode
    // closes. A backend without sub-agents leaves it empty and the
    // list simply has no folds.
    if (!app.subagentSidebarOpen && app.subagentListState == LoadState::Idle &&
        app.listState == LoadState::Loaded && !app.subagentListPending &&
        app.client->supports_subagents())
        app.requestSubagentRefresh = true;
    if (app.requestSubagentRefresh && !app.subagentListPending) {
        app.requestSubagentRefresh = false;
        if (!app.client->supports_subagents()) {
            app.subagentListState = LoadState::Error;
            app.subagentListError =
                "This backend does not expose sub-agent sessions";
        } else {
            app.subagentListPending = true;
            app.subagentListState = LoadState::Loading;
            std::shared_ptr<api::Client> c = app.client;
            app.subagentListFuture = std::async(std::launch::async, [c] {
                return c->list_subagents(
                    AppComponent::kMaxSubagentSessions);
            });
        }
    }
    if (app.subagentListPending && app.subagentListFuture.valid() &&
        app.subagentListFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        auto r = app.subagentListFuture.get();
        app.subagentListPending = false;
        // Kept whether or not the sub-agent MODE is open: the children
        // folded under their parents in the main list read this catalog
        // too, so a result that arrives with the mode closed is not
        // thrown away any more.
        if (r.ok) {
            if (r.value.size() > AppComponent::kMaxSubagentSessions)
                r.value.resize(AppComponent::kMaxSubagentSessions);
            app.overlay_attach_refusals(r.value);
            app.replace_subagent_sessions(std::move(r.value));
            app.subagentListState = LoadState::Loaded;
            malloc_zone_pressure_relief(nullptr, 0);
            app.subagentListError.clear();
        } else {
            app.subagentListState = LoadState::Error;
            app.subagentListError = r.error;
        }
    }

    // --- Creation times, for the sidebar's Oldest-first order ---
    walk_created_at(app);

    // --- Transcripts: every pane that is showing ---
    for (size_t i = 0; i < app.active_pane_count(); ++i)
        service_pane(app, app.panes[i]);
    for (size_t i = app.active_pane_count(); i < app.panes.size(); ++i)
        app.panes[i].reap_superseded_loads();

    if (app.requestSplitToggle) {
        app.requestSplitToggle = false;
        if (auto* groupStrip = find_singleton<TabStripComponent>())
            model::toggle_split(*groupStrip, app);
    }
    if (app.requestSplitClose) {
        app.requestSplitClose = false;
        if (app.groupCount > 1)
            if (auto* groupStrip = find_singleton<TabStripComponent>())
                model::merge_panes(*groupStrip, app);
    }

    //
    // DECISION POINT: the composer sets requestSendPrompt (synchronous
    // backends) or requestStreamPrompt (streaming backends, incl. the mock)
    // for the OPEN thread exactly as for a normal reply. If that open
    // thread's agent is CURRENTLY RUNNING and the backend can steer
    // (app.should_steer_open()), we CONSUME that flag HERE and dispatch
    // client->steer() on a worker thread — BEFORE the normal reply/stream
    // paths below/downstream get a chance to service it. When the thread is
    // idle (or steering is unsupported), this block is inert and the flags
    // fall through to the existing send/stream plumbing unchanged.
    //
    // We only steer the OPEN thread (steer targets a specific session and
    // reuses the open transcript for the appended turn). A steer already in
    // flight for this session holds off a second dispatch (steerPending).
    // Both requests can be full now that the slots are independent, so
    // ask each one and consume only the one that steers.
    std::optional<api::OutgoingMessage>* steerRequest = nullptr;
    for (auto* request : {&app.requestStream, &app.requestSend})
        if (*request && app.should_steer((*request)->target)) {
            steerRequest = request;
            break;
        }
    if (steerRequest != nullptr && !app.steerPending) {
        api::OutgoingMessage message = std::move(**steerRequest);
        const std::string id = message.target.session_id;
        steerRequest->reset();
        // The composer already stamped the boundary; running is not
        // a reason to interrupt any more. A backend with its own
        // queue takes the message there, where it draws as a card
        // until the run reads it -- not as a bubble it hasn't earned.
        if (app.client_for(id)->supports_server_queue()) {
            app.send_to_queue(std::move(message));
        } else if (app.client_for(id)->supports_stream()) {
            app.requestStream = std::move(message);
        } else {
            app.steerPending = true;
            app.steerSessionId = id;
            app.sendingMessage = message;
            std::shared_ptr<api::Client> c = app.client;
            if (std::getenv("HANABI_DUMP"))
                fprintf(stderr,
                        "[HANABI_DUMP] steer: routing into RUNNING session %s "
                        "(state==Running, supports_steer)\n",
                        id.c_str());
            app.steerFuture =
                std::async(std::launch::async, [c, id, message] {
                    api::disk_cache::flush_draft_writes();
                    return c->steer(id, message);
                });
        }
    }
    if (app.steerPending && app.steerFuture.valid()) {
        if (app.steerFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
            auto r = app.steerFuture.get();
            app.steerPending = false;
            api::OutgoingMessage sent = std::move(app.sendingMessage);
            app.sendingMessage = {};
            const std::string userText = sent.text;
            Pane* pane = target_transcript(app, sent);
            if (r.ok) {
                app.requestListRefresh = true;
                if (pane != nullptr) {
                    api::Message um;
                    um.role = api::Role::User;
                    um.id = app.steerSessionId + "-u" +
                            std::to_string(pane->openSession->messages.size());
                    um.text = userText;
                    um.local_id = sent.local_id;
                    um.attachments = sent.attachments;
                    um.created_at = r.value.created_at;
                    const std::size_t first =
                        pane->openSession->messages.size();
                    pane->openSession->messages.push_back(std::move(um));
                    pane->openSession->messages.push_back(r.value);
                    pane->note_transcript_append(first, 2);
                    app.transcriptCache.put(*pane->openSession);
                }
            } else if (pane != nullptr) {
                pane->transcriptError = r.error;
            }
        }
    }

    // --- Kickoff (composer "Start" -> create a NEW session) ---
    if (app.requestKickoff && !app.kickoffPending) {
        api::OutgoingMessage message = std::move(*app.requestKickoff);
        app.requestKickoff.reset();
        // Only the nodes this create actually took leave staging. A
        // launcher create carries none and must not clear New Chat's.
        if (!message.node_ids.empty() && message.node_ids == app.pendingNodeIds) {
            app.pendingNodeId.clear();
            app.pendingNodeIds.clear();
        } else if (message.node_ids.size() == 1 &&
                   message.node_ids.front() == app.pendingNodeId &&
                   app.pendingNodeIds.empty()) {
            app.pendingNodeId.clear();
        }
        app.kickoffPending = true;
        app.kickoffMessage = message;
        app.kickoffPaneIndex = app.clamp_pane(message.target.pane_index);
        app.transfer = std::make_shared<AppComponent::TransferShared>();
        std::shared_ptr<AppComponent::TransferShared> transfer = app.transfer;
        std::shared_ptr<api::Client> c = app.client;
        app.kickoffFuture = std::async(
            std::launch::async, [c, message, transfer] {
                api::disk_cache::flush_draft_writes();
                api::StreamSink sink;
                sink.on_upload = [transfer](const api::UploadProgress& p) {
                    transfer->phase.store(static_cast<int>(p.phase));
                    transfer->fileIndex.store(p.file_index);
                    transfer->fileCount.store(p.file_count);
                    transfer->sentBytes.store(p.sent_bytes);
                    transfer->totalBytes.store(p.total_bytes);
                };
                sink.is_cancelled = [transfer] { return transfer->cancel.load(); };
                return c->create_with_message(message, sink);
            });
    }
    // TEST HOOK: hold the create's RESULT for N frames so the in-flight
    // state -- the dim, the lock, the second-press refusal -- is long
    // enough to observe. Frames, not milliseconds: a scripted run advances
    // the app through a fixed dt and never advances the wall clock, so a
    // sleep in the mock is invisible to it and the whole state was
    // unreachable from any test. Off unless set.
    static const int kCreateHoldFrames = [] {
        const char* v = std::getenv("HANABI_MOCK_CREATE_DELAY_FRAMES");
        return (v && *v) ? std::atoi(v) : 0;
    }();
    if (app.kickoffPending && kickoffHeldFrames_ < kCreateHoldFrames) {
        ++kickoffHeldFrames_;
    } else if (app.kickoffPending && app.kickoffFuture.valid()) {
        kickoffHeldFrames_ = 0;
        if (app.kickoffFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
            auto r = app.kickoffFuture.get();
            app.kickoffPending = false;
            app.transfer.reset();
            api::OutgoingMessage message = std::move(app.kickoffMessage);
            app.kickoffMessage = {};
            // Six ways a create can end, read once and in one place
            // (api/create_outcome.h). The arm that matters is the one that
            // used to be missing: a fate nobody heard is not a refusal, so
            // it gets the draft back and NO Retry -- pressing one could
            // mint a second conversation.
            const api::CreateVerdict verdict = api::classify_create(r);
            const bool sessionExists = !verdict.session_id.empty();
            if (verdict.ok()) release_sent_attachments(message);
            if (sessionExists) {
                // The name was spent by the create that made a thread.
                if (!message.title.empty()) app.newThreadName.clear();
                // An unnamed create under automatic naming sent no
                // title, so the server may still be naming this thread:
                // surfaces draw the pending label until a name lands
                // or the budget runs out (iss-xxxx).
                if (message.title.empty() && message.auto_name_threads)
                    app.generatedTitleWait.note(
                        verdict.session_id,
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count());
                if (!message.space_id.empty()) {
                    app.requestRefileId = verdict.session_id;
                    app.requestRefileSpace = message.space_id;
                }
                if (!message.folder_id.empty()) {
                    AppComponent::WebFolderOp op;
                    op.kind = AppComponent::WebFolderOp::Kind::File;
                    op.session = verdict.session_id;
                    op.id = message.folder_id;
                    app.webFolderQueue.push_back(op);
                }
                for (std::size_t i = 1; i < message.node_ids.size(); ++i)
                    app.nodeAttachQueue.emplace_back(verdict.session_id,
                                                     message.node_ids[i]);
                app.requestListRefresh = true;
                app.requestOpenTab = verdict.session_id;
                app.requestOpenTabPane = app.kickoffPaneIndex;
                app.requestOpenTabKeep = true;
                message.target.session_id = verdict.session_id;
                message.target.draft_key = verdict.session_id;
            }
            if (verdict.park_in_outbox) {
                message.auto_retry = false;
                api::disk_cache::outbox_add_async(verdict.session_id, message);
                app.outboxRetry.adopt(verdict.session_id, message);
            }
            if (verdict.restore_draft && !sessionExists &&
                app.pendingNodeIds.empty()) {
                app.pendingNodeIds = message.node_ids;
                app.pendingNodeId = message.node_id;
            }
            if (verdict.restore_draft) {
                restore_to_composer(app.kickoffPaneIndex,
                                    message.target.draft_key, message,
                                    verdict.notice);
                app.composerRestore.target =
                    api::OutgoingTarget{app.kickoffPaneIndex,
                                        message.target.session_id,
                                        message.target.draft_key};
                app.composerRestore.notice = verdict.notice;
                app.composerRestore.offerRetry = verdict.offer_retry;
                app.composerRestore.pending = true;
            }
            // A create notice isn't a catalog failure, so none of it
            // belongs in listError: the sidebar card and the empty-list
            // state both read that field as "the list couldn't load".
            // Most verdicts restored the draft above and already carry
            // their notice here. The one exception is a conversation
            // that exists while its first message's fate is unknown --
            // the message is parked, so nothing was restored. Give that
            // session's composer the exact notice too (already adopted,
            // because there's no draft to push into the field); the
            // generic outbox line waits underneath it.
            if (!verdict.notice.empty() && !verdict.restore_draft) {
                app.composerRestore.target =
                    api::OutgoingTarget{app.kickoffPaneIndex,
                                        message.target.session_id,
                                        message.target.draft_key};
                app.composerRestore.notice = verdict.notice;
                app.composerRestore.offerRetry = verdict.offer_retry;
                app.composerRestore.pending = false;
                app.composerRestore.adopted = true;
            }
        }
    }

    // --- Node roster + attach, for the composer's nodes chip -------------
    // The model menu: bind to the current client (a replaced backend
    // drops the old menu), land a finished ask (an old client's late
    // answer is discarded by identity).
    {
        const auto now = std::chrono::steady_clock::now();
        const bool wasBound =
            app.modelMenu.bound &&
            model::ModelMenuCache::same(std::weak_ptr<const api::Client>(app.client),
                                        app.modelMenu.boundTo);
        // A replaced client with the panel open arms the retained
        // refresh; it launches below on this frame.
        app.modelMenu.bind(app.client, app.modelPopoverOpen);
        const std::size_t before = app.modelMenu.outstanding();
        app.modelMenu.poll(now);
        if (!app.modelPopoverOpen) app.modelMenu.panel_closed();
        // A reap freed a slot while the panel waits, or the client was
        // just replaced under an open panel: the ONE retained refresh
        // goes out now, through the same gate as the press.
        if (app.modelPopoverOpen &&
            (app.modelMenu.outstanding() < before || !wasBound) &&
            app.modelMenu.take_deferred(app.client, now)) {
            std::shared_ptr<api::Client> c = app.client;
            app.modelMenu.launched(
                c, std::async(std::launch::async, [c] { return c->model_menu(); }));
        }
    }
    // An effort chord. It asks for the menu itself when nobody has, so
    // the picker doesn't have to open first, then steps through the
    // current model's own list. Only a backend that serves no menu gets
    // the flat ladder the panel would have shown.
    if (app.pendingEffortStep && app.client) {
        const auto now = std::chrono::steady_clock::now();
        if (app.modelMenu.request_if_stale(app.client, now)) {
            std::shared_ptr<api::Client> c = app.client;
            app.modelMenu.launched(
                c, std::async(std::launch::async, [c] { return c->model_menu(); }));
        } else if (!app.modelMenu.inFlight.valid() &&
                   !app.modelMenu.deferred_for_capacity()) {
            const auto step = *app.pendingEffortStep;
            app.pendingEffortStep.reset();
            const auto say = [&app](const std::string& words) {
                app.raise_toast(words, "", AppComponent::ToastUndo::None);
            };
            const auto flat = [] {
                std::vector<std::string> out;
                for (const auto& l : hanabi::effort::all()) out.emplace_back(l.id);
                return out;
            };
            const auto no_step = [&](const std::vector<std::string>& efforts,
                                     const std::string& current) {
                const bool listed =
                    std::find(efforts.begin(), efforts.end(),
                              current.empty() ? std::string() : current) != efforts.end() ||
                    current.empty();
                say(!listed ? "That effort isn't in this model's menu; open the model picker"
                            : step.delta > 0 ? "Already at the highest effort"
                                             : "Already at the lowest effort");
            };
            if (step.sessionId.empty()) {
                const auto launch = app.resolved_launch();
                if (launch.source == hanabi::model_defaults::Source::Automatic) {
                    say("Automatic routing chooses the effort");
                } else {
                    const auto efforts = app.modelMenu.loaded ? launch.efforts : flat();
                    if (efforts.empty()) {
                        say("This model doesn't offer effort levels");
                    } else if (const auto next = hanabi::model_defaults::stepped_effort(
                                   efforts, launch.effort,
                                   launch.effort_default.empty()
                                       ? hanabi::effort::default_id()
                                       : launch.effort_default,
                                   step.delta)) {
                        Settings::get().set_default_effort(*next);
                        Settings::get().remember_model_effort(launch.display_model, *next);
                        say("Effort for new conversations: " + *next);
                    } else {
                        no_step(efforts, launch.effort);
                    }
                }
            } else {
                const api::Session* session = nullptr;
                for (const auto& pane : app.panes)
                    if (pane.openSession && pane.openSession->summary.id == step.sessionId)
                        session = &*pane.openSession;
                const api::Client* owner = app.client_for(step.sessionId);
                if (session == nullptr) {
                    // The thread closed while the menu was on its way.
                } else if (api::chat_provider::is_id(step.sessionId) || !owner ||
                           !owner->supports_session_options()) {
                    say("This backend doesn't offer effort levels here");
                } else if (app.requestSessionOptions || app.tuningFuture.valid()) {
                    say("Waiting for the server to confirm the last change");
                } else {
                    std::vector<std::string> efforts;
                    std::string effort_default = std::string(hanabi::effort::default_id());
                    if (app.modelMenu.loaded) {
                        const auto* row = app.modelMenu.row_for(session->model.harness);
                        const auto* entry = hanabi::model_defaults::entry_for(
                            row, session->model.requested);
                        if (entry != nullptr) {
                            efforts = entry->efforts;
                            if (!entry->effort_default.empty())
                                effort_default = entry->effort_default;
                        }
                    } else {
                        efforts = flat();
                    }
                    if (efforts.empty()) {
                        say("This model doesn't offer effort levels");
                    } else if (const auto next = hanabi::model_defaults::stepped_effort(
                                   efforts, session->model.requested_effort,
                                   effort_default, step.delta)) {
                        app.requestSessionOptions = AppComponent::SessionOptionsAsk{
                            step.sessionId, step.pane,
                            api::SessionOptionsPatch::set_effort(*next), true};
                    } else {
                        no_step(efforts, session->model.requested_effort);
                    }
                }
            }
        }
    }
    if (app.nodeRosterFuture.valid() &&
        app.nodeRosterFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        auto r = app.nodeRosterFuture.get();
        app.nodeRosterLoaded = true;
        if (r.ok) {
            app.nodeRoster = std::move(r.value);
            app.nodeRosterError.clear();
            app.nodeRosterReadAt = capture_clock::inbox_now();
        } else {
            app.nodeRoster.clear();
            app.nodeRosterError = r.error;
        }
        ++app.nodeRosterRevision;
    }
    if (!app.nodeAttachFuture.valid() && !app.nodeAttachQueue.empty() && app.client) {
        const auto [sid, nid] = app.nodeAttachQueue.front();
        app.nodeAttachQueue.erase(app.nodeAttachQueue.begin());
        std::shared_ptr<api::Client> c = app.client;
        app.nodeAttachSession = sid;
        app.nodeAttachFuture = std::async(
            std::launch::async, [c, sid, nid] { return c->attach_node(sid, nid); });
    }
    if (app.nodeAttachFuture.valid() &&
        app.nodeAttachFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        auto r = app.nodeAttachFuture.get();
        const std::string id = app.nodeAttachSession;
        app.nodeAttachSession.clear();
        if (r.ok) {
            app.nodeAttachError.clear();
            for (Pane& pane : app.panes) {
                if (!pane.openSession || pane.openSession->summary.id != id)
                    continue;
                auto& nodes = pane.openSession->attached_nodes;
                if (std::find(nodes.begin(), nodes.end(), r.value) ==
                    nodes.end())
                    nodes.push_back(r.value);
            }
        } else {
            app.nodeAttachError = r.error;
        }
    }

    // --- Stop the running turn (composer Stop) ------------------------
    // Sent once; the run's end arrives on the live stream like any other
    // frame, so nothing is applied here except the pending flag and, on a
    // refusal, the composer notice.
    if (!app.requestInterruptId.empty() && !app.interruptFuture.valid()) {
        const std::string id = app.requestInterruptId;
        app.requestInterruptId.clear();
        app.interruptPending = true;
        app.interruptInFlightId = id;
        app.interruptSettlingId = id;
        app.interruptPane = app.requestInterruptPane;
        std::shared_ptr<api::Client> c = app.client;
        app.interruptFuture = std::async(std::launch::async, [c, id] {
            return c->interrupt_session(id);
        });
    }
    if (app.interruptFuture.valid() &&
        app.interruptFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        auto r = app.interruptFuture.get();
        const std::string id = app.interruptInFlightId;
        app.interruptInFlightId.clear();
        app.interruptPending = false;
        // The notice row's `command` slot: an answer to something the
        // reader just did at the composer, dismissible (composer_notice.h).
        if (!r.ok) {
            app.slashNotice = "Stop: " + r.error;
            app.slashNoticePane = app.interruptPane;
        } else {
            app.requestListRefresh = true;
            if (!id.empty()) app.queueRefreshOwed.insert(id);
        }
    }

    if (!app.requestReadWrite.empty() && !app.readWriteFuture.valid() && app.client) {
        const std::string id = app.requestReadWrite;
        app.requestReadWrite.clear();
        std::shared_ptr<api::Client> c = app.client;
        app.readWriteFuture = std::async(std::launch::async, [c, id] {
            return c->write_read(id);
        });
    }
    if (app.readWriteFuture.valid() &&
        app.readWriteFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        (void)app.readWriteFuture.get();

    while (!app.haltWrites.empty() &&
           !(app.client_for(app.haltWrites.front().sessionId) &&
             app.client_for(app.haltWrites.front().sessionId)->supports_halt()))
        app.haltWrites.pop_front();
    if (!app.haltInFlight && !app.haltWrites.empty() && app.client) {
        app.haltInFlight = app.haltWrites.front();
        app.haltWrites.pop_front();
        const std::string id = app.haltInFlight->sessionId;
        const hanabi::halt::Intent intent = app.haltInFlight->intent;
        std::shared_ptr<api::Client> c = app.client;
        app.haltFuture = std::async(std::launch::async, [c, id, intent] {
            return c->set_halt_state(id, intent);
        });
    }
    if (app.haltInFlight && app.haltFuture.valid() &&
        app.haltFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        using hanabi::halt::Status;
        const AppComponent::HaltWrite w = *app.haltInFlight;
        app.haltInFlight.reset();
        const hanabi::halt::Outcome out = app.haltFuture.get();
        if (AppComponent::halt_log_on())
            std::fprintf(stderr, "[halt] settled %s intent=%s status=%d fresh=%d observed own=%d mark=%d\n",
                         w.sessionId.c_str(), hanabi::halt::action_id(out.intent),
                         static_cast<int>(out.status), out.observed_fresh ? 1 : 0,
                         out.observed.own_halted ? 1 : 0, out.observed.own_mark ? 1 : 0);
        hanabi::halt::Observation now = out.observed;
        if (out.flag_settled()) now.own_halted = hanabi::halt::wants_halted(out.intent);
        if (out.observed_fresh)
            for (Pane& p : app.panes)
                if (p.openSession && p.openSession->summary.id == w.sessionId) {
                    p.openSession->halted = now.own_halted;
                    if (out.status == Status::Satisfied || out.mark_confirmed) {
                        p.openSession->halted_by =
                            now.own_mark ? w.sessionId : now.contained_by;
                        p.openSession->halt_contained = !p.openSession->halted_by.empty();
                        p.openSession->halted_reason = now.reason;
                    }
                }
        auto& sz = app.haltSerializers[w.sessionId];
        const bool markPending =
            out.status == Status::Confirmed && !out.mark_confirmed &&
            (out.intent == hanabi::halt::Intent::HaltSubtree ||
             (out.intent == hanabi::halt::Intent::Resume && out.observed.own_mark));
        if (const auto next = sz.settled(w.ticket,
                                         markPending ? Status::Unconfirmed : out.status, now,
                                         out.observed_fresh))
            app.haltWrites.push_back(
                AppComponent::HaltWrite{w.sessionId, next->intent, next->ticket, w.pane});
        app.haltRetryable.erase(w.sessionId);
        const auto reobserve = [&] {
            const auto ask = [&](Pane& pane) {
                if (pane.selectedId != w.sessionId || pane.transcriptPending) return false;
                pane.transcriptPending = true;
                pane.transcriptPendingId = w.sessionId;
                pane.askLoadStamp = app.next_ask_load_stamp();
                std::shared_ptr<api::Client> c = app.client;
                const std::string id = w.sessionId;
                pane.transcriptFuture = std::async(std::launch::async, [c, id] {
                    return c->get_session(id, kMessagesWindow);
                });
                return true;
            };
            const std::size_t first = static_cast<std::size_t>(app.clamp_pane(w.pane));
            if (first < app.active_pane_count() && ask(app.panes[first])) return;
            for (std::size_t i = 0; i < app.active_pane_count(); ++i)
                if (i != first && ask(app.panes[i])) return;
        };
        const char* verb = hanabi::halt::verb(out.intent);
        switch (out.status) {
            case Status::Satisfied:
            case Status::Confirmed:
                if (out.intent == hanabi::halt::Intent::HaltSubtree && !out.mark_confirmed) {
                    app.haltMarkUnconfirmed.insert(w.sessionId);
                    app.raise_toast("Session halted", "", AppComponent::ToastUndo::None);
                    reobserve();
                } else if (out.intent == hanabi::halt::Intent::Resume &&
                           out.observed.own_mark && !out.mark_confirmed) {
                    app.haltMarkUnconfirmed.insert(w.sessionId);
                    app.raise_toast("Session resumed", "", AppComponent::ToastUndo::None);
                    reobserve();
                } else {
                    app.raise_toast(out.intent == hanabi::halt::Intent::Resume
                                        ? "Session resumed"
                                        : "Session halted",
                                    "", AppComponent::ToastUndo::None);
                }
                break;
            case Status::Unconfirmed:
                app.haltAwaitingObservation.insert(w.sessionId);
                if (AppComponent::halt_log_on())
                    std::fprintf(stderr, "[halt] awaiting+ %s (unconfirmed %s)\n",
                                 w.sessionId.c_str(), hanabi::halt::action_id(out.intent));
                app.haltRetryable[w.sessionId] = out.intent;
                app.raise_toast(std::string(verb) + " sent, not confirmed", "",
                                AppComponent::ToastUndo::None);
                reobserve();
                break;
            case Status::Contained:
                app.raise_toast("Halted by an ancestor thread; resume that conversation", "",
                                AppComponent::ToastUndo::None);
                break;
            case Status::Refused:
            case Status::Failed:
                if (out.status == Status::Failed) app.haltRetryable[w.sessionId] = out.intent;
                app.raise_toast("Could not " + std::string(verb) + ": " + out.detail, "",
                                AppComponent::ToastUndo::None);
                break;
        }
    }

    // --- Session rename (durable echo; no local optimism) ---------------
    // The modal parks the ask here and keeps its spinner up. The title is
    // applied only from what the server echoes back; a refusal goes back to
    // the modal, which is still open with the user's text in it.
    if (!app.requestRenameId.empty() && !app.renameFuture.valid()) {
        const std::string id = app.requestRenameId;
        const std::string title = app.requestRenameTitle;
        app.requestRenameId.clear();
        app.requestRenameTitle.clear();
        app.renameInFlightId = id;
        std::shared_ptr<api::Client> c = app.client;
        app.renameFuture = std::async(std::launch::async, [c, id, title] {
            return c->rename_session(id, title);
        });
    }
    if (app.renameFuture.valid() &&
        app.renameFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        auto r = app.renameFuture.get();
        app.renamePending = false;
        const bool fromVerb = app.requestRenamePane >= 0;
        if (r.ok) {
            app.apply_renamed_title(app.renameInFlightId, r.value);
            app.renameOpen = false;
            app.renameSessionId.clear();
            app.renameDraft.clear();
            app.renameError.clear();
            if (fromVerb) {
                app.slashNotice.clear();
                app.raise_toast("Renamed to \xe2\x80\x9c" + r.value + "\xe2\x80\x9d", "",
                                AppComponent::ToastUndo::None);
            }
        } else if (fromVerb) {
            app.slashNotice = "Rename refused: " + r.error;
            app.slashNoticePane = app.requestRenamePane;
        } else {
            app.renameError = r.error;
            ++app.renameRefusals;
        }
        app.requestRenamePane = -1;
        app.renameInFlightId.clear();
    }

    // spec 115: one change in flight at a time; the ask keeps the session
    // id it was pressed for. The echo (the merged tuning) REPLACES the
    // session's ServingModel wherever that session is open; a refusal is
    // recorded against the session, for the panel's footnote, and changes
    // nothing. A late echo for a session no pane shows any more is
    // harmless: it updates the cached Session if it is still held and is
    // otherwise dropped -- it never touches another pane's session.
    if (app.serverDrafts.pending && app.serverDrafts.future.valid() &&
        app.serverDrafts.future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto r = app.serverDrafts.future.get();
        auto& sd = app.serverDrafts;
        sd.pending = false;
        sd.rows.clear();
        if (!r.ok) {
            sd.note = "Could not reach your saved drafts: " + r.error;
        } else if (r.value.status != 200) {
            sd.note = "Could not read your saved drafts: " + api::drafts::status_note(r.value.status);
        } else if (const auto page = api::drafts::parse(r.value.body)) {
            sd.rows = page->drafts;
            if (sd.rows.empty()) sd.note = "No saved drafts on your account.";
        } else {
            sd.note = "Could not read your saved drafts: the answer was not the drafts list.";
        }
    }

    if (app.requestSessionOptions && !app.tuningFuture.valid()) {
        app.tuningInFlight = std::move(*app.requestSessionOptions);
        app.requestSessionOptions.reset();
        app.clear_tuning_outcome();
        std::shared_ptr<api::Client> c = app.client;
        const std::string id = app.tuningInFlight->sessionId;
        const api::SessionOptionsPatch patch = app.tuningInFlight->patch;
        app.tuningFuture = std::async(std::launch::async, [c, id, patch] {
            return c->patch_session_options(id, patch);
        });
    } else if (app.requestSessionOptions) {
        // A second press while one is outstanding: refused locally, in
        // the server's own terms (it would refuse a raced change too).
        app.note_tuning_outcome(AppComponent::TuningOutcome::Refused,
                                "Waiting for the server to confirm the last change.",
                                app.requestSessionOptions->sessionId);
        app.requestSessionOptions.reset();
    }
    if (app.tuningFuture.valid() &&
        app.tuningFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        auto r = app.tuningFuture.get();
        const std::string id = app.tuningInFlight ? app.tuningInFlight->sessionId
                                                  : std::string();
        const bool announce = app.tuningInFlight && app.tuningInFlight->announceEffort;
        const auto sent = app.tuningInFlight ? app.tuningInFlight->patch
                                             : api::SessionOptionsPatch{};
        app.tuningInFlight.reset();
        const bool boundaryNotice = app.slashNotice.rfind("Compaction boundary: ", 0) == 0;
        if (r.ok) {
            app.apply_session_tuning(id, r.value);
            // What the server confirmed is what this Mac remembers for
            // the model. The last pick doesn't move: retuning an old
            // thread shouldn't silently retune every new one.
            if (!r.value.model.empty()) {
                if (sent.effort.has_value())
                    Settings::get().remember_model_effort(r.value.model, r.value.effort);
                if (sent.fast && r.value.fast)
                    Settings::get().remember_model_fast(r.value.model, *r.value.fast);
            }
            if (announce)
                app.raise_toast("Effort: " + r.value.effort, "",
                                AppComponent::ToastUndo::None);
            if (boundaryNotice)
                app.slashNotice = hanabi::slash_extras::session_autocompact_notice(
                    r.value.autocompact_pct, Settings::get().get_account_autocompact());
        } else if (r.refused) {
            app.note_tuning_outcome(AppComponent::TuningOutcome::Refused, r.error, id);
            if (announce)
                app.raise_toast("Effort refused: " + r.error, "",
                                AppComponent::ToastUndo::None);
            if (boundaryNotice) app.slashNotice = "Compaction boundary refused: " + r.error;
        } else {
            // Sent, not confirmed: unknown. Not a refusal, not a retry.
            app.note_tuning_outcome(AppComponent::TuningOutcome::Unconfirmed, r.error, id);
            if (announce)
                app.raise_toast("Effort sent, but not confirmed", "",
                                AppComponent::ToastUndo::None);
            if (boundaryNotice) app.slashNotice = "Compaction boundary not confirmed: " + r.error;
        }
    }

    // Compact now: one ask at a time; a backend without the verb is a
    // restriction, not a call.
    if (app.requestCompaction && !app.compactionFuture.valid()) {
        auto ask = *app.requestCompaction;
        app.requestCompaction.reset();
        auto& g = app.compactionBySession[ask.sessionId];
        g.last = ask.request;
        if (!app.client_for(ask.sessionId) ||
            !app.client_for(ask.sessionId)->supports_compact()) {
            g.outcome = AppComponent::CompactionOutcome::Unsupported;
            g.text = "This backend cannot compact a conversation.";
        } else {
            g.outcome = AppComponent::CompactionOutcome::Sending;
            g.text.clear();
            app.compactionInFlight = ask;
            std::shared_ptr<api::Client> c = app.client;
            const std::string id = ask.sessionId;
            const api::CompactionRequest req = ask.request;
            app.compactionFuture = std::async(std::launch::async, [c, id, req] {
                return c->compact_session(id, req);
            });
        }
    }
    if (app.compactionFuture.valid() &&
        app.compactionFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        auto r = app.compactionFuture.get();
        const std::string id =
            app.compactionInFlight ? app.compactionInFlight->sessionId : std::string();
        app.compactionInFlight.reset();
        if (r.ok) {
            // SENT, nothing more. The receipt is the attach's pending
            // slot: ask for the session again so it can show.
            app.note_compaction_outcome(id, AppComponent::CompactionOutcome::Sent,
                                        "Sent. Waiting for the server to queue it.");
            request_ask_refresh(app, id);
        } else if (r.refused) {
            app.note_compaction_outcome(id, AppComponent::CompactionOutcome::Refused, r.error);
        } else {
            app.note_compaction_outcome(id, AppComponent::CompactionOutcome::Unconfirmed,
                                        r.error);
        }
    }

    if (!app.requestAskSessionId.empty() && !app.askFuture.valid()) {
        const std::string sid = app.requestAskSessionId;
        const api::PendingAsk ask = app.requestAsk;
        const api::AskAction action = app.requestAskAction;
        const api::AskAnswer answer = app.askState.answer_for(ask.id());
        app.requestAskSessionId.clear();
        app.askInFlightSession = sid;
        app.askInFlightAction = action;
        app.askState.busyId = ask.id();
        app.askState.errorId.clear();
        app.askState.errorText.clear();
        std::shared_ptr<api::Client> c = app.client;
        app.askFuture =
            std::async(std::launch::async, [c, sid, ask, action, answer] {
                return c->resolve_ask(sid, ask, action, answer);
            });
    }
    if (app.askFuture.valid() &&
        app.askFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        auto r = app.askFuture.get();
        const std::string askId = app.askState.busyId;
        const std::string sid = app.askInFlightSession;
        app.askState.busyId.clear();
        app.askInFlightSession.clear();
        if (r.ok) {
            app.drop_attach_ask(sid, askId);
            request_ask_refresh(app, sid);
        } else if (r.error == api::elicitation::kAskGoneReason ||
                   r.error ==
                       api::elicitation::kAskLikelyLandedReason ||
                   r.error ==
                       api::elicitation::kAskSettledElsewhereReason ||
                   r.error == api::elicitation::kChildUnknownReason) {
            const std::string kept = ask_draft_text(app, askId);
            app.drop_attach_ask(sid, askId);
            if (park_ask_draft(app, kept, sid)) {
                const bool onScreen =
                    app.pane().openSession &&
                    app.pane().openSession->summary.id == sid;
                app.raise_toast(
                    std::string(r.error) +
                        (onScreen ? " — your answer is in the composer"
                                  : " — reopen that thread to get your "
                                    "answer back"),
                    "", AppComponent::AppComponent::ToastUndo::None);
            } else {
                app.raise_toast(r.error, "",
                                AppComponent::AppComponent::ToastUndo::None);
            }
        } else {
            app.askState.errorId = askId;
            app.askState.errorText = r.error;
            app.askState.errorAction = app.askInFlightAction;
        }
    }

    if (!app.requestForkSourceId.empty() && !app.forkFuture.valid()) {
        const std::optional<api::OutgoingMessage> requested =
            std::move(app.requestForkMessage);
        app.requestForkMessage.reset();
        const std::string source =
            requested && !requested->target.session_id.empty()
                ? requested->target.session_id
                : app.requestForkSourceId;
        const int sourcePane =
            requested && requested->target.pane_index >= 0
                ? app.clamp_pane(requested->target.pane_index)
                : app.clamp_pane(app.requestForkPane);
        app.requestForkPane = sourcePane;
        const std::string title = app.requestForkTitle;
        app.forkPending = true;
        app.forkError.clear();
        app.forkMessage = requested.value_or(api::OutgoingMessage{});
        app.transfer = std::make_shared<AppComponent::TransferShared>();
        std::shared_ptr<AppComponent::TransferShared> transfer = app.transfer;
        std::shared_ptr<api::Client> c = app.client;
        app.forkFuture = std::async(
            std::launch::async, [c, source, requested, title, transfer] {
                if (!requested) {
                    auto plain = c->fork_session(source);
                    if (!plain.ok)
                        return api::Result<api::CreateOutcome>::failure(
                            plain.error);
                    api::CreateOutcome outcome;
                    outcome.session_id = std::move(plain.value);
                    return api::Result<api::CreateOutcome>::success(
                        std::move(outcome));
                }
                api::StreamSink sink;
                sink.on_upload = [transfer](const api::UploadProgress& p) {
                    transfer->phase.store(static_cast<int>(p.phase));
                    transfer->fileIndex.store(p.file_index);
                    transfer->fileCount.store(p.file_count);
                    transfer->sentBytes.store(p.sent_bytes);
                    transfer->totalBytes.store(p.total_bytes);
                };
                sink.is_cancelled = [transfer] { return transfer->cancel.load(); };
                return c->fork_with_message(source, *requested, title, sink);
            });
    }
    if (app.forkFuture.valid() &&
        app.forkFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        auto r = app.forkFuture.get();
        app.forkPending = false;
        app.transfer.reset();
        api::OutgoingMessage message = std::move(app.forkMessage);
        app.forkMessage = {};
        const int forkPane = message.target.pane_index >= 0
                                 ? app.clamp_pane(message.target.pane_index)
                                 : app.clamp_pane(app.requestForkPane);
        if (r.ok) {
            if (r.value.input_accepted)
                release_sent_attachments(message);
            app.requestListRefresh = true;
            app.requestOpenTab = r.value.session_id;
            app.requestOpenTabPane = forkPane;
            app.requestOpenTabKeep = true;
            if (!r.value.input_accepted) {
                message.target.pane_index = forkPane;
                message.target.session_id = r.value.session_id;
                message.target.draft_key = r.value.session_id;
                if (r.value.input_failure.kind ==
                    api::SendFailureKind::Unknown) {
                    message.auto_retry = false;
                    api::disk_cache::outbox_add_async(r.value.session_id, message);
                    app.outboxRetry.adopt(r.value.session_id, message);
                } else {
                    restore_to_composer(forkPane, r.value.session_id, message,
                                        r.value.input_failure.message);
                }
                app.forkError = r.value.input_failure.message;
            } else {
                app.forkError.clear();
            }
            app.forkRestoreDraft.clear();
            app.forkRestoreSessionId.clear();
        } else {
            api::OutgoingMessage attachmentsOnly = message;
            attachmentsOnly.text.clear();
            restore_to_composer(forkPane,
                                message.target.session_id.empty()
                                    ? app.requestForkSourceId
                                    : message.target.session_id,
                                attachmentsOnly, r.error);
            app.forkError = r.error;
        }
        app.requestForkSourceId.clear();
        app.requestForkMessage.reset();
        app.requestForkTitle.clear();
    }

    // --- Reply (transcript composer "Send" -> continue the open thread) ---
    if (app.requestSend && !app.sendPending &&
        !app.requestSend->target.session_id.empty()) {
        api::OutgoingMessage message = std::move(*app.requestSend);
        const std::string id = message.target.session_id;
        app.requestSend.reset();
        app.sendPending = true;
        app.sendSessionId = id;
        const bool fromOutbox = claim_outbox_dispatch(app, id, message);
        api::disk_cache::outbox_begin_delivery_async(id, message);
        app.sendingMessage = message;
        app.optimisticSendId.clear();
        Pane* pane = target_transcript(app, message);
        if (pane != nullptr) {
            if (fromOutbox && adopt_local_bubble(*pane, message,
                                                app.optimisticSendId)) {
                pane->scrollBottomPending = id;
            } else {
                api::Message um;
                um.role = api::Role::User;
                um.id = id + "-u" +
                        std::to_string(pane->openSession->messages.size());
                um.text = message.text;
                um.local_id = message.local_id;
                um.attachments = message.attachments;
                um.created_at = static_cast<int64_t>(std::time(nullptr));
                um.sync = api::SyncState::Persisting;
                app.optimisticSendId = um.id;
                const std::size_t first = pane->openSession->messages.size();
                pane->openSession->messages.push_back(std::move(um));
                pane->note_transcript_append(first, 1);
                pane->scrollBottomPending = id;
            }
        }
        std::shared_ptr<api::Client> c = app.client;
        app.sendFuture = std::async(std::launch::async, [c, id, message] {
            api::disk_cache::flush_draft_writes();
            return c->send_message(id, message);
        });
    }
    if (app.sendPending && app.sendFuture.valid()) {
        if (app.sendFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
            auto r = app.sendFuture.get();
            app.sendPending = false;
            api::OutgoingMessage sent = std::move(app.sendingMessage);
            app.sendingMessage = {};
            const std::string userText = sent.text;
            Pane* pane = target_transcript(app, sent);
            if (r.ok) {
                if (pane != nullptr) {
                    mark_optimistic(pane, app.optimisticSendId,
                                    api::SyncState::Synced);
                    const std::size_t first =
                        pane->openSession->messages.size();
                    if (app.optimisticSendId.empty()) {
                        api::Message um;
                        um.role = api::Role::User;
                        um.id = app.sendSessionId + "-u" +
                                std::to_string(
                                    pane->openSession->messages.size());
                        um.text = userText;
                        um.local_id = sent.local_id;
                        um.attachments = sent.attachments;
                        um.created_at = r.value.created_at;
                        um.sync = api::SyncState::Synced;
                        pane->openSession->messages.push_back(std::move(um));
                    }
                    pane->openSession->messages.push_back(r.value);
                    pane->note_transcript_append(
                        first, pane->openSession->messages.size() - first);
                    app.transcriptCache.put(*pane->openSession);
                }
                api::disk_cache::outbox_remove_message_async(app.sendSessionId,
                                                       sent.local_id);
                app.outboxRetry.confirmed(app.sendSessionId, sent);
                release_sent_attachments(sent, pane);
                app.optimisticSendId.clear();
                app.requestListRefresh = true;
            } else {
                mark_optimistic(pane, app.optimisticSendId,
                                api::SyncState::Failed);
                if (pane != nullptr) pane->transcriptError = r.error;
                note_outbox_failure(app, app.sendSessionId, sent,
                                    api::SendFailureKind::Retryable);
            }
        }
    }

    drive_stream(app);
    drive_load_older(app);
    drive_catalog_liveness(app);
    sync_subscriptions(app);
    drive_local_store(app);
    drive_live_events(app);
    drive_ask_refresh(app, dt);
    drive_queue_jobs(app);
    drive_send_queue(app);
    drive_outbox(app);
    drive_settings(app);
    drive_settings_sync(app);
    synced_driver::drive(app);
}

}  // namespace ecs
