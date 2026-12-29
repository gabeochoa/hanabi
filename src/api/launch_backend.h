#pragma once

// Which backend one launch starts on, decided once for both the window
// and the command line.
//
// This used to live inside the app's setup, and that was fine right up
// until the command line needed a client of its own. A second copy of
// the choice would let the terminal and the window disagree about
// where a thread lives -- a remembered endpoint honoured in one and
// not the other, say -- and that disagreement wouldn't announce
// itself. It would just show a person two different thread lists.
//
// The caller supplies the settings document (Butterfly's when one is
// in use, the local file otherwise) and the endpoint Settings
// remembered, because reading those is the caller's startup to do.
// Everything after that -- the stored token, the environment endpoint,
// the one-launch overrides, the refusal a malformed file earns -- is
// decided here, in the order it always was.

#include <memory>
#include <string>

#include "backend_endpoints.h"
#include "client.h"

namespace api {

struct LaunchBackend {
    Config config;
    BackendSettings settings;
    std::unique_ptr<Client> client;
    std::string error;
    std::string endpoint_id;
    std::string web_base_url;
    // The settings document described a backend of its own, read
    // before the environment endpoint joined the list. The window's
    // sign-in gate still asks, because only the environment's own
    // HTTP launch signs in that way.
    bool endpoint_file = false;
};

// `touch_cache` names the disk cache's namespace for the choice, which
// the window wants and a one-shot command doesn't: the command reads
// no cache, and pointing the cache somewhere on its way through would
// be a side effect nobody asked a list command for.
LaunchBackend launch_backend(BackendSettings settings,
                             const std::string& remembered,
                             bool touch_cache);

}  // namespace api
