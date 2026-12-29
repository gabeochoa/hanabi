#pragma once

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <unordered_map>
#include <vector>

#include "../api/artifact_policy.h"
#include "../api/artifact_sniff.h"
#include "../api/disk_cache.h"
#include "components.h"
#include "ui_imports.h"

namespace ecs {

struct ArtifactFetchSystem : afterhours::System<UIContext<InputAction>> {
    struct Fetched {
        bool ok = false;
        bool transient = false;
        std::string error;
        std::string path;
        std::string media_type;
        std::string file_name;
        bool truncated = false;
        std::uint64_t total_bytes = 0;
    };
    struct Slot {
        std::string localPath;
        std::string mediaType;
        std::string fileName;
        bool truncated = false;
        std::uint64_t totalBytes = 0;
        bool failed = false;
        bool transient = false;
        std::string failure;
        std::chrono::steady_clock::time_point failedAt{};
        std::future<Fetched> future;
    };

    static constexpr std::chrono::seconds kTransientRetry{15};

    static std::string key_of(const api::ArtifactRef& ref) {
        return hanabi::artifact_policy::key_of(ref);
    }

    // A cached prefix has to still be a prefix after a relaunch. The sidecar
    // carries the size the server declared; without it a 32 MB file would
    // come back looking whole, and Save would hand over a truncated report
    // under its real name.
    static std::string partial_of(const std::string& path) { return path + ".partial"; }
    static std::uint64_t cached_total(const std::string& path, bool* partial) {
        std::ifstream in(partial_of(path));
        *partial = static_cast<bool>(in);
        std::uint64_t total = 0;
        if (in) in >> total;
        return total;
    }

    static std::string extension_for(std::string_view file, std::string_view media_type) {
        const std::string fileExt = std::filesystem::path(std::string(file)).extension().string();
        if (!fileExt.empty() && fileExt.size() <= 6) return fileExt;
        if (media_type == "image/png") return ".png";
        if (media_type == "image/jpeg") return ".jpg";
        if (media_type == "image/gif") return ".gif";
        if (media_type == "image/webp") return ".webp";
        if (media_type == "image/bmp") return ".bmp";
        if (media_type == "audio/wav" || media_type == "audio/x-wav") return ".wav";
        if (media_type == "audio/mpeg") return ".mp3";
        if (media_type == "audio/mp4" || media_type == "audio/x-m4a") return ".m4a";
        if (media_type == "audio/aac") return ".aac";
        if (media_type == "audio/aiff" || media_type == "audio/x-aiff") return ".aiff";
        if (media_type == "application/pdf") return ".pdf";
        if (media_type == "video/mp4") return ".mp4";
        if (media_type == "video/quicktime") return ".mov";
        if (media_type == "video/webm") return ".webm";
        return "";
    }


    static Fetched run_fetch(const std::shared_ptr<api::Client>& c, const std::string& sessionId,
                             api::ArtifactRef ref) {
        Fetched out;
        const std::uint64_t epoch = api::disk_cache::epoch();
        auto result = c->fetch_artifact(sessionId, ref);
        if (api::disk_cache::epoch() != epoch) {
            out.error = "the backend changed during the fetch";
            out.transient = true;
            return out;
        }
        if (!result.ok) {
            out.error = result.error.empty() ? "the fetch failed" : result.error;
            const int st = result.value.http_status;
            out.transient = st == 0 || st == 401 || st == 408 || st == 429 || st >= 500;
            return out;
        }
        auto& content = result.value;
        if (content.bytes.empty()) {
            out.error = "the server returned no bytes";
            return out;
        }
        if (content.bytes.size() > api::disk_cache::kArtifactMaxBytes) {
            content.bytes.resize(static_cast<std::size_t>(api::disk_cache::kArtifactMaxBytes));
            content.truncated = true;
        }
        // The bytes outrank the header where they carry a signature:
        // production coerces active types away, and a video declared as
        // audio would otherwise draw a player that can't play it.
        std::string type = hanabi::artifact_sniff::media_type(content.bytes);
        if (type.empty()) type = ref.media_type;
        if (type.empty() && hanabi::artifact_sniff::usable(content.media_type))
            type = content.media_type;
        if (type.empty()) type = content.media_type;
        std::string file = ref.file;
        if (file.empty()) file = content.file_name;
        const std::string target = api::disk_cache::artifact_path(
            ref.id, ref.version, file, extension_for(file, type));
        if (target.empty()) {
            out.error = "no cache directory";
            return out;
        }
        if (!std::filesystem::exists(target) &&
            !api::disk_cache::store_artifact(target, content.bytes)) {
            out.error = "could not be written to the cache";
            return out;
        }
        if (content.truncated) {
            std::ofstream side(partial_of(target), std::ios::trunc);
            side << content.total_bytes << "\n";
        }
        content.bytes.clear();
        out.ok = true;
        out.path = target;
        out.media_type = type;
        out.file_name = file;
        out.truncated = content.truncated;
        out.total_bytes = content.total_bytes;
        return out;
    }

