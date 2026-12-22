#pragma once

// The interactive soak's harness commands. scripts/interactive_soak_gate.py
// owns the fixture and the verdict; the moves live here because only the
// harness knows where a tab, a divider or an input actually is this frame,
// and a script written from measured coordinates would mostly press the
// space where a control used to be.
//
//   soak_mark <label>              resident memory and its holders
//   soak_ram <label>               phys footprint, GPU and accounted bytes
//   soak_hold_file <path>          print ready, then wait for that file
//   soak_wait_index                until the catalog index has read its queue
//   soak_motion                    window and sidebar drags, folds, dividers,
//                                  tab drags and scrolls, continuously
//   soak_click_prefix <p> <min>    every rendered control whose name starts
//                                  with <p>, apart from the exclusions after it
//   soak_inputs <min>              type in every rendered text input, then
//                                  Cmd+A and clear it
//   soak_drop <path>               one file through the native drop queue
//   soak_tabs <all|n>              open every thread and special tab, switch
//                                  through all of them, close down to zero
//
// Every command reports what it actually did. A soak whose clicks quietly
// stopped landing must read as a failure, not as a faster pass, so the
// counts are requirements the gate script checks rather than decoration.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "../ui/viewport.h"

// Included from e2e_commands.h, inside hanabi::e2e.

inline std::size_t soak_tab_count(ecs::AppComponent& app) {
    std::size_t tabs = 0;
    const auto count = [&](auto&& self, const ecs::model::LayoutNode& node) -> void {
        if (node.kind == ecs::model::LayoutNode::Kind::Panel ||
            node.kind == ecs::model::LayoutNode::Kind::Unknown)
            ++tabs;
        for (const auto& child : node.children) self(self, child);
    };
    if (const auto* window = app.layoutDocument.live_window())
        count(count, window->root);
    return tabs;
}

inline void print_soak_mark(const char* label, ecs::AppComponent& app) {
    const auto heap = hanabi::soak::heap_in_use();
    std::size_t heldMessages = 0;
    for (const auto& pane : app.panes)
        if (pane.openSession) heldMessages += pane.openSession->messages.size();
    std::printf(
        "[soak-mark] label=%s rss_kb=%ld heap_kb=%zu blocks=%u sessions=%zu "
        "children=%zu tabs=%zu panes=%zu visible=%d closed=%zu cache=%zu "
        "live=%zu held_messages=%zu index_docs=%zu index_content=%zu "
        "index_bytes=%zu index_accounted=%zu index_pending=%zu "
        "index_queued=%zu entities=%zu allocs=%llu alloc_kb=%llu\n",
        label, hanabi::soak::rss_kb(), heap.bytes / 1024, heap.count,
        app.catalog_size(), app.subagentSessions.size(), soak_tab_count(app),
        app.panes.size(), app.visiblePaneCount, app.layoutDocument.closed.size(),
        app.transcriptCache.size(), app.liveSubs.size(), heldMessages,
        app.searchIndex.index.size(), app.searchIndex.index.content_docs(),
        app.searchIndex.index.bytes(), app.searchIndex.index.accounted_bytes(),
        app.searchIndex.pending(), app.searchIndex.queued(),
        afterhours::EntityHelper::get_entities_for_mod().size(),
        hanabi::prof::alloc_count(), hanabi::prof::alloc_bytes() / 1024);
    std::fflush(stdout);
}

