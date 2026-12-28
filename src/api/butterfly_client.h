#pragma once

// The client's one connection to Butterfly, the separate process that
// owns service configuration and service traffic.
//
// Butterfly answers its discovery document in exactly the shape
// .settings.json already has, so this file doesn't grow a second parser
// or a second vocabulary for endpoints and providers. It fetches the
// document, lifts Butterfly's own metadata out of it, and hands the
// rest to parse_backend_settings. The appearance and the layout file
// ride through that parser too, which is why main.cpp asks here at the
// backend_settings_once() seam rather than anywhere later.
//
// Without HANABI_BUTTERFLY_URL, and without a bundled helper beside the
// executable, nothing in here runs at all. That isn't a fallback path
// with its own behaviour to keep honest; it's the program exactly as it
// was, new code not reached. What is a deliberate behaviour is the
// other side: a Butterfly somebody named that doesn't answer produces
// an unavailable backend with a plain error, never sample data dressed
// as the services they asked for.

#include <optional>
#include <string>
#include <vector>

#include "backend_endpoints.h"

namespace api::butterfly {

// One service as Butterfly describes it, for Settings. The client never
// sees a key, so nothing here can hold one.
struct ServiceInfo {
    std::string id, name, kind, source, detail;
    bool ok = false;
};

// One machine Butterfly knows, this one first. There is no address in
// here and no token: the probe runs where those live, and what crosses
// is the answer -- a state specific enough to act on, the trace id the
// other machine can also name, and how long the attempt took.
struct MachineInfo {
    std::string id, name, reported_name, icon, kind, platform;
    std::string state, phase, detail, trace_id;
    bool this_machine = false;
    bool ok = false;
    int version = -1;      // -1: it never said
    int latency_ms = 0;
    int services = 0;
    long long checked_at = 0;
};

// An attempt another machine named, as this Butterfly remembers it.
struct TraceInfo {
    std::string trace_id, method, path;
    long long at = 0;
};

struct State {
    bool connected = false;
    std::string url, name, providers_dir, error;
    std::vector<ServiceInfo> services;
    std::vector<MachineInfo> machines;
    std::vector<TraceInfo> traces;
    int version = -1;          // Butterfly's own, -1 from an older one
    long long pid = 0;
    long long uptime_seconds = 0;
};

// Empty and disconnected when Butterfly isn't in use. When somebody
// named one that didn't answer, the url and the error still stand, so
// Settings can say what happened and offer the reload that may fix it.
const State& state();

// One discovery fetch against a named Butterfly. A document the
// settings parser refuses still comes back, error and all, because the
// look and the layout inside it survive a refused endpoint the same way
// they do in a local file; only a fetch that never produced a document
// answers nothing.
std::optional<BackendSettings> fetch_settings(const std::string& url,
                                              std::string* error);

// POST helpers for onboarding; url taken from state(). Body/response are
// JSON text so the sheet needs no new types. Return false + plain error
// on any failure. None of them writes state(), so a probe may run off
// the UI thread while Settings is reading the service list.
bool test_provider(const std::string& provider_json, std::string* detail);
bool save_provider(const std::string& provider_json, std::string* error);
bool reload(std::string* error);
// Ask one machine again, past Butterfly's brief cache ("" asks them all),
// or save a machine's name, icon or place in the catalog. The JSON is
// Butterfly's own shape; the caller refetches discovery afterwards, so
// Settings draws what Butterfly now says rather than what it hoped.
bool diagnose(const std::string& id, std::string* error);
bool save_machine(const std::string& machine_json, std::string* error);
// Refetch discovery and hand back fresh settings for a client rebuild.
// This one does publish state(), so it runs where the rebuild runs, on
// the frame that consumes it.
std::optional<BackendSettings> refetch(std::string* error);

// What a launch starts on. Nothing means Butterfly isn't in use and the
// caller reads the local file exactly as before. A named Butterfly
// always answers settings, even when it didn't answer the fetch: those
// settings carry the error, and the ordinary selection in main.cpp turns
// them into the unavailable client. The bundled helper is the soft
// case, because nobody asked for it by name -- a bundle whose helper
// won't start opens the way the bundle always did.
std::optional<BackendSettings> launch_settings();

// The discovery document to settings, without a socket anywhere near
// it, so the unit test can hold the stripping rules to account. It
// publishes the service list into state() on success.
std::optional<BackendSettings> parse_discovery(const std::string& text,
                                               const std::string& url,
                                               std::string* error);

}  // namespace api::butterfly
