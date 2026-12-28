#pragma once

// Account sync, driven (parity ST-02 / WR-19). The merge itself is pure
// (api/synced_preferences.h); this owns when to read, what to adopt, and
// the re-read a write owes the web.
//
// The rules a reader would notice if they broke:
//
//  - A switch nobody moved here never writes. Local values are compared
//    with the baseline the last adopt left, so only a real move becomes an
//    intent, and a fresh install cannot push its defaults over a choice
//    made on the web.
//  - A move made while a read is in flight wins over that read. The answer
//    was computed before the gesture, so it cannot speak for that field.
//  - Every write re-reads the document first. A PUT replaces the objects
//    it names, and carrying the launch copy back would undo whatever the
//    web changed since.
//  - A failed read changes nothing and licenses no write. The next minute
//    tries again.
//
// Settings that have no web key do not travel. The reference syncs those
// through dotfiles in the reader's personal memory, which is a product
// decision about whether Hanabi should write into someone's memory at all;
// Sync Import/Export is the honest route until that decision exists.

#include <chrono>
#include <ctime>
#include <future>
#include <optional>
#include <string>
#include <thread>

#include "../api/disk_cache.h"
#include "../api/pins_wire.h"
#include "../api/synced_preferences.h"
#include "../api/web_experiments.h"
#include "../settings.h"
#include "../ui/experiments.h"
#include "../ui/send_chords.h"
#include "components.h"

namespace ecs::synced_driver {

struct Local {
    bool chime = false;
    bool finished = false;
    std::string sort;
    std::string apply;
};

inline Local local_now() {
    const Settings& s = Settings::get();
    return {s.get_run_chime(), s.get_notify_finished(), s.get_sort_order(), s.get_apply_mode()};
}

struct Answer {
    std::optional<api::synced::Read> prefs;
    std::optional<api::web_experiments::Catalog> catalog;
};

struct State {
    std::optional<Local> baseline;
    std::optional<bool> pendingChime;
    std::optional<bool> pendingFinished;
    std::optional<std::string> pendingSort;
    std::optional<std::string> pendingApply;  // the account's word
    bool sortSeen = false;
    std::optional<std::string> accountSort;
    double readAt = -1.0;
    double writeAt = 0.0;
    bool toldAboutFailure = false;
    std::future<Answer> reading;
    std::future<api::Result<bool>> writing;
    // What the write in flight carries, so a move made during it is not
    // cleared by its success.
    std::optional<bool> sentChime;
    std::optional<bool> sentFinished;
    std::optional<std::string> sentSort;
    std::optional<std::string> sentApply;

