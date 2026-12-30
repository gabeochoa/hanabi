#pragma once

// The transcript as a document, published beside its controls.
//
// Announcements say a reply landed. This is what makes the reply
// itself readable: each pane the build drew a transcript into gets a
// scroll area holding a document, and the document holds the rows in
// reading order -- an author heading, then the reply's own headings a
// level below it, paragraphs with character ranges, lists, tables,
// code and links. The controls stay where they were, because a Copy
// button is a control; the prose stops pretending to be one.
//
// The document holds the window the ledger materialized, overscan
// included, and that's a deliberate bound rather than an oversight.
// This transcript is virtualized because a thread can hold tens of
// thousands of rows, and parsing all of them into accessibility
// elements on open would hand that cost straight back. Rows enter the
// document as the pane scrolls them into the window, with the same
// hidden rows the ledger hides: a quiet display mode, a folded pile
// and reasoning nobody opened don't come back through this door.
//
// A steady frame does no work here. The key is the transcript
// versions, the windows and the rows' geometry, hashed without
// allocating; scrolling inside a window only moves the document's
// frame, because its paragraphs are placed in its own space.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../a11y_bridge.h"
#include "../api/ask_history.h"
#include "../api/notice_kinds.h"
#include "../api/tool_kinds.h"
#include "../ui/link_detect.h"
#include "../ui/md_live.h"
#include "../ui/thinking_tags.h"
#include "../ui/transcript_display.h"
#include "../ui/transcript_document.h"
#include "../util/format.h"
#include "../util/prof.h"
#include "components.h"
#include "redact_secrets.h"
#include "transcript_document_geometry.h"
#include "ui_imports.h"

namespace ecs {

// Part of the screen reader system rather than a system of its own: the
// announcements and the document answer to the same frame, and another
// registered system is another query a frame forever.
struct TranscriptDocument {
    void step(AppComponent& app) {
        char link[4096] = {};
        native_a11y_take_link(link, sizeof(link));
        if (link[0] != '\0') hanabi::links::open(link);

        gather(app);
        std::uint64_t key = 1469598103934665603ULL;
        const auto mix = [&key](std::uint64_t v) {
            key = (key ^ v) * 1099511628211ULL;
        };
        const auto mix_text = [&](std::string_view v) {
            mix(std::hash<std::string_view>{}(v));
        };
        const auto mix_float = [&](float v) {
            mix(static_cast<std::uint64_t>(
                static_cast<long long>(std::llround(v * 4.0f))));
        };
        mix(inputs_.size());
        // A raw-source toggle can leave every height where it was.
        mix(app.rawMsgs.size());
        mix(app.expandedNotices.size());
        mix(app.expandedCompaction.size());
        mix(app.thinkingRows.expanded.size() + app.thinkingRows.collapsed.size());
        mix(app.deliveryRows.expanded.size() + app.deliveryRows.collapsed.size());
        for (const Input& in : inputs_) {
            mix(in.pane);
            mix_text(in.geometry->session);
            mix(in.pane_state->transcriptVersion);
            mix(in.geometry->first);
            mix(in.geometry->last);
            mix_float(in.geometry->gutter);
            mix_float(in.geometry->column_w);
            mix_float(in.geometry->origin_y);
            mix_float(in.ledger->total());
            const model::LedgerFacts& f = in.ledger->facts();
            mix(f.broadcast_mode ? 1 : 0);
            mix(static_cast<std::uint64_t>(f.tool_calls));
            mix(static_cast<std::uint64_t>(f.response_streaming));
            mix(f.show_reasoning ? 1 : 0);
            mix(f.thinking_open_by_default ? 1 : 0);
            mix(f.deliveries_open_by_default ? 1 : 0);
            mix(f.streaming ? 1 : 0);
            mix(f.live_index);
            mix(Settings::get().get_show_timestamps() ? 1 : 0);
            // The window's own rows. A disclosure the reader opened, a
            // row the display mode hid and a height a measure corrected
            // all move this, so the document can't keep serving the
            // shape the pane had a click ago. The window is bounded by
            // the viewport, so the walk is too.
            for (std::size_t r = in.geometry->first; r < in.geometry->last;
                 ++r) {
                const model::RowGeom& g = in.ledger->geom(r);
                mix(static_cast<std::uint64_t>(g.kind));
                mix(g.hidden ? 1 : 0);
                mix(g.span);
                mix_float(g.before);
                mix_float(g.h);
                mix_float(g.after);
            }
        }
        if (key != key_) {
            key_ = key;
            hanabi::prof::Scope _p("a11y.document");
            build(app);
            frames_.clear();
        }
        // Frames last, and separately: the scroller's place and offset
        // are the only things a scroll changes.
        bool moved = frames_.size() != inputs_.size() * 5;
        if (!moved)
            for (std::size_t i = 0; i < inputs_.size(); ++i) {
                const Input& in = inputs_[i];
                if (frames_[i * 5] != in.x || frames_[i * 5 + 1] != in.y ||
                    frames_[i * 5 + 2] != in.scroll_y ||
                    frames_[i * 5 + 3] != in.height ||
                    frames_[i * 5 + 4] != in.width)
                    moved = true;
            }
        if (!moved && !nodes_.empty()) return;
        if (nodes_.empty() && published_empty_) return;
        frames_.clear();
        for (const Input& in : inputs_) {
            frames_.push_back(in.x);
            frames_.push_back(in.y);
            frames_.push_back(in.scroll_y);
            frames_.push_back(in.height);
            frames_.push_back(in.width);
            if (in.root >= 0 && static_cast<std::size_t>(in.root) < nodes_.size()) {
                Owned& root = nodes_[static_cast<std::size_t>(in.root)];
                root.x = in.x;
                root.y = in.y;
                root.width = in.width;
                root.height = in.height;
                if (static_cast<std::size_t>(in.root + 1) < nodes_.size())
                    nodes_[static_cast<std::size_t>(in.root + 1)].y =
                        -in.scroll_y;
            }
        }
        publish();
    }

