#pragma once

// Drawing an element card, as far as the transcript is concerned.
//
// The renderer itself is 4,800 lines of pieces -- tables, charts, controls,
// the broker -- and it was compiling inside the main pane, which is already
// the longest unit in the build by a wide margin. The transcript only ever
// asked it two things: how tall is this card, and draw it here. Both are the
// same call with a parent or without one, because one pass measures and
// draws, so that's the whole seam. element_unit.cpp owns the renderer.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "ui_imports.h"

namespace api::elements {
struct CardPlan;
}

namespace ecs::element_ui {

// What only the transcript owns: the session's address, the markdown block
// renderer, and the row-dirty callback a height change needs.
struct Host {
    std::string session_id;
    std::string
        session_page;  // the session on the web, for doors and dock links
    std::string origin;
    std::string tracker_base;  // empty: tracker ids stay plain text
    std::string tracker_base;  // empty: tracker ids stay plain text
    bool advertised = false;  // elements_v1 on this attach
    bool owner = false;
    std::shared_ptr<api::Client> client;
    std::vector<api::Session::ElementSendRecord> sends;
    std::function<float(const std::string&, float)> markdown_h;
    std::function<void(UIContext<InputAction>&, Entity&, const std::string&,
                       float)>
        markdown;
    std::function<void()> dirty;
    std::function<void(const std::string&)> open_url;
    std::uint64_t frame = 0;
    bool table_tools = false;  // sort, filter and copy on every table
    bool session_running = false;  // spinners in a settled thread stand still
};

// The whole card under its caption, door included. A null parent measures.
float card(Host& host, const api::ElementFacts& facts,
           UIContext<InputAction>* ctx, const api::elements::CardPlan& plan,
           float w, Entity* parent, theme::Color ground);

}  // namespace ecs::element_ui
