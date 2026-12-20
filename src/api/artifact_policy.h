#pragma once

// When an artifact's bytes are fetched, and when they aren't needed yet.
//
// A picture and a playable clip are part of the row, so they fetch when the
// row appears. Everything else waits until a reader opens it: a thread can
// carry a dozen reports and a video, and opening the conversation shouldn't
// download all of it to draw a list of names. Clicking a row marks it
// wanted, and from there every type fetches -- a Markdown report to read, a
// PDF to offer exits for, a file too large to preview to draw its first
// 32 MB with a banner. Nothing settles as "unsupported" any more, because
// that was a dead end where the reference has a download.

#include <string>
#include <string_view>

#include "disk_cache.h"
#include "types.h"

namespace hanabi::artifact_policy {

inline bool drawable(std::string_view media_type) {
    api::ArtifactRef probe;
    probe.media_type = std::string(media_type);
    return probe.is_image();
}

// Audio the player can play (AVFoundation's formats). Fetched like an image,
// then played from the row (ui/audio_player.h). Other audio -- webm, ogg --
// says it cannot be played here, and still opens to its exits.
inline bool playable_audio(std::string_view media_type) {
    return media_type == "audio/wav" || media_type == "audio/x-wav" || media_type == "audio/wave" ||
           media_type == "audio/mpeg" || media_type == "audio/mp3" || media_type == "audio/mp4" ||
           media_type == "audio/x-m4a" || media_type == "audio/aac" || media_type == "audio/aiff" ||
           media_type == "audio/x-aiff" || media_type == "audio/flac";
}

inline bool unplayable_audio(std::string_view media_type) {
    return media_type.rfind("audio/", 0) == 0 && !playable_audio(media_type);
}

// What the row itself draws. A picture or clip larger than the preview cap
// doesn't fetch unasked either: its prefix wouldn't decode, and the reader
// who wants it can ask. An artifact with no metadata at all fetches, because
// the read is the only thing that can name it.
inline bool proactive(const api::ArtifactRef& ref) {
    if (!ref.has_metadata()) return true;
    if (ref.size_bytes > api::disk_cache::kArtifactMaxBytes) return false;
    return drawable(ref.media_type) || playable_audio(ref.media_type);
}

inline bool settle_without_fetch(const api::ArtifactRef& ref, bool wanted,
                                 api::ArtifactFetch& state, std::string& reason) {
    reason.clear();
    if (ref.hidden) {
        state = api::ArtifactFetch::Idle;
        return true;
    }
    if (!wanted && unplayable_audio(ref.media_type)) {
        state = api::ArtifactFetch::Unavailable;
        reason = "this audio format cannot be played here";
        return true;
    }
    if (!ref.local_path.empty()) {
        state = api::ArtifactFetch::Ready;
        return true;
    }
    if (wanted || proactive(ref)) return false;
    state = api::ArtifactFetch::Idle;
    return true;
}

// The fetch identity a click names and the fetch system answers. One
// spelling, because a row that wanted a different key than the system
// fetched would wait forever. The cache epoch leads it: two endpoints can
// mint the same artifact id, and neither may serve the other's bytes.
inline std::string key_of(const api::ArtifactRef& ref) {
    return std::to_string(api::disk_cache::epoch()) + ":" + ref.id + "@" +
           ref.version + "@" + ref.file;
}

}