// Accounted bytes for the holders a RAM gate can name. These are not a
// second heap walk: they charge each container for its capacity and for
// string storage past the small-string buffer, so a change in one holder
// can be judged beside the process numbers the kernel and Metal report.
// Allocator rounding and everything nobody here owns stay in the gap
// between these bytes and heap_bytes, which is why the gate prints both.
inline std::size_t ram_string_bytes(const std::string& s) {
    return s.capacity() > 22 ? s.capacity() + 1 : 0;
}
inline std::size_t ram_summary_heap(const ::api::SessionSummary& s) {
    std::size_t n = 0;
    for (const std::string* x : {&s.id, &s.title, &s.status,
             &s.parent_id, &s.origin_application})
        n += ram_string_bytes(*x);
    for (const ::api::RareText* x : {&s.preview, &s.folder, &s.forked_from,
             &s.space_group, &s.web_folder, &s.frozen_by, &s.frozen_reason,
             &s.parked_wait})
        if (!x->empty()) n += sizeof(std::string) + ram_string_bytes(x->str());
    n += s.attached_nodes.capacity() * sizeof(std::string);
    for (const auto& x : s.attached_nodes) n += ram_string_bytes(x);
    if (s.control_modes) {
        n += s.control_modes->capacity() * sizeof(std::string);
        for (const auto& x : *s.control_modes) n += ram_string_bytes(x);
    }
    return n;
}
inline std::size_t ram_message_heap(const ::api::Message& m) {
    std::size_t n = 0;
    for (const std::string* x : {&m.id, &m.text, &m.subtitle, &m.tool_result,
             &m.tool_status, &m.tool_node, &m.tool_input, &m.image_path,
             &m.run_outcome, &m.run_note, &m.local_id, &m.author_id,
             &m.author_name, &m.notice_info, &m.wake_detail})
        n += ram_string_bytes(*x);
    n += m.attachments.capacity() * sizeof(::api::Attachment);
    return n;
}
inline std::size_t ram_session_bytes(const ::api::Session& s) {
    std::size_t n = sizeof(::api::Session) + ram_summary_heap(s.summary) +
                    s.messages.capacity() * sizeof(::api::Message) +
                    s.sub_agents.capacity() * sizeof(::api::SubAgent) +
                    s.queue.capacity() * sizeof(::api::QueuedInput);
    for (const auto& m : s.messages) n += ram_message_heap(m);
    return n;
}
inline task_vm_info_data_t ram_vm_info() {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO,
                  reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS)
        return info;
    return info;
}
inline void print_ram_mark(const char* label, ecs::AppComponent& app) {
    // Return free pages before reading RSS. The fixture reads hundreds of
    // megabytes of digests on workers; without relief the resident number
    // says how much transient text passed through, not how much the app
    // keeps. Heap bytes are live either way.
    malloc_zone_pressure_relief(nullptr, 0);
    const auto heap = hanabi::soak::heap_in_use();
    const auto summaries = [](const std::vector<::api::SessionSummary>& rows) {
        std::size_t n = rows.capacity() * sizeof(::api::SessionSummary);
        for (const auto& s : rows) n += ram_summary_heap(s);
        return n;
    };
    std::size_t visible = 0, visible_messages = 0, visible_capacity = 0;
    int held_panes = 0;
    for (const auto& pane : app.panes)
        if (pane.openSession) {
            ++held_panes;
            visible += ram_session_bytes(*pane.openSession);
            visible_messages += pane.openSession->messages.size();
            visible_capacity += pane.openSession->messages.capacity();
        }
    std::size_t cache = 0, cache_messages = 0, cache_capacity = 0;
    for (const auto& id : app.transcriptCache.order())
        if (const ::api::Session* s = app.transcriptCache.peek(id)) {
            cache += ram_session_bytes(*s);
            cache_messages += s->messages.size();
            cache_capacity += s->messages.capacity();
        }
    const auto seed = ::api::mock_hooks::seed_footprint();
    const auto vm = ram_vm_info();
    std::printf(
        "[ram] label=%s phys=%llu rss=%ld heap=%zu blocks=%u gpu=%llu "
        "internal=%llu compressed=%llu device=%llu graphics=%lld gpu_ledger=%zu sessions=%zu children=%zu catalog=%zu "
        "child_catalog=%zu search=%zu search_text=%zu search_docs=%zu "
        "search_content=%zu search_queued=%zu visible=%zu "
        "visible_messages=%zu visible_capacity=%zu held_panes=%d "
        "panes=%zu visible_panes=%d tabs=%zu closed=%zu cache=%zu "
        "cache_docs=%zu cache_messages=%zu cache_capacity=%zu live=%zu "
        "seed_sessions=%zu seed_messages=%zu seed_text=%zu "
        "seed_rss_delta_kb=%ld entities=%zu summary_size=%zu "
        "message_size=%zu session_size=%zu\n",
        label, (unsigned long long)vm.phys_footprint, hanabi::soak::rss_kb() * 1024L,
        heap.bytes, heap.count, hanabi::gpu::device_bytes(),
        (unsigned long long)vm.internal, (unsigned long long)vm.compressed,
        (unsigned long long)vm.device, (long long)vm.ledger_tag_graphics_footprint,
        hanabi::gpu::ledger_bytes(), app.catalog_size(),
        app.subagentSessions.size(), summaries(app.sessions),
        summaries(app.subagentSessions),
        app.searchIndex.index.accounted_bytes(), app.searchIndex.index.bytes(),
        app.searchIndex.index.size(), app.searchIndex.index.content_docs(),
        app.searchIndex.queued(), visible, visible_messages, visible_capacity,
        held_panes, app.panes.size(), app.visiblePaneCount,
        soak_tab_count(app), app.layoutDocument.closed.size(), cache,
        app.transcriptCache.size(), cache_messages, cache_capacity,
        app.liveSubs.size(), seed.sessions, seed.messages, seed.text_bytes,
        seed.rss_delta_kb,
        afterhours::EntityHelper::get_entities_for_mod().size(),
        sizeof(::api::SessionSummary), sizeof(::api::Message), sizeof(::api::Session));
    std::fflush(stdout);
}