   private:
    struct Input {
        std::size_t pane = 0;
        const Pane* pane_state = nullptr;
        const transcript_document_geometry::PaneGeometry* geometry = nullptr;
        const model::TranscriptLedger* ledger = nullptr;
        float x = 0, y = 0, width = 0, height = 0, scroll_y = 0;
        int root = -1;
    };
    struct Owned {
        std::string key, label, text, url;
        const char* role = "text";
        int parent = -1;
        int heading_level = 0;
        float x = 0, y = 0, width = 0, height = 0;
    };

    void gather(AppComponent& app) {
        // Roots belong to the last build; a gather that finds the same
        // panes in the same order keeps them, and anything else moves
        // the key and rebuilds before a frame is applied.
        roots_.clear();
        for (const Input& in : inputs_) roots_.push_back(in.root);
        inputs_.clear();
        if (app.view != SmartView::Chat) return;
        for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
            const Pane& pane = app.panes[i];
            const auto* geometry = transcript_document_geometry::at(i);
            if (!pane.openSession || geometry == nullptr ||
                geometry->session != pane.openSession->summary.id ||
                geometry->scroll_entity < 0)
                continue;
            const model::TranscriptLedger* ledger =
                model::transcript_ledgers().peek(geometry->ledger_key);
            if (ledger == nullptr ||
                ledger->rows() != pane.openSession->messages.size() ||
                geometry->last > ledger->rows() ||
                geometry->first > geometry->last)
                continue;
            auto opt = afterhours::ui::UICollectionHolder::getEntityForID(
                static_cast<afterhours::EntityID>(geometry->scroll_entity));
            if (!opt.valid()) continue;
            const Entity& scroll = opt.asE();
            if (!scroll.has<afterhours::ui::UIComponent>() ||
                !scroll.has<afterhours::ui::HasScrollView>())
                continue;
            const auto& uic = scroll.get<afterhours::ui::UIComponent>();
            // A pane that isn't drawing its transcript this frame --
            // Settings over it, a board in its place -- leaves a stale
            // slot and an undrawn scroller. The document goes with it.
            if (!uic.was_rendered_to_screen || uic.should_hide) continue;
            const auto r = uic.rect();
            Input in;
            in.pane = i;
            in.pane_state = &pane;
            in.geometry = geometry;
            in.ledger = ledger;
            in.x = r.x;
            in.y = r.y;
            in.width = r.width;
            in.height = r.height;
            in.scroll_y =
                scroll.get<afterhours::ui::HasScrollView>().scroll_offset.y;
            if (inputs_.size() < roots_.size()) in.root = roots_[inputs_.size()];
            inputs_.push_back(in);
        }
    }

