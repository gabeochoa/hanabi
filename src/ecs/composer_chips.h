#pragma once

// The composer's chips, between the pure token model
// (ui/context_chips.h) and the app: what this draft knows about, and how
// a door away from the field puts a chip at its caret.

#include <string>

#include "../api/disk_cache.h"
#include "../ui/context_chips.h"
#include "../ui/theme.h"
#include "components.h"
#include "pane_state.h"

namespace ecs::composer_chips {

// What may dress up as a chip in this draft. Skills come from the
// session's own catalog once it has arrived -- a name nobody vouched for
// stays text -- and files from what's staged here, so a reference pasted
// from another composer doesn't claim a file this draft can't send.
inline hanabi::chips::Known known_for(const AppComponent& app,
                                      const std::string& sessionId,
                                      const model::PaneState& state) {
    hanabi::chips::Known known;
    known.webBase = app.webBaseUrl;
    if (const auto it = app.skillCatalogs.find(sessionId);
        it != app.skillCatalogs.end() &&
        it->second.state == AppComponent::SkillCatalog::State::Ready)
        for (const auto& row : it->second.rows)
            if (row.kind != "command") known.skills.push_back(row.name);
    for (const auto& file : state.attachments)
        if (!file.name.empty()) known.attachments.push_back(file.name);
    return known;
}

// What a thread or Space chip calls itself on screen, resolved against
// the catalog as it stands now. Only something this client holds gets a
// name, for the reason the transcript's thread links already follow: the
// display must not show a name the reader couldn't already see.
inline std::string thread_name(const AppComponent& app,
                               const hanabi::chips::Chip& chip) {
    if (chip.space) {
        for (const auto& space : app.spaces)
            if (space.id == chip.value) return "@" + space.name;
        return {};
    }
    const api::SessionSummary* s = app.find_summary(chip.value);
    return s == nullptr ? std::string()
                        : "@" + hanabi::mention::row_title(*s);
}

// A thread token with room for the name it will draw. Measured at a
// plain composer size rather than this frame's zoom: the room scales
// with the text either way, because both are the same glyphs.
inline std::string thread_token_for(const std::string& id,
                                    const std::string& title) {
    const std::string bare = hanabi::chips::thread_token(id);
    const float want = theme::text_px("@" + title, 14.0f) + 6.0f;
    const float have = theme::text_px(bare, 14.0f);
    const float space = std::max(1.0f, theme::text_px("\xc2\xa0", 14.0f));
    if (want <= have) return bare;
    return hanabi::chips::thread_token(
        id, static_cast<std::size_t>((want - have) / space) + 1);
}

// Put a token at this composer's caret and say where the caret goes next.
// The field itself catches up next frame, the way every outside draft
// write already works; `pendingCaret` is what keeps that catch-up from
// parking the caret at the end of the draft instead.
inline void insert(AppComponent& app, int paneIndex,
                   const api::OutgoingTarget& target,
                   const std::string& token, long long caretInToken) {
    auto& state = model::pane_states().touch(
        model::pane_key(target.pane_index, target.draft_key));
    const auto put = hanabi::chips::insert_at(
        state.replyDraft, state.composerCaret, token,
        known_for(app, target.session_id, state));
    state.replyDraft = put.text;
    state.pendingCaret = static_cast<long long>(
        caretInToken < 0 ? put.tokenEnd
                         : put.tokenBegin +
                               static_cast<std::size_t>(caretInToken));
    state.composerCaret = static_cast<std::size_t>(state.pendingCaret);
    const std::string key =
        model::persisted_reply_key(target.pane_index, target.draft_key);
    api::disk_cache::save_draft_state_async(
        key, api::disk_cache::Draft{state.replyDraft, state.attachments});
    state.persistedReplyDraft = state.replyDraft;
    app.focusedPane = paneIndex;
    app.request_composer_focus();
}

// A quote chip, with the caret in its empty comment: the reader quoted
// the line to say something about it, and the comment is where that goes.
inline void insert_quote(AppComponent& app, int paneIndex,
                         const api::OutgoingTarget& target,
                         const std::string& excerpt) {
    const std::string token = hanabi::chips::quote_token(excerpt);
    insert(app, paneIndex, target, token,
           static_cast<long long>(token.size() - 1));
}

}  // namespace ecs::composer_chips
