// Element cards, apart from the transcript that hosts them. See
// element_card.h for why the seam is one call.
#include "system_prelude.h"

#include "element_renderer.h"

namespace ecs::element_ui {

float card(Host& host, const api::ElementFacts& facts,
           UIContext<InputAction>* ctx, const api::elements::CardPlan& plan,
           float w, Entity* parent, theme::Color ground) {
    Renderer renderer(host, facts, ctx);
    return renderer.card(plan, w, {parent, 0.0f, 0.0f}, ground);
}

}  // namespace ecs::element_ui
