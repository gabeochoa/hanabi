#include <cstdio>
#include <string>

#include "../../src/api/journal_auth.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace j = api::journal;

int main() {
    std::printf("=== test_journal_auth ===\n");
    j::AuthConfig cfg;
    // No deployment is compiled in: hosts and identities start empty, and
    // the wire names are Hanabi's public defaults.
    CHECK(cfg.host.empty() && cfg.mint_host.empty() && cfg.verifier.empty());
    CHECK(cfg.web_origin.empty() && cfg.web_verifier.empty());
    CHECK(cfg.credential_kind == "token");
    CHECK(cfg.credential_header == "x-hanabi-credential");
    CHECK(cfg.auth_cookie == "hanabi_credential");
    CHECK(cfg.app_id_header == "x-hanabi-app-id");

    cfg.verifier = "service:journal";
    cfg.validity_secs = 60;
    CHECK(j::mint_path(cfg) ==
          "/create?verifiers=service%3Ajournal&validity_period=60");
    cfg.mint_path = "/mint?kind=person&v={verifier}&ttl={validity}";
    CHECK(j::mint_path(cfg) ==
          "/mint?kind=person&v=service%3Ajournal&ttl=60");

    // The companion isn't inferred from any journal host. Both halves of
    // its local configuration have to be present.
    cfg.host = "journal.example.test";
    cfg.mint_host = "mint.example.test";
    j::resolve_web_origin(cfg, "", "");
    CHECK(!cfg.web_configured());
    j::resolve_web_origin(cfg, "web.example.test", "");
    CHECK(!cfg.web_configured() && cfg.web_origin.empty());
    j::resolve_web_origin(cfg, "web.example.test", "service:web");
    CHECK(cfg.web_configured() && cfg.web_auth().host == "web.example.test" &&
          cfg.web_auth().verifier == "service:web");

    CHECK(j::is_wire_name("x-example-credential"));
    CHECK(!j::is_wire_name(""));
    CHECK(!j::is_wire_name("has space"));
    CHECK(!j::is_wire_name("a/b"));
    CHECK(j::is_mint_path("/create?verifiers={verifier}&validity_period={validity}"));
    CHECK(!j::is_mint_path("https://example.test/{verifier}/{validity}"));
    CHECK(!j::is_mint_path("/create?verifiers={verifier}"));
    if (failures == 0) { std::printf("OK\n"); return 0; }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
