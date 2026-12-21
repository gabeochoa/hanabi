#pragma once

// The transcript's own chrome states: the copy under a connecting
// banner, the earlier-history row at the top, and the mark beside the
// pane title. Pure, because each one is a decision a screenshot can
// show but only a test can hold -- which copy may stand, when a page
// may be prefetched, and which states earn a mark at all.

#include <cstdint>
#include <string>

#include "../ecs/thread_model.h"

namespace hanabi::transcript_chrome {

// What a pane shows while a thread loads. A copy of the thread being
// asked for stays on screen under a connecting banner; a copy of a
// different thread is not that thread's last copy, so a switch with
// nothing held keeps the spinner rather than dressing the old
// conversation up as the new one.
enum class Load { Copy, Connecting, Spinner };

inline Load load_state(bool has_copy, bool copy_is_target, bool loading,
                       bool pending) {
    if (has_copy && copy_is_target)
        return loading || pending ? Load::Connecting : Load::Copy;
    return Load::Spinner;
}

inline constexpr float kConnectingH = 31.0f;

// "updated 188d ago", in days however old the copy is. The sidebar's
// compact ladder turns that into months, which is right for a row and
// wrong here: the banner's whole job is saying how stale the words
// under it are, and 188 days says it better than 6mo.
inline std::string updated_label(std::int64_t at, std::int64_t now) {
    if (at <= 0) return {};
    std::int64_t s = now - at;
    if (s < 0) s = 0;
    if (s < 60) return "updated just now";
    if (s < 3600) return "updated " + std::to_string(s / 60) + "m ago";
    if (s < 86400) return "updated " + std::to_string(s / 3600) + "h ago";
    return "updated " + std::to_string(s / 86400) + "d ago";
}

// The earlier-history row. At rest it's the reader's own control, a
// centred "Load earlier messages"; while a page is in flight the same
// row holds three quiet dots and no words. One height for both, so
// pressing the control doesn't move the transcript under the reader.
enum class Earlier { None, Load, Paging };

inline Earlier earlier_state(bool has_more, bool loading, bool requested) {
    if (loading || requested) return Earlier::Paging;
    return has_more ? Earlier::Load : Earlier::None;
}

inline constexpr float kEarlierRowH = 23.0f;
inline constexpr float kEarlierGap = 6.0f;  // the stack's item spacing
inline float earlier_h(Earlier state) {
    return state == Earlier::None ? 0.0f : kEarlierRowH + kEarlierGap;
}

// Prefetching keeps its place for a thread taller than the pane: on
// open, because jump-to-start and Home have to have a start to land on,
// and again once the reader scrolls toward the top. Firing within two
// viewports of the top unconditionally also caught every short thread,
// which fetched its whole history on open and left the resting row
// nothing to be seen on.
//
// `automatically` is the reader's choice, and it gates only this. The
// resting row above doesn't read it, so somebody who'd rather not fetch a
// whole history they may never scroll to still loads it in one press.
// The cost is the one the open arm exists to avoid: Home lands on the
// start of what's loaded, not the start of the thread.
inline bool should_prefetch(bool has_more, bool loading, bool requested,
                            bool blocked, bool automatically,
                            bool pinned_to_bottom, float scroll_y,
                            float view_h, float content_h,
                            bool opening = false) {
    if (!automatically || !has_more || loading || requested || blocked ||
        content_h <= view_h)
        return false;
    if (opening) return true;
    return !pinned_to_bottom && scroll_y <= view_h * 2.0f;
}

// An empty tail is not an empty conversation. The opening window counts
// journal frames, and a dormant session's newest frames can all be the
// platform's bookkeeping, so the attach carries a node, a model and a
// plan while the fold produces no rows at all. Neither trigger above can
// rescue that pane: there's no content taller than the view to prefetch
// for, and no scroll for the reader to approach the top with. The
// reference pages at the door the panel opened, until rows land or the
// history runs out, and this is the same decision in hanabi's terms --
// its one backward read already walks the bounded history, so a pane
// asks once per open rather than in a loop. `automatically` doesn't
// appear here, because that choice is about history above a transcript
// somebody can read; this is the transcript.
//
// A read still in flight owns the pane first. The disk copy may be the
// empty one and the network answer behind it may carry the rows, and
// racing the two would let whichever landed last decide the pane.
inline bool empty_tail_should_page(bool messages_empty, bool has_more,
                                   bool loading, bool requested,
                                   bool fetch_pending, bool already_asked) {
    return messages_empty && has_more && !loading && !requested &&
           !fetch_pending && !already_asked;
}

// "Start this conversation" is a claim about the session, so only a
// session with no rows, nothing older behind them and no failed fetch
// gets to make it. A refusal or a page that never answered says nothing
// about whether the conversation is empty; its banner and Retry stand
// instead. While history exists the earlier-history row does the same:
// dots while the page is on its way, and the reader's control if that
// page came back with nothing drawable.
inline bool shows_empty_transcript(bool messages_empty, bool has_more,
                                   bool loading, bool requested,
                                   bool fetch_failed) {
    return messages_empty && !fetch_failed &&
           earlier_state(has_more, loading, requested) == Earlier::None;
}

// The mark beside the pane title. Idle draws nothing, so the title
// starts at the band's own 16pt edge; a working run takes the small
// orange dot in either icon set, and the states that want the reader
// keep the shared status mark.
enum class HeaderMark { None, WorkingDot, Status };

inline HeaderMark header_mark(ecs::model::StatusGlyph glyph) {
    if (glyph == ecs::model::StatusGlyph::Idle) return HeaderMark::None;
    if (glyph == ecs::model::StatusGlyph::Running)
        return HeaderMark::WorkingDot;
    return HeaderMark::Status;
}

}  // namespace hanabi::transcript_chrome