    bool pending() const { return pendingChime || pendingFinished || pendingSort || pendingApply; }
};

inline State& state() {
    static State s;
    return s;
}

inline void adopt(AppComponent& app, State& st, const Answer& answer) {
    (void)app;
    auto& web = hanabi::experiments::web_state();
    if (!answer.prefs) {
        if (web.reading != hanabi::experiments::Reading::Read)
            web.reading = hanabi::experiments::Reading::Failed;
        return;
    }
    const auto& doc = answer.prefs->doc;
    Settings& s = Settings::get();

    // The boundary, kept for the next launch too: a thread created before
    // this read lands still asks for the person's boundary.
    s.set_account_autocompact(api::synced::autocompact_pct(doc).value_or(0));
    // The account's launch choice, read-only. It stays in its own layer
    // rather than overwriting this Mac's last pick, and no write below
    // names these keys: the write shape isn't contracted yet.
    const auto launch = api::synced::launch_default(doc);
    s.set_account_launch(launch.harness.value_or(""), launch.model.value_or(""),
                         launch.effort.value_or(""));

    const auto choices = api::synced::notification_choices(doc);
    if (choices.chime && !st.pendingChime) s.set_run_chime(*choices.chime);
    if (choices.finished && !st.pendingFinished)
        s.set_notify_finished(*choices.finished);

    // The sort order adopts only when the account moved since the last
    // look. A read that says what the last one did leaves a pick made here
    // and not yet pushed alone.
    const auto accountSort = api::synced::account_sort_order(doc);
    const bool moved = !st.sortSeen || accountSort != st.accountSort;
    st.sortSeen = true;
    st.accountSort = accountSort;
    if (moved && !st.pendingSort) {
        if (const auto order = api::synced::adopted_sort_order(doc, s.get_sort_order()))
            s.set_sort_order(*order);
    }

    // Steer and queue follow the account, but only a mode a person chose
    // there, and never over this Mac's interrupt: that choice has no
    // account spelling, so a read can't be evidence against it.
    if (const auto follow = api::synced::follow_up(doc);
        follow.chosen && follow.mode && !st.pendingApply &&
        s.get_apply_mode() != "interrupt") {
        hanabi::send_chords::Apply a;
        if (hanabi::send_chords::apply_from_account(*follow.mode, &a))
            s.set_apply_mode(hanabi::send_chords::mode_key(a));
    }

    if (answer.catalog) {
        web.offered = answer.catalog->offered;
        web.cardPaths = answer.catalog->cardPaths;
        web.stored = api::web_experiments::stored_switches(doc);
        web.reading = hanabi::experiments::Reading::Read;
        // Stored beside the registry's own keys, so Debug can say what the
        // web last answered even before the next launch's read lands.
        for (const auto* c : hanabi::experiments::web_cases())
            s.set_experiment_choice(c->key, web.is_on(c->webSlug));
    } else if (web.reading != hanabi::experiments::Reading::Read) {
        web.reading = hanabi::experiments::Reading::Failed;
    }

    st.baseline = local_now();
}

inline void drive(AppComponent& app) {
    State& st = state();
    static std::uint64_t epoch = api::disk_cache::epoch();
    if (epoch != api::disk_cache::epoch()) {
        // Account choices belong to the endpoint that answered. Retire any
        // read or write still out; its answer has nowhere to land.
        epoch = api::disk_cache::epoch();
        State old = std::move(st);
        st = State{};
        std::thread([old = std::move(old)]() mutable { (void)old; }).detach();
        hanabi::experiments::web_state() = {};
        Settings::get().set_account_autocompact(0);
        Settings::get().set_account_launch("", "", "");
    }
    if (!st.baseline) st.baseline = local_now();
    if (!app.client || !app.client->supports_web_routes()) return;

    // A move on this Mac becomes an intent. Comparing with the baseline
    // rather than listening to the switch means an import counts too.
    const Local now = local_now();
    if (now.chime != st.baseline->chime) st.pendingChime = now.chime;
    if (now.finished != st.baseline->finished) st.pendingFinished = now.finished;
    if (now.sort != st.baseline->sort) st.pendingSort = now.sort;
    if (now.apply != st.baseline->apply) {
        const char* word = hanabi::send_chords::account_word(
            hanabi::send_chords::mode_from_key(now.apply));
        // Interrupt is this Mac only; choosing it queues no write.
        if (*word != 0) st.pendingApply = word;
        else st.pendingApply.reset();
    }
    st.baseline = now;
    if (!Settings::get().get_send_usage_data()) {
        // The reader said no. Nothing is queued behind that answer.
        st.pendingChime.reset();
        st.pendingFinished.reset();
        st.pendingSort.reset();
        st.pendingApply.reset();
    }

    const double seconds = static_cast<double>(std::time(nullptr));
    if (!st.reading.valid() && (st.readAt < 0.0 || seconds - st.readAt >= 60.0)) {
        st.readAt = seconds;
        auto c = app.client;
        st.reading = std::async(std::launch::async, [c] {
            Answer out;
            const auto prefs = c->web_call("GET", api::pins::kPreferencesPath, "");
            if (prefs.ok && prefs.value.status == 200)
                out.prefs = api::synced::parse_read(prefs.value.body);
            const auto catalog =
                c->web_call("GET", api::web_experiments::kCatalogPath, "");
            if (catalog.ok && catalog.value.status == 200)
                out.catalog = api::web_experiments::parse_catalog(catalog.value.body);
            return out;
        });
    }
    if (st.reading.valid() &&
        st.reading.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        adopt(app, st, st.reading.get());

    if (st.writing.valid() &&
        st.writing.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const auto result = st.writing.get();
        if (result.ok) {
            if (st.pendingChime == st.sentChime) st.pendingChime.reset();
            if (st.pendingFinished == st.sentFinished) st.pendingFinished.reset();
            if (st.pendingSort == st.sentSort) st.pendingSort.reset();
            if (st.pendingApply == st.sentApply) st.pendingApply.reset();
            st.toldAboutFailure = false;
        } else {
            st.writeAt = seconds + 30.0;
            if (!st.toldAboutFailure) {
                st.toldAboutFailure = true;
                app.raise_toast("That choice is kept on this Mac for now; your "
                                "account did not take it",
                                std::string(), AppComponent::ToastUndo::None);
            }
        }
    }

    if (!st.pending() || st.writing.valid() || seconds < st.writeAt) return;
    const auto chime = st.pendingChime;
    const auto finished = st.pendingFinished;
    const auto sort = st.pendingSort;
    const auto apply = st.pendingApply;
    st.sentChime = chime;
    st.sentFinished = finished;
    st.sentSort = sort;
    st.sentApply = apply;
    auto c = app.client;
    st.writing = std::async(std::launch::async, [c, chime, finished, sort, apply] {
        // Fresh, every time. The objects this write names are replaced
        // whole, so they have to be the ones the account holds now.
        const auto prefs = c->web_call("GET", api::pins::kPreferencesPath, "");
        if (!prefs.ok) return api::Result<bool>::failure(prefs.error);
        if (prefs.value.status != 200)
            return api::Result<bool>::failure("the web app answered " +
                                              std::to_string(prefs.value.status));
        const auto read = api::synced::parse_read(prefs.value.body);
        if (!read) return api::Result<bool>::failure("the web app sent something unexpected");
        auto body = api::synced::notifications_body(read->doc, chime, finished);
        if (sort)
            body = api::synced::combine(body, api::synced::sort_order_body(read->doc, *sort));
        if (apply)
            body = api::synced::combine(body, api::synced::follow_up_body(read->doc, *apply));
        if (!body) return api::Result<bool>::success(true);  // already says it
        const auto put = c->web_call("PUT", api::pins::kPreferencesPath, body->dump());
        if (!put.ok) return api::Result<bool>::failure(put.error);
        if (put.value.status != 200)
            return api::Result<bool>::failure("the web app answered " +
                                              std::to_string(put.value.status));
        return api::Result<bool>::success(true);
    });
}

}  // namespace ecs::synced_driver