    static void poll(Slot& slot) {
        if (!slot.future.valid() ||
            slot.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        Fetched f = slot.future.get();
        if (f.ok) {
            slot.localPath = f.path;
            slot.mediaType = f.media_type;
            slot.fileName = f.file_name;
            slot.truncated = f.truncated;
            slot.totalBytes = f.total_bytes;
        } else {
            slot.failed = true;
            slot.transient = f.transient;
            slot.failure = f.error;
            slot.failedAt = std::chrono::steady_clock::now();
        }
    }

    static bool mark(api::ArtifactRef& ref, api::ArtifactFetch state, std::string reason = {}) {
        if (ref.fetch == state && ref.unavailable_reason == reason) return false;
        ref.fetch = state;
        ref.unavailable_reason = std::move(reason);
        return true;
    }

    bool resolve(AppComponent& app, const std::string& sessionId, api::Message& m) {
        api::ArtifactRef& ref = m.artifact_mut();
        api::ArtifactFetch settled;
        std::string reason;
        if (hanabi::artifact_policy::settle_without_fetch(ref, app.artifactWanted.count(key_of(ref)) > 0, settled, reason)) {
            bool changed = false;
            if (settled == api::ArtifactFetch::Ready) {
                if (ref.is_image() && m.image_path.empty()) {
                    m.image_path = ref.local_path;
                    changed = true;
                }
            } else if (!m.image_path.empty()) {
                m.image_path.clear();
                changed = true;
            }
            return mark(ref, settled, reason) || changed;
        }
        const std::string key = key_of(ref);
        auto it = slots_.find(key);
        if (it != slots_.end() && it->second.failed && it->second.transient &&
            std::chrono::steady_clock::now() - it->second.failedAt > kTransientRetry) {
            slots_.erase(it);
            it = slots_.end();
        }
        if (it == slots_.end()) {
            Slot slot;
            const std::string known = ref.has_metadata()
                ? api::disk_cache::artifact_path(ref.id, ref.version, ref.file,
                                                 extension_for(ref.file, ref.media_type))
                : std::string();
            if (!known.empty() && std::filesystem::exists(known)) {
                slot.localPath = known;
                slot.mediaType = ref.media_type;
                slot.fileName = ref.file;
                slot.totalBytes = cached_total(known, &slot.truncated);
            } else if (app.client_for(sessionId) && app.client_for(sessionId)->supports_artifacts()) {
                std::shared_ptr<api::Client> c = app.client;
                const api::ArtifactRef copy = ref;
                slot.future = std::async(std::launch::async,
                                         [c, sessionId, copy] { return run_fetch(c, sessionId, copy); });
            } else {
                slot.failed = true;
                slot.failure = "this backend serves no artifacts";
            }
            it = slots_.emplace(key, std::move(slot)).first;
        }
        Slot& slot = it->second;
        poll(slot);
        if (slot.failed) return mark(ref, api::ArtifactFetch::Unavailable, slot.failure);
        if (slot.localPath.empty()) return mark(ref, api::ArtifactFetch::Pending);
        ref.local_path = slot.localPath;
        ref.truncated = slot.truncated;
        if (slot.totalBytes > ref.size_bytes) ref.size_bytes = slot.totalBytes;
        if (!slot.mediaType.empty()) ref.media_type = slot.mediaType;
        if (ref.file.empty()) ref.file = slot.fileName;
        if (ref.is_image()) m.image_path = slot.localPath;
        return mark(ref, api::ArtifactFetch::Ready);
    }

    void for_each_with(Entity&, UIContext<InputAction>&, float) override {
        auto* app = find_singleton<AppComponent>();
        if (!app) return;
        // The cache epoch moves when downloaded files go away: a
        // cleanup, a clear, another backend. A row still holding the
        // old path would settle as Ready forever over a file that
        // isn't there, so the paths go and the ordinary fetch answers
        // again. Slots stay, because dropping a future mid-flight
        // would block the frame on it and their keys carry the epoch.
        if (const std::uint64_t epoch = api::disk_cache::epoch();
            epoch != epoch_) {
            epoch_ = epoch;
            for (Pane& pane : app->panes) {
                if (!pane.openSession) continue;
                for (api::Message& m : pane.openSession->messages) {
                    if (m.kind != api::EventKind::Artifact) continue;
                    api::ArtifactRef& ref = m.artifact_mut();
                    if (m.image_path == ref.local_path)
                        m.image_path.clear();
                    ref.local_path.clear();
                }
            }
        }
        app->artifactFetchPending = false;
        for (auto& [key, slot] : slots_) {
            poll(slot);
            if (slot.future.valid()) app->artifactFetchPending = true;
        }
        std::vector<std::string> observed;
        for (Pane& pane : app->panes) {
            if (!pane.openSession) continue;
            const std::string sessionId = pane.openSession->summary.id;
            auto& msgs = pane.openSession->messages;
            // Which rows are artifacts only moves when the transcript
            // does. Scanning every message of every pane in every frame
            // to rediscover the same handful -- usually none -- was a
            // whole-transcript walk a scroll paid per cell, so the rows
            // are remembered against the pane's mutation revision and
            // only they are resolved until it moves. A fetch landing
            // notes an update, which re-derives the rows once.
            const std::vector<std::size_t>& rows = artifact_rows(
                sessionId, pane.transcriptMutation.revision, msgs);
            for (const std::size_t i : rows) {
                if (i >= msgs.size()) continue;
                api::Message& m = msgs[i];
                if (m.kind != api::EventKind::Artifact) continue;
                observed.push_back(key_of(m.artifact()));
                if (resolve(*app, sessionId, m)) pane.note_transcript_update(i);
            }
        }
        for (auto it = slots_.begin(); it != slots_.end();) {
            const bool gone = std::find(observed.begin(), observed.end(), it->first) == observed.end();
            if (it->second.failed && it->second.transient && gone) it = slots_.erase(it);
            else ++it;
        }
    }

  private:
    struct RowsMemo {
        std::string sessionId;
        std::uint64_t revision = 0;
        std::size_t messages = 0;
        std::vector<std::size_t> rows;
    };
    const std::vector<std::size_t>& artifact_rows(
        const std::string& sessionId, std::uint64_t revision,
        const std::vector<api::Message>& msgs) {
        for (RowsMemo& m : rowsMemos_)
            if (m.sessionId == sessionId && m.revision == revision &&
                m.messages == msgs.size())
                return m.rows;
        std::vector<std::size_t> rows;
        for (std::size_t i = 0; i < msgs.size(); ++i)
            if (msgs[i].kind == api::EventKind::Artifact) rows.push_back(i);
        for (RowsMemo& m : rowsMemos_)
            if (m.sessionId == sessionId) {
                m = {sessionId, revision, msgs.size(), std::move(rows)};
                return m.rows;
            }
        if (rowsMemos_.size() >= 8) rowsMemos_.erase(rowsMemos_.begin());
        rowsMemos_.push_back({sessionId, revision, msgs.size(), std::move(rows)});
        return rowsMemos_.back().rows;
    }
    std::uint64_t epoch_ = 0;
    std::vector<RowsMemo> rowsMemos_;
    std::unordered_map<std::string, Slot> slots_;
};

}
