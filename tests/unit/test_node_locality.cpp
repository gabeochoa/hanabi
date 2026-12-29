#include <cstdio>
#include <filesystem>

#include "../../src/api/attachments.h"
#include "../../src/api/node_locality.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace locality = api::node_locality;

int main() {
    const locality::ThisMac mac{{"Orchard Mac", "orchard", "orchard.example"},
                                "C02ABC123456"};

    // The spellings a node id honestly carries.
    CHECK(locality::is_this_mac("orchard", mac));
    CHECK(locality::is_this_mac("orchard.local", mac));
    CHECK(locality::is_this_mac("Orchard-C02ABC123456", mac));
    CHECK(locality::is_this_mac("orchard.local-C02ABC123456", mac));
    CHECK(locality::is_this_mac("orchard-mac", mac));
    CHECK(locality::is_this_mac("orchard.example", mac));
    CHECK(locality::is_this_mac("cli:orchard", mac));
    CHECK(locality::is_this_mac("CLI:ORCHARD.LOCAL", mac));

    // Everything else is another machine, however familiar. A wrong
    // serial is the case that matters: two Macs can share a name,
    // and only one of them is this disk.
    CHECK(!locality::is_this_mac("", mac));
    CHECK(!locality::is_this_mac("linux-box", mac));
    CHECK(!locality::is_this_mac("orchard-2", mac));
    CHECK(!locality::is_this_mac("orchard-C02ZZZ999999", mac));
    CHECK(!locality::is_this_mac("my-orchard", mac));
    CHECK(!locality::is_this_mac("orchard.example.evil", mac));
    CHECK(!locality::is_this_mac("orch", mac));
    CHECK(!locality::is_this_mac("a-very-long-prefix:orchard", mac));
    CHECK(!locality::is_this_mac("orchard", locality::ThisMac{}));
    // Without a serial, a serial-shaped id can't be proved ours.
    CHECK(!locality::is_this_mac(
        "orchard-C02ABC123456",
        locality::ThisMac{{"orchard"}, ""}));

    // A folder chip: there, named, and never a file.
    std::error_code ec;
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path(ec) / "hanabi-locality-folder";
    std::filesystem::create_directories(dir, ec);
    const auto staged = api::attachments::stage_folder(dir.string() + "/", "orchard");
    CHECK(staged.ok);
    if (staged.ok) {
        CHECK(staged.value.folder_path);
        CHECK(staged.value.name == "hanabi-locality-folder");
        CHECK(staged.value.path.back() != '/');
        CHECK(staged.value.media_type.empty());
        CHECK(api::attachments::folder_path_line(staged.value) ==
              "Folder on orchard: " + staged.value.path);
        CHECK(api::attachments::file_count({staged.value, staged.value}) == 0);
        // One reaching a transport is refused, not read as a file.
        api::OutgoingMessage message;
        message.text = "hi";
        message.attachments = {staged.value};
        CHECK(!api::attachments::validate_message(message).ok);
    }
    CHECK(!api::attachments::stage_folder((dir / "missing").string(), "orchard").ok);
    std::filesystem::remove_all(dir, ec);

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
