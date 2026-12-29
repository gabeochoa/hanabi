#pragma once

// What the transcript build knew, kept for the accessibility document
// that runs after layout.
//
// The document can't work this out for itself. Which rows the ledger
// materialized, where the reading column sits inside the scroller, and
// how much furniture stands above row zero are all answers the build
// reaches on its way past, and re-deriving any of them in a later
// system would be a second layout that agrees until it doesn't. So
// the build leaves the facts here, one slot a pane, and the document
// system reads the scroller entity itself for the frame and offset
// layout finally gave it.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace ecs::transcript_document_geometry {

struct PaneGeometry {
    std::string session;
    std::string ledger_key;
    long long scroll_entity = -1;
    std::size_t first = 0;  // the materialized window, overscan included
    std::size_t last = 0;
    float gutter = 0.0f;      // the reading column inside the scroller
    float column_w = 0.0f;
    float origin_y = 0.0f;    // row zero in content coordinates
};

inline std::vector<PaneGeometry>& panes() {
    static std::vector<PaneGeometry> all;
    return all;
}

inline void record(std::size_t pane, std::string_view session,
                   std::string_view ledger_key, long long scroll_entity,
                   std::size_t first, std::size_t last, float gutter,
                   float column_w, float origin_y) {
    std::vector<PaneGeometry>& all = panes();
    if (all.size() <= pane) all.resize(pane + 1);
    // Assigning the strings only where they moved: this runs every
    // frame a transcript builds, and a steady pane shouldn't pay two
    // allocations to be told what it already knows.
    PaneGeometry& slot = all[pane];
    if (slot.session != session) slot.session.assign(session);
    if (slot.ledger_key != ledger_key) slot.ledger_key.assign(ledger_key);
    slot.scroll_entity = scroll_entity;
    slot.first = first;
    slot.last = last;
    slot.gutter = gutter;
    slot.column_w = column_w;
    slot.origin_y = origin_y;
}

inline const PaneGeometry* at(std::size_t pane) {
    const std::vector<PaneGeometry>& all = panes();
    return pane < all.size() ? &all[pane] : nullptr;
}

}  // namespace ecs::transcript_document_geometry
