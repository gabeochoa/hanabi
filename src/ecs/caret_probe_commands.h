#pragma once

// Measuring a text field's caret against the glyphs the renderer drew:
//
//   expect_caret_aligned <field debug name> [with_selection]
//   expect_caret_aligned <field> with_placeholder <placeholder debug name>
//   expect_input_caret <field> <caret byte> [anchor=<byte>|anchor=none]
//
// The placeholder form is for an empty field whose hint is a sibling
// overlay rather than the widget's own text (the composer). It holds the
// hint's painted origin -- both axes -- and font size to the line the
// typed glyphs will use, because a hint placed by a constant can agree
// with the caret at one window size and sit inside its own first letter
// at another, or a line above it at every size.
// expect_input_caret keeps the selection's direction, which a start/end
// range throws away: the caret is the moving end and the anchor the fixed
// one, and those differ after a shift-left.
//
//// A screenshot can show a caret sitting through the last letter, but it
// cannot put a number on the error, and the layout rects alone cannot
// either -- a label's box is not where its glyphs start, because the
// renderer adds the theme text inset (and text_input's scroll offset)
// inside the draw. So this command does not re-derive the renderer's
// arithmetic. It turns on the library's draw capture for one frame and
// reads the two calls that actually painted: the "text" call for the line
// the caret is on, whose position is the glyph origin and whose height is
// the drawn font size, and the rectangle call for the caret itself. The
// expected caret x is that origin plus the advance of the text before the
// caret, measured in the face the line entity names at the size the draw
// used. Every run prints the signed error, pass or fail, so a regression
// arrives as a distance rather than as a verdict about a picture.
//
// `with_selection` also requires the selection band, and numbers both of
// its edges the same way. The band comes from the same widget arithmetic
// as the caret, so a fix that moved only the caret would pass every caret
// script while the highlight still sat half a character off the words.
//
// Included from e2e_commands.h, inside hanabi::e2e, because it needs
// built_last_frame() and the give-up frame beside it.

#include <afterhours/src/capture.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

struct HandleExpectCaretAlignedCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    // Half a pixel of origin snapping on each of two origins is layout, not
    // misalignment: the renderer rounds each widget's origin before it
    // draws, and the line and the caret round separately.
    static constexpr float kTolerance = 1.0f;

    int armedLine_ = -1;

    static std::string name_of(afterhours::Entity& e) {
        return e.has<afterhours::ui::UIComponentDebug>()
                   ? e.get<afterhours::ui::UIComponentDebug>().name()
                   : std::string();
    }

    static void collect(afterhours::Entity& e,
                        std::vector<afterhours::Entity*>& out) {
        out.push_back(&e);
        if (!e.has<afterhours::ui::UIComponent>()) return;
        for (const auto child : e.get<afterhours::ui::UIComponent>().children) {
            auto opt =
                afterhours::ui::UICollectionHolder::getEntityForID(child);
            if (opt.valid()) collect(opt.asE(), out);
        }
    }

    static afterhours::Entity* find_root(const std::string& name) {
        afterhours::Entity* out = nullptr;
        for (const auto& e : afterhours::ui::UICollectionHolder::get()
                                 .collection.get_entities()) {
            if (!e || name_of(*e) != name || !built_last_frame(e->id)) continue;
            if (!e->has<afterhours::text_input::HasTextAreaState>() &&
                !e->has<afterhours::text_input::HasTextInputState>())
                continue;
            out = e.get();
        }
        return out;
    }

    static afterhours::text_input::HasTextInputState* state_of(
        afterhours::Entity& root) {
        if (root.has<afterhours::text_input::HasTextAreaState>())
            return static_cast<afterhours::text_input::HasTextInputState*>(
                &root.get<afterhours::text_input::HasTextAreaState>());
        if (root.has<afterhours::text_input::HasTextInputState>())
            return &root.get<afterhours::text_input::HasTextInputState>();
        return nullptr;
    }

    static std::vector<afterhours::Entity*> live_named(
        const std::string& name) {
        std::vector<afterhours::Entity*> out;
        for (const auto& e : afterhours::ui::UICollectionHolder::get()
                                 .collection.get_entities())
            if (e && name_of(*e) == name && built_last_frame(e->id))
                out.push_back(e.get());
        return out;
    }

    static const afterhours::capture::DrawnCall* drawn(
        const afterhours::Entity& e, const char* opA,
        const char* opB = nullptr) {
        const afterhours::capture::DrawnCall* out = nullptr;
        for (const auto& call : afterhours::capture::calls()) {
            if (call.entity_id != static_cast<int>(e.id)) continue;
            if (call.op == opA || (opB != nullptr && call.op == opB))
                out = &call;
        }
        return out;
    }

    // The face the renderer drew a label in: its own font name with its
    // weight resolved, the same two fields render() hands set_active.
    static std::string face_of(afterhours::Entity& e) {
        const auto& cmp = e.get<afterhours::ui::UIComponent>();
        auto* fm = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::ui::FontManager>();
        if (fm == nullptr) return cmp.resolved_font_name();
        return fm->resolve_weighted(cmp.resolved_font_name(), cmp.font_weight);
    }

    static float advance(afterhours::Entity& line, const std::string& face,
                         const std::string& text, float size) {
        if (text.empty()) return 0.0f;
        auto* fm = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::ui::FontManager>();
        const float spacing =
            1.0f + line.get<afterhours::ui::HasLabel>().letter_spacing;
        return afterhours::measure_text(fm->get_font(face), text.c_str(), size,
                                        spacing)
            .x;
    }

    static void expect_input_caret(
        afterhours::testing::PendingE2ECommand& cmd) {
        if (!cmd.has_args(2)) {
            cmd.fail("expect_input_caret requires <field> <byte> "
                     "[anchor=<byte>|anchor=none]");
            return;
        }
        std::optional<std::optional<std::size_t>> wantAnchor;
        for (std::size_t i = 2; i < cmd.args.size(); ++i) {
            const std::string a = cmd.arg(static_cast<int>(i));
            if (a.rfind("anchor=", 0) != 0) {
                cmd.fail(std::format("expect_input_caret: unknown arg '{}'", a));
                return;
            }
            const std::string v = a.substr(7);
            wantAnchor = v == "none"
                             ? std::optional<std::size_t>()
                             : std::optional<std::size_t>(
                                   static_cast<std::size_t>(std::atoi(v.c_str())));
        }
        std::vector<afterhours::Entity*> roots;
        for (auto* e : live_named(cmd.arg(0)))
            if (state_of(*e) != nullptr) roots.push_back(e);
        const auto* st = roots.size() == 1 ? state_of(*roots.front()) : nullptr;
        const std::size_t want =
            static_cast<std::size_t>(std::atoi(cmd.arg(1).c_str()));
        const bool ok = st != nullptr && st->cursor_position == want &&
                        (!wantAnchor.has_value() ||
                         st->selection_anchor == *wantAnchor);
        if (ok) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        if (st == nullptr) {
            cmd.fail(std::format("expect_input_caret '{}': {} live fields",
                                 cmd.arg(0), roots.size()));
            return;
        }
        cmd.fail(std::format(
            "expect_input_caret '{}': caret={} anchor={} text='{}', expected "
            "caret={}{}",
            cmd.arg(0), st->cursor_position,
            st->selection_anchor ? std::to_string(*st->selection_anchor)
                                 : std::string("none"),
            st->text(), want,
            wantAnchor ? std::format(" anchor={}",
                                     *wantAnchor ? std::to_string(**wantAnchor)
                                                 : std::string("none"))
                       : std::string()));
    }

    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("expect_input_caret")) {
            expect_input_caret(cmd);
            return;
        }
        if (!cmd.is("expect_caret_aligned")) return;
        if (!cmd.has_args(1)) {
            cmd.fail(
                "expect_caret_aligned requires <field name> [with_selection]");
            return;
        }
        const std::string fieldName = cmd.arg(0);
        bool wantSelection = false;
        std::string placeholderName;
        for (std::size_t i = 1; i < cmd.args.size(); ++i) {
            if (cmd.arg(i) == "with_selection")
                wantSelection = true;
            else if (cmd.arg(i) == "with_placeholder" &&
                     i + 1 < cmd.args.size())
                placeholderName = cmd.arg(++i);
            else {
                cmd.fail(std::format("expect_caret_aligned: unknown arg '{}'",
                                     cmd.arg(i)));
                return;
            }
        }
        afterhours::Entity* root = find_root(fieldName);
        if (root == nullptr) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format(
                "expect_caret_aligned: no live text field named '{}'",
                fieldName));
            return;
        }
        const bool area = root->has<afterhours::text_input::HasTextAreaState>();
        afterhours::text_input::HasTextInputState* state =
            area ? static_cast<afterhours::text_input::HasTextInputState*>(
                       &root->get<afterhours::text_input::HasTextAreaState>())
                 : &root->get<afterhours::text_input::HasTextInputState>();

        // One frame to paint into the capture. The blink is held open for
        // that frame -- a hidden caret paints nothing, and which half of
        // the cycle a script lands in is wall clock, not alignment.
        if (armedLine_ != cmd.line_number) {
            armedLine_ = cmd.line_number;
            state->cursor_blink_timer = 0.0f;
            state->cursor_blink_rate = 10.0f;
            afterhours::capture::enable();
            afterhours::capture::clear();
            cmd.retry();
            return;
        }

        const auto finish = [&](bool ok, const std::string& report) {
            state->cursor_blink_rate = 0.53f;
            afterhours::capture::disable();
            armedLine_ = -1;
            if (ok || cmd.frames_alive >= kGiveUpFrame)
                std::printf("[E2E] caret %s: %s\n", fieldName.c_str(),
                            report.c_str());
            if (ok) {
                cmd.consume();
                return;
            }
            if (cmd.frames_alive < kGiveUpFrame) {
                // Field geometry converges over a frame or two (the widget
                // reads last frame's padding), so a fresh capture gets the
                // same grace every other assertion gets.
                cmd.retry();
                return;
            }
            cmd.fail(std::format("expect_caret_aligned '{}': {}", fieldName,
                                 report));
        };

        std::vector<afterhours::Entity*> tree;
        collect(*root, tree);
        afterhours::Entity* caret = nullptr;
        std::vector<afterhours::Entity*> lines;
        std::vector<afterhours::Entity*> bands;
        for (auto* e : tree) {
            const std::string n = name_of(*e);
            if (n == "cursor" || n == "text_area_cursor") caret = e;
            if (n == "text_area_line" || n == "text_area_placeholder" ||
                n == "text_input_field")
                lines.push_back(e);
            if (n == "selection" || n == "text_area_selection")
                bands.push_back(e);
        }
        if (caret == nullptr || lines.empty()) {
            finish(false, std::format("no {} in the field's tree",
                                      caret == nullptr ? "caret" : "line"));
            return;
        }

        // Which line the caret is on, and the text before it on that line.
        // Byte offsets throughout: cursor_position is a byte offset, and
        // the visual lines are byte ranges, so an accent or a CJK glyph
        // before the caret has to measure as the bytes it occupies.
        const std::string text = state->text();
        afterhours::Entity* line = lines.front();
        std::string rowText = text;
        std::size_t col = std::min(state->cursor_position, text.size());
        std::size_t row = 0;
        float scroll = state->scroll_offset_x;
        if (area) {
            auto& st = root->get<afterhours::text_input::HasTextAreaState>();
            row = st.layout_cache.line_at_offset(state->cursor_position);
            col = st.layout_cache.column_at_offset(state->cursor_position);
            rowText = st.layout_cache.line_text(text, row);
            scroll = st.scroll_offset_y;
            const std::size_t first =
                st.area_config.line_height > 0.0f
                    ? static_cast<std::size_t>(st.scroll_offset_y /
                                               st.area_config.line_height)
                    : 0;
            std::sort(
                lines.begin(), lines.end(),
                [](afterhours::Entity* a, afterhours::Entity* b) {
                    return afterhours::testing::ui_commands::get_screen_rect(*a)
                               .y <
                           afterhours::testing::ui_commands::get_screen_rect(*b)
                               .y;
                });
            if (row < first || row - first >= lines.size()) {
                finish(false,
                       std::format("caret row {} is outside the {} drawn "
                                   "lines from {}",
                                   row, lines.size(), first));
                return;
            }
            line = lines[row - first];
        } else if (text.empty()) {
            rowText.clear();
            col = 0;
        }

        const auto* textCall = drawn(*line, "text");
        const auto* caretCall = drawn(*caret, "rectangle_rounded", "rectangle");
        if (textCall == nullptr || caretCall == nullptr) {
            finish(false,
                   std::format("the frame painted no {} for the field",
                               textCall == nullptr ? "glyphs" : "caret"));
            return;
        }
        const std::string face = face_of(*line);
        const float size = textCall->rect.height;
        const float prefix = advance(*line, face, rowText.substr(0, col), size);
        const float wantX = textCall->rect.x + prefix;
        const float dx = caretCall->rect.x - wantX;

        // Vertically the two widgets promise different things, so each is
        // held to its own. A text area centres an 80%-of-line caret in the
        // line, and the renderer centres the glyph block in that same line,
        // so their centres belong together. A text input sizes its caret
        // to the font and starts it where the glyphs start, so their tops
        // belong together.
        auto* fm = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::ui::FontManager>();
        const float glyphLineH =
            afterhours::measure_text(fm->get_font(face), "Ag", size, 1.0f).y;
        const float dy =
            area ? (caretCall->rect.y + caretCall->rect.height * 0.5f) -
                       (textCall->rect.y + glyphLineH * 0.5f)
                 : caretCall->rect.y - textCall->rect.y;

        bool ok = std::fabs(dx) <= kTolerance && std::fabs(dy) <= kTolerance;
        std::string report = std::format(
            "dx={:+.2f} dy={:+.2f} (tol {:.2f}) face={} size={:.2f} row={} "
            "byte={}/{} scroll={:.1f} glyphs at {:.2f},{:.2f} prefix={:.2f} "
            "caret at {:.2f},{:.2f} {:.1f}x{:.1f} text='{}'",
            dx, dy, kTolerance, face, size, row, state->cursor_position,
            text.size(), scroll, textCall->rect.x, textCall->rect.y, prefix,
            caretCall->rect.x, caretCall->rect.y, caretCall->rect.width,
            caretCall->rect.height, rowText);

        if (wantSelection) {
            if (bands.size() != 1 || !state->has_selection()) {
                finish(false,
                       report +
                           std::format(" | wanted one selection band, "
                                       "found {} (selection {})",
                                       bands.size(),
                                       state->has_selection() ? "yes" : "no"));
                return;
            }
            const auto* band =
                drawn(*bands.front(), "rectangle_rounded", "rectangle");
            if (band == nullptr) {
                finish(false,
                       report + " | the frame painted no selection band");
                return;
            }
            // The selection the scripts assert on lives on the caret's
            // line; a range reaching off it would draw more than one band
            // and the count above has already refused it.
            std::size_t from = state->selection_start();
            std::size_t to = state->selection_end();
            if (area) {
                auto& st =
                    root->get<afterhours::text_input::HasTextAreaState>();
                const std::size_t start =
                    st.layout_cache.line(row).source_offset;
                from = from > start ? from - start : 0;
                to = to > start ? std::min(to - start, rowText.size()) : 0;
            }
            const float wantL =
                textCall->rect.x +
                advance(*line, face, rowText.substr(0, from), size);
            const float wantR =
                textCall->rect.x +
                advance(*line, face, rowText.substr(0, to), size);
            const float bandDx = band->rect.x - wantL;
            const float bandDr = band->rect.x + band->rect.width - wantR;
            const float bandDy =
                area ? (band->rect.y + band->rect.height * 0.5f) -
                           (textCall->rect.y + glyphLineH * 0.5f)
                     : band->rect.y - textCall->rect.y;
            ok = ok && std::fabs(bandDx) <= kTolerance &&
                 std::fabs(bandDr) <= kTolerance &&
                 std::fabs(bandDy) <= kTolerance;
            report += std::format(
                " | selection dx={:+.2f} dy={:+.2f} "
                "right={:+.2f} band at {:.2f},{:.2f} {:.2f}x{:.2f}",
                bandDx, bandDy, bandDr, band->rect.x, band->rect.y,
                band->rect.width, band->rect.height);
        }
        if (!placeholderName.empty()) {
            const auto hints = live_named(placeholderName);
            const afterhours::capture::DrawnCall* hint = nullptr;
            if (hints.size() == 1)
                for (const auto& call : afterhours::capture::calls())
                    if (call.entity_id == static_cast<int>(hints.front()->id) &&
                        call.op == "text" && call.text.size() > 1)
                        hint = &call;
            if (!text.empty() || hint == nullptr) {
                finish(false,
                       report + std::format(" | placeholder '{}': {} live, "
                                            "painted {}, draft '{}'",
                                            placeholderName, hints.size(),
                                            hint != nullptr ? "yes" : "no",
                                            text));
                return;
            }
            // wantX and the line's painted y are where byte 0's glyph
            // starts, which is the origin the hint has to share. This
            // held x alone for a while, on the theory that the hint kept
            // its own measured baseline; it didn't. The hint sat about
            // eight pixels above the line, so a caret exactly on its
            // glyphs read as a caret hanging below the placeholder, and
            // every script stayed green because none of them was asked.
            const float hintDx = hint->rect.x - wantX;
            const float hintDy = hint->rect.y - textCall->rect.y;
            const float hintDsize = hint->rect.height - size;
            ok = ok && std::fabs(hintDx) <= kTolerance &&
                 std::fabs(hintDy) <= kTolerance &&
                 std::fabs(hintDsize) <= 0.25f;
            report += std::format(
                " | placeholder dx={:+.2f} dy={:+.2f} dsize={:+.2f} hint at "
                "{:.2f},{:.2f} size={:.2f} '{}'",
                hintDx, hintDy, hintDsize, hint->rect.x, hint->rect.y,
                hint->rect.height, hint->text);
        }
        finish(ok, report);
    }
};

