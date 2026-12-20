#include <cstdio>
#include <string>

#include "../../src/api/artifact_policy.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

using api::ArtifactFetch;
namespace ap = hanabi::artifact_policy;

static api::ArtifactRef ref(const char* mime, const char* local = "") {
    api::ArtifactRef r;
    r.id = "art-1";
    r.version = "v1";
    r.file = "f";
    r.media_type = mime;
    r.local_path = local;
    return r;
}

int main() {
    std::printf("=== test_artifact_policy ===\n");
    ArtifactFetch st{};
    std::string why;

    // A picture and a playable clip are part of the row, so they fetch
    // unasked. Everything else waits for a reader to open it, and then
    // every type fetches -- nothing is "unsupported" any more.
    CHECK(ap::settle_without_fetch(ref("audio/wav", "/cache/artifacts/a.wav"), false, st, why));
    CHECK(st == ArtifactFetch::Ready && why.empty());
    CHECK(!ap::settle_without_fetch(ref("audio/wav"), false, st, why));
    CHECK(ap::settle_without_fetch(ref("audio/webm"), false, st, why));
    CHECK(st == ArtifactFetch::Unavailable && why == "this audio format cannot be played here");
    CHECK(!ap::settle_without_fetch(ref("audio/webm"), true, st, why));  // its exits still open
    CHECK(ap::playable_audio("audio/x-m4a") && !ap::playable_audio("audio/ogg"));

    CHECK(ap::settle_without_fetch(ref("text/plain"), false, st, why));
    CHECK(st == ArtifactFetch::Idle && why.empty());
    CHECK(!ap::settle_without_fetch(ref("text/plain"), true, st, why));
    CHECK(!ap::settle_without_fetch(ref("application/pdf"), true, st, why));
    CHECK(ap::settle_without_fetch(ref("application/pdf", "/cache/a.pdf"), false, st, why));
    CHECK(st == ArtifactFetch::Ready);

    auto h = ref("image/png", "/cache/artifacts/a.png");
    h.hidden = true;
    CHECK(ap::settle_without_fetch(h, true, st, why));
    CHECK(st == ArtifactFetch::Idle && why.empty());

    CHECK(!ap::settle_without_fetch(ref(""), false, st, why));  // the read names it
    CHECK(ap::settle_without_fetch(ref("", "/cache/artifacts/x.png"), false, st, why));
    CHECK(st == ArtifactFetch::Ready);

    // Too large to preview is not a refusal: it doesn't fetch unasked, and
    // opening it reads a prefix.
    auto big = ref("image/png");
    big.size_bytes = api::disk_cache::kArtifactMaxBytes + 1;
    CHECK(ap::settle_without_fetch(big, false, st, why));
    CHECK(st == ArtifactFetch::Idle && why.empty());
    CHECK(!ap::settle_without_fetch(big, true, st, why));

    CHECK(!ap::settle_without_fetch(ref("image/png"), false, st, why));
    CHECK(ap::key_of(ref("image/png")) ==
          std::to_string(api::disk_cache::epoch()) + ":art-1@v1@f");

    CHECK(ap::drawable("image/png") && ap::drawable("image/webp") && !ap::drawable("audio/mpeg") &&
          !ap::drawable("") && !ap::drawable("text/plain"));

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
