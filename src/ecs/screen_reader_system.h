#pragma once

// The frame's half of screen reader announcements: gather what changed,
// and let util/screen_reader.h decide what it's worth saying.
//
// Three things can change, and each has its own cheap key, because none
// of them belongs on a frame that only moved the window's size. The
// catalog answers to its revisions, the pending asks and this client's
// own stream -- a question parking mid-run moves no catalog row, and a
// turn this client is streaming is live before the catalog says so, so
// both join the key the way they already join the notification counts.
// A transcript answers to its version. The window title answers to the
// focused thread and its status, and nothing else.
//
// This runs as a system rather than in the post-frame notification work
// because the scripted UI tests don't run that work, and an announcement
// path no test can reach is a claim, not a feature.

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <branding.h>

#include "../a11y_bridge.h"
#include "../api/disk_cache.h"
#include "../ui/tool_clock.h"
#include "../util/prof.h"
#include "../util/screen_reader.h"
#include "catalog_board_data.h"
#include "components.h"
#include "redact_secrets.h"
#include "sidebar_buckets.h"
#include "transcript_document_system.h"
#include "ui_imports.h"

namespace ecs {

struct ScreenReaderSystem : afterhours::System<AppComponent> {
    void for_each_with(Entity&, AppComponent& app, float dt) override {
        namespace sr = hanabi::screen_reader;
        const sr::Level level =
            sr::level_from(Settings::get().get_screen_reader_announcements());
        track_own_stream(app, dt);
        if (level != sr::Level::Off) {
            step_catalog(app, level);
            step_stream_activity(app, level);
            step_transcripts(app, level);
        } else {
            // Off still advances the baselines, so turning announcements
            // back on doesn't replay the afternoon.
            step_catalog(app, level);
            trackers_.clear();
            tracker_versions_.clear();
            stream_activity_.clear();
        }
        step_window_title(app);
        // The document isn't an announcement, so it doesn't answer to
        // the announcement level: Off silences interruptions, and a
        // reader who turned those off still has a transcript to read.
        document_.step(app);
    }

   private:
    using Level = hanabi::screen_reader::Level;
    using Status = hanabi::screen_reader::Status;

    static void announce(const std::string& text) {
        native_a11y_announce(hanabi::redact::redact_secrets(text).c_str());
    }

    // A turn this client streamed has ended, but the catalog hasn't
    // caught up with it yet. Holding the thread at Working until the
    // next catalog revision keeps the reader from hearing the stale
    // status the thread had before the send -- blocked, usually, since
    // that's why they sent the message. The hold is bounded, because a
    // refresh that never lands shouldn't leave the window working
    // forever.
    void track_own_stream(const AppComponent& app, float dt) {
        if (app.streamActive) {
            stream_thread_ = app.streamSessionId;
            settling_.clear();
            settling_seconds_ = 0.0f;
            return;
        }
        if (!stream_thread_.empty()) {
            settling_ = stream_thread_;
            stream_thread_.clear();
            settling_revision_ = app.sessionCatalogRevision;
            settling_seconds_ = 0.0f;
        }
        if (!settling_.empty()) {
            settling_seconds_ += dt;
            if (app.sessionCatalogRevision != settling_revision_ ||
                settling_seconds_ > 5.0f) {
                settling_.clear();
                catalog_key_.revision = 0;  // the catalog gets its say now
            }
        }
    }

    bool own_turn_live(const AppComponent& app, std::string_view id) const {
        return (app.streamActive && app.streamSessionId == id) || settling_ == id;
    }