// The process's own VM regions, grouped the way vmmap groups them. The
// external tool didn't answer on the machine this fixture was built on --
// it hung on a sleep process too -- and a gate can't wait on that, so the
// walk happens here through the same Mach call. Dirty private pages are
// the column that matters; clean file-backed text isn't the app's RAM.
inline void print_vm_regions() {
    struct Row { unsigned long long vsize=0,resident=0,dirty=0,swapped=0; int regions=0; };
    std::map<std::string, Row> rows;
    const auto name = [](const vm_region_submap_info_data_64_t& i) -> std::string {
        switch (i.user_tag) {
            case 0: return i.share_mode == SM_COW ? "COW" : (i.protection & VM_PROT_WRITE) ? "anonymous" : "mapped_file";
            case VM_MEMORY_MALLOC: case VM_MEMORY_MALLOC_SMALL: case VM_MEMORY_MALLOC_LARGE:
            case VM_MEMORY_MALLOC_HUGE: case VM_MEMORY_MALLOC_TINY:
            case VM_MEMORY_MALLOC_LARGE_REUSABLE: case VM_MEMORY_MALLOC_LARGE_REUSED:
            case VM_MEMORY_MALLOC_NANO: case VM_MEMORY_MALLOC_MEDIUM: return "malloc";
            case VM_MEMORY_IOKIT: return "IOKit";
            case VM_MEMORY_STACK: return "stack";
            case VM_MEMORY_DYLIB: return "dylib";
            case VM_MEMORY_APPKIT: return "AppKit";
            case VM_MEMORY_FOUNDATION: return "Foundation";
            case VM_MEMORY_COREGRAPHICS: case VM_MEMORY_COREGRAPHICS_DATA:
            case VM_MEMORY_COREGRAPHICS_SHARED: case VM_MEMORY_COREGRAPHICS_FRAMEBUFFERS:
            case VM_MEMORY_COREGRAPHICS_BACKINGSTORES: return "CoreGraphics";
            case VM_MEMORY_ATS: return "ATS";
            case VM_MEMORY_LAYERKIT: return "LayerKit";
            case VM_MEMORY_CGIMAGE: return "CGImage"; case VM_MEMORY_IOSURFACE: return "IOSurface";
            case VM_MEMORY_GLSL: return "GLSL";
            case VM_MEMORY_OPENCL: return "OpenCL";
            case VM_MEMORY_COREIMAGE: return "CoreImage";
            case VM_MEMORY_IOACCELERATOR: return "IOAccelerator";
            default: return "tag" + std::to_string(i.user_tag);
        }
    };
    vm_address_t address = 0;
    natural_t depth = 0;
    const vm_size_t page = vm_page_size;
    while (true) {
        vm_size_t size = 0;
        vm_region_submap_info_data_64_t info{};
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        const kern_return_t kr = vm_region_recurse_64(
            mach_task_self(), &address, &size, &depth,
            reinterpret_cast<vm_region_recurse_info_t>(&info), &count);
        if (kr != KERN_SUCCESS) break;
        if (info.is_submap) { ++depth; continue; }
        Row& r = rows[name(info)];
        r.vsize += size;
        r.resident += static_cast<unsigned long long>(info.pages_resident) * page;
        // Swapped/compressed pages are still charged to the process.
        r.dirty += static_cast<unsigned long long>(info.pages_dirtied) * page;
        r.swapped += static_cast<unsigned long long>(info.pages_swapped_out) * page;
        ++r.regions;
        address += size;
    }
    for (const auto& [n, r] : rows)
        if (r.dirty + r.swapped >= 1024 * 1024)
            std::printf("[ram-vm] name=%s dirty=%llu swapped=%llu resident=%llu "
                        "vsize=%llu regions=%d\n", n.c_str(), r.dirty, r.swapped,
                        r.resident, r.vsize, r.regions);
    std::fflush(stdout);
}

struct SoakWidget {
    std::string name;
    float x = 0, y = 0, width = 0, height = 0;
    bool input = false;
    [[nodiscard]] float cx() const { return x + width * 0.5f; }
    [[nodiscard]] float cy() const { return y + height * 0.5f; }
};

inline std::vector<SoakWidget> soak_widgets() {
    std::vector<SoakWidget> out;
    for (const auto& e :
         afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
        if (!e || !e->has<afterhours::ui::UIComponent>() ||
            !e->has<afterhours::ui::UIComponentDebug>())
            continue;
        const auto& ui = e->get<afterhours::ui::UIComponent>();
        if (!ui.was_rendered_to_screen || ui.should_hide) continue;
        const auto r = ui.rect();
        if (r.width < 3.0f || r.height < 3.0f) continue;
        out.push_back({e->get<afterhours::ui::UIComponentDebug>().name_value,
                       r.x, r.y, r.width, r.height,
                       e->has<afterhours::text_input::HasTextInputState>() ||
                           e->has<afterhours::text_input::HasTextAreaState>()});
    }
    return out;
}

