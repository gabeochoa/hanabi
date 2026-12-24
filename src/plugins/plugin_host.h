#pragma once

// The plugin host's state: configured stores, what they last answered, what
// this Mac installed, and each plugin's private storage.
//
// One owner, because four surfaces read it and none of them may disagree --
// the layout carves room for a placement, Settings browses and toggles, the
// native host mounts a web view in the room the layout carved, and the frame
// loop wants to know whether a fetch is worth waking for. Everything here
// runs on the frame thread except the one job at a time that talks to stores,
// which works on copies and hands whole answers back.
//
// Nothing is configured by default. With no store named this file costs a
// string comparison a frame, no socket opens, and no web view exists.

#include <cstdint>
#include <future>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "../api/backend_endpoints.h"
#include "../api/store_wire.h"

namespace hanabi::plugins {

namespace st = api::store;

enum class Source { File, Environment, Settings };

struct ConfiguredStore {
    std::string url;
    std::string token;  // local file or environment only; never persisted by the app
    Source source = Source::Settings;
};

struct StoreState {
    ConfiguredStore config;
    std::optional<st::StoreInfo> info;
    std::vector<st::Manifest> catalog;
    bool loaded = false;
    std::string error;
    std::string sync_error;
    int rejected = 0;
    bool truncated = false;
    std::int64_t synced_at_ms = 0;

    [[nodiscard]] std::string name() const { return info ? info->name : config.url; }
};

enum class View { Browse, Detail, Consent };

struct State {
    bool loaded = false;
    std::vector<StoreState> stores;
    std::vector<st::Install> installs;  // tombstones included
    // Details by install key (store URL + plugin id). A catalog row shows
    // immediately; the long description replaces it when it lands.
    std::map<std::string, st::Manifest> details;
    std::map<std::string, std::string> detail_errors;
    std::map<std::string, std::map<std::string, std::string>> storage;

    // Settings' own place in the store. It lives here rather than in the sheet
    // because the sheet is rebuilt every frame and a half-read detail page
    // shouldn't reset when a fetch lands.
    View view = View::Browse;
    std::string query;
    std::string new_store_url;
    std::string selected;                       // an install key, installed or not
    std::vector<st::Placement> consent_placements;
    std::string notice;
    std::string error;

    std::uint64_t revision = 0;  // installs or placements moved
    bool refresh_wanted = false;
    bool ever_refreshed = false;

    // The raw documents this state was built from, so a settings reload is
    // noticed and an ordinary frame is only a comparison.
    std::string installs_raw;
    std::string storage_raw;
    std::vector<std::string> settings_urls;
    std::vector<api::StoreEndpoint> file_stores;

    struct RefreshAnswer {
        std::vector<StoreState> stores;
        std::vector<st::Install> installs;
    };
    struct DetailAnswer {
        std::string key;
        std::optional<st::Manifest> manifest;
        std::string error;
    };
    std::future<RefreshAnswer> refresh_job;
    std::future<DetailAnswer> detail_job;
    std::string detail_wanted;

    [[nodiscard]] bool busy() const { return refresh_job.valid() || detail_job.valid(); }
};

State& state();

// Local state only: settings, the environment, and the file's stores. Safe in
// the layout system and in a headless capture, because it opens no socket.
void ensure_loaded(const std::vector<api::StoreEndpoint>& file_stores);
// Poll the job in flight and start the next one somebody asked for. Starting
// is the caller's choice, so a headless frame that merely draws a layout
// doesn't reach the network.
void drive(bool may_start);
void request_refresh();
[[nodiscard]] bool pending();
[[nodiscard]] bool ready();

std::string key_of(const std::string& store_url, const std::string& plugin_id);
const StoreState* store_of(const std::string& url);
st::Install* install_of(const std::string& key);
const st::Manifest* catalog_plugin(const std::string& key, std::string* store_url = nullptr);
// The best manifest known for a key: a fetched detail, else the catalog row,
// else what an install snapshot kept.
const st::Manifest* manifest_of(const std::string& key);
// The plugin a placement holds. One plugin per placement, newest record
// winning a conflict a sync brought in.
const st::Install* active(st::Placement placement);

std::string add_store(const std::string& raw_url);  // "" or why not
void remove_store(const std::string& url);
void open_detail(const std::string& key);
void open_consent(const std::string& key);
void back_to_browse();
// Install or update to a manifest the reader just consented to, in the
// placements they chose on that page.
void consent_install(const std::string& key);
void set_placement(const std::string& key, st::Placement placement, bool on);
void uninstall(const std::string& key);

// A plugin's private storage, capped here so the bridge can't grow the
// settings file without bound. Values are strings; a plugin that wants
// structure stores JSON, the way web storage already taught it to.
std::optional<std::string> storage_get(const std::string& key, const std::string& name);
std::string storage_set(const std::string& key, const std::string& name,
                        const std::string& value);  // "" or why not
void storage_remove(const std::string& key, const std::string& name);
std::vector<std::string> storage_keys(const std::string& key);

}  // namespace hanabi::plugins
