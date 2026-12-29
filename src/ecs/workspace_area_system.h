#pragma once

// The frame around ecs/workspace_areas.h: note where the reader is, and
// service a step F6 asked for from the finished tree.
//
// Registered after post-layout for the same reason the keyboard claim
// is. Only then is the tab order this frame's, with every control that
// was actually drawn in it and nothing that wasn't -- a folded sidebar,
// a closed panel and a pane with no composer simply don't appear, so
// "which areas are on screen" never needs a second opinion kept in
// step with the renderers. Focus set here wears its ring from the next
// frame, which is also the frame the control's own focused state
// (a field's caret, a row's anchor) is built from it.
//
// The whole tree is walked only on a frame that has a step to service.
// Every other frame classifies the one focused control, which is all
// the memory needs.

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../ui/focus_visible.h"
#include "components.h"
#include "ui_imports.h"
#include "workspace_areas.h"

namespace ecs {

struct WorkspaceAreaSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr) return;
        model::WorkspaceFocus& focus = app->workspaceFocus;

        // Where the reader is, however they got there. A sheet or a menu
        // observes as no area and leaves the memory alone, so closing
        // one doesn't cost the place underneath it.
        if (const auto here = control_of(ctx.focus_id))
            focus.observe(here->area, static_cast<long long>(here->id),
                          here->name);
        if (app->pendingButtonPress >= 0) {
            auto opt = afterhours::ui::UICollectionHolder::getEntityForID(
                static_cast<afterhours::EntityID>(app->pendingButtonPress));
            app->pendingButtonPress = -1;
            if (opt.valid() && opt->has<afterhours::ui::HasClickListener>()) {
                auto& listener = opt->get<afterhours::ui::HasClickListener>();
                if (listener.cb) listener.cb(**opt);
                listener.down = true;
            }
        }
        if (focus.pendingSteps == 0) return;
        const int steps = focus.pendingSteps;
        focus.pendingSteps = 0;

        std::vector<Control> controls;
        const std::vector<afterhours::EntityID> order =
            ctx.focus_order.empty() ? ctx.build_tab_order() : ctx.focus_order;
        controls.reserve(order.size());
        std::array<bool, 5> present{};
        for (const afterhours::EntityID id : order)
            if (auto control = control_of(id)) {
                present[static_cast<std::size_t>(
                    model::workspace_area_index(control->area))] = true;
                controls.push_back(std::move(*control));
            }

        model::WorkspaceArea target = focus.current;
        const int delta = steps < 0 ? -1 : 1;
        for (int i = 0; i < (steps < 0 ? -steps : steps); ++i)
            target = model::workspace_area_step(target, delta, present);
        if (target == model::WorkspaceArea::None) return;

        const Control* chosen = nullptr;
        const model::RememberedFocus& remembered = focus.of(target);
        // The exact control first, then one with its name (a rebuilt
        // widget), then the area's own door, then whatever it holds.
        for (const Control& control : controls)
            if (control.area == target &&
                static_cast<long long>(control.id) == remembered.entity) {
                chosen = &control;
                break;
            }
        if (chosen == nullptr && !remembered.name.empty())
            for (const Control& control : controls)
                if (control.area == target && control.name == remembered.name) {
                    chosen = &control;
                    break;
                }
        if (chosen == nullptr)
            for (const std::string_view door :
                 model::workspace_area_doors(target)) {
                for (const Control& control : controls) {
                    if (control.area != target || chosen != nullptr) continue;
                    for (const std::string& name : control.chain)
                        if (name == door) chosen = &control;
                }
                if (chosen != nullptr) break;
            }
        if (chosen == nullptr)
            for (const Control& control : controls)
                if (control.area == target) {
                    chosen = &control;
                    break;
                }
        if (chosen == nullptr) return;
        ctx.set_focus(chosen->id);
        focus.observe(target, static_cast<long long>(chosen->id), chosen->name);
        // F6 moves focus on purpose, so the ring belongs on screen even
        // though Tab wasn't the key that moved it (ui/focus_visible.h).
        hanabi::ui::focus_visible::armed() = true;
    }

   private:
    struct Control {
        afterhours::EntityID id;
        model::WorkspaceArea area;
        std::string name;                // nearest named entity
        std::vector<std::string> chain;  // the control and its ancestors
    };

    static std::optional<Control> control_of(afterhours::EntityID id) {
        auto opt = afterhours::ui::UICollectionHolder::getEntityForID(id);
        if (!opt.valid() || !opt->has<afterhours::ui::UIComponent>())
            return std::nullopt;
        Control control{id, model::WorkspaceArea::None, {}, {}};
        afterhours::EntityID at = id;
        for (int depth = 0; depth < 64 && at >= 0; ++depth) {
            auto here = afterhours::ui::UICollectionHolder::getEntityForID(at);
            if (!here.valid()) break;
            if (here->has<afterhours::ui::UIComponentDebug>()) {
                const std::string& name =
                    here->get<afterhours::ui::UIComponentDebug>().name();
                if (!name.empty()) {
                    if (control.name.empty()) control.name = name;
                    control.chain.push_back(name);
                }
            }
            if (!here->has<afterhours::ui::UIComponent>()) break;
            at = here->get<afterhours::ui::UIComponent>().parent;
        }
        std::vector<std::string_view> names;
        names.reserve(control.chain.size());
        for (const std::string& name : control.chain) names.push_back(name);
        control.area = model::workspace_area_of(names);
        if (control.area == model::WorkspaceArea::None) return std::nullopt;
        return control;
    }
};

}  // namespace ecs