    int add(std::string key, const char* role, int parent, float x, float y,
            float width, float height, std::string label = {},
            std::string text = {}, int heading_level = 0,
            std::string url = {}) {
        Owned node;
        node.key = std::move(key);
        node.role = role;
        node.parent = parent;
        node.x = x;
        node.y = y;
        node.width = std::max(1.0f, width);
        node.height = std::max(1.0f, height);
        node.label = std::move(label);
        node.text = std::move(text);
        node.heading_level = heading_level;
        node.url = std::move(url);
        nodes_.push_back(std::move(node));
        return static_cast<int>(nodes_.size()) - 1;
    }

    void publish() {
        published_.clear();
        published_.reserve(nodes_.size());
        for (const Owned& n : nodes_) {
            NativeA11yDocumentNode node{};
            node.key = n.key.c_str();
            node.role = n.role;
            node.label = n.label.c_str();
            node.text = n.text.c_str();
            node.url = n.url.c_str();
            node.parent = n.parent;
            node.heading_level = n.heading_level;
            node.x = n.x;
            node.y = n.y;
            node.width = n.width;
            node.height = n.height;
            published_.push_back(node);
        }
        native_a11y_publish_documents(published_.data(), published_.size());
        published_empty_ = nodes_.empty();
    }

    static std::string row_key(const Input& in, std::size_t row,
                               const api::Message& m) {
        std::string key = "p" + std::to_string(in.pane) + ":" +
                          in.geometry->session + ":";
        key += m.id.empty() ? ("i" + std::to_string(row)) : m.id;
        return key;
    }

    static std::string redacted(std::string_view text) {
        return hanabi::redact::redact_secrets(std::string(text));
    }

    // The words a row is named by, and the time the footer carries
    // where the reader asked for times.
    static std::string author_heading(const api::Message& m,
                                      std::string_view who) {
        std::string out(who);
        if (Settings::get().get_show_timestamps() && m.created_at > 0) {
            const std::string when = fmtutil::footer_time(m.created_at);
            if (!when.empty()) out += ", " + when;
        }
        return out;
    }

    void build(AppComponent& app) {
        nodes_.clear();
        for (Input& in : inputs_) {
            const auto& session = *in.pane_state->openSession;
            const std::string base =
                "p" + std::to_string(in.pane) + ":" + in.geometry->session;
            in.root = add(base + ":scroll", "scrollarea", -1, in.x, in.y,
                          in.width, in.height, "Transcript");
            // The document is the whole content, not the viewport: its
            // paragraphs sit at their content places inside it, and a
            // scroll moves this one frame.
            const float content_h = in.geometry->origin_y +
                                    in.ledger->total() +
                                    in.ledger->slack_below();
            const int document = add(
                base + ":document", "document", in.root, in.geometry->gutter,
                -in.scroll_y, in.geometry->column_w, content_h,
                session.summary.title.empty() ? "Conversation"
                                              : redacted(session.summary.title));
            for (std::size_t r = in.geometry->first; r < in.geometry->last;
                 ++r) {
                const model::RowGeom& g = in.ledger->geom(r);
                if (g.hidden) continue;
                const float y = in.geometry->origin_y + in.ledger->top_of(r) +
                                g.before;
                build_row(app, in, document, r, g, y,
                          std::max(1.0f, g.h + g.after));
            }
        }
    }

