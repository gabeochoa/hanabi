#pragma once

// An artifact, opened: what it is, a rendering of it where this app has
// one, and the ways out where it doesn't.
//
// The kinds and their bounded models live in ui/artifact_document.h, read
// off the bytes rather than the header. This file draws them, and the rule
// it keeps throughout is that a frame builds only what a reader can see.
// The transcript learned that the hard way and a report is worse: a 30 KB
// page is several screens, a 32 MB one is a thousand pages, and building
// them all to show the first would make opening a report the slowest thing
// in the app. Pages off screen are a height and nothing else, measured when
// they first arrive and estimated until then, so the scrollbar tells the
// truth about the length without anyone laying the whole file out.
//
// Exits are in the header for every kind, not only the ones without a
// rendering. Download streams the whole artifact to Downloads, Save puts
// the read's own bytes where the reader picks, and the web app is one click
// away when there's a web base to send it to.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "../keys.h"
#include "../native_extras.h"
#include "../native_menu.h"
#include "../ui/artifact_document.h"
#include "../ui/artifact_exits.h"
#include "../ui/artifact_models.h"
#include "../ui/design_buttons.h"
#include "../ui/edged_field.h"
#include "../ui/icons.h"
#include "../ui/inflate.h"
#include "../ui/inline_image.h"
#include "../ui/link_detect.h"
#include "../ui/secondary_surface.h"
#include "../ui/syntax_highlighter.h"
#include "components.h"
#include "keyboard_focus.h"
#include "markdown_host.h"
#include "ui_imports.h"

namespace ecs {

struct ArtifactViewerSystem : afterhours::System<UIContext<InputAction>> {
    static constexpr float kMargin = 48.0f;
    static constexpr float kHeaderH = 46.0f;
    static constexpr float kBannerH = 34.0f;
    static constexpr float kFindH = 40.0f;
    static constexpr float kRowH = 22.0f;
    // Code is 12 in the code face's own metrics, whose line is 16, so this
    // pitch still holds it with a point either side. It stays a constant
    // because the viewer is chrome: nothing here zooms, and page heights
    // are cached against width alone.
    static constexpr float kCodePitch = 18.0f;
    static constexpr float kPad = 16.0f;
    static constexpr float kReadingW = 760.0f;
    // How far past the viewport a page or row is still built. Scrolling
    // eases, so content that appears exactly at the edge appears late.
    static constexpr float kBuildMargin = 500.0f;
    static constexpr int kBackdropId = 8300;
    static constexpr int kLayer = 13;

    using Doc = hanabi::artifact_document::Document;
    using Kind = hanabi::artifact_document::Kind;

    struct Preview {
        std::string path;
        std::string media_type;
        bool truncated = false;
        Doc doc;
        std::optional<hanabi::artifact_models::Table> table;
        std::set<std::size_t> numeric;
        std::vector<float> widths;
        std::optional<hanabi::artifact_models::Listing> listing;
        std::vector<hanabi::artifact_models::OutlineRow> outline;
        std::set<std::size_t> collapsed;
        std::string failure;
        // Heights are a function of the width they were measured at, so a
        // resize drops them rather than scrolling by a stale number.
        float measured_width = -1.0f;
        std::vector<float> page_heights;   // 0 = not measured yet
        std::vector<std::vector<std::size_t>> page_lines;
        std::vector<std::vector<float>> page_line_heights;
        std::vector<float> cell_heights;
        std::set<int> json_folded;
        std::vector<int> json_visible;
        bool json_dirty = true;
        // Find, over the loaded artifact.
        std::string find_query;
        std::string searched = "\x01";  // never a query, so the first one runs
        std::vector<std::size_t> matches;
        bool find_capped = false;
        int find_index = 0;
    };
    std::optional<Preview> preview_;
    std::optional<float> scroll_to_;
    bool scroll_reset_ = false;

    // One download or save at a time, off the frame. The destination is
    // remembered for the toast and never logged.
    struct Exit {
        std::future<api::Result<std::uint64_t>> future;
        std::string dest;
        std::string verb;  // "Downloaded" or "Saved"
    };
    std::optional<Exit> exit_;

    static std::vector<std::uint8_t> read_file(const std::string& path) {
        std::ifstream in(path, std::ios::binary);
        return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                         std::istreambuf_iterator<char>());
    }

    static float cell_px(const std::string& s) { return theme::text_px(s.c_str(), theme::type::SM); }

    static Preview parse(const AppComponent& app) {
        namespace am = hanabi::artifact_models;
        Preview p;
        p.path = app.viewerImagePath;
        p.media_type = app.viewerArtifact.media_type;
        p.truncated = app.viewerTruncated;
        const std::vector<std::uint8_t> bytes = read_file(p.path);
        const std::string_view view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        const std::string file = app.viewerArtifact.file.empty() ? app.viewerImageName
                                                                 : app.viewerArtifact.file;
        p.doc = hanabi::artifact_document::from_bytes(view, p.media_type, file, p.truncated);
        p.page_heights.assign(p.doc.pages.size(), 0.0f);
        p.page_lines.resize(p.doc.pages.size());
        p.page_line_heights.resize(p.doc.pages.size());
        p.cell_heights.assign(p.doc.cells.size(), 0.0f);
        if (p.doc.kind == Kind::Csv) {
            p.table = am::table(p.doc.text);
            if (!p.table) {
                p.failure = "This file has no table in it.";
                return p;
            }
            p.numeric = am::numeric_columns(*p.table);
            p.widths.assign(p.table->header.size(), 0.0f);
            for (std::size_t c = 0; c < p.table->header.size(); ++c)
                p.widths[c] = cell_px(p.table->header[c]) + 4.0f;
            const std::size_t sample = std::min(p.table->rows.size(), am::kNumericSampleRows);
            for (std::size_t r = 0; r < sample; ++r)
                for (std::size_t c = 0; c < p.table->rows[r].size() && c < p.widths.size(); ++c)
                    p.widths[c] = std::max(p.widths[c], cell_px(p.table->rows[r][c]) + 4.0f);
            for (float& w : p.widths) w = std::clamp(w, 48.0f, 260.0f);
        } else if (p.doc.kind == Kind::Archive) {
            if (am::looks_like_zip(bytes)) {
                p.listing = am::zip_listing(bytes);
            } else if (am::looks_like_gzip(bytes)) {
                hanabi::inflate::Result r = hanabi::inflate::gunzip(bytes, am::kInflateCap);
                if (r.bytes.empty()) {
                    p.failure = "This gzip could not be unpacked.";
                    return p;
                }
                p.listing = am::tar_listing(r.bytes, "tar in gzip");
                if (p.listing) p.listing->stoppedAtInflateCap = r.stoppedAtCap;
                if (!p.listing) p.failure = "The gzip holds a single file, not an archive.";
            } else if (am::looks_like_tar(bytes)) {
                p.listing = am::tar_listing(bytes, "tar");
            }
            if (!p.listing) {
                if (p.failure.empty())
                    p.failure = p.truncated
                                    ? "Only the first part was read, and an archive's own "
                                      "index sits at its end."
                                    : "This file is not an archive this app can list.";
                return p;
            }
            p.outline = am::archive_outline(p.listing->entries);
        }
        return p;
    }

    static void close(AppComponent& app, UIContext<InputAction>& ctx) {
        app.viewerImagePath.clear();
        app.viewerImageName.clear();
        app.viewerPreviewKind.clear();
        app.viewerPreviewBytes = 0;
        app.viewerSessionId.clear();
        app.viewerArtifact = api::ArtifactRef{};
        app.viewerWebUrl.clear();
        app.viewerTruncated = false;
        app.viewerFindOpen = false;
        app.viewerFindStep = 0;
        const long long before = app.viewerFocusBefore;
        const long long opener = app.viewerOpenerEntity;
        const long long backdropEntity = app.viewerBackdropEntity;
        app.viewerFocusBefore = -1;
        app.viewerOpenerEntity = -1;
        app.viewerBackdropEntity = -1;
        const bool exists =
            before >= 0 &&
            afterhours::ui::UICollectionHolder::getEntityForID(
                static_cast<afterhours::EntityID>(before))
                .valid();
        const long long to = hanabi::native_menu::focus_to_restore(
            before, backdropEntity, static_cast<long long>(ctx.focus_id),
            static_cast<long long>(ctx.ROOT), exists, opener);
        if (to >= 0) ctx.set_focus(static_cast<afterhours::EntityID>(to));
    }

    static bool still_shown(const AppComponent& app, const std::string& path) {
        for (std::size_t i = 0; i < app.active_pane_count(); ++i) {
            const Pane& pane = app.panes[i];
            if (!pane.openSession) continue;
            for (const api::Message& m : pane.openSession->messages)
                if (m.kind == api::EventKind::Artifact && !m.artifact().hidden &&
                    (m.image_path == path || m.artifact().local_path == path))
                    return true;
                // A markdown picture in a message's text (ui/md_image.h)
                // opens here too, and stays while its message is shown.
                else if (m.kind == api::EventKind::Text && m.text.find(path) != std::string::npos)
                    return true;
        }
        return false;
    }

    // ---- small pieces ------------------------------------------------------

    static afterhours::ui::imm::ElementResult label(
        UIContext<InputAction>& ctx, Entity& parent, int id, const std::string& text, float w,
        float h, theme::Color ink, float size, const std::string& dbg,
        TextAlignment align = TextAlignment::Left,
        TextOverflow overflow = TextOverflow::Ellipsis) {
        return div(ctx, mk(parent, id),
                   ComponentConfig{}
                       .with_label(text.empty() ? std::string(" ") : text)
                       .with_size(ComponentSize{pixels(w), pixels(h)})
                       .with_transparent_bg()
                       .with_custom_text_color(ink)
                       .with_font_size(size)
                       .with_text_overflow(overflow)
                       .with_alignment(align)
                       .with_roundness(0.0f)
                       .with_render_layer(kLayer)
                       .with_debug_name(dbg));
    }

