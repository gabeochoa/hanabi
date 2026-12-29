// The loader's background drives: the outbox, queued jobs, catalog
// liveness, backfill and the live stream.
//
// Part of LoaderSystem, whose declarations and small helpers stay in
// loader_system.h.
#include "system_prelude.h"

#include <malloc/malloc.h>

#include "loader_system.h"

namespace ecs {

void LoaderSystem::drive_outbox(AppComponent& app) {
    if (!app.client) return;

    // The startup enumeration. Once per process, as soon as there is a
    // client to send with. outbox_sessions() is the function that had to
    // be added for this: outbox_list can only answer about an id somebody
    // already named, and after a restart nothing in memory names any.
    if (app.requestNextBlockedNotice) {
        app.requestNextBlockedNotice = false;
        raise_next_blocked_notice(app);
    }

    if (!app.outboxRestored) {
        app.outboxRestored = true;
        std::vector<api::outbox::Entry> found;
        for (const auto& id : api::disk_cache::outbox_sessions()) {
            // A SURFACE id never enters the retry queue. The refusal
            // above parks a misaddressed message on disk so its words
            // are not lost, and this is the other half of that promise:
            // nothing replays it, at this launch or any later one,
            // because there is no thread for it to be replayed to.
            if (model::is_surface_tab(id)) {
                // Never replayed -- and never silently dropped either:
                // the notice that offers the words back is raised again
                // from the retained record, so a restart does not take
                // the only way to reach them.
                continue;
            }
            for (auto message : api::disk_cache::outbox_messages(id)) {
                if (!message.target.valid()) {
                    message.target.session_id = id;
                    message.target.draft_key = id;
                    message.target.pane_index = 0;
                    for (int pane = 0; pane < 2; ++pane)
                        if (app.panes[static_cast<std::size_t>(pane)]
                                .selectedId == id) {
                            message.target.pane_index = pane;
                            break;
                        }
                }
                found.push_back(
                    api::outbox::Entry{id, message.text, 0, 0, message});
            }
        }
        // And, after the replayable ones are queued, the first blocked
        // record the person has not quieted yet.
        raise_next_blocked_notice(app);
        if (!found.empty()) {
            app.outboxRetry.restore(found);
            fprintf(stderr,
                    "[outbox] restored %zu unconfirmed prompt(s) across "
                    "%zu thread(s) from the last run; will retry\n",
                    found.size(),
                    api::disk_cache::outbox_sessions().size());
        }
    }

    if (app.requestRetryMessage) {
        api::OutgoingMessage message =
            std::move(*app.requestRetryMessage);
        const std::string id = !message.target.session_id.empty()
                                   ? message.target.session_id
                                   : app.requestRetrySessionId;
        app.requestRetrySessionId.clear();
        app.requestRetryMessage.reset();
        if (id.empty()) return;
        message.auto_retry = message.attachments.empty();
        if (!message.target.valid()) {
            message.target.session_id = id;
            message.target.draft_key = id;
            message.target.pane_index = 0;
        }
        api::disk_cache::outbox_add_async(id, message);
        if (!app.outboxRetry.holds(id, message))
            app.outboxRetry.adopt(id, message, 0);
        app.outboxRetry.retry_now(id, message);
    }

    if (app.outboxRetry.empty()) return;
    for (std::size_t pane = 0; pane < app.active_pane_count(); ++pane)
        restore_outbox_bubbles(app, app.panes[pane]);

    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    // A retry can only be dispatched into the OPEN thread, for the same
    // reason drive_send_queue's dispatch can: the send START blocks below
    // read the focused pane's selectedId, so a prompt aimed anywhere else would land in
    // the wrong transcript. An entry for a closed thread waits, durably,
    // until it is opened.
    // The slot check belongs in the pick, before attempted(): a retry
    // another conversation's turn is holding off hasn't been attempted,
    // and counting it would spend its backoff on waiting.
    const api::outbox::Entry* pick = app.outboxRetry.next(
        now, [&app](const std::string& id) {
            if (app.send_blocked(app.send_slot_for(id), id)) return false;
            if (app.requestSend || app.requestStream) return false;
            for (std::size_t pane = 0; pane < app.active_pane_count(); ++pane) {
                const auto& owner = app.panes[pane];
                if (owner.selectedId == id && owner.openSession &&
                    owner.openSession->summary.id == id)
                    return true;
            }
            return false;
        });
    if (!pick) return;

    const std::string id = pick->sessionId;
    api::OutgoingMessage message = pick->message;
    if (message.local_id.empty()) {
        message.local_id = api::attachments::make_local_id();
        message.text = pick->prompt;
    }
    if (!message.target.valid()) {
        message.target.session_id = id;
        message.target.draft_key = id;
        message.target.pane_index = 0;
    }
    app.outboxRetry.attempted(*pick);
    app.outboxRetryId = id;
    app.outboxRetryMessage = message;
    app.outboxSuppressAdd = true;
    fprintf(stderr, "[outbox] retrying a held prompt for %s (attempt %d)\n",
            id.c_str(), app.outboxRetry.attempts_for(id, message));
    if (app.send_slot_for(id) == model::SendSlot::Stream)
        app.requestStream = std::move(message);
    else
        app.requestSend = std::move(message);
}

void LoaderSystem::drive_queue_jobs(AppComponent& app) {
    if (!app.client) return;
    if (!app.queueJobInFlight && !app.queueJobs.empty()) {
        app.queueJobInFlight = std::move(app.queueJobs.front());
        app.queueJobs.pop_front();
        const auto job = *app.queueJobInFlight;
        std::shared_ptr<api::Client> c = app.client;
        app.queueJobFuture = std::async(std::launch::async, [c, job] {
            api::disk_cache::flush_draft_writes();
            using Kind = AppComponent::QueueJob::Kind;
            if (job.kind == Kind::SendInput) {
                auto r = c->send_input(job.sessionId, job.message);
                if (!r.ok)
                    return r.refused ? api::Result<std::string>::refusal(r.error)
                                     : api::Result<std::string>::failure(r.error);
                return api::Result<std::string>::success(std::to_string(r.value));
            }
            if (job.kind == Kind::ExecClear) return c->exec_clear(job.sessionId, job.message);
            if (job.kind == Kind::SwitchSensitive) return c->switch_to_sensitive(job.sessionId);
            return c->queue_op(job.sessionId, job.op, job.input, job.text);
        });
    }
    if (app.queueJobInFlight && app.queueJobFuture.valid() &&
        app.queueJobFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        const auto job = *app.queueJobInFlight;
        app.queueJobInFlight.reset();
        auto r = app.queueJobFuture.get();
        using Kind = AppComponent::QueueJob::Kind;
        if (job.kind == Kind::SendInput && r.ok) {
            // Confirmation isn't visibility. Erasing the row here
            // made a queued message vanish -- sometimes for a whole
            // scripted wait, sometimes just long enough to flicker --
            // because the snapshot that owns it hadn't landed yet.
            for (auto& q : app.pendingSendQueue) {
                if (q.qid != job.local) continue;
                q.confirmed = true;
                q.confirmedInput =
                    static_cast<std::uint64_t>(std::strtoull(r.value.c_str(), nullptr, 10));
            }
            if (auto it = app.deliverWhenQueued.find(job.sessionId);
                it != app.deliverWhenQueued.end())
                it->second.hadQueue = true;
            api::disk_cache::outbox_remove_message_async(job.sessionId,
                                                   job.message.local_id);
            app.outboxRetry.confirmed(job.sessionId, job.message);
        }
        if (job.opensEdit) {
            // "gone" means the run read it before the removal landed.
            // The edit still opens, but Return now knows a changed
            // edit is a new message rather than a re-queue.
            if (auto it = app.heldEdits.find(job.sessionId);
                it != app.heldEdits.end() && r.ok && r.value == "gone") {
                it->second.already_read = true;
                api::disk_cache::save_held_edit(it->second);
            }
        }
        if (job.closesEdit && r.ok) {
            app.heldEdits.erase(job.sessionId);
            api::disk_cache::clear_held_edit(job.sessionId);
        }
        if (!r.ok) {
            // The outgoing row stays, and the outbox keeps the words:
            // a failed queue send is not a lost message. It retries
            // through the ordinary outbox path on its own clock.
            app.slashNotice = r.error;
            app.slashNoticePane = job.pane;
            if (job.kind == Kind::SendInput) {
                std::erase_if(app.pendingSendQueue,
                              [&](const AppComponent::PendingSend& q) {
                                  return q.qid == job.local;
                              });
                app.outboxRetry.adopt(job.sessionId, job.message, 1);
                // Back off like every other failure. Without this the
                // entry was due again on the next frame, so a queue
                // the server was refusing got hammered at frame rate
                // and the bubble never stood still long enough to say
                // it hadn't landed.
                app.outboxRetry.failed(
                    job.sessionId, job.message,
                    static_cast<int64_t>(std::time(nullptr)));
            }
            if (job.kind == Kind::ExecClear) {
                // A refused clear keeps both halves: the words go back
                // in the box and the clear stays armed for them.
                app.clearArmed.insert(job.sessionId);
                restore_to_composer(job.pane, job.message.target.draft_key,
                                    job.message, r.error);
                app.composerRestore.target = job.message.target;
                app.composerRestore.notice = r.error;
                app.composerRestore.pending = true;
                app.composerRestore.adopted = false;
            }
            if (job.opensEdit) {
                app.heldEdits.erase(job.sessionId);
                api::disk_cache::clear_held_edit(job.sessionId);
            }
        } else if (job.kind == Kind::SwitchSensitive) {
            app.slashNotice = "This session is sensitive now.";
            app.slashNoticePane = job.pane;
        }
        app.queueRefreshOwed.insert(job.sessionId);
    }

    // Empty Return pressed over a travelling send. Once nothing
    // for that thread is still travelling, the press gets what it
    // asked for -- unless its whole queue failed to land, in
    // which case there is nothing to deliver and it mustn't
    // become a Stop. One delivery a pass, because the interrupt
    // slot is single; the rest stay owed.
    for (auto it = app.deliverWhenQueued.begin();
         it != app.deliverWhenQueued.end();) {
        const std::string id = it->first;
        bool travelling = false;
        for (const auto& q : app.pendingSendQueue)
            travelling = travelling ||
                         (q.sessionId == id && q.outgoing && !q.confirmed);
        if (travelling) {
            ++it;
            continue;
        }
        if (!it->second.hadQueue) {
            it = app.deliverWhenQueued.erase(it);
            continue;
        }
        if (!app.requestInterruptId.empty() || app.interruptFuture.valid())
            break;
        app.requestInterruptId = id;
        app.requestInterruptPane = it->second.pane;
        app.deliverWhenQueued.erase(it);
        break;
    }

    // Skill catalogs a composer asked for.
    for (auto& [id, catalog] : app.skillCatalogs) {
        if (catalog.state == AppComponent::SkillCatalog::State::Pending &&
            !catalog.future.valid()) {
            std::shared_ptr<api::Client> c = app.client;
            catalog.future = std::async(
                std::launch::async, [c, id] { return c->skill_catalog(id); });
        } else if (catalog.future.valid() &&
                   catalog.future.wait_for(std::chrono::seconds(0)) ==
                       std::future_status::ready) {
            auto r = catalog.future.get();
            using State = AppComponent::SkillCatalog::State;
            if (r.ok) {
                catalog.state = State::Ready;
                catalog.rows = std::move(r.value);
            } else {
                catalog.state = r.refused ? State::Absent : State::Failed;
                catalog.rows.clear();
            }
        }
    }

    for (auto it = app.queueRefreshOwed.begin();
         it != app.queueRefreshOwed.end();) {
        const std::string id = *it;
        // A refetch already in flight started before this change, so
        // it can't be the answer to it. The debt stays owed until
        // that one lands and a later refresh can start.
        if (app.queueRefreshes.count(id) != 0 ||
            (app.streamActive && app.streamSessionId == id)) {
            // A turn this client is streaming doesn't refetch itself,
            // the same rule the live subscription keeps. The debt stays
            // owed, and the finished turn asks again anyway.
            ++it;
            continue;
        }
        std::vector<std::uint64_t> covers;
        for (const auto& q : app.pendingSendQueue)
            if (q.sessionId == id && q.confirmed) covers.push_back(q.qid);
        app.queueRefreshCovers[id] = std::move(covers);
        std::shared_ptr<api::Client> c = app.client;
        app.queueRefreshes[id] = std::async(
            std::launch::async, [c, id] { return c->get_session(id, kMessagesWindow); });
        it = app.queueRefreshOwed.erase(it);
    }
    for (auto it = app.queueRefreshes.begin(); it != app.queueRefreshes.end();) {
        if (it->second.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready) {
            ++it;
            continue;
        }
        auto r = it->second.get();
        const std::string id = it->first;
        it = app.queueRefreshes.erase(it);
        const auto coversIt = app.queueRefreshCovers.find(id);
        const std::vector<std::uint64_t> covers =
            coversIt == app.queueRefreshCovers.end()
                ? std::vector<std::uint64_t>{}
                : coversIt->second;
        if (coversIt != app.queueRefreshCovers.end())
            app.queueRefreshCovers.erase(coversIt);
        if (!r.ok) {
            // Confirmed rows stay where they are: a later refresh
            // recomputes what it covers from them, and the banner's
            // Retry can fetch the transcript in the meantime.
            app.note_transcript_fetch_failure(id, r.error, r.refused);
            continue;
        }
        // This snapshot started after these confirmations, so it owns
        // them whether the server still queues them or a run already
        // took them. Retiring them in the same loader pass keeps the
        // handoff from drawing either a gap or a duplicate.
        std::erase_if(app.pendingSendQueue, [&](const AppComponent::PendingSend& q) {
            return q.sessionId == id &&
                   std::find(covers.begin(), covers.end(), q.qid) != covers.end();
        });
        bool landed = false;
        for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
            Pane& pane = app.panes[i];
            if (pane.selectedId != id || !pane.openSession ||
                pane.openSession->summary.id != id)
                continue;
            landed = true;
            api::Session fresh = r.value;
            prune_settled_stream(app, pane, fresh);
            reconcile_optimistic(pane, fresh);
            // The optimistic carry must not resurrect a queued row as
            // a bubble; land_refetch prunes by queue id.
            apply_local_overlay(fresh.summary);
            land_refetch(pane, std::move(fresh));
            app.transcriptCache.put(*pane.openSession);
        }
        if (!landed) {
            // Nobody is looking at it, but the cache may still be holding
            // it, and a cache hit is authoritative -- the next open renders
            // that copy with no revalidation behind it. Dropping the answer
            // here is therefore not a no-op. A reply whose last line drew
            // just before the reader clicked away settles with no pane
            // showing it, this refresh is the one fetch that owes the turn,
            // and throwing its result away leaves the empty copy cached at
            // chat creation standing forever: the chat reopens blank, and
            // the store watcher never helps because the client's own
            // writes don't appear in it. Land the answer in the cached
            // copy the same way a pane would have taken it. A chat the
            // cache doesn't hold needs nothing, since its next open misses
            // and fetches.
            if (const api::Session* held = app.transcriptCache.peek(id)) {
                Pane cached;
                cached.openSession = *held;
                api::Session fresh = r.value;
                prune_settled_stream(app, cached, fresh);
                reconcile_optimistic(cached, fresh);
                apply_local_overlay(fresh.summary);
                land_refetch(cached, std::move(fresh));
                app.transcriptCache.put(*cached.openSession);
                landed = true;
            }
        }
        if (landed) app.clear_transcript_fetch_failure(id);
    }
}

