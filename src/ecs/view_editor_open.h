#pragma once
// Opening the view editor, without the editor itself: Settings and the
// sidebar both send a reader there.
#include <cstdint>
#include <ctime>
#include <string>
#include <utility>
#include "../settings.h"
#include "components.h"
namespace ecs {
inline void open_view_editor(AppComponent& app, const std::string& id = "") {
    AppComponent::ViewEditor ed;
    ed.open = true;
    ed.focusFrames = 3;
    ed.id = id;
    if (const auto* v = Settings::get().saved_views().find(id); v != nullptr) {
        ed.name = v->name;
        ed.nameTouched = true;
        ed.query = v->query;
        ed.glyph = v->glyph.empty() ? "filter" : v->glyph;
        ed.placement = v->placement;
        ed.badge = v->badge;
        ed.sort = v->sort.value_or("");
        ed.grouping = v->grouping.value_or("");
        ed.needsYouFirst = v->needsYouFirst.value_or(false);
        ed.alsoFilters = v->alsoFiltersSidebar;
    } else {
        ed.query = app.searchQuery;
        ed.name = hanabi::views::auto_name(
            ed.query, static_cast<std::int64_t>(std::time(nullptr)));
    }
    app.viewEditor = std::move(ed);
}

}  // namespace ecs