    // Blocks sharing one row's frame, by their line counts. The row's
    // frame is the ledger's and exact; where a paragraph sits inside
    // it isn't retained anywhere, and pretending otherwise would be a
    // second layout.
    void build_blocks(const std::string& key, int document,
                      const std::vector<hanabi::transcript_document::Block>& blocks,
                      float y, float height, float width,
                      int heading_shift = 2) {
        namespace doc = hanabi::transcript_document;
        float total = 0.0f;
        for (const doc::Block& b : blocks) total += doc::line_weight(b);
        if (total <= 0.0f) return;
        float at = y;
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            const doc::Block& b = blocks[i];
            const float h = i + 1 == blocks.size()
                                ? std::max(1.0f, y + height - at)
                                : std::max(1.0f, height * doc::line_weight(b) / total);
            const std::string k = key + ":b" + std::to_string(i);
            int node = -1;
            switch (b.kind) {
                case doc::Kind::Heading:
                    node = add(k, "heading", document, 0, at, width, h,
                               b.text, {}, std::min(6, heading_shift + b.level));
                    break;
                case doc::Kind::Paragraph:
                    node = add(k, "text", document, 0, at, width, h, {},
                               b.text);
                    break;
                case doc::Kind::Quote: {
                    const int group =
                        add(k, "group", document, 0, at, width, h, "Quote");
                    node = add(k + ":t", "text", group, 14, 0, width - 14, h,
                               {}, b.text);
                    break;
                }
                case doc::Kind::Code: {
                    const int group = add(
                        k, "group", document, 0, at, width, h,
                        b.label.empty() ? "Code" : "Code, " + b.label);
                    node = add(k + ":t", "text", group, 8, 0, width - 16, h,
                               {}, b.text);
                    break;
                }
                case doc::Kind::Image:
                    node = add(k, "image", document, 0, at, width, h,
                               b.text.empty() ? "Image" : b.text);
                    break;
                case doc::Kind::List: {
                    const int list = add(
                        k, "list", document, 0, at, width, h,
                        "List, " + std::to_string(b.items.size()) +
                            (b.items.size() == 1 ? " item" : " items"));
                    float item_y = 0.0f;
                    const float item_h =
                        b.items.empty()
                            ? h
                            : h / static_cast<float>(b.items.size());
                    for (std::size_t j = 0; j < b.items.size(); ++j) {
                        const doc::Item& item = b.items[j];
                        const float indent =
                            20.0f + 14.0f * static_cast<float>(item.level);
                        const int entry = add(
                            k + ":i" + std::to_string(j), "text", list, indent,
                            item_y, width - indent, item_h, {},
                            item.marker.empty()
                                ? item.text
                                : item.marker + " " + item.text);
                        add_links(k + ":i" + std::to_string(j), list,
                                  item.links, indent, item_y, width - indent,
                                  item_h);
                        (void)entry;
                        item_y += item_h;
                    }
                    break;
                }
                case doc::Kind::Table: {
                    const std::size_t cols =
                        b.rows.empty() ? 0 : b.rows[0].size();
                    const int table = add(
                        k, "table", document, 0, at, width, h,
                        "Table, " +
                            std::to_string(b.rows.empty() ? 0 : b.rows.size() - 1) +
                            " rows, " + std::to_string(cols) + " columns");
                    const float row_h =
                        b.rows.empty() ? h
                                       : h / static_cast<float>(b.rows.size());
                    for (std::size_t ri = 0; ri < b.rows.size(); ++ri) {
                        const int row = add(
                            k + ":r" + std::to_string(ri), "row", table, 0,
                            row_h * static_cast<float>(ri), width, row_h,
                            ri == 0 ? "Header" : "");
                        const std::size_t n = std::max<std::size_t>(1, cols);
                        const float cell_w = width / static_cast<float>(n);
                        for (std::size_t ci = 0; ci < b.rows[ri].size(); ++ci) {
                            // A body cell names its column. Read in a row,
                            // "12" alone doesn't say what was counted.
                            std::string label;
                            if (ri > 0 && ci < b.rows[0].size() &&
                                !b.rows[0][ci].empty())
                                label = b.rows[0][ci];
                            add(k + ":r" + std::to_string(ri) + "c" +
                                    std::to_string(ci),
                                "cell", row, cell_w * static_cast<float>(ci), 0,
                                cell_w, row_h, label, b.rows[ri][ci]);
                        }
                    }
                    break;
                }
            }
            if (node >= 0 && b.kind != doc::Kind::List)
                add_links(k, document, b.links, 0, at, width, h);
            at += h;
        }
    }

    void add_links(const std::string& key, int parent,
                   const std::vector<hanabi::transcript_document::Link>& links,
                   float x, float y, float width, float height) {
        for (std::size_t i = 0; i < links.size(); ++i)
            add(key + ":l" + std::to_string(i), "link", parent, x, y, width,
                height, links[i].label, {}, 0, links[i].url);
    }

    void speech(AppComponent& app, const Input& in, int document, std::size_t r,
                const api::Message& m, const model::RowGeom& g, float y,
                float height) {
        namespace doc = hanabi::transcript_document;
        const std::string key = row_key(in, r, m);
        const float width = in.geometry->column_w;
        const bool user = m.role == api::Role::User;
        const std::string who =
            user ? (m.author_name.empty() ? "You" : redacted(m.author_name))
            : m.role == api::Role::System ? "System"
                                          : "Assistant";
        // A continuation fragment has no author row on screen, but a
        // document still has to say who is talking when the speaker
        // changes. The ledger's own flag is that change.
        float body_y = y;
        float body_h = height;
        if (g.showAuthor || user) {
            const float head_h = std::min(22.0f, height * 0.4f);
            add(key + ":author", "heading", document, 0, y, width, head_h,
                author_heading(m, who), {}, 2);
            body_y += head_h;
            body_h = std::max(1.0f, height - head_h);
        }
        std::string text = redacted(m.text);
        if (m.role == api::Role::Assistant &&
            m.kind == api::EventKind::Text && m.subtitle != "thinking")
            text = hanabi::thinking_tags::unwrap(text);
        if (g.live)
            text = hanabi::md_live::live_body(hanabi::transcript_display::streamed(
                text, hanabi::transcript_display::streaming_from(
                          Settings::get().get_response_streaming())));
        const bool raw =
            !g.live &&
            app.rawMsgs.count(in.geometry->session + "/" +
                           (m.id.empty() ? "i" + std::to_string(r) : m.id)) != 0;
        std::vector<doc::Block> blocks =
            user || raw || m.role == api::Role::System
                ? doc::parse_plain(text)
                : doc::parse(text);
        for (const api::Attachment& a : m.attachments) {
            const std::string name = !a.name.empty() ? a.name : a.path;
            if (!name.empty())
                blocks.push_back(doc::Block{
                    .kind = a.is_image() ? doc::Kind::Image
                                         : doc::Kind::Paragraph,
                    .text = redacted(name)});
        }
        if (!m.image_path.empty() && m.attachments.empty())
            blocks.push_back(doc::Block{.kind = doc::Kind::Image,
                                        .text = "Attached image"});
        if (blocks.empty() && g.live)
            blocks.push_back(doc::Block{.kind = doc::Kind::Paragraph,
                                        .text = "Thinking"});
        build_blocks(key, document, blocks, body_y, body_h, width);
    }

    void build_row(AppComponent& app, const Input& in, int document,
                   std::size_t r, const model::RowGeom& g, float y,
                   float height) {
        namespace doc = hanabi::transcript_document;
        const auto& msgs = in.pane_state->openSession->messages;
        const api::Message& m = msgs[r];
        const std::string key = row_key(in, r, m);
        const float width = in.geometry->column_w;
        const auto summary = [&](const std::string& text) {
            if (!text.empty())
                add(key + ":s", "text", document, 0, y, width, height, {},
                    redacted(text));
        };
        const auto headed = [&](const std::string& head,
                                const std::string& body) {
            const float head_h = std::min(22.0f, height * 0.4f);
            add(key + ":h", "heading", document, 0, y, width, head_h,
                redacted(head), {}, 2);
            if (!body.empty())
                build_blocks(key, document, doc::parse(redacted(body)),
                             y + head_h, std::max(1.0f, height - head_h),
                             width);
        };

        switch (g.kind) {
            case model::RowGeom::Bubble:
            case model::RowGeom::System:
                speech(app, in, document, r, m, g, y, height);
                return;
            case model::RowGeom::Thinking: {
                // Reasoning the reader opened is readable; reasoning
                // they didn't stays a line saying it's there. The
                // announcement rule was the same shape for the same
                // reason.
                const std::string k =
                    m.id.empty() ? "think" + std::to_string(r) : m.id;
                if (app.thinkingRows.is_open(
                        k, Settings::get().get_thinking_open_by_default()))
                    headed("Reasoning", m.text);
                else
                    summary("Reasoning, collapsed");
                return;
            }
            case model::RowGeom::Delivery: {
                const std::string k =
                    m.id.empty() ? "deliv" + std::to_string(r) : "d" + m.id;
                std::string head = m.subtitle.empty() ? "Update" : m.subtitle;
                if (!m.tool_status.empty()) head += ", " + m.tool_status;
                if (app.deliveryRows.is_open(
                        k, Settings::get().get_deliveries_open_by_default()))
                    headed(head, m.text);
                else
                    summary(head + ", collapsed");
                return;
            }
            case model::RowGeom::Compaction: {
                const std::string k =
                    m.id.empty() ? "compaction" + std::to_string(r) : m.id;
                if (!m.text.empty() && app.expandedCompaction.count(k) != 0)
                    headed("Earlier messages compacted", m.text);
                else
                    summary("Earlier messages compacted");
                return;
            }
            case model::RowGeom::ToolPile:
            case model::RowGeom::Stretch: {
                // The pile's own header is a control, and expanding it
                // is how the calls get read. The document says how much
                // work stands here rather than dumping output nobody
                // opened; a failed call is never in a pile, so nothing
                // urgent hides behind the count.
                int failed = 0, running = 0;
                for (std::size_t j = r;
                     j < std::min(msgs.size(), r + g.span); ++j) {
                    if (msgs[j].tool_status == "failed") ++failed;
                    if (msgs[j].tool_status == "running") ++running;
                }
                std::string text = std::to_string(g.span) +
                                   (g.kind == model::RowGeom::Stretch
                                        ? " steps"
                                        : " tool calls");
                if (running > 0) text += ", running";
                if (failed > 0) text += ", " + std::to_string(failed) + " failed";
                summary(text);
                return;
            }
            case model::RowGeom::ToolBlock:
            case model::RowGeom::Spawn: {
                std::string name = api::tool_kinds::display_name(m.subtitle);
                if (name.empty()) name = m.subtitle;
                std::string text =
                    g.kind == model::RowGeom::Spawn ? "Sub-agent" : "Tool call";
                if (!name.empty()) text += ": " + name;
                const std::string first =
                    std::string(std::string_view(m.text).substr(
                        0, m.text.find('\n')));
                if (!first.empty() && first != name) text += ", " + first;
                if (!m.tool_status.empty()) text += ", " + m.tool_status;
                summary(text);
                return;
            }
            case model::RowGeom::Artifact: {
                std::string text = "Artifact";
                const std::string name =
                    m.has_artifact() && !m.artifact().file.empty()
                        ? m.artifact().file
                        : m.subtitle;
                if (!name.empty()) text += ": " + name;
                summary(text);
                return;
            }
            case model::RowGeom::Element: {
                const std::string title =
                    !m.element().title.empty() ? m.element().title : m.subtitle;
                if (!m.element().table_text.empty())
                    headed(title.empty() ? "Card" : title,
                           m.element().table_text);
                else if (!m.text.empty())
                    headed(title.empty() ? "Card" : title, m.text);
                else
                    summary(title.empty() ? "Card" : "Card: " + title);
                return;
            }
            case model::RowGeom::RunOutcome:
                summary(m.run_outcome.empty()
                            ? "Run finished"
                            : "Run " + m.run_outcome +
                                  (m.run_note.empty() ? "" : ", " + m.run_note));
                return;
            case model::RowGeom::Event:
            default:
                break;
        }
        if (m.kind == api::EventKind::Ask) {
            std::string body;
            if (!m.ask().action.empty()) {
                body = m.text;
                const std::string detail = api::ask_history::detail(m.ask());
                if (!detail.empty()) {
                    if (!body.empty()) body += "\n\n";
                    body += detail;
                }
            }
            headed(api::ask_history::head(m.ask()), body);
            return;
        }
        if (m.kind == api::EventKind::Notice) {
            const std::string k =
                m.id.empty() ? "n" + std::to_string(r) : "n" + m.id;
            if (app.expandedNotices.count(k) != 0) {
                std::string body = m.text;
                if (!m.notice_info.empty()) body += "\n" + m.notice_info;
                headed("Notice", body);
            } else {
                summary(api::notice_kinds::display_line(m.subtitle, m.text));
            }
            return;
        }
        if (m.kind == api::EventKind::ForkBoundary) {
            summary("Forked from another conversation");
            return;
        }
        const char* word = m.kind == api::EventKind::Node    ? "Node"
                           : m.kind == api::EventKind::Skill ? "Skill"
                           : m.kind == api::EventKind::Status ? "Status"
                           : m.kind == api::EventKind::Plan   ? "Plan"
                           : m.kind == api::EventKind::Goal   ? "Goal"
                                                              : "Event";
        std::string text = word;
        const std::string line = m.kind == api::EventKind::Skill
                                     ? m.subtitle
                                     : (m.text.empty() ? m.subtitle : m.text);
        if (!line.empty()) text += ": " + line;
        summary(text);
    }

    std::vector<Input> inputs_;
    std::vector<Owned> nodes_;
    std::vector<NativeA11yDocumentNode> published_;
    std::vector<float> frames_;
    std::uint64_t key_ = 0;
    bool published_empty_ = true;
    std::vector<int> roots_;
};

}  // namespace ecs