void LoaderSystem::drive_settings_sync(AppComponent& app) {
    auto& s = Settings::get();

    // Reap a completed in-flight push (clears the pending slot).
    if (settings_sync_pending_ && settings_sync_future_.valid() &&
        settings_sync_future_.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        (void)settings_sync_future_.get();  // best-effort: ignore result
        settings_sync_pending_ = false;
    }

    if (!s.is_settings_dirty()) return;    // nothing changed
    if (settings_sync_pending_) return;    // a push is already in flight
    if (!app.client) return;

    // Debounce: start/refresh the timer on the first dirty observation.
    const auto now = std::chrono::steady_clock::now();
    if (!settings_sync_armed_) {
        settings_sync_armed_ = true;
        settings_sync_deadline_ = now + kSyncDebounce;
        return;  // let the burst settle
    }
    if (now < settings_sync_deadline_) return;  // still coalescing

    // Timer elapsed: clear local flags NOW (so new changes re-arm cleanly)
    // and launch the push. Clearing dirty up front is safe — a change that
    // lands mid-push re-marks dirty and gets its own later push.
    settings_sync_armed_ = false;
    s.clear_settings_dirty();

    // If the backend can't write, we're done: local-only, no error. The
    // dirty flag is already cleared so we don't spin every frame.
    if (!app.client->supports_settings_write()) return;
    if (!s.get_send_usage_data()) return;

    // Build the snapshot payload from the local Settings. Carried in
    // UserSettings.raw_json so the http adapter can PUT it verbatim and the
    // mock can store it — WITHOUT baking any field mapping into the client.
    api::UserSettings snap;
    snap.ok = true;
    snap.user_id = app.settings.user_id;
    snap.raw_json = build_settings_payload(s);

    std::shared_ptr<api::Client> c = app.client;
    settings_sync_pending_ = true;
    settings_sync_future_ = std::async(std::launch::async, [c, snap] {
        return c->update_settings(snap);
    });
}