    Status status_of(const AppComponent& app, const api::SessionSummary& s) const {
        if (const auto* asks = app.asks_for(s.id); asks != nullptr) {
            for (const api::PendingAsk& ask : *asks)
                if (ask.kind == api::AskKind::Approval) return Status::Approval;
            return Status::Waiting;
        }
        if (own_turn_live(app, s.id)) return Status::Working;
        if (s.asking || s.tag == api::ThreadTag::Waiting) return Status::Waiting;
        if (s.tag == api::ThreadTag::Failed) return Status::Failed;
        if (s.tag == api::ThreadTag::Blocked ||
            s.state == api::ThreadState::Attention)
            return Status::Blocked;
        if (model::is_working_state(s.state)) return Status::Working;
        if (s.tag == api::ThreadTag::Done || s.tag == api::ThreadTag::Review ||
            s.state == api::ThreadState::Ready)
            return Status::Finished;
        return Status::Idle;
    }

    static std::uint64_t ask_signature(const AppComponent& app) {
        std::uint64_t signature = 1469598103934665603ULL;
        const auto mix = [&signature](std::string_view v) {
            for (const char c : v)
                signature = (signature ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
            signature = (signature ^ 0xff) * 1099511628211ULL;
        };
        for (const auto& [id, asks] : app.attachAsks) {
            mix(id);
            for (const api::PendingAsk& ask : asks) {
                mix(ask.owner_session);
                mix(ask.child_session);
                signature = (signature ^ ask.seq) * 1099511628211ULL;
                signature = (signature ^ static_cast<std::uint64_t>(ask.kind)) *
                            1099511628211ULL;
            }
        }
        return signature;
    }

    std::set<std::string> open_threads(const AppComponent& app) const {
        std::set<std::string> open;
        if (app.view != SmartView::Chat) return open;
        for (std::size_t i = 0; i < app.active_pane_count(); ++i)
            if (app.panes[i].openSession)
                open.insert(app.panes[i].openSession->summary.id);
        return open;
    }

    void step_catalog(AppComponent& app, Level level) {
        namespace sr = hanabi::screen_reader;
        const CatalogKey key{app.sessionCatalogRevision, app.subagentCatalogRevision,
                      ask_signature(app),
                      app.streamActive ? app.streamSessionId : settling_, level};
        if (key == catalog_key_) return;
        catalog_key_ = key;
        hanabi::prof::Scope _p("a11y.catalog");
        sensitive_ = api::disk_cache::known_sensitive_ids();
        const std::set<std::string> open = open_threads(app);
        const std::set<std::string> snoozed = parked_snoozes(app);
        model::VisibilityRules rules;
        rules.showHidden = false;
        rules.hidePattern = Settings::get().get_hide_sessions_matching();
        const std::uint64_t generation = ++catalog_generation_;
        std::unordered_set<std::string_view> gathered;
        gathered.reserve(app.sessions.size() + app.subagentSessions.size());
        const auto row = [&](const api::SessionSummary& s, bool child_row) {
            if (s.id.empty() || !gathered.insert(s.id).second) return;
            const Status now = status_of(app, s);
            const auto seen = catalog_.find(s.id);
            if (seen == catalog_.end()) {
                catalog_.emplace(s.id, Seen{now, generation});
                return;  // a first sighting isn't news
            }
            const Status before = seen->second.status;
            seen->second = Seen{now, generation};
            if (before == now || level == Level::Off) return;
            sr::ThreadFacts facts;
            facts.title = s.title;
            facts.open = open.count(s.id) != 0;
            facts.child = child_row || !s.parent_id.empty();
            facts.muted = s.muted;
            facts.silent = model::is_hidden_session(s, rules) ||
                           model::is_archived(s) || snoozed.count(s.id) != 0;
            facts.sensitive = api::session_is_sensitive(s) ||
                              sensitive_.count(s.id) != 0;
            facts.routine_automation = !s.starred && api::is_automation_born(s);
            if (const auto said = sr::status_announcement(before, now, facts, level))
                announce(*said);
        };
        for (const auto& s : app.sessions) row(s, false);
        for (const auto& s : app.subagentSessions) row(s, true);
        // A thread that left the catalog leaves the snapshot, so one that
        // returns reads as first seen rather than as a change nobody made.
        if (catalog_.size() != gathered.size()) {
            for (auto it = catalog_.begin(); it != catalog_.end();)
                if (it->second.generation != generation)
                    it = catalog_.erase(it);
                else
                    ++it;
        }
    }

    // The live bubble names the tool a turn is in. At Everything a reader
    // hears the same words, once a tool, instead of a stream that looks
    // stalled for as long as the call takes.
    void step_stream_activity(const AppComponent& app, Level level) {
        if (!app.streamActive || app.streamActivity.empty()) {
            if (!app.streamActive) stream_activity_.clear();
            return;
        }
        if (app.streamActivity == stream_activity_) return;
        stream_activity_ = app.streamActivity;
        if (level != Level::Everything) return;
        std::string words = stream_activity_;
        while (words.ends_with("\xe2\x80\xa6") || words.ends_with(".") ||
               words.ends_with(" "))
            words.erase(words.size() - (words.ends_with("\xe2\x80\xa6") ? 3 : 1));
        if (words.empty()) return;
        if (sensitive_.count(app.streamSessionId) != 0) {
            announce("A tool call started.");
            return;
        }
        announce(words + ".");
    }

    static hanabi::screen_reader::Row row_of(const api::Message& m) {
        namespace sr = hanabi::screen_reader;
        sr::Row row;
        row.id = m.id;
        row.label = m.subtitle;
        row.text = m.text;
        if (m.kind == api::EventKind::Thinking || m.subtitle == "thinking" ||
            m.thinking_streaming)
            return row;  // reasoning, at no level
        row.in_flight = m.sync == api::SyncState::Persisting ||
                        m.sync == api::SyncState::LocalOnly;
        if (m.role == api::Role::Tool || m.kind == api::EventKind::ToolCall) {
            row.kind = sr::RowKind::Tool;
            row.tool = hanabi::tool_clock::failed(m.subtitle, m.tool_status,
                                                  m.tool_result)
                           ? sr::ToolState::Failed
                       : m.tool_status == "running" ? sr::ToolState::Running
                                                    : sr::ToolState::Finished;
            row.in_flight = false;  // a running call is the news itself
            return row;
        }
        switch (m.kind) {
            case api::EventKind::Text:
                row.kind = m.role == api::Role::Assistant ? sr::RowKind::Reply
                         : m.role == api::Role::System ? sr::RowKind::Notice
                                                       : sr::RowKind::Ignored;
                break;
            case api::EventKind::Delivery: row.kind = sr::RowKind::Delivery; break;
            case api::EventKind::Ask: row.kind = sr::RowKind::Question; break;
            case api::EventKind::SubAgent:
                row.kind = sr::RowKind::SubAgent;
                row.tool = m.tool_status == "failed" ? sr::ToolState::Failed
                         : m.tool_status == "completed" ? sr::ToolState::Finished
                                                        : sr::ToolState::Running;
                break;
            case api::EventKind::Node: row.kind = sr::RowKind::Node; break;
            case api::EventKind::Skill: row.kind = sr::RowKind::Skill; break;
            case api::EventKind::Notice:
            case api::EventKind::Status: row.kind = sr::RowKind::Notice; break;
            case api::EventKind::Compaction: row.kind = sr::RowKind::Compaction; break;
            case api::EventKind::Artifact:
            case api::EventKind::Element:
                row.kind = sr::RowKind::Artifact;
                if (m.has_artifact()) row.label = m.artifact().file;
                break;
            case api::EventKind::Plan:
            case api::EventKind::Goal:
            case api::EventKind::RunOutcome: row.kind = sr::RowKind::OtherWork; break;
            case api::EventKind::Thinking:
            case api::EventKind::ToolCall:
            case api::EventKind::Unsupported:
            case api::EventKind::ForkBoundary: row.kind = sr::RowKind::Ignored; break;
        }
        return row;
    }

    void step_transcripts(AppComponent& app, Level level) {
        // Status runs this too. The baselines have to move, or raising
        // the level mid-thread announces everything that landed under it.
        open_.clear();
        for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
            const Pane& pane = app.panes[i];
            if (!pane.openSession) continue;
            const std::string& id = pane.openSession->summary.id;
            if (id.empty() ||
                std::find(open_.begin(), open_.end(), id) != open_.end())
                continue;
            open_.push_back(id);
            if (tracker_versions_[id] == pane.transcriptVersion &&
                trackers_.count(id) != 0)
                continue;
            tracker_versions_[id] = pane.transcriptVersion;
            hanabi::prof::Scope _p("a11y.transcript");
            rows_.clear();
            rows_.reserve(pane.openSession->messages.size());
            for (const api::Message& m : pane.openSession->messages)
                rows_.push_back(row_of(m));
            const api::SessionSummary* summary = app.find_summary(id);
            const api::SessionSummary& row =
                summary != nullptr ? *summary : pane.openSession->summary;
            const bool sensitive =
                api::session_is_sensitive(row) || sensitive_.count(id) != 0;
            for (const std::string& said : trackers_[id].step(
                     id, row.title, sensitive, level, rows_,
                     app.streamActive && app.streamSessionId == id))
                announce(said);
        }
        for (auto it = trackers_.begin(); it != trackers_.end();)
            if (std::find(open_.begin(), open_.end(), it->first) == open_.end()) {
                tracker_versions_.erase(it->first);
                it = trackers_.erase(it);
            } else
                ++it;
    }