// click_text_byte <field> <byte>, drag_text_bytes <field> <from> <to>, and
// double_click_text_byte <field> <byte>: real pointer work on the glyph
// edge before that byte, read off the frame the renderer painted the same
// way expect_caret_aligned reads it. A coordinate a script measured once
// would rot with the face, and a click in the middle of a wide letter
// proves nothing: the widget's own click arithmetic is half a narrow
// character out, so the scripts aim it at narrow letters, where being
// out by the text inset lands the caret on a different byte.
struct HandleClickTextByteCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    int armedLine_ = -1;
    int phase_ = 0;
    float x1_ = 0, y1_ = 0, x2_ = 0, y2_ = 0;
    using Probe = HandleExpectCaretAlignedCommand;

    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || (!cmd.is("click_text_byte") &&
                                  !cmd.is("drag_text_bytes") &&
                                  !cmd.is("double_click_text_byte")))
            return;
        const bool drag = cmd.is("drag_text_bytes");
        if (!cmd.has_args(drag ? 3 : 2)) {
            cmd.fail(std::format("{} requires <field name> <byte>{}", cmd.name,
                                 drag ? " <byte>" : ""));
            return;
        }
        // Later phases of a drag or double click: the points came off the
        // captured frame, and the pointer now moves across real frames so
        // the widget sees press, held move, and release the way it would
        // from a hand.
        if (phase_ > 0 && armedLine_ == cmd.line_number) {
            ++phase_;
            if (drag && phase_ == 2) {
                afterhours::testing::test_input::set_mouse_position(x2_, y2_);
                cmd.retry();
            } else if (drag && phase_ == 3) {
                afterhours::testing::test_input::simulate_mouse_release();
                phase_ = 0; armedLine_ = -1; cmd.consume();
            } else if (!drag && phase_ < 4) {
                cmd.retry();
            } else {
                afterhours::testing::test_input::simulate_click(x1_, y1_);
                phase_ = 0; armedLine_ = -1; cmd.consume();
            }
            return;
        }
        afterhours::Entity* root = Probe::find_root(cmd.arg(0));
        if (root == nullptr) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format(
                "{}: no live text field named '{}'", cmd.name, cmd.arg(0)));
            return;
        }
        if (armedLine_ != cmd.line_number) {
            armedLine_ = cmd.line_number;
            afterhours::capture::enable();
            afterhours::capture::clear();
            cmd.retry();
            return;
        }
        const auto done = [&] {
            afterhours::capture::disable();
            armedLine_ = -1;
        };
        const bool area = root->has<afterhours::text_input::HasTextAreaState>();
        afterhours::text_input::HasTextInputState* state =
            area ? static_cast<afterhours::text_input::HasTextInputState*>(
                       &root->get<afterhours::text_input::HasTextAreaState>())
                 : &root->get<afterhours::text_input::HasTextInputState>();
        const std::string text = state->text();
        const auto point_for = [&](std::size_t wanted)
            -> std::optional<std::pair<float, float>> {
        const std::size_t byte = std::min(wanted, text.size());
        std::vector<afterhours::Entity*> tree;
        Probe::collect(*root, tree);
        std::vector<afterhours::Entity*> lines;
        for (auto* e : tree) {
            const std::string n = Probe::name_of(*e);
            if (n == "text_area_line" || n == "text_input_field")
                lines.push_back(e);
        }
        std::string rowText = text;
        std::size_t col = byte;
        afterhours::Entity* line = lines.empty() ? nullptr : lines.front();
        if (area && line != nullptr) {
            auto& st = root->get<afterhours::text_input::HasTextAreaState>();
            const std::size_t row = st.layout_cache.line_at_offset(byte);
            col = st.layout_cache.column_at_offset(byte);
            rowText = st.layout_cache.line_text(text, row);
            const std::size_t first =
                st.area_config.line_height > 0.0f
                    ? static_cast<std::size_t>(st.scroll_offset_y /
                                               st.area_config.line_height)
                    : 0;
            std::sort(
                lines.begin(), lines.end(),
                [](afterhours::Entity* a, afterhours::Entity* b) {
                    return afterhours::testing::ui_commands::get_screen_rect(*a)
                               .y <
                           afterhours::testing::ui_commands::get_screen_rect(*b)
                               .y;
                });
            line = (row >= first && row - first < lines.size())
                       ? lines[row - first]
                       : nullptr;
        }
        const auto* call =
            line == nullptr ? nullptr : Probe::drawn(*line, "text");
        if (call == nullptr) return std::nullopt;
        return std::pair{call->rect.x +
                             Probe::advance(*line, Probe::face_of(*line),
                                            rowText.substr(0, col),
                                            call->rect.height),
                         call->rect.y + call->rect.height * 0.5f};
        };
        const auto first = point_for(
            static_cast<std::size_t>(std::atoi(cmd.arg(1).c_str())));
        const auto second = drag ? point_for(static_cast<std::size_t>(
                                       std::atoi(cmd.arg(2).c_str())))
                                 : first;
        if (!first || !second) {
            done();
            if (cmd.frames_alive < kGiveUpFrame) { cmd.retry(); return; }
            cmd.fail(std::format("{} '{}': the frame painted no glyphs",
                                 cmd.name, cmd.arg(0)));
            return;
        }
        x1_ = first->first; y1_ = first->second;
        x2_ = second->first; y2_ = second->second;
        std::printf("[E2E] %s %s at %.2f,%.2f -> %.2f,%.2f\n",
                    cmd.name.c_str(), cmd.arg(0).c_str(), x1_, y1_, x2_, y2_);
        afterhours::capture::disable();
        if (cmd.is("click_text_byte")) {
            done();
            afterhours::testing::test_input::simulate_click(x1_, y1_);
            cmd.consume();
            return;
        }
        phase_ = 1;
        if (drag)
            afterhours::testing::press_mouse_at(x1_, y1_);
        else
            afterhours::testing::test_input::simulate_click(x1_, y1_);
        cmd.retry();
    }
};