void LoaderSystem::drive_catalog_liveness(AppComponent& app) {
    if (!app.client || app.client->catalog_poll_seconds() <= 0) {
        if (app.catalogFeedSub) {
            std::thread([sub = std::move(app.catalogFeedSub)]() mutable {
                sub->stop();
            }).detach();
            app.catalogFeed->live.store(false);
        }
        return;
    }
    const bool active = hanabi::os_app_active();
    app.client->note_app_active(active);
    const double now = steady_now();
    if (app.appActiveKnown && active && !app.appWasActive &&
        now - app.lastCatalogReadBegan >= 15)
        app.requestListRefresh = true;  // coming back catches up
    app.appWasActive = active;
    app.appActiveKnown = true;

    if (app.catalogFeedSub && app.catalogFeedClient != app.client.get()) {
        std::thread([sub = std::move(app.catalogFeedSub)]() mutable {
            sub->stop();
        }).detach();
        app.catalogFeed->live.store(false);
    }
    if (active && app.client->supports_catalog_feed() && !app.catalogFeedSub) {
        app.catalogFeedClient = app.client.get();
        const auto feed = app.catalogFeed;
        api::CatalogSink sink;
        sink.on_update = [feed](api::CatalogUpdate update) {
            std::lock_guard<std::mutex> lock(feed->mu);
            feed->pending.push_back(std::move(update));
            feed->has_pending.store(true);
        };
        sink.on_live = [feed](bool on) { feed->live.store(on); };
        app.catalogFeedSub = app.client->subscribe_catalog(std::move(sink));
    } else if (!active && app.catalogFeedSub) {
        std::thread([sub = std::move(app.catalogFeedSub)]() mutable {
            sub->stop();
        }).detach();
        app.catalogFeed->live.store(false);
    }

    std::vector<api::CatalogUpdate> updates;
    {
        std::lock_guard<std::mutex> lock(app.catalogFeed->mu);
        updates = std::move(app.catalogFeed->pending);
        app.catalogFeed->pending.clear();
        app.catalogFeed->has_pending.store(false);
    }
    for (api::CatalogUpdate& update : updates)
        apply_catalog_update(app, std::move(update));

    // Due when a whole delay has passed since the last read began,
    // whoever began it. Skipped rather than queued behind one in
    // flight, which on a slow network would mean never finishing one.
    const bool wants = active || Settings::get().get_notifications_enabled();
    const double delay = app.catalogFeed->live.load()
                             ? app.client->catalog_reconcile_seconds()
                             : app.client->catalog_poll_seconds();
    if (wants && app.lastCatalogReadBegan > 0 && !app.listPending &&
        now - app.lastCatalogReadBegan >= delay)
        app.requestListRefresh = true;

    if (app.client->supports_transcript_reads()) {
        const auto open = open_tab_ids(app);
        std::lock_guard<std::mutex> lock(app.warmState->mu);
        app.warmState->open = open;
        if (app.subagentSidebarOpen) app.warmState->sweeps_children = true;
        app.searchIndexingLine =
            api::warm::coverage_line(app.warmState->coverage, now);
    }
}

void LoaderSystem::apply_catalog_update(AppComponent& app, api::CatalogUpdate update) {
    apply_local_overlays(update.roots);
    apply_created_at(app, update.roots);
    app.overlay_attach_brakes(update.roots);
    app.overlay_attach_refusals(update.roots);
    app.overlay_attach_refusals(update.children);
    app.apply_space_filing(update.roots);
    app.apply_web_folders(update.roots);
    if (update.snapshot) {
        if (update.children.size() > AppComponent::kMaxSubagentSessions)
            update.children.resize(AppComponent::kMaxSubagentSessions);
        app.replace_sessions(std::move(update.roots));
        app.replace_subagent_sessions(std::move(update.children));
        app.liveListSeen = true;
        return;
    }
    std::vector<api::SessionSummary> alerted;
    const auto alerting = [](const api::SessionSummary& s) {
        return s.tag == api::ThreadTag::Blocked ||
               s.tag == api::ThreadTag::Waiting ||
               s.tag == api::ThreadTag::Done;
    };
    bool titles_moved = !update.removed.empty();
    for (const std::string& id : update.removed) {
        std::erase_if(app.sessions,
                      [&](const auto& s) { return s.id == id; });
        std::erase_if(app.subagentSessions,
                      [&](const auto& s) { return s.id == id; });
        app.coldSessions.erase(id);
        app.coldChildren.erase(id);
    }
    for (api::SessionSummary& child : update.children) {
        const auto it = std::find_if(
            app.subagentSessions.begin(), app.subagentSessions.end(),
            [&](const auto& s) { return s.id == child.id; });
        // Where the child stood, taken before the cap can move end().
        // A new child at a full cap pops the hot tail, and an iterator
        // that equalled the old end() then points one slot past the
        // destroyed tail -- no longer equal to end(), so the branches
        // below move-assigned a summary over unconstructed memory.
        const bool wasHot = it != app.subagentSessions.end();
        const auto hotAt = static_cast<std::size_t>(
            std::distance(app.subagentSessions.begin(), it));
        std::optional<api::SessionSummary> before;
        if (wasHot)
            before = *it;
        else
            before = app.coldChildren.find(child.id);
        if (before) {
            // The child keeps the place the catalog gave it. A delta
            // doesn't reorder the list, it only says what moved.
            child.catalog_order = before->catalog_order;
        } else {
            child.catalog_order = --app.childOrderHead;
            // The cap drops the oldest child, whichever half holds it.
            // Dropping the hot vector's tail unconditionally would have
            // kept old archive and thrown away live work, because the
            // hot half is mostly the young half. The packed probe finds
            // the archive's oldest without unpacking it, and this only
            // runs when a genuinely new child arrives at a full cap.
            if (app.child_catalog_size() >=
                AppComponent::kMaxSubagentSessions) {
                std::string coldOldest;
                int coldOrder = -1;
                app.coldChildren.scan_packed([&](std::string_view packed) {
                    const auto probe = api::catalog_packed::probe(packed);
                    if (probe.catalog_order > coldOrder) {
                        coldOrder = probe.catalog_order;
                        coldOldest = probe.id;
                    }
                });
                if (!app.subagentSessions.empty() &&
                    (coldOldest.empty() ||
                     app.subagentSessions.back().catalog_order >= coldOrder))
                    app.subagentSessions.pop_back();
                else if (!coldOldest.empty())
                    app.coldChildren.erase(coldOldest);
            }
        }
        if (app.child_goes_cold(child)) {
            if (wasHot)
                app.subagentSessions.erase(
                    app.subagentSessions.begin() +
                    static_cast<std::ptrdiff_t>(hotAt));
            app.coldChildren.upsert(std::move(child));
        } else {
            app.coldChildren.erase(child.id);
            if (wasHot)
                app.subagentSessions[hotAt] = std::move(child);
            else
                app.insert_hot_child(std::move(child));
        }
    }
    for (api::SessionSummary& root : update.roots) {
        const auto it = std::find_if(app.sessions.begin(), app.sessions.end(),
                                     [&](const auto& s) { return s.id == root.id; });
        // The row before this delta, wherever it lives. An archived
        // thread that moves usually stays archived, and hydrating the
        // one row a delta named is the whole point of the file.
        std::optional<api::SessionSummary> before;
        if (it != app.sessions.end())
            before = *it;
        else
            before = app.coldSessions.find(root.id);
        if (!before) {
            // A thread seen for the first time is not news, so it does
            // not alert either -- the same rule the banners keep.
            titles_moved = true;
        } else {
            titles_moved = titles_moved || before->title != root.title;
            if (alerting(root) && !alerting(*before)) alerted.push_back(root);
            if (!root.last_event_unix_ms) {
                root.last_event_unix_ms = before->last_event_unix_ms;
                root.last_run_complete_unix_ms =
                    before->last_run_complete_unix_ms;
                root.updated_at = before->updated_at;
            }
        }
        if (app.row_goes_cold(root)) {
            if (it != app.sessions.end()) app.sessions.erase(it);
            app.coldSessions.upsert(std::move(root));
        } else {
            app.coldSessions.erase(root.id);
            if (it != app.sessions.end()) {
                *it = std::move(root);
            } else {
                if (app.sessions.size() == app.sessions.capacity())
                    app.sessions.reserve(app.sessions.size() + 256);
                app.sessions.push_back(std::move(root));
            }
        }
    }
    // Hashing every id and title to learn that a delta renamed nothing
    // ran about once a second at live scale.
    if (titles_moved) ++app.threadTitlesEpoch;
    app.mark_session_catalog_changed();
    if (!update.children.empty() || !update.removed.empty())
        ++app.subagentCatalogRevision;
    app.liveListSeen = true;
    if (!alerted.empty()) queue_alert_warms(app, std::move(alerted));
}

void LoaderSystem::on_catalog_landed(AppComponent& app) {
    if (!app.client || !app.client->supports_transcript_reads() ||
        !disk_cache_enabled(app))
        return;
    const double now = steady_now();
    {
        std::lock_guard<std::mutex> lock(app.warmState->mu);
        model::WarmState& w = *app.warmState;
        // The catalog answered, so one probe may end a pause early --
        // once the base backoff has passed, or a catalog that answers
        // while transcripts still fail becomes a request a poll.
        if (w.paused_at && w.paused_until && now < *w.paused_until &&
            now - *w.paused_at >= api::warm::kWarmBackoffBaseSecs) {
            w.paused_until.reset();
            w.paused_at.reset();
        }
        if (w.abandoned_at && w.next_attempt && now < *w.next_attempt &&
            now - *w.abandoned_at >= api::warm::kFirstRoundBackoffSecs)
            w.next_attempt.reset();
        w.open = open_tab_ids(app);
        if (app.subagentSidebarOpen) w.sweeps_children = true;
    }
    // The recency arm runs only at idle and never on battery saver:
    // twenty journals is not work to run under the reader's keystrokes.
    // The gate is taken at queue time, so a sweep that started idle
    // drains through and the next poll re-gates.
    if (!hanabi::os_low_power() && hanabi::os_reader_idle(api::warm::kIdleSecs)) {
        std::unordered_set<std::string> open;
        {
            std::lock_guard<std::mutex> lock(app.warmState->mu);
            open = app.warmState->open;
        }
        auto candidates = api::warm::newest_rows(
            app.sessions, api::warm::kRecencyLimit,
            [&](const api::SessionSummary& s) {
                return open.count(s.id) != 0 ||
                       api::session_modes_refuse_storage(s) ||
                       api::disk_cache::known_sensitive(s.id);
            },
            [&app](const std::function<void(const api::SessionSummary&)>& fn) {
                app.scan_cold(fn);
            });
        {
            std::lock_guard<std::mutex> lock(app.warmState->mu);
            model::WarmState& w = *app.warmState;
            if (!(w.paused_until && now < *w.paused_until)) {
                std::erase_if(w.failed, [&](const auto& e) {
                    return now - e.second >= api::warm::kWarmFailedCooldownSecs;
                });
                std::unordered_set<std::string> queued;
                for (const auto& s : w.alerts) queued.insert(s.id);
                if (!w.current.empty()) queued.insert(w.current);
                // Each sweep replaces the waiting one, so the queue
                // never holds more than the recency limit.
                w.recents = api::warm::warm_queue(
                    std::move(candidates), w.open, w.warm, queued, w.failed,
                    now, api::warm::kRecencyLimit);
            }
        }
        start_warm_pump(app);
    }
    start_backfill(app);
}

