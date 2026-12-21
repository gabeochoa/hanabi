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
#include "surface_tabs.h"
#include "transcript_reconcile.h"
#include "pane_state.h"
#include "tab_model.h"  // model::merge_panes
#include "ui_imports.h"
#include "../native_extras.h"
#include <thread>
#include "synced_preferences_driver.h"

namespace ecs {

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
    static void walk_created_at(AppComponent& app) {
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
    static void adopt_attach_brakes(AppComponent& app, const api::Session& s,
                                    bool authoritative) {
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

    static bool land_refetch(Pane& pane, api::Session fresh) {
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

    static void drive_snooze_custom(AppComponent& app) {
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
        g.supports_inbox_state = app.client && app.client->supports_inbox_state();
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

    static void drive_inbox_state(AppComponent& app) {
        drive_snooze_custom(app);
        app.inbox.drain(app.client, capture_clock::inbox_now(), [&app](const std::string& text) {
            app.raise_toast(text, "", AppComponent::ToastUndo::None);
        });
    }

    static void request_ask_refresh(AppComponent& app, const std::string& id) {
        if (id.empty() || !app.client) return;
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
    // replace the transcript with a version that doesn't contain it yet (Gabe:
    // "shows two checkmarks then disappears until the server responds"). Before
    // swapping, collect any pending-local messages from the CURRENT open
    // session that the incoming `fresh` transcript does NOT already contain (by
    // id AND by text, since the server may assign a new id), and append them so
    // they stay visible until a later refetch includes the real turn.
    static void reconcile_optimistic(const Pane& pane, api::Session& fresh) {
        if (!pane.openSession) return;
        for (const auto& m : pane.openSession->messages) {
            // Any LOCALLY-ORIGINATED message (sync != None) is a candidate: a
            // just-sent bubble is LocalOnly/Persisting/Failed, and even after
            // the server ACKs it (flipped to Synced) the backend may take up to
            // ~30s to include the turn in a refetch — dropping it here made it
            // vanish for that whole window (Gabe: "disappears after 30 seconds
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
    void service_pane(AppComponent& app, Pane& pane) {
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

    void for_each_with(Entity&, AppComponent& app, float dt) override {
        hanabi::prof::Scope _sys("system.loader");
        {
            const auto* strip = find_singleton<TabStripComponent>();
            app.menuOpenAtFrameStart = app.rowMenuOpen || (strip != nullptr && strip->menuOpen);
        }
        app.sync_transcript_cache_limits();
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

        // FEATURE #3 (message queuing) — INTERCEPT. The composer (a render
        // file we don't own) sets requestSendPrompt / requestStreamPrompt
        // directly. If a reply/stream is ALREADY in flight for the open thread,
        // servicing that flag now would either be dropped (a THIRD rapid send
        // overwrites the held second) or interleave. So when the target session
        // is busy, MOVE the pending prompt into the ordered per-session queue
        // and let drive_send_queue() dispatch it FIFO once the current turn
        // finishes. When the session is IDLE the flag falls through untouched
        // to the existing immediate START below (no behavior change for the
        // common single-send case). drive_send_queue only ever re-sets the flag
        // when the session is free, so this intercept never re-captures it.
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

        const auto queue_if_busy = [&](std::optional<api::OutgoingMessage>& request) {
            if (!request || request->target.session_id.empty() ||
                !app.sending_for(request->target.session_id))
                return;
            const std::string id = request->target.session_id;
            // A backend that holds its own queue gets the message now, at
            // the boundary the composer stamped. Only a backend with no
            // queue keeps the old local list.
            if (app.client && app.client->supports_server_queue()) {
                app.send_to_queue(std::move(*request));
            } else {
                api::disk_cache::outbox_add_async(id, *request);
                app.enqueue_send(id, std::move(*request));
            }
            request.reset();
        };
        queue_if_busy(app.requestStream);
        queue_if_busy(app.requestSend);

        drive_inbox_state(app);

        // --- Session list ---
        if (app.requestListRefresh && !app.listPending) {
            app.requestListRefresh = false;
            app.listPending = true;
            app.lastCatalogReadBegan = steady_now();
            app.inbox.launch_read(app.client);
            // STALE-WHILE-REVALIDATE: if we don't have a list yet, paint the
            // last-known list from disk IMMEDIATELY so a slow-network launch
            // shows the sidebar + Home instantly instead of a "Loading…" wall.
            // The async fetch below still runs and swaps in fresh data when it
            // arrives. Only prime once (when the in-memory list is empty).
            if (app.sessions.empty()) {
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
                    // sessions is provably non-empty here (loaded from a
                    // !cached->empty() cache), so no re-check needed.
                    if (app.pane().selectedId.empty())
                        app.pane().requestOpenId = app.sessions.front().id;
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
                    // out of the archive (kt-vzgj): read against the rows
                    // this client already had, before they are replaced.
                    std::vector<std::string> woken;
                    if (!app.sessions.empty()) {
                        std::unordered_map<std::string, const api::SessionSummary*> before;
                        before.reserve(app.sessions.size());
                        for (const auto& s : app.sessions) before.emplace(s.id, &s);
                        for (const auto& s : r.value)
                            if (const auto b = before.find(s.id);
                                b != before.end() && model::wakes_from_archive(*b->second, s))
                                woken.push_back(s.id);
                    }
                    app.replace_sessions(std::move(r.value));
                    // The same single writer a hand Unarchive goes through
                    // (the overlay, Settings, and the server write), and no
                    // toast: routine automatic activity is not announced.
                    for (const auto& id : woken) {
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
                    // Persist the fresh list for the next launch's instant paint.
                    if (disk_cache_enabled(app))
                        api::disk_cache::save_sessions_async(
                            app.attachRefusals.empty()
                                ? app.sessions
                                : app.catalog_without_refusals());
                    // Nothing auto-opens here. The loader used to fetch the
                    // first session whenever nothing was selected, so a
                    // fresh launch drew Home under an empty strip while a
                    // thread nobody chose sat open behind it -- selected,
                    // subscribed, and the target of chords aimed at a tab
                    // that didn't exist. Restore opens what the reader left;
                    // Home is what's on screen until they pick something.
                    // Screenshot affordance: HANABI_STREAM_DEMO forces the
                    // first thread OPEN in the Chat transcript so a headless
                    // capture has an openSession for the composer's stream demo
                    // to fire into (main.cpp's wait/capture path doesn't open a
                    // tab on its own). Mirrors HANABI_VIEW; ignored when unset;
                    // no network (the mock resolves the transcript from cache).
                    if (const char* d = std::getenv("HANABI_STREAM_DEMO");
                        d && *d && !app.sessions.empty()) {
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
                    if (app.sessions.empty())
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
                    if (!app.sessions.empty() && !app.listFailureNoticed) {
                        app.listFailureNoticed = true;
                        // Signed out reads as signed out, never as a status
                        // code (kt-qu8m); other failures keep their words.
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
            if (app.groupCount > 1)
                app.requestSplitClose = true;
            else
                app.requestTile = model::TileRequest::SplitRight;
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
        std::optional<api::OutgoingMessage>* steerRequest =
            app.requestStream ? &app.requestStream
                              : (app.requestSend ? &app.requestSend : nullptr);
        if (steerRequest != nullptr && app.should_steer((*steerRequest)->target) &&
            !app.steerPending) {
            api::OutgoingMessage message = std::move(**steerRequest);
            const std::string id = message.target.session_id;
            app.requestStream.reset();
            app.requestSend.reset();
            // The composer already stamped the boundary; running is not
            // a reason to interrupt any more. A backend with its own
            // queue takes the message there, where it draws as a card
            // until the run reads it -- not as a bubble it hasn't earned.
            if (app.client->supports_server_queue()) {
                app.send_to_queue(std::move(message));
            } else if (app.client->supports_stream()) {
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
                    // or the budget runs out (kt-jko9).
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

        if (!app.haltInFlight && !app.haltWrites.empty() && app.client &&
            app.client->supports_halt()) {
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
            app.tuningInFlight.reset();
            const bool boundaryNotice = app.slashNotice.rfind("Compaction boundary: ", 0) == 0;
            if (r.ok) {
                app.apply_session_tuning(id, r.value);
                if (boundaryNotice)
                    app.slashNotice = hanabi::slash_extras::session_autocompact_notice(
                        r.value.autocompact_pct, Settings::get().get_account_autocompact());
            } else if (r.refused) {
                app.note_tuning_outcome(AppComponent::TuningOutcome::Refused, r.error, id);
                if (boundaryNotice) app.slashNotice = "Compaction boundary refused: " + r.error;
            } else {
                // Sent, not confirmed: unknown. Not a refusal, not a retry.
                app.note_tuning_outcome(AppComponent::TuningOutcome::Unconfirmed, r.error, id);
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
            if (!app.client || !app.client->supports_compact()) {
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
        drive_live_events(app);
        drive_ask_refresh(app, dt);
        drive_queue_jobs(app);
        drive_send_queue(app);
        drive_outbox(app);
        drive_settings(app);
        drive_settings_sync(app);
        synced_driver::drive(app);
    }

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
    // When the user fires a second send into a session that already has a
    // reply/stream in flight, we must QUEUE it (ordered) and dispatch the next
    // one only once the current completes — never drop it, never interleave.
    //
    // The composer (render, separate stream) enqueues EVERY send via
    // app.enqueue_send(id, prompt). This loader owns the mechanics: each frame,
    // for the head of the queue whose session is currently FREE (no
    // send/stream in flight), pop it and dispatch — preferring the streamed
    // path when the backend supports it (mirrors the composer's own choice),
    // else the synchronous reply path. Because sending_for(id) already covers
    // sendPending + streamCollecting + streamActive, a session drains exactly
    // one queued item per completed turn, in FIFO order.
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
            if (it->sync == api::SyncState::None) continue;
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

    void drive_outbox(AppComponent& app) {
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
        const api::outbox::Entry* pick = app.outboxRetry.next(
            now, [&app](const std::string& id) {
                if (app.sending_for(id)) return false;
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
        if (app.client->supports_stream())
            app.requestStream = std::move(message);
        else
            app.requestSend = std::move(message);
    }

    // The server queue's work, one job at a time. A confirmed send
    // keeps its outgoing row until a later snapshot settles it, an op
    // waits for its durable echo, and every settlement owes the pane a fresh snapshot -- the snapshot, not this
    // client, says what the queue holds now.
    void drive_queue_jobs(AppComponent& app) {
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
            if (app.queueRefreshes.count(id) != 0) {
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
            if (landed) app.clear_transcript_fetch_failure(id);
        }
    }

    void drive_send_queue(AppComponent& app) {
        if (app.pendingSendQueue.empty() || !app.client || std::getenv("HANABI_QUEUE_DEMO")) return;
        // Find the FIRST queued send whose session is free AND not already
        // being dispatched this frame (requestSendPrompt/requestStreamPrompt
        // still unconsumed). Preserve per-session FIFO by scanning front-first.
        for (auto it = app.pendingSendQueue.begin();
             it != app.pendingSendQueue.end(); ++it) {
            if (it->outgoing) continue;  // the server's, once it lands
            const std::string& id = it->sessionId;
            if (app.sending_for(id)) continue;
            // A queued message open for editing holds its thread's queue: it
            // is not sent mid-edit, and nothing behind it overtakes it.
            if (app.queue_held(id)) continue;
            if (app.requestSend || app.requestStream) continue;
            api::OutgoingMessage message = std::move(it->message);
            app.pendingSendQueue.erase(it);
            app.outboxRetryId = id;
            app.outboxRetryMessage = message;
            app.outboxSuppressAdd = true;
            if (app.client->supports_stream())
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
    void drive_settings_sync(AppComponent& app) {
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
    // (futures polled here). Subscriptions themselves are opened/reaped by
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

    void drive_catalog_liveness(AppComponent& app) {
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

    void apply_catalog_update(AppComponent& app, api::CatalogUpdate update) {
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
        for (const std::string& id : update.removed) {
            std::erase_if(app.sessions,
                          [&](const auto& s) { return s.id == id; });
            std::erase_if(app.subagentSessions,
                          [&](const auto& s) { return s.id == id; });
        }
        for (api::SessionSummary& child : update.children) {
            const auto it = std::find_if(
                app.subagentSessions.begin(), app.subagentSessions.end(),
                [&](const auto& s) { return s.id == child.id; });
            if (it != app.subagentSessions.end()) *it = std::move(child);
            else {
                app.subagentSessions.insert(app.subagentSessions.begin(),
                                            std::move(child));
                if (app.subagentSessions.size() > AppComponent::kMaxSubagentSessions)
                    app.subagentSessions.resize(AppComponent::kMaxSubagentSessions);
            }
        }
        for (api::SessionSummary& root : update.roots) {
            const auto it = std::find_if(app.sessions.begin(), app.sessions.end(),
                                         [&](const auto& s) { return s.id == root.id; });
            if (it == app.sessions.end()) {
                // A thread seen for the first time is not news, so it does
                // not alert either -- the same rule the banners keep.
                app.sessions.push_back(std::move(root));
            } else {
                if (alerting(root) && !alerting(*it)) alerted.push_back(root);
                if (!root.last_event_unix_ms) {
                    root.last_event_unix_ms = it->last_event_unix_ms;
                    root.last_run_complete_unix_ms = it->last_run_complete_unix_ms;
                    root.updated_at = it->updated_at;
                }
                *it = std::move(root);
            }
        }
        app.note_titles(app.sessions);
        app.mark_session_catalog_changed();
        ++app.subagentCatalogRevision;
        app.liveListSeen = true;
        if (!alerted.empty()) queue_alert_warms(app, std::move(alerted));
    }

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

    void on_catalog_landed(AppComponent& app) {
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

    void start_warm_pump(AppComponent& app) {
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

    void start_backfill(AppComponent& app) {
        const auto state = app.warmState;
        const double now = steady_now();
        std::vector<api::SessionSummary> candidates;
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
                });
            std::erase_if(candidates, [](const api::SessionSummary& s) {
                return api::session_modes_refuse_storage(s);
            });
            state->coverage_ids.clear();
            state->coverage.indexed = 0;
            for (const auto& row : app.sessions) {
                if (!row.last_event_unix_ms || *row.last_event_unix_ms < cutoff ||
                    api::session_modes_refuse_storage(row) ||
                    api::disk_cache::known_sensitive(row.id))
                    continue;
                state->coverage_ids.insert(row.id);
                if (auto it = marks.find(row.id);
                    it != marks.end() && it->second.head_seq >= row.last_seq)
                    ++state->coverage.indexed;
            }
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
                    const api::SessionSummary& s = candidates[at];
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
                            s, harvest.value.text, harvest.value.cursor,
                            harvest.value.complete
                                ? s.last_seq
                                : static_cast<std::int64_t>(harvest.value.cursor));
                    }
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

    void drive_live_events(AppComponent& app) {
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
                // The feed carries the row by itself. Without it, a shown
                // thread's activity still asks for the catalog, but event
                // reads stand at least fifteen seconds apart: six walks in
                // forty seconds is what a fleet that spawns sub-agents did
                // to the reference before it learned this.
                if (id == app.pane().selectedId && !app.catalogFeed->live.load() &&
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
    void sync_subscriptions(AppComponent& app) {
        if (!app.client || !app.client->supports_events()) {
            // Backend can't stream: drop any stale pool (e.g. after a backend
            // swap) so we don't leak workers.
            reap_all(app);
            app.openThreadLive = false;
            return;
        }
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
        std::set<std::string> openIds(hot.begin(), hot.end());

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
            user.sync = api::SyncState::Persisting;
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

    void drive_stream(AppComponent& app) {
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

    // The turn is over and everything it said is on screen. Settle the rows
    // the send minted, answer for the outbox, and owe the thread the refetch
    // that carries the server's own version of the turn.
    void finish_stream(AppComponent& app) {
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
        if (got.finalMsg.text.empty() && app.streamBuffer.empty()) {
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