inline const SoakWidget* soak_find(const std::vector<SoakWidget>& widgets,
                                   const std::string& name) {
    for (const auto& w : widgets)
        if (w.name == name) return &w;
    return nullptr;
}

struct HandleSoakCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || cmd.name.rfind("soak_", 0) != 0) return;
        ecs::AppComponent* app = app_component();
        auto* strip = ecs::find_singleton<ecs::TabStripComponent>();
        auto* layout = ecs::find_singleton<ecs::LayoutComponent>();
        if (app == nullptr || strip == nullptr || layout == nullptr) {
            cmd.fail(cmd.name + ": no app");
            return;
        }
        if (cmd.is("soak_mark")) {
            print_soak_mark(cmd.has_args(1) ? cmd.arg(0).c_str() : "mark", *app);
            cmd.consume();
            return;
        }
        if (cmd.is("soak_ram")) {
            print_ram_mark(cmd.has_args(1) ? cmd.arg(0).c_str() : "mark", *app);
            print_vm_regions();
            cmd.consume();
            return;
        }
        if (cmd.is("soak_load_older")) {
            // The flag scrolling to the top sets, for every pane on screen.
            for (auto& pane : app->panes)
                if (pane.openSession && pane.hasMoreOlder) pane.requestLoadOlder = true;
            cmd.consume();
            return;
        }
        if (cmd.is("soak_hold_file")) {
            // The RAM gate needs this exact process still alive while it
            // runs vmmap from outside. A fixed sleep would either race the
            // tool or tax every run; the gate creates the file when its
            // readings are done, and the timeout keeps a dead gate from
            // leaving an app behind.
            if (!cmd.has_args(1)) { cmd.fail("soak_hold_file requires a path"); return; }
            std::printf("[ram] ready pid=%d\n", static_cast<int>(::getpid()));
            std::fflush(stdout);
            for (int i = 0; i < 2400 && !std::filesystem::exists(cmd.arg(0)); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            cmd.consume();
            return;
        }
        if (cmd.is("soak_drop")) {
            if (!cmd.has_args(1)) {
                cmd.fail("soak_drop requires a path");
                return;
            }
            // The same queue AppKit's drag destination fills. The intake
            // system drains it next frame, exactly as it would a real drop.
            native_simulate_file_drop(cmd.arg(0).c_str());
            std::printf("[soak] dropped %s\n", cmd.arg(0).c_str());
            std::fflush(stdout);
            cmd.consume();
            return;
        }
        if (cmd.start_running(0.0f, [] { release_all(); })) {
            name_ = cmd.name;
            args_ = cmd.args;
            queue_.clear();
            step_ = 0;
            phase_ = 0;
            done_ = 0;
            waited_ = 0;
            items_.clear();
            reached_.clear();
            current_.clear();
            started_ = false;
        }
        if (!queue_.empty()) {
            Event event = queue_.front();
            queue_.erase(queue_.begin());
            play(event);
            return;
        }
        std::string wrong;
        const bool finished = advance(*app, *strip, *layout, wrong);
        if (!wrong.empty()) {
            cmd.fail(name_ + ": " + wrong);
            return;
        }
        cmd.report_progress(name_ + " phase=" + std::to_string(phase_) +
                            " step=" + std::to_string(step_) + " " + current_);
        if (finished) cmd.consume();
    }

   private:
    struct Event {
        enum class Kind { Wait, Press, Move, Release, Click, Wheel, Key, Type } kind;
        float x = 0, y = 0;
        int key = 0;
        bool super = false;
        std::string text;
    };

    std::string name_;
    std::vector<std::string> args_;
    std::vector<Event> queue_;
    std::vector<std::string> items_;
    std::vector<std::string> reached_;
    std::string current_;
    std::size_t step_ = 0;
    int phase_ = 0;
    std::size_t done_ = 0;
    int waited_ = 0;
    bool started_ = false;
    std::size_t threads_ = 0;
    std::size_t specials_ = 0;
    std::size_t switched_ = 0;
    std::size_t closed_ = 0;
    int motion_ = 0;

    static void release_all() {
        auto& m = afterhours::testing::input_injector::detail::mouse;
        m.left_down = false;
        m.just_released = true;
        m.press_frames = 0;
        m.auto_release = false;
        m.active = true;
        afterhours::testing::input_injector::set_key_up(afterhours::keys::LEFT_SUPER);
    }
    static void play(const Event& e) {
        using namespace afterhours::testing;
        if (e.kind == Event::Kind::Wait) return;
        if (e.kind == Event::Kind::Type) {
            test_input::clear_queue();
            test_input::push_text(e.text);
            return;
        }
        if (e.kind == Event::Kind::Key) {
            if (e.super) input_injector::set_key_held(afterhours::keys::LEFT_SUPER);
            input_injector::set_key_down(e.key);
            // The release rides the next queued wait in the callers below:
            // they queue Key, Wait, and the key-up happens here only for a
            // bare tap, so a chord stays held through the frame that reads it.
            if (!e.super) input_injector::set_key_up(e.key);
            return;
        }
        platform_input::set_mouse_position(e.x, e.y);
        auto& m = input_injector::detail::mouse;
        if (e.kind == Event::Kind::Wheel) {
            input_injector::set_mouse_wheel(e.x, e.y);
            return;
        }
        if (e.kind == Event::Kind::Press || e.kind == Event::Kind::Click) {
            m.left_down = true;
            m.just_pressed = true;
            m.press_read = false;
            m.press_frames = 1;
            m.auto_release = e.kind == Event::Kind::Click;
            m.active = true;
        } else if (e.kind == Event::Kind::Release) {
            m.left_down = false;
            m.just_released = true;
            m.press_frames = 0;
            m.auto_release = false;
            m.active = true;
            input_injector::set_key_up(afterhours::keys::LEFT_SUPER);
        }
    }
    void wait(int frames = 2) {
        for (int i = 0; i < frames; ++i) queue_.push_back({Event::Kind::Wait});
    }
    void click(float x, float y, int frames = 2) {
        Event e{Event::Kind::Click};
        e.x = x;
        e.y = y;
        queue_.push_back(e);
        wait(frames);
    }
    void key(int code, bool super = false, int frames = 2) {
        Event e{Event::Kind::Key};
        e.key = code;
        e.super = super;
        queue_.push_back(e);
        wait(frames);
        if (super) {
            // Release the chord through the mouse-release event, which also
            // lets go of Super; no button is down, so nothing else sees it.
            queue_.push_back({Event::Kind::Release});
        }
    }
    void drag(float x0, float y0, float x1, float y1, int steps = 8) {
        Event press{Event::Kind::Press};
        press.x = x0;
        press.y = y0;
        queue_.push_back(press);
        for (int i = 1; i <= steps; ++i) {
            Event move{Event::Kind::Move};
            const float t = static_cast<float>(i) / static_cast<float>(steps);
            move.x = x0 + (x1 - x0) * t;
            move.y = y0 + (y1 - y0) * t;
            queue_.push_back(move);
        }
        Event release{Event::Kind::Release};
        release.x = x1;
        release.y = y1;
        queue_.push_back(release);
        wait(3);
    }

    bool advance(ecs::AppComponent& app, ecs::TabStripComponent& strip,
                 ecs::LayoutComponent& layout, std::string& wrong) {
        if (name_ == "soak_wait_index") return wait_index(app, wrong);
        if (name_ == "soak_motion") return motion(app, strip, layout, wrong);
        if (name_ == "soak_click_prefix") return click_prefix(wrong);
        if (name_ == "soak_inputs") return inputs(wrong);
        if (name_ == "soak_tabs") return tabs(app, strip, wrong);
        wrong = "unknown soak command";
        return true;
    }

    bool wait_index(ecs::AppComponent& app, std::string& wrong) {
        if (app.searchIndex.pending() == 0) {
            std::printf("[soak] index read queued=%zu content=%zu accounted=%zu\n",
                        app.searchIndex.queued(), app.searchIndex.index.content_docs(),
                        app.searchIndex.index.accounted_bytes());
            std::fflush(stdout);
            return true;
        }
        if (++waited_ > 20000) {
            wrong = "the search index never finished its queue";
            return true;
        }
        wait(1);
        return false;
    }

    bool click_prefix(std::string& wrong) {
        if (args_.size() < 2) {
            wrong = "requires <prefix> <minimum> [exclusions...]";
            return true;
        }
        if (!started_) {
            started_ = true;
            for (const auto& w : soak_widgets()) {
                if (w.name.rfind(args_[0], 0) != 0 || w.name == args_[0]) continue;
                bool excluded = false;
                for (std::size_t i = 2; i < args_.size(); ++i)
                    excluded = excluded || w.name.rfind(args_[i], 0) == 0;
                if (!excluded &&
                    std::find(items_.begin(), items_.end(), w.name) == items_.end())
                    items_.push_back(w.name);
            }
            std::sort(items_.begin(), items_.end());
        }
        if (step_ >= items_.size()) {
            std::printf("[soak] clicked prefix=%s count=%zu of=%zu\n", args_[0].c_str(),
                        done_, items_.size());
            std::fflush(stdout);
            if (done_ < static_cast<std::size_t>(std::stoul(args_[1])))
                wrong = "only " + std::to_string(done_) + " controls under " + args_[0] +
                        " were reachable";
            return true;
        }
        current_ = items_[step_++];
        const auto widgets = soak_widgets();
        if (const SoakWidget* w = soak_find(widgets, current_)) {
            click(w->cx(), w->cy(), 3);
            ++done_;
        } else {
            wait(1);
        }
        return false;
    }

    bool inputs(std::string& wrong) {
        if (!started_) {
            started_ = true;
            const float sw = hanabi::viewport::width();
            const float sh = hanabi::viewport::height();
            for (const auto& w : soak_widgets())
                if (w.input && w.cx() >= 0 && w.cx() < sw && w.cy() >= 0 && w.cy() < sh &&
                    std::find(items_.begin(), items_.end(), w.name) == items_.end())
                    items_.push_back(w.name);
            // Overlays first: clicking the composer behind the palette
            // dismisses the palette, and its input would never be typed in.
            const auto rank = [](const std::string& n) {
                return n == "palette_input" ? 0
                       : n == "find_input"  ? 1
                       : n.rfind("settings_", 0) == 0 || n == "new_thread_name" ? 2
                                                                                  : 3;
            };
            std::sort(items_.begin(), items_.end(), [&](const auto& a, const auto& b) {
                return rank(a) != rank(b) ? rank(a) < rank(b) : a < b;
            });
        }
        if (step_ >= items_.size()) {
            std::printf("[soak] inputs typed=%zu of=%zu names=", done_, items_.size());
            for (const auto& n : reached_) std::printf("%s,", n.c_str());
            std::printf("\n");
            std::fflush(stdout);
            const std::size_t least = args_.empty() ? 1 : std::stoul(args_[0]);
            if (done_ < least)
                wrong = "only " + std::to_string(done_) + " text inputs were reachable";
            for (std::size_t i = 1; i < args_.size(); ++i)
                if (std::find(reached_.begin(), reached_.end(), args_[i]) == reached_.end())
                    wrong = args_[i] + " was never typed in";
            return true;
        }
        current_ = items_[step_++];
        const auto widgets = soak_widgets();
        const SoakWidget* w = soak_find(widgets, current_);
        if (w == nullptr || !w->input) {
            wait(1);
            return false;
        }
        click(w->cx(), w->cy(), 2);
        Event type{Event::Kind::Type};
        type.text = "soak quota shard";
        queue_.push_back(type);
        wait(3);
        key(afterhours::keys::A, true, 3);
        key(afterhours::keys::BACKSPACE, false, 3);
        reached_.push_back(current_);
        ++done_;
        return false;
    }

    // Continuous motion, in the order a person produces it: the window drags
    // narrower and back a step a frame, the sidebar folds and unfolds, its
    // own handle and every split divider drag, then tabs drag onto strips,
    // pane centres and quarters while the strips and transcripts scroll.
    bool motion(ecs::AppComponent& app, ecs::TabStripComponent& strip,
                ecs::LayoutComponent& layout, std::string& wrong) {
        const auto widgets = soak_widgets();
        if (phase_ == 0) {
            // 48 applied window sizes, down and back, rendering every one.
            if (step_ < 48) {
                const int i = static_cast<int>(step_++);
                const int at = i < 24 ? i : 47 - i;
                hanabi::gfx::request_resize(1710 - at * 34, 1074 - at * 15);
                ++motion_;
                wait(1);
                return false;
            }
            hanabi::gfx::request_resize(1710, 1074);
            phase_ = 1;
            step_ = 0;
            wait(4);
            return false;
        }
        if (phase_ == 1) {
            if (step_ < 8) {
                ++step_;
                ++motion_;
                key(afterhours::keys::B, true, 8);
                return false;
            }
            phase_ = 2;
            step_ = 0;
            return false;
        }
        if (phase_ == 2) {
            // Every drag handle on screen: the sidebar's, then each divider.
            if (!started_) {
                started_ = true;
                for (const auto& w : widgets)
                    if (w.name == "sb_resize" || w.name.rfind("split_divider", 0) == 0)
                        items_.push_back(w.name);
            }
            if (step_ < items_.size()) {
                current_ = items_[step_++];
                if (const SoakWidget* w = soak_find(widgets, current_)) {
                    const bool vertical = w->height >= w->width;
                    drag(w->cx(), w->cy(), w->cx() + (vertical ? 90.0f : 0.0f),
                         w->cy() + (vertical ? 0.0f : 70.0f), 10);
                    drag(w->cx() + (vertical ? 90.0f : 0.0f),
                         w->cy() + (vertical ? 0.0f : 70.0f), w->cx(), w->cy(), 10);
                    motion_ += 2;
                }
                return false;
            }
            phase_ = 3;
            step_ = 0;
            items_.clear();
            started_ = false;
            return false;
        }
        if (phase_ == 3) {
            // Twelve or more real tab drags. The targets cycle through a
            // strip gap, a pane centre and pane quarters, so reordering,
            // joining and splitting all happen by hand rather than by model
            // call. A refused drop is still a drag the app had to survive.
            if (step_ < 16) {
                std::vector<SoakWidget> tabs;
                for (const auto& w : widgets)
                    if ((w.name.rfind("tab_", 0) == 0 || w.name.rfind("mini_tab_", 0) == 0) &&
                        w.name.find("close") == std::string::npos &&
                        w.name.find("label") == std::string::npos &&
                        w.name.find("status") == std::string::npos &&
                        w.name.find("glyph") == std::string::npos &&
                        w.name.find("strip") == std::string::npos &&
                        w.name.find("new") == std::string::npos &&
                        w.name.find("separator") == std::string::npos &&
                        w.name.find("pin") == std::string::npos)
                        tabs.push_back(w);
                if (tabs.empty()) {
                    wrong = "no rendered tabs to drag";
                    return true;
                }
                const SoakWidget& from = tabs[step_ % tabs.size()];
                float tx = 0, ty = 0;
                const auto& ws = layout.workspace;
                switch (step_ % 4) {
                    case 0: {
                        const SoakWidget& to = tabs[(step_ + 3) % tabs.size()];
                        tx = to.cx();
                        ty = to.cy();
                        break;
                    }
                    case 1:
                        tx = ws.x + ws.width * 0.5f;
                        ty = ws.y + ws.height * 0.5f;
                        break;
                    case 2:
                        tx = ws.x + ws.width * 0.08f;
                        ty = ws.y + ws.height * 0.5f;
                        break;
                    default:
                        tx = ws.x + ws.width * 0.92f;
                        ty = ws.y + ws.height * 0.5f;
                        break;
                }
                current_ = from.name;
                drag(from.cx(), from.cy(), tx, ty, 9);
                ++step_;
                ++motion_;
                return false;
            }
            phase_ = 4;
            step_ = 0;
            return false;
        }
        if (phase_ == 4) {
            // Split and merge through the menu's own operations, then scroll
            // the strip, the sidebar and the transcript both ways.
            namespace M = ecs::model;
            if (step_ == 0) {
                if (!strip.tabOrder.empty()) {
                    const auto tab = strip.tabOrder.front();
                    auto opt = afterhours::EntityHelper::getEntityForID(tab);
                    if (opt.valid() && opt->has<ecs::Tab>())
                        M::split_tab(strip, app, tab, opt->get<ecs::Tab>().group + 1,
                                     M::SplitAxis::Horizontal);
                }
                ++motion_;
            } else if (step_ == 1) {
                M::merge_panes(strip, app);
                ++motion_;
            } else if (step_ < 34) {
                const float x = step_ % 3 == 0 ? layout.sidebar.x + 40.0f
                                : step_ % 3 == 1 ? layout.workspace.x + 300.0f
                                                 : layout.workspace.x + layout.workspace.width * 0.6f;
                const float y = step_ % 3 == 1 ? layout.tabStrip.y + 18.0f
                                               : layout.workspace.y + layout.workspace.height * 0.5f;
                Event move{Event::Kind::Move};
                move.x = x;
                move.y = y;
                queue_.push_back(move);
                Event wheel{Event::Kind::Wheel};
                wheel.x = step_ % 3 == 1 ? (step_ % 2 ? 6.0f : -6.0f) : 0.0f;
                wheel.y = step_ % 2 ? 7.0f : -7.0f;
                queue_.push_back(wheel);
                ++motion_;
            } else {
                std::printf("[soak] motion actions=%d tabs=%zu panes=%zu\n", motion_,
                            soak_tab_count(app), app.panes.size());
                std::fflush(stdout);
                if (motion_ < 90) wrong = "the motion phase did too little";
                return true;
            }
            ++step_;
            wait(3);
            return false;
        }
        return true;
    }

    bool shown(ecs::AppComponent& app, const std::string& id) {
        for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
            const auto& pane = app.panes[i];
            if (pane.selectedId != id) continue;
            // A reserved tab has no transcript to land; a thread is shown
            // when its messages are, not when its name is in the strip.
            return ecs::model::is_reserved_tab(id) || ecs::model::is_empty_cell(id) ||
                   id.rfind("new:", 0) == 0 ||
                   (pane.openSession && pane.openSession->summary.id == id);
        }
        return false;
    }

    bool tabs(ecs::AppComponent& app, ecs::TabStripComponent& strip,
              std::string& wrong) {
        namespace M = ecs::model;
        if (!started_) {
            started_ = true;
            const std::size_t want =
                args_.empty() || args_[0] == "all" ? app.catalog_size()
                                                   : std::stoul(args_[0]);
            for (const auto& s : app.sessions) {
                if (threads_ >= want) break;
                items_.push_back(s.id);
                ++threads_;
            }
            if (threads_ < want)
                app.scan_cold([&](const api::SessionSummary& s) {
                    if (threads_ >= want) return;
                    items_.push_back(s.id);
                    ++threads_;
                });
            // Every special tab the vocabulary names, with a payload where
            // one means something, plus the layout-only panels.
            for (const auto& def : M::kSurfaceDefs) {
                std::string payload;
                if (def.surface == M::Surface::Space && !app.spaces.empty())
                    payload = app.spaces.front().id;
                else if (def.surface == M::Surface::Chat)
                    payload = "room1";
                else if (def.surface == M::Surface::ChatView)
                    payload = "home";
                else if (def.surface == M::Surface::Search)
                    payload = "quota";
                else if (def.surface == M::Surface::Subagents && !app.sessions.empty())
                    payload = app.sessions.front().id;
                items_.push_back(M::surface_tab_id(def.surface, payload));
                ++specials_;
            }
            items_.push_back("new:soak");
            items_.push_back(std::string(M::kEmptyCellPrefix) + "soak");
            items_.push_back(std::string(M::kSurfacePrefix) + "from-a-newer-build");
            specials_ += 3;
            // A top-level pane, not a mini cell: new tabs belong in a strip
            // the close phase can walk one by one.
            app.focusedPane = 0;
            app.paneFocusPending = 0;
            std::printf("[soak] tabs threads=%zu specials=%zu catalog=%zu children=%zu\n",
                threads_, specials_, app.catalog_size(),
                        app.subagentSessions.size());
            std::fflush(stdout);
        }
        if (phase_ == 0 || phase_ == 1) {
            // Open, then switch: the same list twice. Opening goes through
            // the request a sidebar click raises, kept, and the next item
            // waits until this one is actually on screen with its content.
            if (step_ >= items_.size()) {
                print_soak_mark(phase_ == 0 ? "all-open" : "all-switched", app);
                ++phase_;
                step_ = 0;
                current_.clear();
                waited_ = 0;
                return false;
            }
            if (current_.empty()) {
                current_ = items_[step_];
                app.requestOpenTab = current_;
                app.requestOpenTabKeep = true;
                app.view = ecs::SmartView::Chat;
                waited_ = 0;
                return false;
            }
            if (shown(app, current_) || ++waited_ > 900) {
                if (!shown(app, current_)) {
                    const auto place = M::layout_place_of(app.layoutDocument, current_);
                    wrong = current_ + " never reached a pane; place=" + place.window +
                            "/" + place.parent + "/" + place.node + " focused=" +
                            std::to_string(app.focusedPane) + " groups=" +
                            std::to_string(app.groupCount) + " panes=";
                    for (std::size_t i = 0; i < app.active_pane_count(); ++i)
                        wrong += app.panes[i].selectedId + "/" +
                                 (app.panes[i].openSession
                                      ? app.panes[i].openSession->summary.id
                                      : "-") +
                                 ",";
                    return true;
                }
                if (phase_ == 1) ++switched_;
                ++step_;
                current_.clear();
                // The frame that landed the transcript rendered it. Queueing
                // idle frames here tripled a full catalog's cost without
                // drawing anything new.
            }
            return false;
        }
        // Close everything, one panel at a time. A Multiplex cell's tabs
        // have no strip entity, so walking tabOrder alone would close the
        // group in one step and never exercise the cells' own closes.
        std::string id;
        const auto first_panel = [&](auto&& self,
                                     const M::LayoutNode& node) -> void {
            if (!id.empty()) return;
            if (node.kind == M::LayoutNode::Kind::Panel ||
                node.kind == M::LayoutNode::Kind::Unknown) {
                id = M::layout_tab_id(node);
                return;
            }
            for (const auto& child : node.children) self(self, child);
        };
        if (const auto* window = app.layoutDocument.live_window())
            first_panel(first_panel, window->root);
        if (!id.empty()) {
            const bool inStrip = std::any_of(
                strip.tabOrder.begin(), strip.tabOrder.end(), [&](afterhours::EntityID entity) {
                    auto opt = afterhours::EntityHelper::getEntityForID(entity);
                    return opt.valid() && opt->has<ecs::Tab>() &&
                           opt->get<ecs::Tab>().sessionId == id;
                });
            const bool closed =
                inStrip ? M::request_close(strip, app, id, M::CloseIntent::Forced) ==
                              M::CloseOutcome::Closed
                        : (M::sync_layout_from_ui(strip, app),
                           M::layout_close(app.layoutDocument, id) &&
                               (M::materialize_layout(strip, app), true));
            if (!closed) {
                wrong = "a tab would not close: " + id;
                return true;
            }
            ++closed_;
            current_ = id;
            return false;
        }
        if (soak_tab_count(app) != 0) {
            wrong = "panels remained after the strip emptied";
            return true;
        }
        // Let retirement and the loader catch up before the memory mark the
        // gate compares against its baseline.
        if (step_ < 180) {
            ++step_;
            wait(1);
            return false;
        }
        print_soak_mark("zero-tabs", app);
        std::printf("[soak] tabs done opened=%zu switched=%zu closed=%zu remaining=%zu\n",
                    items_.size(), switched_, closed_, soak_tab_count(app));
        std::fflush(stdout);
        return true;
    }
};
