#pragma once

// One coordinator for every way a thread event can reach the reader.
//
// The transitions used to live in the windowed frame's post-work, which
// meant the rules in util/notify_events.h were tested pure and the wiring
// around them wasn't tested at all -- a scripted run never ran that code.
// They live in a system now, so the windowed app, a capture and a script
// all make the same decision from the same catalog, and the toast stack
// has something real to draw in every one of them.
//
// Four voices read one gather, and each keeps its own switches:
//
//   * System banners, gated by the notifications master. They're silent
//     now, because the sounds below are the app's own and a system ping
//     beside a chime was two sounds for one event.
//   * Toast cards inside the window (util/toast_stack.h), gated by their
//     own switch rather than the master. In-app only is a real choice --
//     a reader who wants the news where the work is, and nowhere else,
//     shouldn't have to accept banners to get it. The kind switches are
//     what both voices obey, so Quiet still means quiet.
//   * Two coalesced sounds: completion rises in the thread's tone, a
//     request falls in its own, and each channel admits one sound per
//     window however the refreshes trickle in.
//   * Speech, unchanged.
//
// Quiet hours suppress every voice but not the tracking: the snapshot
// still advances and finish watches still spend, so the morning does not
// open with news from 3am.

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <ctime>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#include "../native_extras.h"
#include "../settings.h"
#include "../ui/session_sound.h"
#include "../util/prof.h"
#include "../util/quiet_hours.h"
#include "catalog_board_data.h"
#include "components.h"

namespace ecs {

struct NotificationCoordinator {
    hanabi::notify::Snapshot lastSeen;
    std::set<std::string> knownAskThreads;
    hanabi::toast_stack::SoundGate sounds;
    std::uint64_t notifiedRevision = 0;
    std::uint64_t notifiedChildRevision = 0;
    std::string notifiedAsks;
    std::set<std::string> notifiedSnoozed;

    static bool in_quiet_hours_now() {
        const int start = Settings::get().get_quiet_start_minutes();
        const int end = Settings::get().get_quiet_end_minutes();
        if (start == end) return false;
        const std::time_t t = std::time(nullptr);
        std::tm local{};
        localtime_r(&t, &local);
        return hanabi::quiet::in_window(local.tm_hour * 60 + local.tm_min, start, end);
    }

    static void play(AppComponent& app, const std::string& name,
                     const hanabi::session_sound::Sequence& seq) {
        if (seq.count == 0) return;
        double hz[3] = {}, secs[3] = {};
        for (std::size_t i = 0; i < seq.count; ++i) {
            hz[i] = seq.notes[i].hz;
            secs[i] = seq.notes[i].seconds;
        }
#if defined(AFTER_HOURS_ENABLE_E2E_TESTING)
        // A scripted run records the decision and stays silent, unless a
        // gate named the chime log to read the native boundary itself.
        // The coordinator runs in every script now, and a suite that
        // chimed its way through eight hundred fixtures would be a suite
        // nobody runs twice.
        if (std::getenv("HANABI_CHIME_LOG") != nullptr)
#endif
            native_play_tone(name.c_str(), hz, secs, static_cast<int>(seq.count));
        app.note_event_sound(name);
    }

