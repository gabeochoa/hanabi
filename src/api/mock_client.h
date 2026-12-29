#pragma once
#include "element_table.h"
#include "element_kinds.h"
#include "create_title.h"
#include "mock_faults.h"
#include "mock_journal.h"
#include "message_fixture.h"
#include "mock_scale.h"
#include "drafts_wire.h"

// Deterministic, offline sample data source. This is the default backend so
// the app is fully functional with no configuration and no network.
//
// The seed is a PORT of the reference client's own catalog fixture, row for
// row: the same twenty conversations, the same words, in the same activity
// order, so a side-by-side comparison of the two apps measures design and not
// wording. Anything that reads as a difference between the two lists is a
// real difference.
//
// Every row is folderless, unstarred and unarchived, because the reference
// list is one flat activity-ordered column with no grouping. The states are
// chosen so the smart views land on the reference's own counts:
// Blocked 6 (the tag), Review 3 (state==Ready), Home 9 (their sum).
//
// Timestamps are now-based (time(nullptr) - N) so the ages the rows show are
// the same on every run.
// The screenshot baseline suite (docs/screenshots/baselines/) depends on this:
// datum and display are measured from the same moving now, so every rendered
// age ("3h") is constant — reseeding with absolute epochs rots every
// time-showing baseline within a day.
// Nothing here names or encodes any real service, product, or company.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <optional>
#include <atomic>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "client.h"
#include "../core/model_menu.h"
#include "compaction.h"
#include "inbox_state_wire.h"
#include "wire_clock.h"
#include "element_rows.h"
#include "elicitation.h"

namespace api {

// THE MOCK'S CLOCK, in one place and overridable.
//
// Every timestamp the mock hands out is `now - N` so that the ages the rows
// show are the same on every run — a fixture seeded with absolute epochs rots
// every time-showing screenshot baseline within a day. That is right for a
// capture and wrong for a DIFF: a message twelve hours old lands on a
// different calendar day depending on what time of night the run happened,
// so the transcript's date dividers change, and so does the widget count that
// scripts/soak.sh's diffable report is built on.
//
// Caught by the report itself. Two long-soak runs a minute apart, the same
// binary, the same arms:
//
//     < open widget.date_divider 2        < churn widget.date_divider 2
//     > open widget.date_divider 1        > churn widget.date_divider 1
//
// which is a four-line diff saying nothing about the app.
//
// HANABI_MOCK_NOW=<unix epoch> pins it. UNSET BY DEFAULT, so every capture,
// every screenshot baseline and every ordinary run behave exactly as before;
// the soak scripts set it because they want two runs to be comparable, which
// is a different thing from wanting them to look right.
inline int64_t mock_now() {
    static const int64_t pinned = [] {
        const char* v = std::getenv("HANABI_MOCK_NOW");
        if (v == nullptr || *v == '\0') return static_cast<int64_t>(0);
        const long long parsed = std::atoll(v);
        return parsed > 0 ? static_cast<int64_t>(parsed) : static_cast<int64_t>(0);
    }();
    return pinned != 0 ? pinned : static_cast<int64_t>(std::time(nullptr));
}

class MockClient : public Client {
  public:
    std::string backend_label() const override { return "mock"; }

    // Attach-only fields, stripped from every catalog row.
    //
    // A `SessionSummary` is the shape of BOTH a list row and the summary the
    // attach hands back, and the mock stores one struct per session -- so a
    // field only the attach can carry would otherwise ride the list too, and
    // the fixture would prove a thing the real client can never do. The wire
    // is the authority here: `channel_replies_paused` is a `WireState` key
    // with no `WireSessionSummary` equivalent, so the catalog cannot know it,
    // and a mock that leaks it lets an untested code path look tested.
    //
    // `frozen` and `archived_at_unix_ms` are NOT stripped: those really are
    // summary-row keys.
    static SessionSummary catalog_row(SessionSummary s) {
        s.replies_paused = false;
        // The live `list` row carries no creation time; neither does this
        // one, so the app learns it the way it must against a server --
        // through session_created_at, below.
        s.created_at = 0;
        apply_seeded_row_clocks(s);
        // bz6 exists to be a STALE row beside a fresher attach: its freeze is
        // deliberately withheld from the catalog so the only way the UI can
        // learn it is the attach, which is the propagation path under test.
        if (s.id == "bz6") {
            s.frozen = false;
            s.frozen_by.clear();
            s.frozen_reason.clear();
        }
        return s;
    }

    // The server-side pin and archive writes, recorded for scripts;
    // HANABI_MOCK_OVERLAY_FAIL=pin|archive refuses that one.
    bool supports_overlay_writes() const override { return true; }
    static std::vector<std::string>& overlay_writes() {
        static std::vector<std::string> v;
        return v;
    }
    static std::mutex& overlay_mu() {
        static std::mutex m;
        return m;
    }
    Result<bool> set_pinned(const std::string& session_id, bool pinned) override {
        const char* f = std::getenv("HANABI_MOCK_OVERLAY_FAIL");
        if (f != nullptr && std::string(f) == "pin")
            return Result<bool>::failure("the web app answered 500");
        std::lock_guard<std::mutex> lk(overlay_mu());
        MockFolders& m = seeded_web_store();
        if (pinned) m.pinned.insert(session_id);
        else m.pinned.erase(session_id);
        m.known.insert(session_id);
        overlay_writes().push_back("pin " + session_id + (pinned ? " true" : " false"));
        return Result<bool>::success(pinned);
    }
    // The server's archive state as this mock knows it: a write of ours, or
    // the web (web_archive, an e2e hook), sets it; list rows carry it.
    // A thread's state as the server would next list it (mock_session_starts,
    // an e2e hook: someone pinged it and it started a run).
    static std::map<std::string, ThreadState>& server_state() {
        static std::map<std::string, ThreadState> m;
        return m;
    }
    static void mock_server_state(const std::string& id, ThreadState st) {
        std::lock_guard<std::mutex> lk(overlay_mu());
        server_state()[id] = st;
    }
    static std::map<std::string, bool>& server_archive() {
        static std::map<std::string, bool> m;
        return m;
    }
    static std::mutex& archive_hold_mu() {
        static std::mutex m;
        return m;
    }
    static std::condition_variable& archive_hold_cv() {
        static std::condition_variable cv;
        return cv;
    }
    static bool& archive_released() {
        static bool b = false;
        return b;
    }
    static void release_archive_writes() {
        {
            std::lock_guard<std::mutex> lk(archive_hold_mu());
            archive_released() = true;
        }
        archive_hold_cv().notify_all();
    }
    static void web_archive(const std::string& id, bool archived) {
        std::lock_guard<std::mutex> lk(overlay_mu());
        server_archive()[id] = archived;
    }
    Result<bool> set_archived(const std::string& session_id, bool archived) override {
        const char* f = std::getenv("HANABI_MOCK_OVERLAY_FAIL");
        if (f != nullptr && std::string(f) == "archive")
            return Result<bool>::failure("archive refused");
        static bool archive_failed_once = false;
        if (f != nullptr && std::string(f) == "archive_once" && !archive_failed_once) {
            archive_failed_once = true;
            return Result<bool>::failure("archive refused");
        }
        if (bulk_fails(session_id)) return Result<bool>::failure("archive write HTTP 500");
        // HANABI_MOCK_ARCHIVE_HOLD=1: archive writes wait until the script
        // says `mock_release_archive` (deterministic, frame-rate free).
        if (const char* h = std::getenv("HANABI_MOCK_ARCHIVE_HOLD"); h != nullptr && *h == '1') {
            std::unique_lock<std::mutex> hl(archive_hold_mu());
            archive_hold_cv().wait(hl, [] { return archive_released(); });
        }
        std::lock_guard<std::mutex> lk(overlay_mu());
        server_archive()[session_id] = archived;
        overlay_writes().push_back("archive " + session_id + (archived ? " true" : " false"));
        return Result<bool>::success(archived);
    }

    // The web app's folder routes, from an in-memory store seeded with two
    // folders and one filed thread under HANABI_MOCK_WEB_FOLDERS=1 (empty
    // otherwise). HANABI_MOCK_OVERLAY_FAIL=folder refuses every write with
    // the server's own sentence.
    bool supports_web_routes() const override { return true; }
    struct MockFolders {
        std::vector<folders::Folder> list;
        std::unordered_map<std::string, std::string> filed;
        int next = 100;
        bool seeded = false;
        // The web's pins (session overlay isPinned) and arranged order
        // (pinnedSessionOrderIds): HANABI_MOCK_WEB_PINS=<csv> pinned there,
        // HANABI_MOCK_WEB_PINS_KNOWN=<csv> rows that say NOT pinned,
        // HANABI_MOCK_WEB_PIN_ORDER=<csv> the stored order.
        std::set<std::string> pinned, known;
        std::vector<std::string> pin_order;
        // The account's synced preferences document, sparse as the route
        // holds it. Seeded by the HANABI_MOCK_SYNCED_* variables below.
        nlohmann::json synced = nlohmann::json::object();
    };
    static std::vector<std::string> csv_env(const char* name) {
        std::vector<std::string> out;
        const char* v = std::getenv(name);
        if (v == nullptr) return out;
        std::string cur;
        for (const char* c = v;; ++c) {
            if (*c == ',' || *c == '\0') {
                if (!cur.empty()) out.push_back(cur);
                cur.clear();
                if (*c == '\0') break;
            } else {
                cur += *c;
            }
        }
        return out;
    }
    // Caller holds overlay_mu().
    static MockFolders& seeded_web_store() {
        MockFolders& m = mock_folders();
        if (m.seeded) return m;
        m.seeded = true;
        if (const char* v = std::getenv("HANABI_MOCK_WEB_FOLDERS"); v != nullptr && *v == '1') {
            m.list = {{"f1", "Launch work", 0}, {"f2", "Someday", 1}};
            m.filed["t2"] = "f1";
        }
        for (const auto& id : csv_env("HANABI_MOCK_WEB_PINS")) m.pinned.insert(id);
        for (const auto& id : csv_env("HANABI_MOCK_WEB_PINS_KNOWN")) m.known.insert(id);
        m.pin_order = csv_env("HANABI_MOCK_WEB_PIN_ORDER");
        // HANABI_MOCK_AUTOCOMPACT=<n>, HANABI_MOCK_SYNCED_SOUND=<id|off>,
        // HANABI_MOCK_SYNCED_TURN=<off|background|open>,
        // HANABI_MOCK_SYNCED_SORT=<order>, HANABI_MOCK_SYNCED_QR=1. The
        // notifications object also carries fields Hanabi does not model,
        // because those are what a careless write would clear.
        using nlohmann::json;
        if (const char* ac = std::getenv("HANABI_MOCK_AUTOCOMPACT"); ac && *ac)
            m.synced[pins::kAutocompactKey] = std::atoi(ac);
        const char* sound = std::getenv("HANABI_MOCK_SYNCED_SOUND");
        const char* turn = std::getenv("HANABI_MOCK_SYNCED_TURN");
        if ((sound && *sound) || (turn && *turn)) {
            json notes{{"meetingReminderLead", 10}, {"inAppWaiting", false}};
            if (sound && *sound) notes["sound"] = sound;
            if (turn && *turn) notes["turnComplete"] = turn;
            m.synced["notifications"] = notes;
        }
        if (const char* sort = std::getenv("HANABI_MOCK_SYNCED_SORT"); sort && *sort)
            m.synced["listView"] = {{"sortOrder", sort}, {"density", "compact"}};
        if (const char* qr = std::getenv("HANABI_MOCK_SYNCED_QR"); qr && *qr == '1')
            m.synced["gateOverrides"] = {{"show-qr-code", true}};
        return m;
    }
    static MockFolders& mock_folders() {
        static MockFolders m;
        return m;
    }
    // The element broker and presses, in memory: a declared queue, one
    // meta diff, and a press that confirms at once (HANABI_ELEMENTS_TREE).
    bool supports_element_events() const override { return true; }
    Result<std::string> send_element_event(const std::string& session_id,
                                            const ElementEventRequest& request) override {
        (void)session_id;
        if (request.instance.empty() || request.event.empty())
            return Result<std::string>::failure("element event rejected: no instance");
        return Result<std::string>::success(request.idempotency_key);
    }
    Result<WebReply> web_call(const std::string& method, const std::string& path,
                              const std::string& body) override {
        if (method == "POST" && path == "/api/elements/query") {
            const auto b = nlohmann::json::parse(body, nullptr, false);
            const std::string id = b.is_object() ? b.value("queryId", std::string()) : "";
            if (id == "app.diff")
                return Result<WebReply>::success({200, R"({"result":{"title":"Keep the annotated tree instead of flattening it","status":"needs_review","author":"ada","summary":"The card draws piece by piece now, and a nested chart no longer swallows its card."}})"});
            if (id == "app.task")
                return Result<WebReply>::success({200, R"({"result":{"title":"Element renderer","status":"in_progress","owner":"ada","priority":"high"}})"});
            if (id == "app.session")
                return Result<WebReply>::success({200, R"({"result":{"title":"Rollout watch","state":"running","status":"watching phase 3"}})"});
            if (id == "app.person")
                return Result<WebReply>::success({200, R"({"result":{"name":"Ada Lovelace","title":"Engineer","team":"Elements"}})"});
            if (id == "app.artifact")
                return Result<WebReply>::success({200, R"({"result":{"title":"Rollout report","status":"done"}})"});
            return Result<WebReply>::success({200, R"({"result":{"diffs":[{"id":"D101","title":"Tree and ladder","state":"landed","pct":100},{"id":"D102","title":"Table grid","state":"in review","pct":70},{"id":"D103","title":"Chart marks","state":"building","pct":35}]}})"});
        }
        using nlohmann::json;
        std::lock_guard<std::mutex> lk(overlay_mu());
        MockFolders& m = seeded_web_store();
        const char* f = std::getenv("HANABI_MOCK_OVERLAY_FAIL");
        const bool refuse = f != nullptr && std::string(f) == "folder" && method != "GET";
        if (refuse) return Result<WebReply>::success({409, R"({"error":"Folder name already exists"})"});
        const std::string folders = folders::kFoldersPath;
        if (method == "GET" && path == folders) {
            json rows = json::array();
            for (const auto& x : m.list) rows.push_back({{"id", x.id}, {"name", x.name}, {"position", x.position}});
            return Result<WebReply>::success({200, json{{"folders", rows}}.dump()});
        }
        if (method == "GET" && path == folders::kOverlayPath) {
            // HANABI_MOCK_WEB_OVERLAY_FAIL=<status>: the overlay read answers
            // that (a 307 is the sign-in redirect), or `unreachable`.
            if (const char* of = std::getenv("HANABI_MOCK_WEB_OVERLAY_FAIL"); of != nullptr && *of) {
                if (std::string(of) == "unreachable")
                    return Result<WebReply>::failure("the web app was unreachable: Connection");
                return Result<WebReply>::success({std::atoi(of), R"(<html>no</html>)"});
            }
            std::set<std::string> ids(m.known);
            ids.insert(m.pinned.begin(), m.pinned.end());
            for (const auto& [sid, fid] : m.filed) ids.insert(sid);
            json rows = json::array();
            for (const auto& sid : ids) {
                const auto f = m.filed.find(sid);
                rows.push_back({{"sessionId", sid},
                                {"isPinned", m.pinned.count(sid) != 0},
                                {"folderId", f == m.filed.end() ? json() : json(f->second)}});
            }
            return Result<WebReply>::success({200, json{{"overlays", rows}}.dump()});
        }
        if (method == "GET" && path == drafts::kPath) {
            if (const char* f = std::getenv("HANABI_MOCK_DRAFTS_FAIL"); f != nullptr && *f != '\0')
                return Result<WebReply>::success({std::atoi(f), R"({"error":"drafts unavailable"})"});
            json rows = json::array();
            if (const char* demo = std::getenv("HANABI_DRAFTS_DEMO"); demo != nullptr && *demo != '\0') {
                rows.push_back({{"id", "d1"},
                                {"body", "Summarise what moved overnight and what is still stuck."},
                                {"sessionId", nullptr},
                                {"createdAt", "2026-10-17T20:00:00Z"},
                                {"updatedAt", "2026-10-17T20:05:00Z"}});
                rows.push_back({{"id", "d2"},
                                {"body", "Draft the launch post for the pricing rollout\n\nKeep it to three paragraphs."},
                                {"sessionId", "t2"},
                                {"createdAt", "2026-10-16T09:00:00Z"},
                                {"updatedAt", "2026-10-16T09:30:00Z"}});
            }
            return Result<WebReply>::success({200, json{{"drafts", rows}, {"limit", 50}}.dump()});
        }
        if (method == "GET" && path == "/api/experiments/catalog") {
            // Both web-owned rows offered; what the person switched lives in
            // the synced document below.
            json rows = json::array();
            for (const char* slug : {"briefing", "show-qr-code"})
                rows.push_back({{"slug", slug},
                                {"href", std::string("/?settings=experiments&experiment=") + slug}});
            return Result<WebReply>::success({200, json{{"experiments", rows}}.dump()});
        }
        if (method == "GET" && path == pins::kPreferencesPath) {
            if (std::getenv("HANABI_MOCK_WEB_PREFS_FAIL") != nullptr)
                return Result<WebReply>::success({500, R"({"error":"preferences unavailable"})"});
            json reply{{"exists", true}, {"preferences", {{pins::kOrderKey, m.pin_order}}}};
            reply["synced"] = m.synced;
            reply["synced"][pins::kOrderKey] = m.pin_order;
            return Result<WebReply>::success({200, reply.dump()});
        }
        if (method == "PUT" && path == pins::kPreferencesPath) {
            const json b = json::parse(body.empty() ? "{}" : body, nullptr, false);
            if (!b.is_object()) return Result<WebReply>::success({400, "{}"});
            // A shallow merge at the top level, exactly as the route does
            // it: an object a write names is replaced whole.
            for (const auto& [k, v] : b.items()) m.synced[k] = v;
            if (b.contains(pins::kOrderKey) && b[pins::kOrderKey].is_array()) {
                std::vector<std::string> ids;
                for (const auto& v : b[pins::kOrderKey])
                    if (v.is_string()) ids.push_back(v.get<std::string>());
                m.pin_order = ids;
                std::string csv;
                for (const auto& id : ids) csv += (csv.empty() ? "" : ",") + id;
                overlay_writes().push_back("order " + csv);
            } else {
                // Quotes out: a script's arguments cannot carry them, and the
                // whole body is the claim a script needs to make.
                std::string flat = b.dump();
                std::erase(flat, '"');
                overlay_writes().push_back("preferences " + flat);
            }
            return Result<WebReply>::success({200, "{}"});
        }
        const json b = json::parse(body.empty() ? "{}" : body, nullptr, false);
        if (method == "POST" && path == folders) {
            const std::string name = b.is_object() ? b.value("name", std::string()) : "";
            folders::Folder made{"f" + std::to_string(m.next++), name, static_cast<int>(m.list.size())};
            m.list.push_back(made);
            overlay_writes().push_back("folder create " + name);  // one-word names in scripts
            return Result<WebReply>::success(
                {200, json{{"folder", {{"id", made.id}, {"name", made.name}, {"position", made.position}}}}.dump()});
        }
        if (path.rfind(folders + "/", 0) == 0) {
            const std::string id = path.substr(folders.size() + 1);
            if (method == "PATCH") {
                for (auto& x : m.list)
                    if (x.id == id) x.name = b.value("name", x.name);
                overlay_writes().push_back("folder rename " + id + " " + b.value("name", std::string()));
                return Result<WebReply>::success({200, "{}"});
            }
            if (method == "DELETE") {
                std::erase_if(m.list, [&](const folders::Folder& x) { return x.id == id; });
                std::erase_if(m.filed, [&](const auto& kv) { return kv.second == id; });
                overlay_writes().push_back("folder delete " + id);
                return Result<WebReply>::success({200, "{}"});
            }
        }
        if (method == "POST" && path == folders::kOverlayPath && b.is_object() && b.contains("folderId")) {
            const std::string sid = b.value("sessionId", std::string());
            if (bulk_fails(sid)) return Result<WebReply>::success({500, R"({"error":"folder write failed"})"});
            if (b["folderId"].is_null()) m.filed.erase(sid);
            else m.filed[sid] = b["folderId"].get<std::string>();
            overlay_writes().push_back("file " + sid + " " +
                                       (b["folderId"].is_null() ? std::string("none") : b["folderId"].get<std::string>()));
            return Result<WebReply>::success({200, "{}"});
        }
        return Result<WebReply>::success({404, R"({"error":"not found"})"});
    }

    // Refile, recorded as "refile <sid> <space|personal>" in overlay_writes;
    // HANABI_MOCK_OVERLAY_FAIL=refile refuses it.
    bool supports_refile() const override { return true; }
    Result<bool> refile_session(const std::string& session_id,
                                const std::string& space_id) override {
        const char* f = std::getenv("HANABI_MOCK_OVERLAY_FAIL");
        if (f != nullptr && std::string(f) == "refile")
            return Result<bool>::failure("only the thread's owner can move it between Spaces");
        std::lock_guard<std::mutex> lk(overlay_mu());
        overlay_writes().push_back("refile " + session_id + " " +
                                   (space_id.empty() ? std::string("personal") : space_id));
        return Result<bool>::success(true);
    }

    // Whether the last create reserved the Sensitive transition, for scripts.
    static std::atomic<bool>& last_create_allowed_sensitive() {
        static std::atomic<bool> v{false};
        return v;
    }
    // Whether the last create was born Sensitive (initial_modes), for scripts.
    static std::atomic<bool>& last_create_born_sensitive() {
        static std::atomic<bool> v{false};
        return v;
    }
    static std::atomic<int>& list_polls() {
        static std::atomic<int> n{0};
        return n;
    }

    static void apply_seeded_row_clocks(SessionSummary& s) {
        const char* v = std::getenv("HANABI_MOCK_ROW_CLOCKS");
        if (v == nullptr || *v == '\0') return;
        const wire_clock::SeededClocks seeded = wire_clock::seeded_clocks_for(v, s.id, list_polls().load());
        if (!seeded.found) return;
        s.last_event_unix_ms = seeded.clocks.event_ms;
        s.last_run_complete_unix_ms = seeded.clocks.run_complete_ms;
    }

    static std::mutex& list_hold_mu() {
        static std::mutex m;
        return m;
    }
    static std::condition_variable& list_hold_cv() {
        static std::condition_variable cv;
        return cv;
    }
    static bool& list_released() {
        static bool b = false;
        return b;
    }
    static void release_list() {
        {
            std::lock_guard<std::mutex> lk(list_hold_mu());
            list_released() = true;
        }
        list_hold_cv().notify_all();
    }

    Result<std::vector<SessionSummary>> list_sessions() override {
        const int poll = list_polls().fetch_add(1) + 1;
        // HANABI_MOCK_LIST_HOLD=1: the catalog doesn't answer until the
        // script says `mock_release_list`. A slow whole walk isn't a
        // failure with a longer fuse -- it never reaches LoadState::Error,
        // so only a held worker can show what the window does meanwhile.
        if (const char* h = std::getenv("HANABI_MOCK_LIST_HOLD"); h != nullptr && *h == '1') {
            std::unique_lock<std::mutex> hl(list_hold_mu());
            list_hold_cv().wait(hl, [] { return list_released(); });
        }
        // HANABI_MOCK_LIST_FAIL_FROM=<n>: the n-th list call and every one
        // after it is refused, the way a credential the server stopped
        // accepting is -- the list a fixture already has stays on screen.
        static const int failFrom = [] {
            const char* v = std::getenv("HANABI_MOCK_LIST_FAIL_FROM");
            return v && *v ? std::atoi(v) : 0;
        }();
        if (failFrom > 0 && poll >= failFrom)
            return Result<std::vector<SessionSummary>>::failure(
                "the server refused this client's credential (401)");
        // HANABI_MOCK_LIST_FAIL_TIMES=<n>: the first n list calls time out
        // (a transport failure, not the credential's), then it answers.
        static const int failTimes = [] {
            const char* v = std::getenv("HANABI_MOCK_LIST_FAIL_TIMES");
            return v && *v ? std::atoi(v) : 0;
        }();
        if (poll <= failTimes)
            return Result<std::vector<SessionSummary>>::failure("the list timed out after 20 s");
        const SeedPtr seedRef = seed_ptr();
        const auto& sessions = *seedRef;
        std::vector<SessionSummary> out;
        out.reserve(sessions.size() + created_.size());
        // created_ holds both composer-created sessions AND live overrides of
        // seed rows that have been replied to this run (see find_mutable). A
        // seed row that has an override is skipped here so it isn't listed
        // twice — the override (with the fresher updated_at/preview) wins.
        // sub-agent counts are already folded into the cached seed rows.
        for (const auto& s : sessions) {
            if (is_overridden(s.summary.id)) continue;
            out.push_back(catalog_row(s.summary));
        }
        for (auto& s : created_) {
            fill_sub_agent_counts(s);
            out.push_back(catalog_row(s.summary));
        }
        // HANABI_MOCK_AUTOMATION=<id,id>: those rows were started by an
        // automation (origin_application "automation", no human title).
        if (const char* a = std::getenv("HANABI_MOCK_AUTOMATION"); a != nullptr && *a) {
            const std::string list = std::string(",") + a + ",";
            for (auto& s : out)
                if (list.find("," + s.id + ",") != std::string::npos) s.origin_application = "automation";
        }
        // HANABI_MOCK_ORIGINS=<id>=<wire origin>;... and
        // HANABI_MOCK_TITLES=<id>=<title>;... : a row's origin_application
        // and stored title as the server would send them (Group by Origin,
        // the reserved machine-run names). ';' separates, so a title may
        // carry spaces and commas.
        const auto apply_pairs = [&out](const char* env, auto&& set) {
            const char* v = std::getenv(env);
            if (v == nullptr || *v == '\0') return;
            const std::string all(v);
            std::size_t at = 0;
            while (at <= all.size()) {
                std::size_t end = all.find(';', at);
                if (end == std::string::npos) end = all.size();
                const std::string pair = all.substr(at, end - at);
                const std::size_t eq = pair.find('=');
                if (eq != std::string::npos)
                    for (auto& s : out)
                        if (s.id == pair.substr(0, eq)) set(s, pair.substr(eq + 1));
                at = end + 1;
            }
        };
        apply_pairs("HANABI_MOCK_ORIGINS",
                    [](SessionSummary& s, const std::string& o) { s.origin_application = o; });
        apply_pairs("HANABI_MOCK_TITLES", [](SessionSummary& s, const std::string& t) { s.title = t; });
        {
            std::lock_guard<std::mutex> lk(overlay_mu());
            for (auto& s : out)
                if (const auto a = server_archive().find(s.id); a != server_archive().end())
                    s.server_archived_at_ms = a->second ? 1781600000000 : 0;
            for (auto& s : out)
                if (const auto w = server_state().find(s.id); w != server_state().end()) s.state = w->second;
        }
        // Newest first, but pinned (starred) rise to the top within order.
        std::sort(out.begin(), out.end(),
                  [](const SessionSummary& a, const SessionSummary& b) {
                      return a.updated_at > b.updated_at;
                  });
        return Result<std::vector<SessionSummary>>::success(std::move(out));
    }

    // The last resolve_elicitation this mock was handed, as the wire JSON.
    static std::string& last_resolve() {
        static std::string s;
        return s;
    }

    bool supports_resolve_ask() const override {
        const char* off = std::getenv("HANABI_ASK_NO_RESOLVE");
        return off == nullptr || *off == '\0';
    }

    Result<std::string> resolve_ask(const std::string& session_id,
                                    const PendingAsk& ask, AskAction action,
                                    const AskAnswer& answer) override {
        (void)session_id;
        if (ask.kind == AskKind::Approval && action == AskAction::Accept &&
            !elicitation::content_object(ask, answer).empty())
            return Result<std::string>::failure(
                "an approval accept carries no content");
        if (ask.kind == AskKind::Form && action == AskAction::Accept &&
            !elicitation::answer_has_content(ask, answer))
            return Result<std::string>::failure(
                "an elicitation accept must carry its content.");
        if (action == AskAction::Accept &&
            !elicitation::answer_within_cap(ask, answer))
            return Result<std::string>::failure(
                "that answer is too long for one reply");
        if (std::getenv("HANABI_ASK_GONE") != nullptr)
            return Result<std::string>::failure(elicitation::kAskGoneReason);
        if (const char* fail = std::getenv("HANABI_ASK_FAIL");
            fail != nullptr && *fail != '\0')
            return Result<std::string>::failure(
                std::string(fail) == "echo"
                    ? std::string(elicitation::action_word(action))
                    : std::string(fail));
        resolvedAsks_.insert(ask.id());
        {
            std::lock_guard<std::mutex> lk(overlay_mu());
            last_resolve() = elicitation::resolve_command_json(ask, action, answer);
        }
        if (resolvedAtRead_.load() < 0)
            resolvedAtRead_.store(session_reads().load());
        return Result<std::string>::success(
            elicitation::action_word(action));
    }

    // TEST HOOK -- off unless HANABI_MOCK_REFUSE names a thread id. That
    // thread's attach comes back as the server's refusal, the way a session
    // that is not yours or no longer exists answers a real attach.
    static bool injected_refusal(const std::string& id) {
        const char* v = std::getenv("HANABI_MOCK_REFUSE");
        if (v != nullptr && id == v) return true;
        static std::mutex hookMu;
        if (const char* after = std::getenv("HANABI_MOCK_REFUSE_AFTER_FIRST");
            after != nullptr && id == after) {
            static std::set<std::string> attachedOnce;
            std::lock_guard<std::mutex> lock(hookMu);
            return !attachedOnce.insert(id).second;
        }
        const char* once = std::getenv("HANABI_MOCK_REFUSE_ONCE");
        if (once == nullptr || *once == '\0') return false;
        const std::string spec(once);
        if (id != spec.substr(0, spec.find(':'))) return false;
        static std::string consumed;
        std::lock_guard<std::mutex> lock(hookMu);
        if (consumed == spec) return false;
        consumed = spec;
        return true;
    }
    static Result<Session> refusal_for(const std::string& id) {
        return Result<Session>::refusal("attach refused: session " + id +
                                        " is not attachable by this principal");
    }

    static void decorate_attach(Session& s) {
        s.queue_known = true;
        static std::atomic<std::uint64_t> snapshots{0};
        s.snapshot_seq = ++snapshots;
        s.capabilities_advertised = true;
        s.capabilities = {"archive_v1", "control_mode_switch_v1", "elements_v1",
                          "exec_v1", "fast_command_v1", "fork_with_prompt_v1",
                          "halt_v1", "ingress_commands_v1", "input_idempotency",
                          "queue_item_ops_v1", "rename_v1", "skills_v1"};
        if (std::getenv("HANABI_MOCK_NO_RENAME") != nullptr)
            std::erase(s.capabilities, std::string("rename_v1"));
        if (const char* without = std::getenv("HANABI_MOCK_WITHOUT_CAPS"); without != nullptr) {
            const std::string list = "," + std::string(without) + ",";
            std::erase_if(s.capabilities, [&](const std::string& c) {
                return list.find("," + c + ",") != std::string::npos;
            });
        }
    }

    Result<Session> get_session(const std::string& id) override {
        session_reads().fetch_add(1);
        if (injected_refusal(id)) return refusal_for(id);
        if (std::string why; mock_faults::consume_open_failure_from_env(id, &why))
            return Result<Session>::failure(why);
        if (halt_observe_armed().load()) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (!halt_observe_release().load() &&
                   std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            halt_observe_release().store(false);
            halt_observe_armed().store(false);
        }
        for (auto& s : created_) {
            if (s.summary.id == id) {
                fill_sub_agent_counts(s);
                decorate_attach(s);
                return Result<Session>::success(s);
            }
        }
        const SeedPtr seedRef = seed_ptr();
        for (const auto& s : *seedRef) {
            if (s.summary.id == id) {
                Session copy = s;
                materialize_stress(copy);
                drop_resolved_asks(copy);
                append_live_tail(copy);
                decorate_attach(copy);
                return Result<Session>::success(std::move(copy));
            }
        }
        const auto children = list_subagents(20000);
        if (children.ok) {
            for (const auto& child : children.value) {
                if (child.id != id) continue;
                Session session;
                session.summary = child;
                Message message;
                message.id = id + "-status";
                message.role = Role::Assistant;
                message.text = child.preview.empty()
                                   ? std::string("Sub-agent session")
                                   : child.preview.str();
                message.created_at = child.updated_at;
                session.messages.push_back(std::move(message));
                return Result<Session>::success(std::move(session));
            }
        }
        return Result<Session>::failure("no such session: " + id);
    }

    // MEMORY-LIGHT windowed fetch: return only the NEWEST `limit` messages
    // (still oldest-first within the window) and set has_more_older when we
    // truncated, so the newest-N loading path is testable deterministically
    // (see the big HANABI_BIG_TRANSCRIPT fixture). limit <= 0 => full
    // transcript (delegates to get_session(id)). This mirrors the verified
    // live API: ?limit=N returns the newest N ascending + hasMore=true.
    static int vanish_after() {
        if (const char* v = std::getenv("HANABI_ASK_VANISH_AFTER");
            v != nullptr && *v != '\0')
            return std::atoi(v);
        return 2;
    }

    // How many reads separate answering the first ask from the second one
    // being raised. The gap is the point of the fixture: for those reads the
    // thread has NO asks, and an empty snapshot used to erase the session
    // from the sweep permanently.
    static int raised_gap() {
        if (const char* v = std::getenv("HANABI_ASK_RAISED_GAP");
            v != nullptr && *v != '\0')
            return std::atoi(v);
        return 2;
    }

    static std::atomic<int>& session_reads() {
        static std::atomic<int> n{0};
        return n;
    }

    // ---- A scripted live stream (HANABI_MOCK_LIVE=<events per second>) ----
    // Every subscribed thread gets a worker that appends one assistant row
    // (numeric id, so seqs resume) and fires on_activity at that rate, the
    // way a running turn does. get_session_since then answers like the real
    // attach: the rows after `since` (plus the one at it, the overlap), or
    // the newest window when since is 0. Counted, so a run can say what it
    // pulled: live_fetches() = {full, incremental, rows returned}.
    struct LiveStats {
        std::atomic<long> full{0}, incremental{0}, rows{0};
    };
    static LiveStats& live_stats() {
        static LiveStats s;
        return s;
    }
    static std::mutex& live_mu() {
        static auto* m = new std::mutex;
        return *m;
    }
    static std::map<std::string, std::vector<Message>>& live_tail() {
        static std::map<std::string, std::vector<Message>> t;
        return t;
    }
    // HANABI_MOCK_LIVE=manual: no worker; a script fires each event
    // (mock_live_event), so a fixture never races a wall clock.
    static double live_rate() {
        const char* v = std::getenv("HANABI_MOCK_LIVE");
        return v ? std::atof(v) : 0.0;
    }
    static bool live_on() {
        const char* v = std::getenv("HANABI_MOCK_LIVE");
        return v != nullptr && *v != '\0' && (std::string_view(v) == "manual" || std::atof(v) > 0.0);
    }
    struct LiveSink {
        std::string id;
        EventSink sink;
        std::shared_ptr<std::atomic<bool>> alive;
    };
    static std::vector<LiveSink>& live_sinks() {
        static std::vector<LiveSink> v;
        return v;
    }
    static std::map<std::string, long>& live_fetches_by_id() {
        static std::map<std::string, long> m;
        return m;
    }
    static std::uint64_t append_live_row(const std::string& sid) {
        static std::atomic<std::uint64_t> nextSeq{900000};
        std::lock_guard<std::mutex> lk(live_mu());
        const std::uint64_t seq = nextSeq.fetch_add(1);
        live_tail()[sid].push_back(
            Message(std::to_string(seq), Role::Assistant, "Working on it: step " + std::to_string(seq) + ".",
                    1790000000, ""));
        return seq;
    }
    // A script's event: one new row on `sid`, then its subscribers hear it.
    static void mock_live_event(const std::string& sid) {
        append_live_row(sid);
        std::vector<EventSink> hear;
        {
            std::lock_guard<std::mutex> lk(live_mu());
            for (const auto& s : live_sinks())
                if (s.id == sid && s.alive->load()) hear.push_back(s.sink);
        }
        for (auto& s : hear)
            if (s.on_activity) s.on_activity("message");
    }
    // A script's terminal live refusal, fired after the transcript it
    // concerns has landed. Ordinary reads still answer, so Retry can
    // prove it fetched rather than repainted the cache.
    static void mock_live_refusal(const std::string& sid) {
        std::vector<EventSink> hear;
        {
            std::lock_guard<std::mutex> lk(live_mu());
            for (const auto& s : live_sinks())
                if (s.id == sid && s.alive->load()) hear.push_back(s.sink);
        }
        for (auto& s : hear)
            s.emit_refusal("attach refused: this backend does not accept "
                           "Hanabi's app id for its internal socket "
                           "(app_id_not_allowed)");
    }
    static std::uint64_t live_newest(const std::string& sid) {
        std::lock_guard<std::mutex> lk(live_mu());
        const auto it = live_tail().find(sid);
        if (it == live_tail().end() || it->second.empty()) return 0;
        return std::stoull(it->second.back().id);
    }
    static long live_fetch_count(const std::string& sid) {
        std::lock_guard<std::mutex> lk(live_mu());
        const auto it = live_fetches_by_id().find(sid);
        return it == live_fetches_by_id().end() ? 0 : it->second;
    }
    static void live_counts_reset() {
        std::lock_guard<std::mutex> lk(live_mu());
        live_fetches_by_id().clear();
    }
    bool supports_events() const override { return live_on(); }
    std::unique_ptr<EventSubscription> subscribe_events(const std::string& session_id,
                                                        EventSink sink) override {
        struct LiveSub : EventSubscription {
            std::atomic<bool> stopping{false};
            std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);
            std::thread worker;
            void stop() override {
                alive->store(false);
                stopping.store(true);
                if (worker.joinable()) worker.join();
            }
            ~LiveSub() override { stop(); }
        };
        auto sub = std::make_unique<LiveSub>();
        if (!live_on()) return sub;
        {
            std::lock_guard<std::mutex> lk(live_mu());
            live_sinks().push_back({session_id, sink, sub->alive});
        }
        const double hz = live_rate();
        if (hz <= 0.0) return sub;  // manual: a script fires the events
        auto* raw = sub.get();
        raw->worker = std::thread([raw, session_id, sink, hz] {
            const auto period = std::chrono::microseconds(static_cast<long long>(1e6 / hz));
            auto due = std::chrono::steady_clock::now() + period;
            while (!raw->stopping.load()) {
                std::this_thread::sleep_until(due);
                due += period;
                if (raw->stopping.load()) break;
                append_live_row(session_id);
                if (sink.on_activity) sink.on_activity("message");
            }
        });
        return sub;
    }
    static void append_live_tail(Session& s) {
        std::lock_guard<std::mutex> lk(live_mu());
        const auto it = live_tail().find(s.summary.id);
        if (it == live_tail().end()) return;
        s.messages.insert(s.messages.end(), it->second.begin(), it->second.end());
    }
    // HANABI_DORMANT_HISTORY_DEMO=1 seeds rdormant, an older session
    // whose newest journal frames are bookkeeping: a windowed attach
    // carries its node, model and plan, folds to no messages, and says
    // older history exists. Only the backward, full read returns the
    // conversation. That read holds on a latch so a script can look at
    // the loading row first, bounded like the compaction latch so a
    // broken script fails on its assertions rather than on a hang.
    static bool dormant_history(const std::string& id) {
        const char* v = std::getenv("HANABI_DORMANT_HISTORY_DEMO");
        return id == "rdormant" && v != nullptr && *v != '\0' &&
               std::string_view(v) != "0";
    }
    static std::atomic<bool>& dormant_history_release() {
        static std::atomic<bool> flag{false};
        return flag;
    }
    static void release_dormant_history() {
        dormant_history_release().store(true);
    }
    static bool empty_dormant_tail(Session& s) {
        if (!dormant_history(s.summary.id)) return false;
        s.messages.clear();
        s.has_more_older = true;
        return true;
    }
    static void hold_dormant_history(const std::string& id) {
        if (!dormant_history(id)) return;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(30);
        while (!dormant_history_release().load() &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    Result<Session> get_session_since(const std::string& id, std::uint64_t since_seq, int window) override {
        if (since_seq > 0) journal_attach(id, since_seq);
        auto r = get_session(id);
        if (!r.ok) return r;
        auto& msgs = r.value.messages;
        if (since_seq == 0) {
            live_stats().full.fetch_add(1);
            const bool dormant = window > 0 && empty_dormant_tail(r.value);
            if (!dormant && window > 0 && static_cast<int>(msgs.size()) > window) {
                msgs.erase(msgs.begin(), msgs.end() - static_cast<std::ptrdiff_t>(window));
                r.value.has_more_older = true;
            }
        } else {
            live_stats().incremental.fetch_add(1);
            std::vector<Message> after;
            for (const auto& m : msgs) {
                std::uint64_t seq = 0;
                bool numeric = !m.id.empty();
                for (char c : m.id) {
                    if (c < '0' || c > '9') {
                        numeric = false;
                        break;
                    }
                    seq = seq * 10 + static_cast<std::uint64_t>(c - '0');
                }
                if (numeric && seq >= since_seq) after.push_back(m);
            }
            msgs = std::move(after);
        }
        live_stats().rows.fetch_add(static_cast<long>(msgs.size()));
        {
            std::lock_guard<std::mutex> lk(live_mu());
            ++live_fetches_by_id()[id];
        }
        if (since_seq > 0) open_cost_sleep(msgs.size());
        return r;
    }

    // Every OUTBOUND call a test can count: a send, a steer, a create. The
    // proof that a refused request never reached the client is this number
    // not moving -- read by the e2e `expect_mock_outbound_calls` command --
    // rather than any state the app keeps about the request.
    static std::atomic<int>& outbound_calls() {
        static std::atomic<int> n{0};
        return n;
    }

    static void open_cost_sleep(std::size_t rows) {
        if (const long us = mock_faults::open_cost_us(rows); us > 0)
            std::this_thread::sleep_for(std::chrono::microseconds(us));
    }

    static void journal_attach(const std::string& id, std::uint64_t since) {
        if (!mock_journal::enabled()) return;
        mock_journal::append(mock_journal::Entry{
            id, "attach", since == 0 ? std::string("full") : "since " + std::to_string(since), 0,
            mock_journal::now_unix_ms(), ""});
    }

    Result<Session> get_session(const std::string& id, int limit) override {
        if (limit <= 0) {
            if (std::string why;
                mock_faults::consume_history_failure_from_env(id, &why))
                return Result<Session>::failure(why);
        }
        if (const int delay = mock_faults::page_delay_ms(); delay > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        journal_attach(id, 0);
        auto r = get_session(id);
        if (!r.ok || limit <= 0) {
            if (r.ok) {
                if (limit <= 0) hold_dormant_history(id);
                live_stats().full.fetch_add(1);
                live_stats().rows.fetch_add(static_cast<long>(r.value.messages.size()));
                open_cost_sleep(r.value.messages.size());
            }
            return r;
        }
        live_stats().full.fetch_add(1);
        auto& msgs = r.value.messages;
        if (empty_dormant_tail(r.value)) return r;
        if (static_cast<int>(msgs.size()) > limit) {
            // Keep the LAST `limit` (newest), preserving order; flag older
            // messages exist beyond the window.
            msgs.erase(msgs.begin(),
                       msgs.end() - static_cast<std::ptrdiff_t>(limit));
            r.value.has_more_older = true;
        }
        // else: has_more_older stays at its Session default (false) — a fresh
        // get_session(id) never sets it true on stored/seed sessions.
        live_stats().rows.fetch_add(static_cast<long>(msgs.size()));
        open_cost_sleep(msgs.size());
        return r;
    }

    // Compose a NEW in-memory session from the prompt. Deterministic id; the
    // prompt becomes the title + the first (user) message. Lives only for this
    // process run (the mock is otherwise stateless) — enough to drive the
    // composer end to end without any backend.
    Result<std::string> create_session(const std::string& prompt) override {
        outbound_calls().fetch_add(1);
        std::string title = prompt.empty() ? "New task" : prompt;
        if (title.size() > 60) title = title.substr(0, 57) + "...";
        std::string id = "new" + std::to_string(created_.size() + 1);
        Session s;
        s.model.harness = "native";
        s.summary = sum(id, title, 0, "active", ThreadState::Running,
                        ThreadTag::None, "recent", false,
                        prompt.empty() ? "" : prompt);
        if (!prompt.empty()) {
            Message m;
            m.id = id + "-m1";
            m.role = Role::User;
            m.text = prompt;
            m.created_at = 0;
            s.messages.push_back(std::move(m));
        }
        created_.push_back(std::move(s));
        return Result<std::string>::success(id);
    }

    // TEST HOOK, same contract as injected_send_failure: off unless
    // HANABI_MOCK_CREATE_FAIL is set. `rejected` makes the create come back as
    // a stated refusal (a Retry is safe), `unknown` as a fate nobody heard (a
    // Retry could mint a second conversation), `throw` as a bare transport
    // error. The three arms are the three the composer has to tell apart and
    // the offline mock cannot otherwise produce any of them.
    static std::string injected_create_failure() {
        static const std::string mode = [] {
            const char* v = std::getenv("HANABI_MOCK_CREATE_FAIL");
            return (v && *v) ? std::string(v) : std::string();
        }();
        static bool used = false;
        if (mode.empty() || used) return "";
        used = true;
        return mode;
    }

    // The typed name the last create carried ("" = none), for e2e.
    // The compaction boundary the last create asked for (0 = omitted).
    static int& last_create_autocompact() {
        static int v = 0;
        return v;
    }
    static std::string& last_create_title() {
        static std::string t;
        return t;
    }
    Result<CreateOutcome> create_with_message(
        const OutgoingMessage& message, const StreamSink& sink) override {
        (void)sink;
        if (const std::string mode = injected_create_failure(); !mode.empty()) {
            const std::string why =
                "mock: injected create failure (HANABI_MOCK_CREATE_FAIL)";
            if (mode == "throw") return Result<CreateOutcome>::failure(why);
            CreateOutcome refused;
            refused.created = false;
            refused.create_failure = SendFailure{
                mode == "unknown" ? SendFailureKind::Unknown
                                  : SendFailureKind::Rejected,
                why};
            return Result<CreateOutcome>::success(std::move(refused));
        }
        auto created = create_session(message.text);
        if (!created.ok) return Result<CreateOutcome>::failure(created.error);
        // The create's `options.llm`, as the server would journal it on
        // session_created: the new session's own tuning, which the panel and
        // `expect_backend_tuning` read back. A message to an EXISTING session
        // never comes through here, so a default can never retune one.
        if (Session* fresh = find_mutable(created.value)) {
            if (!message.launch.model.empty()) {
                fresh->model.requested = message.launch.model;
                fresh->model.serving = message.launch.model;
                fresh->model.model_pinned = true;
                fresh->model.fallback = false;
            }
            fresh->model.requested_effort = message.launch.effort;
            if (!message.launch.harness.empty()) fresh->model.harness = message.launch.harness;
            fresh->model.selection = message.launch.selection;
            fresh->model.fast = message.launch.fast;
        }
        last_create_allowed_sensitive() = message.launch.allowSensitiveSwitch;
        last_create_born_sensitive() = message.launch.bornSensitive;
        last_create_autocompact() = pins::admits_autocompact(message.launch.autocompactPct)
                                        ? message.launch.autocompactPct
                                        : 0;
        last_create_title() = create_title::explicit_title(message.title);
        if (Session* named = find_mutable(created.value); named != nullptr && !last_create_title().empty())
            named->summary.title = last_create_title();
        // The mock stands in for the server, so it carries what the wire
        // would: with automatic naming on and no typed name the create
        // carried no title, and the row is untitled until a name lands
        // (the mock never generates one) (iss-xxxx).
        if (Session* fresh = find_mutable(created.value);
            fresh != nullptr && last_create_title().empty() && message.auto_name_threads)
            fresh->summary.title = "(untitled)";
        Session* session = find_mutable(created.value);
        if (session != nullptr && !session->messages.empty())
            session->messages.back().attachments = accepted_attachments(message);
        if (session != nullptr && !message.node_id.empty())
            session->attached_nodes.push_back(message.node_id);
        CreateOutcome outcome;
        outcome.session_id = std::move(created.value);
        return Result<CreateOutcome>::success(std::move(outcome));
    }

    bool supports_fork() const override {
        return std::getenv("HANABI_MOCK_NO_FORK") == nullptr;
    }

    Result<std::vector<NodeInfo>> list_nodes() override {
        if (std::getenv("HANABI_MOCK_NO_NODES") != nullptr)
            return Result<std::vector<NodeInfo>>::success({});
        return Result<std::vector<NodeInfo>>::success({
            {"shared-mac.local", "macos", "managed_laptop", mock_now() * 1000},
            {"linux-box", "linux", "linux_server", mock_now() * 1000 - 40000},
            {"box-7f3a", "linux", "container", mock_now() * 1000 - 90000},
        });
    }

    Result<std::string> attach_node(const std::string& session_id,
                                    const std::string& node_id) override {
        Session* session = find_mutable(session_id);
        if (session == nullptr)
            return Result<std::string>::failure("no such session");
        for (const std::string& n : session->attached_nodes)
            if (n == node_id) return Result<std::string>::success(node_id);
        session->attached_nodes.push_back(node_id);
        return Result<std::string>::success(node_id);
    }

    // A forked journal begins with its boundary, the way the wire
    // contract places `fork_boundary`. The copied rows follow it; the
    // boundary itself carries no words, because the parsed row doesn't.
    static void begin_forked_journal(Session& fork, const std::string& id) {
        Message boundary;
        boundary.id = id + "-boundary";
        boundary.role = Role::System;
        boundary.kind = EventKind::ForkBoundary;
        boundary.created_at = mock_now();
        fork.messages.insert(fork.messages.begin(), std::move(boundary));
    }

    Result<std::string> fork_session(const std::string& session_id) override {
        auto source = get_session(session_id);
        if (!source.ok) return Result<std::string>::failure(source.error);
        Session fork = std::move(source.value);
        const std::string id = "fork" + std::to_string(++fork_count_);
        fork.summary.id = id;
        fork.summary.forked_from = session_id;
        fork.summary.parent_id.clear();
        fork.summary.updated_at = mock_now();
        fork.summary.status = "idle";
        fork.summary.state = ThreadState::Parked;
        fork.summary.tag = ThreadTag::None;
        fork.summary.preview.clear();
        fork.summary.starred = false;
        fork.summary.archive_override.reset();
        fork.summary.muted = false;
        fork.sub_agents.clear();
        begin_forked_journal(fork, id);
        created_.push_back(std::move(fork));
        return Result<std::string>::success(id);
    }

    Result<std::string> fork_with_prompt(const std::string& session_id,
                                         const std::string& prompt,
                                         const std::string& title) override {
        if (prompt.empty())
            return Result<std::string>::failure("a fork needs a prompt");
        auto source = get_session(session_id);
        if (!source.ok) return Result<std::string>::failure(source.error);
        Session fork = std::move(source.value);
        const std::string id = "fork" + std::to_string(++fork_count_);
        fork.summary.id = id;
        fork.summary.title = title;
        fork.summary.forked_from = session_id;
        fork.summary.parent_id.clear();
        fork.summary.updated_at = mock_now();
        fork.summary.status = "active";
        fork.summary.state = ThreadState::Running;
        fork.summary.tag = ThreadTag::None;
        fork.summary.preview = prompt;
        fork.summary.starred = false;
        fork.summary.archive_override.reset();
        fork.summary.muted = false;
        fork.sub_agents.clear();
        Message seed;
        seed.id = id + "-seed";
        seed.role = Role::User;
        seed.text = prompt;
        seed.created_at = mock_now();
        fork.messages.push_back(std::move(seed));
        begin_forked_journal(fork, id);
        created_.push_back(std::move(fork));
        return Result<std::string>::success(id);
    }

    Result<CreateOutcome> fork_with_message(
        const std::string& session_id, const OutgoingMessage& message,
        const std::string& title, const StreamSink& sink) override {
        (void)sink;
        auto created = fork_with_prompt(session_id, message.text, title);
        if (!created.ok) return Result<CreateOutcome>::failure(created.error);
        Session* session = find_mutable(created.value);
        if (session != nullptr && !session->messages.empty())
            session->messages.back().attachments = accepted_attachments(message);
        CreateOutcome outcome;
        outcome.session_id = std::move(created.value);
        return Result<CreateOutcome>::success(std::move(outcome));
    }

    bool supports_subagents() const override { return true; }

    // Creation time, asked per session. Seed rows were created an hour apart,
    // sixty days back, in REVERSE fixture order: the fixture is written
    // roughly newest activity first, so Oldest first turns the list over and
    // a test can tell the two orders apart. A thread created or forked this run was created when its
    // first row was written. HANABI_MOCK_CREATED_AT_UNKNOWN names ids
    // (comma-separated) the "server" cannot answer for.
    bool supports_created_at() const override { return true; }
    // How many creation times the app has asked for: a read, so not an
    // outbound_calls() entry. Read by `expect_mock_created_at_calls`.
    static std::atomic<int>& created_at_calls() {
        static std::atomic<int> n{0};
        return n;
    }
    Result<int64_t> session_created_at(const std::string& id) override {
        created_at_calls().fetch_add(1);
        if (const char* unknown = std::getenv("HANABI_MOCK_CREATED_AT_UNKNOWN");
            unknown != nullptr && *unknown != '\0') {
            const std::string list = std::string(",") + unknown + ",";
            if (list.find("," + id + ",") != std::string::npos)
                return Result<int64_t>::failure("no creation time for " + id);
        }
        const SeedPtr seedRef = seed_ptr();
        const auto& seeds = *seedRef;
        for (std::size_t i = 0; i < seeds.size(); ++i)
            if (seeds[i].summary.id == id)
                return Result<int64_t>::success(
                    days_ago(60) +
                    static_cast<int64_t>(seeds.size() - 1 - i) * 3600);
        for (const auto& s : created_)
            if (s.summary.id == id)
                return Result<int64_t>::success(s.summary.updated_at);
        return Result<int64_t>::failure("no such session " + id);
    }

    Result<std::vector<SessionSummary>> list_subagents(
        std::size_t limit) override {
        std::vector<SessionSummary> out;
        if (limit == 0)
            return Result<std::vector<SessionSummary>>::success(std::move(out));
        const auto append = [&](const Session& parent) {
            for (const auto& sa : parent.sub_agents) {
                if (out.size() == limit) return;
                SessionSummary child;
                child.id = sa.id;
                child.title = sa.title;
                child.preview = sa.note;
                child.parent_id = parent.summary.id;
                if (sa.state == SubAgentState::Running) {
                    child.state = ThreadState::Running;
                    child.status = "working";
                } else if (sa.state == SubAgentState::Failed) {
                    child.state = ThreadState::Attention;
                    child.tag = ThreadTag::Failed;
                    child.status = "failed";
                } else if (sa.state == SubAgentState::Blocked) {
                    child.state = ThreadState::Attention;
                    child.tag = ThreadTag::Blocked;
                    child.status = "blocked";
                } else {
                    child.state = ThreadState::Ready;
                    child.tag = ThreadTag::Done;
                    child.status = "done";
                }
                // HANABI_MOCK_ARCHIVED_CHILD=<id>[,<id>]: those children
                // carry the server's archive stamp, so a fixture can
                // prove a fold, a list and a search still find a child
                // the app parks on disk.
                if (const char* spec = std::getenv("HANABI_MOCK_ARCHIVED_CHILD");
                    spec != nullptr) {
                    const std::string ids = std::string(",") + spec + ",";
                    if (ids.find("," + child.id + ",") != std::string::npos)
                        child.server_archived_at_ms = 1700000000000LL;
                }
                out.push_back(std::move(child));
            }
        };
        for (const auto& parent : created_) {
            append(parent);
            if (out.size() == limit) break;
        }
        if (out.size() < limit) {
            const SeedPtr seeds = seed_ptr();
            for (const auto& parent : *seeds) {
                if (is_overridden(parent.summary.id)) continue;
                append(parent);
                if (out.size() == limit) break;
            }
        }
        return Result<std::vector<SessionSummary>>::success(std::move(out));
    }

    // The mock supports replies (this is the demo story): the composer becomes
    // fully functional against it.
    bool supports_send() const override { return true; }
    bool supports_attachments() const override {
        return std::getenv("HANABI_MOCK_NO_ATTACHMENTS") == nullptr;
    }
    // The durable files this mock accepted, served back through the same
    // route the real backend uses. A sent screenshot's local copy is
    // released on purpose, so the thumbnail has to come from here or
    // nowhere -- which is exactly the path that went untested.
    Result<WebReply> fetch_web_image(const std::string& path) override {
        const std::string prefix = "/api/attachments/view?file_id=";
        if (path.rfind(prefix, 0) != 0)
            return Result<WebReply>::failure("not a mock picture route");
        std::lock_guard<std::mutex> lock(stored_files_mutex());
        const std::string id = path.substr(prefix.size());
        if (id == "fixture-shot" && stored_files().count(id) == 0) {
            std::ifstream in("tests/fixtures/attachments/sample.png",
                             std::ios::binary);
            stored_files()[id] = {std::istreambuf_iterator<char>(in),
                                  std::istreambuf_iterator<char>()};
        }
        // The message fixture's picture, generated from its rectangle
        // table (api/message_fixture.h) rather than read from a binary
        // somebody would have to take on faith.
        if (id == hanabi::message_fixture::kImageFileId &&
            stored_files().count(id) == 0)
            stored_files()[id] = hanabi::message_fixture::north_field_png();
        const auto it = stored_files().find(id);
        if (it == stored_files().end() || it->second.empty())
            return Result<WebReply>::failure("no such mock file");
        return Result<WebReply>::success(WebReply{200, it->second});
    }

    // The mock supports steering unconditionally (offline demo) so the
    // steer-vs-send decision in the loader can be exercised without a network.
    bool supports_steer() const override { return true; }

    // The mock reads settings offline (feature #4): a deterministic canned
    // UserSettings so the app can exercise "verify setup" with zero config and
    // no network. Mirrors the real /whoami shape the http adapter maps.
    bool supports_settings() const override { return true; }
    Result<UserSettings> get_settings() override {
        UserSettings s;
        s.ok = true;
        s.user_id = "mock-user@example.invalid";
        s.display_name = "Fixture";
        s.bank_id = "mock-bank";
        s.session_count = static_cast<int64_t>(seed_ptr()->size());
        s.asset_count = 0;
        s.schedule_count = 0;
        s.skill_count = 0;
        s.raw_json =
            R"({"userId":"mock-user@example.invalid","bankId":"mock-bank",)"
            R"("counts":{"sessions":0,"assets":0,"schedules":0,)"
            R"("authoredSkills":0}})";
        return Result<UserSettings>::success(std::move(s));
    }

    // The mock also WRITES settings (zero-config sync target): it simply
    // accepts the pushed UserSettings, stores it in memory, and reports
    // success. This makes the periodic-sync path fully exercisable offline —
    // the web-matches-local story works with no network + no config. The
    // stored copy is inspectable via last_written_settings() for tests.
    bool supports_settings_write() const override { return true; }
    bool update_settings(const UserSettings& s) override {
        last_written_ = s;
        ++write_count_;
        return true;
    }
    // Test/inspection helpers for the in-memory write sink.
    const UserSettings& last_written_settings() const { return last_written_; }
    int settings_write_count() const { return write_count_; }

    // The mock also STREAMS (Phase STREAM): the whole point of the offline demo
    // is a live token-by-token reply with no network. See send_message_streaming
    // and prepare_stream below.
    bool supports_stream() const override { return true; }

    // TEST HOOK — off unless HANABI_MOCK_SEND_FAIL is set, and never true in a
    // normal run. `HANABI_MOCK_SEND_FAIL=N` makes the first N sends (either
    // path) come back as a transport failure, then everything works again.
    //
    // It exists because the offline mock cannot fail, and the one behaviour
    // that only appears on a FAILED send -- the local-first outbox holding the
    // user's prompt and something retrying it -- was therefore unreachable from
    // any test in the repo. That is a large part of why the outbox's read side
    // went unwritten for as long as it did: nothing could exercise it.
    static std::string injected_send_failure() {
        static const int budget = [] {
            const char* v = std::getenv("HANABI_MOCK_SEND_FAIL");
            if (v && std::string_view(v) == "rejected") return 1;
            return (v && *v) ? std::atoi(v) : 0;
        }();
        static int used = 0;
        if (used >= budget) return "";
        ++used;
        return injected_send_rejected()
                   ? "The upload didn't go through: the connection closed "
                     "before the files finished sending, so nothing was "
                     "delivered. Your draft and files are still here."
                   : "mock: injected send failure (HANABI_MOCK_SEND_FAIL)";
    }
    // `=rejected` is the other failure a real upload has: the server
    // answered, or the body never finished leaving, so the loader knows
    // nothing was delivered and hands the draft and files back instead
    // of holding them in the outbox.
    static bool injected_send_rejected() {
        const char* v = std::getenv("HANABI_MOCK_SEND_FAIL");
        return v && std::string_view(v) == "rejected";
    }

    // A streamed reply, split into deterministic word/token chunks so the UI
    // fills in incrementally. Two consumers:    //
    //   * send_message_streaming() (below) drives the whole sequence
    //     synchronously (a Thinking event, then every text chunk as a delta,
    //     then Done with the final Message). This is the pure, testable path:
    //     it proves the chunks reassemble into the exact one-shot reply, with
    //     no timers and no network.
    //
    //   * the LOADER drains whatever the sink has pushed into its shared
    //     queue each frame, so the bubble fills as the worker delivers.
    //     See loader_system.h.
    //
    // The reply text is identical to synth_reply() (the synchronous mock), so a
    // streamed and a non-streamed send read the same — only the DELIVERY
    // differs. Fully generic: no company/product/service name anywhere.
    struct StreamPlan {
        std::string session_id;      // the session the turn was appended to.
        std::vector<std::string> chunks;  // ordered text deltas (concat = text).
        Message final;               // the fully-assembled assistant Message.
        bool ok = false;
        std::string error;
    };

    // Append the User prompt + a synthetic Assistant reply to the session (the
    // same mutation send_message does), then split that reply into ordered text
    // chunks. Returns the plan so the loader can drain chunks per-frame. On an
    // unknown session returns ok=false with an error (never mutates).
    struct OutgoingFacts {
        std::size_t attachments = 0;
        std::string local_id;
    };
    OutgoingFacts pendingFacts_;

    void journal_send(const std::string& session_id, const std::string& text) {
        const OutgoingFacts facts = pendingFacts_;
        pendingFacts_ = {};
        if (!mock_journal::enabled()) return;
        mock_journal::append(mock_journal::Entry{session_id, "hand", text, facts.attachments,
                                                 mock_journal::now_unix_ms(), facts.local_id});
    }

    StreamPlan prepare_stream(const std::string& session_id,
                              const std::string& prompt) {
        StreamPlan plan;
        plan.session_id = session_id;
        Session* target = find_mutable(session_id);
        if (!target) {
            plan.error = "no such session: " + session_id;
            return plan;
        }
        journal_send(session_id, prompt);
        const int64_t now = mock_now();
        const int turn = static_cast<int>(target->messages.size());

        // Durable numeric ids, the reply one past the input: the accepted
        // input the loader hears has to NAME this row, the way a real
        // backend's seq does. It used to hear a made-up count beside a
        // "t2-u4" row, which nothing noticed until a finished stream
        // started owing a refetch -- then reconcile couldn't find the
        // bubble on screen and appended the server's copy under it.
        const std::uint64_t input = next_input() += 2;
        Message user;
        user.id = std::to_string(input);
        user.role = Role::User;
        user.text = prompt;
        user.created_at = now;
        target->messages.push_back(user);

        if (compacts(prompt)) {
            Message marker;
            marker.id = session_id + "-c" + std::to_string(turn + 2);
            marker.role = Role::System;
            marker.kind = EventKind::Compaction;
            marker.text = compaction_summary_of(*target);
            marker.created_at = now + 1;
            target->messages.push_back(std::move(marker));
        }

        Message reply;
        reply.id = std::to_string(input + 1);
        reply.role = Role::Assistant;
        reply.text = synth_reply(prompt);
        reply.created_at = now + 1;
        target->messages.push_back(reply);

        target->summary.updated_at = now + 1;
        target->summary.preview = one_line(reply.text);

        plan.final = reply;
        plan.chunks = split_chunks(reply.text);
        plan.ok = true;
        return plan;
    }

    // Interface streaming path. Drives the sink with the WHOLE reply in order:
    // a Thinking event, every text chunk as a delta, then Done with the final
    // Message. Deterministic, offline, no timers — the per-frame pacing is the
    // loader's concern (via prepare_stream). This synchronous form is what the
    // test exercises to prove the chunks reassemble to the exact reply.
    void send_message_streaming(const std::string& session_id,
                                const std::string& prompt,
                                const StreamSink& sink) override {
        if (const std::string why = injected_send_failure(); !why.empty()) {
            if (injected_send_rejected())
                sink.emit_failure(SendFailureKind::Rejected, why);
            else
                sink.emit_error(why);
            return;
        }
        StreamPlan plan = prepare_stream(session_id, prompt);
        if (!plan.ok) {
            sink.emit_error(plan.error);
            return;
        }
        sink.emit_event(StreamEvent{StreamEventKind::Thinking, ""});
        if (prompt.rfind("show the rich stream", 0) == 0)
            sink.emit_event(StreamEvent{StreamEventKind::ToolCall, "bash"});
        if (const char* ask = std::getenv("HANABI_ASK_DEMO");
            ask != nullptr && std::string_view(ask) == "child")
            sink.emit_event(
                StreamEvent{StreamEventKind::AsksChanged, child_ask_state()});
        {
            // A queued compaction is taken up at this turn's boundary
            // (spec 314): compact_applied consumes the slot, then the
            // compacting signal and the durable marker follow.
            Session* owed = find_mutable(session_id);
            if (owed != nullptr && owed->pending_compaction) {
                const int64_t req = owed->pending_compaction->request;
                owed->pending_compaction.reset();
                sink.emit_event(StreamEvent{StreamEventKind::CompactApplied,
                                            "{\"request\":" + std::to_string(req) + "}"});
                sink.emit_event(StreamEvent{
                    StreamEventKind::Compacting,
                    "{\"started_at_unix_ms\":" + std::to_string(mock_now() * 1000 - 1000) +
                        ",\"output_tokens\":1200}"});
                Message marker;
                marker.id = session_id + "-cq" + std::to_string(req);
                marker.role = Role::System;
                marker.kind = EventKind::Compaction;
                marker.text = compaction_summary_of(*owed);
                marker.created_at = mock_now();
                owed->messages.push_back(marker);
                sink.emit_event(StreamEvent{
                    StreamEventKind::Compacted,
                    compaction_marker_payload(marker.id, marker.text)});
            }
        }
        if (compacts(prompt)) {
            // A summarization round in flight before the reply: the anchor
            // 3m 01s before the fixture clock, the summarizer's reading at
            // 9,900 tokens, so the running divider reads "3m 01s · 9.9k
            // tokens" on a pinned capture. Held open for
            // HANABI_MOCK_COMPACT_HOLD_MS (default 1500) so a reader, or a
            // scripted test, can see the round run; 0 makes it instant.
            sink.emit_event(StreamEvent{
                StreamEventKind::Compacting,
                "{\"started_at_unix_ms\":" +
                    std::to_string(mock_now() * 1000 - 181000) +
                    ",\"output_tokens\":9900}"});
            if (compact_hold_is_latch()) {
                // Held until the test releases it (release_compaction), so a
                // script can look at the running divider for as many frames
                // as it likes and then watch the promotion, with no clock in
                // the loop. Bounded: a latch nobody opens lets go after 30 s
                // so a broken script fails on its assertions, not on a hang.
                const auto deadline = std::chrono::steady_clock::now() +
                                      std::chrono::seconds(30);
                while (!compact_release().load() &&
                       std::chrono::steady_clock::now() < deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                compact_release().store(false);
            } else if (const int hold = compact_hold_ms(); hold > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(hold));
            }
            // The marker prepare_stream appended, by id, so the row the
            // loader lands is the row get_session hands back on a refetch.
            const Session* s = find_mutable(session_id);
            std::string markerId;
            if (s != nullptr)
                for (auto it = s->messages.rbegin(); it != s->messages.rend(); ++it)
                    if (it->kind == EventKind::Compaction) {
                        markerId = it->id;
                        break;
                    }
            sink.emit_event(StreamEvent{
                StreamEventKind::Compacted,
                compaction_marker_payload(
                    markerId, s ? compaction_summary_of(*s) : std::string())});
        }
        // HANABI_MOCK_STREAM_HOLD_AFTER_CHUNKS=<K> holds the worker after K
        // text deltas, with the turn still in flight. A cap on the drain
        // cannot prove the transcript streams -- the old collect-then-replay
        // satisfied one perfectly -- but words on screen while this worker
        // is still waiting can only have arrived live.
        const int holdAfter = [] {
            const char* v = std::getenv("HANABI_MOCK_STREAM_HOLD_AFTER_CHUNKS");
            return v && *v ? std::atoi(v) : -1;
        }();
        if (holdAfter == 0) wait_stream_release();
        int sent = 0;
        for (const auto& c : plan.chunks) {
            sink.emit_delta(c);
            if (++sent == holdAfter) wait_stream_release();
        }
        sink.emit_done(plan.final);
    }

    // HANABI_MOCK_STREAM_HOLD=1: a streamed send stays in flight (its worker
    // waits) until the script says `mock_release_stream` -- so a second send
    // queues deterministically, frame rate aside.
    static std::mutex& stream_hold_mu() {
        static std::mutex m;
        return m;
    }
    static std::condition_variable& stream_hold_cv() {
        static std::condition_variable cv;
        return cv;
    }
    static bool& stream_released() {
        static bool b = false;
        return b;
    }
    static void wait_stream_release() {
        std::unique_lock<std::mutex> hl(stream_hold_mu());
        stream_hold_cv().wait(hl, [] { return stream_released(); });
    }
    static void release_streams() {
        {
            std::lock_guard<std::mutex> lk(stream_hold_mu());
            stream_released() = true;
        }
        stream_hold_cv().notify_all();
    }
    void send_message_streaming(const std::string& session_id,
                                const OutgoingMessage& message,
                                const StreamSink& sink) override {
        // The server knows this turn is running before any hold, the
        // way a real one would. An input for this session queues behind
        // it; an input for any other session needn't.
        begin_turn(session_id);
        bool finished = false;
        struct Turn {
            MockClient& mock;
            const std::string& id;
            bool& finished;
            ~Turn() { if (!finished) mock.end_turn(id, false); }
        } turn{*this, session_id, finished};
        if (const char* h = std::getenv("HANABI_MOCK_STREAM_HOLD"); h != nullptr && *h == '1') {
            wait_stream_release();
        }
        if (message.interrupt()) {
            pendingFacts_ = OutgoingFacts{message.attachments.size(), message.local_id};
            auto result = steer(session_id, message);
            if (!result.ok) sink.emit_error(result.error);
            else {
                sink.emit_accepted(std::stoull(result.value.id) - 1);
                sink.emit_delta(result.value.text);
                sink.emit_done(result.value);
            }
            return;
        }
        StreamSink adapted = sink;
        adapted.on_done = [this, session_id, message, sink,
                           &finished](const Message& final) {
            Session* target = find_mutable(session_id);
            // The reply stands one past its input (prepare_stream), and a
            // compaction marker can sit between them, so the input is
            // found by id rather than by counting back from the tail.
            const std::uint64_t input =
                final.id.empty() ? 1 : std::stoull(final.id) - 1;
            if (target != nullptr)
                for (auto& m : target->messages)
                    if (m.id == std::to_string(input))
                        m.attachments = message.attachments;
            sink.emit_accepted(input);
            finished = true;
            end_turn(session_id, true);
            sink.emit_done(final);
        };
        pendingFacts_ = OutgoingFacts{message.attachments.size(), message.local_id};
        send_message_streaming(session_id, message.text, adapted);
    }

    // Continue a session: append the User prompt AND a synthetic, deterministic
    // Assistant reply to that session's transcript, refresh its updated_at +
    // preview so the sidebar reflects the new activity, and return the
    // assistant Message. Fully offline — the reply is generated locally, never
    // fetched. Works on both composer-created sessions (in `created_`) and the
    // static seed cohort (materialized into `created_` on first reply so the
    // appended turn persists for this run).
    Result<Message> send_message(const std::string& session_id,
                                 const std::string& prompt) override {
        outbound_calls().fetch_add(1);
        if (const std::string why = injected_send_failure(); !why.empty())
            return Result<Message>::failure(why);
        Session* target = find_mutable(session_id);
        if (!target)
            return Result<Message>::failure("no such session: " + session_id);

        const int64_t now = mock_now();
        const int turn = static_cast<int>(target->messages.size());

        // 1) the user's message.
        Message user;
        user.id = session_id + "-u" + std::to_string(turn + 1);
        user.role = Role::User;
        user.text = prompt;
        user.created_at = now;
        target->messages.push_back(user);

        // 2) a synthetic assistant reply. Deterministic, tasteful, and totally
        //    generic — it echoes the ask back so the demo reads naturally,
        //    without naming any product, company, or service.
        Message reply;
        reply.id = session_id + "-a" + std::to_string(turn + 2);
        reply.role = Role::Assistant;
        reply.text = synth_reply(prompt);
        reply.created_at = now + 1;
        target->messages.push_back(reply);

        // 3) reflect the new activity in the summary (sidebar preview + sort).
        target->summary.updated_at = now + 1;
        target->summary.preview = one_line(reply.text);

        return Result<Message>::success(reply);
    }

    Result<Message> send_message(const std::string& session_id,
                                 const OutgoingMessage& message) override {
        pendingFacts_ = OutgoingFacts{message.attachments.size(), message.local_id};
        auto result = send_message(session_id, message.text);
        if (!result.ok) return result;
        Session* target = find_mutable(session_id);
        if (target != nullptr && target->messages.size() >= 2)
            target->messages[target->messages.size() - 2].attachments =
                accepted_attachments(message);
        return result;
    }

    // Steer a "running" agent offline. The mock has no real running turn, so it
    // simply appends the user's steering message + a short "(steering) <msg>"
    // acknowledgement and returns the ack — enough for the loader's steer-vs-
    // send routing to be demonstrated with zero network. Deterministic, no
    // company/product names. Mirrors send_message's mutation + preview refresh.
    Result<Message> steer(const std::string& session_id,
                          const std::string& prompt) override {
        outbound_calls().fetch_add(1);
        Session* target = find_mutable(session_id);
        if (!target)
            return Result<Message>::failure("no such session: " + session_id);

        const int64_t now = mock_now();

        // 1) the user's steering message, under a durable id like any
        // other input (prepare_stream says why).
        const std::uint64_t input = next_input() += 2;
        Message user;
        user.id = std::to_string(input);
        user.role = Role::User;
        user.text = prompt;
        user.created_at = now;
        target->messages.push_back(user);

        // 2) a small steering acknowledgement (distinct from a normal reply so
        //    the offline demo reads as an interrupt/redirect, not a fresh turn).
        Message ack;
        ack.id = std::to_string(input + 1);
        ack.role = Role::Assistant;
        ack.text = "(steering) " + (prompt.empty() ? std::string("acknowledged")
                                                    : prompt);
        ack.created_at = now + 1;
        target->messages.push_back(ack);

        // 3) reflect the new activity in the summary (sidebar preview + sort).
        target->summary.updated_at = now + 1;
        target->summary.preview = one_line(ack.text);

        return Result<Message>::success(ack);
    }

    Result<Message> steer(const std::string& session_id,
                          const OutgoingMessage& message) override {
        pendingFacts_ = OutgoingFacts{message.attachments.size(), message.local_id};
        auto result = steer(session_id, message.text);
        if (!result.ok) return result;
        Session* target = find_mutable(session_id);
        if (target != nullptr && target->messages.size() >= 2)
            target->messages[target->messages.size() - 2].attachments =
                accepted_attachments(message);
        return result;
    }

    bool supports_rename() const override {
        return std::getenv("HANABI_MOCK_NO_RENAME") == nullptr;
    }

    // spec 115 offline. The server's own refusals, in its words: an empty
    // patch, an effort token it does not know, a model this session's
    // harness does not serve (the mock serves the picker's catalog, so an
    // id outside it is "not served"), plus HANABI_MOCK_REFUSE_OPTIONS=<why>
    // to stage a refusal for a script. `null` unsets ONLY the knob it names;
    // the echo is the merged session layer, not the patch -- the reader
    // replaces what it holds from it. Counted as an outbound call so the
    // zero-network receipt stays a receipt.
    bool supports_session_options() const override {
        return std::getenv("HANABI_MOCK_NO_SESSION_OPTIONS") == nullptr;
    }
    // The deployment's menu, offline: one `native` harness row (the mock's
    // sessions are native) whose models are the catalog, or -- for a capture
    // fixture -- HANABI_MOCK_MODELS=a,b,c; the harness default the sessions
    // resolve to is marked `default`; every model's effort menu is the five
    // tokens with "high" the default. HANABI_MOCK_NO_MODEL_MENU stages a
    // backend without the command.
    // "Compact now" offline. The request is QUEUED -- never refused for
    // busyness -- into the session's one pending slot (a fresh request
    // replaces it), and the answer proves SENT only: the receipt is the
    // pending slot on the next get_session, and the next streamed turn takes
    // the slot up (compact_applied -> compacting -> compacted). A keyed
    // repeat while pending is a no-op; a keyed repeat AFTER the compaction
    // ran is answered with the original request and queues nothing (the
    // server's compact_keys discipline). Staging: HANABI_MOCK_NO_COMPACT (a
    // backend without the verb), HANABI_MOCK_COMPACT_REFUSE (a typed refusal),
    // HANABI_MOCK_COMPACT_DROP (the send is swallowed: sent, never queued).
    bool supports_compact() const override {
        return std::getenv("HANABI_MOCK_NO_COMPACT") == nullptr;
    }
    static std::vector<std::string>& compact_keys_seen() {
        static std::vector<std::string> v;
        return v;
    }
    static std::vector<CompactionRequest>& compact_sends() {
        static std::vector<CompactionRequest> v;  // every request that reached the "server"
        return v;
    }
    Result<std::string> compact_session(const std::string& session_id,
                                        const CompactionRequest& request) override {
        if (request.idempotency_key.empty())
            return Result<std::string>::failure("a compaction needs its idempotency key");
        outbound_calls().fetch_add(1);
        compact_sends().push_back(request);
        // HANABI_MOCK_COMPACT_CLOSE: the socket closes inside the silence
        // window -- the frame may or may not have reached the server; the
        // client must say unconfirmed and keep the key.
        if (std::getenv("HANABI_MOCK_COMPACT_CLOSE") != nullptr)
            return Result<std::string>::failure("the connection closed before the compaction was confirmed sent");
        // HANABI_MOCK_COMPACT_SEND_HOLD=latch: the send does not complete until
        // a script's `release_compact_send` -- the worker-latch pattern the
        // compaction round already uses -- so the in-flight state is looked
        // at over real frames, never by a sleep.
        if (compact_send_hold_is_latch()) {
            // The hold is a std::future the script's `release_compact_send`
            // fulfils -- a proper wait, no polling loop, no level to lose:
            // one shared_future per hold, so every worker that begins a hold
            // before the release is woken by the one release, and a release
            // that arrived BEFORE the hold began is already fulfilled (no
            // lost wake). Bounded by the same 30 s.
            compact_send_hold_begun().fetch_add(1);
            std::shared_future<void> gate = compact_send_gate();
            (void)gate.wait_for(std::chrono::seconds(30));
            compact_send_hold_ended().fetch_add(1);
        }
        if (!supports_compact())
            return Result<std::string>::failure("this backend cannot compact a conversation");
        if (std::getenv("HANABI_MOCK_COMPACT_REFUSE") != nullptr)
            return Result<std::string>::refusal("compaction refused: invalid message");
        if (std::getenv("HANABI_MOCK_COMPACT_DROP") != nullptr)
            return Result<std::string>::success(request.idempotency_key);  // sent, lost
        Session* target = find_mutable(session_id);
        if (target == nullptr) return Result<std::string>::failure("no such session: " + session_id);
        auto& seen = compact_keys_seen();
        const bool replay = !request.idempotency_key.empty() &&
                            std::find(seen.begin(), seen.end(), request.idempotency_key) != seen.end();
        if (!replay) {
            seen.push_back(request.idempotency_key);
            PendingCompaction p;
            p.apply = request.apply.empty() ? "after_tool_round" : request.apply;
            p.has_instructions = !request.instructions.empty();
            p.request = static_cast<int64_t>(seen.size());
            target->pending_compaction = p;
            // The server's compact_keys map: key -> the request's seq; it
            // persists after the slot is consumed.
            target->compact_keys[request.idempotency_key] = p.request;
        }
        return Result<std::string>::success(request.idempotency_key);
    }

    bool supports_model_menu() const override {
        return std::getenv("HANABI_MOCK_NO_MODEL_MENU") == nullptr;
    }
    Result<ModelMenu> model_menu() override {
        outbound_calls().fetch_add(1);
        if (!supports_model_menu())
            return Result<ModelMenu>::failure("this backend serves no model menu");
        ModelMenu menu;
        ModelMenuHarness row;
        row.harness = "native";
        row.automatic = true;
        for (const auto& key : served_model_keys()) {
            ModelMenuEntry e;
            e.key = key;
            e.name = hanabi::models::display_name(key);
            e.is_default = key == kMockHarnessDefault;
            e.effort_default = "high";
            e.efforts = {"low", "medium", "high", "xhigh", "max"};
            row.models.push_back(std::move(e));
        }
        menu.harnesses.push_back(std::move(row));
        if (const char* v = std::getenv("HANABI_MOCK_HARNESSES"); v && *v) {
            std::string cur;
            for (const char* c = v;; ++c) {
                if (*c == ',' || *c == '\0') {
                    if (!cur.empty() && cur != "native") {
                        ModelMenuHarness extra;
                        extra.harness = cur;
                        extra.models = menu.harnesses.front().models;
                        menu.harnesses.push_back(std::move(extra));
                    }
                    cur.clear();
                    if (*c == '\0') break;
                } else cur.push_back(*c);
            }
        }
        return Result<ModelMenu>::success(std::move(menu));
    }
    static constexpr const char* kMockHarnessDefault = "claude-opus-5";
    static std::vector<std::string> served_model_keys() {
        std::vector<std::string> out;
        if (const char* v = std::getenv("HANABI_MOCK_MODELS"); v && *v) {
            std::string cur;
            for (const char* c = v;; ++c) {
                if (*c == ',' || *c == '\0') {
                    if (!cur.empty()) out.push_back(cur);
                    cur.clear();
                    if (*c == '\0') break;
                } else {
                    cur.push_back(*c);
                }
            }
            return out;
        }
        for (const auto& m : hanabi::models::all())
            if (m.id != "default") out.emplace_back(m.id);
        return out;
    }
    Result<SessionOptionsEcho> patch_session_options(
        const std::string& session_id, const SessionOptionsPatch& patch) override {
        outbound_calls().fetch_add(1);
        if (patch.empty())
            return Result<SessionOptionsEcho>::refusal("the patch is empty");
        if (const char* why = std::getenv("HANABI_MOCK_REFUSE_OPTIONS"); why && *why)
            return Result<SessionOptionsEcho>::refusal(why);
        Session* target = find_mutable(session_id);
        if (!target)
            return Result<SessionOptionsEcho>::refusal("no such session: " + session_id);
        static constexpr std::string_view kEfforts[] = {"low", "medium", "high",
                                                        "xhigh", "max"};
        if (patch.effort.has_value() && patch.effort->has_value()) {
            bool known = false;
            for (auto e : kEfforts) known = known || e == **patch.effort;
            if (!known)
                return Result<SessionOptionsEcho>::refusal(
                    "unknown effort '" + **patch.effort + "'");
        }
        if (patch.model.has_value() && patch.model->has_value()) {
            bool served = false;
            for (const auto& m : served_model_keys()) served = served || m == **patch.model;
            if (!served)
                return Result<SessionOptionsEcho>::refusal(
                    "model '" + **patch.model + "' is not served by this session's harness");
        }
        // Apply: absent = untouched, null = unset, value = set.
        auto& m = target->model;
        if (patch.model.has_value()) {
            if (patch.model->has_value()) {
                m.requested = **patch.model;
                m.model_pinned = true;
            } else {
                m.requested = m.harness_default;
                m.model_pinned = false;
            }
            m.serving = m.requested;
            m.fallback = false;
        }
        if (patch.effort.has_value())
            m.requested_effort = patch.effort->has_value() ? **patch.effort : std::string();
        if (patch.autocompact_pct.has_value()) {
            if (patch.autocompact_pct->has_value() && !pins::admits_autocompact(**patch.autocompact_pct))
                return Result<SessionOptionsEcho>::refusal(
                    "autocompact_pct " + std::to_string(**patch.autocompact_pct) + " is outside 25..90");
            m.autocompact_pct = patch.autocompact_pct->has_value() ? **patch.autocompact_pct : 0;
        }
        SessionOptionsEcho echo;
        echo.model = m.model_pinned ? m.requested : std::string();
        echo.effort = m.requested_effort;
        echo.autocompact_pct = m.autocompact_pct;
        return Result<SessionOptionsEcho>::success(echo);
    }

    // Rename offline, echo-shaped: the reply carries the title the "server"
    // settled on (trimmed), so the caller applies the echo rather than its own
    // request. Refusals are real refusals — an empty or over-long title comes
    // back as a failure with the reason, which is what the rename modal shows.
    bool supports_halt() const override {
        return std::getenv("HANABI_MOCK_NO_HALT") == nullptr;
    }
    static std::atomic<int>& halt_attempts() {
        static std::atomic<int> n{0};
        return n;
    }
    hanabi::halt::Outcome set_halt_state(const std::string& session_id,
                                         hanabi::halt::Intent intent) override {
        using namespace hanabi::halt;
        ++halt_attempts();
        Outcome out;
        out.intent = intent;
        Session* target = find_mutable(session_id);
        if (!target) {
            out.status = Status::Failed;
            out.detail = "no such session: " + session_id;
            return out;
        }
        if (!target->can_halt || target->access != SessionAccess::Owner) {
            out.status = Status::Failed;
            out.detail = "this connection may not halt or resume this conversation";
            return out;
        }
        const auto observe = [&] {
            return Observation::from_state(session_id, target->halted, target->halted_by,
                                           target->halted_reason);
        };
        out.observed = observe();
        out.observed_fresh = true;
        if (satisfied(intent, out.observed)) {
            out.status = Status::Satisfied;
            out.mark_confirmed = true;
            return out;
        }
        if (out.observed.contained() && intent == Intent::Resume) {
            out.status = Status::Contained;
            out.detail = out.observed.contained_by;
            out.mark_confirmed = true;
            return out;
        }
        if (const char* refuse = std::getenv("HANABI_MOCK_HALT_REFUSE"); refuse && *refuse) {
            out.status = Status::Refused;
            out.detail = std::string_view(refuse) == "frozen_by_operator"
                             ? "halt refused: the session is frozen by an operator"
                             : std::string(refuse);
            return out;
        }
        if (const char* dry = std::getenv("HANABI_MOCK_HALT_NO_ECHO"); dry && *dry) {
            apply_halt(*target, session_id, intent);
            if (std::getenv("HANABI_MOCK_HALT_OBSERVE_LATCH") != nullptr && intent != Intent::Resume)
                halt_observe_armed().store(true);
            out.status = Status::Unconfirmed;
            out.detail = "sent, not confirmed";
            return out;
        }
        apply_halt(*target, session_id, intent);
        if (std::getenv("HANABI_MOCK_HALT_OBSERVE_LATCH") != nullptr && intent != Intent::Resume)
            halt_observe_armed().store(true);
        out.status = Status::Confirmed;
        out.mark_confirmed = false;
        return out;
    }
    static void apply_halt(Session& target, const std::string& id, hanabi::halt::Intent intent) {
        using hanabi::halt::Intent;
        if (intent == Intent::Resume) {
            target.halted = false;
            if (target.halted_by == id) {
                target.halted_by.clear();
                target.halted_reason.clear();
                target.halt_contained = false;
            }
            return;
        }
        target.halted = true;
        if (intent == Intent::HaltSubtree) {
            target.halted_by = id;
            target.halted_reason.clear();
            target.halt_contained = true;
        }
        if (target.summary.state == ThreadState::Running ||
            target.summary.state == ThreadState::Working)
            target.summary.state = ThreadState::Ready;
    }

    bool supports_artifacts() const override { return true; }

    // AGENT MEMORY, in memory: a root with two files and one folder, the
    // write modes honoured exactly (CREATE_ONLY refuses an existing key,
    // UPDATE_ONLY refuses a stale version), so the Settings page's conflict
    // and create paths run offline. HANABI_MOCK_MEMORY_FAIL=1 refuses every
    // call, for the page's error sentence.
    struct MemoryEntry {
        std::string content;
        int version = 1;
    };
    struct MemoryStore {
        std::mutex mu;
        std::map<std::string, std::map<std::string, MemoryEntry>> files;  // folder -> key -> entry
        std::vector<std::string> folders;
        MemoryStore() {
            files[""]["core_memory.md"] = {"# Core memory\n\n- Prefers short replies.\n- Works on Hanabi.\n", 3};
            files[""]["working_preferences.md"] = {"# Working preferences\n\n- Never push.\n", 1};
            files["projects"]["hanabi.md"] = {"# Hanabi\n\nA native client.\n", 2};
            folders = {"projects"};
        }
    };
    static MemoryStore& memory_store() {
        static MemoryStore s;
        return s;
    }
    static bool memory_refused() {
        const char* v = std::getenv("HANABI_MOCK_MEMORY_FAIL");
        return v != nullptr && *v == '1';
    }
    bool supports_memory() const override { return true; }
    // The Companion's reads (api/companion_wire.h), answered from fixtures by
    // the operation the body names: any diff number has two files (D404 is
    // not found), a.cpp has two hunks, any task has a description and two
    // comments. HANABI_MOCK_COMPANION_COMMENTS_FAIL=1 refuses the comments
    // read alone, so the page fails and the card does not.
    bool supports_graphql() const override { return true; }

    // Link previews (HANABI_LINK_PREVIEW_DEMO): three cards in the server's
    // own shapes, decoded by the real decoders; any other id is one this
    // viewer may not see. HANABI_MOCK_LINK_PREVIEW_FAIL=1: nothing answers.
    bool supports_link_previews() const override {
        const char* v = std::getenv("HANABI_LINK_PREVIEW_DEMO");
        return v != nullptr && *v;
    }
    Result<std::optional<link_preview::Card>> fetch_link_preview(const link_preview::Ref& r,
                                                                 int* ttl) override {
        using R = Result<std::optional<link_preview::Card>>;
        namespace lp = link_preview;
        if (const char* f = std::getenv("HANABI_MOCK_LINK_PREVIEW_FAIL"); f != nullptr && *f == '1')
            return R::failure("link preview unreachable");
        if (ttl) *ttl = 3600;
        const auto field = [](const nlohmann::json& data) {
            return nlohmann::json{{"success", true}, {"data", data.dump()}};
        };
        if (r.id == "D123456789")
            return R::success(lp::decode(
                field({{"success", true}, {"link_type", "diff"}, {"ttl_seconds", 3600},
                       {"common_data", {{"title", "[reference] Cmd+click on an artifact opens it on the web"},
                                        {"url", "https://tracker.example.test/D123456789"},
                                        {"authorName", "Ana Lopez"},
                                        {"creationTime", 1781400000}}},
                       {"type_data", {{"status", "NEEDS_REVIEW"}}}}),
                r));
        if (r.id == "T123456789")
            return R::success(lp::decode(
                field({{"success", true}, {"link_type", "task"}, {"ttl_seconds", 3600},
                       {"common_data", {{"title", "Sidebar rows stay single-line"},
                                        {"url", "https://tracker.example.test/T123456789"},
                                        {"authorName", "Ana Lopez"}}},
                       {"type_data", {{"status", "in-progress"}, {"priority", "hi-pri"}}}}),
                r));
        if (r.id == "iss-lgsh")
            return R::success(lp::decode_issue(
                R"({"id":"iss-lgsh","namespace":"hanabi/backend","url":"https://issues.example.test/hanabi/backend/issues/iss-lgsh"})",
                R"({"id":"iss-lgsh","title":"Render issues as cards in the transcript","status":"in_progress","priority":"1","type":"feature"})",
                r));
        return R::success(std::nullopt);
    }
    Result<nlohmann::json> graphql(const std::string& body) override {
        using nlohmann::json;
        const json b = json::parse(body, nullptr, false);
        const std::string doc = b.is_object() ? b.value("query_text", std::string()) : "";
        const json vars = b.is_object() && b.contains("variables") && b["variables"].is_string()
                              ? json::parse(b["variables"].get<std::string>(), nullptr, false)
                              : json::object();
        const auto has = [&](const char* op) { return doc.find(op) != std::string::npos; };
        if (has("session_from_reference(")) {
            // HANABI_MOCK_SHORTCODES=HNB1042:t6,...: the codes this mock
            // resolves; any other is the server's null.
            const std::string ref = vars.is_object() ? vars.value("reference", std::string()) : "";
            std::string sid;
            if (const char* m = std::getenv("HANABI_MOCK_SHORTCODES")) {
                std::string all = m;
                std::size_t at = 0;
                while (at <= all.size()) {
                    const std::size_t comma = all.find(',', at);
                    const std::string pair = all.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
                    const std::size_t colon = pair.find(':');
                    if (colon != std::string::npos && pair.substr(0, colon) == ref) sid = pair.substr(colon + 1);
                    if (comma == std::string::npos) break;
                    at = comma + 1;
                }
            }
            json node = sid.empty() ? json(nullptr) : json{{"session_id", sid}};
            return Result<json>::success(json{{"session_from_reference", node}});
        }
        if (has("query HanabiSessionSpaceIndex(")) {
            // HANABI_MOCK_SPACE_FILING=<sid>:<spaceId>,...: those threads are
            // filed in those Spaces. One filing per page, so a script also
            // walks the cursor. Unset: nothing is filed.
            std::vector<std::pair<std::string, std::string>> filed;
            if (const char* f = std::getenv("HANABI_MOCK_SPACE_FILING"); f != nullptr && *f) {
                std::string all = f;
                std::size_t pos = 0;
                while (pos <= all.size()) {
                    const std::size_t comma = all.find(',', pos);
                    const std::string item = all.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                    if (const auto colon = item.find(':'); colon != std::string::npos)
                        filed.emplace_back(item.substr(0, colon), item.substr(colon + 1));
                    if (comma == std::string::npos) break;
                    pos = comma + 1;
                }
            }
            std::size_t page = 0;
            if (vars.contains("after") && vars["after"].is_string())
                page = static_cast<std::size_t>(std::atoi(vars["after"].get<std::string>().c_str() + 1));
            json sessions = json::array();
            if (page < filed.size())
                sessions.push_back({{"session_id", filed[page].first}, {"space", {{"id", filed[page].second}}}});
            json next = page + 1 < filed.size() ? json("p" + std::to_string(page + 1)) : json();
            return Result<json>::success(
                {{"session_list_for_viewer", {{"sessions", sessions}, {"next_cursor", next}}}});
        }
        if (has("query HanabiSensitiveModeGate")) {
            // HANABI_MOCK_SENSITIVE=1 admits the viewer; otherwise the gate
            // answers null, a refusal.
            const char* v = std::getenv("HANABI_MOCK_SENSITIVE");
            const bool admitted = v != nullptr && *v == '1';
            return Result<json>::success(
                {{"viewer", {{"sensitive_mode", json{{"allowed", admitted}}}}}});
        }
        if (has("query HanabiCompanionDiffFile(")) {
            json hunks = json::array(
                {{{"old_contents", "int total() {\n  return 1;\n}\n"},
                  {"new_contents", "int total() {\n  return 2;\n}\n"},
                  {"new_offset", 10}, {"new_length", 3}},
                 {{"old_contents", "// old tail\n"},
                  {"new_contents", "// new tail\n// one more line\n"},
                  {"new_offset", 80}, {"new_length", 2}}});
            const std::string path = vars.contains("paths") ? vars["paths"][0].get<std::string>() : "";
            return Result<json>::success(
                {{"diff_version",
                  {{"id", vars.value("version", std::string())},
                   {"version_files",
                    {{"nodes", json::array({{{"filename", path},
                                             {"change_type", "TYPE_CHANGE"},
                                             {"comparison_hunks", hunks}}})}}}}}});
        }
        if (has("query HanabiCompanionDiff(")) {
            const std::int64_t n = vars["queryParams"][0]["numbers"][0].get<std::int64_t>();
            json nodes = json::array();
            if (n != 404)
                nodes.push_back(
                    {{"number", n},
                     {"diff_title", "Reconcile harvest with one retry"},
                     {"commit_message", "Summary: retry the reconcile batch once."},
                     {"file_count", 2},
                     {"repository", {{"name", "orchard"}}},
                     {"status_badge", {{"label", "Needs Review"}}},
                     {"latest_visible_version",
                      {{"id", "ver-" + std::to_string(n)},
                       {"number", "7"},
                       {"ordinal_label", {{"abbreviated", "V3"}}},
                       {"version_files",
                        {{"nodes", json::array({{{"filename", "harvest/reconcile.cpp"},
                                                 {"change_type", "TYPE_CHANGE"},
                                                 {"add_lines", 3}, {"delete_lines", 2}},
                                                {{"filename", "harvest/retry.h"},
                                                 {"change_type", "TYPE_ADD"},
                                                 {"add_lines", 12}}})}}}}}});
            return Result<json>::success(
                {{"diff_query", json::array({{{"results", {{"nodes", nodes}}}}})}});
        }
        if (has("query HanabiCompanionTaskComments(")) {
            const char* f = std::getenv("HANABI_MOCK_COMPANION_COMMENTS_FAIL");
            if (f != nullptr && *f == '1') return Result<json>::failure("memory HTTP 500");
            return Result<json>::success(
                {{"task",
                  {{"task_number", vars.value("number", 0)},
                   {"comments",
                    {{"count", 2},
                     {"nodes", json::array({{{"id", "c2"}, {"created_time", mock_now() - 3600},
                                            {"author", {{"name", "Second Reviewer"}}},
                                            {"content", {{"plain_text", "Looks right; ship it."}}}},
                                           {{"id", "c1"}, {"created_time", mock_now() - 86400},
                                            {"author", {{"name", "First Author"}}},
                                            {"content", {{"plain_text", "Filed from the reconcile run."}}}}})}}}}}});
        }
        if (has("query HanabiCompanionTask(")) {
            return Result<json>::success(
                {{"task",
                  {{"task_number", vars.value("number", 0)},
                   {"task_title", "Reconcile batch should retry once"},
                   {"task_priority", "mid"},
                   {"is_closed", false},
                   {"task_progress_status", "In Progress"},
                   {"created_time", mock_now() - 172800},
                   {"updated_time", mock_now() - 3600},
                   {"task_description", {{"text", "Two accounts did not reconcile; retry once before paging."}}},
                   {"task_owner", {{"name", "Pat Owner"}, {"handle", "pat"}}},
                   {"task_creator", {{"name", "Sam Filer"}, {"handle", "sam"}}},
                   {"tags", {{"count", 1}, {"nodes", json::array({{{"name", "harvest"}}})}}},
                   {"subscribers",
                    {{"count", 3},
                     {"nodes", json::array({{{"__typename", "Person"}, {"name", "Pat Owner"}, {"handle", "pat"}},
                                            {{"__typename", "Person"}, {"name", "Rae Reviewer"}, {"handle", "rae"}},
                                            {{"__typename", "Group"}, {"name", "harvest-oncall"}}})}}}}}});
        }
        // HANABI_MOCK_COMPANION_RELATED_FAIL=1 refuses the related read alone.
        if (has("query HanabiCompanionProject(")) {
            const std::string want = vars.value("projectNumber", std::string());
            if (want != "PRJ1234567") return Result<json>::success({{"project", nullptr}});
            return Result<json>::success(
                {{"project",
                  {{"prefixed_number", "PRJ1234567"},
                   {"name", "Harvest reconciliation program"},
                   {"description", {{"markdown", "Reconcile every harvest batch before it commits.\n\nTwo accounts drift each cycle; this closes the gap."}}},
                   {"project_progress_status", "ON_TRACK"},
                   {"priority", "P1"},
                   {"start_date", "2026-09-01"},
                   {"target_date", "2026-12-15"},
                   {"num_closed_tasks", 7},
                   {"num_tasks", 12},
                   {"percent_complete", 58},
                   {"owner", {{"name", "Pat Owner"}, {"handle", "pat"}}},
                   {"teams", {{"nodes", json::array({{{"name", "Orchards"}}, {{"name", "Harvest"}}, {{"name", "Harvest"}}})}}},
                   {"documents",
                    {{"nodes", json::array({{{"name", "Program brief"}, {"url", "https://docs.example.test/brief"}},
                                            {{"name", "Runbook"}, {"url", "https://docs.example.test/runbook"}},
                                            {{"name", "Not a link"}, {"url", "ftp://nope"}}})}}}}}});
        }
        if (has("query HanabiCompanionTaskRelated(")) {
            if (const char* f = std::getenv("HANABI_MOCK_COMPANION_RELATED_FAIL"); f != nullptr && *f == '1')
                return Result<json>::failure("memory HTTP 500");
            const auto task_row = [](int n, const char* title, const char* st, bool closed) {
                return json{{"task_number", n}, {"task_title", title}, {"task_progress_status", st}, {"is_closed", closed}};
            };
            return Result<json>::success(
                {{"task",
                  {{"task_number", vars.value("number", 0)},
                   {"related_diffs",
                    {{"count", 1},
                     {"nodes", json::array({{{"number", 123456789}, {"diff_title", "Retry the reconcile once"},
                                             {"status_badge", {{"label", "Needs Review"}}}}})}}},
                   {"task_parents", {{"count", 1}, {"nodes", json::array({task_row(444, "Harvest ledger cutover", "IN_PROGRESS", false)})}}},
                   {"task_children", {{"count", 0}, {"nodes", json::array()}}},
                   {"subtasks", {{"count", 2},
                                 {"nodes", json::array({task_row(556, "Page only after the retry", "NO_PROGRESS", false),
                                                        task_row(557, "Log the delta", "CLOSED", true)})}}},
                   {"subtask_parent", nullptr}}}});
        }
        return Result<json>::failure("the mock has no fixture for this query");
    }

    // Two Spaces (one pinned) for the @ picker; HANABI_MOCK_SPACES=0 none.
    bool supports_spaces() const override { return true; }
    // The mock server: Spaces, rosters, and what each write stores.
    // HANABI_MOCK_SPACE_ADMIN=0: the viewer administers no Space (controls
    // are not offered). HANABI_MOCK_SPACE_DENY=1: every Space write is refused
    // in the server's words. HANABI_MOCK_SPACE_SENSITIVE=1: Club is sensitive.
    struct MockSpaces {
        std::mutex mu;
        bool seeded = false;
        std::vector<spaces::Space> list;
        std::map<std::string, std::vector<space_manage::Member>> rosters;
        std::vector<std::string> writes;  // "rename <id> <name>", ...
    };
    static MockSpaces& mock_spaces() {
        static MockSpaces m;
        std::lock_guard<std::mutex> lk(m.mu);
        if (!m.seeded) {
            m.seeded = true;
            const char* a = std::getenv("HANABI_MOCK_SPACE_ADMIN");
            const bool admin = !(a != nullptr && *a == '0');
            const char* sen = std::getenv("HANABI_MOCK_SPACE_SENSITIVE");
            spaces::Space club;
            club.id = "1000000000000001";
            club.name = "Club";
            club.emoji = "\xf0\x9f\x90\xa6";
            club.pinned = true;
            club.rank = 0;
            club.visibility = "PRIVATE";
            club.sensitivity = sen != nullptr && *sen == '1' ? "SENSITIVE" : "NON_SENSITIVE";
            club.canAdmin = admin;
            club.myRole = admin ? "ADMIN" : "MEMBER";
            spaces::Space infra;
            infra.id = "2200000000000001";
            infra.name = "Infra notes";
            infra.rank = 3;
            infra.visibility = "PUBLIC";
            infra.myRole = "MEMBER";
            m.list = {club, infra};
            m.rosters["1000000000000001"] = {
                {"n-viewer", "1000000001", "Mock Viewer", admin ? "ADMIN" : "MEMBER"},
                {"n-ana", "100000000000001", "Ana Lopez", "MEMBER"},
                {"n-bot", "", "Space Bot", "MEMBER"},
                {"n-kim", "100000000000002", "Kim Park", "OWNER"}};
            m.rosters["2200000000000001"] = {{"n-viewer", "1000000001", "Mock Viewer", "MEMBER"}};
        }
        return m;
    }
    Result<std::vector<spaces::Space>> list_spaces() override {
        const char* v = std::getenv("HANABI_MOCK_SPACES");
        if (v != nullptr && *v == '0') return Result<std::vector<spaces::Space>>::success({});
        auto& m = mock_spaces();
        std::lock_guard<std::mutex> lk(m.mu);
        return Result<std::vector<spaces::Space>>::success(m.list);
    }
    Result<nlohmann::json> graphql_field(const std::string& body, const char* field) override {
        using nlohmann::json;
        using R = Result<json>;
        const json b = json::parse(body, nullptr, false);
        const std::string doc = b.is_object() ? b.value("query_text", std::string()) : "";
        const json vars = b.is_object() && b.contains("variables") && b["variables"].is_string()
                              ? json::parse(b["variables"].get<std::string>(), nullptr, false)
                              : json::object();
        const std::string f = field;
        auto& m = mock_spaces();
        std::lock_guard<std::mutex> lk(m.mu);
        const auto refuse = [&](const std::string& words) { return R::failure("no data." + f + " (" + words + ")"); };
        if (f == "space_by_id") {
            const std::string id = vars.value("spaceId", std::string());
            const auto it = m.rosters.find(id);
            if (it == m.rosters.end()) return refuse("not found");
            json edges = json::array();
            for (const auto& mem : it->second) {
                json node{{"id", mem.id}, {"name", mem.name}};
                if (!mem.person_id.empty()) node["person_id"] = mem.person_id;
                edges.push_back({{"role", mem.role}, {"node", node}});
            }
            return R::success(json{{"team_members", {{"count", it->second.size()}, {"edges", edges}}}});
        }
        if (f == "viewer")
            return R::success(json{{"user", {{"id", "1000000001"}}}});
        if (f == "people_search") {
            const std::string q = vars.value("query", std::string());
            json nodes = json::array();
            if (q.rfind("Dev", 0) == 0 || q.rfind("dev", 0) == 0)
                nodes.push_back({{"person_id", "100000000000003"}, {"title", "Devon Reyes"}, {"subtitle", "Infra"}});
            return R::success(json{{"results", {{"nodes", nodes}}}});
        }
        // A write.
        const json d = vars.contains("data") ? vars["data"] : json::object();
        if (const char* deny = std::getenv("HANABI_MOCK_SPACE_DENY"); deny != nullptr && *deny == '1')
            return refuse("Only admins of this Space can change it (permission denied)");
        const std::string space = d.value("space_id", d.value("role_space_id", std::string()));
        spaces::Space* s = nullptr;
        for (auto& x : m.list)
            if (x.id == space) s = &x;
        if (s == nullptr) return refuse("not found");
        auto& roster = m.rosters[space];
        if (f == "update_space") {
            std::string name = d.value("name", std::string());
            while (!name.empty() && name.back() == ' ') name.pop_back();  // the server normalizes
            s->name = name;
            m.writes.push_back("rename " + space + " " + name);
            return R::success(json{{"space", {{"id", space}, {"name", name}}}});
        }
        if (f == "set_space_emoji") {
            s->emoji = d.contains("emoji") && d["emoji"].is_string() ? d["emoji"].get<std::string>() : "";
            m.writes.push_back("emoji " + space + " " + (s->emoji.empty() ? "<none>" : s->emoji));
            return R::success(json{{"space", {{"id", space}, {"emoji", s->emoji.empty() ? json() : json(s->emoji)}}}});
        }
        if (f == "set_space_visibility") {
            const std::string v = d.value("visibility", std::string());
            if (s->sensitivity == "SENSITIVE" && v == "PUBLIC") return refuse("A sensitive Space cannot be public");
            s->visibility = v;
            m.writes.push_back("visibility " + space + " " + v);
            return R::success(json{{"space", {{"id", space}, {"visibility", v}}}});
        }
        if (f == "add_space_member") {
            const std::string person_id = d.value("member", std::string());
            roster.push_back({"n-" + person_id, person_id, person_id == "100000000000003" ? "Devon Reyes" : person_id, "MEMBER"});
            m.writes.push_back("add " + space + " " + person_id);
            return R::success(json{{"space", {{"id", space}}}});
        }
        if (f == "remove_space_member") {
            const std::string person_id = d.value("member", std::string());
            roster.erase(std::remove_if(roster.begin(), roster.end(),
                                        [&](const space_manage::Member& x) { return x.person_id == person_id; }),
                         roster.end());
            m.writes.push_back("remove " + space + " " + person_id);
            if (person_id == "1000000001")
                m.list.erase(std::remove_if(m.list.begin(), m.list.end(),
                                            [&](const spaces::Space& x) { return x.id == space; }),
                             m.list.end());
            return R::success(json{{"space", {{"id", space}}}});
        }
        if (f == "set_space_membership") {
            const std::string person_id = d.value("role_member_id", std::string());
            const std::string role = d.value("role", std::string());
            for (auto& x : roster)
                if (x.person_id == person_id) x.role = role;
            m.writes.push_back("role " + space + " " + person_id + " " + role);
            return R::success(json{{"membership", {{"role", role}}}});
        }
        if (f == "archive_space") {
            m.writes.push_back("archive " + space);
            m.list.erase(std::remove_if(m.list.begin(), m.list.end(),
                                        [&](const spaces::Space& x) { return x.id == space; }),
                         m.list.end());
            return R::success(json{{"space", {{"id", space}, {"is_archived", true}}}});
        }
        (void)doc;
        return refuse("unknown field");
    }
    // Photos: Ana and Devon have one (fixture PNGs); everyone else has none,
    // and draws a monogram. HANABI_MOCK_PHOTO_FAIL=1: nothing answers.
    Result<std::string> fetch_person_photo(const std::string& person_id, const std::string&) override {
        if (const char* f = std::getenv("HANABI_MOCK_PHOTO_FAIL"); f != nullptr && *f == '1')
            return Result<std::string>::failure("the picture did not arrive");
        if (person_id == "100000000000001") return Result<std::string>::success("tests/fixtures/people/ana.png");
        if (person_id == "100000000000003") return Result<std::string>::success("tests/fixtures/people/devon.png");
        return Result<std::string>::failure("no picture");
    }
    static std::vector<std::string> space_writes() {
        auto& m = mock_spaces();
        std::lock_guard<std::mutex> lk(m.mu);
        return m.writes;
    }
    Result<memory::Listing> memory_list(const std::string& path) override {
        if (memory_refused()) return Result<memory::Listing>::failure("memory HTTP 503");
        if (!memory::valid_path(path))
            return Result<memory::Listing>::failure("That folder name is not one memory accepts.");
        auto& s = memory_store();
        std::lock_guard<std::mutex> lock(s.mu);
        memory::Listing out;
        out.root = "mock-viewer";
        out.path = path;
        if (auto it = s.files.find(path); it != s.files.end())
            for (const auto& [key, e] : it->second)
                out.files.push_back({key, static_cast<std::int64_t>(e.content.size()), false});
        for (const std::string& d : s.folders)
            if (memory::parent_of(d) == path) out.folders.push_back(d);
        return Result<memory::Listing>::success(std::move(out));
    }
    Result<memory::Document> memory_read(const std::string& path,
                                         const std::string& key) override {
        if (memory_refused()) return Result<memory::Document>::failure("memory HTTP 503");
        auto& s = memory_store();
        std::lock_guard<std::mutex> lock(s.mu);
        const auto f = s.files.find(path);
        if (f == s.files.end() || !f->second.count(key))
            return Result<memory::Document>::failure("no such memory file");
        const MemoryEntry& e = f->second.at(key);
        return Result<memory::Document>::success(
            {key, e.content, "v" + std::to_string(e.version), false});
    }
    Result<memory::Document> memory_write(const std::string& path, const std::string& key,
                                          const std::string& content,
                                          const std::string& version) override {
        if (memory_refused()) return Result<memory::Document>::failure("memory HTTP 503");
        // HANABI_MOCK_MEMORY_WRITE_FAIL=denied|401|403: a write the service
        // refuses for a reason a retry cannot fix.
        if (const char* w = std::getenv("HANABI_MOCK_MEMORY_WRITE_FAIL"); w != nullptr && *w) {
            const std::string kind = w;
            if (kind == "denied")
                return Result<memory::Document>::failure(
                    "no data.memory_write (Permission denied: user None cannot write namespace 'user:1')");
            return Result<memory::Document>::failure("memory HTTP " + kind);
        }
        if (!memory::valid_path(path) || !memory::valid_key(key))
            return Result<memory::Document>::failure("That file name is not one memory accepts.");
        auto& s = memory_store();
        std::lock_guard<std::mutex> lock(s.mu);
        auto& folder = s.files[path];
        auto it = folder.find(key);
        if (version.empty()) {
            if (it != folder.end())
                return Result<memory::Document>::failure("no data.memory_write (MemoryAlreadyExists: " + key + ")");
            folder[key] = {content, 1};
            return Result<memory::Document>::success({key, content, "v1", false});
        }
        if (it == folder.end() || "v" + std::to_string(it->second.version) != version)
            return Result<memory::Document>::failure(
                "no data.memory_write (VersionConflict: memory was modified since the caller last read it)");
        it->second.content = content;
        ++it->second.version;
        return Result<memory::Document>::success(
            {key, content, "v" + std::to_string(it->second.version), false});
    }

    bool supports_inbox_state() const override {
        const char* k = std::getenv("HANABI_MOCK_INBOX_GET");
        return !(k && std::string_view(k) == "off");
    }
    Result<InboxStateRead> read_inbox_state() override {
        ++inbox_gets();
        InboxStateRead out;
        const char* k = std::getenv("HANABI_MOCK_INBOX_GET");
        if (k && std::string_view(k) == "login") {
            out.http_status = 200;
            out.body = "<!doctype html><title>Log in</title>";
            out.signed_out = true;
            return Result<InboxStateRead>::success(std::move(out));
        }
        if (k && std::string_view(k) == "500") {
            out.http_status = 500;
            return Result<InboxStateRead>{false, std::move(out), "inbox state HTTP 500", false};
        }
        seed_snoozes_once();
        std::lock_guard<std::mutex> lk(inbox_mu());
        nlohmann::json snoozes = nlohmann::json::object();
        for (const auto& [id, s] : snoozes_())
            snoozes[id] = {{"snoozedAt", s.first}, {"snoozedUntil", s.second}};
        nlohmann::json body = {{"read", nlohmann::json::array()},
                               {"archived", nlohmann::json::array()},
                               {"starred", nlohmann::json::array()},
                               {"lastSeenAt", nlohmann::json::object()},
                               {"snoozes", snoozes}};
        out.http_status = 200;
        out.body = body.dump();
        return Result<InboxStateRead>::success(std::move(out));
    }
    Result<InboxStateWrite> write_read(const std::string& session_id) override {
        outbound_calls().fetch_add(1);
        if (mock_journal::enabled())
            mock_journal::append(mock_journal::Entry{session_id, "read", "", 0, 0, ""});
        InboxStateWrite out;
        if (bulk_fails(session_id)) {
            out.http_status = 500;
            return Result<InboxStateWrite>{false, std::move(out), "read write HTTP 500", false};
        }
        out.http_status = 200;
        out.body = R"({"ok":true})";
        return Result<InboxStateWrite>::success(std::move(out));
    }
    Result<InboxStateWrite> write_unread(const std::string& session_id) override {
        outbound_calls().fetch_add(1);
        if (mock_journal::enabled())
            mock_journal::append(mock_journal::Entry{session_id, "unread", "", 0, 0, ""});
        InboxStateWrite out;
        if (bulk_fails(session_id)) {
            out.http_status = 500;
            return Result<InboxStateWrite>{false, std::move(out), "unread write HTTP 500", false};
        }
        out.http_status = 200;
        out.body = R"({"ok":true})";
        return Result<InboxStateWrite>::success(std::move(out));
    }
    static bool bulk_fails(const std::string& session_id) {
        const char* k = std::getenv("HANABI_MOCK_BULK_FAIL");
        if (k == nullptr || *k == 0) return false;
        const std::string list = std::string(",") + k + ",";
        return list.find("," + session_id + ",") != std::string::npos;
    }
    Result<InboxStateWrite> write_snooze(const std::string& session_id,
                                         std::optional<int64_t> snoozed_until_sec) override {
        outbound_calls().fetch_add(1);
        InboxStateWrite out;
        const int nth = ++inbox_posts();
        const char* k = std::getenv("HANABI_MOCK_INBOX_POST");
        const std::string_view knob = k ? std::string_view(k) : std::string_view();
        if (nth == 1 && !knob.empty()) {
            if (knob == "drop") return Result<InboxStateWrite>::failure("inbox state unreachable: connection reset");
            if (knob == "400" || knob == "403" || knob == "409") {
                out.http_status = std::atoi(k);
                out.body = knob == "400" ? R"({"error":"snoozedUntil out of range"})"
                         : knob == "403" ? R"({"error":"missing csrf"})"
                                         : R"({"error":"too many snoozes"})";
                return Result<InboxStateWrite>{false, std::move(out), "snooze write HTTP " + std::string(knob), false};
            }
            if (knob == "noecho") {
                out.http_status = 200;
                out.body = R"({"ok":true})";
                return Result<InboxStateWrite>::success(std::move(out));
            }
        }
        seed_snoozes_once();
        std::lock_guard<std::mutex> lk(inbox_mu());
        const int64_t now = mock_now();
        nlohmann::json echo = {{"ok", true}};
        if (snoozed_until_sec) {
            snoozes_()[session_id] = {now, *snoozed_until_sec};
            echo["snoozedAt"] = now;
            echo["snoozedUntil"] = *snoozed_until_sec;
        } else {
            snoozes_().erase(session_id);
            echo["snoozedAt"] = nullptr;
            echo["snoozedUntil"] = nullptr;
        }
        out.http_status = 200;
        out.body = echo.dump();
        return Result<InboxStateWrite>::success(std::move(out));
    }
    static std::atomic<int>& inbox_gets() { static std::atomic<int> n{0}; return n; }
    static std::atomic<int>& inbox_posts() { static std::atomic<int> n{0}; return n; }
    static std::map<std::string, std::pair<int64_t, int64_t>>& snoozes_() {
        static std::map<std::string, std::pair<int64_t, int64_t>> m;
        return m;
    }
    static std::mutex& inbox_mu() { static std::mutex m; return m; }
    static void seed_snoozes_once() {
        static bool seeded = false;
        std::lock_guard<std::mutex> lk(inbox_mu());
        if (seeded) return;
        seeded = true;
        const char* v = std::getenv("HANABI_MOCK_SNOOZES");
        if (!v || !*v) return;
        std::string_view rest(v);
        while (!rest.empty()) {
            const auto comma = rest.find(',');
            std::string_view item = rest.substr(0, comma);
            rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
            const auto c1 = item.find(':');
            if (c1 == std::string_view::npos) continue;
            const std::string id(item.substr(0, c1));
            std::string_view tail = item.substr(c1 + 1);
            const auto c2 = tail.find(':');
            const int64_t until = std::atoll(std::string(tail.substr(0, c2)).c_str());
            const int64_t at = c2 == std::string_view::npos ? until - 3600
                                                            : std::atoll(std::string(tail.substr(c2 + 1)).c_str());
            snoozes_()[id] = {at, until};
        }
    }
    static std::atomic<int>& artifact_fetches() {
        static std::atomic<int> n{0};
        return n;
    }
    // The demo artifacts, one table for the preview read and the download
    // so the two can't serve different files under one name. The declared
    // types are production's, not the files': Markdown arrives text/plain
    // and a page arrives coerced to octet-stream, because a fixture that
    // declares itself correctly would test a client nobody runs.
    struct ArtifactFixture {
        const char* id;
        const char* path;  // empty for the two generated reports
        const char* media_type;
        const char* file_name;
    };
    static const ArtifactFixture* artifact_fixture(const std::string& id) {
        static constexpr ArtifactFixture kFixtures[] = {
            {"art-chart", kArtifactDemoImage, "image/png", "price-rows.png"},
            {"art-clip", kArtifactDemoAudio, "audio/wav", "approval-note.wav"},
            {"art-table", kArtifactDemoTable, "text/csv", "rows.csv"},
            {"art-bundle", kArtifactDemoArchive, "application/zip", "bundle.zip"},
            {"art-report", kArtifactDemoReport, "text/plain", "report.md"},
            {"art-code", kArtifactDemoCode, "text/plain", "reconcile.py"},
            {"art-notes", kArtifactDemoNotes, "text/plain", "notes.txt"},
            {"art-json", kArtifactDemoJson, "text/plain", "rows.json"},
            {"art-notebook", kArtifactDemoNotebook, "text/plain", "analysis.ipynb"},
            {"art-decision", kArtifactDemoDecision, "text/plain", "decision.json"},
            {"art-page", kArtifactDemoPage, "application/octet-stream", "page.html"},
            {"art-pdf", kArtifactDemoPdf, "application/octet-stream", "paper.pdf"},
            {"art-video", kArtifactDemoVideo, "application/octet-stream", "demo.mp4"},
            {"art-db", kArtifactDemoDb, "application/octet-stream", "shadow.db"},
            {"art-long", "", "text/plain", "long-report.md"},
            {"art-big", "", "text/plain", "big-report.md"},
        };
        for (const auto& f : kFixtures)
            if (id == f.id) return &f;
        return nullptr;
    }
    // A report long enough to page: three needles, one per page or so, so
    // find has somewhere to go that scrolling alone wouldn't reach. Built
    // rather than committed, because 90 KB of repeated sections in the tree
    // would teach nobody anything the generator doesn't say shorter.
    static std::string long_report() {
        std::string out = "# Long shadow report\n\n";
        for (int section = 1; section <= 60; ++section) {
            out += "## Batch " + std::to_string(section) + "\n\n";
            for (int line = 0; line < 18; ++line)
                out += "Batch " + std::to_string(section) + " reconciled its accounts against "
                       "the ledger, and the largest difference stayed inside tolerance.\n";
            if (section == 2 || section == 30 || section == 58)
                out += "\nThe zebra needle for batch " + std::to_string(section) +
                       " sits here, where find has to bring its page.\n";
            out += "\n";
        }
        return out;
    }
    static std::string fixture_bytes(const ArtifactFixture& f) {
        if (std::string(f.id) == "art-long" || std::string(f.id) == "art-big")
            return long_report();
        FILE* in = std::fopen(f.path, "rb");
        if (!in) return {};
        std::string bytes;
        char buf[8192];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, in)) > 0;)
            bytes.append(buf, n);
        std::fclose(in);
        return bytes;
    }
    Result<ArtifactContent> fetch_artifact(const std::string&,
                                           const ArtifactRef& ref) override {
        ++artifact_fetches();
        const ArtifactFixture* fixture = artifact_fixture(ref.id);
        if (!fixture)
            return Result<ArtifactContent>::failure("no such artifact: " + ref.id);
        // Artifact rows fetch on separate workers, and a transcript can
        // launch an image and audio together. The fail-once set needs the
        // same lock every other shared mock table has; concurrent inserts
        // here were undefined behaviour, not a timing allowance.
        static std::set<std::string> failedOnce;
        static std::mutex failedOnceMu;
        const char* st = std::getenv("HANABI_MOCK_ARTIFACT_FAIL_ONCE");
        bool failThis = false;
        if (st && *st) {
            std::lock_guard<std::mutex> lock(failedOnceMu);
            failThis = failedOnce.insert(ref.id).second;
        }
        if (failThis) {
            auto r = Result<ArtifactContent>::failure(
                "The artifact read answered " + std::string(st) + ".");
            r.value.http_status = std::atoi(st);
            return r;
        }
        ArtifactContent out;
        out.bytes = fixture_bytes(*fixture);
        if (out.bytes.empty())
            return Result<ArtifactContent>::failure("fixture missing: " +
                                                    std::string(fixture->path));
        out.media_type = fixture->media_type;
        out.file_name = fixture->file_name;
        if (ref.id == "art-big") {
            // The read a 42 MB report gets: a prefix, and the size of the
            // whole thing. The bytes here are the long report rather than
            // 32 MB of filler, because what the UI must do with a prefix
            // doesn't change with its weight.
            out.truncated = true;
            out.total_bytes = 42ull * 1024 * 1024;
        }
        return Result<ArtifactContent>::success(std::move(out));
    }
    Result<std::uint64_t> download_artifact(const std::string&, const ArtifactRef& ref,
                                            const std::string& dest) override {
        const ArtifactFixture* fixture = artifact_fixture(ref.id);
        if (!fixture) return Result<std::uint64_t>::failure("no such artifact: " + ref.id);
        if (const char* fail = std::getenv("HANABI_MOCK_ARTIFACT_DOWNLOAD_FAIL");
            fail != nullptr && *fail)
            return Result<std::uint64_t>::failure("The artifact read answered 500.");
        const std::string bytes = fixture_bytes(*fixture);
        FILE* out = std::fopen(dest.c_str(), "wb");
        if (!out) return Result<std::uint64_t>::failure("That folder couldn't be written to.");
        // Chunked like the real one, so a test isn't asserting a mock that
        // writes in one go where the client streams.
        std::size_t at = 0;
        while (at < bytes.size()) {
            const std::size_t n = std::min<std::size_t>(8192, bytes.size() - at);
            if (std::fwrite(bytes.data() + at, 1, n, out) != n) {
                std::fclose(out);
                std::remove(dest.c_str());
                return Result<std::uint64_t>::failure("The download stopped before it finished.");
            }
            at += n;
        }
        std::fclose(out);
        return Result<std::uint64_t>::success(bytes.size());
    }

    // The server's queue, offline. The mock holds it on the session the
    // way the attach snapshot does, so the composer reads one model in
    // both worlds and a local list can't pass a script by accident.
    // HANABI_MOCK_QUEUE_FAIL refuses ops; a turn finishing applies what's
    // held, and a held edit isn't there to apply because editing took it
    // off the queue first. An input for a session with no turn running
    // starts one, because that's what the journal command does: queuing
    // it until some later turn happened to finish would make the mock
    // the only backend where an idle send can sit forever.
    bool supports_server_queue() const override { return true; }
    static std::mutex& queue_mu() { static std::mutex m; return m; }
    static std::uint64_t& next_input() { static std::uint64_t n = 900000; return n; }
    static std::vector<std::string>& queue_writes() {
        static std::vector<std::string> v; return v;
    }
    void apply_queued(Session& target, QueuedInput row) {
        Message user;
        user.id = std::to_string(row.input);
        user.role = Role::User;
        user.text = row.text;
        user.attachments = row.files;
        user.created_at = mock_now();
        target.messages.push_back(std::move(user));
        Message reply;
        reply.id = std::to_string(row.input + 1);
        reply.role = Role::Assistant;
        reply.text = synth_reply(row.text);
        reply.created_at = mock_now() + 1;
        target.messages.push_back(std::move(reply));
        target.summary.preview = one_line(target.messages.back().text);
    }
    void drain_queue(const std::string& session_id) {
        Session* target = find_mutable(session_id);
        if (target == nullptr) return;
        auto held = std::move(target->queue);
        target->queue.clear();
        for (auto& row : held) apply_queued(*target, std::move(row));
    }
    void begin_turn(const std::string& session_id) {
        std::lock_guard<std::mutex> lock(queue_mu());
        ++turnsInFlight_[session_id];
    }
    // One lock across letting the turn go and applying its queue, so an
    // input can't slip between them and overtake what's already held.
    void end_turn(const std::string& session_id, bool drain) {
        std::lock_guard<std::mutex> lock(queue_mu());
        if (auto it = turnsInFlight_.find(session_id);
            it != turnsInFlight_.end() && --it->second <= 0)
            turnsInFlight_.erase(it);
        if (drain) drain_queue(session_id);
    }
    Result<std::uint64_t> send_input(const std::string& session_id,
                                     const OutgoingMessage& message) override {
        std::lock_guard<std::mutex> lock(queue_mu());
        if (std::getenv("HANABI_MOCK_QUEUE_FAIL") != nullptr)
            return Result<std::uint64_t>::failure("mock: the queue refused it");
        Session* target = find_mutable(session_id);
        if (target == nullptr)
            return Result<std::uint64_t>::failure("no such session: " + session_id);
        outbound_calls().fetch_add(1);
        pendingFacts_ = OutgoingFacts{message.attachments.size(), message.local_id};
        journal_send(session_id, message.text);
        const std::uint64_t id = next_input() += 2;
        QueuedInput row;
        row.input = id;
        row.text = message.text;
        row.full_text = true;
        row.apply = message.apply;
        row.files = accepted_attachments(message);
        target->queue.push_back(std::move(row));
        target->queue_known = true;
        queue_writes().push_back("input " + std::string(apply_wire(message.apply)) +
                                 " " + message.text);
        const bool running =
            turnsInFlight_.count(session_id) != 0 ||
            target->summary.state == ThreadState::Running ||
            target->summary.state == ThreadState::Working;
        // Draining rather than applying just this row keeps anything an
        // earlier failure left held in front of it.
        if (!running) drain_queue(session_id);
        return Result<std::uint64_t>::success(id);
    }
    Result<std::string> queue_op(const std::string& session_id, QueueOpKind op,
                                 std::uint64_t input,
                                 const std::string& text = "") override {
        std::lock_guard<std::mutex> lock(queue_mu());
        if (std::getenv("HANABI_MOCK_QUEUE_FAIL") != nullptr)
            return Result<std::string>::failure("mock: the queue refused it");
        Session* target = find_mutable(session_id);
        if (target == nullptr) return Result<std::string>::failure("no such session");
        const auto it = std::find_if(target->queue.begin(), target->queue.end(),
                                     [&](const QueuedInput& q) { return q.input == input; });
        if (it == target->queue.end()) return Result<std::string>::success("gone");
        queue_writes().push_back(std::string(op == QueueOpKind::Deliver ? "deliver_queued"
                                             : op == QueueOpKind::Remove ? "remove_queued"
                                                                          : "edit_queued") +
                                 " " + std::to_string(input));
        if (op == QueueOpKind::Edit) {
            it->text = text;
        } else {
            QueuedInput row = *it;
            target->queue.erase(it);
            if (op == QueueOpKind::Deliver) apply_queued(*target, std::move(row));
            else target->dropped_inputs.push_back(input);
        }
        return Result<std::string>::success("done");
    }
    Result<std::vector<SkillCatalogEntry>> skill_catalog(
        const std::string& session_id) override {
        (void)session_id;
        if (std::getenv("HANABI_MOCK_NO_SKILLS") != nullptr)
            return Result<std::vector<SkillCatalogEntry>>::refusal("no session catalog");
        if (std::getenv("HANABI_MOCK_SKILLS_FAIL") != nullptr)
            return Result<std::vector<SkillCatalogEntry>>::failure("the catalog did not arrive");
        return Result<std::vector<SkillCatalogEntry>>::success({
            {"skill", "code-review", "Review the change in front of you", "<what to look at>"},
            {"skill", "design-crit", "Critique a screen against the design lens", ""},
            {"command", "ship-check", "Run this workspace's ship checks", "<target>"},
        });
    }
    Result<std::string> switch_to_sensitive(const std::string& session_id) override {
        Session* target = find_mutable(session_id);
        if (target == nullptr) return Result<std::string>::failure("no such session");
        target->summary.control_modes = {"sensitive"};
        queue_writes().push_back("switch_control_mode sensitive");
        return Result<std::string>::success("sensitive");
    }
    Result<std::string> exec_clear(const std::string& session_id,
                                   const OutgoingMessage& message) override {
        std::lock_guard<std::mutex> lock(queue_mu());
        Session* target = find_mutable(session_id);
        if (target == nullptr) return Result<std::string>::failure("no such session");
        queue_writes().push_back("exec clear_context " + message.text);
        Message divider;
        divider.id = std::to_string(next_input() += 2);
        divider.role = Role::System;
        divider.kind = EventKind::Status;
        divider.subtitle = "cleared";
        divider.text = "Conversation cleared \xe2\x80\x94 the transcript stays";
        divider.created_at = mock_now();
        target->messages.push_back(std::move(divider));
        QueuedInput seed;
        seed.input = next_input() += 2;
        seed.text = message.text;
        seed.full_text = true;
        apply_queued(*target, std::move(seed));
        return Result<std::string>::success("cleared");
    }

    bool supports_interrupt() const override { return true; }
    // The mock's stop: the thread's state leaves Running. Enough for the
    // composer to show what Stop does and for a script to assert it.
    Result<std::string> interrupt_session(const std::string& session_id) override {
        Session* target = find_mutable(session_id);
        if (!target)
            return Result<std::string>::failure("no such session: " + session_id);
        if (target->summary.state != ThreadState::Running &&
            target->summary.state != ThreadState::Working && target->queue.empty())
            return Result<std::string>::failure("nothing is running");
        target->summary.state = ThreadState::Ready;
        drain_queue(session_id);
        if (!target->messages.empty() && target->messages.back().run_outcome.empty())
            target->messages.back().run_outcome = "interrupted";
        return Result<std::string>::success("interrupt sent");
    }

    Result<std::string> rename_session(const std::string& session_id,
                                       const std::string& title) override {
        Session* target = find_mutable(session_id);
        if (!target)
            return Result<std::string>::failure("no such session: " +
                                                session_id);
        const std::string settled = one_line(trimmed(title));
        if (settled.empty())
            return Result<std::string>::failure("title cannot be empty");
        if (settled.size() > kMaxTitleChars)
            return Result<std::string>::failure(
                "title is too long (max " + std::to_string(kMaxTitleChars) +
                " characters)");
        target->summary.title = settled;
        return Result<std::string>::success(settled);
    }

    // Test seam: let a latched compaction round (HANABI_MOCK_COMPACT_HOLD_MS=
    // latch) finish. Safe to call when none is held.
    static void release_compaction() { compact_release().store(true); }
    static void release_halt_observe() { halt_observe_release().store(true); }
    // Release every held send from now on; a new hold re-arms by calling
    // `arm_compact_send_hold` (the script's next press does that through the
    // e2e verb `hold_compact_send`; the default hold is armed at startup).
    // One promise per hold: `release_compact_send` fulfils it (idempotent);
    // `arm_compact_send_hold` (the e2e verb `hold_compact_send`) replaces it
    // with a fresh unfulfilled one for the next send. Workers take a
    // shared_future copy under the lock so a re-arm never strands one.
    static std::mutex& compact_gate_mu() {
        static std::mutex m;
        return m;
    }
    static std::shared_ptr<std::promise<void>>& compact_gate_promise() {
        static std::shared_ptr<std::promise<void>> p = std::make_shared<std::promise<void>>();
        return p;
    }
    static std::shared_ptr<std::shared_future<void>>& compact_gate_future() {
        static std::shared_ptr<std::shared_future<void>> f =
            std::make_shared<std::shared_future<void>>(compact_gate_promise()->get_future().share());
        return f;
    }
    static std::shared_future<void> compact_send_gate() {
        std::lock_guard<std::mutex> lock(compact_gate_mu());
        return *compact_gate_future();
    }
    static void release_compact_send() {
        std::lock_guard<std::mutex> lock(compact_gate_mu());
        compact_send_release().store(true);
        try {
            compact_gate_promise()->set_value();
        } catch (const std::future_error&) {
            // already released for this hold: a level, idempotent
        }
    }
    static void arm_compact_send_hold() {
        std::lock_guard<std::mutex> lock(compact_gate_mu());
        compact_send_release().store(false);
        compact_gate_promise() = std::make_shared<std::promise<void>>();
        compact_gate_future() =
            std::make_shared<std::shared_future<void>>(compact_gate_promise()->get_future().share());
    }
    static std::atomic<int>& compact_send_hold_begun() {
        static std::atomic<int> n{0};
        return n;
    }
    static std::atomic<int>& compact_send_hold_ended() {
        static std::atomic<int> n{0};
        return n;
    }
    static bool compact_send_hold_is_latch() {
        static const bool latch = [] {
            const char* v = std::getenv("HANABI_MOCK_COMPACT_SEND_HOLD");
            return v != nullptr && std::string_view(v) == "latch";
        }();
        return latch;
    }
    static std::atomic<bool>& compact_send_release() {
        static std::atomic<bool> flag{false};
        return flag;
    }

    struct SeedFootprint {
        mock_scale::Totals totals;
        long rss_delta_kb = -1;
        int scale = 1;
        double build_ms = 0.0;
    };
    static SeedFootprint& seed_footprint() {
        static SeedFootprint fp;
        return fp;
    }
    using RssReader = long (*)();
    static RssReader& seed_rss_reader() {
        static RssReader r = nullptr;
        return r;
    }

  private:
    static std::map<std::string, std::string>& stored_files() {
        static std::map<std::string, std::string> files;
        return files;
    }
    static std::mutex& stored_files_mutex() {
        static std::mutex mu;
        return mu;
    }
    static std::vector<Attachment> accepted_attachments(
        const OutgoingMessage& message) {
        std::vector<Attachment> stored = message.attachments;
        static std::atomic<std::uint64_t> next{1};
        for (auto& attachment : stored) {
            if (attachment.file_id.empty())
                attachment.file_id =
                    "mock-" + std::to_string(next.fetch_add(1));
            if (!attachment.path.empty()) {
                std::ifstream in(attachment.path, std::ios::binary);
                const std::string body{std::istreambuf_iterator<char>(in),
                                       std::istreambuf_iterator<char>()};
                if (!body.empty()) {
                    std::lock_guard<std::mutex> lock(stored_files_mutex());
                    stored_files()[attachment.file_id] = body;
                }
            }
            attachment.path.clear();
        }
        return stored;
    }

    static constexpr size_t kMaxTitleChars = 120;

    static std::string trimmed(const std::string& s) {
        const auto is_space = [](unsigned char c) {
            return c == ' ' || c == '\t' || c == '\n' || c == '\r';
        };
        size_t b = 0;
        size_t e = s.size();
        while (b < e && is_space(static_cast<unsigned char>(s[b]))) ++b;
        while (e > b && is_space(static_cast<unsigned char>(s[e - 1]))) --e;
        return s.substr(b, e - b);
    }

    // The t1 fixture's summary: a digest of the four rows above the marker.
    static constexpr const char* kArtifactDemoImage =
        "tests/fixtures/artifacts/chart.png";
    static constexpr const char* kArtifactDemoAudio =
        "tests/fixtures/artifacts/clip.wav";
    static constexpr const char* kArtifactDemoTable =
        "tests/fixtures/artifacts/rows.csv";
    static constexpr const char* kArtifactDemoArchive =
        "tests/fixtures/artifacts/bundle.zip";
    static constexpr const char* kArtifactDemoReport = "tests/fixtures/artifacts/report.md";
    static constexpr const char* kArtifactDemoCode = "tests/fixtures/artifacts/reconcile.py";
    static constexpr const char* kArtifactDemoNotes = "tests/fixtures/artifacts/notes.txt";
    static constexpr const char* kArtifactDemoJson = "tests/fixtures/artifacts/rows.json";
    static constexpr const char* kArtifactDemoNotebook = "tests/fixtures/artifacts/analysis.ipynb";
    static constexpr const char* kArtifactDemoDecision = "tests/fixtures/artifacts/decision.json";
    static constexpr const char* kArtifactDemoPage = "tests/fixtures/artifacts/page.html";
    static constexpr const char* kArtifactDemoPdf = "tests/fixtures/artifacts/paper.pdf";
    static constexpr const char* kArtifactDemoVideo = "tests/fixtures/artifacts/demo.mp4";
    static constexpr const char* kArtifactDemoDb = "tests/fixtures/artifacts/shadow.db";

    static std::uint64_t file_size_or_zero(const char* path) {
        FILE* f = std::fopen(path, "rb");
        if (!f) return 0;
        std::fseek(f, 0, SEEK_END);
        const long n = std::ftell(f);
        std::fclose(f);
        return n < 0 ? 0 : static_cast<std::uint64_t>(n);
    }

    static Message artifact_demo_row(const char* id, const char* artifact_id,
                                     const char* name, const char* mime,
                                     const char* fixture, bool resolved,
                                     int64_t created_at) {
        Message m;
        m.id = id;
        m.role = Role::System;
        m.kind = EventKind::Artifact;
        m.subtitle = name;
        m.created_at = created_at;
        m.artifact_mut().id = artifact_id;
        m.artifact_mut().version = "v1";
        m.artifact_mut().file = name;
        m.artifact_mut().media_type = mime;
        m.artifact_mut().size_bytes = file_size_or_zero(fixture);
        if (resolved) m.artifact_mut().local_path = fixture;
        m.text = std::string(mime) + "  \xc2\xb7  " +
                 std::to_string(m.artifact().size_bytes / 1024) + " KB";
        return m;
    }

    static constexpr const char* kCompactDemoSummary =
        "Task: land the orchard watering config once CI is green. The config "
        "diff D948120 adds Row 1/2/3 water levels; the shadow comparison over "
        "4,812 accounts matched within tolerance (max delta 0.3%). CI is green "
        "and nothing else blocks; landing waits on approval.";

    // A prompt that begins "compact" asks the mock for a compaction round
    // before its reply -- the one way to see the running divider offline.
    static bool compacts(const std::string& prompt) {
        std::string p = trimmed(prompt);
        std::transform(p.begin(), p.end(), p.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        return p.rfind("compact", 0) == 0;
    }
    // HANABI_MOCK_COMPACT_HOLD_MS: how long the round stays open. A number is
    // milliseconds on the worker's own clock (1500 unset, 0 instant);
    // `latch` holds it until release_compaction() -- the e2e command of the
    // same name -- flips the flag, which is how a scripted test observes the
    // running row and then the promotion without a clock in the loop.
    static int compact_hold_ms() {
        static const int hold = [] {
            const char* v = std::getenv("HANABI_MOCK_COMPACT_HOLD_MS");
            if (v == nullptr || *v == '\0') return 1500;
            if (std::string_view(v) == "latch") return 0;
            const int n = std::atoi(v);
            return n < 0 ? 0 : n;
        }();
        return hold;
    }
    static bool compact_hold_is_latch() {
        static const bool latch = [] {
            const char* v = std::getenv("HANABI_MOCK_COMPACT_HOLD_MS");
            return v != nullptr && std::string_view(v) == "latch";
        }();
        return latch;
    }
    static std::atomic<bool>& compact_release() {
        static std::atomic<bool> flag{false};
        return flag;
    }
    static std::atomic<bool>& halt_observe_armed() {
        static std::atomic<bool> flag{false};
        return flag;
    }
    static std::atomic<bool>& halt_observe_release() {
        static std::atomic<bool> flag{false};
        return flag;
    }

    // The Compacted payload's shape, shared with the real adapter:
    // {"id":"<row id>","summary":"..."} with the strings JSON-escaped.
    static std::string json_string(const std::string& in) {
        std::string out = "\"";
        for (unsigned char c : in) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char buf[8];
                        std::snprintf(buf, sizeof buf, "\\u%04x", c);
                        out += buf;
                    } else {
                        out += static_cast<char>(c);
                    }
            }
        }
        return out + "\"";
    }
    static std::string compaction_marker_payload(const std::string& id,
                                                 const std::string& summary) {
        return "{\"id\":" + json_string(id) + ",\"summary\":" +
               json_string(summary) + "}";
    }

    // What a summarizer would keep of the thread so far: the first thing
    // anyone said, because that is the task, cut to one line.
    static std::string compaction_summary_of(const Session& s) {
        std::string first;
        for (const Message& m : s.messages)
            if (m.kind == EventKind::Text && !m.text.empty()) {
                first = one_line(m.text);
                break;
            }
        if (first.size() > 160) first = first.substr(0, 157) + "...";
        return first.empty()
                   ? "Earlier messages are folded into this summary."
                   : "Earlier messages are folded into this summary. The "
                     "thread opened with: " + first;
    }

    // A short, generic acknowledgement. No company/product/service names.
    static std::string synth_reply(const std::string& prompt) {
        if (prompt.empty()) return "Got it \xe2\x80\x94 what would you like me to do?";
        if (prompt.rfind("show the python helper", 0) == 0)
            return "Here is the helper:\n\n```python\ndef backoff(attempt, cap_ms=5000):\n    # doubles from 200ms\n    return min(cap_ms, 200 * 2 ** attempt)\n```\n\nIt caps at five seconds.";
        // One reply with every shape a stream has to survive arriving in
        // pieces: a heading, bold, a link, a table and a fence. The demo
        // token cap and the mock hold can both stop inside any of them,
        // which is what makes a mid-stream capture -- and a test for one --
        // possible at all.
        if (prompt.rfind("show the rich stream", 0) == 0)
            return "## Ledger check\n\nThe **settlement total** matches, and "
                   "[the full report](https://example.com/ledger) names every row.\n\n"
                   "| Check | Count | Status |\n| --- | --- | --- |\n"
                   "| call sites | 3 | open |\n| retries | 12 | done |\n\n"
                   "```python\ndef backoff(attempt, cap_ms=5000):\n"
                   "    # doubles from 200ms\n"
                   "    return min(cap_ms, 200 * 2 ** attempt)\n```\n\n"
                   "Nothing else needs you.";
        std::string p = one_line(prompt);
        if (p.size() > 80) p = p.substr(0, 77) + "...";
        return "Got it \xe2\x80\x94 working on: " + p +
               ". I'll follow up here as I make progress.";
    }

    // Split a reply into ordered, whitespace-preserving chunks for streaming.
    // Each chunk is a run up to and INCLUDING the following space, so
    // concatenating every chunk reproduces the source text EXACTLY (the
    // streaming test asserts this). Deterministic: same text -> same chunks,
    // no timers, no randomness. An empty reply yields no chunks.
    static std::vector<std::string> split_chunks(const std::string& text) {
        std::vector<std::string> out;
        size_t i = 0;
        const size_t n = text.size();
        while (i < n) {
            size_t sp = text.find(' ', i);
            if (sp == std::string::npos) {
                out.push_back(text.substr(i));
                break;
            }
            out.push_back(text.substr(i, sp - i + 1));  // include the space.
            i = sp + 1;
        }
        return out;
    }

    // Collapse to a single line for preview/echo use (no embedded newlines).
    static std::string one_line(std::string s) {
        for (char& c : s)
            if (c == '\n' || c == '\r') c = ' ';
        return s;
    }

    // The sidebar's sub-agent count, derived from the transcript's own
    // children so the two surfaces can never disagree. "Running" is the only
    // live state; Done and Blocked have both stopped, and a blocked child is
    // exactly the one a settled-coloured count should not claim is working.
    static void fill_sub_agent_counts(Session& s) {
        s.summary.sub_agent_count = static_cast<int>(s.sub_agents.size());
        int live = 0;
        for (const auto& a : s.sub_agents)
            if (a.state == SubAgentState::Running) ++live;
        s.summary.sub_agent_running_count = live;
    }

    // True when a created_ entry shadows a seed row of the same id (a replied-
    // to seed session). Used by list_sessions to avoid listing it twice.
    bool is_overridden(const std::string& id) const {
        for (const auto& s : created_)
            if (s.summary.id == id) return true;
        return false;
    }

    // Find a session by id that we can mutate. Composer-created sessions live
    // in created_ already. A seed session is copied into created_ on first
    // touch so the appended turn persists for the rest of this run (the seed
    // catalog is shared and const — see seed_ptr() — so it cannot hold per-run
    // state itself).
    // A synthetic catalog row carries no transcript until somebody opens
    // it. The turns are deterministic from the row's index, so the seed
    // was paying about 120 MiB at 3,606 sessions to remember what it could
    // recompute -- and, worse, making every RAM measurement of the app a
    // measurement of its fixture. A real backend never sends inactive
    // transcripts; now the mock doesn't hold them either. The scale
    // fixture still builds them, because its clones are made of messages.
    static void materialize_stress(Session& s) {
        if (!s.messages.empty() || s.summary.id.size() < 2 ||
            s.summary.id[0] != 's')
            return;
        int k = 0;
        for (std::size_t i = 1; i < s.summary.id.size(); ++i) {
            if (s.summary.id[i] < '0' || s.summary.id[i] > '9') return;
            k = k * 10 + (s.summary.id[i] - '0');
        }
        if (std::getenv("HANABI_STRESS_SESSIONS") == nullptr) return;
        const int turns = (k % 17 == 0) ? 60 : (k % 5 == 0 ? 12 : 3);
        for (int t = 0; t < turns; ++t)
            for (Message& m : stress_turn(k, t))
                s.messages.push_back(std::move(m));
    }

    Session* find_mutable(const std::string& id) {
        for (auto& s : created_)
            if (s.summary.id == id) return &s;
        const SeedPtr seedRef = seed_ptr();
        for (const auto& s : *seedRef) {
            if (s.summary.id == id) {
                created_.push_back(s);
                materialize_stress(created_.back());
                return &created_.back();
            }
        }
        return nullptr;
    }

    // Sessions created via the composer during this run (mock is otherwise
    // stateless). Merged into list_sessions/get_session above.
    std::vector<Session> created_;
    std::map<std::string, int> turnsInFlight_;  // under queue_mu()
    std::set<std::string> resolvedAsks_;
    // The read counter at the moment the first ask was resolved; -1 until
    // then. raise_second_ask() measures its gap from here.
    mutable std::atomic<int> resolvedAtRead_{-1};
    std::size_t fork_count_ = 0;

    // In-memory sink for the settings-write path (see update_settings). Lets
    // the periodic-sync story run + be asserted offline with zero config.
    UserSettings last_written_;
    int write_count_ = 0;

    static int64_t hrs_ago(int64_t h) {
        // Now-based reference so the sidebar time buckets (Today / This Week /
        // Earlier) always populate relative to when the app is actually run.
        // Deterministic within a run; the RELATIVE ordering of the seed is
        // fixed, which is all the sort/bucket logic (and the tests) rely on.
        const int64_t now = mock_now();
        return now - h * 3600;
    }

    // Convenience: days-ago in the same now-based frame.
    static int64_t days_ago(int64_t d) { return hrs_ago(d * 24); }

    // A transcript row that is an EVENT rather than speech. Not an aggregate
    // literal like the messages above: EventKind sits last in Message (so the
    // literals keep meaning what they meant), and the fields these rows use
    // are the label and the body, not the author.
    static Message event_row(EventKind kind, std::string label,
                             std::string body, int64_t at) {
        Message m;
        m.role = Role::System;
        m.kind = kind;
        m.subtitle = std::move(label);
        m.text = std::move(body);
        m.created_at = at;
        return m;
    }

    // Local noon today. A fixture that wants messages on distinct CALENDAR
    // days cannot subtract 86400 from "now": run at 00:30 and "a day ago" is
    // still yesterday evening, but run at 23:30 and two stamps 25 hours apart
    // can land on the same day either side of a DST shift. Anchoring at noon
    // leaves twelve hours of slack in both directions.
    static int64_t local_noon_today() {
        const std::time_t now = static_cast<std::time_t>(mock_now());
        std::tm tm{};
        if (localtime_r(&now, &tm) == nullptr) return static_cast<int64_t>(now);
        tm.tm_hour = 12;
        tm.tm_min = 0;
        tm.tm_sec = 0;
        tm.tm_isdst = -1;
        return static_cast<int64_t>(std::mktime(&tm));
    }

    // Small helper to build a summary with the full high-signal model.
    static SessionSummary sum(std::string id, std::string title, int64_t h,
                              std::string status, ThreadState state,
                              ThreadTag tag, std::string folder, bool starred,
                              std::string preview) {
        SessionSummary s;
        s.id = std::move(id);
        s.title = std::move(title);
        s.updated_at = hrs_ago(h);
        s.status = std::move(status);
        s.state = state;
        s.tag = tag;
        s.folder = std::move(folder);
        s.starred = starred;
        s.preview = std::move(preview);
        return s;
    }

    // Realistic-cohort summary: shaped like a live backend row. No folder, no
    // tag, not starred; state defaults to Unknown (calm) unless a Running /
    // Archived is passed to model isProcessing / archived. Takes an ABSOLUTE
    // epoch (built from hrs_ago/days_ago) rather than an hours offset, so the
    // caller can spread rows across the time buckets naturally.
    static SessionSummary calm(std::string id, std::string title,
                               int64_t updated_at, std::string status,
                               ThreadState state, std::string preview) {
        SessionSummary s;
        s.id = std::move(id);
        s.title = std::move(title);
        s.updated_at = updated_at;
        s.status = std::move(status);
        s.state = state;             // Unknown / Running / Archived only
        s.tag = ThreadTag::None;     // real rows carry no high-signal tag
        s.folder = "";               // real rows are folderless
        s.starred = false;           // see isPinned note in seed_ptr()
        s.preview = std::move(preview);
        return s;
    }

    // Minutes before now, in the same moving frame as hrs_ago/days_ago. The
    // catalog is seeded in minutes because the rows it mirrors are, and the
    // relative ages ("6m", "5h") have to stay constant across runs.
    static int64_t mins_ago(double m) {
        const int64_t now = mock_now();
        return now - static_cast<int64_t>(m * 60.0 + 0.5);
    }

    // A catalog row, in the shape the reference fixture states one: id, the
    // text the sidebar shows, an age in minutes, and the state/tag pair the
    // glyph and the smart views read. No folder, never starred, never
    // archived — the reference list is one flat activity-ordered column.
    static SessionSummary pf(std::string id, std::string title,
                             double minutesAgo, std::string status,
                             ThreadState state, ThreadTag tag,
                             std::string preview) {
        SessionSummary s;
        s.id = std::move(id);
        s.title = std::move(title);
        s.updated_at = mins_ago(minutesAgo);
        s.status = std::move(status);
        s.state = state;
        s.tag = tag;
        s.folder = "";
        s.starred = false;
        s.preview = std::move(preview);
        return s;
    }

    // THE CATALOG, BUILT ONCE.
    //
    // This used to be `static std::vector<Session> seed()` returning BY VALUE,
    // and it is called from list_sessions(), get_session(), get_settings() and
    // find_mutable(). Every one of those rebuilt the entire fixture --  every
    // Session, every Message, every std::string in them -- and three of the
    // four then threw all but a sliver of it away. get_settings() built the
    // whole catalog to read .size() off it.
    //
    // MEASURED at a 2020-row catalog (CLOCK_THREAD_CPUTIME_ID):
    //     get_session(one id)   6.76 ms   -> 0.056 ms
    //     get_settings()        6.56 ms   -> 0.000 ms
    //     list_sessions()       6.95 ms   -> 0.53 ms
    //
    // The fixture is deterministic and nothing mutates it (fill_sub_agent_
    // counts derives from the row's own sub_agents, so it is folded in here
    // once; find_mutable copies a row into created_ before touching it). So it
    // is built once and handed out by const reference.
    //
    // The cache is keyed on EVERY environment variable the fixture reads, not
    // just the catalog size. This is not defensive coding, it is a bug that
    // already happened: the e2e runner loads a whole DIRECTORY of scripts into
    // ONE process (main.cpp, load_scripts_from_directory) and applies each
    // script's own `# env:` line before running it. Keying on
    // HANABI_STRESS_SESSIONS alone froze the first script's fixture and served
    // it to every later script, so thinking_disclosure (HANABI_THINKING_DEMO=1,
    // HANABI_OPEN=rthink) and tool_fold_persists (HANABI_FOLD_DEMO=1,
    // HANABI_OPEN=rfold) opened threads that did not exist in the cached
    // catalog and timed out waiting for text that was never going to appear.
    //
    // It is ORDER-DEPENDENT, which is why it passed a full suite run before it
    // failed one: whichever script runs first decides what everybody gets.
    //
    // Anything added to build_seed() that reads the environment MUST be added
    // here too. That coupling is the price of the cache; the alternative was
    // rebuilding a 2000-row catalog on every get_session().
    static constexpr const char* kFixtureEnv[] = {
        "HANABI_ASK_NO_RESOLVE",    "HANABI_ELEMENTS_TABLE", "HANABI_ELEMENTS_CARD_TABLE", "HANABI_CODE_WRAP_DEMO", "HANABI_CHART_DEMO", "HANABI_MD_IMAGE_DEMO", "HANABI_MATH_DEMO",
        "HANABI_STRESS_SESSIONS", "HANABI_MOCK_CHILDREN", "HANABI_MD_DEMO", "HANABI_PREVIEW_DEMO", "HANABI_THINKING_DEMO",
        "HANABI_STOPPED_DEMO",
        "HANABI_FOLD_DEMO",       "HANABI_CODE_DEMO", "HANABI_TOKEN_FIXTURE_DEMO", "HANABI_MESSAGE_FIXTURE_DEMO", "HANABI_MESSAGE_LIVE_DEMO", "HANABI_DATES_DEMO", "HANABI_DORMANT_HISTORY_DEMO", "HANABI_SETTLEMENT_DEMO",
        "HANABI_DIFF_DEMO",         "HANABI_BIG_TABLE_DEMO", "HANABI_READ_SEQ_DEMO",
        "HANABI_LONGMSG_DEMO",    "HANABI_LONGMSG_LINES",  "HANABI_BIG_TRANSCRIPT", "HANABI_BIG_TURNS",
        "HANABI_BIG_EVENTS",       "HANABI_BIG_EDITS", "HANABI_BIG_TALL_TURN",
        "HANABI_BIG_METADATA",    "HANABI_FOLDER_DEMO",
        "HANABI_STRESS_PINNED",   "HANABI_STRESS_ARCHIVED", "HANABI_STRESS_ARCHIVED_COUNT", "HANABI_MOCK_SCALE", "HANABI_DRAFTS_DEMO",
        "HANABI_BRAKES_DEMO",      "HANABI_PLAN_DEMO",
        "HANABI_ASK_DEMO",         "HANABI_TOOLS_DEMO", "HANABI_ASK_FILE_LIMITS",
        "HANABI_MODEL_DEMO", "HANABI_DISPLAY_DEMO", "HANABI_COMPACT_DEMO", "HANABI_COMPOSER_DEMO",
        "HANABI_ARTIFACT_DEMO",    "HANABI_MOCK_ARTIFACT_FAIL_ONCE",
        "HANABI_CHANGES_DEMO", "HANABI_LINK_PREVIEW_DEMO", "HANABI_MOCK_LINK_PREVIEW_FAIL",     "HANABI_MOCK_MEMORY_FAIL", "HANABI_MOCK_MEMORY_WRITE_FAIL", "HANABI_MOCK_SPACES", "HANABI_MOCK_COMPANION_COMMENTS_FAIL", "HANABI_MOCK_AUTOMATION", "HANABI_MOCK_SENSITIVE", "HANABI_MOCK_SPACE_FILING", "HANABI_MOCK_OVERLAY_FAIL", "HANABI_MOCK_WEB_FOLDERS", "HANABI_MOCK_WEB_PINS", "HANABI_MOCK_WEB_PINS_KNOWN", "HANABI_MOCK_WEB_PIN_ORDER", "HANABI_MOCK_WEB_PREFS_FAIL", "HANABI_MOCK_WEB_OVERLAY_FAIL", "HANABI_MOCK_ARCHIVE_HOLD", "HANABI_MOCK_SPACE_ADMIN", "HANABI_MOCK_SPACE_DENY", "HANABI_MOCK_SPACE_SENSITIVE", "HANABI_MOCK_LIVE", "HANABI_MOCK_DISK_CACHE", "HANABI_MOCK_PHOTO_FAIL", "HANABI_TEST_SPACE_SETTINGS", "HANABI_MOCK_STREAM_HOLD", "HANABI_MOCK_STREAM_HOLD_AFTER_CHUNKS", "HANABI_TEST_UPDATE_READY", "HANABI_ARTIFACT_DEMO_AUDIO_TYPE",
        "HANABI_ELEMENTS_DEMO", "HANABI_ELEMENTS_KINDS", "HANABI_ELEMENTS_CHART", "HANABI_ELEMENTS_TREE",
        "HANABI_MOCK_SNOOZES",     "HANABI_MOCK_INBOX_GET", "HANABI_MOCK_INBOX_POST",
        "HANABI_MOCK_ROW_CLOCKS",    "HANABI_MOCK_JOURNAL",
        "HANABI_MOCK_PAGE_DELAY_MS", "HANABI_MOCK_OPEN_FAIL_ONCE",
        "HANABI_MOCK_ACCESS",      "HANABI_MOCK_NO_HALT",
        "HANABI_MOCK_HALT_REFUSE", "HANABI_MOCK_HALT_NO_ECHO",
        "HANABI_MOCK_HALT_OBSERVE_LATCH", "HANABI_MOCK_NO_HALT_ADVERT",
    };
    // ONE TURN OF A SYNTHETIC THREAD, in the shape a real one has.
    //
    // WHY THIS IS NOT ONE ASK AND ONE PARAGRAPH. It was, and that made every
    // measurement ever taken against a big catalog a measurement of the
    // CHEAPEST render path this app has. The hand-written twenty carry tool
    // rows, thinking rows, code fences and failed runs; the synthetic two
    // thousand carried a user line and one paragraph of prose, so
    // `HANABI_STRESS_SESSIONS=2000` scaled up the part of the transcript that
    // costs nothing and left out the part that costs everything.
    //
    // The reference app hit this first and its PERFORMANCE.md opens on it: everything it
    // had measured came from a mock with "20 fixture rows" that "hides every
    // problem below". Its fix, Tests/StressFixtures.swift, generates a turn as
    // thinking + tool_use + tool intent + tool result + text, with a failure
    // every seventh turn and a sub-agent delivery every fourth. This is the
    // same shape in hanabi's own message model, and the ratios are the reference app's
    // rather than invented so the two apps' stress catalogs are comparable.
    //
    // DETERMINISTIC FROM (session, turn) ALONE — no clock, no randomness, no
    // counter. Two runs generate identical bytes, which is what
    // scripts/soak.sh's diffable report and every scaling ratio depend on.
    void drop_resolved_asks(Session& s) const {
        if (const char* ask = std::getenv("HANABI_ASK_DEMO");
            ask != nullptr && std::string_view(ask) == "vanish" &&
            session_reads().load() > vanish_after())
            s.pending_asks.clear();
        if (resolvedAsks_.empty()) return;
        std::vector<PendingAsk> kept;
        for (const auto& a : s.pending_asks)
            if (resolvedAsks_.count(a.id()) == 0) kept.push_back(a);
        s.pending_asks = std::move(kept);
        raise_second_ask(s);
    }

    // The agent asks a SECOND question after the user answers the first --
    // later in the same turn, which is when it usually happens.
    //
    // Between the two the thread has no asks at all for `raised_gap()` reads.
    // That window is the fixture's whole point: the app used to erase the
    // session on an empty snapshot AND stamp it, which took it out of the
    // periodic sweep for good, so the second question never arrived.
    //
    // Deterministic from the read counter and the resolved set alone -- no
    // clock, no randomness, same rule as vanish_after().
    void raise_second_ask(Session& s) const {
        const char* ask = std::getenv("HANABI_ASK_DEMO");
        if (ask == nullptr || std::string_view(ask) != "raised") return;
        const int at = resolvedAtRead_.load();
        if (at < 0) return;
        if (session_reads().load() <= at + raised_gap()) return;
        auto second = mock_pending_asks("1", s.summary.id);
        if (second.empty()) return;
        second[0].seq = 91;
        second[0].message =
            "One more before I run it: which cycle books the correction?";
        s.pending_asks.push_back(std::move(second[0]));
    }

    static constexpr const char* kChildAskSession = "kid-mock";

    // A CHILD's ask, as the child itself reports it: two prose keys and a
    // picker, and no file key anywhere. A parent cannot see that -- its view
    // of a child ask carries no key shapes at all -- so elicitation.h coerces
    // every non-`_other` prose key to File and only a probe of the child can
    // undo it.
    static nlohmann::json child_ask_entry() {
        const std::string schema =
            R"({"type":"object","properties":{)"
            R"("q1":{"type":"string","title":"Which cycle should it book against?",)"
            R"("oneOf":[)"
            R"({"const":"this cycle","title":"this cycle"},)"
            R"({"const":"next cycle","title":"next cycle"}]},)"
            R"("q1_other":{"type":"string","title":"Other"},)"
            R"("q3":{"type":"string","title":"Anything I should know first?"})"
            R"(}})";
        return nlohmann::json{
            {"elicitation", 41},
            {"tool", "AskUserRichForm"},
            {"message",
             "The sub-agent cannot book the correction without a cycle."},
            {"requested_schema", schema},
            {"timeout_ms", 600000},
        };
    }

    // The `hello` state a turn carries back, in the server's own shape: the
    // parent's view of the same ask, with the child's key shapes unknowable.
    // This is the payload that must not overwrite what a probe resolved.
    static std::string child_ask_state() {
        nlohmann::json row = {{"session", kChildAskSession},
                              {"elicitation", child_ask_entry()}};
        return nlohmann::json{
            {"child_pending_elicitations", nlohmann::json::array({row})}}
            .dump();
    }

    static std::vector<PendingAsk> mock_pending_asks(
        std::string_view mode, const std::string& owner) {
        if (mode == "child") {
            std::vector<PendingAsk> kid{
                elicitation::ask_from_entry(child_ask_entry(), owner, "")};
            kid[0].child_session = kChildAskSession;
            return kid;
        }
        const std::string schema =
            R"({"type":"object","properties":{)"
            R"("q1":{"type":"string","title":"Which mismatch do we trust?",)"
            R"("oneOf":[)"
            R"({"const":"ledger","title":"ledger \u2014 the bank's own figure"},)"
            R"({"const":"rain","title":"rain \u2014 the rain-credit ledger"},)"
            R"({"const":"neither","title":"neither \u2014 hold the batch"}]},)"
            R"("q1_other":{"type":"string","title":"Other"},)"
            R"("q2":{"type":"array","title":"What may I touch to fix it?",)"
            R"("items":{"anyOf":[)"
            R"({"const":"ledger rows","title":"ledger rows"},)"
            R"({"const":"rain credits","title":"rain credits"},)"
            R"({"const":"the export job","title":"the export job"}]}},)"
            R"("q3":{"type":"string","title":"Anything I should know first?"},)"
            R"("q4":{"type":"string","title":"The signed approval, if you have it"})"
            R"(}})";
        nlohmann::json entry = {
            {"elicitation", 41},
            {"tool", "AskUserRichForm"},
            {"message",
             "Two accounts disagree with the ledger and I cannot pick for you."},
            {"requested_schema", schema},
            {"file_keys", nlohmann::json::array({"q4"})},
            {"timeout_ms", 600000},
        };
        // HANABI_ASK_FILE_LIMITS=<max_b64_bytes>: the entry names its file
        // bounds (spec 476 FR7), so the file question is answerable here.
        if (const char* lim = std::getenv("HANABI_ASK_FILE_LIMITS"); lim != nullptr && *lim != '\0')
            entry["file_limits"] = {{"max_b64_bytes", std::atoll(lim)},
                                    {"accepted_media_types", nlohmann::json::array()}};
        if (mode == "raised") return mock_pending_asks("approval", owner);
        if (mode == "token") {
            std::vector<api::PendingAsk> one =
                api::elicitation::asks_from_state(
                    {{"pending_elicitations",
                      nlohmann::json::array(
                          {{{"elicitation", 41},
                            {"tool", "AskUserRichForm"},
                            {"message", "Which file did the export land in?"},
                            {"requested_schema",
                             R"({"type":"object","properties":{)"
                             R"("q1":{"type":"string","title":"Pick the file",)"
                             R"("oneOf":[)"
                             R"({"const":"a","title":)"
                             R"("ledger-mismatch/2026-09/acct-8842-vs-1097.csv"},)"
                             R"({"const":"b","title":"neither"}]}}})"},
                            {"timeout_ms", 600000}}})}},
                    owner);
            return one;
        }
        if (mode == "two") {
            auto first = mock_pending_asks("1", owner);
            auto second = mock_pending_asks("approval", owner);
            if (!second.empty()) {
                second[0].seq = 77;
                first.push_back(second[0]);
            }
            return first;
        }
        if (mode == "big" || mode == "vanish") {
            nlohmann::json props = nlohmann::json::object();
            static const char* kAsks[] = {
                // One question, wrapped at the margin; the parentheses say so
                // (-Wstring-concatenation reads a bare wrap in an array as a
                // missing comma).
                ("Which ledger should the reconciliation trust when the rain "
                 "credit and the bank feed disagree?"),
                "What may I touch while fixing it?",
                "Which cycle should the corrected batch be booked against?",
                "Who signs off before the release runs?",
            };
            static const char* kOpts[][4] = {
                {"the bank feed", "the rain ledger", "neither, hold it",
                 "whichever reconciles more accounts this cycle"},
                {"ledger rows", "rain credits", "the export job",
                 "the nightly reconciliation schedule itself"},
                {"this cycle", "next cycle", "a correction cycle",
                 "whichever cycle the finance owner nominates"},
                {"the harvest owner", "the finance owner", "oncall",
                 "nobody, it is already approved in the ticket"},
            };
            for (int qi = 0; qi < 4; ++qi) {
                nlohmann::json options = nlohmann::json::array();
                for (int oi = 0; oi < 4; ++oi)
                    options.push_back({{"const", kOpts[qi][oi]},
                                       {"title", kOpts[qi][oi]}});
                const std::string key = "q" + std::to_string(qi + 1);
                props[key] = {{"type", "string"},
                              {"title", kAsks[qi]},
                              {"oneOf", options}};
                props[key + "_other"] = {{"type", "string"},
                                         {"title", "Other"}};
            }
            nlohmann::json big = {
                {"elicitation", 51},
                {"tool", "AskUserRichForm"},
                {"message",
                 "Four accounts disagree with the ledger and none of the "
                 "reconciliation rules covers the rain-credit case, so I "
                 "need you to settle all four before the batch can run."},
                {"requested_schema",
                 nlohmann::json{{"type", "object"},
                                {"properties", props}}.dump()},
                {"timeout_ms", 600000},
            };
            return {elicitation::ask_from_entry(big, owner, "")};
        }
        if (mode == "longapproval") {
            nlohmann::json approval = {
                {"elicitation", 44},
                {"tool", "bash"},
                {"message",
                 "bash may write outside the workspace; a human has to allow it."},
                {"kind", "approval"},
                {"input",
                 R"({"command":"./scripts/release_batch.sh --force --cycle=2026-09 )"
                 R"(--ledger=/var/finance/harvest/2026-09/ledger.csv )"
                 R"(--out=/var/finance/harvest/2026-09/settled.csv )"
                 R"(--notify=harvest-owner@example.test --skip-reconcile-check )"
                 R"(--allow-outside-workspace"})"},
                {"timeout_ms", 120000},
            };
            return {elicitation::ask_from_entry(approval, owner, "")};
        }
        if (mode == "approval") {
            nlohmann::json approval = {
                {"elicitation", 44},
                {"tool", "bash"},
                {"message",
                 "bash may write outside the workspace; a human has to allow it."},
                {"kind", "approval"},
                {"input", R"({"command":"./scripts/release_batch.sh --force"})"},
                {"timeout_ms", 120000},
            };
            return {elicitation::ask_from_entry(approval, owner, "")};
        }
        std::vector<PendingAsk> out{
            elicitation::ask_from_entry(entry, owner, "")};
        if (mode == "two") {
            nlohmann::json second = {
                {"elicitation", 47},
                {"tool", "AskUserQuestion"},
                {"message", "Where should the reconciled batch land?"},
                {"requested_schema",
                 R"({"type":"object","properties":{"q1":{"type":"string",)"
                 R"("title":"Destination","oneOf":[{"const":"staging"},)"
                 R"({"const":"production"}]}}})"},
                {"timeout_ms", 600000},
            };
            out.push_back(
                elicitation::ask_from_entry(second, owner, ""));
        }
        return out;
    }

    static std::vector<Message> stress_turn(int k, int t) {
        static const char* kNouns2[] = {
            "the quota shard", "row 212's ledger", "the retry queue",
            "oncall handoff", "the ranking config",
            "a cohort that will not converge", "the nightly export"};
        static const char* kTools[] = {"bash", "read_file", "grep", "python",
                                       "edit_file"};
        const std::string sid = "s" + std::to_string(k);
        const std::string tid = sid + "t" + std::to_string(t);
        const bool failed = (t % 7 == 6);
        std::vector<Message> out;

        Message u;
        u.id = tid + "u";
        u.role = Role::User;
        u.text = "turn " + std::to_string(t) + ": " + kNouns2[(k + t) % 7] +
                 " is still moving, what changed?";
        u.created_at = mins_ago(720 - t * 3);
        out.push_back(std::move(u));

        // A thinking row. Folded by default, so it costs the fold machinery
        // and the disclosure chip rather than a wall of text -- which is
        // exactly the cost a real thread carries and the old fixture had none
        // of.
        Message th;
        th.id = tid + "k";
        th.role = Role::Assistant;
        th.subtitle = "thinking";
        th.text = "Two readings. The cheap one is a stale cache. The honest "
                  "one is that the derivation runs per frame, and " +
                  std::string(kNouns2[(k + t + 3) % 7]) +
                  " is downstream of it, so the same walk happens twice.";
        th.created_at = mins_ago(720 - t * 3);
        out.push_back(std::move(th));

        // A tool row WITH ITS OUTPUT, its status and the node it ran on. The
        // nested output sub-row is a second wrapped text block per turn and
        // the status drives a glyph; neither existed in the old fixture.
        Message tool;
        tool.id = tid + "c";
        tool.role = Role::Tool;
        tool.subtitle = kTools[t % 5];
        tool.text = std::string(kTools[t % 5]) + " " +
                    (t % 5 == 2 ? "-rn \"retry\" worker/" : "worker/queue.rs");
        tool.tool_result =
            failed ? "error: no such file or directory (os error 2)\n"
                     "  while reading worker/queue.rs at revision " +
                         std::to_string(1000 + t)
                   : "worker/queue.rs:" + std::to_string(40 + t) +
                         ":    let delay = full_jitter(base, attempt);\n"
                         "worker/queue.rs:" + std::to_string(58 + t) +
                         ":    // CAP is 30s; see the incident writeup\n"
                         "3 hits in 2 files";
        tool.tool_status = failed ? "failed" : "completed";
        tool.tool_duration_ms = 40 + (t * 17) % 900;
        tool.tool_node = (t % 3 == 0) ? "cli:laptop" : "linux-box";
        tool.created_at = mins_ago(720 - t * 3);
        out.push_back(std::move(tool));

        // The reply. Every third one carries a fenced code block, because a
        // fence is the single most expensive thing a reply can contain in this
        // renderer and the old fixture never produced one.
        Message a;
        a.id = tid + "a";
        a.role = Role::Assistant;
        a.text = "Two readings of turn " + std::to_string(t) +
                 ". The cheap one is a stale cache; the honest one is that the "
                 "derivation runs per frame, which is the shape every finding "
                 "here has taken so far.";
        if (t % 3 == 0)
            a.text += "\n\n```rust\nlet delay = full_jitter(base, attempt)\n"
                      "    .min(Duration::from_secs(30));\n```\n";
        a.created_at = mins_ago(719 - t * 3);
        // The run's own word for how it ended, which draws a rule under the
        // message. A seventh of runs fail -- the reference app's ratio.
        a.run_outcome = failed ? "failed" : "completed";
        out.push_back(std::move(a));

        // A sub-agent delivery every fourth turn, which is a user-origin
        // message the transcript renders differently.
        if (t % 4 == 3) {
            Message d;
            d.id = tid + "d";
            d.role = Role::User;
            d.text = "subagent " + sid + "-" + std::to_string(t) +
                     ": 14/14 green, handed back";
            d.created_at = mins_ago(719 - t * 3);
            out.push_back(std::move(d));
        }
        return out;
    }

    using SeedPtr = std::shared_ptr<const std::vector<Session>>;

    // The catalog, as a value the caller OWNS for as long as it reads it.
    //
    // This returned `const std::vector<Session>&` and took a mutex around the
    // rebuild. The lock was released at the return, so it serialised rebuild
    // against rebuild and left rebuild against READ -- which is the race the
    // comment claimed to fix and the only one that can happen here.
    // list_sessions() runs under std::async and iterates the reference while
    // the main thread can be in get_session(); one `s_cache = build_seed()`
    // reallocates the buffer under that live iterator. Found by the commit
    // audit, docs/COMMIT_AUDIT.md.
    //
    // A shared_ptr to an IMMUTABLE vector removes the race by construction
    // rather than by timing: a rebuild publishes a NEW vector and the old one
    // stays alive until the last reader drops it. Copying the pointer is one
    // atomic increment and allocates nothing, so scripts/alloc_gate.sh does
    // not move.
    static SeedPtr seed_ptr() {
        static auto* muPtr = new std::mutex;
        std::mutex& mu = *muPtr;
        static std::string s_key;
        static SeedPtr s_cache;
        std::string key;
        for (const char* name : kFixtureEnv) {
            const char* v = std::getenv(name);
            key += (v != nullptr) ? v : "";
            key += '\x1f';  // a separator no env value will contain
        }
        std::lock_guard<std::mutex> lk(mu);
        if (!s_cache || key != s_key) {
            const long before = seed_rss_reader() ? seed_rss_reader()() : -1;
            const auto t0 = std::chrono::steady_clock::now();
            auto fresh = std::make_shared<std::vector<Session>>(build_seed());
            for (auto& s : *fresh) fill_sub_agent_counts(s);
            const auto t1 = std::chrono::steady_clock::now();
            const long after = seed_rss_reader() ? seed_rss_reader()() : -1;
            SeedFootprint& fp = seed_footprint();
            fp.totals = mock_scale::totals(*fresh);
            fp.rss_delta_kb = (before >= 0 && after >= 0) ? after - before : -1;
            fp.scale = mock_scale::from_env();
            fp.build_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            s_cache = std::move(fresh);
            s_key = key;
        }
        return s_cache;
    }

    static std::vector<Session> build_seed() {
        std::vector<Session> v;

        // --- running ---
        {
            Session s;
            s.summary = pf("r5", "profiling the disk", 0, "active",
                           ThreadState::Running, ThreadTag::None,
                           "walking the tree by size");
            s.messages = {
                {"m1", Role::User,
                 "the build box is at 96% disk. work out what is eating it.",
                 mins_ago(9), ""},
                {"m2", Role::Assistant,
                 "Profiling the disk now, biggest directories first. Nothing "
                 "to decide yet - I'll come back with the top ten and what is "
                 "safe to drop.",
                 mins_ago(6), ""},
                {"m3", Role::Tool,
                 "du -sh /* | sort -h \xe2\x86\x92 in progress", mins_ago(1),
                 "shell"},
            };
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("r6", "two workers still out", 2, "active",
                           ThreadState::Running, ThreadTag::None,
                           "1 of 3 workers has reported");
            s.messages = {
                {"m1", Role::User,
                 "find feature flags that have been at 100% for 90+ days and "
                 "list the ones safe to remove",
                 mins_ago(20), ""},
                {"m2", Role::Assistant,
                 "Registry scan is done - 412 flags enumerated. Two workers "
                 "are still resolving call sites for the 90-day set. Running "
                 "quietly until they land.",
                 mins_ago(2), ""},
            };
            s.sub_agents = {
                {"r6s1", "Call-site trace", SubAgentState::Running,
                 "resolving usages for the 90-day set"},
            };
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("t9", "scheduler-tick", 3, "active",
                           ThreadState::Running, ThreadTag::None,
                           "draining the queue");
            s.messages = {
                {"m1", Role::System,
                 "Recurring: kick the pending queue every ten minutes.",
                 mins_ago(13), ""},
                {"m2", Role::Assistant,
                 "Kicked 41 pending items. Draining what came back; nothing "
                 "for you yet.",
                 mins_ago(3), ""},
            };
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("t7", "coordinating 3 shard workers", 6, "active",
                           ThreadState::Running, ThreadTag::None,
                           "1 of 3 shards landed");
            s.messages = {
                {"m1", Role::System,
                 "Task: migrate the quota shards, one worker per shard.",
                 mins_ago(40), ""},
                {"m2", Role::Assistant,
                 "Three workers out, one per shard. Legacy tenants are done; "
                 "the active-tenant shard is mid-copy and the canary cohort "
                 "is waiting on an approval before it touches anything.",
                 mins_ago(6), ""},
            };
            s.sub_agents = {
                {"t7s1", "shard 1/3 \xe2\x80\x94 legacy tenants",
                 SubAgentState::Done, "copied and verified"},
                {"t7s2", "shard 2/3 \xe2\x80\x94 active tenants",
                 SubAgentState::Running, "at row 812k"},
                {"t7s3", "shard 3/3 \xe2\x80\x94 canary cohort",
                 SubAgentState::Blocked,
                 "needs approval before touching the canary cohort"},
            };
            v.push_back(std::move(s));
        }
        {
            Session s;
            // Working, NOT Running: the reference's own fixture has this row
            // as testimony that says "working" with no live run
            // (`mock-working-1`, `resolvedKind: "testimony"`, running absent),
            // which is why the reference app draws it a steady dot where the four rows
            // above it get the spinner.
            s.summary = pf("t8", "triaging row 212", 6.1, "active",
                           ThreadState::Working, ThreadTag::None,
                           "reading the row's history");
            s.messages = {
                {"m1", Role::System,
                 "Continuous triage: pick up the oldest untriaged row and work "
                 "out who owns it.",
                 mins_ago(24), ""},
                {"m2", Role::Assistant,
                 "Row 212 is the one with no owner and two conflicting "
                 "repro reports. Reading its history before I route it.",
                 mins_ago(6), ""},
            };
            v.push_back(std::move(s));
        }
        {
            Session s;
            // Working, not Running, for the same reason as the row above:
            // `mock-renamed-1` is testimony ("working") on a thread with no
            // live run.
            s.summary = pf("t6", "SKU backfill \xe2\x80\x94 my name for it", 8,
                           "active", ThreadState::Working, ThreadTag::None,
                           "sweeping 412 rows for missing SKUs");
            s.messages = {
                {"m1", Role::System,
                 "Task: backfill the inventory table for the old "
                 "orchard.",
                 mins_ago(120), ""},
                {"m2", Role::Assistant,
                 "Backfill in progress - 61% through 2.1M rows. No action "
                 "needed; I'll surface it when done or if I hit a snag.",
                 mins_ago(8), ""},
            };
            v.push_back(std::move(s));
        }

        // --- waiting on you ---
        {
            Session s;
            s.summary = pf("t1",
                           "stickers broke \xe2\x80\x94 concluded, D123456789 "
                           "on you",
                           11, "active", ThreadState::Attention,
                           ThreadTag::Blocked,
                           "needs a decision before landing");
            s.messages = {
                {"m1", Role::System,
                 "Task: land the orchard watering config once CI is green.",
                 hrs_ago(3), ""},
                {"m2", Role::Assistant,
                 "Built the config diff D948120 adding Row 1/2/3 water "
                 "levels. Running the shadow comparison against prod now.",
                 hrs_ago(2), ""},
                {"m3", Role::Tool,
                 "shadow_compare \xe2\x86\x92 4,812 accounts \xc2\xb7 max "
                 "delta 0.3% \xc2\xb7 within tolerance",
                 hrs_ago(1), ""},
                {"m4", Role::Assistant,
                 "All CI green, shadow matched. Nothing else is blocking. I "
                 "need your approval to land.",
                 mins_ago(11), ""},
            };
            // HANABI_COMPACT_DEMO=1: the thread's earlier messages were
            // summarized, so the divider can be photographed in its complete
            // state. Off by default, so the scenes that open t1 keep their
            // pixels; the summary is a faithful digest of the four rows above
            // it, because a fixture that summarizes something else teaches
            // the reader the divider lies.
            if (const char* demo = std::getenv("HANABI_ARTIFACT_DEMO");
                demo != nullptr && *demo != 0) {
                const std::string mode = demo;
                const bool resolved = mode != "fetch" && mode != "typeless";
                Message chart = artifact_demo_row(
                    "m6", "art-chart", "price-rows.png", "image/png",
                    kArtifactDemoImage, resolved, mins_ago(10));
                const char* clipType = std::getenv("HANABI_ARTIFACT_DEMO_AUDIO_TYPE");
                Message clip = artifact_demo_row(
                    "m7", "art-clip", "approval-note.wav",
                    clipType != nullptr && *clipType != '\0' ? clipType : "audio/wav",
                    kArtifactDemoAudio, resolved, mins_ago(9));
                if (mode == "typeless") {
                    for (Message* m : {&chart, &clip}) {
                        m->artifact_mut().file.clear();
                        m->artifact_mut().media_type.clear();
                        m->artifact_mut().size_bytes = 0;
                        m->subtitle = m->artifact().id;
                        m->text.clear();
                    }
                }
                if (mode == "hidden") chart.artifact_mut().hidden = true;
                // The document scenes replace the picture and the clip
                // rather than queueing under them: a screenshot of a report
                // shouldn't start with 420 points of chart. Their rows are
                // unresolved, so opening one runs the real fetch.
                const bool documents = mode == "report" || mode == "data" || mode == "exits" ||
                                       mode == "long" || mode == "big";
                if (!documents) {
                    s.messages.push_back(std::move(chart));
                    s.messages.push_back(std::move(clip));
                }
                const auto add = [&](const char* id, const char* art, int64_t when) {
                    const ArtifactFixture* f = artifact_fixture(art);
                    s.messages.push_back(artifact_demo_row(id, art, f->file_name, f->media_type,
                                                           f->path, false, when));
                };
                if (mode == "files") {
                    s.messages.push_back(artifact_demo_row("m8", "art-table", "rows.csv", "text/csv",
                                                           kArtifactDemoTable, true, mins_ago(8)));
                    s.messages.push_back(artifact_demo_row("m9", "art-bundle", "bundle.zip", "application/zip",
                                                           kArtifactDemoArchive, true, mins_ago(7)));
                } else if (mode == "report") {
                    add("m8", "art-report", mins_ago(8));
                    add("m9", "art-code", mins_ago(7));
                    add("m10", "art-notes", mins_ago(6));
                } else if (mode == "data") {
                    add("m8", "art-json", mins_ago(8));
                    add("m9", "art-notebook", mins_ago(7));
                    add("m10", "art-decision", mins_ago(6));
                } else if (mode == "exits") {
                    add("m8", "art-pdf", mins_ago(8));
                    add("m9", "art-video", mins_ago(7));
                    add("m10", "art-db", mins_ago(6));
                    add("m11", "art-page", mins_ago(5));
                } else if (mode == "library") {
                    // The library's spread in one thread, resolved so the
                    // pane isn't photographed mid-fetch: a table and an
                    // archive beside the chart and clip above, then a
                    // report, code and a video whose header says nothing.
                    s.messages.push_back(artifact_demo_row("m8", "art-table", "rows.csv", "text/csv",
                                                           kArtifactDemoTable, true, mins_ago(8)));
                    s.messages.push_back(artifact_demo_row("m9", "art-bundle", "bundle.zip", "application/zip",
                                                           kArtifactDemoArchive, true, mins_ago(7)));
                    s.messages.push_back(artifact_demo_row("m10", "art-report", "report.md", "text/plain",
                                                           kArtifactDemoReport, true, mins_ago(6)));
                    s.messages.push_back(artifact_demo_row("m11", "art-code", "reconcile.py", "text/plain",
                                                           kArtifactDemoCode, true, mins_ago(5)));
                    s.messages.push_back(artifact_demo_row("m12", "art-video", "demo.mp4", "application/octet-stream",
                                                           kArtifactDemoVideo, true, mins_ago(4)));
                } else if (mode == "long" || mode == "big") {
                    add("m8", mode == "long" ? "art-long" : "art-big", mins_ago(8));
                    Message& row = s.messages.back();
                    row.artifact_mut().size_bytes =
                        mode == "big" ? 42ull * 1024 * 1024 : long_report().size();
                    row.text = std::string("text/plain  \xc2\xb7  ") +
                               std::to_string(row.artifact().size_bytes / 1024) + " KB";
                }
            }
            // HANABI_LINK_PREVIEW_DEMO: a reply naming a diff, a task and a
            // issue (and a diff this viewer may not see) for the link cards;
            // "two" names only the diff and the task.
            if (const char* lpd = std::getenv("HANABI_LINK_PREVIEW_DEMO"); lpd != nullptr && *lpd) {
                Message m;
                m.id = "m-links";
                m.role = Role::Assistant;
                m.kind = EventKind::Text;
                m.text = std::string(lpd) == "two"       ? "Landed D123456789; the follow-up is T123456789."
                         : std::string(lpd) == "project" ? "Tracked under PRJ1234567 for the harvest program."
                                                         : "Landed D123456789; the follow-up is T123456789, and I filed "
                                                           "iss-lgsh for the cards. D99990000 is someone else's.";
                m.created_at = mins_ago(8);
                s.messages.push_back(std::move(m));
            }
            // HANABI_CHANGES_DEMO: applied edit/write calls for the
            // files-changed chip and panel -- a write then an edit to one
            // file (so its whole text is known), an edit to a second, and a
            // FAILED edit that must not count.
            if (std::getenv("HANABI_CHANGES_DEMO") != nullptr) {
                const auto call = [&](const char* id, const char* tool,
                                      nlohmann::json input, const char* status) {
                    Message t;
                    t.id = id;
                    t.role = Role::Tool;
                    t.kind = EventKind::ToolCall;
                    t.subtitle = tool;
                    t.text = input.value("file_path", input.value("path", std::string()));
                    t.tool_status = status;
                    t.tool_input = input.dump();
                    t.created_at = mins_ago(12);
                    return t;
                };
                s.messages.push_back(call(
                    "c1", "write",
                    {{"path", "docs/upgrade-plan.md"},
                     {"content", "# Upgrade plan\n\n- add the irrigation line\n- write the tests\n"}},
                    "completed"));
                s.messages.push_back(call(
                    "c2", "edit",
                    {{"file_path", "docs/upgrade-plan.md"},
                     {"old_string", "- write the tests\n"},
                     {"new_string", "- write the tests\n- ship behind the flag\n"}},
                    "completed"));
                s.messages.push_back(call(
                    "c3", "edit",
                    {{"file_path", "src/orchard/irrigate.ts"},
                     {"old_string", "  return delta;\n"},
                     {"new_string", "  const share = daysLeft / 30;\n  return Math.round(delta * share * 100) / 100;\n"}},
                    "completed"));
                s.messages.push_back(call(
                    "c4", "edit",
                    {{"file_path", "src/orchard/never.ts"},
                     {"old_string", "a"},
                     {"new_string", "b"}},
                    "failed"));
            }
            if (std::getenv("HANABI_COMPACT_DEMO") != nullptr) {
                Message c;
                c.id = "m5";
                c.role = Role::System;
                c.kind = EventKind::Compaction;
                c.text = kCompactDemoSummary;
                c.created_at = mins_ago(11);
                s.messages.push_back(std::move(c));
            }
            v.push_back(std::move(s));
        }
        {
            Session s;
            // Failed, not Blocked: the run DIED (two shards lost to an OOM).
            // The reference draws it a red cross where its blocked rows get a
            // bang, and the fixture it copies says the same thing — a testimony
            // of "failed" rather than one of "blocked".
            s.summary = pf("r7", "two shards died", 12, "active",
                           ThreadState::Attention, ThreadTag::Failed,
                           "the run failed, two shards lost");
            s.messages = {
                {"m1", Role::System,
                 "Task: fan the reindex out over eight shards and report.",
                 hrs_ago(2), ""},
                {"m2", Role::Assistant,
                 "Six shards finished clean. Two died partway with the same "
                 "OOM and did not retry, so the reindex is incomplete. I have "
                 "the logs; I can rerun just those two on a bigger worker, or "
                 "you can look first.",
                 mins_ago(12), ""},
            };
            s.sub_agents = {
                {"r7s1", "the shard that died", SubAgentState::Failed,
                 "OOM at 4.1GB, no retry"},
            };
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("t2", "needs a decision before it can go on", 14,
                           "active", ThreadState::Attention,
                           ThreadTag::Blocked, "two accounts do not reconcile");
            // t2 is the thread the visual-parity capture opens, and it opens
            // on a USER turn on purpose. The reference app's own reference frame
            // (docs/visual-parity/ref/01_home.png) is a transcript whose first
            // row is right-aligned — an avatar and a shrink-to-fit bubble —
            // and a fixture that opens on a centred System line is not the
            // same picture no matter how well the bubbles below it are drawn.
            // Every other thread here still opens on a System task line, so
            // the centred meta row keeps its fixture coverage.
            s.messages = {
                {"m1", Role::User,
                 "Reconcile this cycle's orchard harvest against the ledger "
                 "before the batch runs.",
                 hrs_ago(5), ""},
                {"m2", Role::Assistant,
                 "Reconciled 4,812 accounts. 4,810 match to the cent. Two "
                 "don't:\n"
                 "  acct 8842 - ledger $128.60, computed $116.20 (delta "
                 "$12.40)\n"
                 "  acct 1097 - ledger $54.10, computed $51.00 (delta $3.10)",
                 hrs_ago(0) - 2400, ""},
                {"m3", Role::Assistant,
                 "Both look like a rounding artifact in a rain credit, but "
                 "proceeding commits the batch - it's irreversible for this "
                 "cycle. Hold, or proceed and I'll flag the two for manual "
                 "follow-up?",
                 hrs_ago(0) - 1320, ""},
            };
            s.sub_agents = {
                {"t2s1", "Ledger diff scan", SubAgentState::Running,
                 "comparing 4,812 rows against the ledger"},
                {"t2s2", "Duplicate-harvest check", SubAgentState::Done,
                 "no duplicates found"},
            };
            if (const char* demo = std::getenv("HANABI_ARTIFACT_DEMO");
                demo != nullptr && std::string(demo) == "library") {
                // A second conversation, so the library's conversation
                // search and session sort have something to separate.
                s.messages.push_back(artifact_demo_row(
                    "m4", "art-notes", "notes.txt", "text/plain",
                    kArtifactDemoNotes, true, mins_ago(18)));
                s.messages.push_back(artifact_demo_row(
                    "m5", "art-pdf", "paper.pdf", "application/octet-stream",
                    kArtifactDemoPdf, true, mins_ago(16)));
            }
            if (const char* demo = std::getenv("HANABI_PLAN_DEMO");
                demo && *demo) {
                const std::string_view mode(demo);
                const bool blocked = mode == "blocked";
                const bool complete = mode == "complete";
                SessionPlan plan;
                plan.title = "Reconcile the harvest batch";
                plan.revision = blocked || complete ? 5 : 4;
                if (blocked) {
                    plan.steps = {
                        {"s5-0", "Load the harvest ledger", "4,812 rows loaded",
                         SessionPlanStep::Status::Completed},
                        {"s5-1", "Compare every account", "two mismatches found",
                         SessionPlanStep::Status::Completed},
                        {"s5-2", "Resolve the two mismatches", "needs an owner",
                         SessionPlanStep::Status::Completed},
                        {"s5-3", "Release the batch", "blocked before release",
                         SessionPlanStep::Status::Cancelled},
                    };
                } else if (complete) {
                    plan.steps = {
                        {"s5-0", "Load the harvest ledger", "4,812 rows loaded",
                         SessionPlanStep::Status::Completed},
                        {"s5-1", "Compare every account", "all accounts matched",
                         SessionPlanStep::Status::Completed},
                        {"s5-2", "Release the batch", "released safely",
                         SessionPlanStep::Status::Completed},
                    };
                } else {
                    plan.steps = {
                        {"s4-0", "Load the harvest ledger", "4,812 rows loaded",
                         SessionPlanStep::Status::Completed},
                        {"s4-1", "Compare every account", "two mismatches remain",
                         SessionPlanStep::Status::Completed},
                        {"s4-2", "Resolve the two mismatches", "checking rain credits",
                         SessionPlanStep::Status::InProgress},
                        {"s4-3", "Release or hold the batch", "",
                         SessionPlanStep::Status::Pending},
                        {"s4-4", "Replace the ledger source", "not needed",
                         SessionPlanStep::Status::Cancelled},
                    };
                }
                s.plan = std::move(plan);
                s.goal = SessionGoal{
                    "Ship a harvest batch that exactly matches the ledger",
                    "All 4,812 accounts reconcile before release",
                    blocked ? GoalPhase::Blocked
                            : (complete ? GoalPhase::Completed : GoalPhase::Active),
                    blocked ? "Waiting for the harvest owner to resolve the mismatch"
                            : (complete ? "Released after every account matched"
                                        : "Two rain-credit mismatches still need a decision"),
                    "user",
                    blocked || complete ? 3 : 2,
                };
            }
            if (const char* ask = std::getenv("HANABI_ASK_DEMO");
                ask && *ask) {
                s.pending_asks =
                    mock_pending_asks(std::string_view(ask), s.summary.id);
            }
            // HANABI_COMPOSER_DEMO: every chip the bottom row can draw, on
            // one thread. The hand-written catalog spreads them over three
            // conversations, which is why no capture could show the row
            // the reference screenshots show -- nodes, a long model with
            // its effort, skills, files and a plan competing for one line.
            // The plan and the token count keep their own knobs.
            if (const char* composer = std::getenv("HANABI_COMPOSER_DEMO");
                composer != nullptr) {
                // "running" photographs Stop in the send slot.
                if (std::string(composer) == "running")
                    s.summary.state = ThreadState::Running;
                s.attached_nodes = {"linux-box", "shared-mac"};
                s.summary.attached_nodes = s.attached_nodes;
                s.model.requested = "gpt-5.6-sol";
                s.model.serving = "gpt-5.6-sol";
                s.model.requested_effort = "high";
                s.model.model_pinned = true;
                for (const char* skill : {"presto-query", "meta-cli"}) {
                    Message m = event_row(EventKind::Skill, skill, skill,
                                          mins_ago(30));
                    m.id = std::string("composer-skill-") + skill;
                    s.messages.push_back(std::move(m));
                }
                for (int i = 0; i < 12; ++i) {
                    Message t;
                    t.id = "composer-edit-" + std::to_string(i);
                    t.role = Role::Tool;
                    t.kind = EventKind::ToolCall;
                    t.subtitle = "edit";
                    t.text = "src/orchard/file_" + std::to_string(i) + ".ts";
                    t.tool_status = "completed";
                    t.tool_input =
                        nlohmann::json{{"file_path", t.text},
                                       {"old_string", "  return delta;\n"},
                                       {"new_string", "  return share;\n"}}
                            .dump();
                    t.created_at = mins_ago(20 - i);
                    s.messages.push_back(std::move(t));
                }
            }
            // The wider accounting hello.state.tokens would carry for t2 (spec
            // 081): lifetime totals, cache split, last call, last compaction,
            // sub-agent rollup. What "Full context detail" adds to the caption.
            s.context.input_durable = 412000;
            s.context.output_durable = 38000;
            s.context.cache_read_durable = 301000;
            s.context.cache_creation_durable = 44000;
            s.context.last_call_input = 14200;
            s.context.last_call_output = 620;
            s.context.last_compaction_before = 188000;
            s.context.last_compaction_after = 41000;
            s.context.children_input = 96000;
            s.context.children_output = 7100;
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("t4", "finished, and wants you to read it", 16,
                           "active", ThreadState::Ready, ThreadTag::Review,
                           "wrote the report, ready for a look");
            s.messages = {
                {"m1", Role::System,
                 "Task: implement orchard move from Row 1 -> Row 2 with "
                 "irrigation.",
                 hrs_ago(4), ""},
                {"m2", Role::Assistant,
                 "Implemented the move with an irrigation line in "
                 "the schedule. The core of it:\n"
                 "```ts\n"
                 "function irrigate(from: Row, to: Row, daysLeft: number) {\n"
                 "  const delta = to.water - from.water;\n"
                 "  return Math.round(delta * (daysLeft / 30) * 100) / 100;\n"
                 "}\n"
                 "```\n"
                 "Wrote 18 new tests.",
                 hrs_ago(1), ""},
                {"m3", Role::Tool,
                 "make test \xe2\x86\x92 214 passed, 0 failed \xc2\xb7 lint "
                 "clean \xc2\xb7 type check clean",
                 hrs_ago(0) - 2100, "shell"},
                {"m4", Role::Assistant,
                 "Deployed to staging. Test link is ready - start at Row "
                 "1, move to Row 2, and confirm the irrigation line.",
                 mins_ago(16), ""},
            };
            for (auto& mm : s.messages) {
                if (mm.id == "m3") {
                    mm.tool_result =
                        "Running 214 tests across 18 suites\xe2\x80\xa6\n"
                        "  orchards/upgrade ... ok (26 tests)\n"
                        "  orchard/irrigation ...... ok (18 tests)\n"
                        "  schedules/lineitems ..... ok (12 tests)\n"
                        "214 passed, 0 failed in 26.0s\n"
                        "lint: clean  \xc2\xb7  typecheck: clean";
                    mm.tool_status = "completed";
                    mm.tool_duration_ms = 26000;
                }
            }
            s.sub_agents = {
                {"t4s1", "wrote the report", SubAgentState::Done,
                 "18 tests, all green"},
            };
            v.push_back(std::move(s));
        }

        // --- settled, and the long tail ---
        {
            Session s;
            s.summary = pf("r8", "quota migration, week 3", 24, "active",
                           ThreadState::Unknown, ThreadTag::None,
                           "week 3 of 6, on schedule");
            s.messages = {
                {"m1", Role::User,
                 "where is the quota migration up to?", mins_ago(40), ""},
                {"m2", Role::Assistant,
                 "Week three of six. Two of the five tenant classes are fully "
                 "on the new quota service, the third is shadowing, and the "
                 "last two are scheduled for weeks five and six. Nothing has "
                 "needed a rollback.",
                 mins_ago(24), ""},
            };
            // The event classes a real session emits and this thread is the
            // mock's sample of: a node, a skill, a spawn, a delivery, a
            // status. Built field-by-field rather than as literals because
            // EventKind is the LAST member of Message and these rows are
            // about the kind, not the author.
            s.messages.push_back(
                event_row(EventKind::Node, "od-4471.quota", "attached",
                          mins_ago(39)));
            s.messages.push_back(
                event_row(EventKind::Skill, "presto-query", "platform",
                          mins_ago(38)));
            api::Message spawned =
                event_row(EventKind::SubAgent, "tenant class 4 dry-run",
                          "Shadow class 4 against the new quota service for "
                          "an hour and report the divergences",
                          mins_ago(36));
            spawned.tool_status = "completed";
            s.messages.push_back(std::move(spawned));
            s.messages.push_back(
                event_row(EventKind::Delivery, "child",
                          "child session settled: completed\n\nNo divergences "
                          "over 61 minutes and 1.2M requests. Class 4 is safe "
                          "to cut over in week five.",
                          mins_ago(28)));
            s.messages.push_back(
                event_row(EventKind::Status, "working",
                          "shadowing class 3", mins_ago(26)));
            s.messages.push_back(
                event_row(EventKind::Plan, "",
                          "Migration cutover — 2 of 4", mins_ago(25)));
            s.messages.push_back(
                event_row(EventKind::Goal, "",
                          "Move tenant classes to new quota", mins_ago(24)));
            s.messages.push_back(event_row(EventKind::Unsupported,
                                           "quota_ledger_rebalanced", "",
                                           mins_ago(23)));
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("r1", "auto-thinning \xe2\x80\x94 thinning decision on you",
                           42, "active", ThreadState::Attention,
                           ThreadTag::Blocked,
                           "looked at the jittered backoff, one edge case left");
            s.messages = {
                {"m1", Role::User,
                 "the sync worker retries too aggressively when the upstream "
                 "is flapping. can you add jittered backoff?",
                 hrs_ago(2), ""},
                {"m2", Role::Assistant,
                 "Sure. I'll switch the fixed 200ms retry to full-jitter "
                 "exponential backoff capped at 30s and add a circuit breaker "
                 "after 5 consecutive failures. Let me find the retry loop.",
                 hrs_ago(2), ""},
                {"m3", Role::Tool, "grep -rn \"retry\" worker/ \xe2\x86\x92 11 hits",
                 hrs_ago(2), "shell"},
                {"m4", Role::Tool,
                 "edit worker/sync_loop.rs \xc2\xb7 +34 -8", hrs_ago(1), "editor"},
                {"m4b", Role::Tool,
                 "Verify the backoff math + add a property test for the jitter "
                 "bounds across 10k attempts",
                 hrs_ago(1), "spawn_agent"},
                {"m5", Role::Assistant,
                 "Backoff is in. One edge case: on a cold start the breaker "
                 "opens immediately if the very first call fails. I can seed "
                 "it half-open instead \xe2\x80\x94 want that, or leave it strict?"
                 "\n\nHere's the retry schedule I landed on:\n\n"
                 "| Attempt | Delay | Jitter |\n"
                 "|---------|-------|--------|\n"
                 "| 1 | 200ms | \xc2\xb1 50ms |\n"
                 "| 2 | 800ms | \xc2\xb1 200ms |\n"
                 "| 3 | 3.2s | \xc2\xb1 800ms |\n"
                 "| 4+ | 30s cap | full |\n",
                 mins_ago(42), ""},
            };
            for (auto& mm : s.messages)
                if (mm.role == Role::Tool) mm.tool_node = "cli:laptop";
            for (auto& mm : s.messages) {
                if (mm.role != Role::Tool) continue;
                if (mm.id == "m3") {
                    mm.tool_result =
                        "worker/sync_loop.rs:42  retry_backoff(attempt)\n"
                        "worker/sync_loop.rs:58  const MAX_RETRIES = 5\n"
                        "worker/breaker.rs:11    fn should_open()\n"
                        "\xe2\x80\xa6 8 more matches";
                    mm.tool_status = "completed";
                    mm.tool_duration_ms = 1200;
                } else if (mm.id == "m4") {
                    mm.tool_result =
                        "@@ worker/sync_loop.rs\n"
                        "- let delay = Duration::from_millis(200);\n"
                        "+ let delay = full_jitter(base, attempt).min(CAP);\n"
                        "+ if breaker.should_open() { return Err(Tripped); }\n"
                        "34 insertions(+), 8 deletions(-)";
                    mm.tool_status = "completed";
                    mm.tool_duration_ms = 3400;
                }
            }
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("r4", "oncall sweep finished \xe2\x80\x94 3 rows need "
                                 "a look",
                           51, "active", ThreadState::Ready, ThreadTag::Review,
                           "first pass done, grouped by area");
            s.messages = {
                {"m1", Role::User, "draft release notes for the 4.2 cut",
                 hrs_ago(7), ""},
                {"m2", Role::Assistant,
                 "Pulled the 62 landed changes since 4.1 and grouped them: "
                 "Performance (9), Bug fixes (31), New (7), Internal (15). "
                 "First draft is written \xe2\x80\x94 want it terser, or is this the "
                 "right level of detail?",
                 mins_ago(51), ""},
            };
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("t5", "watchdog clean for 6h", 96, "active",
                           ThreadState::Ready, ThreadTag::Review,
                           "six hours clean, nothing to do");
            s.messages = {
                {"m1", Role::System,
                 "Watchdog: poll the dev CLI every five minutes and report a "
                 "sustained failure.",
                 hrs_ago(8), ""},
                {"m2", Role::Assistant,
                 "Six hours of polling, every probe green. No restarts, no "
                 "timeouts, no degraded window. There is nothing to fix here - "
                 "read it and close it.",
                 mins_ago(96), ""},
            };
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("t3", "style guide written", 140, "idle",
                           ThreadState::Unknown, ThreadTag::Done,
                           "three variants, brand-voice clean");
            s.messages = {
                {"m1", Role::System,
                 "Task: draft welcome note copy for new orchard growers. 3 "
                 "variants, brand-voice compliant.",
                 hrs_ago(4), ""},
                {"m2", Role::Assistant,
                 "Three variants, all passing the brand-voice check:\n"
                 "  A (warmest): Welcome - your trees can now be watered "
                 "directly. Let's set up the rows.\n"
                 "  B (clearest): The rows are on. Open the valve to start "
                 "watering the orchard.\n"
                 "  C (shortest): You're in. Set up the rows.",
                 hrs_ago(3), ""},
                {"m3", Role::Assistant,
                 "Wrote the style guide up from those three. B scored highest "
                 "on clarity; A is warmest. Done here.",
                 mins_ago(140), ""},
            };
            v.push_back(std::move(s));
        }
        {
            Session s;
            // The other testified failure (`mock-failed-1`: state "failed" AND
            // a failed outcome), and the reference's other red cross.
            s.summary = pf("r2", "import failed twice", 200, "active",
                           ThreadState::Attention, ThreadTag::Failed,
                           "reproduced locally, looks like a fixture race");
            s.messages = {
                {"m1", Role::User,
                 "checkout_flow_test fails ~1 in 20 on CI. can you figure out "
                 "why?",
                 hrs_ago(6), ""},
                {"m2", Role::Assistant,
                 "Pulled the last 40 CI runs \xe2\x80\x94 **6 failures**, all on the same "
                 "assertion (`cart.total` off by one line item). Smells like a "
                 "fixture setup race in `seed_cart()`. Running it in a tight "
                 "loop locally.",
                 hrs_ago(5), ""},
                {"m3", Role::Tool,
                 "for i in $(seq 1 50); do run checkout_flow_test; done \xe2\x86\x92 "
                 "3/50 failed",
                 hrs_ago(4), "shell"},
                {"m4", Role::Assistant,
                 "Reproduced. The seed fixture and the test both write to the "
                 "cart before a barrier; the test occasionally reads mid-write. "
                 "The import failed twice on the way through. I'll add an "
                 "explicit await on fixture-ready \xe2\x80\x94 say go and I'll write it.",
                 mins_ago(200), ""},
            };
            for (auto& mm : s.messages)
                if (mm.role == Role::User) mm.sync = api::SyncState::Synced;
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("r10", "Parser PRs: oak + elm", 260, "idle",
                           ThreadState::Unknown, ThreadTag::None,
                           "read the diff, left 3 comments");
            s.messages = {
                {"m1", Role::User, "can you review the oak and elm PRs before I stamp them",
                 hrs_ago(6), ""},
                {"m2", Role::Assistant,
                 "Read all 240 lines. Logic is sound. Three things worth a "
                 "comment: the new retry has no jitter (thundering herd), one "
                 "error path swallows the cause, and the test only covers the "
                 "happy path. None are blockers \xe2\x80\x94 want me to draft the "
                 "comments?",
                 mins_ago(260), ""},
            };
            s.sub_agents = {
                {"r10s1", "verify oak", SubAgentState::Done, "clean"},
            };
            v.push_back(std::move(s));
        }
        {
            Session s;
            // Failure with NOTHING testified: the reference's `mock-outcome-2`
            // carries a failed outcome and no status bag at all, and the reference app
            // draws it the red DOT rather than the red cross — the weaker
            // shape for the weaker fact. `Unknown` is exactly that here: the
            // tag is all that is known about this thread.
            s.summary = pf("r9", "row 133 orchard diff gate", 300, "active",
                           ThreadState::Unknown, ThreadTag::Failed,
                           "the gate failed, nothing landed");
            // The transcript is PORTED, not invented: it is the reference app's
            // `mock-outcome-2` (`Mock/MockBackend.swift:752`) turn for turn —
            // the same question, the same reply, the same fenced two lines,
            // the same relative stamps, and the same `failed` outcome closing
            // the run. The sidebar half of this fixture has mirrored the reference app's
            // catalog row for row for some time, and the transcript being
            // hanabi's own words is what made the main pane unmeasurable: two
            // panes holding different sentences of different lengths cannot be
            // compared, so every pixel of difference read as content and none
            // of it as design. With the words shared, what is left is design.
            s.messages = {
                {"m1", Role::User,
                 "why is the orchard diff gate red on row 133",
                 mins_ago(320), ""},
                {"m2", Role::Assistant,
                 "The gate is not red for a code reason:\n"
                 "\n"
                 "```\n"
                 "error: no signing identity matched 'fbmacos-apps-inhouse'\n"
                 "exit 65\n"
                 "```\n"
                 "\n"
                 "That is the Autograph key, which row 133 does not have. "
                 "Nothing in the diff can fix it.",
                 mins_ago(310), ""},
            };
            // The reference app's third row is a `runFinished(outcome: "failed")`, which
            // it draws as a rule with the word centred in it. hanabi has no
            // event row, so the outcome rides on the message the run ended on
            // (api::Message::run_outcome).
            s.messages[1].run_outcome = "failed";
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("t10", "parent \xe2\x80\x94 nothing to report", 300.5,
                           "idle", ThreadState::Unknown, ThreadTag::None,
                           "concluded, kept for reference");
            s.messages = {
                {"m1", Role::System,
                 "Experiment concluded - kept for reference.", hrs_ago(9), ""},
                {"m2", Role::Assistant,
                 "Result was flat. The helper I spawned finished long ago and "
                 "agreed. Nothing to report.",
                 mins_ago(300), ""},
            };
            s.sub_agents = {
                {"t10s1", "done long ago", SubAgentState::Done,
                 "agreed with the read"},
            };
            v.push_back(std::move(s));
        }
        {
            Session s;
            s.summary = pf("r11", "Daily notes post generator", 420, "idle",
                           ThreadState::Unknown, ThreadTag::None,
                           "posted this morning, no deltas");
            s.messages = {
                {"m1", Role::System,
                 "Recurring: assemble the daily post and put it up.",
                 hrs_ago(9), ""},
                {"m2", Role::Assistant,
                 "Assembled and posted. Nothing moved beyond threshold, so the "
                 "post is the short form today.",
                 mins_ago(420), ""},
            };
            v.push_back(std::move(s));
        }
        // MARKDOWN FIXTURE: one reply whose structure is carried by headings,
        // seeded only under HANABI_MD_DEMO so the ordinary mock list is
        // unchanged. Every level 1-4 appears once, plus a "#42" line that must
        // stay body text.
        if (const char* st = std::getenv("HANABI_STOPPED_DEMO");
            st && *st && std::string(st) != "0") {
            Session s;
            s.summary = calm("rstop", "the retry sweep you stopped",
                             mins_ago(40), "idle", ThreadState::Ready,
                             "stopped fixture");
            s.messages = {
                {"st1", Role::User, "sweep every retry site and list them",
                 mins_ago(50), ""},
                {"st2", Role::Assistant,
                 "Starting with the client package. Three sites so far: the "
                 "upload loop, the token refresh, and",
                 mins_ago(45), ""},
            };
            s.messages[1].run_outcome = "interrupted";
            v.push_back(std::move(s));
        }
        if (const char* md = std::getenv("HANABI_MD_DEMO");
            md && *md && std::string(md) != "0") {
            Session s;
            s.summary = calm("rmd", "structured findings with headings",
                             hrs_ago(2), "active", ThreadState::Unknown,
                             "headings fixture");
            s.messages = {
                {"md1", Role::User, "write up what you found, with sections",
                 hrs_ago(3), ""},
                {"md2", Role::Assistant,
                 "# Release readiness\n"
                 "The rollout is ready behind the flag.\n"
                 "\n"
                 "## Findings\n"
                 "Three call sites re-parse the same payload per event.\n"
                 "\n"
                 "### Rollback plan\n"
                 "Flip the flag; no migration to undo.\n"
                 "\n"
                 "#### Owner\n"
                 "Checkout team holds the pager for this one.\n"
                 "\n"
                 "#42 is the follow-up ticket.\n"
                 "\n"
                 "| Check | Count | Status |\n"
                 "|:---|---:|:---:|\n"
                 "| call sites | 3 | open |\n"
                 "| flags | 1 | ready |",
                 hrs_ago(2), ""},
            };
            v.push_back(std::move(s));
            if (std::string(md) == "math") {
                Session m;
                m.summary = calm("rmath", "the area under the curve", hrs_ago(1), "active",
                                 ThreadState::Unknown, "inline math fixture");
                m.messages = {
                    {"mm1", Role::User, "what does the integral come to", hrs_ago(1), ""},
                    {"mm2", Role::Assistant,
                     "For a disc of radius $r$ the area is $\\pi r^2$, so at $r = 2$ it is $4\\pi$.\n"
                     "\n"
                     "The budget was $5 and $10 a seat; `echo $HOME` prints the path and $x \\to y$ "
                     "stays as typed where the face has no arrow.",
                     hrs_ago(1), ""},
                };
                v.push_back(std::move(m));
            }
            // LINKS FIXTURE: a reply carrying markdown links in prose, a
            // list, a table cell, a bare address and a query URL, plus one
            // fake bearer credential. Seeded only under HANABI_MD_DEMO=links
            // so the ordinary mock list is unchanged.
            if (std::string(md) == "links") {
                Session l;
                l.summary = calm("rlinks", "collected links with long addresses", hrs_ago(1), "active",
                                 ThreadState::Unknown, "links fixture");
                l.messages = {
                    {"ml1", Role::User, "collect the links", hrs_ago(1), ""},
                    {"ml2", Role::Assistant,
                     "See [#689](https://github.com/example-org/example-repo/pull/689) for the fix.\n"
                     "\n"
                     "- [the install guide](https://example.com/getting-started/installation-guide)\n"
                     "\n"
                     "Bare address for the road: https://example.com/getting-started/installation-guide\n"
                     "\n"
                     "Query form: https://example.com/getting-started/installation-guide?q=hello+world&page=2\n"
                     "\n"
                     "| Check | Link | Status |\n"
                     "|:---|:---|:---|\n"
                     "| fix | [#689](https://github.com/example-org/example-repo/pull/689) | open |\n"
                     "\n"
                     "Auth note: Authorization: Bearer abcdef0123456789abcdef0123456789 stays masked.",
                     hrs_ago(1), ""},
                };
                v.push_back(std::move(l));
            }
        }

        // PREVIEW FIXTURE: the cards QA kept finding rendered wrong --
        // ordinary long things a redactor shouldn't touch, markdown in a
        // preview, right-to-left text in a preview -- seeded only under
        // HANABI_PREVIEW_DEMO so the ordinary catalog doesn't move. The
        // cards wait on you and are minutes old, because Home's first
        // shelf is where a person actually meets them.
        if (const char* pv = std::getenv("HANABI_PREVIEW_DEMO");
            pv && *pv && std::string(pv) != "0") {
            Session r;
            r.summary = pf("rprevkeys", "the cache audit, with its keys", 6,
                           "active", ThreadState::Attention,
                           ThreadTag::Waiting,
                           "cache_key=user_profile_settings_v2 "
                           "token_count=1234567890");
            r.messages = {
                {"pv1", Role::User, "audit the cache and count the tokens",
                 mins_ago(20), ""},
                {"pv2", Role::Assistant,
                 "Counted token_count=123456789012345678901234567890 in "
                 "total.\n"
                 "\n"
                 "key: someVeryLongIdentifierNameThatKeepsGoingAndGoing123\n"
                 "\n"
                 "pwd: ~/projects/hanabi/src/ecs\n"
                 "\n"
                 "cache_key=user_profile_settings_v2 and "
                 "550e8400-e29b-41d4-a716-446655440000\n"
                 "\n"
                 "commit 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b, ask "
                 "person+longaddress@example.com\n"
                 "\n"
                 "The fake credentials stay masked: Authorization: Bearer "
                 "abcdef0123456789abcdef0123456789 and "
                 "\"api_key\": \"xyzfake123456789\" and "
                 "sk-proj-fakefake1234567890fakefake1234567890.",
                 mins_ago(6), ""},
            };
            v.push_back(std::move(r));
            Session md;
            md.summary = pf(
                "rprevmd", "the install guide is ready", 4, "active",
                ThreadState::Attention, ThreadTag::Waiting,
                "**Shipped** the [install guide](https://example.com/"
                "getting-started/installation-guide) and `deploy_notes`");
            md.messages = {
                {"pv3", Role::User, "ship the install guide", mins_ago(30),
                 ""},
                {"pv4", Role::Assistant,
                 "**Shipped** the [install guide](https://example.com/"
                 "getting-started/installation-guide) and `deploy_notes`.",
                 mins_ago(4), ""},
            };
            v.push_back(std::move(md));
            Session block;
            block.summary = pf(
                "rprevblock", "what the audit found", 5, "active",
                ThreadState::Attention, ThreadTag::Waiting,
                "## Findings\n- three call sites re-parse the payload\n"
                "- ~~one~~ two of them run per event");
            block.messages = {
                {"pv5", Role::User, "audit the payload path", mins_ago(30),
                 ""},
                {"pv6", Role::Assistant,
                 "## Findings\n\n- three call sites re-parse the payload\n"
                 "- two of them run per event",
                 mins_ago(5), ""},
            };
            v.push_back(std::move(block));
            // Right-to-left previews in both paragraph directions, plus
            // Hebrew, which the library doesn't order at all. The Latin
            // words are the markers a script can aim at: where they land
            // is the whole question.
            const auto rtl = [&v](const char* id, const char* title,
                                  double minutes, const char* preview) {
                Session s;
                s.summary = pf(id, title, minutes, "active",
                               ThreadState::Attention, ThreadTag::Waiting,
                               preview);
                s.messages = {
                    {"pv7", Role::User, "check the preview", mins_ago(30), ""},
                    {"pv8", Role::Assistant, preview, mins_ago(minutes), ""},
                };
                v.push_back(std::move(s));
            };
            rtl("rprevar", "the greeting reaches everyone", 1,
                "Deploy مرحبا بالعالم tonight");
            rtl("rprevarrtl", "the same greeting, their way round", 2,
                "مرحبا بالعالم 42 ملفاً");
            rtl("rprevhe", "a greeting in Hebrew too", 3,
                "Say שלום עולם aloud");
            // Colour emoji can't draw yet (#627). The card is here so a
            // capture shows the honest version: one replacement for the
            // family, one for the flag, one for the hand.
            rtl("rprevemoji", "the reactions are in", 7,
                "Family 👨‍👩‍👧‍👦 and 🇨🇦 and 👍🏽, three reactions");
        }

        // THINKING FIXTURE: a reply whose reasoning arrives as its own block,
        // marked the way the journal adapter marks it (subtitle
        // "thinking"). Seeded only under HANABI_THINKING_DEMO so the ordinary
        // mock list is unchanged.
        if (const char* tk = std::getenv("HANABI_THINKING_DEMO");
            tk && *tk && std::string(tk) != "0") {
            Session s;
            s.summary = calm("rthink", "why the retry budget ran out",
                             hrs_ago(1), "active", ThreadState::Unknown,
                             "thinking fixture");
            Message reasoning{"tk2", Role::Assistant,
                              "The backoff doubles from 200ms and the budget "
                              "is 5s, so the fifth attempt is already past it. "
                              "Worth checking whether the ceiling is per-call "
                              "or per-request before saying which.",
                              hrs_ago(1), ""};
            reasoning.subtitle = "thinking";
            reasoning.thinking_duration_ms = 6000;
            if (std::string(tk) == "blank") reasoning.text.clear();
            if (std::string(tk) == "live") {
                // The durable thinking row the live refetch lands while the
                // turn is still running, markers and all.
                s.summary.state = ThreadState::Running;
                reasoning.created_at = mock_now() - 32;
                reasoning.text =
                    "The backoff doubles from 200ms.\n"
                    "Checking whether the **ceiling** is per-call or "
                    "per-request before saying which one spends it";
                s.messages = {
                    {"tk1", Role::User, "why did the retry budget run out?",
                     hrs_ago(2), ""},
                    reasoning,
                };
            } else
            s.messages = {
                {"tk1", Role::User, "why did the retry budget run out?",
                 hrs_ago(2), ""},
                reasoning,
                {"tk3", Role::Assistant,
                 "The budget is per-request, and exponential backoff spends it "
                 "before the fifth attempt.",
                 hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        }

        // TOOL-FOLD FIXTURE: two piles whose captured output differs in size,
        // so Auto has something to decide. Seeded only under HANABI_FOLD_DEMO
        // so the ordinary mock list is unchanged.
        if (const char* fd = std::getenv("HANABI_FOLD_DEMO");
            fd && *fd && std::string(fd) != "0") {
            Session s;
            s.summary = calm("rfold", "audit the cache eviction path",
                             hrs_ago(1), "active", ThreadState::Unknown,
                             "tool fold fixture");
            Message shortA{"fd2", Role::Tool,
                           "wc -l cache/evict.rs", hrs_ago(2), "bash"};
            shortA.tool_result = "182 cache/evict.rs";
            shortA.tool_status = "completed";
            shortA.tool_duration_ms = 300;
            Message shortB{
                "fd3", Role::Tool,
                "sed -n '1,240p' cache/evict.rs && printf '%s\\n' cache-audit-complete",
                hrs_ago(2), "read"};
            shortB.tool_status = "completed";
            shortB.tool_duration_ms = 200;
            // Over kAutoResultChars, so Auto keeps this pile shut.
            Message longA{"fd5", Role::Tool, "cargo test -p cache",
                          hrs_ago(1), "test"};
            longA.tool_result =
                "running 6 tests\n"
                "test evict::lru_drops_the_oldest_entry_first ... ok\n"
                "test evict::lru_keeps_an_entry_touched_this_tick ... ok\n"
                "test evict::cap_of_zero_evicts_everything_at_once ... ok\n"
                "test evict::a_pinned_entry_survives_a_full_sweep ... ok\n"
                "test evict::eviction_is_stable_across_equal_stamps ... ok\n"
                "SWEEPBUDGET exhausted after 4096 entries\n";
            longA.tool_status = "completed";
            longA.tool_duration_ms = 9100;
            Message longB{
                "fd6", Role::Tool,
                "cargo bench -p cache --features stress-testing -- --sample-size 1000 --measurement-time 30",
                hrs_ago(1), "bench"};
            longB.tool_status = "failed";
            longB.tool_duration_ms = 40000;
            s.messages = {
                {"fd1", Role::User, "how big is the eviction path?", hrs_ago(2),
                 ""},
                shortA,
                shortB,
                {"fd4", Role::Assistant,
                 "Small — one file, and the tests cover it.", hrs_ago(2), ""},
                longA,
                longB,
                {"fd7", Role::Assistant, "Green, with one budget warning.",
                 hrs_ago(1), ""},
            };
            for (auto& mm : s.messages)
                if (mm.role == Role::Tool) mm.tool_node = "cli:laptop";
            v.push_back(std::move(s));
        }

        // TOOL-KIND FIXTURE: one call of each common kind, spelled the way the
        // wire spells it, each alone so it draws as its own row, and one pile
        // of mixed kinds. Seeded only under HANABI_TOOLS_DEMO.
        if (const char* td = std::getenv("HANABI_TOOLS_DEMO");
            td && *td && std::string(td) != "0") {
            Session s;
            s.summary = calm("rtools", "wire the retry budget",
                             hrs_ago(1), "active", ThreadState::Unknown,
                             "tool kind fixture");
            auto tool = [&](const char* id, const char* name,
                            const char* text, const char* result) {
                Message m{id, Role::Tool, text, hrs_ago(1), name};
                m.tool_result = result;
                m.tool_status = "completed";
                m.tool_duration_ms = 400;
                return m;
            };
            s.messages = {
                {"tk0", Role::User, "wire the retry budget into the worker",
                 hrs_ago(2), ""},
                tool("tk1", "read", "worker/retry.rs", "fn retry_budget()"),
                {"tk1a", Role::Assistant, "Found the budget.", hrs_ago(1), ""},
                tool("tk2", "MultiEdit", "worker/retry.rs",
                     "@@ -1,2 +1,3 @@\n-old\n+new"),
                {"tk2a", Role::Assistant, "Edited.", hrs_ago(1), ""},
                tool("tk3", "write", "worker/retry_test.rs", ""),
                {"tk3a", Role::Assistant, "Test written.", hrs_ago(1), ""},
                tool("tk4", "bash", "cargo test -p worker", "ok. 12 passed"),
                {"tk4a", Role::Assistant, "Green.", hrs_ago(1), ""},
                tool("tk5", "grep", "retry_budget", "worker/retry.rs:4"),
                {"tk5a", Role::Assistant, "One caller.", hrs_ago(1), ""},
                tool("tk6", "glob", "**/*.rs", "worker/retry.rs"),
                {"tk6a", Role::Assistant, "Three files.", hrs_ago(1), ""},
                tool("tk7", "subagent__inspect", "child 9f1e", "settled: done"),
                {"tk7a", Role::Assistant, "Child settled.", hrs_ago(1), ""},
                tool("tk8", "web__fetch", "https://docs.rs/backoff", "200 OK"),
                {"tk8a", Role::Assistant, "Read the docs.", hrs_ago(1), ""},
                tool("tk9", "weather__forecast_daily", "{\"city\":\"nyc\"}",
                     "sunny"),
                {"tk9a", Role::Assistant, "Unrelated.", hrs_ago(1), ""},
                tool("tkp1", "read", "worker/breaker.rs", "fn should_open()"),
                tool("tkp2", "bash", "wc -l worker/breaker.rs", "40"),
                tool("tkp3", "edit", "worker/breaker.rs", "@@ -1 +1 @@"),
                {"tkz", Role::Assistant, "Done.", hrs_ago(1), ""},
            };
            if (std::string(td) == "stretch") {
                auto done = [&](const char* id, int64_t at) {
                    Message m = event_row(EventKind::RunOutcome, "", "", at);
                    m.id = id;
                    m.run_outcome = "completed";
                    return m;
                };
                auto wake = [&](const char* id, int64_t at) {
                    Message m = event_row(EventKind::Delivery, "timer", "Woke up on the hourly timer", at);
                    m.id = id;
                    return m;
                };
                Message thought{"tks-th", Role::Assistant, "The flaky suite passed on its retry.",
                                mins_ago(40), "thinking"};
                thought.kind = EventKind::Thinking;
                s.messages = {
                    {"tks0", Role::User, "run the nightly checks every hour and report", hrs_ago(3), ""},
                    wake("tks-w1", mins_ago(120)),
                    tool("tks1", "bash", "zig build test", "ok. 173 passed"),
                    tool("tks2", "grep", "FLAKY", "tests/ui/the_unread_divider.e2e:3"),
                    done("tks-d1", mins_ago(118)),
                    wake("tks-w2", mins_ago(60)),
                    tool("tks3", "bash", "zig build test", "ok. 173 passed"),
                    tool("tks4", "bash", "zig build test -- flaky", "ok after retry"),
                    thought,
                    tool("tks5", "read", "tests/ui/the_unread_divider.e2e", "wait_frames 20"),
                    done("tks-d2", mins_ago(39)),
                    {"tks-rep", Role::Assistant,
                     "Both hourly runs are green; the unread-divider fixture needed one retry at 02:00.",
                     mins_ago(38), ""},
                    {"tks-u2", Role::User, "thanks, keep going", mins_ago(20), ""},
                    tool("tks6", "bash", "zig build test", "ok. 173 passed"),
                    {"tks-end", Role::Assistant, "03:00 run green.", mins_ago(18), ""},
                };
                for (auto& m : s.messages)
                    if (m.role == Role::Tool) m.created_at = m.id == "tks6" ? mins_ago(19) : m.id < std::string("tks3") ? mins_ago(119) : mins_ago(58);
                s.summary.state = ThreadState::Ready;
            }
            if (std::string(td) == "narration") {
                auto step = [&](const char* id, const char* text, int64_t at) {
                    Message m{id, Role::Tool, text, at, "step"};
                    m.tool_input = nlohmann::json{{"text", text}}.dump();
                    m.tool_status = "completed";
                    return m;
                };
                Message unreadable{"tkn-raw", Role::Tool, "step", mins_ago(8), "step"};
                unreadable.tool_input = R"({"text":""})";
                unreadable.tool_status = "completed";
                s.messages = {
                    {"tkn0", Role::User, "find why the settings search misses the row", mins_ago(12), ""},
                    step("tkn1", "Reading the settings catalog to find the row", mins_ago(11)),
                    tool("tkn2", "grep", "revealRow", "settings_system.h:702"),
                    tool("tkn3", "read", "src/ecs/settings_system.h", "void reveal(AppComponent& app"),
                    step("tkn4", "The jump adds the scroll offset to a layout position; writing the fix", mins_ago(10)),
                    tool("tkn5", "Edit", "src/ecs/settings_system.h", "@@ -1,2 +1,3 @@\n-old\n+new"),
                    unreadable,
                    {"tkn-rep", Role::Assistant, "Fixed: the reveal centres the row once.", mins_ago(7), ""},
                };
                for (auto& m : s.messages)
                    if (m.role == Role::Tool && m.created_at == hrs_ago(1)) m.created_at = mins_ago(10);
                s.summary.state = ThreadState::Ready;
            }
            if (std::string(td) == "settled") {
                // A foreground call the wire still calls running in a
                // thread that has plainly settled, beside a background
                // call that really can outlive its turn.
                Message stale{"tkstale", Role::Tool, "cargo test --workspace",
                              hrs_ago(3), "bash"};
                stale.tool_status = "running";
                stale.tool_intent_ms = hrs_ago(3) * 1000;
                Message bg{"tkbg2", Role::Tool, "zig build gate", mins_ago(2), "bash"};
                bg.tool_status = "running";
                bg.tool_background = true;
                s.messages = {
                    {"tks0", Role::User, "run the checks", hrs_ago(4), ""},
                    stale,
                    {"tks1", Role::Assistant, "That run ended without a finish.", hrs_ago(2), ""},
                    bg,
                    {"tks2", Role::Assistant, "The gate is still in the background.", mins_ago(1), ""},
                };
                s.summary.state = ThreadState::Ready;
            } else if (std::string(td) == "pace") {
                Message bg{"tkbg", Role::Tool, "zig build gate", mins_ago(2), "bash"};
                bg.tool_status = "running";
                bg.tool_background = true;
                bg.tool_timeout_ms = 7200000;
                bg.tool_check_ms = 600000;
                Message slow{"tkslow", Role::Tool, "cargo test --workspace", mins_ago(1), "bash"};
                slow.tool_status = "running";
                slow.tool_timeout_ms = 600000;
                slow.tool_check_ms = 30000;
                Message fresh{"tkfresh", Role::Tool, "ls", mock_now(), "bash"};
                fresh.tool_status = "running";
                fresh.tool_check_ms = 30000;
                s.messages.push_back(bg);
                s.messages.push_back(slow);
                s.messages.push_back(fresh);
                s.summary.state = ThreadState::Running;
            }
            v.push_back(std::move(s));
        }

        // DISPLAY-MODE FIXTURE: one ordinary turn with every row a display
        // mode has an opinion about -- thinking, successful calls, a short
        // sub-agent update a later reply replaces, an approval, and a call
        // that timed out -- plus a second thread whose turns are taller
        // than a window, so turn stepping and the landing position can be
        // told apart from a scroll that merely moved. Invented data, seeded
        // only under HANABI_DISPLAY_DEMO.
        if (const char* dd = std::getenv("HANABI_DISPLAY_DEMO");
            dd && *dd && std::string(dd) != "0") {
            Session s;
            s.summary = calm("rdisplay", "fix the empty-album export",
                             hrs_ago(1), "active", ThreadState::Unknown,
                             "display mode fixture");
            const auto call = [](const char* id, const char* name,
                                 const char* text, const char* result,
                                 const char* status, int64_t at,
                                 int64_t ms) {
                Message m{id, Role::Tool, text, at, name};
                m.kind = EventKind::ToolCall;
                m.tool_result = result;
                m.tool_status = status;
                m.tool_duration_ms = ms;
                m.tool_intent_ms = at * 1000;
                m.tool_settled_ms = at * 1000 + ms;
                return m;
            };
            Message think{"dm2", Role::Assistant,
                          "The exporter probably waits for a first photo "
                          "that never arrives. I'll read the queue before "
                          "touching it.",
                          hrs_ago(2) + 60, "thinking"};
            think.kind = EventKind::Thinking;
            think.thinking_duration_ms = 9000;
            Message wake{"dm7", Role::System,
                         "The probe reproduced the stall with an empty "
                         "album and no other changes.",
                         hrs_ago(2) + 420,
                         "sub-agent 'export probe' finished (completed)"};
            wake.kind = EventKind::Delivery;
            wake.wake_detail = "subscription: sub-7\nkind: child";
            Message ask{"dm10", Role::System,
                        "Run the full export suite against the sample "
                        "library? It rewrites the sample thumbnails.",
                        hrs_ago(2) + 600, "bash"};
            ask.kind = EventKind::Ask;
            ask.ask_mut().kind = "approval";
            ask.ask_mut().tool = "bash";
            ask.ask_mut().action = "accept";
            ask.ask_mut().by = "user";
            ask.ask_mut().answer = "Approved for this run.";
            ask.ask_mut().settled_at = hrs_ago(2) + 660;
            s.messages = {
                {"dm1", Role::User,
                 "The photo export stalls whenever an album is empty. Can "
                 "you find why and fix it without changing non-empty "
                 "exports?",
                 hrs_ago(2), ""},
                think,
                {"dm3", Role::Assistant,
                 "I'll trace the queue first, then check what an empty "
                 "album hands it.",
                 hrs_ago(2) + 120, ""},
                call("dm4", "grep", "wait_for_first_photo",
                     "src/export/album_queue.cpp:88", "completed",
                     hrs_ago(2) + 180, 400),
                {"dm5", Role::Assistant,
                 "The queue waits for a first photo before it will close "
                 "the album, so an empty one never closes.",
                 hrs_ago(2) + 240, ""},
                call("dm6", "read", "src/export/album_queue.cpp",
                     "void AlbumQueue::close_album()", "completed",
                     hrs_ago(2) + 300, 900),
                {"dm6a", Role::Assistant,
                 "The close path confirms it: no first photo, no close.",
                 hrs_ago(2) + 360, ""},
                wake,
                {"dm8", Role::Assistant,
                 "The probe agrees, so I'll close empty albums at once "
                 "and leave the photo path alone.",
                 hrs_ago(2) + 480, ""},
                call("dm9", "edit", "src/export/album_queue.cpp",
                     "@@ -84,6 +84,8 @@\n+  if (album.empty()) return "
                     "finish(album);",
                     "completed", hrs_ago(2) + 540, 700),
                ask,
                call("dm11", "bash", "zig build test -- export-full",
                     "[timed out] thumbnail cache did not answer in 120s",
                     "failed", hrs_ago(2) + 720, 120000),
                {"dm12", Role::Assistant,
                 "The empty case is fixed, and the queue's own tests "
                 "pass. The full suite timed out in the thumbnail cache, "
                 "though, so I haven't called that green.",
                 hrs_ago(1), ""},
            };
            s.messages.back().run_outcome = "completed";
            v.push_back(std::move(s));

            Session turns;
            turns.summary = calm("rturns", "plan the reading room",
                                 hrs_ago(1), "active", ThreadState::Unknown,
                                 "turn stepping fixture");
            const char* prompts[] = {
                "First prompt: where should the shelves go?",
                "Second prompt: what about the light?",
                "Third prompt: can the desk stay?",
                "Fourth prompt: what does it cost?",
                "Fifth prompt: when can we start?",
            };
            for (int t = 0; t < 5; ++t) {
                turns.messages.push_back(
                    {"rt-u" + std::to_string(t), Role::User, prompts[t],
                     hrs_ago(6 - t), ""});
                std::string reply =
                    "Answer " + std::to_string(t + 1) + " begins here.\n\n";
                for (int k = 0; k < 14; ++k)
                    reply +=
                        "The room keeps its easy chair by the window, and "
                        "the shelves carry the wall without crowding the "
                        "door or stealing the morning light from the desk."
                        "\n\n";
                reply += "Answer " + std::to_string(t + 1) + " ends here.";
                turns.messages.push_back(
                    {"rt-a" + std::to_string(t), Role::Assistant, reply,
                     hrs_ago(6 - t) + 600, ""});
            }
            v.push_back(std::move(turns));
        }

        // SERVING-MODEL FIXTURE: one thread answered by a fallback model,
        // one pinned to a model of its own. Seeded only under
        // HANABI_MODEL_DEMO.
        if (const char* md = std::getenv("HANABI_MODEL_DEMO");
            md && *md && std::string(md) != "0") {
            Session fb;
            fb.summary = calm("rmodel", "rewrite the onboarding email",
                              hrs_ago(1), "active", ThreadState::Unknown,
                              "serving model fixture");
            fb.messages = {
                {"md1", Role::User, "rewrite the onboarding email", hrs_ago(2), ""},
                {"md2", Role::Assistant, "Here is a warmer draft.", hrs_ago(1), ""},
            };
            fb.model.harness_default = "claude-fable-5";
            fb.model.requested = "claude-fable-5";
            fb.model.serving = "claude-opus-4-8";
            fb.model.fallback = true;
            v.push_back(std::move(fb));

            Session pin;
            pin.summary = calm("rpinned", "port the parser",
                               hrs_ago(1), "active", ThreadState::Unknown,
                               "pinned model fixture");
            pin.messages = {
                {"mp1", Role::User, "port the parser", hrs_ago(2), ""},
                {"mp2", Role::Assistant, "Ported.", hrs_ago(1), ""},
            };
            pin.model.harness_default = "claude-fable-5";
            pin.model.requested = "gpt-5.5";
            pin.model.serving = "gpt-5.5";
            pin.model.model_pinned = true;
            v.push_back(std::move(pin));
        }

        if (const char* ed = std::getenv("HANABI_ELEMENTS_DEMO");
            ed && *ed && std::string(ed) != "0") {
            Session s;
            s.summary = calm("relements", "shard health table",
                             hrs_ago(1), "active", ThreadState::Unknown,
                             "element rows fixture");
            s.messages = {
                {"1", Role::User, "show me the shard health table", hrs_ago(2), ""},
                {"2", Role::Assistant, "Here is the current shard health.",
                 hrs_ago(2), ""},
                {"4", Role::Assistant,
                 "Shard C recovered; the table above is updated in place.",
                 hrs_ago(1), ""},
                {"7", Role::Assistant, "Nothing else needs you.", hrs_ago(1), ""},
            };
            ElementFacts table;
            table.instance = "shard-health";
            table.revision = 1;
            table.placement = "pinned";
            table.element = "std/Table";
            table.title = "Shard health";
            table.projection = "| shard | status | lag |\n| A | ok | 0s |\n| B | ok | 3s |";
            table.run = 1;
            elements::fold_element(s.messages, table, 3, hrs_ago(2));
            table.revision = 2;
            table.projection =
                "| shard | status | lag |\n| A | ok | 0s |\n| B | ok | 1s |\n| C | ok | 0s |";
            elements::fold_element(s.messages, table, 5, hrs_ago(1));

            // A table whose projection is the server's one-line summary and
            // whose cells ride the tree's props -- the shape that drew as a
            // summary with no values (iss-xxxx); the same reader the wire runs.
            // Only under HANABI_ELEMENTS_TABLE=1, so the thread the export
            // fixtures read byte for byte is unchanged.
            if (const char* et = std::getenv("HANABI_ELEMENTS_TABLE"); et != nullptr && *et == '1') {
            ElementFacts audit;
            audit.instance = "time-audit";
            audit.revision = 1;
            audit.placement = "inline";
            audit.element = "std/Table";
            audit.title = "Time audit";
            audit.projection = "Table: 3 rows (Activity, Measured)";
            audit.run = 1;
            audit.table_text = elements::table_text_from_props(
                audit.element,
                nlohmann::json{{"cols", nlohmann::json::array({"Activity", "Measured"})},
                               {"rows", nlohmann::json::array({nlohmann::json::array({"Reading the issue", "4 min"}),
                                                               nlohmann::json::array({"Building", 11}),
                                                               nlohmann::json::array({"Full gate", "21 min"})})}});
            elements::fold_element(s.messages, audit, 7, hrs_ago(1));
            }
            // A Card around a std/Table (the reference's D123456789): the
            // projection carries the table's summary line among the card's
            // own lines, and the row draws the rows in that line's place.
            // Only under HANABI_ELEMENTS_CARD_TABLE=1, for the same reason.
            if (const char* ct = std::getenv("HANABI_ELEMENTS_CARD_TABLE"); ct != nullptr && *ct == '1') {
                const nlohmann::json tableProps{
                    {"caption", "Steps"},
                    {"cols", nlohmann::json::array({"Step", "Took"})},
                    {"rows", nlohmann::json::array({nlohmann::json::array({"Lint", "2 min"}),
                                                    nlohmann::json::array({"Unit tests", "6 min"})})}};
                const nlohmann::json tree{
                    {"t", "std/Card"},
                    {"p", {{"title", "Gate run"}}},
                    {"c", nlohmann::json::array({nlohmann::json{{"t", "std/Text"}, {"p", {{"text", "All green."}}}},
                                                 nlohmann::json{{"t", "std/Table"}, {"p", tableProps}}})}};
                ElementFacts card;
                card.instance = "gate-run";
                card.revision = 1;
                card.placement = "inline";
                card.element = "std/Card";
                card.title = "Gate run";
                card.projection = "Gate run\nAll green.\n" + elements::table_summary(tableProps);
                card.run = 1;
                card.table_text = elements::container_text_from_tree(card.element, card.projection, tree);
                elements::fold_element(s.messages, card, 8, hrs_ago(1));
            }

            ElementFacts note;
            note.instance = "fence-note";
            note.revision = 1;
            note.placement = "inline";
            note.element = "std/Note";
            note.projection =
                "Quote the query as ```sql ... ``` in the doc; **these ticks and "
                "stars are literal** and <b>so is this</b>.";
            note.run = 1;
            elements::fold_element(s.messages, note, 6, hrs_ago(1));

            if (const char* ek = std::getenv("HANABI_ELEMENTS_KINDS"); ek != nullptr && *ek == '1') {
                ElementFacts dot;
                dot.instance = "svc-health"; dot.revision = 1; dot.placement = "inline";
                dot.element = "std/StatusDot"; dot.title = "Service health";
                dot.projection = "Serving"; dot.table_text = "Serving"; dot.native_tone = "success"; dot.run = 1;
                elements::fold_element(s.messages, dot, 9, hrs_ago(1));
                ElementFacts list;
                list.instance = "svc-list"; list.revision = 1; list.placement = "inline";
                list.element = "std/ItemList"; list.title = "Queue";
                list.projection = "2 items"; list.table_text = "Queue\n\xe2\x80\xa2 First item\n\xe2\x80\xa2 Second item"; list.run = 1;
                elements::fold_element(s.messages, list, 10, hrs_ago(1));
                // W45 blitz (the reference): rows built through the real
                // parser, so reverting element_kinds.h empties them and the
                // e2e goes red (projection below deliberately differs).
                ElementFacts empty; empty.instance = "blitz-empty"; empty.revision = 1; empty.placement = "inline";
                empty.element = "std/EmptyState"; empty.title = "Inbox zero"; empty.projection = "nothing here";
                empty.table_text = elements::native_text_from_tree("std/EmptyState", nlohmann::json{{"p", {{"title", "All caught up"}, {"description", "No new items"}}}}); empty.run = 1;
                elements::fold_element(s.messages, empty, 11, hrs_ago(1));
                ElementFacts crumbs; crumbs.instance = "blitz-crumbs"; crumbs.revision = 1; crumbs.placement = "inline";
                crumbs.element = "std/Breadcrumbs"; crumbs.title = "Trail"; crumbs.projection = "3 crumbs";
                crumbs.table_text = elements::native_text_from_tree("std/Breadcrumbs", nlohmann::json{{"p", {{"items", nlohmann::json::array({nlohmann::json{{"label", "Home"}}, nlohmann::json{{"label", "Queue"}}, nlohmann::json{{"label", "Detail"}}})}}}}); crumbs.run = 1;
                elements::fold_element(s.messages, crumbs, 12, hrs_ago(1));
                ElementFacts sw; sw.instance = "blitz-switch"; sw.revision = 1; sw.placement = "inline";
                sw.element = "std/Switch"; sw.title = "Prefs"; sw.projection = "toggle";
                sw.table_text = elements::native_text_from_tree("std/Switch", nlohmann::json{{"p", {{"label", "Alerts"}, {"on", true}}}}); sw.run = 1;
                elements::fold_element(s.messages, sw, 13, hrs_ago(1));
                // std/Chart from rows+encoding (the data layer), only
                // under HANABI_ELEMENTS_CHART so the kinds rows above keep
                // their one-screen fixture: built through the real
                // converter, so reverting it empties the plot and the e2e
                // goes red (projection deliberately a one-line summary).
                if (const char* ec = std::getenv("HANABI_ELEMENTS_CHART"); ec != nullptr && *ec == '1') {
                    ElementFacts chart; chart.instance = "queue-chart"; chart.revision = 1; chart.placement = "inline";
                    chart.element = "std/Chart"; chart.title = "Queue depth by region"; chart.projection = "Chart: 2 series";
                    auto chartNative = elements::native_from_tree("std/Chart", nlohmann::json{{"t", "std/Chart"}, {"p", {{"title", "Queue depth by region"}, {"kind", "line"}, {"yLabel", "jobs"}, {"rows", nlohmann::json::array({nlohmann::json{{"day", "Mon"}, {"queue", "deletions"}, {"depth", 4}}, nlohmann::json{{"day", "Mon"}, {"queue", "exports"}, {"depth", 1}}, nlohmann::json{{"day", "Tue"}, {"queue", "deletions"}, {"depth", 7}}, nlohmann::json{{"day", "Tue"}, {"queue", "exports"}, {"depth", 3}}})}, {"encoding", {{"x", "day"}, {"y", "depth"}, {"color", "queue"}}}}}});
                    chart.table_text = chartNative.text; chart.chart_source = chartNative.chart_source; chart.run = 1;
                    elements::fold_element(s.messages, chart, 14, hrs_ago(1));
                }
            }

            ElementFacts card;
            card.instance = "run-summary";
            card.revision = 1;
            card.placement = "artifact";
            card.element = "std/Card";
            card.title = "Run summary";
            card.artifact_id = "art_9";
            card.artifact_version_id = "v1";
            card.run = 1;
            elements::fold_element(s.messages, card, 8, hrs_ago(1));
            v.push_back(std::move(s));
        }


        // Annotated element trees, one screen per value, so each e2e can
        // screenshot what it asserts. The trees are wire-shaped -- own text,
        // a layout for a kind Hanabi does not claim, live rows -- because
        // that is the whole point of keeping them.
        if (const char* tr = std::getenv("HANABI_ELEMENTS_TREE"); tr != nullptr && *tr) {
            const std::string which = tr;
            Session s;
            s.summary = calm("relementtree", "annotated element cards", hrs_ago(1),
                             "active", ThreadState::Unknown, "element tree fixture");
            s.messages = {{"t1", Role::User, "show me the card", hrs_ago(2), ""}};
            s.elements_advertised = true;
            s.access = SessionAccess::Owner;
            const auto add = [&](const char* instance, const char* kind, const char* tree,
                                 std::uint64_t seq) {
                ElementFacts f;
                f.instance = instance; f.revision = 1; f.placement = "inline";
                f.element = kind; f.projection = "projection the tree should replace";
                f.run = 1; f.tree_json = elements::tree_bytes(nlohmann::json::parse(tree));
                elements::fold_element(s.messages, f, seq, hrs_ago(1));
            };
            if (which == "card") {
                add("rollout", "std/Card", R"JSON({"t":"std/Card","i":"rollout","o":"Rollout","p":{"title":"Rollout","subtitle":"journal server 2026-10-16","info":"Phase 3 waits on CI."},"c":[
                  {"t":"std/Progress","o":"Phase 3 of 3: 80%","p":{"label":"Phase 3 of 3","value":80}},
                  {"t":"std/KeyValue","o":"Region atn","p":{"pairs":[["Region","atn"],["Owner","paul"],["Started","2026-10-16"]]}},
                  {"t":"std/Callout","o":"Heads up","p":{"tone":"warning","title":"Heads up"},"c":["Two diffs have waited on CI for more than an hour."]},
                  {"t":"std/Switch","i":"wrap","o":"Wrap","a":true,"p":{"label":"Wrap","on":false}},
                  {"t":"std/Table","o":"Table: 3 rows","p":{"cols":["Stage","State"],"rows":[["canary","shipped"],["10%","shipped"],["100%","queued"]]}},
                  {"t":"std/Text","o":"Next check in 10 minutes.","c":["Next check in 10 minutes."]},
                  {"t":"std/Actions","i":"rollout-actions","o":"Advance","a":true,"p":{"buttons":[{"id":"advance","label":"Advance phase","tone":"primary"},{"id":"hold","label":"Hold"}]}}
                ]})JSON", 3);
            } else if (which == "table") {
                add("audit", "std/Card", R"JSON({"t":"std/Card","i":"audit","o":"Queue audit","p":{"title":"Queue audit","subtitle":"figures, formats and tools"},"c":[
                  {"t":"std/Table","i":"audit-table","o":"Table: 6 rows","p":{"caption":"By region","cols":["Region","Jobs","Share","Change","Revenue","p","Trend"],"formats":["text","compact","percent","delta","usd","pvalue","sparkline"],"sortable":true,"filter":true,"copy":true,"totals":true,"pageSize":4,"rows":[
                    ["atn",1240000,0.42,1204,98400,0.004,[3,5,4,8,7,9]],
                    ["prn",860000,0.29,-340,61100,0.13,[8,7,7,5,6,5]],
                    ["frc",410000,0.14,95,29800,0.0004,[2,3,3,4,4,5]],
                    [{"text":"D123456","href":"https://tracker.example.test/D123456"},220000,0.08,12,14200,0.42,[4,4,5,4,5,5]],
                    ["lhr",130000,0.05,-18,9100,0.9,[5,4,4,4,3,3]],
                    ["sin",60000,0.02,4,4300,0.07,[1,2,2,3,3,3]]]}},
                  {"t":"std/Steps","o":"Steps","p":{"title":"Run","steps":[
                    {"label":"Build","status":"completed","durationMs":192000},
                    {"label":"Unit tests","status":"completed","detail":"187 of 187 green","durationMs":480},
                    {"label":"Screenshots","status":"in_progress","detail":"four screens"},
                    {"label":"Land","status":"pending"}]}}
                ]})JSON", 3);
            } else if (which == "confirm") {
                add("ship", "std/Card", R"JSON({"t":"std/Card","i":"ship","o":"Ship it","p":{"title":"Ship it"},"c":[
                  {"t":"std/Confirm","i":"ship-confirm","o":"Ship the queue fix?","a":true,"p":{"prompt":"Ship the queue fix?","confirmLabel":"Ship","declineLabel":"Not yet"}}
                ]})JSON", 3);
            } else if (which == "chart") {
                add("charts", "std/Card", R"JSON({"t":"std/Card","i":"charts","o":"Charts","p":{"title":"Queue depth"},"c":[
                  {"t":"std/Chart","o":"Chart","p":{"title":"Depth by queue","kind":"bar","categories":["Mon","Tue","Wed","Thu","Fri"],"series":[{"name":"deletions","values":[4,7,5,9,6]},{"name":"exports","values":[1,3,2,4,5]}],"references":[{"value":8,"label":"budget"}],"yLabel":"jobs"}},
                  {"t":"std/Chart","o":"Chart","p":{"title":"Share of work","kind":"donut","segments":[{"label":"trees","value":42},{"label":"tables","value":28},{"label":"charts","value":18},{"label":"live","value":12}]}}
                ]})JSON", 3);
            } else if (which == "live") {
                add("queue", "std/Card", R"JSON({"t":"std/Card","i":"queue","o":"Live","p":{"title":"Live queue"},"c":[
                  {"t":"std/Query","o":"Live query","p":{"declared":"design_review.queue","each":"diffs","key":"id","empty":"Nothing here."},"c":[
                    {"t":"std/Card","o":"{row.title}","p":{"title":"{row.id}  {row.title}","subtitle":"{row.state}"},"c":[
                      {"t":"std/Progress","o":"progress","p":{"label":"Progress","value":"{row.pct}"}}]}]},
                  {"t":"app/Diff","o":"D123456","p":{"id":"D123456","title":"the agent's stale title"}}
                ]})JSON", 3);
            } else if (which == "icons") {
                add("marks", "std/Card", R"JSON({"t":"std/Card","i":"marks","o":"Marks","p":{"title":"Marks","subtitle":"badges and icons carry shapes"},"c":[
                  {"t":"std/Stack","o":"Badges","p":{"direction":"row","gap":"sm"},"c":[
                    {"t":"std/Badge","o":"Passed","p":{"tone":"ok"},"c":["Passed"]},
                    {"t":"std/Badge","o":"Done","p":{"tone":"ok"},"c":["Done"]},
                    {"t":"std/Badge","o":"Pending","p":{"tone":"info"},"c":["Pending"]},
                    {"t":"std/Badge","o":"Failed","p":{"tone":"danger"},"c":["Failed"]},
                    {"t":"std/Badge","o":"Cancelled","p":{"tone":"neutral"},"c":["Cancelled"]},
                    {"t":"std/Badge","o":"Blocked","p":{"tone":"danger"},"c":["Blocked"]},
                    {"t":"std/Badge","o":"Beta","p":{"tone":"neutral"},"c":["Beta"]}]},
                  {"t":"std/Icon","o":"calendar","p":{"name":"calendar","size":"lg","label":"Calendar"}},
                  {"t":"std/Icon","o":"person","p":{"name":"person","size":"lg","label":"Person"}},
                  {"t":"std/Icon","o":"warning","p":{"name":"warning","size":"lg","label":"Warning"}},
                  {"t":"std/Icon","o":"error","p":{"name":"error","size":"lg","label":"Error"}},
                  {"t":"std/Icon","o":"delete","p":{"name":"delete","size":"lg","label":"Delete"}},
                  {"t":"std/Icon","o":"edit","p":{"name":"edit","size":"lg","label":"Edit"}},
                  {"t":"std/Icon","o":"undo","p":{"name":"undo","size":"lg","label":"Undo"}},
                  {"t":"std/Icon","o":"reopen","p":{"name":"reopen","size":"lg","label":"Reopen"}},
                  {"t":"std/Spinner","o":"Working","p":{"label":"Working"}}
                ]})JSON", 3);
            } else {
                // Ladder: an unknown kind with a filled layout, a fallen
                // control, and the one door.
                add("widget", "std/Card", R"JSON({"t":"std/Card","i":"widget","o":"Widget","p":{"title":"From a collection Hanabi has never heard of"},"c":[
                  {"t":"acme/Gauge","o":"Gauge at 62","lp":true,"a":true,
                   "l":{"t":"std/Stack","c":[{"t":"std/Heading","o":"Capacity","p":{"level":3},"c":["Capacity"]},{"t":"std/Progress","o":"62%","p":{"label":"Used","value":62}},{"t":"std/Children"}]},
                   "c":[{"t":"std/Text","o":"The real child, standing at the mark.","c":["The real child, standing at the mark."]}]},
                  {"t":"acme/Mystery","o":"Its own text still reads, and its children still climb.","c":[
                    {"t":"std/Badge","o":"nested","p":{"tone":"ok"},"c":["nested badge"]}]}
                ]})JSON", 3);
            }
            v.push_back(std::move(s));
        }

        // CODE FIXTURE: one reply carrying fenced blocks in several
        // languages, seeded only under HANABI_CODE_DEMO so the ordinary mock
        // list is unchanged. Each block is chosen to exercise a different part
        // of the scanner: a Python docstring and a # comment, a C++ block
        // comment that spans two lines, a shell pipeline, and JSON literals.
        // Markdown images: a file on this Mac (drawn), an app-relative web
        // address and a repo path (chips). Only under HANABI_MD_IMAGE_DEMO.
        if (const char* rs = std::getenv("HANABI_READ_SEQ_DEMO"); rs && *rs == '1') {
            Session s;
            s.summary = calm("rseq", "the read cursor", mins_ago(1), "active",
                             ThreadState::Unknown, "read seq fixture");
            s.summary.last_seq = 6;
            s.messages = {
                {"1", Role::User, "first question", hrs_ago(6), ""},
                {"2", Role::Assistant, "first answer", hrs_ago(5), ""},
                {"3", Role::User, "second question", hrs_ago(4), ""},
                {"4", Role::Assistant, "second answer", hrs_ago(3), ""},
                {"5", Role::User, "third question", hrs_ago(2), ""},
                {"6", Role::Assistant, "third answer", hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        }
        if (const char* bt = std::getenv("HANABI_BIG_TABLE_DEMO"); bt && *bt == '1') {
            Session s;
            s.summary = calm("rbigtable", "the shard table", hrs_ago(1), "active",
                             ThreadState::Unknown, "big table fixture");
            std::string table =
                "Every shard:\n\n| Shard | Rows | Region | Primary | Replica | Last compaction | "
                "A very long description column that will not fit the lane at all |\n"
                "|---|---:|---|---|---|---|---|\n";
            for (int i = 1; i <= 60; ++i)
                table += "| shard-" + std::to_string(i) + " | " + std::to_string(i * 1000) +
                         " | us-east-" + std::to_string(1 + i % 3) + " | db-primary-" +
                         std::to_string(i) + ".internal | db-replica-" + std::to_string(i) +
                         ".internal | 2026-10-1" + std::to_string(i % 7) + " 0" +
                         std::to_string(i % 10) + ":00 | row " + std::to_string(i) +
                         " of the shard health table, with notes that run on and on |\n";
            s.messages = {
                {"bt1", Role::User, "show me every shard", hrs_ago(2), ""},
                {"bt2", Role::Assistant, table, hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        }
        if (const char* dd = std::getenv("HANABI_DIFF_DEMO"); dd && *dd == '1') {
            Session s;
            s.summary = calm("rdiff", "the retry budget patch", hrs_ago(1), "active",
                             ThreadState::Unknown, "diff card fixture");
            s.messages = {
                {"df1", Role::User, "show me the patch", hrs_ago(2), ""},
                {"df2", Role::Assistant,
                 "Here is the change.\n\n```diff\n"
                 "--- a/src/worker/retry.rs\n+++ b/src/worker/retry.rs\n"
                 "@@ -1,3 +1,4 @@\n fn retry_budget() -> u32 {\n-    5\n+    8\n"
                 "+    // room for the fifth attempt\n }\n```\n\n"
                 "And a plain block for comparison:\n\n```rust\nfn a() {}\n```",
                 hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        }
        if (const char* dd = std::getenv("HANABI_DIFF_DEMO"); dd && *dd == '2') {
            // One function the formatter reindented whole, with a handful
            // of real changes inside the noise: the patch a reader needs
            // split layout and hidden whitespace for. Thirteen of its
            // twenty changed lines differ only in whitespace.
            Session s;
            s.summary = calm("rdiffwide", "the retry policy refactor", hrs_ago(1), "active",
                             ThreadState::Unknown, "diff card fixture");
            s.messages = {
                {"dw1", Role::User, "show me the refactor", hrs_ago(2), ""},
                {"dw2", Role::Assistant,
                 "The formatter touched the whole function. The real changes are the "
                 "ceiling, the backoff cap, and the metrics.\n\n```diff\n"
                 "--- a/harvest/retry_policy.cpp\n"
                 "+++ b/harvest/retry_policy.cpp\n"
                 "@@ -5,26 +5,26 @@\n"
                 " namespace harvest {\n"
                 " \n"
                 " RetryPlan retry_plan_for(const Batch& batch, const Clock& clock, const Limits& limits) {\n"
                 "-  const int attempts   = batch.attempts_so_far();\n"
                 "-  const auto age       = clock.now() - batch.created_at();\n"
                 "-  const auto ceiling   = std::chrono::seconds(30);\n"
                 "-  const auto window    = limits.window_for(batch.kind(), batch.region());\n"
                 "-  const bool exhausted = attempts >= limits.max_attempts;\n"
                 "-  if (exhausted || age > ceiling) {\n"
                 "-    return RetryPlan::give_up(batch.id(), \"retry budget exhausted\");\n"
                 "-  }\n"
                 "-  if (!window.contains(clock.now())) {\n"
                 "-    return RetryPlan::wait_until(batch.id(), window.next_open(clock.now()));\n"
                 "-  }\n"
                 "-  const auto base      = std::chrono::milliseconds(250<<attempts);\n"
                 "-  const auto jitter    = jitter_for(batch.id(), attempts, limits.jitter_seed);\n"
                 "-  const auto delay     = std::min(base+jitter, ceiling);\n"
                 "-  const auto deadline  = clock.now() + delay;\n"
                 "-  // Legacy batches predate the deadline field and need the old path.\n"
                 "-  const bool legacy    = batch.version() < 3;\n"
                 "-  const auto priority  = priority_for(batch.kind(), attempts, age);\n"
                 "-  log_retry(batch.id(), attempts+1, delay, priority);\n"
                 "-  return RetryPlan{batch.id(), attempts + 1, deadline, priority, legacy, \"scheduled\"};\n"
                 "+    const int attempts = batch.attempts_so_far();\n"
                 "+    const auto age = clock.now() - batch.created_at();\n"
                 "+    const auto ceiling = std::chrono::seconds(45);\n"
                 "+    const auto window = limits.window_for(batch.kind(), batch.region());\n"
                 "+    const bool exhausted = attempts >= limits.max_attempts || batch.cancelled();\n"
                 "+    if (exhausted || age > ceiling) {\n"
                 "+        return RetryPlan::give_up(batch.id(), \"retry budget exhausted\");\n"
                 "+    }\n"
                 "+    if (!window.contains(clock.now())) {\n"
                 "+        return RetryPlan::wait_until(batch.id(), window.next_open(clock.now()));\n"
                 "+    }\n"
                 "+    const auto base = std::chrono::milliseconds(250 << std::min(attempts, 6));\n"
                 "+    const auto jitter = jitter_for(batch.id(), attempts, limits.jitter_seed);\n"
                 "+    const auto delay = std::min(base + jitter, ceiling - age);\n"
                 "+    const auto deadline = clock.now() + delay;\n"
                 "+    const auto priority = priority_for(batch.kind(), attempts, age);\n"
                 "+    metrics::count(\"retry.scheduled\", batch.kind(), batch.region());\n"
                 "+    metrics::gauge(\"retry.delay_ms\", delay.count(), batch.kind());\n"
                 "+    log_retry(batch.id(), attempts + 1, delay, priority);\n"
                 "+    return RetryPlan{batch.id(), attempts + 1, deadline, priority, \"scheduled after backoff\"};\n"
                 " }\n"
                 " \n"
                 " bool should_retry(const Batch& batch) {\n"
                 "```",
                 hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        }

        if (const char* cd = std::getenv("HANABI_CHANGES_DEMO"); cd && *cd == '2') {
            // A forty-file irrigation change: product code, docs, eight
            // test files, and four files edited on another machine. One
            // file carries long loaded context between two changes, so
            // growing it in place has something real to show, and one word
            // -- "drought" -- runs through a handful of files, a hidden
            // context line included.
            Session s;
            s.summary = calm("rchanges", "the irrigation overhaul", hrs_ago(1), "active",
                             ThreadState::Unknown, "changes panel fixture");
            s.messages = {
                {"ch1", Role::User, "teach the orchard to plan around a drought", hrs_ago(2), ""},
                {"ch2", Role::Assistant,
                 "The planner reads the reservoir first now, and every surface that "
                 "showed a watering date says why it moved. Forty files changed.",
                 hrs_ago(1), ""},
            };
            const char* paths[] = {"src/orchard/irrigate.ts", "src/orchard/prune.ts", "src/orchard/graft.ts", "src/orchard/canopy.ts", "src/orchard/soil.ts", "src/orchard/harvest.ts", "src/ledger/accounts.ts", "src/ledger/invoices.ts", "src/ledger/payouts.ts", "src/ledger/receipts.ts", "src/ledger/taxes.ts", "src/scheduling/calendar.ts", "src/scheduling/crews.ts", "src/scheduling/routes.ts", "src/scheduling/seasons.ts", "src/ui/panel.ts", "src/ui/sidebar.ts", "src/ui/toolbar.ts", "src/ui/dialogs.ts", "src/ui/charts.ts", "src/api/client.ts", "src/api/auth.ts", "src/api/cache.ts", "src/api/retry.ts", "docs/upgrade-plan.md", "docs/irrigation.md", "docs/changelog.md", "tests/orchard/irrigate.test.ts", "tests/orchard/prune.test.ts", "tests/orchard/soil.test.ts", "tests/ledger/invoices.test.ts", "tests/ledger/payouts.test.ts", "tests/ui/panel.test.ts", "tests/ui/charts.test.ts", "src/orchard/canopy_test.ts", "config/defaults.ts", "config/features.ts", "scripts/seed.ts", "scripts/report.ts", "README.md"};
            int n = 0;
            for (const char* raw : paths) {
                const std::string path = raw;
                const std::string name = path.substr(path.rfind('/') + 1);
                const std::string stem = name.substr(0, name.find('.'));
                std::string oldText, newText;
                const bool drought = path.find("soil") != std::string::npos ||
                                     path == "docs/irrigation.md" ||
                                     path == "src/scheduling/seasons.ts";
                if (path == "src/orchard/irrigate.ts") {
                    std::string middle;
                    const char* kept[] = {
                        "  const rows = orchard.rows.filter((row) => row.planted);",
                        "  const emitters = rows.flatMap((row) => row.emitters);",
                        "  const pressure = pump.pressureAt(emitters.length);",
                        "  if (pressure < emitterFloor) return planInStages(orchard, day);",
                        "  const windows = day.windows.filter((w) => w.wind < 18);",
                        "  const ordered = windows.sort((a, b) => a.startsAt - b.startsAt);",
                        "  // A drought plan still waters the youngest rows first.",
                        "  const young = rows.filter((row) => row.ageYears < 3);",
                        "  const rest = rows.filter((row) => row.ageYears >= 3);",
                        "  let cursor = ordered[0]?.startsAt ?? day.sunrise;",
                        "  const slots = [];",
                        "  for (const row of [...young, ...rest]) {",
                        "    const minutes = minutesFor(row, pressure);",
                        "    slots.push({ row: row.id, at: cursor, minutes });",
                        "    cursor = addMinutes(cursor, minutes + changeover);",
                        "  }",
                        "  const total = slots.reduce((sum, s) => sum + s.minutes, 0);",
                        "  if (total > day.minutes) logOverrun(orchard.id, total - day.minutes);",
                    };
                    for (const char* l : kept) middle += std::string(l) + "\n";
                    oldText = "export function planIrrigation(orchard, day) {\n"
                              "  const budget = orchard.dailyBudget;\n" + middle +
                              "  return { slots, budget };\n}\n";
                    newText = "export function planIrrigation(orchard, day, reservoir) {\n"
                              "  const budget = Math.min(orchard.dailyBudget, reservoir.share);\n" + middle +
                              "  return { slots, budget, reason: reservoir.reason };\n}\n";
                } else if (path.ends_with(".md")) {
                    oldText = "# " + stem + "\n\nWatering runs on a fixed daily budget.\n";
                    newText = "# " + stem + "\n\nWatering reads the reservoir first" +
                              (drought ? ", so a drought moves the plan instead of breaking it.\n"
                                       : " and says why a date moved.\n");
                } else {
                    oldText = "export function " + stem + "(input) {\n"
                              "  const budget = input.dailyBudget;\n"
                              "  return { budget, fixed: true };\n}\n";
                    newText = "export function " + stem + "(input, reservoir) {\n"
                              "  const budget = Math.min(input.dailyBudget, reservoir.share);\n" +
                              (drought ? "  // In a drought the share, not the budget, decides.\n" : "") +
                              "  return { budget, reason: reservoir.reason };\n}\n";
                }
                Message t;
                t.id = "chf" + std::to_string(++n);
                t.role = Role::Tool;
                t.kind = EventKind::ToolCall;
                t.tool_status = "completed";
                t.created_at = mins_ago(40 - n);
                t.text = path;
                t.tool_node = (path.rfind("config/", 0) == 0 || path.rfind("scripts/", 0) == 0)
                                  ? "build-box"
                                  : "laptop";
                if (path == "docs/irrigation.md" || path == "src/ui/charts.ts") {
                    t.subtitle = "write";
                    t.tool_input = nlohmann::json{{"path", path}, {"content", newText}}.dump();
                } else {
                    t.subtitle = "edit";
                    t.tool_input = nlohmann::json{{"file_path", path},
                                                  {"old_string", oldText},
                                                  {"new_string", newText}}.dump();
                }
                s.messages.push_back(std::move(t));
            }
            v.push_back(std::move(s));
        }
        if (const char* mi = std::getenv("HANABI_MD_IMAGE_DEMO"); mi && *mi == '1') {
            std::error_code ec;
            const std::string png =
                std::filesystem::absolute("tests/fixtures/attachments/sample.png", ec).string();
            Session s;
            s.summary = calm("rmdimage", "the chart", hrs_ago(1), "active",
                             ThreadState::Unknown, "markdown image fixture");
            s.messages = {
                {"mi1", Role::User, "show me the chart", hrs_ago(2), ""},
                {"mi2", Role::Assistant,
                 "Here it is.\n\n![Fixture chart](" + png + ")\n\n"
                 "And the one on the web:\n\n![Zoom test chart](/api/attachments/view?file_id=123)\n\n"
                 "- ![app logo](apps/hanabi/logo.png)",
                 hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        }
        // A fence whose last line is longer than a narrow column (code wraps
        // between tokens). Only under HANABI_CODE_WRAP_DEMO.
        if (const char* cw = std::getenv("HANABI_CODE_WRAP_DEMO"); cw && *cw == '1') {
            Session s;
            s.summary = calm("rcodewrap", "the long call", hrs_ago(1), "active",
                             ThreadState::Unknown, "code wrap fixture");
            s.messages = {
                {"cw2", Role::Assistant,
                 "Here.\n\n```python\n"
                 "total = settle_ledger(ledger_rows, harvest_batch, budget_seconds, attempts=3, dry_run=False, verbose=True)\n"
                 "```",
                 hrs_ago(1), ""},
                {"cw3", Role::User, "thanks, that reads well", hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        }
        // ```chart fences (iss-xxxx): a bar chart with a title and axis names,
        // a two-series line chart, and one that does not parse. Only under
        // HANABI_CHART_DEMO.
        if (const char* ch = std::getenv("HANABI_CHART_DEMO"); ch && *ch == '1') {
            Session s;
            s.summary = calm("rchart", "chart the harvest drift", hrs_ago(1), "active",
                             ThreadState::Unknown, "chart fixture");
            s.messages = {
                {"ch1", Role::User, "chart the mismatches by day", hrs_ago(2), ""},
                {"ch2", Role::Assistant,
                 "Mismatches by day:\n\n```chart\n"
                 "{\"type\":\"bar\",\"title\":\"Harvest mismatches\",\"x\":\"Day\",\"y\":{\"label\":\"Accounts\"},"
                 "\"series\":[{\"name\":\"Rounding\",\"points\":[{\"x\":\"Mon\",\"y\":4},{\"x\":\"Tue\",\"y\":7},"
                 "{\"x\":\"Wed\",\"y\":2},{\"x\":\"Thu\",\"y\":5}]},"
                 "{\"name\":\"Promo credit\",\"points\":[{\"x\":\"Mon\",\"y\":1},{\"x\":\"Tue\",\"y\":3},"
                 "{\"x\":\"Wed\",\"y\":6},{\"x\":\"Thu\",\"y\":2}]}]}\n"
                 "```",
                 hrs_ago(2), ""},
                {"ch3", Role::User, "and the running total?", hrs_ago(1), ""},
                {"ch4", Role::Assistant,
                 "```chart\n"
                 "{\"type\":\"line\",\"series\":[{\"name\":\"Ledger\",\"points\":[{\"x\":1,\"y\":120.5},"
                 "{\"x\":2,\"y\":128.6},{\"x\":3,\"y\":131}]},{\"name\":\"Computed\",\"points\":[{\"x\":1,\"y\":116.2},"
                 "{\"x\":2,\"y\":118},{\"x\":3,\"y\":127.4}]}]}\n"
                 "```\n\n"
                 "And one I got wrong:\n\n```chart\n{\"type\":\"pie\",\"series\":[]}\n```",
                 hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        }
        // Display math (iss-xxxx): a typeset equation between prose lines
        // and one this typeset table cannot set. Only under HANABI_MATH_DEMO.
        if (const char* mh = std::getenv("HANABI_MATH_DEMO"); mh && *mh == '1') {
            Session s;
            s.summary = calm("rmath", "show the display math", hrs_ago(1), "active",
                             ThreadState::Unknown, "display math fixture");
            s.messages = {
                {"mh1", Role::User, "show me the equation", hrs_ago(2), ""},
                {"mh2", Role::Assistant,
                 "The average is:\n\n$$\nE = \\frac{a + b}{2}\n$$\n\n"
                 "And an aligned pair:\n\n\\[\n\\begin{aligned}\n"
                 "J &= \\frac{p}{q} \\\\\n&= \\frac{r}{s}\n\\end{aligned}\n\\]\n\n"
                 "One I cannot set:\n\n$$\n\\foo{bar}\n$$",
                 hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        }
        if (const char* cd = std::getenv("HANABI_CODE_DEMO");
            cd && std::string(cd) == "bare") {
            Session s;
            s.summary = calm("rbarecode", "the exit code", hrs_ago(1), "active",
                             ThreadState::Unknown, "bare fence fixture");
            s.messages = {
                {"bc1", Role::User, "what did the build say", hrs_ago(1), ""},
                {"bc2", Role::Assistant,
                 "It stopped here. See [the build log](https://example.com/builds/48270) for the whole run.\n\n"
                 "```\n"
                 "error: no member named 'settled' in 'Outcome'\n"
                 "exit 65\n"
                 "```\n\n"
                 "```python\n"
                 "print(outcome)\n"
                 "```",
                 hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        } else if (const char* cd = std::getenv("HANABI_CODE_DEMO");
            cd && *cd && std::string(cd) != "0") {
            Session s;
            s.summary = calm("rcode", "show me the retry helper",
                             hrs_ago(1), "active", ThreadState::Unknown,
                             "code highlighting fixture");
            s.messages = {
                {"cd1", Role::User, "show me the retry helper, and how to run it",
                 hrs_ago(2), ""},
                {"cd2", Role::Assistant,
                 "Here it is.\n"
                 "\n"
                 "```python\n"
                 "def retry(attempt, base=200):\n"
                 "    \"\"\"Full jitter, capped at 30 seconds.\n"
                 "    Deliberately multi-line, to hold the docstring open.\"\"\"\n"
                 "    # the ceiling is per request, not per call\n"
                 "    delay = min(base * 2 ** attempt, 30000)\n"
                 "    return random.uniform(0, delay)\n"
                 "```\n"
                 "\n"
                 "The C++ side is the same shape:\n"
                 "\n"
                 "```cpp\n"
                 "/* the cap is a constant here,\n"
                 "   because the config lands next week */\n"
                 "int backoff(int attempt) {\n"
                 "  const int cap = 30000;\n"
                 "  return std::min(200 << attempt, cap);\n"
                 "}\n"
                 "```\n"
                 "\n"
                 "Run it with:\n"
                 "\n"
                 "```bash\n"
                 "# one shard at a time\n"
                 "for shard in 1 2 3; do\n"
                 "  cargo test -p retry -- --shard \"$shard\"\n"
                 "done\n"
                 "```\n"
                 "\n"
                 "and the knobs are:\n"
                 "\n"
                 "```json\n"
                 "{ \"base_ms\": 200, \"cap_ms\": 30000, \"jitter\": true }\n"
                 "```\n",
                 hrs_ago(1), ""},
                // Its own message, deliberately: a body over 40 lines folds,
                // and a block whose lines are BEHIND the fold renders empty —
                // which would make "an unknown language colours nothing" pass
                // for the wrong reason.
                {"cd3", Role::Assistant,
                 "The generated stub is in a language I do not know:\n"
                 "\n"
                 "```wat\n"
                 "(func $retry (param i32) (result i32))\n"
                 "```\n",
                 hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        }

        // TOKEN FIXTURES: one turn that always frames a shell fence, a
        // table, and a quote, plus a wide-pane thread whose long user message
        // and tool card make a wrong reading-column slope visible. Dedicated
        // threads rather than lucky scroll positions, only under
        // HANABI_TOKEN_FIXTURE_DEMO.
        if (const char* tf = std::getenv("HANABI_TOKEN_FIXTURE_DEMO");
            tf && *tf && std::string(tf) != "0") {
            Session s;
            s.summary = calm("rtokens", "check the retry budget",
                             hrs_ago(1), "active", ThreadState::Unknown,
                             "design token fixture");
            s.messages = {
                {"tf1", Role::User,
                 "Show me the retry budget, how each shard behaved, and the "
                 "note from the runbook.",
                 hrs_ago(2), ""},
                {"tf2", Role::Assistant,
                 "## Retry budget\n\n"
                 "The helper caps every attempt, and `inline_code` matches "
                 "the prose around it.\n\n"
                 "```bash\n"
                 "# one shard at a time\n"
                 "for shard in 1 2 3; do\n"
                 "  cargo test -p retry -- --shard \"$shard\" --cap 30000\n"
                 "done\n"
                 "```\n\n"
                 "| Shard | Attempts | Result |\n"
                 "|---|---:|---|\n"
                 "| one | 3 | settled |\n"
                 "| two | 5 | settled after a retry |\n"
                 "| three | 2 | settled |\n\n"
                 "> Keep the ceiling per request, not per call, or a busy "
                 "shard spends everybody else's budget.\n",
                 hrs_ago(1), ""},
            };
            v.push_back(std::move(s));

            Session w;
            w.summary = calm("rwide", "the wide reading column",
                             hrs_ago(1), "active", ThreadState::Unknown,
                             "reading width fixture");
            Message tool{"tw2", Role::Tool, "zig build test -j4",
                         hrs_ago(1), "bash"};
            tool.tool_result = "all suites passed";
            tool.tool_status = "completed";
            tool.tool_duration_ms = 4200;
            tool.tool_node = "cli:laptop";
            w.messages = {
                {"tw1", Role::User,
                 "This message is deliberately long enough to fill its lane "
                 "in a wide pane, because a short one hugs its text and "
                 "can't tell anybody whether the reading column has the "
                 "right slope. It keeps going past the point where a "
                 "comfortable column would have wrapped it twice, and it "
                 "stops before the cap, which is exactly the range where "
                 "three quarters of every extra point should go to text "
                 "while the remaining quarter becomes margin on both sides "
                 "of the conversation.",
                 hrs_ago(2), ""},
                tool,
                {"tw3", Role::Assistant,
                 "## Wide pane\n\nThe tool card takes the whole column. "
                 "The message above takes its lane, so the difference "
                 "between their edges is the measurement this state exists "
                 "to make.",
                 hrs_ago(1), ""},
            };
            v.push_back(std::move(w));

            Session r;
            r.summary = calm("rwork", "check the retry budget", hrs_ago(1),
                             "active", ThreadState::Unknown, "work rows fixture");
            Message user{"rw1", Role::User,
                "Can you check the retry budget and tell me what changed?", hrs_ago(2), ""};
            user.attachments.push_back(Attachment{"", "notes.pdf", "application/pdf", "", 0});
            Message think{"rw2", Role::Assistant,
                "I should read the helper first, then run the narrow suite.\nThe cap is probably the whole story.",
                hrs_ago(2)+60, "thinking"};
            think.kind = EventKind::Thinking; think.thinking_duration_ms = 8000;
            Message a{"rw3", Role::Tool, "src/retry.cpp", hrs_ago(2)+120, "read"};
            a.kind=EventKind::ToolCall; a.tool_result="cap = 30000"; a.tool_status="completed";
            a.tool_duration_ms=1200; a.tool_intent_ms=a.created_at*1000; a.tool_settled_ms=a.tool_intent_ms+1200;
            Message b{"rw4", Role::Tool, "zig build test", hrs_ago(2)+180, "bash"};
            b.kind=EventKind::ToolCall; b.tool_result="all suites passed\n[exit code: 0]"; b.tool_status="completed";
            b.tool_duration_ms=4200; b.tool_node="cli:laptop"; b.tool_intent_ms=b.created_at*1000; b.tool_settled_ms=b.tool_intent_ms+4200;
            Message notice{"rw5", Role::System,
                "Memory wasn't loaded for this session, so the agent is working from the conversation alone.\nThe store answered after the attach finished.",
                hrs_ago(2)+240, "memory_not_loaded"};
            notice.kind=EventKind::Notice;
            Message wake{"rw6", Role::System, "The probe finished cleanly.", hrs_ago(2)+300,
                         "sub-agent 'retry probe' finished (completed)"};
            wake.kind=EventKind::Delivery; wake.wake_detail="subscription: sub-3\nkind: child";
            Message ask{"rw7", Role::System, "Which cap should the helper keep?", hrs_ago(2)+360, "AskUserQuestion"};
            ask.kind=EventKind::Ask; ask.ask_mut().kind="question"; ask.ask_mut().tool="AskUserQuestion";
            ask.ask_mut().action="accept"; ask.ask_mut().by="user"; ask.ask_mut().answer="Keep 30 seconds.";
            ask.ask_mut().settled_at=hrs_ago(2)+420;
            r.messages={user,think,a,b,notice,wake,ask,
                {"rw8",Role::Assistant,"Nothing about the cap changed. The helper still stops at 30 seconds, and the narrow suite passed.",hrs_ago(1),""}};
            r.messages.back().run_outcome="completed";
            v.push_back(std::move(r));

            // A durable attachment the way the wire sends one: a name, a
            // media type and a file_id, with no local path anywhere.
            Session shot;
            shot.summary = calm("rattach", "the failing screen", hrs_ago(1),
                                "active", ThreadState::Unknown,
                                "attachment fixture");
            Message sent{"ra1", Role::User, "this is what the gate drew",
                         hrs_ago(2), ""};
            sent.attachments.push_back(Attachment{"", "screenshot.png",
                                                  "image/png", "fixture-shot", 0});
            sent.attachments.push_back(Attachment{"", "notes.pdf",
                                                  "application/pdf", "fixture-pdf", 0});
            shot.messages = {sent,
                             {"ra2", Role::Assistant,
                              "The thumbnail came back through the file route.",
                              hrs_ago(1), ""}};
            v.push_back(std::move(shot));
        }

        // MESSAGE FIXTURE: the synthetic harvest in
        // api/message_fixture.h, in the shapes a panel comparison against
        // the reference needs. HANABI_MESSAGE_FIXTURE_DEMO=1 seeds the
        // settled thread and the short one a loading state stands over;
        // HANABI_MESSAGE_LIVE_DEMO=reply|work seeds the run in flight,
        // with the streaming reply or without it. The settled stamps are
        // offsets from the fixture's pinned clock, and the live ones are
        // offsets before the mock's now, because a working run ages
        // against the capture clock and a settled one doesn't.
        {
            namespace fix = hanabi::message_fixture;
            const char* mf = std::getenv("HANABI_MESSAGE_FIXTURE_DEMO");
            const char* lv = std::getenv("HANABI_MESSAGE_LIVE_DEMO");
            const std::string live = lv != nullptr ? lv : "";
            // One tool call, with the stamps the wire would have carried:
            // the row belongs where the call was made, and a call that
            // hasn't settled has no duration to invent.
            const auto tool = [](const char* id, const char* name,
                                 const char* subject, int64_t intent,
                                 int64_t settled, const char* status,
                                 const char* output) {
                Message m{id, Role::Tool, subject, intent, name};
                m.kind = EventKind::ToolCall;
                m.tool_result = output;
                m.tool_status = status;
                m.tool_node = "cli:harvest";
                m.tool_intent_ms = intent * 1000;
                if (settled > 0) {
                    m.tool_settled_ms = settled * 1000;
                    m.tool_duration_ms = (settled - intent) * 1000;
                }
                return m;
            };
            const auto thinking = [](const char* id, const char* text,
                                     int64_t at, int64_t duration_ms) {
                Message m{id, Role::Assistant, text, at, "thinking"};
                m.kind = EventKind::Thinking;
                m.thinking_duration_ms = duration_ms;
                return m;
            };

            if (mf && *mf && std::string(mf) != "0") {
                const int64_t t0 = fix::kT0;
                Session s;
                s.summary = calm("rmessages", fix::kTitle, t0 + 126, "active",
                                 ThreadState::Unknown, "message fixture");
                Message first{"mf1", Role::User, fix::kUserShort, t0, ""};
                first.attachments = {
                    Attachment{"", fix::kImageName, "image/png",
                               fix::kImageFileId, 0},
                    Attachment{"", fix::kNotesName, "application/pdf",
                               fix::kNotesFileId, 0},
                };
                Message notice = event_row(EventKind::Notice, fix::kNoticeKind,
                                           fix::kNotice, t0 + 5);
                notice.id = "mf2";
                Message replyShort{"mf3", Role::Assistant, fix::kReplyShort,
                                   t0 + 9, ""};
                // The run that produced it ended a second later, and the
                // terminal rides the last row that can carry it -- the
                // same place the wire parser puts it.
                replyShort.run_outcome = "interrupted";
                s.messages = {
                    first, notice, replyShort,
                    {"mf4", Role::User, fix::kUserQuote, t0 + 60, ""},
                    // Run two starts at +62. The tools are called a second
                    // before they settle, which is all the fixture states
                    // about their intents and enough for the folded header
                    // to price the work rather than the wall clock.
                    thinking("mf5", fix::kThinking, t0 + 64, 4000),
                    tool("mf6", "read", fix::kToolRead, t0 + 65, t0 + 66,
                         "completed", fix::kToolReadOut),
                    tool("mf7", "bash", fix::kToolBash, t0 + 67, t0 + 68,
                         "completed", fix::kToolBashOut),
                    {"mf8", Role::Assistant, fix::kReplyLong, t0 + 70, ""},
                };
                // Elements go through the fold the wire runs, in place, so
                // the rows are the ones an emit would have made rather
                // than a hand-built likeness. Neither session advertises
                // elements: the card's buttons are the not-live ones a
                // capture of a settled thread shows.
                const auto element = [&s](const char* kind,
                                          const char* instance,
                                          const char* title,
                                          const char* projection,
                                          const char* tree,
                                          std::uint64_t seq, int64_t at) {
                    ElementFacts f;
                    f.instance = instance;
                    f.revision = 1;
                    f.placement = "inline";
                    f.element = kind;
                    f.title = title;
                    f.projection = projection;
                    f.run = 2;
                    f.tree_json =
                        elements::tree_bytes(nlohmann::json::parse(tree));
                    elements::fold_element(s.messages, f, seq, at);
                };
                element("std/Card", fix::kCardInstance, fix::kCardTitle,
                        fix::kCardProjection, fix::kCardTree, 9, t0 + 71);
                element("acme/Widget", fix::kWidgetInstance, "",
                        fix::kWidgetProjection, fix::kWidgetTree, 10,
                        t0 + 71);
                // Run two completes at +72 on the last row of the run. A
                // completed run in the middle draws no divider, which is
                // the rule, not a missing row.
                s.messages.back().run_outcome = "completed";
                Message last{"mf11", Role::Assistant, fix::kReplyLast,
                             t0 + 125, ""};
                last.run_outcome = "completed";
                s.messages.push_back(
                    {"mf10", Role::User, fix::kUserThanks, t0 + 120, ""});
                s.messages.push_back(last);
                // The reference's transcript offers earlier messages at
                // the top of every one of these threads, so the fixture
                // says more history exists rather than leaving the row
                // nothing to stand on.
                s.has_more_older = true;
                v.push_back(std::move(s));

                // The short settled thread a loading or loading-older
                // state stands over: the same first exchange, completed,
                // with nothing else to distract from the state itself.
                Session brief;
                brief.summary = calm("rmessageshort", fix::kTitle, t0 + 9,
                                     "active", ThreadState::Unknown,
                                     "message fixture, short");
                Message briefReply{"mfs2", Role::Assistant, fix::kReplyShort,
                                   t0 + 9, ""};
                briefReply.run_outcome = "completed";
                brief.messages = {
                    {"mfs1", Role::User, fix::kUserShort, t0, ""},
                    briefReply,
                };
                brief.has_more_older = true;
                v.push_back(std::move(brief));
            }

            if (live == "reply" || live == "work") {
                const int64_t now = mock_now();
                Session s;
                s.summary = calm("rmessagelive", fix::kTitle, now, "active",
                                 ThreadState::Running,
                                 "message fixture, live");
                s.messages = {
                    {"mfl1", Role::User, fix::kLiveUser, now - 90, ""},
                    // The run starts at -83. Its thinking block is still
                    // open even though calls have landed after it, which
                    // the row itself says below.
                    thinking("mfl2", fix::kLiveThinking, now - 80, 0),
                    tool("mfl3", "read", fix::kToolRead, now - 76, now - 72,
                         "completed", fix::kToolReadOut),
                    tool("mfl4", "edit", fix::kToolRead, now - 70, now - 68,
                         "failed", fix::kLiveEditOut),
                    // Still running, with the output that had arrived by
                    // -6. Partial output doesn't settle a call.
                    tool("mfl5", "bash", fix::kLiveBash, now - 64, 0,
                         "running", fix::kLiveBashOut),
                };
                s.messages[1].thinking_streaming = true;
                s.has_more_older = true;
                if (live == "reply")
                    s.messages.push_back({"mfl6", Role::Assistant,
                                          fix::kLiveReply, now - 4, ""});
                v.push_back(std::move(s));
            }
        }

        // DORMANT HISTORY: the conversation is weeks old, while the
        // journal frames after it are the platform's own bookkeeping.
        // get_session above models that tail; this seed is the whole
        // conversation the backward read has to find, with the node,
        // model and plan an attach snapshot carries either way.
        if (const char* dd = std::getenv("HANABI_DORMANT_HISTORY_DEMO");
            dd && *dd && std::string(dd) != "0") {
            Session s;
            s.summary = calm("rdormant", "the orchard ledger", days_ago(21),
                             "active", ThreadState::Unknown,
                             "dormant history fixture");
            s.summary.last_seq = 260;
            s.attached_nodes = {"cli:orchard"};
            s.summary.attached_nodes = s.attached_nodes;
            s.model.requested = "gpt-5.5";
            s.model.serving = "gpt-5.5";
            s.model.requested_effort = "high";
            s.model.model_pinned = true;
            SessionPlan plan;
            plan.title = "Close the orchard ledger";
            plan.revision = 3;
            plan.steps = {
                {"dormant-0", "Count the crates", "",
                 SessionPlanStep::Status::Completed},
                {"dormant-1", "Match the invoices", "",
                 SessionPlanStep::Status::Completed},
                {"dormant-2", "Send the summary", "",
                 SessionPlanStep::Status::InProgress},
            };
            s.plan = std::move(plan);
            s.messages = {
                {"101", Role::User,
                 "Can you close the orchard ledger for October?",
                 days_ago(21) - 3600, ""},
                {"140", Role::Assistant,
                 "Closed. Every crate and invoice matches, and the "
                 "summary is ready when you are.",
                 days_ago(21), ""},
            };
            v.push_back(std::move(s));
        }

        // SETTLEMENT FIXTURE: two threads that finished nine days
        // before the fixture clock, so the seven-day rule has something
        // to judge without the ordinary catalog moving for every other
        // script. Which one the reader exempted lives in the script's
        // settings, because the exemption is this Mac's filing rather
        // than anything a backend reports.
        if (const char* sd = std::getenv("HANABI_SETTLEMENT_DEMO");
            sd && *sd && std::string(sd) != "0") {
            const auto quiet = [&](const char* id, const char* title,
                                   const char* ask, const char* done) {
                Session s;
                s.summary = pf(id, title, 9 * 24 * 60, "idle",
                               ThreadState::Unknown, ThreadTag::Done, done);
                s.messages = {
                    {"m1", Role::User, ask, days_ago(9) - 3600, ""},
                    {"m2", Role::Assistant, done, days_ago(9), ""},
                };
                v.push_back(std::move(s));
            };
            quiet("rsettled", "harvest ledger reconciliation",
                  "reconcile the harvest ledger against the invoices",
                  "Reconciled. Every crate matches an invoice, and the "
                  "two late rows are listed rather than counted twice.");
            quiet("rexempt", "orchard watering plan",
                  "draft the watering plan for the dry rows",
                  "Drafted. Rows one to three water at dawn, and the dry "
                  "row gets a second pass on Thursdays.");
        }

        // DATE FIXTURE: a thread worked across three calendar days, seeded
        // only under HANABI_DATES_DEMO so the ordinary mock list is unchanged.
        // Stamps are anchored to local NOON so a run just after midnight (or
        // in any zone) still puts these on three distinct days.
        if (const char* dd = std::getenv("HANABI_DATES_DEMO");
            dd && *dd && std::string(dd) != "0") {
            const int64_t noonToday = local_noon_today();
            Session s;
            s.summary = calm("rdates", "rolling migration across three days",
                             noonToday, "active", ThreadState::Unknown,
                             "date dividers fixture");
            s.messages = {
                {"d1", Role::User, "kick off the migration when you can",
                 noonToday - 2 * 86400, ""},
                {"d2", Role::Assistant,
                 "Started. First shard is copying; I will report as each one "
                 "lands.",
                 noonToday - 2 * 86400 + 600, ""},
                {"d3", Role::Assistant,
                 "Shards two and three are done. Verification is running "
                 "overnight.",
                 noonToday - 86400, ""},
                {"d4", Role::User, "how did the verification go?",
                 noonToday - 1800, ""},
                {"d5", Role::Assistant,
                 "Clean — every row count matches and the old tables are ready "
                 "to drop.",
                 noonToday, ""},
            };
            v.push_back(std::move(s));
        }

        // LONG-MESSAGE FIXTURE: one reply longer than the fold threshold
        // (kFoldLines = 40 wrapped lines), so the fold affordance and the
        // preference that governs it can be driven by a test. Seeded only
        // under HANABI_LONGMSG_DEMO so the ordinary mock list is unchanged.
        if (const char* lm = std::getenv("HANABI_LONGMSG_DEMO");
            lm && *lm && std::string(lm) != "0") {
            Session s;
            s.summary = calm("rlong", "the migration checklist, in full",
                             hrs_ago(1), "active", ThreadState::Unknown,
                             "long-message fixture");
            std::string body = "Every step, in order:\n";
            // HANABI_LONGMSG_LINES=<n> makes the checklist that long: the
            // giant-single-message arm of the viewport-layout measurements
            // (one expanded row whose measure is O(its own lines), the cost
            // the ledger does not bound). Default 55, the shape the fold
            // tests were written for.
            int steps = 55;
            if (const char* ln = std::getenv("HANABI_LONGMSG_LINES"); ln && *ln)
                if (const int parsed = std::atoi(ln); parsed > 0) steps = parsed;
            for (int k = 1; k <= steps; ++k)
                body += "Step " + std::to_string(k) +
                        " of the migration checklist is done.\n";
            body += "Signed off by the migration owner.";
            s.messages = {
                {"lm1", Role::User, "give me the whole checklist",
                 hrs_ago(2), ""},
                {"lm2", Role::Assistant, body, hrs_ago(1), ""},
            };
            v.push_back(std::move(s));
        }

        // PERF FIXTURE: a deliberately LONG transcript for frame-time
        // measurement + virtualization testing. Only seeded when
        // HANABI_BIG_TRANSCRIPT is set (a headless perf run), so it never
        // pollutes the normal mock list. ~120 messages: alternating user /
        // long-assistant prose, interleaved tool runs (which pile), plus
        // sub-agents.
        //
        // This comment used to end "— the exact shape that made the per-frame
        // rebuild ~15-20ms". That number is UNVERIFIED and stale: it has no
        // method recorded next to it and nothing in the tree still reproduces
        // it. It is removed rather than replaced, because swapping one
        // unsourced number for another — measured on a box at load average 28,
        // while the transcript render path is actively being changed by
        // somebody else — would only re-arm the same trap. What the per-frame
        // transcript rebuild costs today belongs in docs/perf/TRANSCRIPT.md
        // with its method beside it, measured by whoever owns that path.
        if (const char* big = std::getenv("HANABI_BIG_TRANSCRIPT");
            big && *big && std::string(big) != "0") {
            Session s;
            s.summary = calm("rbig", "PERF: long transcript for frame timing",
                             days_ago(1), "active", ThreadState::Unknown,
                             "120-message perf fixture");
            const int64_t base = days_ago(1) - 200000;
            // Turn count is a knob so frame time can be plotted AGAINST
            // transcript length. One number is not a finding: cost that is
            // flat in the message count and cost that is linear in it are
            // different bugs with different fixes, and only a curve tells
            // them apart. Default 40 (=160 messages), the shape the fixture
            // was written for, so every existing caller is unchanged.
            int turns = 40;
            if (const char* t = std::getenv("HANABI_BIG_TURNS"); t && *t) {
                const int parsed = std::atoi(t);
                if (parsed > 0) turns = parsed;
            }
            // HANABI_BIG_EVENTS=1 gives every turn the EVENT rows a real
            // thread carries. Off by default, and the default is the whole
            // reason it is a knob: this fixture is what
            // scripts/perf_transcript_slope.sh and the alloc gate's
            // thread480 arm measure, and their ceilings were set against the
            // four-row turn below. Flipping the shape under them would move
            // every one of those numbers in the same commit that claims to
            // measure a regression, and nobody could tell the two apart.
            //
            // WHY IT HAD TO EXIST. feat/event-model added six row kinds --
            // thinking, tool call, sub-agent, delivery, node, skill -- and
            // NOTHING in this repo could render one of them at scale. The
            // synthetic catalog (stress_turn) leaves Message::kind at its
            // Text default; this fixture emits User / Assistant / Tool / Tool
            // and no thinking row at all. So the per-message gate ran over a
            // transcript with zero of the new kinds in it, and read exactly
            // the same number before and after the merge. That is
            // docs/perf/STRESS.md's own finding -- "the synthetic stress
            // catalog rendered the cheapest path this app has" -- arriving a
            // second time, at a different fixture, for a different reason.
            //
            // THE MIX IS OBSERVED, NOT INVENTED. One real New session
            // read 32 Text, 13 Thinking, 68 ToolCall, 6 SubAgent, 2 Delivery
            // over 121 rows. Taking the two Text rows a turn as the unit,
            // that is 16 turns' worth: 0.8 thinking, 4.25 tool, 0.4
            // sub-agent and 0.125 delivery per turn. Below: a thinking row
            // and four tool rows every turn, a sub-agent every third and a
            // delivery every eighth, which lands within a few percent of
            // each of those and stays a whole number per turn.
            //
            // NODE / SKILL / STATUS are the exception and are deliberately
            // rarer than the rest -- one of each per sixteen turns. The
            // observed session had none, so no ratio argues for them; they
            // are here because all three go through render_event_row, that
            // is the one-line-event path feat/event-model added, and a path
            // no fixture reaches is a path no gate can see. Which is the
            // sentence this whole block exists to stop being true again.
            const bool bigEvents = [] {
                const char* e = std::getenv("HANABI_BIG_EVENTS");
                return e != nullptr && *e != '\0' && std::string(e) != "0";
            }();
            // HANABI_BIG_EDITS=1 gives every turn an applied edit with a
            // real argument object, and its shell row a result. Without it
            // no perf fixture in the tree carries tool_input at scale, so
            // the files-changed fold -- a JSON parse and a line diff per
            // edit -- and the search index's tool lines both measured as
            // free in every gate, in the one shape a coding session never
            // has. Off by default for the reason HANABI_BIG_EVENTS is: the
            // slope and allocation ceilings were set against the old turn.
            const bool bigEdits = [] {
                const char* e = std::getenv("HANABI_BIG_EDITS");
                return e != nullptr && *e != '\0' && std::string(e) != "0";
            }();
            // HANABI_BIG_TALL_TURN=1 makes the middle user turn a paste of
            // 1,500 lines, the shape a person drops into a thread when they
            // hand it a log. Off by default for the reason HANABI_BIG_EVENTS
            // is: every perf ceiling in the tree was set against ordinary
            // turns. The windowed scroll gate is its caller -- that turn in
            // one label spent Sokol's whole vertex buffer and the rest of
            // the window didn't draw.
            const bool bigTallTurn = [] {
                const char* e = std::getenv("HANABI_BIG_TALL_TURN");
                return e != nullptr && *e != '\0' && std::string(e) != "0";
            }();
            for (int k = 0; k < turns; ++k) {
                Message u;
                u.id = "b_u" + std::to_string(k);
                u.role = Role::User;
                u.text = "Follow-up question #" + std::to_string(k) +
                         ": can you dig into the " +
                         (k % 2 ? "latency" : "memory") +
                         " regression and report what you find?";
                if (bigTallTurn && k == turns / 2) {
                    u.text = "Tall pasted turn, line by line:\n";
                    for (int i = 0; i < 1500; ++i)
                        u.text += "pasted line " + std::to_string(i) +
                                  " with enough ordinary words to fill a row\n";
                }
                u.created_at = base + k * 4000;
                s.messages.push_back(std::move(u));

                // The model's reasoning, folded. Its own Item kind and its
                // own renderer, and until this line no long-thread fixture
                // produced one.
                if (bigEvents) {
                    Message th;
                    th.id = "b_k" + std::to_string(k);
                    th.role = Role::Assistant;
                    th.kind = EventKind::Thinking;
                    th.subtitle = "thinking";
                    th.text =
                        "Two readings of #" + std::to_string(k) +
                        ". The cheap one is that the cache is stale. The "
                        "honest one is that the derivation runs per frame and "
                        "the same walk happens twice, which is the shape "
                        "every finding on this thread has taken.";
                    th.created_at = base + k * 4000 + 500;
                    s.messages.push_back(std::move(th));
                }

                Message a;
                a.id = "b_a" + std::to_string(k);
                a.role = Role::Assistant;
                a.text =
                    "Here's the breakdown for step " + std::to_string(k) +
                    ":\n\n"
                    "1. Pulled the trace and diffed it against the baseline.\n"
                    "2. The hot path is `handle_request` calling into "
                    "`parser_cache.entries` on every event.\n"
                    "3. Under load that's ~40k calls/sec, each allocating.\n"
                    "4. The fix caps the cache and hashes the key.\n\n"
                    "Ruled out:\n"
                    "- connection pool (steady)\n"
                    "- metrics buffer (flat)\n\n"
                    "Applying the LRU cap now and adding a regression test so "
                    "this stays bounded going forward. Expected steady-state "
                    "drop is significant.";
                a.created_at = base + k * 4000 + 1000;
                s.messages.push_back(std::move(a));

                Message t1;
                t1.id = "b_t" + std::to_string(k) + "a";
                t1.role = Role::Tool;
                t1.subtitle = "shell";
                t1.text = "grep -rn \"parser_cache\" src/ \xe2\x86\x92 " +
                          std::to_string(3 + k % 9) + " hits";
                t1.created_at = base + k * 4000 + 1500;
                if (bigEdits) {
                    t1.tool_status = "completed";
                    for (int j = 0; j < 24; ++j)
                        t1.tool_result += "src/worker/queue_" + std::to_string(j % 6) +
                                          ".rs:" + std::to_string(40 + j * 7 + k) +
                                          ":    let entry = parser_cache.entries.get(&key);\n";
                }
                s.messages.push_back(std::move(t1));

                Message t2;
                t2.id = "b_t" + std::to_string(k) + "b";
                t2.role = Role::Tool;
                t2.subtitle = "sql";
                t2.text = "SELECT count(*) FROM cache_entries \xe2\x86\x92 " +
                          std::to_string(40000 + k * 137);
                t2.created_at = base + k * 4000 + 2000;
                s.messages.push_back(std::move(t2));

                if (bigEdits) {
                    // One applied edit a turn, to a file the thread keeps
                    // coming back to, at the size an agent's edits run to:
                    // a few dozen lines either side, most of them shared.
                    std::string oldText, newText;
                    for (int j = 0; j < 48; ++j) {
                        const std::string line =
                            "    let value_" + std::to_string(j) +
                            " = cache.lookup(key_" + std::to_string(j % 9) + ", " +
                            std::to_string(k) + ");\n";
                        oldText += line;
                        newText += j % 4 == 2
                                       ? "    let value_" + std::to_string(j) +
                                             " = cache.lookup_hashed(key_" +
                                             std::to_string(j % 9) + ");\n"
                                       : line;
                    }
                    Message ed;
                    ed.id = "b_e" + std::to_string(k);
                    ed.role = Role::Tool;
                    ed.kind = EventKind::ToolCall;
                    ed.subtitle = "edit";
                    ed.text = "src/worker/queue_" + std::to_string(k % 6) + ".rs";
                    ed.tool_status = "completed";
                    ed.tool_input =
                        nlohmann::json{{"file_path", ed.text},
                                       {"old_string", oldText},
                                       {"new_string", newText}}
                            .dump();
                    ed.tool_result = "The file has been updated.";
                    ed.created_at = base + k * 4000 + 2200;
                    s.messages.push_back(std::move(ed));
                }
                if (!bigEvents) continue;

                // Two more tool rows. The observed session ran 4.25 tool
                // calls to every two lines of prose and this fixture ran two;
                // a tool pile's cost is per row inside it, so the count is
                // the thing rather than the pile.
                for (int j = 0; j < 2; ++j) {
                    Message tx;
                    tx.id = "b_t" + std::to_string(k) +
                            std::string(1, static_cast<char>('c' + j));
                    tx.role = Role::Tool;
                    tx.kind = EventKind::ToolCall;
                    tx.subtitle = j ? "python" : "read_file";
                    tx.text = j ? "python -c 'print(sum(rows))'"
                                : "worker/queue.rs:" + std::to_string(40 + k);
                    tx.tool_status = (k % 7 == 6 && j == 1) ? "failed"
                                                            : "completed";
                    tx.tool_duration_ms = 40 + (k * 17 + j * 53) % 900;
                    tx.created_at = base + k * 4000 + 2500 + j * 100;
                    s.messages.push_back(std::move(tx));
                }

                // A sub-agent every third turn: its own inline card, and the
                // kind the reader asked for by name ("you are missing
                // subagents").
                if (k % 3 == 0) {
                    Message sa = event_row(
                        EventKind::SubAgent, "shadow #" + std::to_string(k),
                        "Shadow the new path for an hour and report the "
                        "divergences",
                        base + k * 4000 + 2700);
                    sa.id = "b_s" + std::to_string(k);
                    sa.tool_status = (k % 6 == 0) ? "completed" : "running";
                    s.messages.push_back(std::move(sa));
                }

                // A delivery every eighth. COLLAPSED, which is the state a
                // reader scrolling past sees and therefore the one worth
                // measuring: an expanded delivery costs a rich body and is
                // the same cost as the assistant bubble above it.
                if (k % 8 == 7) {
                    Message d = event_row(
                        EventKind::Delivery, "child",
                        "child session settled: completed\n\nNo divergences "
                        "over 61 minutes and 1.2M requests.",
                        base + k * 4000 + 2800);
                    d.id = "b_d" + std::to_string(k);
                    d.tool_status = "completed";
                    s.messages.push_back(std::move(d));
                }

                // The one-line events, one of each per sixteen turns. See the
                // block comment above for why these are here at a rate no
                // observation set.
                if (k % 16 == 4) {
                    Message nd = event_row(EventKind::Node,
                                           "od-" + std::to_string(4400 + k),
                                           "attached",
                                           base + k * 4000 + 2900);
                    nd.id = "b_n" + std::to_string(k);
                    s.messages.push_back(std::move(nd));
                }
                if (k % 16 == 9) {
                    Message sk = event_row(EventKind::Skill, "presto-query",
                                           "platform",
                                           base + k * 4000 + 2950);
                    sk.id = "b_l" + std::to_string(k);
                    s.messages.push_back(std::move(sk));
                }
                if (k % 16 == 13) {
                    Message st = event_row(EventKind::Status, "working",
                                           "shadowing class 3",
                                           base + k * 4000 + 3000);
                    st.id = "b_w" + std::to_string(k);
                    s.messages.push_back(std::move(st));
                }
            }
            s.sub_agents = {
                {"bs1", "Heap analysis", SubAgentState::Done, "leak found"},
                {"bs2", "Regression test", SubAgentState::Running, "writing"},
                {"bs3", "Shadow rollout", SubAgentState::Blocked, "needs flag"},
            };
            v.push_back(std::move(s));
        }

        // HANABI_BIG_METADATA=1 seeds twelve threads whose rows are
        // nearly all distinct one-line metadata. A real Multiplex gets
        // there on its own -- stamps, run sentences, nodes and deliveries
        // in six cells at once -- but the fixtures above cluster their
        // timestamps and repeat their phrases, so a frame of them holds
        // only a few dozen distinct metadata labels however many panes
        // draw them. That clustering is why no gate saw the blurred-halo
        // rasterizer spend Sokol's image pool (afterhours_gaps.md #672):
        // every distinct label was two GPU images, and the mock never
        // offered enough distinct labels in one frame to matter. The
        // session and row numbers lead each line, so ellipsizing a narrow
        // cell can't collapse two rows into one label either.
        if (const char* meta = std::getenv("HANABI_BIG_METADATA");
            meta && *meta && std::string(meta) != "0") {
            for (int k = 0; k < 12; ++k) {
                Session s;
                const std::string id = "rmeta" + std::to_string(k);
                s.summary = calm(id, "checkpoint sweep " + std::to_string(k),
                                 hrs_ago(1), "active", ThreadState::Unknown,
                                 "distinct metadata fixture");
                const int64_t base = days_ago(2) + k * 3600;
                for (int i = 0; i < 400; ++i) {
                    const std::string at =
                        std::to_string(k) + "-" + std::to_string(i);
                    Message m;
                    if (i % 8 == 7) {
                        m = event_row(EventKind::Delivery,
                                      "child " + at,
                                      "settled with checkpoint " + at +
                                          " verified",
                                      base + i * 300);
                        m.tool_status = "completed";
                    } else if (i % 4 == 3) {
                        m = event_row(EventKind::Node,
                                      "attached", "od-" + at,
                                      base + i * 300);
                    } else {
                        m = event_row(EventKind::Status, at,
                                      "checkpoint reconciled and handed on",
                                      base + i * 300);
                    }
                    m.id = id + "m" + std::to_string(i);
                    s.messages.push_back(std::move(m));
                }
                v.push_back(std::move(s));
            }
        }

        // STRESS FIXTURE: a catalog the size of a real one.
        //
        // hanabi's mock has twenty rows, and twenty rows is why nothing in
        // this project has ever run under load: every list is short enough
        // that an O(n^2) walk looks instant and every cache is small enough
        // that never evicting looks like a design. The reference app's own stress
        // fixtures generate hundreds of sessions with 120 turns each
        // (Tests/StressFixtures.swift) for exactly this reason.
        //
        // HANABI_STRESS_SESSIONS=<n> appends n synthetic rows. Off by default,
        // so the parity captures and the scripted suite still see the
        // hand-written twenty in their known order -- a fixture that changed
        // size would move every coordinate-pinned test and every reference
        // score, which is a much worse trade than typing an env var.
        //
        // The rows are DETERMINISTIC and varied: state, tag, sub-agent counts
        // and title length all cycle on the index, because a thousand
        // identical rows measure one row a thousand times. Titles are long
        // enough to exercise the ellipsizer (gap #79) on roughly a third.
        // A 0..100 percentage from the environment.
        const auto stressPct = [](const char* name) {
            const char* v = std::getenv(name);
            int pct = (v != nullptr && *v != '\0') ? std::atoi(v) : 0;
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            return pct;
        };
        const int pinnedPct = stressPct("HANABI_STRESS_PINNED");
        const int archivedPct = stressPct("HANABI_STRESS_ARCHIVED");
        // HANABI_STRESS_ARCHIVED_COUNT=<n>: exactly n of the synthetic rows
        // archived, spread evenly rather than clustered at one end. A
        // percentage cannot say 3,107 of 3,585, and the click sweep is
        // sized at a measured catalog (docs/perf/CLICKS.md), so it needs
        // the count the measurement gave. Wins over the percentage.
        const int archivedCount = [] {
            const char* v = std::getenv("HANABI_STRESS_ARCHIVED_COUNT");
            return v != nullptr && *v != '\0' ? std::atoi(v) : -1;
        }();
        if (const char* n = std::getenv("HANABI_STRESS_SESSIONS");
            n != nullptr && *n != '\0') {
            const int count = std::atoi(n);
            static const char* kVerbs[] = {
                "profiling", "migrating", "sweeping", "reindexing", "draining",
                "backfilling", "reconciling", "compacting"};
            static const char* kNouns[] = {
                "the quota shard", "row 212's ledger", "the retry queue",
                "oncall handoff", "the ranking config",
                "a cohort that will not converge", "the nightly export"};
            static const ThreadState kStates[] = {
                ThreadState::Running, ThreadState::Ready,
                ThreadState::Attention, ThreadState::Parked,
                ThreadState::Working, ThreadState::Unknown};
            static const ThreadTag kTags[] = {
                ThreadTag::None, ThreadTag::Blocked, ThreadTag::Review,
                ThreadTag::None};
            for (int k = 0; k < count; ++k) {
                Session s;
                std::string title = std::string(kVerbs[k % 8]) + " " +
                                    kNouns[(k * 3) % 7];
                // Every third title is long enough to need ellipsizing.
                if (k % 3 == 0)
                    title += " \xe2\x80\x94 and reporting back on what moved";
                s.summary = pf("s" + std::to_string(k), title, k % 4,
                               (k % 5 == 0) ? "idle" : "active",
                               kStates[k % 6], kTags[k % 4],
                               "synthetic stress row " + std::to_string(k));
                s.summary.updated_at = mins_ago(k % 720);
                // Starred and Archived are two of the five screens and the
                // synthetic catalog put NOTHING in either of them, at any
                // size -- so `HANABI_VIEW=starred HANABI_STRESS_SESSIONS=2000`
                // measured an empty state and read as a pass. Both digest
                // views that DO fill up (Blocked, Review) fill from the tag
                // cycle above; these two have no cycle to fill from because
                // starring and archiving are user acts, not backend states.
                //
                // Opt-in and off by default, for the reason the whole block
                // is: an existing script that sets HANABI_STRESS_SESSIONS is
                // pinned to the row counts it produces, and archiving a
                // fraction of them would move every one of those numbers.
                // A percentage rather than a count, so it tracks whatever
                // catalog size the caller asked for.
                if (k % 100 < pinnedPct) s.summary.starred = true;
                // ThreadState::Archived, not status="archived": is_archived
                // reads the state (under the user's local override), and the
                // status string is a free-form field nothing derives from.
                const bool archivedRow =
                    archivedCount >= 0 && count > 0
                        ? (static_cast<long long>(k + 1) * archivedCount / count >
                           static_cast<long long>(k) * archivedCount / count)
                        // Past the pinned band, never on it: both took
                        // k % 100 < 10, so every archived row was also
                        // pinned, and a pin wins -- Archived held nothing.
                        : (k % 100 - pinnedPct + 100) % 100 < archivedPct;
                if (archivedRow) {
                    s.summary.status = "archived";
                    s.summary.state = ThreadState::Archived;
                }
                // A tenth carry sub-agents, the way a real catalog does.
                if (k % 10 == 0) {
                    s.sub_agents = {
                        {"ss1", "shard 1", SubAgentState::Done, "converted"},
                        {"ss2", "shard 2", SubAgentState::Running, "in flight"},
                    };
                }
                // Transcript length cycles in materialize_stress, which
                // builds the turns when a row is opened. The scale fixture
                // clones messages, so it alone still needs them here.
                if (mock_scale::from_env() > 1) materialize_stress(s);
                v.push_back(std::move(s));
            }
        }

        if (const char* folders = std::getenv("HANABI_FOLDER_DEMO");
            folders != nullptr && *folders != '\0' && v.size() >= 3) {
            v[0].summary.folder = "/work/orchards";
            v[1].summary.folder = "/work/orchards";
            v[2].summary.folder = "/work/monetization";
            for (Session& s : v)
                if (s.summary.id == "r7")
                    s.summary.folder = "/work/orchards";
            v[0].summary.attached_nodes = {"linux-box"};
            v[1].summary.attached_nodes = {"linux-box"};
            v[2].summary.attached_nodes = {"shared-mac"};
        }

        // THE BRAKES AND THE TWO NEW MARKS, on demand.
        //
        // Env-gated rather than seeded, because these rows exist to be
        // PHOTOGRAPHED and asserted on: adding them to the default catalog
        // would move every baseline that shows the list, for states most
        // sessions never reach. The knob is in kFixtureEnv above, which is what
        // keeps the catalog cache honest across a suite that runs many scripts
        // in one process.
        if (const char* brakes = std::getenv("HANABI_BRAKES_DEMO");
            brakes != nullptr && *brakes != '\0') {
            {
                Session s;
                s.summary = pf("bz1", "canary cohort rollout", 4, "active",
                               ThreadState::Running, ThreadTag::None,
                               "held while the cohort is under review");
                s.summary.frozen = true;
                s.summary.frozen_by = "bz1";
                s.summary.frozen_reason = "under review by the canary owner";
                s.messages = {
                    {"m1", Role::User,
                     "roll the new pricing copy to the canary cohort.",
                     mins_ago(9), ""},
                    {"m2", Role::Assistant,
                     "Staged and ready. Waiting on the cohort owner before "
                     "anything touches production.",
                     mins_ago(4), ""},
                };
                v.push_back(std::move(s));
            }
            {
                Session s;
                s.summary = pf("bz2", "nightly digest", 5, "idle",
                               ThreadState::Parked, ThreadTag::None,
                               "replies are off until morning");
                // Paused arrives on the ATTACH, never on a catalog row (see
                // types.h). The mock's get_session hands the whole Session, so
                // setting it here is the same route the real client takes:
                // attach -> apply_attach_brakes -> the list overlay.
                s.summary.replies_paused = true;
                s.messages = {
                    {"m1", Role::System,
                     "Recurring: assemble the nightly digest.", mins_ago(40),
                     ""},
                };
                v.push_back(std::move(s));
            }
            {
                Session s;
                s.summary = pf("bz3", "which region first?", 7, "active",
                               ThreadState::Attention, ThreadTag::Waiting,
                               "waiting for you to pick a region");
                s.messages = {
                    {"m1", Role::User, "start the regional backfill.",
                     mins_ago(12), ""},
                    {"m2", Role::Assistant,
                     "Ready to start. Which region should go first - eu-west "
                     "or us-east? Nothing runs until you say.",
                     mins_ago(7), ""},
                };
                v.push_back(std::move(s));
            }
            {
                Session s;
                s.summary = pf("bz4", "filed from the web", 6, "idle",
                               ThreadState::Ready, ThreadTag::Done,
                               "archived somewhere that is not this Mac");
                s.summary.server_archived_at_ms = 1781520000000;
                s.messages = {
                    {"m1", Role::Assistant, "Filed. Nothing left to do here.",
                     mins_ago(55), ""},
                };
                v.push_back(std::move(s));
            }
            {
                // A freeze the CATALOG has not caught up with: the row is
                // stale (the poll that fetched it predates the freeze) and the
                // attach carries the truth. `catalog_row` does not strip
                // `frozen` -- it is a real summary-row key -- so this fixture
                // makes the row honestly unfrozen and lets the attach be the
                // only source, which is the race a live client hits whenever a
                // freeze lands between two polls.
                Session s;
                s.summary = pf("bz6", "frozen since the last poll", 3,
                               "active", ThreadState::Running, ThreadTag::None,
                               "the row still thinks this is running");
                s.summary.frozen = true;
                s.summary.frozen_by = "bz6";
                s.summary.frozen_reason = "frozen after the catalog was read";
                s.messages = {
                    {"m1", Role::User, "keep the shard rebalance going.",
                     mins_ago(8), ""},
                    {"m2", Role::Assistant,
                     "Rebalancing. Two shards moved, four to go.", mins_ago(3),
                     ""},
                };
                v.push_back(std::move(s));
            }
            {
                // Halt is attach-only, so it lives on the DETAIL rather than
                // on the row: this thread's list mark is ordinary and the
                // composer is the only place that says it.
                Session s;
                s.summary = pf("bz5", "queue drain, paused by an ancestor", 11,
                               "active", ThreadState::Working, ThreadTag::None,
                               "no run will start until it is resumed");
                // Containment, not an own halt: `halted` stays false and the
                // brake comes from the ancestor chain, which is the exact
                // combination the wire sends to a descendant.
                s.halted = false;
                s.halt_contained = true;
                s.halted_by = "bz0";
                s.halted_reason = "the parent halted the whole subtree";
                s.messages = {
                    {"m1", Role::User, "drain the retry queue.", mins_ago(18),
                     ""},
                    {"m2", Role::Assistant,
                     "Drained 212 of 940 before the halt landed.", mins_ago(11),
                     ""},
                };
                v.push_back(std::move(s));
            }
        }

        // Every catalog session runs on the native harness unless a fixture
        // above said otherwise -- what hello.state.harness would carry.
        for (Session& s : v) {
            // hello.access: the fixture's, or owner (the demo user owns them).
            if (const char* a = std::getenv("HANABI_MOCK_ACCESS"); a && *a)
                s.access = session_access_from_wire(a);
            else
                s.access = SessionAccess::Owner;
            s.can_halt = s.access == SessionAccess::Owner &&
                         std::getenv("HANABI_MOCK_NO_HALT") == nullptr &&
                         std::getenv("HANABI_MOCK_NO_HALT_ADVERT") == nullptr;
            if (s.model.harness.empty()) s.model.harness = "native";
            // The harness default every untuned session resolves to (what
            // hello.state.option_defaults.llm.model says); the capture's
            // fixture resolves to Opus 5. A fixture with its own above keeps it.
            if (s.model.harness_default.empty()) {
                s.model.harness_default = kMockHarnessDefault;
                if (s.model.requested.empty()) s.model.requested = s.model.harness_default;
            }
        }
        mock_scale::apply(v, mock_scale::from_env(), mock_now());
        // HANABI_MOCK_CHILDREN=<parent>:<finished>:<running> replaces one
        // parent's children exactly. Scaling every tenth synthetic row could
        // make 2,000 children in total, but not the measured shape that is
        // likely to hang: one long-lived parent, 2,000 finished children,
        // and only a handful still running.
        if (const char* spec = std::getenv("HANABI_MOCK_CHILDREN");
            spec != nullptr && *spec != '\0') {
            const std::string text = spec;
            const std::size_t first = text.find(':');
            const std::size_t second = text.find(':', first + 1);
            if (first != std::string::npos && second != std::string::npos) {
                const std::string parent = text.substr(0, first);
                const int finished = std::max(0, std::atoi(text.c_str() + first + 1));
                const int running = std::max(0, std::atoi(text.c_str() + second + 1));
                for (Session& s : v) {
                    if (s.summary.id != parent) continue;
                    s.sub_agents.clear();
                    s.sub_agents.reserve(finished + running);
                    for (int i = 0; i < running; ++i)
                        s.sub_agents.push_back(
                            {parent + "c" + std::to_string(i),
                             "running child " + std::to_string(i),
                             SubAgentState::Running, "still working"});
                    for (int i = 0; i < finished; ++i)
                        s.sub_agents.push_back(
                            {parent + "d" + std::to_string(i),
                             "finished child " + std::to_string(i),
                             SubAgentState::Done, "reported back"});
                }
            }
        }
        return v;
    }
};

}  // namespace api