void LoaderSystem::start_warm_pump(AppComponent& app) {
    const auto state = app.warmState;
    int generation = 0;
    {
        std::lock_guard<std::mutex> lock(state->mu);
        if (state->pump_running ||
            (state->alerts.empty() && state->recents.empty()))
            return;
        state->pump_running = true;
        generation = ++state->pump_generation;
    }
    std::shared_ptr<api::Client> client = app.client;
    const std::uint64_t epoch = api::disk_cache::epoch();
    const std::uint64_t cap = Settings::get().get_cache_cap_bytes();
    // One pump, ever: the politeness pause is a property of the warmer,
    // and two pumps each pacing themselves is two journals at once. The
    // pause comes before the next thread is chosen, so an alert that
    // lands in it is the next one read.
    std::thread([state, client, cap, generation, epoch] {
        while (true) {
            std::this_thread::sleep_for(std::chrono::duration<double>(
                api::warm::kPolitenessSecs));
            std::optional<api::SessionSummary> next;
            {
                std::lock_guard<std::mutex> lock(state->mu);
                if (generation != state->pump_generation) return;
                if (state->paused_until && steady_now() < *state->paused_until) {
                    state->alerts.clear();
                    state->recents.clear();
                }
                auto& queue = !state->alerts.empty() ? state->alerts : state->recents;
                if (!queue.empty()) {
                    next = std::move(queue.front());
                    queue.erase(queue.begin());
                    state->current = next->id;
                }
                if (!next) {
                    state->pump_running = false;
                    state->current.clear();
                    return;
                }
            }
            auto tail = client->read_transcript_tail(
                next->id, api::warm::kHistoryLimit);
            // A backend switch moved the namespace under this read.
            // Its transcript belongs to the old one, so it goes nowhere.
            if (api::disk_cache::epoch() != epoch) return;
            bool keep = false;
            {
            std::lock_guard<std::mutex> lock(state->mu);
            if (generation != state->pump_generation) return;
            state->current.clear();
            if (!tail.ok) {
                state->failed[next->id] = steady_now();
                if (++state->consecutive_failures >= api::warm::kWarmMaxFailures) {
                    const double now = steady_now();
                    const double wait = api::warm::warm_backoff(
                        state->backoff_level++, 1.0);
                    state->paused_at = now;
                    state->paused_until = now + wait;
                }
            } else {
            state->consecutive_failures = 0;
            state->backoff_level = 0;
            state->paused_until.reset();
            state->paused_at.reset();
            state->failed.erase(next->id);
            state->warm[next->id] =
                api::warm::WarmRecord{next->last_seq, steady_now()};
            keep = !tail.value.session.messages.empty() &&
                   state->open.count(next->id) == 0;
            }
            }
            if (!keep) continue;
            // Modes the window itself proved outrank the catalog row's;
            // either way the cache's admission check has the last word.
            api::Session fresh = std::move(tail.value.session);
            const auto modes = fresh.summary.control_modes;
            const bool unreadable = fresh.summary.control_modes_unreadable;
            fresh.summary = *next;
            if (modes || unreadable) {
                fresh.summary.control_modes = modes;
                fresh.summary.control_modes_unreadable = unreadable;
            }
            if (api::session_modes_refuse_storage(fresh.summary)) {
                api::disk_cache::note_control_modes(next->id, modes, unreadable);
                continue;
            }
            // Laid over the cached copy rather than written over it:
            // the slice is shorter than a tail the reader already has.
            if (auto held = api::disk_cache::load_transcript(next->id)) {
                model::reconcile_transcript(held->messages,
                                            std::move(fresh.messages));
                held->summary = fresh.summary;
                fresh = std::move(*held);
            }
            {
                std::lock_guard<std::mutex> lock(state->mu);
                if (state->open.count(next->id) != 0) continue;
            }
            api::disk_cache::save_transcript_async(fresh, cap);
        }
    }).detach();
}

void LoaderSystem::start_backfill(AppComponent& app) {
    const auto state = app.warmState;
    const double now = steady_now();
    std::vector<api::warm::BackfillCandidate> candidates;
    {
        std::lock_guard<std::mutex> lock(state->mu);
        if (state->backfill_running) return;
        if (state->next_attempt && now < *state->next_attempt) return;
        const auto cutoff = static_cast<std::int64_t>(
            (std::time(nullptr) - api::warm::kWindowDays * 86400) * 1000);
        const auto marks = api::disk_cache::search_digest_marks();
        candidates = api::warm::backfill_candidates(
            app.sessions, app.subagentSessions, state->sweeps_children,
            cutoff, state->barren, state->open,
            [&](const std::string& id, std::int64_t head) {
                const auto it = marks.find(id);
                return (it != marks.end() && it->second.head_seq >= head) ||
                       api::disk_cache::known_sensitive(id);
            },
            [&app](const std::function<void(const api::SessionSummary&)>& fn) {
                app.scan_cold(fn);
            },
            [&app](const std::function<void(const api::SessionSummary&)>& fn) {
                app.coldChildren.scan_rows(fn);
            });
        std::erase_if(candidates, [](const api::warm::BackfillCandidate& s) {
            return api::session_modes_refuse_storage(s.admission_row());
        });
        state->coverage_ids.clear();
        state->coverage.indexed = 0;
        const auto cover = [&](const api::SessionSummary& row) {
            if (!row.last_event_unix_ms || *row.last_event_unix_ms < cutoff ||
                api::session_modes_refuse_storage(row) ||
                api::disk_cache::known_sensitive(row.id))
                return;
            state->coverage_ids.insert(row.id);
            if (auto it = marks.find(row.id);
                it != marks.end() && it->second.head_seq >= row.last_seq)
                ++state->coverage.indexed;
        };
        for (const auto& row : app.sessions) cover(row);
        app.scan_cold(cover);
        state->coverage.catalog = state->coverage_ids.size();
        if (candidates.empty()) return;
        state->backfill_running = true;
        state->coverage.running = true;
        state->coverage.done = 0;
        state->coverage.total = candidates.size();
    }
    std::shared_ptr<api::Client> client = app.client;
    const std::uint64_t epoch = api::disk_cache::epoch();
    std::thread([state, client, epoch, candidates = std::move(candidates)] {
        struct Round {
            std::mutex mu;
            int failures = 0;
            bool remint_used = false;
            bool abandoned = false;
            std::string abandoned_with;
            int read_cleanly = 0;
            int read_nothing = 0;
        };
        const auto round = std::make_shared<Round>();
        std::atomic<std::size_t> next{0};
        std::atomic<std::size_t> done{0};
        const auto worker = [&] {
            while (true) {
                {
                    std::lock_guard<std::mutex> lock(round->mu);
                    if (round->abandoned) return;
                }
                const std::size_t at = next.fetch_add(1);
                if (at >= candidates.size()) return;
                std::this_thread::sleep_for(std::chrono::duration<double>(
                    api::warm::kPolitenessSecs));
                const api::warm::BackfillCandidate& s = candidates[at];
                const std::uint64_t from =
                    api::disk_cache::search_digest_cursor(s.id);
                if (api::disk_cache::epoch() != epoch) return;
                auto harvest = client->read_search_text(
                    s.id, from, api::warm::kMaxEventsPerSession);
                if (api::disk_cache::epoch() != epoch) return;
                if (!harvest.ok) {
                    api::warm::BackfillStep step;
                    {
                        std::lock_guard<std::mutex> lock(round->mu);
                        // A barren refusal is not evidence about the round.
                        if (!harvest.value.barren) ++round->failures;
                        step = api::warm::backfill_step(
                            harvest.value.auth_failure, round->failures,
                            round->remint_used);
                        if (step == api::warm::BackfillStep::RemintAndRetry)
                            round->remint_used = true;
                        if (step == api::warm::BackfillStep::AbandonRound) {
                            round->abandoned = true;
                            round->abandoned_with = harvest.error;
                        }
                    }
                    if (step == api::warm::BackfillStep::RemintAndRetry) {
                        client->refresh_credential();
                        harvest = client->read_search_text(
                            s.id, from, api::warm::kMaxEventsPerSession);
                        if (!harvest.ok) {
                            std::lock_guard<std::mutex> lock(round->mu);
                            if (!harvest.value.barren) ++round->failures;
                            if (round->failures >= api::warm::kBackfillMaxFailures) {
                                round->abandoned = true;
                                round->abandoned_with = harvest.error;
                            }
                        }
                    }
                    if (!harvest.ok) {
                        if (harvest.value.barren) {
                            std::lock_guard<std::mutex> lock(state->mu);
                            state->barren[s.id] =
                                std::max(s.last_seq, state->barren[s.id]);
                        }
                        done.fetch_add(1);
                        continue;
                    }
                }
                {
                    std::lock_guard<std::mutex> lock(round->mu);
                    round->failures = 0;
                }
                if (!harvest.value.answered) {
                    // The ask is remembered, or this session is a
                    // candidate again on the very next poll. Not a digest:
                    // claiming coverage that does not exist is worse.
                    std::lock_guard<std::mutex> lock(state->mu);
                    state->barren[s.id] = std::max(s.last_seq, state->barren[s.id]);
                } else {
                    {
                        std::lock_guard<std::mutex> lock(round->mu);
                        ++round->read_cleanly;
                        if (harvest.value.text.empty()) ++round->read_nothing;
                    }
                    if (api::disk_cache::epoch() != epoch) return;
                    api::disk_cache::record_search_digest(
                        s.admission_row(), harvest.value.text, harvest.value.cursor,
                        harvest.value.complete
                            ? s.last_seq
                            : static_cast<std::int64_t>(harvest.value.cursor));
                }
                // A journal read is megabytes of JSON the digest doesn't
                // keep. Returning its pages keeps a long backfill from
                // sizing footprint by the largest thread it ever read.
                malloc_zone_pressure_relief(nullptr, 0);
                const std::size_t finished = done.fetch_add(1) + 1;
                std::lock_guard<std::mutex> lock(state->mu);
                state->coverage.done = finished;
            }
        };
        std::vector<std::thread> workers;
        for (int i = 0; i < api::warm::kBackfillConcurrency; ++i)
            workers.emplace_back(worker);
        for (auto& w : workers) w.join();
        std::lock_guard<std::mutex> lock(state->mu);
        state->backfill_running = false;
        state->coverage.running = false;
        state->read_nothing =
            round->read_nothing == round->read_cleanly ? round->read_nothing : 0;
        state->coverage.read_nothing = state->read_nothing;
        {
            const auto marks = api::disk_cache::search_digest_marks();
            state->coverage.indexed = 0;
            for (const auto& id : state->coverage_ids)
                if (marks.count(id) != 0) ++state->coverage.indexed;
        }
        if (!round->abandoned) {
            state->abandoned_rounds = 0;
            state->abandoned_at.reset();
            state->next_attempt.reset();
            state->last_failure.clear();
        } else {
            ++state->abandoned_rounds;
            state->last_failure = round->abandoned_with;
            state->abandoned_at = steady_now();
            state->next_attempt = *state->abandoned_at +
                                  api::warm::round_backoff(state->abandoned_rounds);
        }
        state->coverage.next_attempt = state->next_attempt;
        state->coverage.last_failure = state->last_failure;
    }).detach();
}

