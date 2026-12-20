#pragma once

// The transcript's Markdown renderer, lent to the surfaces that aren't the
// transcript.
//
// The renderer lives in MainPaneSystem because almost everything it touches
// is the transcript's: the reading column, selection, link cards, the fold
// state of a table. An artifact report wants exactly that renderer and none
// of the conversation around it, and the element cards already settled how
// this goes -- the host hands in what only the transcript owns
// (element_renderer.h). This is the same seam for a system that runs after
// the main pane rather than inside it, with the window the element cards
// don't need: a report page is several screens tall, so the renderer has to
// be told which part of it a reader can see or it builds every line of every
// page on every frame.

#include <functional>
#include <string>

#include "ui_imports.h"

namespace ecs::markdown_host {

struct Host {
    std::function<float(const std::string&, float)> height;
    // Draw `text` at `width`, building only what falls inside
    // [win_top, win_bot] in the caller's content coordinates, where the
    // body's own top sits at `body_top`. `find` paints its bands.
    std::function<void(UIContext<InputAction>&, Entity&, const std::string&, float, float,
                       float, float, const std::string&)>
        draw;
    bool ready() const { return height && draw; }
};

inline Host& host() {
    static Host h;
    return h;
}

}
