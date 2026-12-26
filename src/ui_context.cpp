// The one unit that instantiates the library's UI systems. See ui_context.h
// for why these definitions don't live in the header.
#include "ui_context.h"

#include <afterhours/src/plugins/modal.h>
#include <afterhours/src/plugins/toast.h>

namespace ui_imm {

void registerUIPreLayoutSystems(afterhours::SystemManager& manager) {
    afterhours::ui::register_before_ui_updates<InputAction>(manager);
}

namespace {

// The library's HandleTabbing, with the same answers and without its
// tree. build_tab_order kept a std::set of visited ids -- a heap node
// a widget, every frame, afterhours_gaps.md #622 -- then the system
// inserted the order into a linear-scan set one id at a time and
// re-derived whether every widget could take focus in its own
// iteration, inert-ancestor walk included. Entities carry an
// app-owned stamp word for exactly this, so visited and focusable
// are two bits beside a generation, the focus set is the order
// itself (the walk already deduped it), and the iteration reads the
// stamp. Tab itself still goes through the library's process_tabbing
// and move_focus, which rebuild the order their own way on the rare
// frame somebody presses it; this only stops paying for that shape
// on every frame nobody does.
struct HandleTabbing
    : afterhours::ui::SystemWithUIContext<InputAction> {
    UIContextType* context = nullptr;
    std::uint64_t generation_ = 0;

    bool tab_focusable(const afterhours::Entity& e) const {
        return context->is_tab_focusable(e);
    }
    void stamp(afterhours::Entity& e, bool tab) {
        const bool can =
            tab && !e.hasTag(afterhours::ui::UITag::DrawOnly);
        e.user_data = (generation_ << 2) | (tab ? 1u : 0u) |
                      (can ? 2u : 0u);
    }

    void once(float) override {
        context = afterhours::EntityHelper::get_singleton_cmp<UIContextType>();
        if (!context) return;
        if (++generation_ == 0) ++generation_;
        auto& order = context->focus_order;
        order.clear();
        const auto visit = [&](auto&& self, afterhours::Entity& entity) -> void {
            if ((entity.user_data >> 2) == generation_) return;
            const bool tab = tab_focusable(entity);
            stamp(entity, tab);
            if (tab) order.push_back(entity.id);
            if (!entity.has<afterhours::ui::UIComponent>()) return;
            for (const afterhours::EntityID child_id :
                 entity.get<afterhours::ui::UIComponent>().children) {
                auto child =
                    afterhours::ui::UICollectionHolder::getEntityForID(child_id);
                if (child.has_value() &&
                    child.asE().has<afterhours::ui::UIComponent>())
                    self(self, child.asE());
            }
        };
        const auto& entities =
            afterhours::ui::UICollectionHolder::get().collection.get_entities();
        for (const auto& e : entities)
            if (e && e->has<afterhours::ui::UIComponent>() &&
                e->get<afterhours::ui::UIComponent>().parent == -1)
                visit(visit, *e);
        for (const auto& e : entities)
            if (e && (e->user_data >> 2) != generation_) {
                const bool tab = tab_focusable(*e);
                stamp(*e, tab);
                if (tab) order.push_back(e->id);
            }
        // Normally empty here (the end of a frame clears it), so the
        // order IS the set. A frame that ended unfocused left ids
        // behind, and the library unions them; keep that, rarely.
        if (context->focused_ids.empty())
            context->focused_ids.ids = order;
        else
            for (const auto id : order) context->focused_ids.insert(id);
        if (!order.empty()) grab(order.front());
    }

    // try_to_grab without the insert: the id is in the focus set by
    // construction, and inserting it again was a linear scan a widget.
    void grab(afterhours::EntityID id) {
        if (!context->has_focus(context->ROOT)) return;
        if (context->grab_initial_focus) {
            context->set_focus(id, afterhours::ui::FocusSource::Grab);
            return;
        }
        if (context->pressed_forward_navigation())
            context->set_focus(id, afterhours::ui::FocusSource::Explicit);
    }

    void for_each_with(afterhours::Entity& entity,
                       afterhours::ui::UIComponent&, float) override {
        if (!context) return;
        if ((entity.user_data >> 2) != generation_) {
            // Built after the walk: ask the library, the slow way, once.
            if (!afterhours::ui::can_be_focused(*context, entity)) return;
            context->try_to_grab(entity.id);
            context->process_tabbing(entity.id);
            return;
        }
        if (!(entity.user_data & 2u)) return;
        grab(entity.id);
        context->process_tabbing(entity.id);
    }
};

}  // namespace

void registerUIPostLayoutSystems(afterhours::SystemManager& manager) {
    // The library's bridge, in its own order, with the one system
    // above swapped for its twin. Composing the list here instead
    // would freeze an order a pin bump is allowed to change.
    auto bridge = std::make_unique<
        afterhours::ui::UIPluginPostUpdateBridge<InputAction>>();
    for (auto& system : bridge->systems)
        if (dynamic_cast<afterhours::ui::HandleTabbing<InputAction>*>(
                system.get()) != nullptr)
            system = std::make_unique<HandleTabbing>();
    manager.register_update_system(std::move(bridge));
    if (!afterhours::EntityHelper::has_singleton<
            afterhours::ui::TooltipState>()) {
        afterhours::Entity& e =
            afterhours::EntityHelper::createPermanentEntity();
        e.addComponent<afterhours::ui::TooltipState>();
        afterhours::EntityHelper::registerSingleton<
            afterhours::ui::TooltipState>(e);
    }
    manager.register_update_system(
        std::make_unique<afterhours::ui::UpdateTooltips<InputAction>>());
}

void registerUIRenderSystems(afterhours::SystemManager& manager) {
    afterhours::ui::register_render_systems<InputAction>(manager);
}

void registerToastSystems(afterhours::SystemManager& manager) {
    afterhours::toast::enforce_singletons(manager);
    afterhours::toast::register_update_systems(manager);
    afterhours::toast::register_layout_systems<InputAction>(manager);
}

void registerModalSystems(afterhours::SystemManager& manager) {
    afterhours::modal::enforce_singletons(manager);
    afterhours::modal::register_update_systems<InputAction>(manager);
}

void registerModalRenderSystems(afterhours::SystemManager& manager) {
    afterhours::modal::register_render_systems<InputAction>(manager);
}

}  // namespace ui_imm
