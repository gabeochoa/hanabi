#pragma once

#include <string>
#include <string_view>
#include <cstdio>
#include <cstdlib>

#include "../test_hooks.h"
#include "../ui/context_menu.h"
#include "../ui/control_state.h"
#include "components.h"
#include "pointer_state.h"
#include "ui_imports.h"
#include <afterhours/src/plugins/ui/text_input/text_input.h>

namespace ecs {

inline constexpr int kKeyPressFrames = 3;

inline hanabi::surface::MenuKeys take_menu_keys(AppComponent& app) {
    hanabi::surface::MenuKeys keys;
    keys.pointer_moved = pointer_state().ever_moved;
    if (app.escape == EscapeIntent::CloseContextMenu) {
        keys.key = hanabi::menu::Key::Cancel;
        app.escape = EscapeIntent::None;
    } else if (app.arrow == ArrowIntent::ContextMenu && app.arrowDelta != 0) {
        keys.key = app.arrowDelta > 0 ? hanabi::menu::Key::Down
                                      : hanabi::menu::Key::Up;
        app.arrow = ArrowIntent::None;
        app.arrowDelta = 0;
    } else if (app.menuLateral != 0) {
        keys.key = app.menuLateral > 0 ? hanabi::menu::Key::Right
                                       : hanabi::menu::Key::Left;
        app.menuLateral = 0;
    } else if (app.activate == ActivateIntent::ContextMenu) {
        keys.key = hanabi::menu::Key::Activate;
        app.activate = ActivateIntent::None;
    }
    return keys;
}

struct PointerStateSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>&, float) override {
        auto* ctx = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::ui::UIContext<InputAction>>();
        if (ctx == nullptr) return;
        record_hot(*ctx);

        if (keyHeld_ > 0) --keyHeld_;
        auto* app = find_singleton<AppComponent>();
        if (app != nullptr && app->activate != ActivateIntent::None &&
            ctx->focus_id != ctx->ROOT && takes_key_press(ctx->focus_id)) {
            keyPressed_ = ctx->focus_id;
            keyHeld_ = kKeyPressFrames;
        }
        if (keyHeld_ == 0) keyPressed_ = -1;
        if (keyPressed_ != -1)
            hanabi::control::keyboard_pressed_id() = keyPressed_;
        else if (app == nullptr || app->menuCursor.press_frames == 0)
            hanabi::control::keyboard_pressed_id() = -1;
        if (app != nullptr) app->menuCursor.tick_press();