    static double now_seconds() {
        return std::chrono::duration<double>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    void run(AppComponent& app) {
        namespace ts = hanabi::toast_stack;
        if (const int pick = app.requestTonePreview; pick != 0) {
            app.requestTonePreview = 0;
            const auto tone = hanabi::session_sound::from_int(pick);
            // A preview is the reader asking to hear a tone, so it isn't
            // an event sound and the gate never sees it.
            const auto seq = hanabi::session_sound::notes(tone);
            if (seq.count != 0) {
                double hz[3] = {}, secs[3] = {};
                for (std::size_t i = 0; i < seq.count; ++i) {
                    hz[i] = seq.notes[i].hz;
                    secs[i] = seq.notes[i].seconds;
                }
                native_play_tone(std::string(hanabi::session_sound::wire(tone)).c_str(),
                                 hz, secs, static_cast<int>(seq.count));
            }
        }
        if (app.requestUpdateBanner) {
            app.requestUpdateBanner = false;
            if (Settings::get().get_notify_updates() && !in_quiet_hours_now()) {
                if (Settings::get().get_notifications_enabled())
                    native_notify("An update is ready", "Restart to use the new build", "",
                                  Settings::get().get_notification_sound());
                if (Settings::get().get_in_app_notifications())
                    app.eventToasts.raise(ts::app_notice(
                        "app:update", "An update is ready",
                        "Restart to use the new build.",
                        ts::Action::RestartUpdate));
            }
        }

        // Transitions exist only when something that feeds them moved:
        // either catalog, the pending asks, or a snooze waking. An
        // unchanged world cannot produce one whatever the switches say,
        // so a resize frame still skips the gather entirely.
        std::string askSignature;
        for (const auto& [id, asks] : app.attachAsks) {
            askSignature += id;
            askSignature += ':';
            for (const auto& ask : asks) askSignature += ask.id() + ',';
            askSignature += ';';
        }
        const std::set<std::string> snoozedNow = parked_snoozes(app);
        if (notifiedRevision == app.sessionCatalogRevision &&
            notifiedChildRevision == app.subagentCatalogRevision &&
            notifiedAsks == askSignature && notifiedSnoozed == snoozedNow)
            return;
        notifiedRevision = app.sessionCatalogRevision;
        notifiedChildRevision = app.subagentCatalogRevision;
        notifiedAsks = askSignature;
        notifiedSnoozed = snoozedNow;
        hanabi::prof::tick("catalog.notify_rebuild");
        hanabi::prof::Scope _pnotify("catalog.notify");
        // The first look at a thread's asks is a baseline, not news:
        // opening a thread that was already waiting must not banner
        // the wait. From then on a pending ask makes the thread
        // Waiting here, which is how a question parking mid-run
        // alerts even though its catalog row never moved.
        for (const auto& [id, asks] : app.attachAsks) {
            if (!knownAskThreads.insert(id).second) continue;
            if (!asks.empty())
                if (const auto seen = lastSeen.find(id); seen != lastSeen.end())
                    seen->second = hanabi::notify::Activity::Waiting;
        }
        model::VisibilityRules hiddenRules;
        hiddenRules.showHidden = false;
        hiddenRules.hidePattern = Settings::get().get_hide_sessions_matching();
        const auto sensitiveIds = api::disk_cache::known_sensitive_ids();
        std::set<std::string> onScreen;
        if (hanabi::os_app_active() && app.view == SmartView::Chat)
            for (std::size_t i = 0; i < app.active_pane_count(); ++i)
                if (app.panes[i].openSession)
                    onScreen.insert(app.panes[i].openSession->summary.id);
        std::vector<std::pair<std::string, hanabi::notify::Activity>> now;
        hanabi::notify::FactsById facts;
        std::unordered_set<std::string_view> gathered;
        gathered.reserve(app.sessions.size() + app.subagentSessions.size());
        now.reserve(app.sessions.size() + app.subagentSessions.size());
        const auto gather_row = [&](const api::SessionSummary& s, bool childRow) {
            if (s.id.empty() || !gathered.insert(s.id).second) return;
            const auto* asks = knownAskThreads.count(s.id) ? app.asks_for(s.id) : nullptr;
            auto activity = hanabi::notify::Activity::Other;
            if (asks != nullptr)
                activity = hanabi::notify::Activity::Waiting;
            else if (s.frozen)
                // A freeze is the server holding the thread over a
                // containment chain. Nothing the reader sends will be
                // answered, which is blocked in every sense a banner
                // cares about -- and it used to arrive silently, because
                // a running frozen thread's row still said Running.
                activity = hanabi::notify::Activity::Blocked;
            else if (s.tag == api::ThreadTag::Blocked)
                activity = hanabi::notify::Activity::Blocked;
            else if (s.tag == api::ThreadTag::Failed)
                activity = hanabi::notify::Activity::Failed;
            else if (s.tag == api::ThreadTag::Waiting)
                activity = hanabi::notify::Activity::Waiting;
            else if (s.tag == api::ThreadTag::Done)
                activity = hanabi::notify::Activity::Finished;
            else if (s.state == api::ThreadState::Running)
                activity = hanabi::notify::Activity::Running;
            now.emplace_back(s.id, activity);
            const auto seen = lastSeen.find(s.id);
            if (seen == lastSeen.end() || seen->second == activity) return;
            hanabi::notify::Facts f;
            f.title = s.title;
            f.muted = s.muted;
            f.child = childRow || !s.parent_id.empty();
            f.silent = model::is_hidden_session(s, hiddenRules) || model::is_archived(s) ||
                       snoozedNow.count(s.id) != 0;
            f.sensitive = api::session_is_sensitive(s) || sensitiveIds.count(s.id) != 0;
            f.routine_automation = !s.starred && api::is_automation_born(s);
            f.focused = onScreen.count(s.id) != 0;
            f.approval = asks != nullptr &&
                         std::any_of(asks->begin(), asks->end(), [](const api::PendingAsk& a) {
                             return a.kind == api::AskKind::Approval;
                         });
            facts[s.id] = std::move(f);
        };
        for (const auto& s : app.sessions) gather_row(s, false);
        for (const auto& s : app.subagentSessions) gather_row(s, true);

        hanabi::notify::Wants wants;
        wants.subagents = Settings::get().get_notify_subagents();
        wants.finished = Settings::get().get_notify_finished();
        wants.blocked = Settings::get().get_notify_blocked();
        wants.waiting = Settings::get().get_notify_waiting();
        hanabi::notify::SpeechWants speech;
        speech.master = Settings::get().get_spoken_alerts();
        speech.blocked = Settings::get().get_spoken_blocked();
        speech.waiting = Settings::get().get_spoken_waiting();
        speech.finished = Settings::get().get_spoken_finished();
        hanabi::notify::Wants gatheredWants = wants;
        if (speech.master) {
            gatheredWants.blocked = gatheredWants.blocked || speech.blocked;
            gatheredWants.waiting = gatheredWants.waiting || speech.waiting;
            gatheredWants.finished = gatheredWants.finished || speech.finished;
        }
        const auto result = hanabi::notify::gather(lastSeen, now, facts, gatheredWants,
                                                   Settings::get().finish_watches());
        for (const auto& id : result.spent_watches)
            Settings::get().set_finish_watch(id, false);
        if (!in_quiet_hours_now()) {
            std::vector<hanabi::notify::Event> audible;
            for (const auto& e : result.events)
                if (e.one_shot || hanabi::notify::kind_wanted(e.kind, wants))
                    audible.push_back(e);
            if (Settings::get().get_in_app_notifications())
                app.eventToasts.raise_threads(audible);
            const bool master = Settings::get().get_notifications_enabled();
            if (master)
                for (const auto& banner : hanabi::notify::banners(audible)) {
                    std::vector<const char*> ids;
                    for (const auto& id : banner.ids) ids.push_back(id.c_str());
                    // Silent on purpose: the coalesced sounds below are
                    // the sound, and the system's ping beside them made
                    // one event into two.
                    NativeBanner native{banner.title.c_str(), banner.subtitle.c_str(),
                                        banner.category.c_str(), ids.data(),
                                        static_cast<int>(ids.size()), false};
                    native_notify_banner(&native);
                }
            sound_events(app, audible, lastSeen, now, facts, wants, master);
            // Speech has no chat Do-not-disturb to honour yet, so the gate
            // gets Focus and quiet hours from here, and the banner gate
            // already honoured mute, hidden and attending.
            const int focus = native_focus_state();
            const auto focusState = focus == 1   ? hanabi::notify::Focus::On
                                    : focus == 0 ? hanabi::notify::Focus::Off
                                                 : hanabi::notify::Focus::Unknowable;
            for (const auto& banner : hanabi::notify::banners(result.events)) {
                const hanabi::notify::Event representative{
                    banner.kind, banner.ids.front(), "", banner.child, false, banner.one_shot};
                if (hanabi::notify::speaks(representative, speech, focusState))
                    native_speak_alert(hanabi::notify::utterance(banner).c_str());
            }
        }
        hanabi::notify::advance_snapshot(lastSeen, now);
    }

    // At most two sounds leave here, one per channel, and the gate may
    // keep either of them. The chime still doesn't sit under the
    // notifications master -- a copy that cannot hold a notification
    // grant has no banners, which makes the chime the only cue its reader
    // has -- while a request's sound rides the master and the sound
    // switch, the way the banner's ping always did.
    void sound_events(AppComponent& app, const std::vector<hanabi::notify::Event>& audible,
                      const hanabi::notify::Snapshot& previous,
                      const std::vector<std::pair<std::string, hanabi::notify::Activity>>& now,
                      const hanabi::notify::FactsById& facts,
                      const hanabi::notify::Wants& wants, bool master) {
        namespace ts = hanabi::toast_stack;
        const double clock = now_seconds();
        std::optional<hanabi::session_sound::Tone> completion;
        // A finish the reader watched for by name picks the tone first;
        // otherwise the chime's own event does, focused thread included,
        // because it's the one sound a reader who turned banners off kept.
        for (const auto& e : audible)
            if (e.one_shot && e.kind == hanabi::notify::Event::Kind::Finished)
                if (const auto tone = Settings::get().chime_for(e.id)) {
                    completion = tone;
                    break;
                }
        if (!completion) {
            const auto finished =
                hanabi::notify::finished_event(previous, now, facts, wants.subagents);
            if (finished) completion = Settings::get().chime_for(finished->id);
        }
        if (!completion && master)
            for (const auto& e : audible)
                if (e.kind == hanabi::notify::Event::Kind::Finished &&
                    Settings::get().sound_for(e.id)) {
                    completion = hanabi::session_sound::kDefaultChime;
                    break;
                }
        if (completion && sounds.admit(ts::SoundChannel::Completion, clock))
            play(app, std::string(hanabi::session_sound::wire(*completion)),
                 hanabi::session_sound::notes(*completion));
        if (master &&
            std::any_of(audible.begin(), audible.end(), [](const hanabi::notify::Event& e) {
                return e.kind != hanabi::notify::Event::Kind::Finished &&
                       Settings::get().sound_for(e.id);
            }) &&
            sounds.admit(ts::SoundChannel::InputNeeded, clock))
            play(app, std::string(hanabi::session_sound::kInputNeededName),
                 hanabi::session_sound::input_needed_notes());
    }
};

}  // namespace ecs
