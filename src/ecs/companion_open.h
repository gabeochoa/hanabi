#pragma once

// Opening something in a conversation's Companion, and keeping the one
// showing view in step with the record.
//
// Every door comes through here -- a diff link, an artifact row, the roster,
// a script -- because the alternative is each of them remembering to add a
// tab, persist it, and clear whatever the other content system was holding.
// They wouldn't all remember.

#include <filesystem>
#include <optional>
#include <string>

#include "../api/artifact_policy.h"
#include "../api/disk_cache.h"
#include "components.h"
#include "tab_model.h"

namespace ecs::companion_open {

namespace cc = companion_container;

inline void ensure_loaded(AppComponent& app) {
    if (app.companionsLoaded) return;
    app.companionsLoaded = true;
    app.companions = cc::decode(Settings::get().get_companions_json());
}

inline void persist(AppComponent& app) {
    Settings::get().set_companions_json(cc::encode(app.companions));
}

inline std::string focused_session(AppComponent& app) {
    if (app.view != SmartView::Chat) return {};
    Pane& pane = app.panes[static_cast<std::size_t>(app.clamp_pane(app.focusedPane))];
    return pane.openSession ? pane.openSession->summary.id : std::string();
}

inline cc::Record* record(AppComponent& app, const std::string& session) {
    ensure_loaded(app);
    const auto it = app.companions.find(session);
    return it == app.companions.end() ? nullptr : &it->second;
}

inline float preferred_width(const cc::Record& record) {
    return cc::preferred_width(record, Settings::get().get_shared_panel_width(),
                               Settings::get().get_shared_panel_width_pt());
}

inline void set_preferred_width(cc::Record& record, float width) {
    if (Settings::get().get_shared_panel_width())
        Settings::get().set_shared_panel_width_pt(width);
    else
        record.width = cc::clamp_panel_width(width);
}

inline void clear_content(AppComponent& app) {
    app.companion.open = false;
    app.viewerImagePath.clear();
    app.viewerPreviewKind.clear();
    app.viewerFindOpen = false;
    app.companionLoadedKey.clear();
}

inline void open(AppComponent& app, const std::string& session, cc::Payload payload,
                 std::optional<cc::Posture> posture = std::nullopt, float width = 0.0f) {
    if (session.empty()) return;
    ensure_loaded(app);
    cc::Record& r = app.companions[session];
    const bool was_open = r.open;
    r.open_payload(std::move(payload));
    // A posture a door names applies when it opens a closed Companion. An
    // open one keeps the shape the reader left it in, so clicking a diff
    // doesn't undo the stage they set up.
    if (!was_open && posture) r.move_to(*posture);
    if (!was_open && width > 0.0f) r.width = width;
    app.companionLoadedKey.clear();
    persist(app);
}

inline void close_panel(AppComponent& app) {
    const std::string session = focused_session(app);
    if (cc::Record* r = record(app, session)) r->open = false;
    app.companionRosterOpen = false;
    app.companionHost = {};
    app.companionCovers = false;
    clear_content(app);
    persist(app);
}

// The artifact row in a loaded conversation, if the window still holds it.
inline const api::Message* artifact_row(AppComponent& app, const std::string& session,
                                        const api::ArtifactRef& ref) {
    for (const Pane& pane : app.panes) {
        if (!pane.openSession || pane.openSession->summary.id != session) continue;
        for (const api::Message& m : pane.openSession->messages)
            if (m.kind == api::EventKind::Artifact && m.artifact().id == ref.id &&
                m.artifact().version == ref.version && m.artifact().file == ref.file)
                return &m;
    }
    return nullptr;
}

inline std::string cached_path(const api::ArtifactRef& ref) {
    const std::string ext = std::filesystem::path(ref.file).extension().string();
    const std::string path = api::disk_cache::artifact_path(
        ref.id, ref.version, ref.file, ext.size() <= 6 ? ext : std::string());
    return !path.empty() && std::filesystem::exists(path) ? path : std::string();
}

// Point the content states at the focused conversation's showing tab.
// Returns that record, or nothing when no Companion is up. An artifact
// whose bytes haven't landed leaves the viewer empty and the container
// draws the wait; this runs again next frame and picks it up.
inline cc::Record* sync(AppComponent& app) {
    ensure_loaded(app);
    const std::string session = focused_session(app);
    cc::Record* r = session.empty() ? nullptr : record(app, session);
    if (r == nullptr || !r->open || r->showing() == nullptr) {
        // A picture from a message's own Markdown has no artifact and no
        // tab; it keeps the plain overlay, and clearing it here would close
        // it the frame it opened.
        if (!app.companionLoadedKey.empty()) clear_content(app);
        app.companionCovers = app.companionRosterOpen || !app.viewerImagePath.empty();
        app.companionHost = {};
        return nullptr;
    }
    app.companionCovers = r->posture == cc::Posture::Overlay || app.companionRosterOpen ||
                          (app.companionHost.valid && app.companionHost.sheet &&
                           app.companionHost.session == session);
    const cc::Payload& payload = *r->showing();
    const std::string key = session + "|" + payload.id();
    if (app.companionLoadedKey == key && (!payload.artifact || !app.viewerImagePath.empty()))
        return r;
    if (payload.artifact) {
        app.companion.open = false;
        const api::Message* row = artifact_row(app, session, payload.ref);
        api::ArtifactRef ref = row != nullptr ? row->artifact() : payload.ref;
        // Only a tab whose row is gone reads the cache directly. A live row
        // is the authority, because the cache file lands a moment before
        // its .partial sidecar and a race there would show a 32 MB prefix
        // as the whole file.
        if (ref.local_path.empty() && row == nullptr) {
            ref.local_path = cached_path(ref);
            if (!ref.local_path.empty() &&
                std::filesystem::exists(ref.local_path + ".partial"))
                ref.truncated = true;
        }
        if (ref.local_path.empty()) {
            if (row != nullptr) {
                app.artifactWanted.insert(hanabi::artifact_policy::key_of(ref));
            }
            app.viewerImagePath.clear();
            app.viewerArtifact = ref;
            app.viewerSessionId = session;
            app.viewerImageName = payload.label();
            app.companionLoadedKey = key;
            return r;
        }
        app.viewerImagePath = ref.local_path;
        app.viewerImageName = payload.label();
        app.viewerPreviewKind = "document";
        app.viewerPreviewBytes = ref.size_bytes;
        app.viewerSessionId = session;
        app.viewerArtifact = ref;
        app.viewerWebUrl =
            model::artifact_web_url_for(app.webBaseUrl, session, ref.id, ref.version);
        app.viewerTruncated = ref.truncated;
        if (app.companionLoadedKey != key) app.viewerFindOpen = false;
    } else {
        app.viewerImagePath.clear();
        app.viewerPreviewKind.clear();
        app.viewerFindOpen = false;
        app.companion.open_entity(payload.entity_kind, payload.number);
    }
    app.companionLoadedKey = key;
    return r;
}

}  // namespace ecs::companion_open