    void step_window_title(AppComponent& app) {
        const bool wanted = Settings::get().get_screen_reader_window_title();
        std::string_view id, title;
        Status status = Status::Idle;
        bool sensitive = false;
        bool thread = false;
        if (wanted && app.view == SmartView::Chat && app.pane().openSession) {
            const std::string& open_id = app.pane().openSession->summary.id;
            const api::SessionSummary* summary = app.find_summary(open_id);
            const api::SessionSummary& row =
                summary != nullptr ? *summary : app.pane().openSession->summary;
            thread = true;
            id = row.id;
            title = row.title;
            status = status_of(app, row);
            sensitive = api::session_is_sensitive(row) ||
                        sensitive_.count(row.id) != 0;
        }
        if (wanted == title_wanted_ && thread == title_thread_ && id == title_id_ &&
            title == title_text_ && status == title_status_ &&
            sensitive == title_sensitive_)
            return;
        title_wanted_ = wanted;
        title_thread_ = thread;
        title_id_.assign(id);
        title_text_.assign(title);
        title_status_ = status;
        title_sensitive_ = sensitive;
        if (!thread) {
            native_a11y_set_window_title(nullptr);
            return;
        }
        const std::string words = hanabi::screen_reader::window_title(
            status, title, product_branding::kAppName, sensitive);
        native_a11y_set_window_title(words.c_str());
    }

    struct Seen {
        Status status = Status::Idle;
        std::uint64_t generation = 0;
    };
    struct CatalogKey {
        std::uint64_t revision = 0, children = 0, asks = 0;
        std::string stream;
        Level level = Level::Off;
        bool operator==(const CatalogKey&) const = default;
    };
    CatalogKey catalog_key_;
    std::uint64_t catalog_generation_ = 0;
    std::unordered_map<std::string, Seen> catalog_;
    std::unordered_set<std::string> sensitive_;
    std::unordered_map<std::string, hanabi::screen_reader::TranscriptTracker>
        trackers_;
    std::unordered_map<std::string, std::uint64_t> tracker_versions_;
    std::vector<hanabi::screen_reader::Row> rows_;
    std::vector<std::string> open_;
    std::string stream_thread_, settling_, stream_activity_;
    std::uint64_t settling_revision_ = 0;
    float settling_seconds_ = 0.0f;
    bool title_wanted_ = false, title_thread_ = false, title_sensitive_ = false;
    std::string title_id_, title_text_;
    Status title_status_ = Status::Idle;
    TranscriptDocument document_;
};

}  // namespace ecs