// Chats a bridge imported while the app was already open.
//
// `make muse` doesn't wait for its import any more, so the window comes up
// on whatever the store already held and the fresh chats land in that
// directory seconds later. Nothing else here would notice them in time:
// the catalog feed speaks only for the primary backend, and behind a live
// feed the poll that would have caught them stands ten minutes out.
//
// One stat sweep a second, which measured 0.1 ms over twenty-three chats
// and reads no transcript. A moved chat asks for one catalog read, and a
// moved chat somebody has open takes the ordinary live-refetch path, so
// the transcript reconciles in place instead of being replaced under the
// reader's scroll position. Hidden tabs keep their fifteen-second
// catch-up. The client's own writes never appear here, which is what
// stops a streaming reply -- saved every two seconds -- from asking for a
// catalog read each time it does.
void LoaderSystem::drive_local_store(AppComponent& app) {
    if (!app.client || app.listPending) return;
    const double now = steady_now();
    if (now - app.lastLocalStoreCheck < 1.0) return;
    app.lastLocalStoreCheck = now;
    const std::vector<std::string> moved = app.client->local_store_changes();
    if (moved.empty()) return;
    app.requestListRefresh = true;
    for (const std::string& id : moved)
        if (const auto held = app.liveSubs.find(id); held != app.liveSubs.end())
            held->second.dirty->store(true);
}

void LoaderSystem::drive_live_events(AppComponent& app) {
    if (!app.client) return;
    const auto now = std::chrono::steady_clock::now();
    for (auto& [id, ls] : app.liveSubs) {
        if (!ls.refusalSeen) {
            std::string why;
            {
                std::lock_guard<std::mutex> lock(*ls.refusalMu);
                why = *ls.refusal;
            }
            if (!why.empty()) {
                ls.refusalSeen = true;
                app.note_transcript_fetch_failure(id, why, true);
            }
        }
        // Is a reader looking at it? (ecs LiveSub: what an event costs
        // depends on this.)
        ls.shown = false;
        for (std::size_t paneIndex = 0; paneIndex < app.active_pane_count(); ++paneIndex)
            if (app.panes[paneIndex].selectedId == id) ls.shown = true;
        ls.shownFlag->store(ls.shown);
        // 1) Kick a refetch when this thread's worker flagged activity,
        //    it's not already fetching, and it is due: shown, past the
        //    debounce or just come on screen; hidden, past the catch-up.
        // A turn this client is streaming does not also refetch itself.
        // The socket is already delivering the reply into the live
        // bubble, and the durable rows behind it would arrive as a
        // second copy of the same words, in pieces, under the first.
        // The dirty flag stays up, so the refetch the turn owes at the
        // end still happens -- that is when thinking and tool rows land
        // in their real places.
        const bool streamingThis =
            app.streamActive && app.streamSessionId == id;
        const bool due = ls.refetch_due(now) && !streamingThis;
        ls.wasShown = ls.shown;
        if (due) {
            ls.dirty->store(false);
            ls.lastRefetch = now;
            // The feed carries the row by itself. Without it, any
            // subscribed thread's activity asks for the catalog --
            // the focused pane used to be the only one that could,
            // so a split's other half and a background tab moved in
            // the transcript while their sidebar rows stood still.
            // Event reads still stand at least fifteen seconds
            // apart, globally: six walks in forty seconds is what a
            // fleet that spawns sub-agents did to the reference
            // before it learned this.
            if (!app.catalogFeed->live.load() &&
                steady_now() - app.lastEventRefresh >= 15) {
                app.lastEventRefresh = steady_now();
                app.requestListRefresh = true;
            }
            std::shared_ptr<api::Client> c = app.client;
            std::string sid = id;
            ls.askLoadStamp = app.next_ask_load_stamp();
            // Resume from the newest row held: the pane's, else the
            // cached copy's. Only a thread held nowhere asks for a window.
            std::uint64_t since = 0;
            for (std::size_t paneIndex = 0;
                 paneIndex < app.active_pane_count(); ++paneIndex) {
                const Pane& pane = app.panes[paneIndex];
                if (pane.openSession && pane.selectedId == id &&
                    pane.openSession->summary.id == id)
                    since = model::newest_seq(pane.openSession->messages);
            }
            if (since == 0)
                if (const api::Session* held = app.transcriptCache.peek(id))
                    since = model::newest_seq(held->messages);
            ls.future = std::async(std::launch::async, [c, sid, since] {
                return c->get_session_since(sid, since, kMessagesWindow);
            });
            ls.pending = true;
        }
        // 2) Service a completed background refetch: write to disk cache
        //    always; swap into the view only if this is the open thread.
        if (ls.pending && ls.future.valid() &&
            ls.future.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready) {
            auto r = ls.future.get();
            ls.pending = false;
            if (!r.ok)
                app.note_transcript_fetch_failure(id, r.error, r.refused);
            // Kicked before the send, landed during it: same rule as the
            // kick above, and the thread stays dirty for the end.
            if (streamingThis) ls.dirty->store(true);
            if (r.ok && !streamingThis) {
                app.clear_transcript_fetch_failure(id);
                bool landedOnPane = false;
                for (std::size_t paneIndex = 0; paneIndex < app.active_pane_count(); ++paneIndex) {
                    const Pane& pane = app.panes[paneIndex];
                    if (pane.selectedId == r.value.summary.id && !pane.loadingOlder) landedOnPane = true;
                }
                // Hidden: fold the reply (a resume, so maybe only the new
                // rows) into the cached copy and keep THAT -- writing the
                // reply alone would replace a thread with its tail. A pane
                // that shows it keeps and persists its own copy below.
                if (!landedOnPane) {
                    if (const api::Session* held = app.transcriptCache.peek(id)) {
                        api::Session merged = *held;
                        model::reconcile_transcript(merged.messages, std::move(r.value.messages));
                        merged.summary = r.value.summary;
                        merged.pending_asks = r.value.pending_asks;
                        merged.plan = r.value.plan;
                        merged.goal = r.value.goal;
                        merged.sub_agents = r.value.sub_agents;
                        merged.halted = r.value.halted;
                        merged.halted_by = r.value.halted_by;
                        merged.halted_reason = r.value.halted_reason;
                        app.transcriptCache.put(merged);
                        save_and_trim(app, merged);
                    } else {
                        save_and_trim(app, r.value);
                        app.transcriptCache.put(r.value);
                    }
                }
                for (std::size_t paneIndex = 0;
                     paneIndex < app.active_pane_count(); ++paneIndex) {
                    Pane& pane = app.panes[paneIndex];
                    if (pane.selectedId != r.value.summary.id ||
                        pane.loadingOlder)
                        continue;
                    api::Session fresh = r.value;
                    prune_settled_stream(app, pane, fresh);
                    reconcile_optimistic(pane, fresh);
                    apply_local_overlay(fresh.summary);
                    adopt_attach_brakes(app, fresh, /*authoritative=*/true);
                    adopt_attach_asks(app, fresh, /*authoritative=*/true,
                                      ls.askLoadStamp);
                    land_refetch(pane, std::move(fresh));
                    app.transcriptCache.put(*pane.openSession);
                    save_and_trim(app, *pane.openSession);
                    pane.transcriptState = LoadState::Loaded;
                    pane.transcriptError.clear();
                }
            }
        }
    }
}

