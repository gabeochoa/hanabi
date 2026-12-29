// The licenses manifest and the Settings catalogue have to name the
// same components, in the same sections, or the pane grows a row with
// nothing behind it -- which is the failure the catalogue exists to
// prevent, one level down.
#include <cstdio>
#include <set>
#include <string>
#include <string_view>

#include "../../src/core/bundled_licenses.h"
#include "../../src/ui/settings_catalog.h"

static int g_failures = 0;
static int g_checks = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        ++g_checks;                                                    \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

namespace cat = hanabi::settings_catalog;
namespace lic = hanabi::licenses;

int main() {
    std::set<std::string_view> ids;
    for (const lic::Component& c : lic::kComponents) {
        CHECK(ids.insert(c.id).second);
        CHECK(std::string_view(c.name).size() > 0);
        CHECK(std::string_view(c.license).size() > 0);
        CHECK(std::string_view(c.role).size() > 0);
        CHECK(std::string_view(c.source).size() > 0);
        CHECK(std::string_view(c.evidence).size() > 0);
        // Everything the build carries owes a notice. What macOS
        // provides owes none, and claiming one would be worse.
        CHECK((c.carried == lic::Carried::FromMacos) ==
              std::string_view(c.notice).empty());
        CHECK((c.carried == lic::Carried::InBundle) ==
              (std::string_view(c.resource).size() > 0));
        CHECK(lic::find(c.id) == &c);

        const cat::Row* row = cat::find_row(std::string("license_") + c.id);
        CHECK(row != nullptr);
        if (row == nullptr) continue;
        CHECK(row->pane == cat::Pane::Licenses);
        CHECK(std::string_view(row->title) == c.name);
        CHECK(std::string_view(row->section) == lic::section(c.carried));
        CHECK(row->readout);
    }
    CHECK(lic::find("catch2") == nullptr);
    CHECK(lic::find("vulkan") == nullptr);

    // And the other way: the pane holds exactly the manifest.
    const auto rows = cat::rows_in(cat::Pane::Licenses);
    CHECK(rows.size() == lic::kComponents.size());
    for (size_t i = 0; i < rows.size() && i < lic::kComponents.size(); ++i)
        CHECK(std::string_view(rows[i]->id).substr(8) ==
              lic::kComponents[i].id);

    // Sections run in one stretch each, because a card per section is
    // how the pane draws them.
    std::set<std::string_view> closed;
    std::string_view open;
    for (const lic::Component& c : lic::kComponents) {
        const std::string_view s = lic::section(c.carried);
        if (s != open) {
            CHECK(closed.count(s) == 0);
            if (!open.empty()) closed.insert(open);
            open = s;
        }
    }

    // OpenSSL is the one component a build can honestly lack, and the
    // About row's number moves with it rather than describing the
    // repository.
    CHECK(lic::carried_count(true) == lic::carried_count(false) + 1);
    CHECK(lic::carried_count(true) ==
          static_cast<int>(lic::kComponents.size()) - 1);
    const lic::Component* ssl = lic::find("openssl");
    CHECK(ssl != nullptr && ssl->carried == lic::Carried::TlsOnly);

    // About reaches the tour, says what leaves the Mac, and opens this
    // pane. Search finds a component by name and by license.
    for (const char* id : {"welcome_tour", "privacy", "open_source_licenses"}) {
        const cat::Row* row = cat::find_row(id);
        CHECK(row != nullptr && row->pane == cat::Pane::About);
    }
    CHECK(cat::pane_from_slug("licenses") == cat::Pane::Licenses);
    CHECK(cat::pane_from_slug("credits") == cat::Pane::Licenses);
    bool sokol = false, apache = false;
    for (const cat::Hit& h : cat::search("sokol"))
        sokol = sokol || std::string_view(h.id()) == "license_sokol";
    for (const cat::Hit& h : cat::search("apache"))
        apache = apache || std::string_view(h.id()) == "license_roboto";
    CHECK(sokol);
    CHECK(apache);

    std::printf("test_bundled_licenses: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
