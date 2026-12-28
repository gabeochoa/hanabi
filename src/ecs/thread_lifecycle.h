#pragma once

// Applying a filing act to the app, and taking it back.
//
// core/thread_lifecycle.h decides what an act means; this is the one
// place that writes it, so a row menu, a dragged range, a bulk selection
// and a chord can't drift on what settling does to a pin or what an
// undo restores. Settled-ness comes from settlement_of_thread, which
// asks core/thread_settlement.h -- nothing here re-derives it.
//
// The local filing moves at once and the writes that leave the Mac queue
// behind it, the arrangement the pin and archive overlays already use.
// A snooze is the exception worth naming: the inbox store owns its
// membership and applies writes optimistically itself, so this hands it
// one request at a time and lets its rollback toast say so if the
// backend refuses. The undo notice still appears with the act, because
// waiting for a round trip to offer it would spend most of the five
// seconds on the network.

#include <algorithm>
#include <future>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../settings.h"
#include "../ui/read_cursor.h"
#include "catalog_board_data.h"
#include "tab_model.h"
#include "ui_imports.h"

namespace ecs {

// A tab can stand pinned while its thread carries no star -- a restored
// layout spells the two separately -- and Unpin still has something to
// do there. The sidebar's star alone would call that act a no-op and
// leave the tab kept.
inline bool lifecycle_pinned(const api::SessionSummary& s) {
    if (s.starred) return true;
    const auto* strip = find_singleton<TabStripComponent>();
    if (strip == nullptr) return false;
    for (auto tabId : strip->tabOrder) {
        auto tab = afterhours::EntityHelper::getEntityForID(tabId);
        if (tab.valid() && tab->has<Tab>() &&
            tab->get<Tab>().sessionId == s.id)
            return tab->get<Tab>().pinned;
    }
    return false;
}

inline hanabi::lifecycle::Facts lifecycle_facts(
    const AppComponent& app, const api::SessionSummary& s,
    const std::set<std::string>& snoozed) {
    hanabi::lifecycle::Facts f;
    f.known = true;
    f.pinned = lifecycle_pinned(s);
    f.snoozed = snoozed.count(s.id) > 0;
    f.archived = model::is_archived(s);
    f.settled = model::settlement_of(s, f.snoozed, settlement_inputs()).settled;
    (void)app;
    return f;
}

inline hanabi::lifecycle::Snapshot lifecycle_snapshot(
    const AppComponent& app, const api::SessionSummary& s,
    const std::set<std::string>& snoozed) {
    hanabi::lifecycle::Snapshot out;
    out.id = s.id;
    out.pinned = lifecycle_pinned(s);
    out.settlement = Settings::get().settlement_record(s.id);
    out.archived = model::is_archived(s);
    if (snoozed.count(s.id) > 0)
        if (const auto entry = app.snooze_of(s.id))
            out.snoozed_until = entry->snoozed_until;
    return out;
}

inline void lifecycle_set_archived(AppComponent& app, const std::string& id,
                                   bool archived) {
    const api::SessionSummary* s = app.find_summary(id);
    if (s == nullptr || model::is_archived(*s) == archived) return;
    if (app.archivePrior.count(id) == 0) app.archivePrior[id] = s->archive_override;
    app.apply_archived(id, archived);
    Settings::get().set_archived(id, archived);
    app.queue_archive_write(id, archived);
}

inline void lifecycle_queue_snooze(AppComponent& app, const std::string& id,
                                   std::optional<std::int64_t> until) {
    // A newer intent for the same thread replaces a waiting one, the
    // way the archive queue replaces its own: snooze then undo must not
    // land the snooze last.
    auto& q = app.lifecycle.snooze_writes;
    std::erase_if(q, [&id](const hanabi::lifecycle::SnoozeWrite& w) {
        return w.id == id;
    });
    q.push_back({id, until});
}

// One future for the read writes in flight. They are fire-and-forget
// the way the pane's own read mirror is: the local cursor is what the
// list reads, and a refused mirror costs the other client a dot rather
// than costing this one a dialog.
inline std::vector<std::future<api::Result<api::InboxStateWrite>>>&
lifecycle_read_futures() {
    static std::vector<std::future<api::Result<api::InboxStateWrite>>> out;
    return out;
}

inline void lifecycle_drain_writes(AppComponent& app) {
    auto& q = app.lifecycle.snooze_writes;
    if (!q.empty() && !app.inbox.request) {
        // Skip a thread the driver is still saving rather than letting
        // it refuse the write: an undo pressed quickly is exactly that
        // case, and it has to land once the first write settles.
        for (auto it = q.begin(); it != q.end(); ++it) {
            if (app.snooze_busy(it->id)) continue;
            hanabi::inbox_sync::SnoozeRequest req;
            req.session_id = it->id;
            req.until = it->until;
            app.inbox.request = req;
            q.erase(it);
            break;
        }
    }
    auto& futures = lifecycle_read_futures();
    std::erase_if(futures, [](std::future<api::Result<api::InboxStateWrite>>& f) {
        return !f.valid() ||
               f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    });
    while (!app.lifecycle.read_writes.empty() && app.client) {
        const auto w = app.lifecycle.read_writes.front();
        app.lifecycle.read_writes.pop_front();
        if (!app.client->supports_inbox_state()) continue;
        std::shared_ptr<api::Client> c = app.client;
        futures.push_back(std::async(std::launch::async, [c, w] {
            return w.read ? c->write_read(w.id) : c->write_unread(w.id);
        }));
    }
}

inline bool lifecycle_apply_read(AppComponent& app, const std::string& id) {
    const api::SessionSummary* s = app.find_summary(id);
    if (s == nullptr || s->last_seq <= 0) return false;
    const bool unread = hanabi::read_cursor::unread_count(
                            s->last_seq, Settings::get().get_read_seq(id)) > 0;
    if (unread) {
        Settings::get().set_read_seq(id, s->last_seq);
        app.readMirrored[id] = s->last_seq;
        app.lifecycle.unread_held.erase(id);
    } else {
        Settings::get().rewind_read_seq(id, std::max<std::int64_t>(1, s->last_seq - 1));
        app.readMirrored.erase(id);
        app.lifecycle.unread_held[id] = s->last_seq;
    }
    app.lifecycle.read_writes.push_back({id, unread});
    return true;
}

// Record the undo and raise its one notice. Bulk archive calls this
// with only the threads the backend actually filed, which is why it is
// separate from applying: the notice must never offer to take back a
// write that didn't land.
inline void lifecycle_offer_undo(AppComponent& app,
                                 hanabi::lifecycle::Undo undo) {
    if (undo.before.empty()) return;
    const std::string text = hanabi::lifecycle::notice(
        undo.verb, static_cast<int>(undo.before.size()));
    app.lifecycle.undo = std::move(undo);
    app.raise_toast(text, "lifecycle", AppComponent::ToastUndo::Lifecycle,
                    false, hanabi::lifecycle::kUndoSeconds);
}

inline int lifecycle_apply(AppComponent& app, const hanabi::lifecycle::Act& act) {
    using Verb = hanabi::lifecycle::Verb;
    if ((act.verb == Verb::Snooze || act.verb == Verb::Wake) &&
        !app.snooze_available())
        return 0;
    if (!act.confirmed &&
        ((act.verb == Verb::Unpin && Settings::get().get_confirm_unpin()) ||
         (act.verb == Verb::Archive && Settings::get().get_confirm_archive()))) {
        // Only ask when the act would change something.
        const std::set<std::string> snoozed = parked_snoozes(app);
        bool any = false;
        for (const std::string& id : act.ids)
            if (const auto* s = app.find_summary(id))
                any = any || hanabi::lifecycle::changes(
                                 act.verb, lifecycle_facts(app, *s, snoozed),
                                 act.until, std::nullopt);
        if (!any) return 0;
        app.lifecycle.pending_confirm = act;
        return 0;
    }
    if (act.verb == Verb::Archive && act.from_selection && act.confirmed) {
        // A confirmed bulk archive goes back to the bulk writer, which
        // is the one that knows about refused and unconfirmed writes.
        app.bulk.request = hanabi::bulk::Action::archive();
        return 0;
    }
    if (act.verb == Verb::ToggleRead) {
        int done = 0;
        for (const std::string& id : act.ids) done += lifecycle_apply_read(app, id);
        return done;
    }
    const std::set<std::string> snoozed = parked_snoozes(app);
    hanabi::lifecycle::Undo undo;
    undo.verb = act.verb;
    std::vector<std::string> changed;
    for (const std::string& id : act.ids) {
        app.promote_cold(id);
        const api::SessionSummary* s = app.find_summary(id);
        if (s == nullptr) continue;
        const auto snap = lifecycle_snapshot(app, *s, snoozed);
        if (!hanabi::lifecycle::changes(act.verb,
                                        lifecycle_facts(app, *s, snoozed),
                                        act.until, snap.snoozed_until))
            continue;
        undo.before.push_back(snap);
        changed.push_back(id);
    }
    for (const std::string& id : changed) {
        const api::SessionSummary* s = app.find_summary(id);
        if (s == nullptr) continue;
        const auto summary = *s;
        const bool wasSnoozed = snoozed.count(id) > 0;
        switch (act.verb) {
            case Verb::Pin:
            case Verb::Unpin:
                model::set_thread_pinned(app, find_singleton<TabStripComponent>(),
                                         id, act.verb == Verb::Pin,
                                         changed.size() == 1);
                break;
            case Verb::Settle: settle_thread(summary); break;
            case Verb::Unsettle: unsettle_thread(summary); break;
            case Verb::Snooze: lifecycle_queue_snooze(app, id, act.until); break;
            case Verb::Wake: lifecycle_queue_snooze(app, id, std::nullopt); break;
            case Verb::Archive: lifecycle_set_archived(app, id, true); break;
            case Verb::Unarchive: lifecycle_set_archived(app, id, false); break;
            case Verb::FilePinned:
                lifecycle_set_archived(app, id, false);
                if (wasSnoozed) lifecycle_queue_snooze(app, id, std::nullopt);
                if (model::settlement_of(summary, wasSnoozed, settlement_inputs())
                        .settled)
                    unsettle_thread(summary);
                model::set_thread_pinned(app, find_singleton<TabStripComponent>(),
                                         id, true, changed.size() == 1);
                break;
            case Verb::FileActive:
                lifecycle_set_archived(app, id, false);
                if (wasSnoozed) lifecycle_queue_snooze(app, id, std::nullopt);
                if (model::settlement_of(summary, wasSnoozed, settlement_inputs())
                        .settled)
                    unsettle_thread(summary);
                if (summary.starred)
                    model::set_thread_pinned(
                        app, find_singleton<TabStripComponent>(), id, false,
                        false);
                break;
            case Verb::FileSettled:
                lifecycle_set_archived(app, id, false);
                if (wasSnoozed) lifecycle_queue_snooze(app, id, std::nullopt);
                settle_thread(summary);
                break;
            case Verb::ToggleRead: break;
        }
    }
    if (act.from_selection)
        for (const std::string& id : changed) {
            app.bulk.selected.erase(id);
            app.bulk.outcomes.erase(id);
        }
    lifecycle_offer_undo(app, std::move(undo));
    return static_cast<int>(changed.size());
}

inline bool lifecycle_undo_live(const AppComponent& app) {
    // The notice is the clock. A toast that expired, was dismissed or
    // was replaced by something more urgent takes the undo with it, so
    // Cmd+Z never restores filing from an act the reader can no longer
    // see named anywhere.
    return app.lifecycle.undo.has_value() &&
           app.toastUndoKind == AppComponent::ToastUndo::Lifecycle &&
           app.toastSecondsLeft > 0.0f;
}

inline void lifecycle_undo(AppComponent& app) {
    if (!lifecycle_undo_live(app)) return;
    const auto undo = *app.lifecycle.undo;
    app.lifecycle.undo.reset();
    app.dismiss_toast();
    const std::set<std::string> snoozed = parked_snoozes(app);
    for (const auto& snap : undo.before) {
        app.promote_cold(snap.id);
        const api::SessionSummary* s = app.find_summary(snap.id);
        if (s == nullptr) continue;
        lifecycle_set_archived(app, snap.id, snap.archived);
        Settings::get().set_settlement_record(snap.id, snap.settlement);
        if (lifecycle_pinned(*s) != snap.pinned)
            model::set_thread_pinned(app, find_singleton<TabStripComponent>(),
                                     snap.id, snap.pinned,
                                     undo.before.size() == 1);
        const bool isSnoozed = snoozed.count(snap.id) > 0 ||
                               std::any_of(app.lifecycle.snooze_writes.begin(),
                                           app.lifecycle.snooze_writes.end(),
                                           [&](const auto& w) {
                                               return w.id == snap.id && w.until;
                                           });
        if (snap.snoozed_until && app.snooze_available())
            lifecycle_queue_snooze(app, snap.id, snap.snoozed_until);
        else if (isSnoozed && app.snooze_available())
            lifecycle_queue_snooze(app, snap.id, std::nullopt);
        else
            std::erase_if(app.lifecycle.snooze_writes,
                          [&](const auto& w) { return w.id == snap.id; });
    }
    app.raise_toast(hanabi::lifecycle::restored_notice(
                        undo.verb, static_cast<int>(undo.before.size())),
                    "", AppComponent::ToastUndo::None, false,
                    hanabi::lifecycle::kUndoSeconds);
}

inline void lifecycle_drain(AppComponent& app) {
    if (app.lifecycle.undo_requested) {
        app.lifecycle.undo_requested = false;
        lifecycle_undo(app);
    }
    std::vector<hanabi::lifecycle::Act> requests;
    requests.swap(app.lifecycle.requests);
    for (const auto& act : requests) lifecycle_apply(app, act);
    lifecycle_drain_writes(app);
}

}  // namespace ecs