void LoaderSystem::sync_subscriptions(AppComponent& app) {
    if (!app.client || (!app.client->supports_events() &&
                        app.backendSettings.chat_providers.empty())) {
        reap_all(app);
        app.openThreadLive = false;
        return;
    }
    // A backend with no live events still keeps pool entries for the chats
    // that live in local files, below. Their entries hold no socket and no
    // worker; they exist so a bridge's import can refetch an open chat the
    // one way this app refetches anything.
    // Collect the set of currently-open tab session ids. A PREVIEW tab is
    // deliberately left out: a preview is a look at what the thread said
    // when you opened it, and holding a live subscription open behind every
    // row you glanced at is exactly the cost the preview is there to avoid.
    // Keeping the tab (a second click) subscribes it on the next tick.
    std::set<std::string> keptOpenIds;
    bool selectedIsPreview = false;
    if (auto* strip = find_singleton<TabStripComponent>()) {
        for (auto tabId : strip->tabOrder) {
            auto opt = afterhours::EntityHelper::getEntityForID(tabId);
            if (opt.valid() && opt->has<Tab>()) {
                const auto& tab = opt->get<Tab>();
                // A reserved id names a surface or a New Conversation
                // panel, not a thread the backend has. The transcript
                // path already refused to fetch one; this pool didn't,
                // so a fresh + dialed /sessions/new:.../events and the
                // catch-up behind it asked for its messages too.
                if (tab.sessionId.empty() || model::is_reserved_tab(tab.sessionId)) continue;
                if (!tab.keptOpen) {
                    if (tab.sessionId == app.pane().selectedId)
                        selectedIsPreview = true;
                    continue;
                }
                keptOpenIds.insert(tab.sessionId);
            }
        }
    }
    if (!app.pane().selectedId.empty() && !selectedIsPreview &&
        !model::is_reserved_tab(app.pane().selectedId))
        keptOpenIds.insert(app.pane().selectedId);

    std::vector<std::string> visible;
    visible.reserve(app.active_pane_count());
    for (std::size_t i = 0; i < app.active_pane_count(); ++i)
        visible.push_back(app.panes[i].selectedId);
    const auto hot = app.transcriptCache.live_hot_set(keptOpenIds, visible);
    std::set<std::string> openIds;
    for (const std::string& id : hot)
        if ((app.client_for(id) && app.client_for(id)->supports_events()) ||
            api::chat_provider::is_id(id))
            openIds.insert(id);
    // A local chat a reader can see stands in the pool even as a preview.
    // The preview rule above is about not holding a socket behind a row
    // somebody glanced at; this entry holds no socket, and without it an
    // import landing while the chat is on screen updates its sidebar row
    // and leaves the transcript in front of the reader stale.
    for (const std::string& id : visible)
        if (api::chat_provider::is_id(id)) openIds.insert(id);

    // Reap subscriptions whose tab closed (detach so stop()/join is off the
    // UI thread — the blocking SSE read can sit up to the read timeout).
    for (auto it = app.liveSubs.begin(); it != app.liveSubs.end();) {
        if (openIds.count(it->first) == 0) {
            if (it->second.sub) {
                std::thread([sub = std::move(it->second.sub)]() mutable {
                    sub->stop();
                    sub.reset();
                }).detach();
            }
            it = app.liveSubs.erase(it);
        } else {
            ++it;
        }
    }
    // Open subscriptions for open tabs that don't have one yet.
    for (const auto& id : openIds) {
        if (app.liveSubs.count(id)) continue;
        AppComponent::LiveSub ls;
        std::shared_ptr<std::atomic<bool>> dirty = ls.dirty;
        std::atomic<long long>* stamp = &app.lastEventMs;
        std::shared_ptr<std::atomic<bool>> shown = ls.shownFlag;
        std::shared_ptr<std::atomic<bool>> dead = ls.dead;
        std::shared_ptr<std::mutex> refusalMu = ls.refusalMu;
        std::shared_ptr<std::string> refusal = ls.refusal;
        api::EventSink sink;
        // Worker-thread callback: flip THIS thread's dirty flag, and stamp
        // the last-event time (which wakes a frame) only for a thread a
        // reader can see. Never touches the ECS (thread-safe).
        sink.on_activity = [dirty, stamp, shown](const std::string&) {
            dirty->store(true);
            if (!shown->load()) return;
            stamp->store(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
        };
        sink.on_error = [dead](const std::string&) { dead->store(true); };
        sink.on_refusal = [dead, refusalMu, refusal, stamp](
                              const std::string& why) {
            {
                std::lock_guard<std::mutex> lock(*refusalMu);
                *refusal = why;
            }
            dead->store(true);
            stamp->store(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
        };
        // A local chat has nobody to subscribe to. drive_local_store flips
        // the same dirty flag a socket worker would, and openThreadLive
        // still needs a real subscription, so the live dot never claims a
        // connection this chat hasn't got.
        if (app.client_for(id) && app.client_for(id)->supports_events())
            ls.sub = app.client->subscribe_events(id, std::move(sink));
        // A hidden tab's first catch-up is 15 s out (it was just loaded);
        // a shown one's first event still refetches at once.
        ls.subscribedAt = std::chrono::steady_clock::now();
        app.liveSubs.emplace(id, std::move(ls));
    }
    // The open thread is "live" iff it has an active subscription.
    app.openThreadLive =
        !app.pane().selectedId.empty() && app.liveSubs.count(app.pane().selectedId) &&
        app.liveSubs.at(app.pane().selectedId).sub != nullptr &&
        !app.liveSubs.at(app.pane().selectedId).dead->load();
}

void LoaderSystem::drive_stream(AppComponent& app) {
    // --- START: the rows first, then the worker ---
    // send_message_streaming() still runs off the UI thread -- on it, the
    // whole app beach-balls for the length of the turn. What changed is
    // that the worker no longer keeps what it hears to itself.
    if (app.requestStream && !app.streamActive &&
        !app.streamCollecting && app.client &&
        !app.requestStream->target.session_id.empty()) {
        api::OutgoingMessage message = std::move(*app.requestStream);
        const std::string id = message.target.session_id;
        app.requestStream.reset();
        const bool fromOutbox = claim_outbox_dispatch(app, id, message);
        api::disk_cache::outbox_begin_delivery_async(id, message);
        const int ownerIndex = app.clamp_pane(message.target.pane_index);
        Pane& streamPane = app.panes[static_cast<std::size_t>(ownerIndex)];
        const bool here = streamPane.openSession &&
                          streamPane.openSession->summary.id == id;

        app.streamActive = true;
        app.streamCollecting = true;
        app.streamSessionId = id;
        app.streamPendingMessage = message;
        app.streamPendingSession = id;
        app.streamPaneIndex = ownerIndex;
        app.streamPhase = AppComponent::StreamPhase::Thinking;
        app.streamStartedAt = capture_clock::now();
        app.streamBuffer.clear();
        app.streamQueue = std::make_shared<model::StreamQueue>();
        app.streamTextDrained = 0;
        app.streamHasText = false;
        app.streamAccepted = false;
        app.streamActivity.clear();
        app.streamCollected.reset();
        app.streamBaseTailId =
            here && !streamPane.openSession->messages.empty()
                ? streamPane.openSession->messages.back().id
                : std::string();
        const std::string key = message.local_id.empty()
                                    ? id + "-" +
                                          std::to_string(app.streamStartedAt)
                                    : message.local_id;
        app.streamUserId = "__stream_user__:" + key;
        app.streamLiveId = "__stream_live__:" + key;
        // A retry takes over the bubble already holding its words rather
        // than painting the prompt a second time.
        if (here && fromOutbox) {
            std::string adopted;
            if (adopt_local_bubble(streamPane, message, adopted))
                app.streamUserId = adopted;
        }
        hanabi::test_hooks::rearm_stream_demo();
        if (here) {
            ensure_stream_rows(app, streamPane);
            hanabi::send_diag::mark("bubble");
            streamPane.scrollBottomPending = id;
            sync_stream_transcript(app, ownerIndex);
        }
        app.transfer = std::make_shared<AppComponent::TransferShared>();
        std::shared_ptr<AppComponent::TransferShared> transfer = app.transfer;
        std::shared_ptr<model::StreamQueue> queue = app.streamQueue;
        std::shared_ptr<api::Client> c = app.client;
        app.streamCollectFuture = std::async(
            std::launch::async, [c, id, message, transfer, queue]() {
                AppComponent::StreamCollected out;
                api::StreamSink sink;
                sink.on_delta = [queue](const std::string& d) {
                    queue->push({model::StreamItem::Kind::Text, d, "", 0});
                };
                sink.on_done = [&out](const api::Message& m) {
                    out.finalMsg = m;
                };
                sink.on_failure = [&out](const api::SendFailure& failure) {
                    out.error = failure.message;
                    out.failureKind = failure.kind;
                };
                sink.on_upload = [transfer](const api::UploadProgress& p) {
                    transfer->phase.store(static_cast<int>(p.phase));
                    transfer->fileIndex.store(p.file_index);
                    transfer->fileCount.store(p.file_count);
                    transfer->sentBytes.store(p.sent_bytes);
                    transfer->totalBytes.store(p.total_bytes);
                };
                sink.on_accepted = [&out, queue](std::uint64_t input) {
                    out.acceptedInput = input;
                    queue->push({model::StreamItem::Kind::Accepted, "", "",
                                 input});
                };
                sink.is_cancelled = [transfer] { return transfer->cancel.load(); };
                sink.on_event = [&out, transfer, queue](const api::StreamEvent& ev) {
                    // Reasoning and tool calls are what the turn is doing
                    // between its words. They used to be dropped here, so
                    // a turn that spent minutes in tools looked stalled.
                    if (ev.kind == api::StreamEventKind::Thinking)
                        queue->push({model::StreamItem::Kind::Thinking,
                                     ev.payload, "", 0});
                    if (ev.kind == api::StreamEventKind::ToolCall)
                        queue->push({model::StreamItem::Kind::ToolCall,
                                     ev.payload, "", 0});
                    if (ev.kind == api::StreamEventKind::AsksChanged)
                        out.asksJson = ev.payload;
                    if (ev.kind == api::StreamEventKind::ModelFallback) {
                        out.servingModel = ev.payload;
                        out.servingFallback = true;
                    }
                    if (ev.kind == api::StreamEventKind::ModelPinned) {
                        out.servingModel = ev.payload;
                        out.servingFallback = false;
                    }
                    if (ev.kind == api::StreamEventKind::HaltChanged)
                        out.ownHalted = ev.payload == "halted";
                    if (ev.kind == api::StreamEventKind::ControlModesChanged) {
                        const auto p = nlohmann::json::parse(
                            ev.payload, nullptr, false);
                        out.controlModesSeen = true;
                        out.controlModesUnreadable =
                            !p.is_object() ||
                            (p.contains("unreadable") &&
                             p["unreadable"].is_boolean() &&
                             p["unreadable"].get<bool>());
                        out.controlModes.reset();
                        if (p.is_object() && p.contains("to") && p["to"].is_array()) {
                            std::vector<std::string> modes;
                            for (const auto& mode : p["to"])
                                if (mode.is_string())
                                    modes.push_back(mode.get<std::string>());
                                else
                                    out.controlModesUnreadable = true;
                            if (!out.controlModesUnreadable) out.controlModes = modes;
                        }
                    }
                    // The summarizer's liveness signal goes straight to
                    // the shared atomics: the frame reads them while this
                    // turn is still open, which is the only time the
                    // running divider means anything. A re-stage keeps
                    // the fields it omits.
                    if (ev.kind == api::StreamEventKind::Compacting) {
                        const auto p = nlohmann::json::parse(
                            ev.payload, nullptr, false);
                        if (p.is_object()) {
                            if (p.contains("started_at_unix_ms") &&
                                p["started_at_unix_ms"].is_number_integer())
                                transfer->compactStartedAtMs.store(
                                    p["started_at_unix_ms"].get<std::int64_t>());
                            if (p.contains("output_tokens") &&
                                p["output_tokens"].is_number_integer())
                                transfer->compactOutputTokens.store(
                                    p["output_tokens"].get<std::int64_t>());
                        }
                        transfer->compacting.store(true);
                    }
                    if (ev.kind == api::StreamEventKind::Compacted) {
                        model::StreamItem marker;
                        marker.kind = model::StreamItem::Kind::Compaction;
                        const auto p = nlohmann::json::parse(
                            ev.payload, nullptr, false);
                        if (p.is_object()) {
                            if (p.contains("id") && p["id"].is_string())
                                marker.id = p["id"].get<std::string>();
                            if (p.contains("summary") &&
                                p["summary"].is_string())
                                marker.text =
                                    p["summary"].get<std::string>();
                        } else {
                            marker.text = ev.payload;
                        }
                        queue->push(std::move(marker));
                        transfer->compacting.store(false);
                    }
                    if (ev.kind == api::StreamEventKind::CompactionRetracted)
                        transfer->compacting.store(false);
                    if (ev.kind == api::StreamEventKind::CompactRequested) {
                        transfer->compactQueued.store(true);
                        const auto p = nlohmann::json::parse(ev.payload, nullptr, false);
                        if (p.is_object() && p.contains("idempotency_key") &&
                            p["idempotency_key"].is_string())
                            out.compactRequestKeys.emplace_back(
                                p["idempotency_key"].get<std::string>(),
                                p.contains("seq") && p["seq"].is_number_integer()
                                    ? p["seq"].get<std::int64_t>()
                                    : 0);
                    }
                    if (ev.kind == api::StreamEventKind::CompactApplied) {
                        transfer->compactQueued.store(false);
                        const auto p = nlohmann::json::parse(ev.payload, nullptr, false);
                        out.compactAppliedRequests.push_back(
                            p.is_object() && p.contains("request") &&
                                    p["request"].is_number_integer()
                                ? p["request"].get<std::int64_t>()
                                : 0);
                    }
                };
                api::disk_cache::flush_draft_writes();
                hanabi::send_diag::mark("worker");
                c->send_message_streaming(id, message, sink);
                return out;
            });
    }

    if (!app.streamActive) return;
    // The worker's answer, held until the queue in front of it drains.
    if (app.streamCollecting && app.streamCollectFuture.valid() &&
        app.streamCollectFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        app.streamCollected = app.streamCollectFuture.get();
        app.streamCollecting = false;
    }
    if (app.streamDemoHold) return;
    const int ownerIndex = app.clamp_pane(app.streamPaneIndex);
    Pane& streamPane = app.panes[static_cast<std::size_t>(ownerIndex)];
    // The thread may not be on screen in its pane any more. The reply
    // still accumulates; the rows come back when the reader does.
    const bool here = ensure_stream_rows(app, streamPane);

    // --- DRAIN what the worker has heard ---
    // Screenshot affordance: HANABI_STREAM_DEMO_MAXTOKENS=<K> holds the
    // drain after K text deltas so a capture can photograph a genuine
    // mid-stream bubble. Activity in front of the held delta still
    // lands, so K=0 shows the thinking or tool row the turn reached.
    // Ignored when unset, and a real frame drains the whole queue.
    static const bool kDemoCapSet = [] {
        const char* v = std::getenv("HANABI_STREAM_DEMO_MAXTOKENS");
        return v && *v;
    }();
    static const size_t kDemoCap = []() -> size_t {
        if (const char* v = std::getenv("HANABI_STREAM_DEMO_MAXTOKENS");
            v && *v) {
            long n = std::atol(v);
            if (n >= 0) return static_cast<size_t>(n);
        }
        return 0;
    }();
    const std::size_t budget =
        kDemoCapSet && !hanabi::test_hooks::stream_demo_released()
            ? (kDemoCap > app.streamTextDrained
                   ? kDemoCap - app.streamTextDrained
                   : 0)
            : std::numeric_limits<std::size_t>::max();
    bool changed = false;
    bool structural = false;
    if (app.streamQueue) {
        for (model::StreamItem& item : app.streamQueue->take(budget)) {
            using Kind = model::StreamItem::Kind;
            if (!app.streamAccepted) {
                // Any reply evidence refutes "sending". Some backends
                // name the durable input only at the end, and the mock
                // did, so waiting for Accepted left Sending under a
                // reply the reader was already watching arrive.
                app.streamAccepted = true;
                app.requestListRefresh = true;
                if (here) {
                    if (const auto at =
                            find_stream_row(streamPane, app.streamUserId)) {
                        streamPane.openSession->messages[*at].sync =
                            api::SyncState::Synced;
                        streamPane.note_transcript_update(*at);
                        structural = true;
                    }
                }
            }
            switch (item.kind) {
                case Kind::Text:
                    app.streamBuffer += item.text;
                    ++app.streamTextDrained;
                    app.streamHasText = true;
                    app.streamActivity.clear();
                    changed = true;
                    break;
                case Kind::Thinking:
                    // Reasoning itself lands as its own durable row on
                    // the refetch, with the setting that governs it.
                    // Here it is the fact that the turn is working.
                    if (!app.streamActivity.empty()) changed = true;
                    app.streamActivity.clear();
                    break;
                case Kind::ToolCall:
                    app.streamActivity = stream_tool_label(item.text);
                    changed = true;
                    break;
                case Kind::Accepted:
                    if (here && item.input != 0) {
                        if (const auto at =
                                find_stream_row(streamPane, app.streamUserId)) {
                            api::Message& user =
                                streamPane.openSession->messages[*at];
                            user.id = std::to_string(item.input);
                            user.sync = api::SyncState::Synced;
                            app.streamUserId = user.id;
                            streamPane.note_transcript_update(*at);
                            structural = true;
                        }
                    }
                    break;
                case Kind::Compaction:
                    // Between the echo and the reply, where the server
                    // journaled it, and under the server's own id so the
                    // refetch finds it in place.
                    if (here && !find_stream_row(streamPane, item.id)) {
                        api::Message marker;
                        marker.id = item.id.empty()
                                        ? "__stream_compaction__:" +
                                              app.streamLiveId
                                        : item.id;
                        marker.role = api::Role::System;
                        marker.kind = api::EventKind::Compaction;
                        marker.text = item.text;
                        marker.created_at = app.streamStartedAt;
                        const std::size_t at =
                            find_stream_row(streamPane, app.streamLiveId)
                                .value_or(
                                    streamPane.openSession->messages.size());
                        streamPane.openSession->messages.insert(
                            streamPane.openSession->messages.begin() +
                                static_cast<std::ptrdiff_t>(at),
                            std::move(marker));
                        streamPane.note_transcript_reset();
                        structural = true;
                    }
                    break;
            }
        }
    }
    app.streamPhase = app.streamHasText
                          ? AppComponent::StreamPhase::Streaming
                          : AppComponent::StreamPhase::Thinking;
    if (here) {
        app.streamMsgIndex =
            find_stream_row(streamPane, app.streamLiveId).value_or(0);
        if (changed || structural) {
            streamPane.openSession->messages[app.streamMsgIndex].text =
                app.streamBuffer;
            streamPane.note_transcript_update(app.streamMsgIndex);
            if (structural)
                sync_stream_transcript(app, ownerIndex);
            else
                sync_stream_message(app, ownerIndex, app.streamMsgIndex);
        }
    }

    if (app.streamCollected &&
        (!app.streamQueue || app.streamQueue->pending() == 0))
        finish_stream(app);
}

void LoaderSystem::finish_stream(AppComponent& app) {
    AppComponent::StreamCollected got = std::move(*app.streamCollected);
    app.streamCollected.reset();
    const std::string id = app.streamSessionId;
    api::OutgoingMessage message = app.streamPendingMessage;
    const int ownerIndex = app.clamp_pane(app.streamPaneIndex);
    Pane& streamPane = app.panes[static_cast<std::size_t>(ownerIndex)];
    const bool here = streamPane.openSession &&
                      streamPane.openSession->summary.id == id;

    const bool accepted = got.acceptedInput != 0 || got.error.empty();
    if (got.servingModel && here) {
        auto& m = streamPane.openSession->model;
        if (got.servingFallback) {
            if (m.requested.empty()) m.requested = m.serving;
            m.serving = *got.servingModel;
            m.fallback = true;
        } else {
            m.requested = got.servingModel->empty() ? m.harness_default
                                                    : *got.servingModel;
            m.serving = m.requested;
            m.fallback = false;
        }
    }
    if (got.ownHalted && here) {
        streamPane.openSession->halted = *got.ownHalted;
        app.halt_observed(id,
                          hanabi::halt::Observation::from_state(
                              id, streamPane.openSession->halted,
                              streamPane.openSession->halted_by,
                              streamPane.openSession->halted_reason),
                          hanabi::halt::Serializer::Source::Frame);
    }
    if (got.controlModesSeen) {
        app.apply_control_modes(
            id, {got.controlModes, got.controlModesUnreadable});
        if (disk_cache_enabled(app))
            api::disk_cache::note_control_modes(
                id, got.controlModes, got.controlModesUnreadable);
    }
    const bool restoreDraft =
        got.failureKind == api::SendFailureKind::Cancelled ||
        got.failureKind == api::SendFailureKind::Rejected;
    if (accepted) {
        // The turn changed the thread's age, preview and state.
        // The transcript refetch owed below doesn't carry the
        // catalog, so without this the sidebar waited for a poll.
        app.requestListRefresh = true;
        api::disk_cache::outbox_remove_message_async(id, message.local_id);
        app.outboxRetry.confirmed(id, message);
        release_sent_attachments(message, here ? &streamPane : nullptr);
    } else if (restoreDraft) {
        api::disk_cache::outbox_remove_message_async(id, message.local_id);
        app.outboxRetry.confirmed(id, message);
        const std::string notice =
            got.failureKind == api::SendFailureKind::Cancelled
                ? "Upload cancelled. Your draft is unchanged."
                : got.error;
        restore_to_composer(ownerIndex, id, message, notice);
        // The reason has to be drawn somewhere. It used to go only
        // to transcriptError, which the pane reads when the whole
        // transcript failed to load, so a refused upload restored
        // the draft in silence and looked like a send that had
        // simply not happened. The composer's notice channel is
        // where a refused create already says its piece.
        app.composerRestore.target =
            api::OutgoingTarget{ownerIndex, id, id};
        app.composerRestore.notice = notice;
        app.composerRestore.offerRetry =
            got.failureKind == api::SendFailureKind::Rejected;
        app.composerRestore.pending = false;
        app.composerRestore.adopted = false;
    } else {
        note_outbox_failure(app, id, message, got.failureKind);
    }
    adopt_turn_asks(app, id, got.asksJson, app.next_ask_load_stamp());
    if (!here) {
        app.queueRefreshOwed.insert(id);
        app.streamPhase = AppComponent::StreamPhase::Idle;
        reset_stream(app, /*keepPhase=*/true);
        return;
    }

    if (!got.error.empty()) {
        streamPane.transcriptError = got.error;
        if (accepted) {
            // Words arrived and then the reply was cut short. The
            // fragment stays, and the reason stands in the composer's
            // notice row rather than only in a transcript error the
            // pane doesn't draw while a transcript is on screen.
            app.composerRestore.target =
                api::OutgoingTarget{ownerIndex, id, id};
            app.composerRestore.notice = got.error;
            app.composerRestore.offerRetry = false;
            app.composerRestore.pending = false;
            app.composerRestore.adopted = false;
        }
        // A reply that never arrived does not keep its bubble. The words
        // the reader sent stay, marked for what became of them.
        erase_stream_row(streamPane, app.streamLiveId);
        if (accepted) {
            if (const auto at = find_stream_row(streamPane, app.streamUserId)) {
                api::Message& user = streamPane.openSession->messages[*at];
                if (got.acceptedInput != 0)
                    user.id = std::to_string(got.acceptedInput);
                user.sync = api::SyncState::Synced;
                streamPane.note_transcript_update(*at);
            }
            app.queueRefreshOwed.insert(id);
        } else if (restoreDraft) {
            erase_stream_row(streamPane, app.streamUserId);
        } else if (const auto at =
                       find_stream_row(streamPane, app.streamUserId)) {
            streamPane.openSession->messages[*at].sync =
                api::SyncState::Failed;
            streamPane.note_transcript_update(*at);
        }
        sync_stream_transcript(app, ownerIndex);
        app.streamPhase = AppComponent::StreamPhase::Idle;
        reset_stream(app, /*keepPhase=*/true);
        return;
    }

    // The stream's compact_requested keys, consumed on the main thread:
    // ours settles the gesture; a foreign key does not.
    for (const auto& [key, seq] : got.compactRequestKeys) {
        (void)seq;
        app.settle_compaction_if_key(streamPane.openSession->summary.id, key);
    }
    // The boundary took a queued compaction up: the pane's copy of the
    // slot is cleared here, on the main thread -- but ONLY when the
    // applied event names THIS slot's request; an older applied event
    // (out of order, or replayed) must not erase a newer queued request.
    for (const std::int64_t req : got.compactAppliedRequests)
        AppComponent::clear_pending_slot_if_applied(*streamPane.openSession, req);

    if (const auto at = find_stream_row(streamPane, app.streamUserId)) {
        api::Message& user = streamPane.openSession->messages[*at];
        if (got.acceptedInput != 0) {
            user.id = std::to_string(got.acceptedInput);
            app.streamUserId = user.id;
        }
        user.attachments = message.attachments;
        if (got.finalMsg.created_at != 0)
            user.created_at = got.finalMsg.created_at;
        user.sync = api::SyncState::Synced;
        streamPane.note_transcript_update(*at);
    }
    std::string settledLiveId;
    const bool replyAlreadyHeld =
        !got.finalMsg.id.empty() &&
        std::any_of(streamPane.openSession->messages.begin(),
                    streamPane.openSession->messages.end(),
                    [&](const api::Message& m) {
                        return m.id == got.finalMsg.id &&
                               m.id != app.streamLiveId;
                    });
    if (replyAlreadyHeld) {
        // A retry of a turn that had already finished: the reply is in
        // the transcript under its durable id, so the live bubble has
        // nothing to become.
        erase_stream_row(streamPane, app.streamLiveId);
    } else if (got.finalMsg.text.empty() && app.streamBuffer.empty()) {
        // A turn that only ran tools, or only raised a card. Its rows
        // arrive on the refetch; an empty bubble is not one of them.
        erase_stream_row(streamPane, app.streamLiveId);
    } else if (const auto at = find_stream_row(streamPane, app.streamLiveId)) {
        api::Message& live = streamPane.openSession->messages[*at];
        live.text = got.finalMsg.text.empty() ? app.streamBuffer
                                              : got.finalMsg.text;
        if (!got.finalMsg.id.empty()) live.id = got.finalMsg.id;
        if (got.finalMsg.created_at != 0)
            live.created_at = got.finalMsg.created_at;
        live.subtitle = got.finalMsg.subtitle;
        live.sync = api::SyncState::Synced;
        settledLiveId = live.id;
        app.streamMsgIndex = *at;
        streamPane.note_transcript_update(*at);
    }
    // Rows the socket named reconcile by id. Rows it did not name are
    // remembered here, so the refetch that carries the real turn can
    // take the preview out in the same breath.
    if (got.finalMsg.id.empty() || got.acceptedInput == 0)
        app.streamSettles.push_back({id, app.streamUserId, settledLiveId,
                                     message.text, app.streamBaseTailId});
    sync_stream_transcript(app, ownerIndex);
    app.transcriptCache.put(*streamPane.openSession);
    app.streamPhase = AppComponent::StreamPhase::Done;
    app.queueRefreshOwed.insert(id);
    reset_stream(app, /*keepPhase=*/true);
}

}  // namespace ecs
