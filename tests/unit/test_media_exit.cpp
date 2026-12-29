#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../../src/ui/media_exit.h"

static int failures = 0;
#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__);        \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

namespace me = hanabi::media_exit;

static bool has(const std::vector<me::Row>& rows, const char* action) {
    for (const auto& row : rows)
        if (row.action == action) return true;
    return false;
}
static std::string label(const std::vector<me::Row>& rows, const char* action) {
    for (const auto& row : rows)
        if (row.action == action) return row.label;
    return {};
}

int main() {
    std::printf("=== test_media_exit ===\n");

    // A picture already on this Mac gets every exit, Finder included.
    me::Target local;
    local.image = true;
    local.name = "chart.png";
    local.media_type = "image/png";
    local.bytes_path = "/tmp/pictures/chart.png";
    local.reveal_path = local.bytes_path;
    local.open = me::Open::Viewer;
    const auto localRows = me::rows(local);
    CHECK(localRows.size() == 7);
    CHECK(label(localRows, "media_download") == "Download Image");
    CHECK(has(localRows, "media_copy_image"));
    CHECK(has(localRows, "media_copy_file"));
    CHECK(has(localRows, "media_reveal"));
    CHECK(!has(localRows, "media_copy_url"));

    // Cached bytes can be copied and kept, but the cache isn't filing.
    me::Target cached = local;
    cached.reveal_path.clear();
    cached.url = "https://web.example.test/api/attachments/view?file_id=1";
    const auto cachedRows = me::rows(cached);
    CHECK(!has(cachedRows, "media_reveal"));
    CHECK(!has(cachedRows, "media_copy_path"));
    CHECK(label(cachedRows, "media_copy_url") == "Copy Image URL");

    // A file with no bytes here still downloads through its route, and
    // offers no copy of bytes nobody holds.
    me::Target remote;
    remote.name = "harvest-notes.pdf";
    remote.media_type = "application/pdf";
    remote.web_path = "/api/attachments/view?file_id=2";
    remote.url = "https://web.example.test" + remote.web_path;
    remote.open = me::Open::Url;
    const auto remoteRows = me::rows(remote);
    CHECK(label(remoteRows, "media_open") == "Open File");
    CHECK(label(remoteRows, "media_download") == "Download File");
    CHECK(!has(remoteRows, "media_copy_file"));
    CHECK(!has(remoteRows, "media_copy_image"));

    // A truncated artifact preview: the renderer claims no bytes, so the
    // whole file still downloads from the backend while nothing offers
    // the prefix as the file.
    me::Target artifact;
    artifact.name = "report.md";
    artifact.session = "t1";
    artifact.artifact.id = "art-big";
    artifact.artifact.truncated = true;
    artifact.open = me::Open::Artifact;
    const auto artifactRows = me::rows(artifact);
    CHECK(has(artifactRows, "media_download"));
    CHECK(!has(artifactRows, "media_copy_file"));

    // A code browser's address is a page about the file.
    me::Target page;
    page.image = true;
    page.name = "logo.png";
    page.url = "https://code.example.test/repo/apps/logo.png";
    page.open = me::Open::Url;
    page.can_download = false;
    const auto pageRows = me::rows(page);
    CHECK(pageRows.size() == 2);
    CHECK(!has(pageRows, "media_download"));

    CHECK(me::rows({}).empty());

    // Only a real web address downloads. A tracker id names a page this
    // client reaches through its backend, not a file.
    const auto linked = me::link_rows("https://files.example.test/a/report.txt",
                                      "https://files.example.test/a/report.txt");
    CHECK(linked.size() == 4);
    CHECK(label(linked, "download_link") == "Download Linked File");
    CHECK(me::link_rows("D948120", "https://tracker.example.test/D948120").size() == 2);
    CHECK(me::link_rows("thread:t1", "https://web.example.test/t1").size() == 2);
    CHECK(me::link_rows("", "").empty());

    // Names stay one component, decoded, never a path.
    CHECK(me::url_file_name("https://x.test/reports/harvest%20report.txt?v=2#top") ==
          "harvest report.txt");
    CHECK(me::url_file_name("https://x.test/a/%2E%2E%2F%2E%2E%2Fconfig") == "config");
    CHECK(me::url_file_name("https://x.test") == "download");
    CHECK(me::url_file_name("https://x.test/") == "download");
    CHECK(me::url_file_name("https://x.test/charts/") == "charts");
    me::Target alt;
    alt.image = true;
    alt.name = "North field at dusk";
    alt.media_type = "image/png";
    alt.bytes_path = "/tmp/cache/picture.png";
    CHECK(me::file_name(alt) == "North field at dusk.png");

    // A drag lands under the reader's name without renaming the cache.
    const auto dir = std::filesystem::temp_directory_path() / "hanabi-media-test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto source = dir / "picture.png";
    std::ofstream(source, std::ios::binary) << "pixels";
    alt.bytes_path = source.string();
    const std::string staged = me::staged_path(alt);
    CHECK(std::filesystem::path(staged).filename() == "North field at dusk.png");
    CHECK(std::filesystem::exists(source));
    CHECK(std::filesystem::file_size(staged) == 6);
    CHECK(me::staged_path(alt) == staged);
    // The reader's own file is handed over as itself.
    local.bytes_path = source.string();
    local.name = "picture.png";
    CHECK(me::staged_path(local) == source.string());

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
