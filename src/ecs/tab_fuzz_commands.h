#pragma once

// The tab-move fuzz, as one running scripted-UI command:
//
//   tab_fuzz <seed> <steps>
//
// scripts/tab_fuzz.py seeds a relaunch-shaped layout document (a hidden
// Multiplex, nested splits, dozens of tabs -- the shapes a script's
// settings line cannot say) and then this command drives the real app for
// <steps> moves. It has to live in the harness rather than in the script
// generator, because only the harness knows where the tabs actually are
// this frame: a drag generated from coordinates somebody measured once
// would spend most of its steps pressing empty strip, and a fuzz that
// presses empty space proves nothing about drops.
//
// What a step can be, in roughly the proportions a person produces them:
//
//   * a real mouse drag of a rendered tab -- press, two moves, release --
//     onto another strip, a pane quarter, a pane centre, a mini cell, or a
//     point in the workspace nobody promised was sensible. The press goes
//     through the same synthetic mouse every other script uses, so the tab
//     bar's own hit tests, threshold, drop resolver and preview all run.
//   * a real click on a rendered tab, mini tab or close mark.
//   * one of the menu and chord operations, called the way the menu calls
//     it: split, move to a pane, merge, convert to a Multiplex, set its
//     grid, ungroup, pin, close, close-others, reopen, open a thread,
//     move a pane, drag a divider's fraction.
//
// Refusals are part of the point. Splitting a lone tab, dropping a group
// inside itself and reopening onto a pane that went away are exactly the
// paths where a stale id used to be able to hide, so a refused operation
// is a step that happened, not a step to retry until it works.
//
// After every step the command checks the invariants the sanitizers cannot
// see for themselves. `std::deque::operator[]` past the end reads mapped
// memory often enough that AddressSanitizer stays quiet and the app simply
// carries a focused pane that does not exist -- measured on this tree,
// where clicking a cell of a Multiplex that was unselected at restore left
// focusedPane=7 over two panes and nothing complained. The document
// validating, the focus naming a pane that exists, and the panes being
// the document's leaves (cells included, in order) are therefore checked
// here, and a failure names the seed and the step.
//
// The generator is splitmix64 over the seed alone: no clock, no address,
// no hash-map order. The same seed against the same starting layout makes
// the same choices, so a failure replays.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

// Included from e2e_commands.h, inside hanabi::e2e, because it needs
// app_component() and the layout commands beside it.

