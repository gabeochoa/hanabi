#pragma once

// What a Hanabi build actually carries, and under which license.
//
// The list came from the build, not from the vendor directory. The
// depfiles of a full app build name every vendored header the compiler
// opened, the package script names what goes into the bundle, and the
// two disagree with a directory listing in ways that matter here:
// catch2, trompeloeil, vulkan, yyjson, dr_mp3, stb_vorbis and the
// sokol audio headers all sit under vendor/ and none of them is in the
// app, so crediting them would be a longer and less true list.
// OpenSSL is the opposite case -- it isn't vendored at all, and a TLS
// build links it and ships its libraries, so its row has to answer for
// the build in front of the reader rather than for the repository.
//
// scripts/check_bundled_licenses.py holds this honest. Every vendored
// component is either an entry here or an exclusion with a reason, so
// a new vendor directory fails source checks until somebody says which
// it is, and each entry's evidence string has to still appear in its
// source, so a re-vendoring under a different license can't slide by.
//
// Notice texts live in resources/licenses/ and the pane reads them
// from the copy of the app that's running. That's deliberate: the
// BSD, MIT and font licenses ask a binary distribution to carry their
// notices, and a page that only named them wouldn't.

#include <array>
#include <string_view>

namespace hanabi::licenses {

enum class Carried {
    Compiled,   // object code in the executable
    TlsOnly,    // linked, and shipped, only in a build made with TLS
    InBundle,   // a file under resources/, copied into the .app
    FromMacos,  // linked from the system; Hanabi ships none of it
};

struct Component {
    const char* id;
    const char* name;
    const char* license;
    const char* copyright;
    // What it does here, in a sentence a reader can check.
    const char* role;
    Carried carried;
    // Under resources/licenses/, or empty where there's no notice to
    // carry because none of it ships.
    const char* notice = "";
    // Where the claim came from, and a string that has to still be
    // there. The checker reads both; the pane shows neither.
    const char* source = "";
    const char* evidence = "";
    // For a bundled file, its path under resources/, so the pane can
    // say when this copy of the app hasn't got it.
    const char* resource = "";
};

inline constexpr auto kComponents = std::to_array<Component>({
    {"afterhours", "afterhours", "MIT", "2024-2026 Gabe Ochoa",
     "The entity-component system and the immediate-mode UI Hanabi draws with.",
     Carried::Compiled, "afterhours.txt", "vendor/afterhours/LICENSE",
     "Copyright (c) 2024-2026 Gabe Ochoa"},
    {"sokol", "Sokol", "zlib/libpng", "2018 Andre Weissflog",
     "The Metal window and graphics layer: app, gfx, gl, glue, log, time and fontstash headers.",
     Carried::Compiled, "sokol.txt",
     "vendor/afterhours/vendor/sokol/sokol_gfx.h",
     "Copyright (c) 2018 Andre Weissflog"},
    {"fontstash", "Fontstash", "zlib/libpng", "2009-2013 Mikko Mononen",
     "Glyph atlases and text measurement, in the altered copy afterhours marks as its own.",
     Carried::Compiled, "fontstash.txt",
     "vendor/afterhours/vendor/fontstash/fontstash.h",
     "Copyright (c) 2009-2013 Mikko Mononen"},
    {"stb", "stb", "MIT or public domain", "2017 Sean Barrett",
     "stb_truetype reads the fonts, stb_image decodes pictures, stb_image_write writes captures.",
     Carried::Compiled, "stb.txt", "vendor/afterhours/vendor/stb/stb_image.h",
     "ALTERNATIVE A - MIT License"},
    {"platform_folders", "PlatformFolders", "MIT", "2015 Poul Sander",
     "Finds the Mac's application and cache folders.",
     Carried::Compiled, "platform-folders.txt",
     "vendor/afterhours/vendor/sago/platform_folders.h",
     "Copyright (c) 2015 Poul Sander"},
    {"fmt", "{fmt}", "MIT, with a linking exception",
     "2012-present Victor Zverovich and {fmt} contributors",
     "Text formatting inside the UI library.",
     Carried::Compiled, "fmt.txt", "vendor/fmt/format.h",
     "Optional exception to the license"},
    {"magic_enum", "magic_enum", "MIT", "2019-2022 Daniil Goncharov",
     "Enum names at compile time. Two vendored copies compile in, Hanabi's and afterhours'.",
     Carried::Compiled, "magic-enum.txt", "vendor/magic_enum/magic_enum.hpp",
     "SPDX-License-Identifier: MIT"},
    {"nlohmann_json", "JSON for Modern C++", "MIT",
     "2013-2022 Niels Lohmann", "Every JSON file and wire document Hanabi parses.",
     Carried::Compiled, "nlohmann-json.txt", "vendor/nlohmann/json.hpp",
     "SPDX-FileCopyrightText: 2013-2022 Niels Lohmann"},
    {"cpp_httplib", "cpp-httplib", "MIT", "2026 Yuji Hirose",
     "The HTTP client the backend connections run over.",
     Carried::Compiled, "cpp-httplib.txt", "vendor/httplib.h",
     "Copyright (c) 2026 Yuji Hirose"},
    {"argh", "argh", "BSD 3-Clause", "2016 Adi Shavit",
     "Command-line parsing. The vendored header carries no notice, so the notice here is the upstream license.",
     Carried::Compiled, "argh.txt", "vendor/argh.h", "namespace argh"},
    {"openssl", "OpenSSL", "Apache 2.0", "The OpenSSL Project",
     "TLS for backend connections, in a build made with it. Packaging ships libssl and libcrypto with the license from that installation.",
     Carried::TlsOnly, "openssl-notice.txt", "scripts/package_macos_app.sh",
     "licenses/OpenSSL.txt"},
    {"roboto", "Roboto", "Apache 2.0", "Google",
     "The default interface font, bundled as Roboto-Regular.ttf.",
     Carried::InBundle, "roboto.txt", "resources/fonts/LICENSES.md",
     "Roboto-Regular.ttf", "fonts/Roboto-Regular.ttf"},
    {"jetbrains_mono", "JetBrains Mono", "SIL Open Font 1.1",
     "2020 The JetBrains Mono Project Authors",
     "The monospace face for code, bundled as JetBrainsMono-Regular.ttf.",
     Carried::InBundle, "jetbrains-mono.txt", "resources/fonts/LICENSES.md",
     "JetBrainsMono-Regular.ttf", "fonts/JetBrainsMono-Regular.ttf"},
    {"atkinson_hyperlegible", "Atkinson Hyperlegible", "SIL Open Font 1.1",
     "2020 Braille Institute of America, Inc",
     "A highly legible face for low-vision readers, bundled as AtkinsonHyperlegible-Regular.ttf.",
     Carried::InBundle, "atkinson-hyperlegible.txt",
     "resources/fonts/LICENSES.md", "AtkinsonHyperlegible-Regular.ttf",
     "fonts/AtkinsonHyperlegible-Regular.ttf"},
    {"lucide", "Lucide and Feather icons", "ISC and MIT",
     "2026 Lucide Icons and Contributors; 2013-present Cole Bemis",
     "The chrome icon atlas. Icons derived from Feather keep Feather's MIT notice beside Lucide's ISC one.",
     Carried::InBundle, "lucide.txt", "resources/icons/LICENSE",
     "ISC License", "icons/icons.png"},
    {"macos", "macOS frameworks and Python", "Comes with the system", "",
     "Cocoa, Metal, WebKit and the rest link from macOS, and the bundled service helper runs on the system Python's standard library. Hanabi ships none of it, so there's no notice to carry.",
     Carried::FromMacos, "", "build.zig", "const frameworks"},
});

inline constexpr const char* section(Carried c) {
    switch (c) {
        case Carried::Compiled:
        case Carried::TlsOnly: return "In the app";
        case Carried::InBundle: return "Bundled with the app";
        case Carried::FromMacos: return "Not bundled";
    }
    return "In the app";
}

inline const Component* find(std::string_view id) {
    for (const Component& c : kComponents)
        if (id == c.id) return &c;
    return nullptr;
}

// How many notices this build owes: everything it carries, with OpenSSL
// counted only where TLS was compiled in. The About row says this
// number, so it's derived here rather than typed anywhere.
inline constexpr int carried_count(bool tls) {
    int n = 0;
    for (const Component& c : kComponents)
        if (c.carried == Carried::Compiled || c.carried == Carried::InBundle ||
            (tls && c.carried == Carried::TlsOnly))
            ++n;
    return n;
}

inline constexpr bool tls_compiled() {
#if defined(HANABI_ENABLE_TLS)
    return true;
#else
    return false;
#endif
}

}  // namespace hanabi::licenses
