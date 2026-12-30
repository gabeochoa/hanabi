#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "../a11y_bridge.h"
#include "../util/prof.h"
#include "../ui/accessibility.h"
#include "../ui/control_state.h"
#include "components.h"
#include "ui_imports.h"

namespace ecs {

struct AccessibilityActionSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>&, float) override {
        const unsigned long long queued = native_a11y_take_pressed();
        if (queued == 0) return;
        const auto id = static_cast<afterhours::EntityID>(queued - 1ULL);
        auto opt = afterhours::ui::UICollectionHolder::getEntityForID(id);
        if (!opt.valid()) return;
        Entity& e = opt.asE();
        if (!e.has<afterhours::ui::HasClickListener>()) return;
        if (e.has<afterhours::ui::IsDisabled>()) return;
        auto& listener = e.get<afterhours::ui::HasClickListener>();
        listener.down = true;
        if (listener.cb) listener.cb(e);
    }
};

struct PublishAccessibilitySystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        hanabi::prof::Scope _p("a11y.publish");
        std::size_t signature = 1469598103934665603ULL;
        const auto mix = [&signature](std::size_t v) {
            signature = (signature ^ v) * 1099511628211ULL;
        };

        // One walk. The signature pass and the node pass used to be
        // two full trips over the entity collection, and scrolling
        // changes the signature every frame, so the second trip ran
        // exactly when the first had just proven it necessary. The
        // nodes are staged beside views of their names; only a
        // changed signature pays to own the strings and publish.
        staged_.clear();
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponent>()) continue;
            const auto& uic = e->get<afterhours::ui::UIComponent>();
            if (!uic.was_rendered_to_screen || uic.should_hide) continue;
            Fingerprint fp;
            if (!fingerprint(*e, fp)) continue;
            const auto r = uic.rect();
            mix(std::hash<std::string_view>{}(fp.value));
            mix(std::hash<std::string_view>{}(fp.parent));
            mix(static_cast<std::size_t>(fp.role));
            mix(static_cast<std::size_t>(
                (fp.enabled ? 1 : 0) | (fp.selected ? 2 : 0) |
                (fp.has_submenu ? 4 : 0) | (fp.expanded ? 8 : 0) |
                (ctx.focus_id == e->id ? 16 : 0)));
            // Through a signed type first: a widget can sit off the left
            // or top edge while the window is being dragged narrower, and
            // converting that negative coordinate straight to size_t is
            // undefined behaviour rather than a large hash.
            const auto whole = [](float v) {
                return static_cast<std::size_t>(static_cast<long long>(v));
            };
            mix(whole(r.x) * 8191u + whole(r.y) * 131u +
                whole(r.width) * 7u + whole(r.height));
            NativeA11yNode n{};
            n.x = r.x;
            n.y = r.y;
            n.width = r.width;
            n.height = r.height;
            n.enabled = fp.enabled ? 1 : 0;
            n.selected = fp.selected ? 1 : 0;
            n.has_submenu = fp.has_submenu ? 1 : 0;
            n.expanded = fp.expanded ? 1 : 0;
            n.focused = ctx.focus_id == e->id ? 1 : 0;
            n.entity = static_cast<unsigned long long>(e->id) + 1ULL;
            n.role = hanabi::a11y::role_name(fp.role);
            staged_.push_back({fp.value, fp.parent, fp.spoken, n});
        }

        if (signature == published_ && staged_.size() == publishedCount_)
            return;
        published_ = signature;
        publishedCount_ = staged_.size();

        // The slots stay: clearing them freed every long name and the
        // next scroll frame bought them all back. Assigning into the
        // same strings keeps their room.
        nodes_.resize(staged_.size());
        names_.resize(staged_.size());
        parents_.resize(staged_.size());
        for (std::size_t i = 0; i < staged_.size(); ++i) {
            names_[i].assign(staged_[i].name);
            if (staged_[i].spoken)
                for (char& c : names_[i])
                    if (c == '_') c = ' ';
            parents_[i].assign(staged_[i].parent);
            nodes_[i] = staged_[i].node;
        }
        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            nodes_[i].name = names_[i].c_str();
            nodes_[i].parent = parents_[i].c_str();
        }
        native_a11y_publish(nodes_.data(), nodes_.size());
    }

   private:
    struct Fingerprint {
        std::string_view value;
        std::string_view parent;
        hanabi::a11y::Role role = hanabi::a11y::Role::None;
        bool enabled = true;
        bool selected = false;
        bool has_submenu = false;
        bool expanded = false;
        bool spoken = false;
    };

    static bool fingerprint(const Entity& e, Fingerprint& out) {
        // A text surface carries a click listener for hover and
        // selection, not because a paragraph can be activated. The
        // transcript document publishes those words as themselves, so
        // publishing the label too would read every reply twice, once
        // as a document and once as a row of buttons named for their
        // own sentences. The one name a surface carries for the
        // harness -- a mixed line, read as one sentence -- arrives as
        // a row and isn't a claim either. Any other explicit name
        // wins, because somebody who described a surface as text or
        // a heading meant a reader to hear it.
        if (hanabi::control::is_text_surface(e) &&
            (!e.has<hanabi::a11y::AccessibleName>() ||
             e.get<hanabi::a11y::AccessibleName>().role ==
                 hanabi::a11y::Role::Row))
            return false;
        if (e.has<hanabi::a11y::AccessibleName>()) {
            const auto& a = e.get<hanabi::a11y::AccessibleName>();
            if (a.value.empty()) return false;
            out.value = a.value;
            out.parent = a.parent;
            out.role = a.role;
            out.enabled = a.enabled;
            out.selected = a.selected;
            out.has_submenu = a.has_submenu;
            out.expanded = a.expanded;
            return true;
        }
        if (!e.has<afterhours::ui::HasClickListener>()) return false;
        if (!e.has<afterhours::ui::UIComponentDebug>()) return false;
        const std::string_view debug = debug_view(e);
        if (debug.empty() || debug == "<unnamed>") return false;
        if (e.has<afterhours::ui::HasLabel>()) {
            const std::string& label = e.get<afterhours::ui::HasLabel>().label;
            if (!label.empty() && label != " ") out.value = label;
        }
        if (out.value.empty()) {
            out.value = debug;
            out.spoken = true;
        }
        out.role = e.has<afterhours::text_input::HasTextInputState>() ||
                           e.has<afterhours::text_input::HasTextAreaState>()
                       ? hanabi::a11y::Role::Field
                       : hanabi::a11y::Role::Button;
        out.enabled = !e.has<afterhours::ui::IsDisabled>();
        return true;
    }

    // The debug name AS THE ENTITY HOLDS IT, never through name().
    // UIComponentDebug::name() returns a std::string by value, so binding
    // it to a const reference and handing a string_view of it out of
    // fingerprint() left the caller hashing freed memory on every frame
    // a clickable widget had a name too long for the small-string buffer
    // and no label of its own. AddressSanitizer caught it on the first
    // tab drag it was pointed at -- a 25-byte name, allocated in
    // fingerprint(), freed on its return, read by the hash above -- and
    // unsanitized it is a read of whatever the allocator did next, which
    // is a segfault waiting for enough churn to unmap the page. Moving
    // tabs around is exactly that churn.
    static std::string_view debug_view(const Entity& e) {
        const auto& debug = e.get<afterhours::ui::UIComponentDebug>();
        using Type = afterhours::ui::UIComponentDebug::Type;
        if (debug.type == Type::custom || debug.type == Type::auto_label)
            return debug.name_value;
        return "unknown";  // what name() spells for the remaining type
    }

    struct Staged {
        std::string_view name;
        std::string_view parent;
        bool spoken = false;  // a debug name, underscores to spaces
        NativeA11yNode node;
    };
    std::vector<Staged> staged_;
    std::vector<NativeA11yNode> nodes_;
    std::vector<std::string> names_;
    std::vector<std::string> parents_;
    std::size_t published_ = 0;
    std::size_t publishedCount_ = static_cast<std::size_t>(-1);
};

}  // namespace ecs
