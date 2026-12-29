// A folder header says empty, how many want you, loading, or failed -- not a
// bare member count that reads the same in all five situations.
#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ecs/folder_state.h"
#include "../../src/ecs/sidebar_buckets.h"
#include "../../src/ecs/sidebar_drafts.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

using api::SessionSummary;
using ecs::model::CatalogRead;
using ecs::model::FolderState;
using Members = std::vector<const SessionSummary*>;

static SessionSummary row(std::string id, api::ThreadState state,
                          api::ThreadTag tag, std::string folder = "/w") {
    SessionSummary s;
    s.id = std::move(id);
    s.title = s.id;
    s.state = state;
    s.tag = tag;
    s.folder = std::move(folder);
    return s;
}

static void test_a_failed_read_outranks_a_pending_one() {
    CHECK(ecs::model::catalog_read(false, "") == CatalogRead::Loading);
    CHECK(ecs::model::catalog_read(true, "") == CatalogRead::Fresh);
    CHECK(ecs::model::catalog_read(true, "timed out") == CatalogRead::Failed);
    CHECK(ecs::model::catalog_read(false, "timed out") == CatalogRead::Failed);
}

static void test_the_count_is_the_smart_views_rule() {
    const SessionSummary idle = row("a", api::ThreadState::Unknown,
                                    api::ThreadTag::None);
    const SessionSummary blocked = row("b", api::ThreadState::Attention,
                                       api::ThreadTag::Blocked);
    const SessionSummary waiting = row("c", api::ThreadState::Attention,
                                       api::ThreadTag::Waiting);
    const SessionSummary failed = row("d", api::ThreadState::Attention,
                                      api::ThreadTag::Failed);
    const SessionSummary ready = row("e", api::ThreadState::Ready,
                                     api::ThreadTag::Review);
    const SessionSummary running = row("f", api::ThreadState::Running,
                                       api::ThreadTag::None);
    const Members members{&idle, &blocked, &waiting, &failed, &ready, &running};
    const FolderState f =
        ecs::model::folder_state(members, 0, CatalogRead::Fresh);
    CHECK(f.total == 6);
    CHECK(f.attention == 4);
    int viewCount = 0;
    for (const SessionSummary* s : members)
        if (ecs::model::needs_you(*s))
            ++viewCount;
    CHECK(f.attention == viewCount);
    CHECK(ecs::model::folder_count_label(f) == "6");  // Needs you is a section now
}

static void test_every_state_reads_differently() {
    const SessionSummary idle = row("a", api::ThreadState::Unknown,
                                    api::ThreadTag::None);
    const Members four{&idle, &idle, &idle, &idle};
    const Members none;

    CHECK(ecs::model::folder_count_label(
              ecs::model::folder_state(four, 0, CatalogRead::Fresh)) == "4");
    CHECK(ecs::model::folder_count_label(
              ecs::model::folder_state(none, 0, CatalogRead::Fresh)) ==
          "0");
    CHECK(ecs::model::folder_count_label(
              ecs::model::folder_state(none, 3, CatalogRead::Fresh)) ==
          "0");
    CHECK(ecs::model::folder_count_label(
              ecs::model::folder_state(four, 0, CatalogRead::Loading)) ==
          "loading\xe2\x80\xa6");
    CHECK(ecs::model::folder_count_label(
              ecs::model::folder_state(four, 0, CatalogRead::Failed)) ==
          "could not be read");
    // A stale count never masquerades as a fresh one: neither non-Fresh arm
    // prints the number.
    const std::string loading = ecs::model::folder_count_label(
        ecs::model::folder_state(four, 0, CatalogRead::Loading));
    const std::string failed = ecs::model::folder_count_label(
        ecs::model::folder_state(four, 0, CatalogRead::Failed));
    CHECK(loading.find('4') == std::string::npos);
    CHECK(failed.find('4') == std::string::npos);
}

static void test_the_buckets_count_what_the_filter_hid() {
    std::vector<SessionSummary> catalog;
    catalog.push_back(row("s1", api::ThreadState::Unknown, api::ThreadTag::None));
    catalog.back().hidden = true;
    catalog.push_back(row("s2", api::ThreadState::Unknown, api::ThreadTag::None));
    ecs::model::SidebarBuckets buckets;
    const ecs::model::SearchHooks noContent;
    ecs::model::ListOptions o;
    o.grouping = ecs::model::Grouping::Status;
    buckets.rebuild(1, catalog, "", o, noContent);
    CHECK(buckets.hidden_count() == 1);
    CHECK(buckets.total_rows() == 1);
    o.visibility.showHidden = true;
    buckets.rebuild(1, catalog, "", o, noContent);
    CHECK(buckets.total_rows() == 2);
}

static void test_only_unsent_work_becomes_a_draft() {
    std::printf("test_only_unsent_work_becomes_a_draft\n");
    namespace drafts = ecs::model::sidebar_drafts;
    const std::string key = "reply:t\x1ft1";
    CHECK(!drafts::entry_of(key, "", 0));
    CHECK(!drafts::entry_of(key, "  \n\t ", 0));
    const auto files = drafts::entry_of(key, "", 2);
    CHECK(files && !files->has_text && files->attachments == 2);
    CHECK(files && files->snippet == "2 files ready to send");
    const auto words = drafts::entry_of(key, "  hold\n the   batch  ", 0);
    CHECK(words && words->snippet == "hold the batch" && words->has_text);
    CHECK(drafts::count_words(0).empty());
    CHECK(drafts::count_words(1) == " \xc2\xb7 1 draft");
    CHECK(drafts::count_words(3) == " \xc2\xb7 3 drafts");
    // The cap never leaves half a character behind.
    const std::string cut =
        drafts::snippet_of("caf\xc3\xa9 and more words here", 0, 4);
    CHECK(cut == "caf\xe2\x80\xa6");
}

int main() {
    std::printf("=== test_folder_state ===\n");
    test_a_failed_read_outranks_a_pending_one();
    test_the_count_is_the_smart_views_rule();
    test_every_state_reads_differently();
    test_the_buckets_count_what_the_filter_hid();
    test_only_unsent_work_becomes_a_draft();
    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
