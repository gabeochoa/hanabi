#pragma once

// The one entity carrying a component, without building a query for it.
//
// EntityQuery is the right tool for a filtered set nobody has indexed. It
// isn't free: the query object, its heap filter, the shared pointer around
// that filter and the result vector all allocate, and Hanabi ran one every
// time a system wanted the app, the layout, the tab strip or the UI root.
// Steady state that's well over a hundred allocations a frame spent
// rediscovering four entities that never move.
//
// The collection already keeps a membership list per component, refreshed
// when components change and holding its capacity across refreshes. This
// merges pending entities the way force_merge did -- a tab created earlier
// in the frame has to be findable -- then reads that list. Order matches
// the query's: membership follows entity order, and extra components only
// filter it.

#include <afterhours/src/core/entity_helper.h>

namespace hanabi {

template <typename T>
inline const afterhours::Entities& entities_with(
    afterhours::EntityCollection& collection =
        afterhours::EntityHelper::get_default_collection()) {
    if (!collection.get_temp().empty()) collection.merge_entity_arrays();
    return collection.membership_for(
        afterhours::components::get_type_id<T>());
}

template <typename T, typename... Filters>
inline afterhours::Entity* first_entity_with(
    afterhours::EntityCollection& collection =
        afterhours::EntityHelper::get_default_collection()) {
    for (const auto& entity : entities_with<T>(collection))
        if (entity && entity->template has<T, Filters...>()) return entity.get();
    return nullptr;
}

template <typename T, typename... Filters>
inline T* first_component(
    afterhours::EntityCollection& collection =
        afterhours::EntityHelper::get_default_collection()) {
    afterhours::Entity* entity = first_entity_with<T, Filters...>(collection);
    return entity == nullptr ? nullptr : &entity->get<T>();
}

}  // namespace hanabi