        const afterhours::EntityID want = pressed_this_frame(*ctx);
        if (want != ctx->ROOT) apply_press(want);
        if (keyPressed_ != -1 && keyPressed_ != want) apply_press(keyPressed_);
        retire_unfocused_frame(*ctx);
    }

   private:
    // afterhours_gaps.md #636: EndUIContextManager returns before its
    // end-of-frame cleanup whenever focus is ROOT or FAKE. A disabled
    // widget still wins hit testing and claims active_id on press, but it
    // doesn't take focus, so releasing it left the pointer active and
    // every later click failed hit testing's is_active(ROOT) claim.
    //
    // This system already runs after the post-layout UI systems, so it can
    // do exactly the cleanup that was skipped, and only in the two states
    // that skipped it. While the button is down an unclaimed press becomes
    // FAKE, matching the library: a press that began on empty space mustn't
    // be claimed by a widget the pointer reaches later. The focus set goes
    // too, since nothing after post-layout reads it and stale ids would make
    // a later fallback think a removed widget was still live. The text
    // cache's public end_frame() only advances its prune generation, so
    // calling it here can't double-run — the library didn't reach it.
    static void retire_unfocused_frame(UIContext<InputAction>& ctx) {
        if (ctx.focus_id != ctx.ROOT && ctx.focus_id != ctx.FAKE) return;
        if (ctx.mouse.left_down) {
            if (ctx.is_active(ctx.ROOT)) ctx.set_active(ctx.FAKE);
        } else {
            ctx.set_active(ctx.ROOT);
        }
        ctx.prev_focus_index = -1;
        ctx.focused_ids.clear();
        if (auto* cache = afterhours::EntityHelper::get_singleton_cmp<
                afterhours::ui::TextMeasureCache>())
            cache->end_frame();
    }

    static void record_hot(const UIContext<InputAction>& ctx) {
        PointerState& state = pointer_state();
        ++state.frame;
        state.ever_moved = state.ever_moved || ctx.mouse.moved_this_frame;
        state.edge_last_frame = ctx.mouse.just_pressed || ctx.mouse.just_released;
        state.edge_hot = state.edge_last_frame ? ctx.hot_id : -1;
        state.hot = ctx.hot_id;
        state.hot_name.clear();
        auto opt = afterhours::ui::UICollectionHolder::getEntityForID(ctx.hot_id);
        if (opt.valid() && opt.asE().has<afterhours::ui::UIComponentDebug>())
            state.hot_name = opt.asE().get<afterhours::ui::UIComponentDebug>().name();
        // HANABI_CLICK_LOG=1: what the pointer pipeline decided on every
        // edge. A click that did nothing has two different causes with
        // the same symptom -- the app never saw the edge, or it saw it
        // and no listener took it -- and this line is what tells them
        // apart, since a covered window produces no line at all.
        if (state.edge_last_frame && std::getenv("HANABI_CLICK_LOG")) {
            const auto name_of = [](afterhours::EntityID id) {
                auto o = afterhours::ui::UICollectionHolder::getEntityForID(id);
                if (!o.valid() || !o.asE().has<afterhours::ui::UIComponentDebug>())
                    return std::string("-");
                return o.asE().get<afterhours::ui::UIComponentDebug>().name();
            };
            std::string down;
            for (const auto& ent :
                 afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
                if (!ent || !ent->has<afterhours::ui::HasClickListener>() ||
                    !ent->get<afterhours::ui::HasClickListener>().down)
                    continue;
                if (!down.empty()) down += ",";
                down += name_of(ent->id);
            }
            std::fprintf(stderr,
                         "[click] f%lu %s pos=%.0f,%.0f hot=%lld:%s active=%lld:%s "
                         "focus=%lld:%s moved=%d down=[%s]\n",
                         state.frame, ctx.mouse.just_pressed ? "press" : "release",
                         ctx.mouse.pos.x, ctx.mouse.pos.y,
                         static_cast<long long>(ctx.hot_id), name_of(ctx.hot_id).c_str(),
                         static_cast<long long>(ctx.active_id), name_of(ctx.active_id).c_str(),
                         static_cast<long long>(ctx.focus_id), name_of(ctx.focus_id).c_str(),
                         ctx.mouse.press_moved ? 1 : 0, down.c_str());
        }
    }

    static void apply_press(afterhours::EntityID id) {
        auto opt = afterhours::ui::UICollectionHolder::getEntityForID(id);
        if (!opt.valid() || !opt.asE().has<afterhours::HasColor>()) return;
        Entity& e = opt.asE();
        auto& color = e.get<afterhours::HasColor>();
        const afterhours::Color pressed =
            hanabi::control::press_over(surface_under(e));
        color.set(pressed);
        color.hover_color = pressed;
    }

    static afterhours::Color surface_under(const Entity& e) {
        const afterhours::Color own =
            e.get<afterhours::HasColor>().color();
        if (own.a > 0)
            return hanabi::control::effective_backdrop(own, own);
        if (!e.has<afterhours::ui::UIComponent>()) return theme::panel_bg();
        afterhours::EntityID up = e.get<afterhours::ui::UIComponent>().parent;
        for (int hop = 0; hop < 8 && up != -1; ++hop) {
            auto opt = afterhours::ui::UICollectionHolder::getEntityForID(up);
            if (!opt.valid()) break;
            const Entity& parent = opt.asE();
            if (parent.has<afterhours::HasColor>() &&
                parent.get<afterhours::HasColor>().color().a > 0)
                return parent.get<afterhours::HasColor>().color();
            if (!parent.has<afterhours::ui::UIComponent>()) break;
            up = parent.get<afterhours::ui::UIComponent>().parent;
        }
        return theme::panel_bg();
    }

    static bool takes_key_press(afterhours::EntityID id) {
        auto opt = afterhours::ui::UICollectionHolder::getEntityForID(id);
        if (!opt.valid()) return false;
        const Entity& e = opt.asE();
        if (!e.has<afterhours::ui::HasClickListener>()) return false;
        if (e.has<afterhours::text_input::HasTextInputState>() ||
            e.has<afterhours::text_input::HasTextAreaState>())
            return false;
        return takes_press(e);
    }

    static bool takes_press(const Entity& e) {
        return e.has<afterhours::HasColor>();
    }

    static afterhours::EntityID forced() {
        const std::string_view name = hanabi::test_hooks::forced_press_name();
        if (name.empty()) return -1;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponentDebug>()) continue;
            if (e->get<afterhours::ui::UIComponentDebug>().name() != name)
                continue;
            return takes_press(*e) ? e->id : -1;
        }
        return -1;
    }

    static afterhours::EntityID pressed_this_frame(
        const UIContext<InputAction>& ctx) {
        if (const afterhours::EntityID force = forced(); force != -1)
            return force;
        if (!pointer_state().ever_moved) return ctx.ROOT;
        if (!ctx.mouse.left_down || ctx.active_id == ctx.ROOT) return ctx.ROOT;
        if (ctx.hot_id != ctx.active_id) return ctx.ROOT;
        auto opt =
            afterhours::ui::UICollectionHolder::getEntityForID(ctx.active_id);
        if (!opt.valid() || !takes_press(opt.asE())) return ctx.ROOT;
        return ctx.active_id;
    }

    afterhours::EntityID keyPressed_ = -1;
    int keyHeld_ = 0;
};

}  // namespace ecs
