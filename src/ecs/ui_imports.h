#pragma once

// Shared UI type aliases for ECS system headers. Include at file scope.

#include <afterhours/src/core/system.h>
#include "../entity_lookup.h"
#include "../input_mapping.h"
#include "../rl.h"
#include "../ui/div.h"
#include "../ui/presets.h"
#include "../ui/theme.h"
#include "../ui/viewport.h"
#include "../ui/widget_epoch.h"
#include "../util/scroll_prefs.h"
#include "../ui_context.h"
#include "components.h"

using afterhours::Entity;
using afterhours::EntityHelper;
using afterhours::EntityQuery;
using afterhours::ui::UIContext;
using afterhours::ui::imm::ComponentConfig;
using afterhours::ui::imm::divider;
using afterhours::ui::imm::mk;
using afterhours::ui::pixels;
using afterhours::ui::h720;
using afterhours::ui::w1280;
using afterhours::ui::percent;
using afterhours::ui::children;
using afterhours::ui::FlexDirection;
using afterhours::ui::AlignItems;
using afterhours::ui::JustifyContent;
using afterhours::ui::ComponentSize;
using afterhours::ui::Padding;
using afterhours::ui::Margin;
using afterhours::ui::TextAlignment;
using afterhours::ui::FontSize;
using afterhours::ui::FlexWrap;
using afterhours::ui::Overflow;
using afterhours::ui::TextOverflow;
using afterhours::ui::Axis;
using afterhours::ui::ClickActivationMode;
using afterhours::ui::resolve_to_pixels;

namespace ecs {

using hanabi::ui::built_config;
using hanabi::ui::button;
using hanabi::ui::div;

// Find the first singleton component of type T (optionally requiring more).
// Membership, not a query: see entity_lookup.h for what the query cost.
template <typename T, typename... Filters>
inline T* find_singleton() {
    return hanabi::first_component<T, Filters...>();
}

// Find the first entity carrying component T (optionally plus filters).
template <typename T, typename... Filters>
inline Entity* find_singleton_entity() {
    return hanabi::first_entity_with<T, Filters...>();
}

}  // namespace ecs
