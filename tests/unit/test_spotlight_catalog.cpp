#include <cstdio>
#include <string>
#include <unordered_set>
#include <vector>

#include "../../src/api/cold_catalog.h"
#include "../../src/util/spotlight_catalog.h"

static int failures = 0;
#define CHECK(value)                                             \
    do {                                                         \
        if (!(value)) {                                          \
            std::printf("FAIL: %s line %d\n", #value, __LINE__); \
            ++failures;                                          \
        }                                                        \
    } while (0)

namespace sp = hanabi::spotlight;

static api::SessionSummary session(std::string id, std::string title,
                                   std::string preview, int64_t updated) {
    api::SessionSummary value;
    value.id = std::move(id);
    value.title = std::move(title);
    value.preview = std::move(preview);
    value.updated_at = updated;
    return value;
}

static void test_recent_first_and_bounded() {
    std::vector<api::SessionSummary> sessions;
    for (std::size_t i = 0; i < sp::kMaxCatalogItems + 4; ++i)
        sessions.push_back(session("id-" + std::to_string(i), "title",
                                   "preview", static_cast<int64_t>(i)));
    const auto items = sp::make_catalog(sessions);
    CHECK(items.size() == sp::kMaxCatalogItems);
    CHECK(items.front().id == "id-2003");
    CHECK(items.back().id == "id-4");
}

static void test_titles_and_dates_only() {
    auto s = session("space/id ?", "", "the conversation itself", 4);
    s.last_event_unix_ms = 1700000000000LL;
    const auto items = sp::make_catalog({s});
    CHECK(items.size() == 1);
    CHECK(items[0].title == "Untitled thread");
    CHECK(items[0].updated_at == 1700000000LL);
    CHECK(items[0].url == std::string(product_branding::kUrlScheme) +
                              "://thread/space%2Fid%20%3F");
    std::string long_title(239, 'a');
    long_title += "\xe2\x9c\x93tail";
    const auto cut = sp::make_catalog({session("long", long_title, "", 1)});
    CHECK(cut[0].title.size() <= sp::kMaxTitleBytes && cut[0].title.back() == 'a');
    // There is no field a preview could travel in, so changing one changes
    // nothing the index is handed -- not even the signature that decides
    // whether to sync.
    s.preview = "something else entirely";
    CHECK(sp::signature(sp::make_catalog({s})) == sp::signature(items));
}

static void test_children_hidden_and_sensitive_sessions_are_out() {
    auto child = session("child", "the parent's work, restated", "", 9);
    child.parent_id = "parent";
    auto hidden = session("hidden", "not to be listed", "", 8);
    hidden.hidden = true;
    auto secret = session("secret", "the sensitive title", "", 7);
    secret.control_modes = std::vector<std::string>{"sensitive"};
    auto guarded = session("guarded", "the protected title", "", 6);
    guarded.control_modes = std::vector<std::string>{"protected"};
    auto unreadable = session("unreadable", "who knows", "", 5);
    unreadable.control_modes_unreadable = true;
    // No set on this row, but an attach already told this Mac.
    auto latched = session("latched", "the remembered title", "", 4);
    auto standard = session("open", "ordinary", "", 3);
    standard.control_modes = std::vector<std::string>{};

    const auto items = sp::make_catalog(
        {child, hidden, secret, guarded, unreadable, latched, standard,
         session("parent", "the parent", "", 2)},
        std::unordered_set<std::string>{"latched"});
    CHECK(items.size() == 2);
    if (items.size() == 2) CHECK(items[0].id == "open" && items[1].id == "parent");

    // Membership is in the signature, so a session that turns sensitive is
    // a sync -- and the native sweep retracts it because it is missing from
    // the identifiers it is handed.
    standard.control_modes = std::vector<std::string>{"sensitive"};
    CHECK(sp::signature(sp::make_catalog({standard})) !=
          sp::signature(sp::make_catalog({session("open", "ordinary", "", 3)})));
}

static void test_empty_and_duplicate_ids_are_removed() {
    const auto items = sp::make_catalog(
        {session("", "empty", "", 9), session("same", "new", "", 8),
         session("same", "old", "", 1)});
    CHECK(items.size() == 1);
    CHECK(items[0].title == "new");
}

static void test_a_refused_sync_stays_owed() {
    using sp::SyncOutcome;
    sp::SyncGate gate;
    CHECK(gate.should_sync(1, 100, SyncOutcome::Idle));
    CHECK(!gate.should_sync(1, 100, SyncOutcome::Indexing));
    // Refused: not again at once, and not forgotten either.
    CHECK(!gate.should_sync(1, 100, SyncOutcome::Error));
    CHECK(!gate.should_sync(1, 119, SyncOutcome::Error));
    CHECK(gate.should_sync(1, 120, SyncOutcome::Error));  // 20 seconds on
    CHECK(!gate.should_sync(1, 120, SyncOutcome::Error));
    CHECK(!gate.should_sync(1, 159, SyncOutcome::Error));
    CHECK(gate.should_sync(1, 160, SyncOutcome::Error));  // then 40
    CHECK(!gate.should_sync(1, 160, SyncOutcome::Ready));
    CHECK(!gate.should_sync(1, 9999, SyncOutcome::Ready));  // done is done
    // A changed catalog asks a new question straight away.
    CHECK(gate.should_sync(2, 9999, SyncOutcome::Ready));

    sp::SyncGate refused;
    CHECK(refused.should_sync(1, 0, SyncOutcome::Idle));
    CHECK(!refused.should_sync(1, 0, SyncOutcome::PersistentError));
    CHECK(!refused.should_sync(1, 100000, SyncOutcome::PersistentError));
    CHECK(refused.should_sync(2, 100000, SyncOutcome::PersistentError));

    CHECK(sp::retry_delay(1) == 20 && sp::retry_delay(2) == 40 &&
          sp::retry_delay(9) == sp::kRetryCapSeconds);
}

static void test_the_switch_clears_and_then_resumes() {
    using sp::SyncOutcome;
    using Action = sp::Indexing::Action;

    // The ordinary life of the switch. On syncs once and then has nothing to
    // say; off clears once; on again sends the SAME catalog, because the
    // clear emptied an index the gate still believed was current. That last
    // step is the whole reason the gate resets.
    sp::Indexing ix;
    CHECK(ix.step(true, 7, 100, SyncOutcome::Idle) == Action::Sync);
    CHECK(ix.step(true, 7, 100, SyncOutcome::Indexing) == Action::None);
    CHECK(ix.step(true, 7, 101, SyncOutcome::Ready) == Action::None);
    CHECK(ix.step(true, 7, 9999, SyncOutcome::Ready) == Action::None);
    CHECK(ix.step(false, std::nullopt, 10000, SyncOutcome::Ready) == Action::Clear);
    CHECK(ix.step(false, std::nullopt, 10000, SyncOutcome::Indexing) == Action::None);
    CHECK(ix.step(false, std::nullopt, 10001, SyncOutcome::Ready) == Action::None);
    CHECK(ix.step(false, 7, 20000, SyncOutcome::Ready) == Action::None);  // no sync while off
    CHECK(ix.step(true, 7, 20001, SyncOutcome::Ready) == Action::Sync);
    CHECK(ix.step(true, 7, 20002, SyncOutcome::Ready) == Action::None);

    // A launch whose file already says off clears before any catalog loads,
    // and a catalog that hasn't loaded is never a reason to sync.
    sp::Indexing cold;
    CHECK(cold.step(false, std::nullopt, 0, SyncOutcome::Idle) == Action::Clear);
    CHECK(cold.step(false, std::nullopt, 1, SyncOutcome::Ready) == Action::None);
    sp::Indexing loading;
    CHECK(loading.step(true, std::nullopt, 0, SyncOutcome::Idle) == Action::None);
    CHECK(loading.step(true, 3, 1, SyncOutcome::Idle) == Action::Sync);

    // A refused clear stays owed on the sync's backoff, and Spotlight's own
    // "never" ends it.
    sp::Indexing refused;
    CHECK(refused.step(false, std::nullopt, 100, SyncOutcome::Ready) == Action::Clear);
    CHECK(refused.step(false, std::nullopt, 100, SyncOutcome::Error) == Action::None);
    CHECK(refused.step(false, std::nullopt, 119, SyncOutcome::Error) == Action::None);
    CHECK(refused.step(false, std::nullopt, 120, SyncOutcome::Error) == Action::Clear);
    CHECK(refused.step(false, std::nullopt, 120, SyncOutcome::PersistentError) == Action::None);
    CHECK(refused.step(false, std::nullopt, 100000, SyncOutcome::PersistentError) == Action::None);
    // Flipping it back on is a new question, whatever the clear ran into.
    CHECK(refused.step(true, 5, 100001, SyncOutcome::PersistentError) == Action::Sync);

    // An unbundled clear answers nothing, so it waits rather than re-issuing
    // the same no-op every frame.
    sp::Indexing bare;
    CHECK(bare.step(false, std::nullopt, 0, SyncOutcome::Idle) == Action::Clear);
    CHECK(bare.step(false, std::nullopt, 100000, SyncOutcome::Idle) == Action::None);

    // A flip lets the operation in flight finish. A delete beside a live sync
    // can land before the batch it meant to retract, and a sync beside a live
    // clear can be wiped by it.
    sp::Indexing racing;
    CHECK(racing.step(true, 7, 0, SyncOutcome::Idle) == Action::Sync);
    CHECK(racing.step(false, std::nullopt, 1, SyncOutcome::Indexing) == Action::None);
    CHECK(racing.step(false, std::nullopt, 2, SyncOutcome::Indexing) == Action::None);
    CHECK(racing.step(false, std::nullopt, 3, SyncOutcome::Ready) == Action::Clear);
    CHECK(racing.step(true, 7, 4, SyncOutcome::Indexing) == Action::None);
    CHECK(racing.step(true, 7, 5, SyncOutcome::Ready) == Action::Sync);
}

static void test_the_archive_is_probed_not_unpacked() {
    // The cold half through the packed probe: newest first across both
    // halves, the event clock outranking updated_at, and every
    // exclusion the hot rows get -- a child, a hidden row, a refused
    // set and a latched id -- still out.
    api::ColdCatalog cold;
    std::vector<api::SessionSummary> rows;
    for (int i = 0; i < 4000; ++i)
        rows.push_back(session("old-" + std::to_string(i), "old title", "", i));
    rows[3999].last_event_unix_ms = 9000000;  // moved at 9000, not 3999
    auto kid = session("kid", "child", "", 99999);
    kid.parent_id = "old-1";
    auto hidden = session("hidden", "hidden", "", 99998);
    hidden.hidden = true;
    auto guarded = session("guarded", "guarded", "", 99997);
    guarded.control_modes = std::vector<std::string>{"sensitive"};
    rows.push_back(kid);
    rows.push_back(hidden);
    rows.push_back(guarded);
    rows.push_back(session("latched", "latched", "", 99996));
    cold.replace_rows(std::move(rows));
    const std::unordered_set<std::string> sensitive{"latched"};
    const auto archived = sp::cold_candidates(
        sensitive, [&](const std::function<void(std::string_view)>& fn) {
            cold.scan_packed(fn);
        });
    const auto items = sp::make_catalog(
        {session("live", "live", "", 5000)}, sensitive, archived);
    CHECK(items.size() == sp::kMaxCatalogItems);
    CHECK(items.front().id == "old-3999");
    CHECK(items[1].id == "live");
    for (const auto& item : items)
        CHECK(item.id != "kid" && item.id != "hidden" &&
              item.id != "guarded" && item.id != "latched");
}

int main() {
    test_recent_first_and_bounded();
    test_titles_and_dates_only();
    test_children_hidden_and_sensitive_sessions_are_out();
    test_empty_and_duplicate_ids_are_removed();
    test_a_refused_sync_stays_owed();
    test_the_switch_clears_and_then_resumes();
    test_the_archive_is_probed_not_unpacked();
    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