    static void spacer(UIContext<InputAction>& ctx, Entity& parent, int id, float h,
                       const char* dbg = "artifact_spacer") {
        if (h <= 0.0f) return;
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(kLayer)
                .with_debug_name(dbg));
    }

    static float wrapped_h(const std::string& text, float w, float size) {
        if (text.empty()) return 8.0f;
        const float inner = std::max(24.0f, w - 2.0f * afterhours::ui::kTextInset);
        return afterhours::ui::measure_text_wrapped(
                   text, inner, afterhours::ui::UIComponent::DEFAULT_FONT, size)
            .height;
    }

    // Lines of a page, as offsets into the document. Built when the page
    // first comes on screen and kept, because scanning 30 KB for newlines
    // every frame is the sort of cost that only shows up in a profile.
    static const std::vector<std::size_t>& lines_of(Preview& p, std::size_t page) {
        auto& lines = p.page_lines[page];
        if (!lines.empty()) return lines;
        const auto& pg = p.doc.pages[page];
        std::size_t at = pg.begin;
        while (at < pg.end) {
            lines.push_back(at);
            const std::size_t nl = p.doc.text.find('\n', at);
            at = nl == std::string::npos || nl >= pg.end ? pg.end : nl + 1;
        }
        if (lines.empty()) lines.push_back(pg.begin);
        return lines;
    }

    static std::string line_text(const Preview& p, std::size_t begin, std::size_t limit) {
        std::size_t end = p.doc.text.find('\n', begin);
        if (end == std::string::npos || end > limit) end = limit;
        std::string out = p.doc.text.substr(begin, end - begin);
        // A tab is four columns here. The renderer measures spans on their
        // own, so a real tab would land the rest of the line wherever the
        // font felt like rather than on a column.
        std::string expanded;
        expanded.reserve(out.size());
        for (char c : out) {
            if (c == '\t')
                expanded.append(4 - expanded.size() % 4, ' ');
            else
                expanded.push_back(c);
        }
        return expanded;
    }

    static bool searchable(const Preview& p) {
        return p.doc.paged() || p.doc.kind == Kind::Json || p.doc.kind == Kind::Notebook ||
               p.doc.kind == Kind::Csv;
    }

    float page_height(Preview& p, std::size_t page, float w, bool measure) {
        float& held = p.page_heights[page];
        if (held > 0.0f) return held;
        const auto& pg = p.doc.pages[page];
        if (p.doc.kind == Kind::Code) {
            held = static_cast<float>(std::max(1, pg.lines)) * kCodePitch;
            return held;
        }
        if (!measure) return static_cast<float>(std::max(1, pg.lines)) * 20.0f + 12.0f;
        if (p.doc.kind == Kind::Markdown && markdown_host::host().ready()) {
            held = markdown_host::host().height(
                       p.doc.text.substr(pg.begin, pg.end - pg.begin), w) +
                   12.0f;
            return held;
        }
        const auto& lines = lines_of(p, page);
        auto& heights = p.page_line_heights[page];
        heights.assign(lines.size(), 0.0f);
        float total = 12.0f;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const std::string text = line_text(p, lines[i], pg.end);
            heights[i] = text.empty() ? 8.0f : wrapped_h(text, w, theme::type::BODY) + 2.0f;
            total += heights[i];
        }
        held = total;
        return held;
    }

    // Where a match sits in the body's own coordinates, measuring the page
    // it lands on if nobody has yet. Pages above it keep their estimates, so
    // jumping to the end of a long report doesn't lay out the middle.
    float reveal_y(Preview& p, std::size_t match, float w) {
        if (p.doc.paged()) {
            const int page = hanabi::artifact_document::page_of(p.doc.pages, match);
            float top = kPad;
            for (int i = 0; i < page; ++i)
                top += page_height(p, static_cast<std::size_t>(i), w, false);
            const float whole = page_height(p, static_cast<std::size_t>(page), w, true);
            const auto& pg = p.doc.pages[static_cast<std::size_t>(page)];
            float within = 0.0f;
            if (p.doc.kind == Kind::Markdown && markdown_host::host().ready()) {
                std::size_t line = p.doc.text.rfind('\n', match == 0 ? 0 : match - 1);
                line = line == std::string::npos || line < pg.begin ? pg.begin : line + 1;
                if (line > pg.begin)
                    within = markdown_host::host().height(
                        p.doc.text.substr(pg.begin, line - pg.begin), w);
            } else {
                const auto& lines = lines_of(p, static_cast<std::size_t>(page));
                for (std::size_t i = 0; i < lines.size() && lines[i] <= match; ++i) {
                    if (i > 0)
                        within += p.doc.kind == Kind::Code
                                      ? kCodePitch
                                      : p.page_line_heights[static_cast<std::size_t>(page)][i - 1];
                    if (i + 1 < lines.size() && lines[i + 1] > match) break;
                }
            }
            return top + std::clamp(within, 0.0f, whole);
        }
        if (p.doc.kind == Kind::Json) {
            // A match inside a folded container unfolds its way out, or
            // find would count a row no scroll can show.
            for (int at = static_cast<int>(match); at >= 0;
                 at = p.doc.json[static_cast<std::size_t>(at)].parent) {
                p.json_folded.erase(at);
                if (p.doc.json[static_cast<std::size_t>(at)].parent < 0) break;
            }
            p.json_dirty = true;
            const auto& shown = json_rows(p);
            const auto it = std::find(shown.begin(), shown.end(), static_cast<int>(match));
            return kPad + static_cast<float>(it == shown.end() ? 0 : it - shown.begin()) * kRowH;
        }
        if (p.doc.kind == Kind::Notebook) {
            float top = kPad;
            for (std::size_t i = 0; i < match && i < p.doc.cells.size(); ++i)
                top += cell_height(p, i, w, false);
            return top;
        }
        return kPad + static_cast<float>(match) * kRowH;  // a table row
    }

    static const std::vector<int>& json_rows(Preview& p) {
        if (p.json_dirty) {
            p.json_visible = hanabi::artifact_document::visible_json(p.doc.json, p.json_folded);
            p.json_dirty = false;
        }
        return p.json_visible;
    }

    // ---- find --------------------------------------------------------------

    void update_find(AppComponent& app, Preview& p, float w) {
        if (!app.viewerFindOpen) {
            app.viewerFindStep = 0;
            return;
        }
        if (p.find_query != p.searched) {
            p.searched = p.find_query;
            p.matches.clear();
            p.find_capped = false;
            p.find_index = 0;
            const std::string& q = p.find_query;
            if (!q.empty()) {
                namespace ad = hanabi::artifact_document;
                if (p.doc.paged()) {
                    p.matches = ad::find_literal(p.doc.text, q, &p.find_capped);
                } else if (p.doc.kind == Kind::Json) {
                    for (std::size_t i = 0; i < p.doc.json.size(); ++i)
                        if (!ad::find_literal(p.doc.json[i].key + " " + p.doc.json[i].value, q)
                                 .empty())
                            p.matches.push_back(i);
                } else if (p.doc.kind == Kind::Notebook) {
                    for (std::size_t i = 0; i < p.doc.cells.size(); ++i) {
                        std::string all = p.doc.cells[i].source;
                        for (const auto& o : p.doc.cells[i].outputs) all += "\n" + o.text;
                        for (std::size_t k = 0; k < ad::find_literal(all, q).size(); ++k)
                            p.matches.push_back(i);
                    }
                } else if (p.doc.kind == Kind::Csv && p.table) {
                    for (std::size_t r = 0; r < p.table->rows.size(); ++r) {
                        std::string all;
                        for (const auto& c : p.table->rows[r]) all += c + " ";
                        if (!ad::find_literal(all, q).empty()) p.matches.push_back(r + 1);
                    }
                }
            }
            if (!p.matches.empty()) scroll_to_ = std::max(0.0f, reveal_y(p, p.matches[0], w) - 72.0f);
        }
        if (app.viewerFindStep != 0 && !p.matches.empty()) {
            const int n = static_cast<int>(p.matches.size());
            p.find_index = ((p.find_index + app.viewerFindStep) % n + n) % n;
            scroll_to_ = std::max(
                0.0f, reveal_y(p, p.matches[static_cast<std::size_t>(p.find_index)], w) - 72.0f);
        }
        app.viewerFindStep = 0;
    }

    // ---- exits -------------------------------------------------------------

    static std::string downloads_dir() {
        // HANABI_DOWNLOADS_TEST: a script must not write into the reader's
        // own Downloads to prove a download works.
        if (const char* test = std::getenv("HANABI_DOWNLOADS_TEST"); test && *test) return test;
        const char* home = std::getenv("HOME");
        return std::string(home != nullptr ? home : ".") + "/Downloads";
    }

    static api::Result<std::uint64_t> copy_file(const std::string& from, const std::string& to) {
        std::ifstream in(from, std::ios::binary);
        std::ofstream out(to, std::ios::binary | std::ios::trunc);
        if (!in || !out) return api::Result<std::uint64_t>::failure("That folder couldn't be written to.");
        char buf[32768];
        std::uint64_t written = 0;
        while (in) {
            in.read(buf, sizeof buf);
            const std::streamsize n = in.gcount();
            if (n <= 0) break;
            out.write(buf, n);
            written += static_cast<std::uint64_t>(n);
            if (!out) {
                out.close();
                std::error_code ec;
                std::filesystem::remove(to, ec);
                return api::Result<std::uint64_t>::failure("The write stopped before it finished.");
            }
        }
        return api::Result<std::uint64_t>::success(written);
    }

    void start_exit(AppComponent& app, const std::string& dest, const std::string& verb,
                    bool whole) {
        if (exit_) return;
        const std::shared_ptr<api::Client> client = app.client;
        const std::string session = app.viewerSessionId;
        const api::ArtifactRef ref = app.viewerArtifact;
        const std::string local = app.viewerImagePath;
        Exit e;
        e.dest = dest;
        e.verb = verb;
        e.future = std::async(std::launch::async, [client, session, ref, local, dest, whole] {
            // The whole artifact comes from the backend, streamed. A local
            // file with no artifact behind it, and a Save of a read that
            // arrived complete, are copies of bytes already here.
            if (whole && client && client->supports_artifacts() && !ref.id.empty() &&
                !session.empty())
                return client->download_artifact(session, ref, dest);
            return copy_file(local, dest);
        });
        exit_ = std::move(e);
    }

    void service_exit(AppComponent& app) {
        if (!exit_ || !exit_->future.valid() ||
            exit_->future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        const auto result = exit_->future.get();
        const std::string name =
            std::filesystem::path(exit_->dest).filename().string();
        if (result.ok)
            app.raise_toast(exit_->verb + " " + name, std::string(),
                            AppComponent::ToastUndo::None);
        else
            // The failure, without the name the reader chose.
            app.raise_toast(result.error.empty() ? "That didn't finish." : result.error,
                            std::string(), AppComponent::ToastUndo::None);
        exit_.reset();
    }

    void start_download(AppComponent& app, Preview& p) {
        const std::string dir = downloads_dir();
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        const std::string name = hanabi::artifact_exits::named_for(
            app.viewerArtifact.file.empty() ? app.viewerImageName : app.viewerArtifact.file,
            p.media_type);
        start_exit(app, hanabi::artifact_exits::unique_in(dir, name), "Downloaded", true);
    }

    void start_save(AppComponent& app, Preview& p) {
        const std::string name = hanabi::artifact_exits::named_for(
            app.viewerArtifact.file.empty() ? app.viewerImageName : app.viewerArtifact.file,
            p.media_type);
        std::string dest;
        // HANABI_SAVE_FILE_TEST answers the modal panel, the way
        // HANABI_PICK_DIR_TEST answers the folder picker: a script that
        // clicked Save for real would stop against a panel nothing can
        // dismiss. Everything the answer touches still runs for real.
        if (const char* test = std::getenv("HANABI_SAVE_FILE_TEST"); test && *test) {
            dest = test;
        } else if (!hanabi::links::headless()) {
            char chosen[4096] = {};
            if (!native_save_file(name.c_str(), chosen, sizeof chosen)) return;
            dest = chosen;
        }
        if (dest.empty()) return;
        // Save is the read's own bytes, unless the read stopped at the cap:
        // handing over a prefix under the file's real name would be the one
        // outcome nobody asked for, so a truncated Save streams the whole
        // artifact to the place the reader picked.
        start_exit(app, dest, "Saved", p.truncated);
    }

    // ---- the frame ---------------------------------------------------------

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (!app) return;
        service_exit(*app);
        if (app->viewerImagePath.empty()) return;
        Entity& uiRoot = ui_imm::getUIRootEntity();
        if (app->paletteOpen || app->renameOpen || app->showShortcuts || app->showBugReport ||
            app->markupOpen || app->showAuth)
            return;
        // The container owns a tabbed artifact's life. A picture with no
        // artifact behind it still closes when its message leaves.
        if (app->companionLoadedKey.empty() && !still_shown(*app, app->viewerImagePath)) {
            close(*app, ctx);
            return;
        }
        if (!preview_ || preview_->path != app->viewerImagePath ||
            preview_->truncated != app->viewerTruncated) {
            preview_ = parse(*app);
            scroll_reset_ = true;
            scroll_to_.reset();
        }
        const float sw = hanabi::viewport::width();
        const float sh = hanabi::viewport::height();
        if (!app->companionContent.valid) {
            auto backdrop = button(ctx, mk(uiRoot, kBackdropId),
                                   hanabi::surface::scrim(sw, sh, 12)
                                       .with_debug_name("artifact_viewer_backdrop"));
            app->viewerBackdropEntity = static_cast<long long>(backdrop.ent().id);
            if (backdrop) {
                close(*app, ctx);
                return;
            }
        }
        render(*app, ctx, uiRoot, sw, sh);
    }

    std::string detail_line(AppComponent& app, Preview& p) {
        namespace am = hanabi::artifact_models;
        std::string what = p.doc.what;
        if (p.doc.kind == Kind::Csv && p.table)
            what += "  \xc2\xb7  " + std::to_string(p.table->rows.size()) +
                    (p.table->rows.size() == 1 ? " row" : " rows") +
                    (p.table->truncated ? " shown" : "");
        else if (p.listing)
            what = p.listing->container + "  \xc2\xb7  " +
                   std::to_string(p.listing->entries.size()) +
                   (p.listing->entries.size() == 1 ? " entry" : " entries");
        else if (p.doc.kind == Kind::Json && !p.doc.json_root.empty())
            what += "  \xc2\xb7  " + p.doc.json_root;
        else if (p.doc.kind == Kind::Notebook)
            what += "  \xc2\xb7  " + std::to_string(p.doc.cells.size()) + " cells";
        else if (p.doc.paged() && p.doc.pages.size() > 1)
            what += "  \xc2\xb7  " + std::to_string(p.doc.pages.size()) + " pages";
        else if (p.doc.kind == Kind::Image) {
            float w = 0.0f, h = 0.0f;
            hanabi::inline_image::available(p.path);
            hanabi::inline_image::natural_size(p.path, w, h);
            if (w > 0.0f)
                what += "  \xc2\xb7  " + std::to_string(static_cast<int>(w)) + " \xc3\x97 " +
                        std::to_string(static_cast<int>(h));
        }
        const std::uint64_t size = app.viewerPreviewBytes;
        if (size > 0) what += "  \xc2\xb7  " + am::byte_label(size);
        return what + "  \xc2\xb7  Esc closes";
    }

    void render(AppComponent& app, UIContext<InputAction>& ctx, Entity& uiRoot, float sw,
                float sh) {
        Preview& p = *preview_;
        const bool hosted = app.companionContent.valid;
        const float boxW = hosted ? app.companionContent.w
                                  : std::max(360.0f, sw - kMargin * 2.0f);
        const float boxH = hosted ? app.companionContent.h
                                  : std::max(240.0f, sh - kMargin * 2.0f);
        const float x = hosted ? app.companionContent.x : (sw - boxW) * 0.5f;
        const float y = hosted ? app.companionContent.y : (sh - boxH) * 0.5f;
        const float bodyW = boxW;
        const float contentW = p.doc.kind == Kind::Code || p.doc.kind == Kind::Csv ||
                                       p.doc.kind == Kind::Archive || p.doc.kind == Kind::Json
                                   ? bodyW - 2.0f * kPad
                                   : std::min(kReadingW, bodyW - 2.0f * kPad);
        if (p.measured_width != contentW) {
            p.measured_width = contentW;
            std::fill(p.page_heights.begin(), p.page_heights.end(), 0.0f);
            std::fill(p.cell_heights.begin(), p.cell_heights.end(), 0.0f);
            for (auto& h : p.page_line_heights) h.clear();
        }
        update_find(app, p, contentW);

        auto card = div(ctx, mk(uiRoot, 8330),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(boxW), pixels(boxH)})
                            .with_absolute_position()
                            .with_translate(x, y)
                            .with_flex_direction(FlexDirection::Column)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_custom_background(theme::panel_bg())
                            .with_border(theme::hairline_on(theme::panel_bg()), pixels(1.0f))
                            .with_corner_radius(13.0f)
                            .with_render_layer(kLayer)
                            .with_debug_name("artifact_preview"));

        render_header(app, ctx, card.ent(), p, boxW);
        if (app.viewerImagePath.empty()) return;  // Close was pressed
        float used = kHeaderH;
        if (p.truncated) {
            render_banner(app, ctx, card.ent(), p, boxW);
            used += kBannerH;
        }
        if (app.viewerFindOpen && searchable(p)) {
            render_find(app, ctx, card.ent(), p, boxW);
            used += kFindH;
        }
        if (!p.doc.note.empty() || (p.table && p.table->truncated) ||
            (p.listing && (p.listing->truncated || p.listing->stoppedAtInflateCap)))
            used += kRowH;
        const float bodyH = std::max(60.0f, boxH - used);
        auto body = div(ctx, mk(card.ent(), 2),
                        preset::ScrollPanel()
                            .with_size(ComponentSize{pixels(bodyW), pixels(bodyH)})
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_transparent_bg()
                            .with_roundness(0.0f)
                            .with_render_layer(kLayer)
                            .with_debug_name("artifact_preview_scroll"));
        hanabi::apply_scroll_prefs(body.ent());
        float offset = 0.0f;
        if (body.ent().has<afterhours::ui::HasScrollView>()) {
            auto& sv = body.ent().get<afterhours::ui::HasScrollView>();
            if (scroll_reset_) {
                scroll_reset_ = false;
                sv.scroll_offset.y = 0.0f;
                hanabi::set_scroll_target_y(sv, 0.0f);
            }
            if (scroll_to_) {
                sv.scroll_offset.y = *scroll_to_;
                hanabi::set_scroll_target_y(sv, *scroll_to_);
                scroll_to_.reset();
            }
            offset = sv.scroll_offset.y;
        }
        const float winTop = offset - kBuildMargin;
        const float winBot = offset + bodyH + kBuildMargin;
        render_body(app, ctx, body.ent(), p, bodyW, contentW, bodyH, winTop, winBot);
        if (!p.doc.note.empty() || (p.table && p.table->truncated) ||
            (p.listing && (p.listing->truncated || p.listing->stoppedAtInflateCap))) {
            namespace am = hanabi::artifact_models;
            std::string footer = p.doc.note;
            if (p.table && p.table->truncated)
                footer = "Showing the first " + std::to_string(am::kTableRowCap) + " rows and " +
                         std::to_string(am::kTableColumnCap) + " columns.";
            if (p.listing && p.listing->truncated)
                footer = "Showing the first " + std::to_string(am::kEntryCap) + " entries.";
            if (p.listing && p.listing->stoppedAtInflateCap)
                footer = "Too large to unpack in full: only the first " +
                         am::byte_label(am::kInflateCap) + " is listed.";
            auto foot = div(ctx, mk(card.ent(), 3),
                            ComponentConfig{}
                                .with_size(ComponentSize{pixels(boxW), pixels(kRowH)})
                                .with_flex_direction(FlexDirection::Row)
                                .with_transparent_bg()
                                .with_roundness(0.0f)
                                .with_render_layer(kLayer)
                                .with_debug_name("artifact_preview_footer_row"));
            spacer(ctx, foot.ent(), 1, 0.0f);
            div(ctx, mk(foot.ent(), 2),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(kPad), pixels(kRowH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(kLayer)
                    .with_debug_name("artifact_footer_inset"));
            label(ctx, foot.ent(), 3, footer, boxW - 2.0f * kPad, kRowH, theme::text_faint(),
                  theme::type::SM, "artifact_preview_footer");
        }
    }

    void render_header(AppComponent& app, UIContext<InputAction>& ctx, Entity& card, Preview& p,
                       float boxW) {
        auto head = div(ctx, mk(card, 1),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(boxW), pixels(kHeaderH)})
                            .with_flex_direction(FlexDirection::Row)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_align_items(AlignItems::Center)
                            .with_custom_background(theme::header())
                            .with_roundness(0.0f)
                            .with_render_layer(kLayer)
                            .with_debug_name("artifact_preview_head"));
        // The exits a reader is offered, priced before the name is given
        // what's left. A narrow window drops the web door first, because
        // Download is the one that has to survive.
        struct Action {
            std::string text;
            const char* dbg;
            int id;
        };
        std::vector<Action> actions;
        if (searchable(p)) actions.push_back({"Find", "artifact_find_open", 1});
        if (!app.viewerWebUrl.empty() && boxW > 720.0f)
            actions.push_back({"Web app", "artifact_open_web", 2});
        actions.push_back({p.doc.kind == Kind::Image ? "Save Image As\xe2\x80\xa6"
                                                     : "Save\xe2\x80\xa6",
                           "artifact_save", 3});
        actions.push_back({"Download", "artifact_download", 4});
        if (!app.companionContent.valid) actions.push_back({"Close", "artifact_close", 5});
        float actionsW = 0.0f;
        std::vector<float> widths;
        for (const auto& a : actions) {
            // Measured in the weight the design action draws.
            const float w = theme::text_px(a.text, theme::type::DESIGN_BUTTON,
                                           afterhours::colors::FontWeight::Medium) +
                            (boxW < 470.0f ? 16.0f : 26.0f);
            widths.push_back(w);
            actionsW += w + 8.0f;
        }
        div(ctx, mk(head.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kPad), pixels(kHeaderH)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(kLayer)
                .with_debug_name("artifact_head_inset"));
        const float nameW = std::max(80.0f, boxW - kPad - actionsW - 12.0f);
        auto names = div(ctx, mk(head.ent(), 2),
                         ComponentConfig{}
                             .with_size(ComponentSize{pixels(nameW), pixels(kHeaderH)})
                             .with_flex_direction(FlexDirection::Column)
                             .with_flex_wrap(FlexWrap::NoWrap)
                             .with_justify_content(JustifyContent::Center)
                             .with_transparent_bg()
                             .with_roundness(0.0f)
                             .with_render_layer(kLayer)
                             .with_debug_name("artifact_head_names"));
        auto title = label(ctx, names.ent(), 1, app.viewerImageName, nameW, 20.0f,
                           theme::text_primary(), theme::type::SM, "artifact_preview_title");
        (void)title;
        label(ctx, names.ent(), 2, detail_line(app, p), nameW, 17.0f, theme::text_faint(),
              theme::type::CAPTION, "artifact_preview_detail");
        for (std::size_t i = 0; i < actions.size(); ++i) {
            const Action& a = actions[i];
            const bool primary = a.id == 4 && p.doc.exit_card();
            auto b = button(ctx, mk(head.ent(), 10 + a.id),
                            hanabi::design::action(widths[i],
                                                   primary ? hanabi::design::Tone::Primary
                                                           : hanabi::design::Tone::Secondary,
                                                   kLayer)
                                .with_label(a.text)
                                .with_margin(Margin{.right = pixels(8.0f)})
                                .with_cursor(afterhours::ui::CursorType::Pointer)
                                .with_debug_name(a.dbg));
            if (!b) continue;
            if (a.id == 1) {
                app.viewerFindOpen = !app.viewerFindOpen;
                app.viewerFindFocusPending = app.viewerFindOpen;
            } else if (a.id == 2) {
                hanabi::links::open(app.viewerWebUrl);
            } else if (a.id == 3) {
                start_save(app, p);
            } else if (a.id == 4) {
                start_download(app, p);
            } else {
                close(app, ctx);
                return;
            }
        }
    }

    void render_banner(AppComponent& app, UIContext<InputAction>& ctx, Entity& card, Preview& p,
                       float boxW) {
        namespace am = hanabi::artifact_models;
        auto row = div(ctx, mk(card, 4),
                       ComponentConfig{}
                           .with_size(ComponentSize{pixels(boxW), pixels(kBannerH)})
                           .with_flex_direction(FlexDirection::Row)
                           .with_flex_wrap(FlexWrap::NoWrap)
                           .with_align_items(AlignItems::Center)
                           .with_custom_background(theme::well_on(theme::panel_bg()))
                           .with_roundness(0.0f)
                           .with_render_layer(kLayer)
                           .with_debug_name("artifact_truncated"));
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kPad), pixels(kBannerH)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(kLayer)
                .with_debug_name("artifact_banner_inset"));
        std::string text = "This preview stops at 32 MB";
        if (app.viewerPreviewBytes > 0)
            text += " of " + am::byte_label(app.viewerPreviewBytes);
        text += ". Download gets the whole file";
        text += app.viewerWebUrl.empty() ? "." : ", and the web app has the rest.";
        label(ctx, row.ent(), 2, text, boxW - 2.0f * kPad - 120.0f, kBannerH,
              theme::text_secondary(), theme::type::SM, "artifact_truncated_text");
        if (!app.viewerWebUrl.empty()) {
            auto b = button(ctx, mk(row.ent(), 3),
                            hanabi::design::action(104.0f, hanabi::design::Tone::Secondary, kLayer)
                                .with_label("Open web app")
                                .with_cursor(afterhours::ui::CursorType::Pointer)
                                .with_debug_name("artifact_truncated_web"));
            if (b) hanabi::links::open(app.viewerWebUrl);
        }
        (void)p;
    }

    void render_find(AppComponent& app, UIContext<InputAction>& ctx, Entity& card, Preview& p,
                     float boxW) {
        auto row = div(ctx, mk(card, 5),
                       ComponentConfig{}
                           .with_size(ComponentSize{pixels(boxW), pixels(kFindH)})
                           .with_flex_direction(FlexDirection::Row)
                           .with_flex_wrap(FlexWrap::NoWrap)
                           .with_align_items(AlignItems::Center)
                           .with_custom_background(theme::header())
                           .with_roundness(0.0f)
                           .with_render_layer(kLayer)
                           .with_debug_name("artifact_find_bar"));
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kPad), pixels(kFindH)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(kLayer)
                .with_debug_name("artifact_find_inset"));
        auto field = hanabi::ui::edged_text_input(
            ctx, mk(row.ent(), 2), p.find_query,
            hanabi::surface::field(220.0f, kLayer, 28.0f), "artifact_find_input",
            // The input face at 12, as every boxed field takes it. Half the
            // field's height was a raw 14, which drew 10.9pt.
            theme::type::chrome_points(theme::type::INPUT_PT), "Find in this file");
        if (app.viewerFindFocusPending) {
            app.viewerFindFocusPending = false;
            ctx.set_focus(focusable_field(field.ent()), afterhours::ui::FocusSource::Grab);
        }
        if (!p.matches.empty() &&
            field.ent().has<afterhours::text_input::HasTextInputState>() &&
            field.ent().get<afterhours::text_input::HasTextInputState>().is_focused &&
            hanabi::keys::pressed(hanabi::keys::kEnter))
            app.viewerFindStep += hanabi::keys::shift_down() ? -1 : 1;
        std::string tally;
        if (!p.find_query.empty())
            tally = p.matches.empty()
                        ? std::string("no matches")
                        : std::to_string(p.find_index + 1) + " of " +
                              std::to_string(p.matches.size()) + (p.find_capped ? "+" : "");
        label(ctx, row.ent(), 3, tally, 100.0f, kFindH, theme::text_faint(), theme::type::SM,
              "artifact_find_tally");
        const auto step = [&](int id, const char* text, const char* dbg, int by) {
            auto b = button(ctx, mk(row.ent(), id),
                            hanabi::design::action(76.0f, hanabi::design::Tone::Secondary, kLayer)
                                .with_label(text)
                                .with_margin(Margin{.right = pixels(8.0f)})
                                .with_cursor(afterhours::ui::CursorType::Pointer)
                                .with_debug_name(dbg));
            if (b && !p.matches.empty()) app.viewerFindStep += by;
        };
        step(4, "Previous", "artifact_find_prev", -1);
        step(5, "Next", "artifact_find_next", 1);
        auto done = button(ctx, mk(row.ent(), 6),
                           hanabi::design::action(64.0f, hanabi::design::Tone::Secondary, kLayer)
                               .with_label("Done")
                               .with_cursor(afterhours::ui::CursorType::Pointer)
                               .with_debug_name("artifact_find_close"));
        if (done) app.viewerFindOpen = false;
    }

    // ---- bodies ------------------------------------------------------------

    void render_body(AppComponent& app, UIContext<InputAction>& ctx, Entity& body, Preview& p,
                     float bodyW, float contentW, float bodyH, float winTop, float winBot) {
        if (!p.failure.empty() && p.doc.kind != Kind::Archive) {
            spacer(ctx, body, 1, kPad);
            auto row = div(ctx, mk(body, 2),
                           ComponentConfig{}
                               .with_size(ComponentSize{pixels(bodyW), pixels(kRowH)})
                               .with_flex_direction(FlexDirection::Row)
                               .with_transparent_bg()
                               .with_roundness(0.0f)
                               .with_render_layer(kLayer)
                               .with_debug_name("artifact_failure_row"));
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(kPad), pixels(kRowH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(kLayer)
                    .with_debug_name("artifact_failure_inset"));
            label(ctx, row.ent(), 2, p.failure, bodyW - 2.0f * kPad, kRowH,
                  theme::text_primary(), theme::type::SM, "artifact_preview_failure");
            return;
        }
        switch (p.doc.kind) {
            case Kind::Image:
                if (hanabi::inline_image::available(p.path)) {
                    render_image(ctx, body, p, bodyW, bodyH);
                    return;
                }
                p.doc.what = "a picture this app couldn't decode";
                render_exit(app, ctx, body, p, bodyW);
                return;
            case Kind::Markdown:
            case Kind::Text:
            case Kind::Code:
                render_paged(app, ctx, body, p, bodyW, contentW, winTop, winBot);
                return;
            case Kind::Json: render_json(ctx, body, p, bodyW, winTop, winBot); return;
            case Kind::Notebook:
                render_notebook(app, ctx, body, p, bodyW, contentW, winTop, winBot);
                return;
            case Kind::Decision: render_decision(ctx, body, p, bodyW, contentW); return;
            case Kind::Csv: render_table(ctx, body, p, bodyW, winTop, winBot); return;
            case Kind::Archive:
                if (p.listing) {
                    render_outline(ctx, body, p, bodyW, winTop, winBot);
                    return;
                }
                render_exit(app, ctx, body, p, bodyW);
                return;
            default: render_exit(app, ctx, body, p, bodyW); return;
        }
    }

    void render_image(UIContext<InputAction>& ctx, Entity& body, Preview& p, float bodyW,
                      float bodyH) {
        float natW = 0.0f, natH = 0.0f;
        hanabi::inline_image::natural_size(p.path, natW, natH);
        if (natW <= 0.0f || natH <= 0.0f) return;
        // The full decode, fit to the panel and never upscaled. The row
        // behind it holds a downsampled texture (ui/decode_to_fit.h); this
        // is the same cache, whose retained level still covers the largest
        // box the app puts a picture in.
        const float scale = std::min({1.0f, (bodyW - 2.0f * kPad) / natW,
                                      (bodyH - 2.0f * kPad) / natH});
        const float w = natW * scale;
        const float h = natH * scale;
        spacer(ctx, body, 1, std::max(kPad, (bodyH - h) * 0.5f));
        const std::string path = p.path;
        div(ctx, mk(body, 2),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(w), pixels(h)})
                .with_margin(Margin{.left = pixels(std::max(0.0f, (bodyW - w) * 0.5f))})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(kLayer)
                .with_on_draw_fg([path, w, h](RectangleType r) {
                    hanabi::inline_image::draw(path, r.x, r.y, w, h);
                })
                .with_debug_name("artifact_viewer_image"));
    }

    bool line_has_match(Preview& p, std::size_t begin, std::size_t limit, bool* current) {
        *current = false;
        if (p.find_query.empty() || p.matches.empty()) return false;
        std::size_t end = p.doc.text.find('\n', begin);
        if (end == std::string::npos || end > limit) end = limit;
        bool any = false;
        for (std::size_t i = 0; i < p.matches.size(); ++i) {
            if (p.matches[i] >= begin && p.matches[i] <= end) {
                any = true;
                if (static_cast<int>(i) == p.find_index) *current = true;
            }
        }
        return any;
    }

    void render_paged(AppComponent& app, UIContext<InputAction>& ctx, Entity& body, Preview& p,
                      float bodyW, float contentW, float winTop, float winBot) {
        if (p.doc.text.empty()) {
            spacer(ctx, body, 1, kPad);
            label(ctx, body, 2, "    This file is empty.", bodyW, kRowH, theme::text_faint(),
                  theme::type::SM, "artifact_empty");
            return;
        }
        float top = kPad;
        spacer(ctx, body, 1, kPad);
        for (std::size_t page = 0; page < p.doc.pages.size(); ++page) {
            const float estimated = page_height(p, page, contentW, false);
            const bool visible = top + estimated >= winTop && top <= winBot;
            const float h = visible ? page_height(p, page, contentW, true) : estimated;
            if (!visible) {
                spacer(ctx, body, 100 + static_cast<int>(page), h, "artifact_page_spacer");
                top += h;
                continue;
            }
            const float left = std::max(kPad, (bodyW - contentW) * 0.5f);
            auto holder = div(ctx, mk(body, 100 + static_cast<int>(page)),
                              ComponentConfig{}
                                  .with_size(ComponentSize{pixels(contentW), pixels(h)})
                                  .with_margin(Margin{.left = pixels(left)})
                                  .with_flex_direction(FlexDirection::Column)
                                  .with_flex_wrap(FlexWrap::NoWrap)
                                  .with_transparent_bg()
                                  .with_roundness(0.0f)
                                  .with_render_layer(kLayer)
                                  .with_debug_name("artifact_page_" + std::to_string(page)));
            if (p.doc.kind == Kind::Markdown && markdown_host::host().ready()) {
                const auto& pg = p.doc.pages[page];
                markdown_host::host().draw(
                    ctx, holder.ent(), p.doc.text.substr(pg.begin, pg.end - pg.begin), contentW,
                    winTop, winBot, top, app.viewerFindOpen ? p.find_query : std::string());
            } else if (p.doc.kind == Kind::Code) {
                render_code_page(ctx, holder.ent(), p, page, contentW, top, winTop, winBot);
            } else {
                render_text_page(ctx, holder.ent(), p, page, contentW, top, winTop, winBot);
            }
            top += h;
        }
        spacer(ctx, body, 90000, kPad);
    }

    void render_text_page(UIContext<InputAction>& ctx, Entity& holder, Preview& p,
                          std::size_t page, float w, float top, float winTop, float winBot) {
        const auto& pg = p.doc.pages[page];
        const auto& lines = lines_of(p, page);
        const auto& heights = p.page_line_heights[page];
        float y = top;
        float pending = 0.0f;
        const auto flush = [&](int id) {
            if (pending > 0.0f) spacer(ctx, holder, id, pending, "artifact_line_spacer");
            pending = 0.0f;
        };
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const float h = i < heights.size() ? heights[i] : 20.0f;
            if (y + h < winTop || y > winBot) {
                pending += h;
                y += h;
                continue;
            }
            flush(50000 + static_cast<int>(i));
            const std::string text = line_text(p, lines[i], pg.end);
            bool current = false;
            const bool hit = line_has_match(p, lines[i], pg.end, &current);
            auto cfg = hanabi::ui::built_config(ComponentConfig{}
                           .with_label(text.empty() ? std::string(" ") : text)
                           .with_size(ComponentSize{pixels(w), pixels(h)})
                           .with_custom_text_color(theme::text_primary())
                           .with_font_size(theme::type::BODY)
                           .with_text_overflow(TextOverflow::Wrap)
                           .with_alignment(TextAlignment::Left)
                           .with_roundness(0.0f)
                           .with_render_layer(kLayer)
                           .with_debug_name(hit ? "artifact_text_match" : "artifact_text_line"));
            if (hit)
                cfg.with_custom_background(
                    theme::over(theme::find_match(), theme::panel_bg()));
            else
                cfg.with_transparent_bg();
            div(ctx, mk(holder, 1 + static_cast<int>(i)), cfg);
            y += h;
        }
        flush(59999);
        spacer(ctx, holder, 60000, 12.0f);
    }

    static theme::Color syntax_color(hanabi::syntax::Tok t) {
        switch (t) {
            case hanabi::syntax::Tok::Keyword: return theme::syntax_keyword();
            case hanabi::syntax::Tok::Type: return theme::syntax_type();
            case hanabi::syntax::Tok::String: return theme::syntax_string();
            case hanabi::syntax::Tok::Comment: return theme::syntax_comment();
            case hanabi::syntax::Tok::Number: return theme::syntax_number();
            case hanabi::syntax::Tok::Property: return theme::syntax_property();
            case hanabi::syntax::Tok::Punct: return theme::syntax_punct();
            case hanabi::syntax::Tok::Plain: break;
        }
        return theme::syntax_plain();
    }

    // One code line, highlighted by the transcript's own scanner. The state
    // is the caller's, because a block comment carries across lines.
    static void code_line(UIContext<InputAction>& ctx, Entity& parent, int id,
                          const std::string& text, const std::string& gutter, float w,
                          hanabi::syntax::Lang lang, hanabi::syntax::State& state, bool hit,
                          const std::string& dbg) {
        const float gutterW = gutter.empty() ? 0.0f : 52.0f;
        auto row = div(ctx, mk(parent, id),
                       ComponentConfig{}
                           .with_size(ComponentSize{pixels(w), pixels(kCodePitch)})
                           .with_flex_direction(FlexDirection::Row)
                           .with_flex_wrap(FlexWrap::NoWrap)
                           .with_custom_background(hit ? theme::over(theme::find_match(),
                                                                     theme::code_bg())
                                                       : theme::code_bg())
                           .with_roundness(0.0f)
                           .with_render_layer(kLayer)
                           .with_debug_name(dbg));
        if (!gutter.empty()) {
            auto g = label(ctx, row.ent(), 1, gutter, gutterW - 10.0f, kCodePitch,
                           theme::text_faint(), theme::type::CAPTION, "artifact_code_gutter",
                           TextAlignment::Right);
            (void)g;
            div(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(10.0f), pixels(kCodePitch)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(kLayer)
                    .with_debug_name("artifact_code_gap"));
        }
        const std::string shown = text.empty() ? " " : text;
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                       .with_label(shown)
                       .with_size(ComponentSize{pixels(std::max(40.0f, w - gutterW)),
                                                pixels(kCodePitch)})
                       .with_transparent_bg()
                       .with_custom_text_color(theme::syntax_plain())
                       .with_font("mono", theme::type::code_chrome_points(theme::type::CODE_PT))
                       .with_text_overflow(TextOverflow::Ellipsis)
                       .with_alignment(TextAlignment::Left)
                       .with_roundness(0.0f)
                       .with_render_layer(kLayer)
                       .with_debug_name("artifact_code_text"));
        const std::vector<hanabi::syntax::Run> runs =
            text.empty() ? std::vector<hanabi::syntax::Run>{}
                         : hanabi::syntax::scan(lang, text, state);
        if (!runs.empty()) {
            std::vector<afterhours::ui::TextSpan> spans;
            std::size_t at = 0;
            for (const auto& r : runs) {
                if (r.off >= text.size() || r.len == 0) continue;
                if (r.off > at)
                    spans.push_back({text.substr(at, r.off - at), theme::syntax_plain()});
                const std::size_t len = std::min(r.len, text.size() - r.off);
                spans.push_back({text.substr(r.off, len), syntax_color(r.tok)});
                at = r.off + len;
            }
            if (at < text.size()) spans.push_back({text.substr(at), theme::syntax_plain()});
            cfg.with_styled_label(spans);
        }
        div(ctx, mk(row.ent(), 3), cfg);
    }

    void render_code_page(UIContext<InputAction>& ctx, Entity& holder, Preview& p,
                          std::size_t page, float w, float top, float winTop, float winBot) {
        const auto& pg = p.doc.pages[page];
        const auto& lines = lines_of(p, page);
        const hanabi::syntax::Lang lang = hanabi::syntax::lang_from_tag(p.doc.language_tag);
        hanabi::syntax::State state;
        float y = top;
        float pending = 0.0f;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const std::string text = line_text(p, lines[i], pg.end);
            if (y + kCodePitch < winTop || y > winBot) {
                // The scanner still walks a hidden line: a block comment
                // that opened above the viewport colours what's in it.
                if (!text.empty()) (void)hanabi::syntax::scan(lang, text, state);
                pending += kCodePitch;
                y += kCodePitch;
                continue;
            }
            if (pending > 0.0f) {
                spacer(ctx, holder, 50000 + static_cast<int>(i), pending,
                       "artifact_line_spacer");
                pending = 0.0f;
            }
            bool current = false;
            const bool hit = line_has_match(p, lines[i], pg.end, &current);
            code_line(ctx, holder, 1 + static_cast<int>(i), text,
                      std::to_string(pg.first_line + static_cast<int>(i)), w, lang, state, hit,
                      hit ? "artifact_code_match" : "artifact_code_line");
            y += kCodePitch;
        }
        if (pending > 0.0f) spacer(ctx, holder, 59999, pending, "artifact_line_spacer");
    }

    void render_json(UIContext<InputAction>& ctx, Entity& body, Preview& p, float bodyW,
                     float winTop, float winBot) {
        const std::vector<int> shown = json_rows(p);
        spacer(ctx, body, 1, kPad);
        float top = kPad;
        float pending = 0.0f;
        const std::set<std::size_t> hits(p.matches.begin(), p.matches.end());
        for (std::size_t i = 0; i < shown.size(); ++i) {
            if (top + kRowH < winTop || top > winBot) {
                pending += kRowH;
                top += kRowH;
                continue;
            }
            if (pending > 0.0f) {
                spacer(ctx, body, 50000 + static_cast<int>(i), pending, "artifact_row_spacer");
                pending = 0.0f;
            }
            const int index = shown[i];
            const auto& r = p.doc.json[static_cast<std::size_t>(index)];
            const bool folded = p.json_folded.count(index) > 0;
            const bool hit = !p.find_query.empty() && hits.count(static_cast<std::size_t>(index));
            const float indent = kPad + static_cast<float>(r.depth) * 18.0f;
            auto row = div(ctx, mk(body, 100 + index),
                           ComponentConfig{}
                               .with_size(ComponentSize{pixels(bodyW), pixels(kRowH)})
                               .with_flex_direction(FlexDirection::Row)
                               .with_flex_wrap(FlexWrap::NoWrap)
                               .with_align_items(AlignItems::Center)
                               .with_custom_background(
                                   hit ? theme::over(theme::find_match(), theme::panel_bg())
                                       : theme::panel_bg())
                               .with_custom_hover_bg(r.container
                                                         ? theme::hover_over(theme::panel_bg())
                                                         : theme::panel_bg())
                               .with_cursor(r.container ? afterhours::ui::CursorType::Pointer
                                                        : afterhours::ui::CursorType::Default)
                               .with_roundness(0.0f)
                               .with_render_layer(kLayer)
                               .with_debug_name((r.container ? (folded ? "json_folded_"
                                                                       : "json_container_")
                                                             : "json_row_") +
                                                std::to_string(index)));
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(indent + 16.0f), pixels(kRowH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(kLayer)
                    .with_on_draw_fg([container = r.container, folded, indent](RectangleType rect) {
                        if (!container) return;
                        RectangleType slot{rect.x + indent, rect.y, 16.0f, rect.height};
                        hanabi::glyph::chevron(slot, folded, theme::text_faint(), 3.2f);
                    })
                    .with_debug_name("json_chevron"));
            const float keyW = std::min(320.0f, std::max(90.0f, theme::text_px(r.key, theme::type::SM) + 18.0f));
            label(ctx, row.ent(), 2, r.key, keyW, kRowH, theme::syntax_property(),
                  theme::type::SM, "json_key");
            label(ctx, row.ent(), 3, r.value,
                  std::max(60.0f, bodyW - indent - 16.0f - keyW - kPad), kRowH,
                  r.container ? theme::text_faint()
                              : r.string_value ? theme::syntax_string() : theme::syntax_number(),
                  theme::type::SM, "json_value");
            if (r.container) {
                row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
                if (row.ent().get<afterhours::ui::HasClickListener>().down) {
                    if (folded)
                        p.json_folded.erase(index);
                    else
                        p.json_folded.insert(index);
                    p.json_dirty = true;
                }
            }
            top += kRowH;
        }
        if (pending > 0.0f) spacer(ctx, body, 59999, pending, "artifact_row_spacer");
        spacer(ctx, body, 60000, kPad);
    }

    static int count_lines(const std::string& s) {
        if (s.empty()) return 0;
        return 1 + static_cast<int>(std::count(s.begin(), s.end(), '\n')) -
               (s.back() == '\n' ? 1 : 0);
    }

    float cell_height(Preview& p, std::size_t i, float w, bool measure) {
        float& held = p.cell_heights[i];
        if (held > 0.0f) return held;
        const auto& cell = p.doc.cells[i];
        float h = 30.0f;  // the cell's own bar
        if (cell.type == "markdown") {
            if (!measure) return h + static_cast<float>(std::max(1, count_lines(cell.source))) * 20.0f + 24.0f;
            h += markdown_host::host().ready()
                     ? markdown_host::host().height(cell.source, w - 24.0f)
                     : static_cast<float>(count_lines(cell.source)) * 20.0f;
        } else {
            h += static_cast<float>(std::max(1, count_lines(cell.source))) * kCodePitch;
        }
        for (const auto& o : cell.outputs)
            h += o.text.empty() ? kRowH
                                : 8.0f + static_cast<float>(std::max(1, count_lines(o.text))) *
                                             kCodePitch;
        held = h + 24.0f;
        return held;
    }

    void render_notebook(AppComponent& app, UIContext<InputAction>& ctx, Entity& body, Preview& p,
                         float bodyW, float contentW, float winTop, float winBot) {
        float top = kPad;
        spacer(ctx, body, 1, kPad);
        const float left = std::max(kPad, (bodyW - contentW) * 0.5f);
        for (std::size_t i = 0; i < p.doc.cells.size(); ++i) {
            const float estimated = cell_height(p, i, contentW, false);
            const bool visible = top + estimated >= winTop && top <= winBot;
            const float h = visible ? cell_height(p, i, contentW, true) : estimated;
            if (!visible) {
                spacer(ctx, body, 100 + static_cast<int>(i), h, "artifact_cell_spacer");
                top += h;
                continue;
            }
            const auto& cell = p.doc.cells[i];
            auto holder = div(ctx, mk(body, 100 + static_cast<int>(i)),
                              ComponentConfig{}
                                  .with_size(ComponentSize{pixels(contentW), pixels(std::max(40.0f, h - 12.0f))})
                                  .with_margin(Margin{.left = pixels(left), .bottom = pixels(12.0f)})
                                  .with_flex_direction(FlexDirection::Column)
                                  .with_flex_wrap(FlexWrap::NoWrap)
                                  .with_custom_background(theme::chrome::raised())
                                  .with_border(theme::hairline_on(theme::chrome::raised()),
                                               pixels(1.0f))
                                  .with_corner_radius(8.0f)
                                  .with_render_layer(kLayer)
                                  .with_debug_name("notebook_cell_" + std::to_string(i)));
            const std::string bar =
                cell.type == "code"
                    ? "In [" + (cell.execution_count ? std::to_string(*cell.execution_count)
                                                     : std::string(" ")) +
                          "]  \xc2\xb7  " + p.doc.language
                    : cell.type;
            label(ctx, holder.ent(), 1, "   " + bar, contentW, 30.0f, theme::text_faint(),
                  theme::type::CAPTION, "notebook_cell_bar");
            int id = 10;
            if (cell.type == "markdown" && markdown_host::host().ready()) {
                auto inner = div(ctx, mk(holder.ent(), 2),
                                 ComponentConfig{}
                                     .with_size(ComponentSize{pixels(contentW - 24.0f),
                                                              pixels(std::max(20.0f, h - 54.0f))})
                                     .with_margin(Margin{.left = pixels(12.0f)})
                                     .with_flex_direction(FlexDirection::Column)
                                     .with_flex_wrap(FlexWrap::NoWrap)
                                     .with_transparent_bg()
                                     .with_roundness(0.0f)
                                     .with_render_layer(kLayer)
                                     .with_debug_name("notebook_markdown"));
                markdown_host::host().draw(ctx, inner.ent(), cell.source, contentW - 24.0f, -1.0f,
                                           -1.0f, 0.0f,
                                           app.viewerFindOpen ? p.find_query : std::string());
            } else {
                hanabi::syntax::State state;
                const hanabi::syntax::Lang lang =
                    hanabi::syntax::lang_from_tag(p.doc.language_tag);
                std::size_t at = 0;
                while (at <= cell.source.size()) {
                    std::size_t end = cell.source.find('\n', at);
                    if (end == std::string::npos) end = cell.source.size();
                    code_line(ctx, holder.ent(), id++, cell.source.substr(at, end - at), "",
                              contentW, lang, state, false, "notebook_code_line");
                    if (end == cell.source.size()) break;
                    at = end + 1;
                    if (at == cell.source.size()) break;
                }
            }
            for (const auto& output : cell.outputs) {
                if (output.text.empty()) {
                    label(ctx, holder.ent(), id++, "   " + output.kind, contentW, kRowH,
                          theme::text_faint(), theme::type::CAPTION, "notebook_output_named");
                    continue;
                }
                spacer(ctx, holder.ent(), id++, 8.0f, "notebook_output_gap");
                std::size_t at = 0;
                while (at <= output.text.size()) {
                    std::size_t end = output.text.find('\n', at);
                    if (end == std::string::npos) end = output.text.size();
                    auto cfg = hanabi::ui::built_config(ComponentConfig{}
                                   .with_label("   " + output.text.substr(at, end - at))
                                   .with_size(ComponentSize{pixels(contentW), pixels(kCodePitch)})
                                   .with_transparent_bg()
                                   .with_custom_text_color(output.kind == "error"
                                                               ? theme::destructive()
                                                               : theme::text_secondary())
                                   .with_font("mono", theme::type::code_chrome_points(theme::type::CODE_PT))
                                   .with_text_overflow(TextOverflow::Ellipsis)
                                   .with_alignment(TextAlignment::Left)
                                   .with_roundness(0.0f)
                                   .with_render_layer(kLayer)
                                   .with_debug_name("notebook_output"));
                    div(ctx, mk(holder.ent(), id++), cfg);
                    if (end == output.text.size()) break;
                    at = end + 1;
                    if (at == output.text.size()) break;
                }
            }
            top += h;
        }
        spacer(ctx, body, 90000, kPad);
    }

    void render_decision(UIContext<InputAction>& ctx, Entity& body, Preview& p, float bodyW,
                         float contentW) {
        const auto& d = *p.doc.decision;
        const float left = std::max(kPad, (bodyW - contentW) * 0.5f);
        spacer(ctx, body, 1, 24.0f);
        auto card = div(ctx, mk(body, 2),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(contentW), children()})
                            .with_margin(Margin{.left = pixels(left)})
                            .with_flex_direction(FlexDirection::Column)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_custom_background(theme::chrome::raised())
                            .with_border(theme::hairline_on(theme::chrome::raised()), pixels(1.0f))
                            .with_corner_radius(13.0f)
                            .with_render_layer(kLayer)
                            .with_debug_name("decision_card"));
        const float inner = contentW - 40.0f;
        int id = 1;
        const auto block = [&](const std::string& text, float size, theme::Color ink,
                               const char* dbg, float gap = 10.0f) {
            if (text.empty()) return;
            spacer(ctx, card.ent(), id++, gap, "decision_gap");
            auto row = div(ctx, mk(card.ent(), id++),
                           ComponentConfig{}
                               .with_size(ComponentSize{pixels(contentW),
                                                        pixels(wrapped_h(text, inner, size) + 4.0f)})
                               .with_flex_direction(FlexDirection::Row)
                               .with_transparent_bg()
                               .with_roundness(0.0f)
                               .with_render_layer(kLayer)
                               .with_debug_name("decision_row"));
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(20.0f), pixels(10.0f)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(kLayer)
                    .with_debug_name("decision_inset"));
            label(ctx, row.ent(), 2, text, inner, wrapped_h(text, inner, size) + 4.0f, ink, size,
                  dbg, TextAlignment::Left, TextOverflow::Wrap);
        };
        block(d.status.empty() ? "Decision" : "Decision  \xc2\xb7  " + d.status,
              theme::type::CAPTION, theme::text_faint(), "decision_status", 18.0f);
        block(d.title, theme::type::HEADING, theme::text_primary(), "decision_title", 6.0f);
        block(d.question, theme::type::BODY, theme::text_primary(), "decision_question");
        if (!d.recommendation.empty())
            block("Recommendation: " + d.recommendation, theme::type::BODY, theme::accent(),
                  "decision_recommendation");
        block(d.rationale, theme::type::BODY, theme::text_secondary(), "decision_rationale");
        for (const auto& option : d.options) {
            block(std::string(option.recommended ? "\xe2\x9c\x93  " : "     ") + option.label,
                  theme::type::BODY,
                  option.recommended ? theme::text_primary() : theme::text_secondary(),
                  option.recommended ? "decision_option_recommended" : "decision_option",
                  14.0f);
            if (!option.detail.empty())
                block("     " + option.detail, theme::type::SM, theme::text_faint(),
                      "decision_option_detail", 2.0f);
        }
        spacer(ctx, card.ent(), id++, 20.0f, "decision_gap");
    }

    // A file this app doesn't draw still gets a real ending: what it is, how
    // large, what its first kilobyte looks like, and the exits in the header
    // above it. HTML in particular isn't faked -- a native renderer for
    // agent-authored pages is a product, not a week of work, and the web
    // app already has one.
    void render_exit(AppComponent& app, UIContext<InputAction>& ctx, Entity& body, Preview& p,
                     float bodyW) {
        namespace am = hanabi::artifact_models;
        spacer(ctx, body, 1, 28.0f);
        const float w = std::min(680.0f, bodyW - 2.0f * kPad);
        const float left = std::max(kPad, (bodyW - w) * 0.5f);
        auto card = div(ctx, mk(body, 2),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(w), children()})
                            .with_margin(Margin{.left = pixels(left)})
                            .with_flex_direction(FlexDirection::Column)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_custom_background(theme::chrome::raised())
                            .with_border(theme::hairline_on(theme::chrome::raised()), pixels(1.0f))
                            .with_corner_radius(13.0f)
                            .with_render_layer(kLayer)
                            .with_debug_name("artifact_exit_card"));
        int id = 1;
        const auto line = [&](const std::string& text, float size, theme::Color ink,
                              const char* dbg, float gap) {
            spacer(ctx, card.ent(), id++, gap, "artifact_exit_gap");
            auto row = div(ctx, mk(card.ent(), id++),
                           ComponentConfig{}
                               .with_size(ComponentSize{pixels(w),
                                                        pixels(wrapped_h(text, w - 40.0f, size) + 4.0f)})
                               .with_flex_direction(FlexDirection::Row)
                               .with_transparent_bg()
                               .with_roundness(0.0f)
                               .with_render_layer(kLayer)
                               .with_debug_name("artifact_exit_row"));
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(20.0f), pixels(10.0f)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(kLayer)
                    .with_debug_name("artifact_exit_inset"));
            label(ctx, row.ent(), 2, text, w - 40.0f, wrapped_h(text, w - 40.0f, size) + 4.0f, ink,
                  size, dbg, TextAlignment::Left, TextOverflow::Wrap);
        };
        line(app.viewerImageName, theme::type::HEADING, theme::text_primary(),
             "artifact_exit_name", 18.0f);
        std::string facts = p.doc.what;
        if (!p.media_type.empty()) facts += "  \xc2\xb7  " + p.media_type;
        if (app.viewerPreviewBytes > 0) facts += "  \xc2\xb7  " + am::byte_label(app.viewerPreviewBytes);
        line(facts, theme::type::SM, theme::text_secondary(), "artifact_exit_facts", 6.0f);
        const std::string why =
            !p.failure.empty() ? p.failure
            : p.doc.kind == Kind::Web
                ? "This app has no web view yet, so it won't draw a copy of the page. Open it "
                  "in the web app, or download it and use a browser."
            : p.doc.kind == Kind::Pdf
                ? "This app has no PDF reader yet. Download it, or open it in the web app."
            : p.doc.kind == Kind::Video
                ? "This app has no video player yet. Download it, or open it in the web app."
            : p.doc.kind == Kind::Audio
                ? "This clip can't be played here. Download it, or open it in the web app."
                : "There's no preview for this kind of file. Download it, save it somewhere, "
                  "or open it in the web app.";
        line(why, theme::type::BODY, theme::text_primary(), "artifact_exit_why", 12.0f);
        if (!p.doc.hex.empty()) {
            line("The first kilobyte", theme::type::CAPTION, theme::text_faint(),
                 "artifact_hex_title", 18.0f);
            spacer(ctx, card.ent(), id++, 6.0f, "artifact_exit_gap");
            for (const auto& hex : p.doc.hex) {
                div(ctx, mk(card.ent(), id++),
                    ComponentConfig{}
                        .with_label("   " + hex)
                        .with_size(ComponentSize{pixels(w), pixels(16.0f)})
                        .with_custom_background(theme::code_bg())
                        .with_custom_text_color(theme::syntax_plain())
                        .with_font("mono", theme::type::code_chrome_points(theme::type::CAPTION_PT))
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_alignment(TextAlignment::Left)
                        .with_roundness(0.0f)
                        .with_render_layer(kLayer)
                        .with_debug_name("artifact_hex_line"));
            }
        }
        spacer(ctx, card.ent(), id++, 20.0f, "artifact_exit_gap");
    }

    void render_table(UIContext<InputAction>& ctx, Entity& body, Preview& p, float bodyW,
                      float winTop, float winBot) {
        const auto& t = *p.table;
        float rowW = kPad;
        for (float w : p.widths) rowW += w + 8.0f;
        rowW = std::max(rowW, bodyW);
        const std::set<std::size_t> hits(p.matches.begin(), p.matches.end());
        const auto line = [&](int id, const std::vector<std::string>& cells, bool header,
                              bool hit) {
            auto row = div(ctx, mk(body, id),
                           ComponentConfig{}
                               .with_size(ComponentSize{pixels(rowW), pixels(kRowH)})
                               .with_flex_direction(FlexDirection::Row)
                               .with_flex_wrap(FlexWrap::NoWrap)
                               .with_align_items(AlignItems::Center)
                               .with_custom_background(
                                   hit ? theme::over(theme::find_match(), theme::panel_bg())
                                   : header ? theme::chrome::raised()
                                            : theme::panel_bg())
                               .with_roundness(0.0f)
                               .with_render_layer(kLayer)
                               .with_debug_name(header ? "csv_header" : "csv_row"));
            div(ctx, mk(row.ent(), 1000),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(kPad), pixels(kRowH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(kLayer)
                    .with_debug_name("csv_inset"));
            for (std::size_t c = 0; c < p.widths.size(); ++c) {
                const std::string cell = c < cells.size() ? cells[c] : std::string();
                const bool numeric = p.numeric.count(c) > 0;
                div(ctx, mk(row.ent(), static_cast<int>(c) + 1),
                    ComponentConfig{}
                        .with_label(cell.empty() ? std::string(" ") : cell)
                        .with_size(ComponentSize{pixels(p.widths[c]), pixels(kRowH)})
                        .with_margin(Margin{.right = pixels(8.0f)})
                        .with_transparent_bg()
                        .with_custom_text_color(header ? theme::text_primary()
                                                       : theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_alignment(numeric ? TextAlignment::Right : TextAlignment::Left)
                        .with_roundness(0.0f)
                        .with_render_layer(kLayer)
                        .with_debug_name(std::string(header ? "csv_head_" : "csv_cell_") +
                                         (numeric ? "num_" : "text_") + std::to_string(c)));
            }
        };
        spacer(ctx, body, 1, kPad);
        float top = kPad;
        line(2, t.header, true, false);
        top += kRowH;
        float pending = 0.0f;
        for (std::size_t r = 0; r < t.rows.size(); ++r) {
            if (top + kRowH < winTop || top > winBot) {
                pending += kRowH;
                top += kRowH;
                continue;
            }
            if (pending > 0.0f) {
                spacer(ctx, body, 50000 + static_cast<int>(r), pending, "artifact_row_spacer");
                pending = 0.0f;
            }
            line(100 + static_cast<int>(r), t.rows[r], false,
                 !p.find_query.empty() && hits.count(r + 1) > 0);
            top += kRowH;
        }
        if (pending > 0.0f) spacer(ctx, body, 59999, pending, "artifact_row_spacer");
    }

    static constexpr float kSizeColW = 90.0f;
    static constexpr float kIndentPx = 16.0f;

    void render_outline(UIContext<InputAction>& ctx, Entity& body, Preview& p, float bodyW,
                        float winTop, float winBot) {
        namespace am = hanabi::artifact_models;
        const float availW = bodyW - 2.0f * kPad;
        const float nameW = std::max(120.0f, availW - kSizeColW - 8.0f);
        spacer(ctx, body, 1, kPad);
        float top = kPad;
        const auto header = div(ctx, mk(body, 2),
                                ComponentConfig{}
                                    .with_size(ComponentSize{pixels(bodyW), pixels(kRowH)})
                                    .with_flex_direction(FlexDirection::Row)
                                    .with_flex_wrap(FlexWrap::NoWrap)
                                    .with_align_items(AlignItems::Center)
                                    .with_margin(Margin{.left = pixels(kPad)})
                                    .with_transparent_bg()
                                    .with_roundness(0.0f)
                                    .with_render_layer(kLayer)
                                    .with_debug_name("archive_header"));
        label(ctx, header.ent(), 1, std::string(am::kArchiveNameTitle), nameW, kRowH,
              theme::text_primary(), theme::type::SM, "archive_name_title");
        label(ctx, header.ent(), 2, std::string(am::kArchiveSizeTitle), kSizeColW, kRowH,
              theme::text_primary(), theme::type::SM, "archive_size_title",
              TextAlignment::Right);
        top += kRowH;
        const std::vector<std::size_t> shown = am::visible_outline(p.outline, p.collapsed);
        float pending = 0.0f;
        for (std::size_t at = 0; at < shown.size(); ++at) {
            const std::size_t index = shown[at];
            if (top + kRowH < winTop || top > winBot) {
                pending += kRowH;
                top += kRowH;
                continue;
            }
            if (pending > 0.0f) {
                spacer(ctx, body, 50000 + static_cast<int>(at), pending, "artifact_row_spacer");
                pending = 0.0f;
            }
            const am::OutlineRow& row = p.outline[index];
            const bool folder = row.entry.isDirectory;
            const bool folded = folder && p.collapsed.count(index) > 0;
            auto line = div(ctx, mk(body, 100 + static_cast<int>(index)),
                            ComponentConfig{}
                                .with_size(ComponentSize{pixels(nameW + kSizeColW + 8.0f),
                                                         pixels(kRowH)})
                                .with_margin(Margin{.left = pixels(kPad)})
                                .with_flex_direction(FlexDirection::Row)
                                .with_flex_wrap(FlexWrap::NoWrap)
                                .with_align_items(AlignItems::Center)
                                .with_transparent_bg()
                                .with_custom_hover_bg(folder ? theme::hover_over(theme::panel_bg())
                                                             : theme::panel_bg())
                                .with_cursor(folder ? afterhours::ui::CursorType::Pointer
                                                    : afterhours::ui::CursorType::Default)
                                .with_roundness(0.0f)
                                .with_render_layer(kLayer)
                                .with_debug_name((folder ? (folded ? "archive_folder_folded_"
                                                                   : "archive_folder_")
                                                         : "archive_file_") +
                                                 std::to_string(index)));
            const float indent = kIndentPx * static_cast<float>(row.depth);
            div(ctx, mk(line.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(indent + 14.0f), pixels(kRowH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(kLayer)
                    .with_on_draw_fg([folder, folded, indent](RectangleType r) {
                        if (!folder) return;
                        RectangleType slot{r.x + indent, r.y, 14.0f, r.height};
                        hanabi::glyph::chevron(slot, folded, theme::text_faint(), 3.2f);
                    })
                    .with_debug_name("archive_chevron"));
            label(ctx, line.ent(), 2, row.name, std::max(40.0f, nameW - indent - 14.0f), kRowH,
                  folder ? theme::text_primary() : theme::text_secondary(), theme::type::SM,
                  "archive_name");
            label(ctx, line.ent(), 3, am::archive_size_cell(row.entry), kSizeColW, kRowH,
                  theme::text_faint(), theme::type::SM, "archive_size", TextAlignment::Right);
            if (folder) {
                line.ent().addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
                if (line.ent().get<afterhours::ui::HasClickListener>().down) {
                    if (folded)
                        p.collapsed.erase(index);
                    else
                        p.collapsed.insert(index);
                }
            }
            top += kRowH;
        }
        if (pending > 0.0f) spacer(ctx, body, 59999, pending, "artifact_row_spacer");
    }
};

}  // namespace ecs
