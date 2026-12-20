#include <cmath>
#include <cstdio>

#include "../../src/ui/attachment_chip.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                               \
        }                                                         \
    } while (0)

namespace chip = hanabi::attachment_chip;

int main() {
    // "notes.pdf" photographed as "notes...." because the chip priced the
    // name at an unscaled 11 and drew it about 1.17 times wider, then
    // took a 20pt inset off both sides. Whatever ruler the caller hands
    // in, the label box now holds exactly what that ruler measured.
    for (const float name_w : {30.0f, 52.4f, 61.3f, 140.0f, 300.0f}) {
        for (const bool thumb : {false, true}) {
            const float w = chip::chip_w(name_w, 600.0f, thumb);
            CHECK(chip::label_w(w, thumb) >= name_w);
        }
    }
    // A chip never asks for more than the bubble can give it, and the
    // label is what shrinks.
    CHECK(chip::chip_w(400.0f, 180.0f, false) == 180.0f);
    CHECK(chip::label_w(180.0f, false) < 400.0f);
    CHECK(chip::chip_w(50.0f, 0.0f, false) == 0.0f);

    // The kinds a chip can tell apart. Media type first, extension for a
    // local file that arrived without one.
    CHECK(chip::kind_of("shot.png", "image/png") == chip::Kind::Image);
    CHECK(chip::kind_of("notes.pdf", "application/pdf") == chip::Kind::Pdf);
    CHECK(chip::kind_of("notes.pdf", "") == chip::Kind::Pdf);
    CHECK(chip::kind_of("main.cpp", "") == chip::Kind::Text);
    CHECK(chip::kind_of("clip.mov", "video/quicktime") == chip::Kind::Video);
    CHECK(chip::kind_of("take.m4a", "") == chip::Kind::Audio);
    CHECK(chip::kind_of("bundle.zip", "application/zip") == chip::Kind::Archive);
    CHECK(chip::kind_of("mystery", "application/octet-stream") == chip::Kind::File);
    // A thumbnail stands taller than a pill, or it isn't a picture.
    CHECK(chip::chip_h(true) > chip::chip_h(false));

    // A click has somewhere to go. A space in a filename used to make the
    // workspace refuse the whole string.
    CHECK(chip::file_url("/tmp/my notes.pdf") == "file:///tmp/my%20notes.pdf");
    CHECK(chip::file_url("") == "");
    CHECK(chip::view_path("123") == "/api/attachments/view?file_id=123");
    // An id off the wire can't aim the credential at another route.
    CHECK(chip::view_path("../inbox") == "");
    CHECK(chip::view_path("1&next=/api/other") == "");
    CHECK(chip::view_path("") == "");

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