struct TabFuzzRng {
    std::uint64_t state = 0;
    std::uint64_t next() {
        state += 0x9e3779b97f4a7c15ULL;
        std::uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    // [0, n), or 0 when there is nothing to pick.
    std::size_t below(std::size_t n) {
        return n == 0 ? 0 : static_cast<std::size_t>(next() % n);
    }
    int between(int lo, int hi) {  // inclusive both ends
        return lo + static_cast<int>(below(static_cast<std::size_t>(hi - lo + 1)));
    }
    bool chance(int percent) { return between(1, 100) <= percent; }
};

struct HandleTabFuzzCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("tab_fuzz")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("tab_fuzz requires <seed> <steps>");
            return;
        }
        if (cmd.start_running(0.0f, [] { release_mouse(); })) {
            seed_ = static_cast<std::uint64_t>(std::stoull(cmd.arg(0)));
            steps_ = cmd.arg_as<int>(1);
            rng_.state = seed_ * 0x9e3779b97f4a7c15ULL + 0x123456789ULL;
            step_ = 0;
            queue_.clear();
            std::printf("[tab_fuzz] seed=%llu steps=%d\n",
                        static_cast<unsigned long long>(seed_), steps_);
            std::fflush(stdout);
        }
        ecs::AppComponent* app = app_component();
        auto* strip = ecs::find_singleton<ecs::TabStripComponent>();
        if (app == nullptr || strip == nullptr) {
            cmd.fail("tab_fuzz: no app");
            return;
        }
        if (!queue_.empty()) {
            Event event = queue_.front();
            queue_.erase(queue_.begin());
            play(event);
            return;
        }
        if (const std::string wrong = invariant(*app, *strip); !wrong.empty()) {
            cmd.fail(std::format("tab_fuzz seed={} step={}/{} last='{}': {}",
                                 seed_, step_, steps_, last_, wrong));
            return;
        }
        if (step_ >= steps_) {
            std::printf("[tab_fuzz] seed=%llu done steps=%d panes=%zu tabs=%zu\n",
                        static_cast<unsigned long long>(seed_), steps_,
                        app->panes.size(), strip->tabOrder.size());
            std::fflush(stdout);
            cmd.consume();
            return;
        }
        choose(*app, *strip);
        ++step_;
        cmd.report_progress(
            std::format("seed={} step={}/{} {}", seed_, step_, steps_, last_));
    }

   private:
    struct Event {
        enum class Kind { Press, Move, Release, Click, Wait } kind;
        float x = 0.0f;
        float y = 0.0f;
    };
    struct Widget {
        std::string name;
        float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f;
        [[nodiscard]] float cx() const { return x + width * 0.5f; }
        [[nodiscard]] float cy() const { return y + height * 0.5f; }
    };

    std::uint64_t seed_ = 0;
    int steps_ = 0;
    int step_ = 0;
    TabFuzzRng rng_;
    std::vector<Event> queue_;
    std::string last_ = "start";

    static void release_mouse() {
        auto& m = afterhours::testing::input_injector::detail::mouse;
        m.left_down = false;
        m.just_released = true;
        m.press_frames = 0;
        m.auto_release = false;
        m.active = true;
    }
    static void play(const Event& e) {
        if (e.kind == Event::Kind::Wait) return;
        afterhours::testing::platform_input::set_mouse_position(e.x, e.y);
        auto& m = afterhours::testing::input_injector::detail::mouse;
        if (e.kind == Event::Kind::Press || e.kind == Event::Kind::Click) {
            m.left_down = true;
            m.just_pressed = true;
            m.press_read = false;
            m.press_frames = 1;
            m.auto_release = e.kind == Event::Kind::Click;
            m.active = true;
        } else if (e.kind == Event::Kind::Release) {
            release_mouse();
        }
    }
    void settle(int frames = 2) {
        for (int i = 0; i < frames; ++i) queue_.push_back({Event::Kind::Wait, 0, 0});
    }

    // Every rendered widget whose debug name starts with one of `prefixes`
    // and does not start with any of `exclude`. Read off last frame's tree,
    // which is the tree a press this frame hit-tests against closely enough
    // for a drag: the strip only moves when the layout does, and the queue
    // settles after every move.
    static std::vector<Widget> widgets(std::initializer_list<const char*> prefixes,
                                       std::initializer_list<const char*> exclude = {}) {
        std::vector<Widget> out;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponent>() ||
                !e->has<afterhours::ui::UIComponentDebug>())
                continue;
            const auto& uic = e->get<afterhours::ui::UIComponent>();
            if (!uic.was_rendered_to_screen || uic.should_hide) continue;
            const std::string& name =
                e->get<afterhours::ui::UIComponentDebug>().name_value;
            const auto starts = [&](const char* p) {
                return name.rfind(p, 0) == 0;
            };
            if (std::none_of(prefixes.begin(), prefixes.end(), starts)) continue;
            if (std::any_of(exclude.begin(), exclude.end(), starts)) continue;
            const auto r = uic.rect();
            if (r.width < 4.0f || r.height < 4.0f) continue;
            out.push_back({name, r.x, r.y, r.width, r.height});
        }
        std::sort(out.begin(), out.end(), [](const Widget& a, const Widget& b) {
            return a.name != b.name ? a.name < b.name : a.x < b.x;
        });
        return out;
    }

    static std::vector<std::string> tab_ids(const ecs::TabStripComponent& strip) {
        std::vector<std::string> out;
        for (const auto id : strip.tabOrder) {
            auto opt = afterhours::EntityHelper::getEntityForID(id);
            if (opt.valid() && opt->has<ecs::Tab>())
                out.push_back(opt->get<ecs::Tab>().sessionId);
        }
        return out;
    }
    std::string pick(const std::vector<std::string>& ids) {
        return ids.empty() ? std::string() : ids[rng_.below(ids.size())];
    }

    void choose(ecs::AppComponent& app, ecs::TabStripComponent& strip) {
        namespace M = ecs::model;
        const std::vector<std::string> ids = tab_ids(strip);
        const int roll = rng_.between(1, 100);
        if (roll <= 34 && drag(app)) return;
        if (roll <= 50 && click()) return;
        if (ids.empty()) {
            open_thread(app);
            return;
        }
        const std::string id = pick(ids);
        const int op = rng_.between(1, 100);
        if (op <= 16) {
            // Split the way the tab menu does, on any side.
            for (const auto entity : strip.tabOrder) {
                auto opt = afterhours::EntityHelper::getEntityForID(entity);
                if (!opt.valid() || !opt->has<ecs::Tab>() ||
                    opt->get<ecs::Tab>().sessionId != id)
                    continue;
                const int group = opt->get<ecs::Tab>().group;
                const bool vertical = rng_.chance(50);
                const bool after = rng_.chance(50);
                last_ = std::format("split {} {}{}", id, vertical ? "v" : "h",
                                    after ? "+" : "-");
                M::split_tab(strip, app, entity, after ? group + 1 : group,
                             vertical ? M::SplitAxis::Vertical
                                      : M::SplitAxis::Horizontal);
                break;
            }
        } else if (op <= 28) {
            for (const auto entity : strip.tabOrder) {
                auto opt = afterhours::EntityHelper::getEntityForID(entity);
                if (!opt.valid() || !opt->has<ecs::Tab>() ||
                    opt->get<ecs::Tab>().sessionId != id)
                    continue;
                const int to = rng_.between(0, std::max(0, app.groupCount));
                last_ = std::format("move {} to pane {}", id, to);
                M::move_tab_to_group(strip, app, entity, to);
                break;
            }
        } else if (op <= 36) {
            last_ = "close " + id;
            M::request_close(strip, app, id, M::CloseIntent::Forced);
        } else if (op <= 44) {
            last_ = "reopen";
            M::reopen_closed(strip, app);
        } else if (op <= 50) {
            M::sync_layout_from_ui(strip, app);
            if (M::is_group_tab(id)) {
                if (rng_.chance(40)) {
                    last_ = "ungroup " + id;
                    if (M::layout_ungroup(app.layoutDocument, id))
                        M::materialize_layout(strip, app);
                } else {
                    const int c = rng_.between(1, 4);
                    const int r = rng_.between(1, 4);
                    last_ = std::format("grid {} {}x{}", id, c, r);
                    if (M::layout_set_grid(app.layoutDocument, id, c, r))
                        M::materialize_layout(strip, app);
                }
            } else {
                last_ = "multiplex " + id;
                if (M::layout_convert_to_group(app.layoutDocument, id,
                                               "Multiplex view"))
                    M::materialize_layout(strip, app);
            }
        } else if (op <= 56) {
            // Reorder inside a strip, and a pane along the reading order.
            if (rng_.chance(50) && strip.tabOrder.size() > 1) {
                const std::size_t from = rng_.below(strip.tabOrder.size());
                const std::size_t to = rng_.below(strip.tabOrder.size());
                last_ = std::format("reorder {}->{}", from, to);
                M::reorder_tab(strip, from, to);
            } else {
                const int delta = rng_.chance(50) ? 1 : -1;
                last_ = std::format("move pane {:+}", delta);
                M::move_pane(strip, app, delta);
            }
        } else if (op <= 62) {
            last_ = "merge";
            M::merge_panes(strip, app);
        } else if (op <= 68) {
            last_ = rng_.chance(50) ? "close others " + id : "close to right " + id;
            if (last_.rfind("close others", 0) == 0)
                M::close_others(strip, app, id);
            else
                M::close_to_right(strip, app, id);
        } else if (op <= 74) {
            // A divider's fraction, anywhere the floors allow.
            last_ = "resize split";
            if (const auto* window = app.layoutDocument.live_window()) {
                const auto splits =
                    M::layout_nodes_of(window->root, M::LayoutNode::Kind::Split);
                if (!splits.empty()) {
                    const M::LayoutNode* s = splits[rng_.below(splits.size())];
                    const std::string splitId = s->id;
                    const std::size_t at = rng_.below(s->children.size());
                    M::sync_layout_from_ui(strip, app);
                    M::layout_resize_split(
                        app.layoutDocument, splitId, at,
                        static_cast<double>(rng_.between(2, 98)) / 100.0);
                    M::materialize_layout(strip, app, false, false);
                }
            }
        } else if (op <= 80) {
            last_ = "pin toggle " + id;
            for (const auto entity : strip.tabOrder) {
                auto opt = afterhours::EntityHelper::getEntityForID(entity);
                if (!opt.valid() || !opt->has<ecs::Tab>() ||
                    opt->get<ecs::Tab>().sessionId != id)
                    continue;
                M::pin_thread_tab(strip, app, opt.asE(),
                                  !opt->get<ecs::Tab>().pinned);
                break;
            }
        } else if (op <= 88) {
            // Show a tab the way a click's release does, without the mouse:
            // the mouse arms above already cover the press, and this reaches
            // tabs scrolled out of a strip.
            last_ = "switch " + id;
            for (const auto entity : strip.tabOrder) {
                auto opt = afterhours::EntityHelper::getEntityForID(entity);
                if (opt.valid() && opt->has<ecs::Tab>() &&
                    opt->get<ecs::Tab>().sessionId == id) {
                    M::switch_to_tab(app, opt.asE());
                    break;
                }
            }
        } else if (op <= 95) {
            // A pinch over a drawn leaf, in or out. The event times are the
            // step's own, spaced past the cooldown, because the test clock
            // doesn't move and a detent fed one instant would latch for the
            // whole sequence.
            const auto* layout = ecs::find_singleton<ecs::LayoutComponent>();
            const auto* window = app.layoutDocument.live_window();
            if (layout == nullptr || window == nullptr) {
                last_ = "pinch (no layout)";
            } else {
                const auto& ws = layout->workspace;
                const M::ShellFrame frame = M::shell_frame(
                    app.layoutDocument, *window,
                    M::LayoutRect{ws.x, ws.y, ws.width, ws.height},
                    layout->tabStripHeight, 36.0, M::effective_pane_zoom(app));
                if (frame.leaves.empty()) {
                    last_ = "pinch (nothing drawn)";
                } else {
                    const M::ShellLeaf& leaf = frame.leaves[rng_.below(frame.leaves.size())];
                    const bool in = rng_.chance(65);
                    const double at = 1000.0 + static_cast<double>(step_) * 2.0;
                    last_ = std::format("pinch {} over pane {}", in ? "in" : "out",
                                        leaf.pane);
                    for (const auto& [delta, phase] :
                         {std::pair{in ? 0.3 : -0.3, hanabi::pinch_bridge::Phase::Began},
                          std::pair{0.0, hanabi::pinch_bridge::Phase::Ended}}) {
                        hanabi::pinch_bridge::Event event;
                        event.delta = delta;
                        event.phase = phase;
                        event.x = leaf.rect.x + leaf.rect.width * 0.5;
                        event.y = leaf.rect.y + leaf.rect.height * 0.5;
                        event.time = at;
                        ecs::pane_pinch_injected().push_back(event);
                    }
                }
            }
        } else {
            open_thread(app);
            return;
        }
        settle(3);
    }

    void open_thread(ecs::AppComponent& app) {
        if (app.sessions.empty()) {
            last_ = "open (no sessions)";
            settle(3);
            return;
        }
        const std::string id = app.sessions[rng_.below(app.sessions.size())].id;
        last_ = "open " + id;
        app.requestOpenTab = id;
        app.requestOpenTabKeep = rng_.chance(70);
        settle(4);
    }

    bool click() {
        std::vector<Widget> targets = widgets(
            {"tab_active", "tab_hanabi:", "mini_tab_", "tab_t", "tab_r", "tab_bz", "tab_s"},
            {"tab_close", "tab_split", "mini_tab_close", "mini_tab_new",
             "mini_tab_label", "mini_tab_separator", "tab_status", "tab_separator",
             "tab_strip", "tab_new", "tab_label", "tab_glyph", "tab_pin"});
        if (targets.empty()) return false;
        // Close marks get their own share: closing by hand is where a strip
        // shrinks under a loop that is still walking it.
        if (rng_.chance(20)) {
            std::vector<Widget> closes =
                widgets({"tab_close", "mini_tab_close_"});
            if (!closes.empty()) targets = std::move(closes);
        }
        const Widget& w = targets[rng_.below(targets.size())];
        last_ = std::format("click {} ({:.0f},{:.0f})", w.name, w.cx(), w.cy());
        queue_.push_back({Event::Kind::Click, w.cx(), w.cy()});
        settle(3);
        return true;
    }

    bool drag(ecs::AppComponent& app) {
        // Mini tabs drag too. They were only ever targets here, which is
        // how a Multiplex cell's tab could be impossible to move while
        // every fuzz seed stayed green.
        const std::vector<Widget> tabs = widgets(
            {"tab_active", "tab_hanabi:", "mini_tab_", "tab_t", "tab_r", "tab_bz", "tab_s"},
            {"tab_close", "tab_split", "mini_tab_close", "mini_tab_new",
             "mini_tab_label", "mini_tab_separator", "tab_status", "tab_separator",
             "tab_strip", "tab_new", "tab_label", "tab_glyph", "tab_pin"});
        if (tabs.empty()) return false;
        const Widget from = tabs[rng_.below(tabs.size())];
        // Where it lands: another tab (a strip gap), a mini tab, a point in
        // a pane body, or anywhere in the workspace. Bodies come from the
        // shell frame the renderer used, through the same pure walk.
        float tx = from.cx();
        float ty = from.cy();
        const int where = rng_.between(1, 100);
        std::string what = "workspace";
        if (where <= 35) {
            const Widget& w = tabs[rng_.below(tabs.size())];
            tx = w.x + w.width * static_cast<float>(rng_.between(0, 100)) / 100.0f;
            ty = w.cy();
            what = "strip " + w.name;
        } else if (where <= 50) {
            const std::vector<Widget> mini =
                widgets({"mini_tab_"}, {"mini_tab_close", "mini_tab_new",
                                         "mini_tab_label", "mini_tab_separator"});
            if (!mini.empty()) {
                const Widget& w = mini[rng_.below(mini.size())];
                tx = w.cx();
                ty = w.cy() + static_cast<float>(rng_.between(0, 160));
                what = "mini " + w.name;
            }
        }
        if (what == "workspace") {
            if (const auto* layout = ecs::find_singleton<ecs::LayoutComponent>()) {
                const auto& ws = layout->workspace;
                if (const auto* window = app.layoutDocument.live_window()) {
                    const ecs::model::ShellFrame frame = ecs::model::shell_frame(
                        app.layoutDocument, *window,
                        ecs::model::LayoutRect{ws.x, ws.y, ws.width, ws.height},
                        layout->tabStripHeight, 36.0,
                        ecs::model::effective_pane_zoom(app));
                    if (!frame.leaves.empty() && rng_.chance(80)) {
                        const auto& leaf =
                            frame.leaves[rng_.below(frame.leaves.size())];
                        // Quarters and the centre both, by construction: the
                        // fraction is picked from the resolver's own bands.
                        static constexpr double kBands[] = {0.08, 0.2, 0.5, 0.8, 0.94};
                        const double fx = kBands[rng_.below(5)];
                        const double fy = kBands[rng_.below(5)];
                        tx = static_cast<float>(leaf.rect.x + leaf.rect.width * fx);
                        ty = static_cast<float>(leaf.rect.y + leaf.rect.height * fy);
                        what = std::format("pane {} ({:.2f},{:.2f})", leaf.pane, fx, fy);
                    } else {
                        tx = ws.x + ws.width *
                                        static_cast<float>(rng_.between(0, 100)) / 100.0f;
                        ty = ws.y + ws.height *
                                        static_cast<float>(rng_.between(0, 100)) / 100.0f;
                    }
                }
            }
        }
        last_ = std::format("drag {} -> {} ({:.0f},{:.0f})", from.name, what, tx, ty);
        queue_.push_back({Event::Kind::Press, from.cx(), from.cy()});
        queue_.push_back({Event::Kind::Move, (from.cx() + tx) * 0.5f,
                          std::max(from.cy(), ty) - 10.0f});
        queue_.push_back({Event::Kind::Move, tx, ty});
        queue_.push_back({Event::Kind::Release, tx, ty});
        settle(3);
        return true;
    }

    static std::string invariant(ecs::AppComponent& app,
                                 ecs::TabStripComponent& strip) {
        namespace M = ecs::model;
        std::string why;
        if (!M::validate_document(app.layoutDocument, &why))
            return "the document does not validate: " + why;
        if (app.focusedPane < 0 ||
            app.focusedPane >= static_cast<int>(app.panes.size()))
            return std::format("focusedPane={} over {} panes", app.focusedPane,
                               app.panes.size());
        const auto* window = app.layoutDocument.live_window();
        if (window == nullptr) return "no live window";
        // The panes are the document's leaves: the top-level strips, then
        // the cells of every selected Multiplex, in the order shell_layout.h
        // numbers them. A selection that brings cells on screen without
        // materialising them is invisible to the sanitizers and fatal a few
        // clicks later, so it is stated here rather than hoped for.
        const auto leaves =
            M::shell_pane_order(app.layoutDocument, *window,
                                M::effective_pane_zoom(app));
        if (app.visiblePaneCount != static_cast<int>(leaves.size()))
            return std::format(
                "visiblePaneCount={} but the document shows {} leaves "
                "(panes={}, groupCount={})",
                app.visiblePaneCount, leaves.size(), app.panes.size(),
                app.groupCount);
        if (leaves.size() > app.panes.size())
            return std::format("{} leaves over {} panes", leaves.size(),
                               app.panes.size());
        for (std::size_t i = 0; i < leaves.size(); ++i) {
            if (app.panes[i].layoutTabs != leaves[i])
                return std::format("pane {} draws strip '{}', the document's "
                                   "leaf there is '{}'",
                                   i, app.panes[i].layoutTabs, leaves[i]);
            // A cell also shows what its strip selects. Closing an
            // outer tab once reset every Multiplex cell to that close's
            // neighbour while strips and leaf order stayed perfect, so
            // the strip alone wasn't the invariant that mattered. Outer
            // panes draw their own selection and the document catches
            // up at the next sync, so they don't get this question.
            if (i < M::layout_panes(*window).size()) continue;
            const auto* tabs = M::layout_find(window->root, leaves[i]);
            const auto* shown =
                tabs != nullptr ? M::layout_selected_child(*tabs) : nullptr;
            const std::string want =
                shown != nullptr ? M::layout_tab_id(*shown) : std::string();
            if (app.panes[i].selectedId != want)
                return std::format("pane {} shows '{}', its strip '{}' "
                                   "selects '{}'",
                                   i, app.panes[i].selectedId, leaves[i], want);
        }
        // A zoomed window draws something, and the keyboard is in a pane
        // it's drawing. Closing the zoomed cell, ungrouping its Multiplex
        // and opening a thread from the sidebar all reach this.
        if (const auto* layout = ecs::find_singleton<ecs::LayoutComponent>();
            layout != nullptr && !M::effective_pane_zoom(app).nodes.empty()) {
            const auto& ws = layout->workspace;
            const M::ShellFrame frame = M::shell_frame(
                app.layoutDocument, *window,
                M::LayoutRect{ws.x, ws.y, ws.width, ws.height},
                layout->tabStripHeight, 36.0, M::effective_pane_zoom(app));
            bool drawn = false;
            for (const M::ShellLeaf& leaf : frame.leaves)
                if (leaf.pane == app.focusedPane && !leaf.group_selected)
                    drawn = true;
            if (frame.leaves.empty() || !drawn)
                return std::format(
                    "zoomed to {} level(s) with {} leaves and focus on pane {}, "
                    "which isn't drawn",
                    M::effective_pane_zoom(app).nodes.size(), frame.leaves.size(),
                    app.focusedPane);
        }
        for (const auto id : strip.tabOrder) {
            auto opt = afterhours::EntityHelper::getEntityForID(id);
            if (!opt.valid() || !opt->has<ecs::Tab>())
                return "tabOrder names an entity with no Tab";
            const int group = opt->get<ecs::Tab>().group;
            if (group < 0 || group >= std::max(1, app.groupCount))
                return std::format("tab '{}' is in group {} of {}",
                                   opt->get<ecs::Tab>().sessionId, group,
                                   app.groupCount);
        }
        return {};
    }
};
