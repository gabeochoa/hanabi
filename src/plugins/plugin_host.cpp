#include "plugin_host.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <utility>

#include "../api/http_client.h"
#include "../settings.h"

namespace hanabi::plugins {
namespace {

using json = nlohmann::json;

std::int64_t& last_stamp() {
    static std::int64_t value = 0;
    return value;
}
// Wall-clock milliseconds, never twice the same and never backwards within a
// run. Sync orders records by this number, so two changes in one millisecond
// still have an order and a clock set back can't make the newest change lose.
std::int64_t now_ms() {
    const std::int64_t wall = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();
    last_stamp() = std::max({wall, last_stamp() + 1, std::int64_t{1}});
    return last_stamp();
}

void persist_installs(State& s) {
    s.installs_raw = st::encode_installs(s.installs);
    Settings::get().set_plugin_installs_json(s.installs_raw);
    ++s.revision;
}
void persist_storage(State& s) {
    json out = json::object();
    for (const auto& [key, values] : s.storage)
        if (!values.empty()) out[key] = values;
    s.storage_raw = out.empty() ? std::string() : out.dump();
    Settings::get().set_plugin_storage_json(s.storage_raw);
}

std::string split_key(const std::string& key, std::string* plugin_id = nullptr) {
    const std::size_t at = key.rfind('\n');
    if (plugin_id != nullptr)
        *plugin_id = at == std::string::npos ? std::string() : key.substr(at + 1);
    return at == std::string::npos ? key : key.substr(0, at);
}

// One placement holds one plugin. A local toggle makes that true directly; a
// sync can bring in a second claim, and then the newest record keeps the
// placement while the losers are recorded as changed, so the resolution
// syncs rather than being re-argued on every launch.
bool resolve_conflicts(std::vector<st::Install>& installs) {
    bool changed = false;
    for (st::Placement p : st::kPlacements) {
        st::Install* winner = nullptr;
        for (st::Install& i : installs) {
            if (!i.shows(p)) continue;
            if (winner == nullptr || i.updated_at_ms > winner->updated_at_ms) winner = &i;
        }
        if (winner == nullptr) continue;
        for (st::Install& i : installs) {
            if (&i == winner || !i.shows(p)) continue;
            std::erase(i.placements, p);
            i.updated_at_ms = now_ms();
            changed = true;
        }
    }
    return changed;
}

void rebuild_stores(State& s) {
    std::vector<ConfiguredStore> wanted;
    const auto add = [&](ConfiguredStore store) {
        if (std::none_of(wanted.begin(), wanted.end(),
                         [&](const ConfiguredStore& held) { return held.url == store.url; }))
            wanted.push_back(std::move(store));
    };
    // The file first, then this launch's environment, then Settings: the
    // first two may carry a token, and a token shouldn't be lost because the
    // same URL was also typed into a field.
    for (const api::StoreEndpoint& f : s.file_stores) add({f.url, f.token, Source::File});
    if (const char* env = std::getenv("HANABI_STORE_URLS"); env != nullptr && *env != '\0') {
        const char* token = std::getenv("HANABI_STORE_TOKEN");
        std::string rest = env;
        while (!rest.empty()) {
            const std::size_t at = rest.find_first_of(", \t\n");
            const std::string piece = rest.substr(0, at);
            rest = at == std::string::npos ? std::string() : rest.substr(at + 1);
            if (const auto url = st::canonical_store_url(piece))
                add({*url, token != nullptr ? token : "", Source::Environment});
        }
    }
    for (const std::string& raw : s.settings_urls)
        if (const auto url = st::canonical_store_url(raw)) add({*url, {}, Source::Settings});

    std::vector<StoreState> next;
    for (ConfiguredStore& config : wanted) {
        const auto held = std::find_if(s.stores.begin(), s.stores.end(),
                                       [&](const StoreState& x) { return x.config.url == config.url; });
        if (held != s.stores.end()) {
            held->config = config;
            next.push_back(std::move(*held));
        } else {
            StoreState fresh;
            fresh.config = std::move(config);
            next.push_back(std::move(fresh));
        }
    }
    s.stores = std::move(next);
}

// ---- talking to a store, on a worker ---------------------------------------

struct Answer {
    std::optional<json> body;
    std::string error;
};

Answer request(const ConfiguredStore& store, const std::string& method, const std::string& path,
               const std::string& body = {}) {
    const api::HttpAnswer answer = api::http_request(method, store.url, path, store.token, body);
    if (!answer.ok) {
        // A store's own sentence beats "http status 401" when it sent one.
        const json j = json::parse(answer.body, nullptr, false);
        if (j.is_object() && j.contains("error") && j["error"].is_object() &&
            j["error"].contains("message") && j["error"]["message"].is_string()) {
            std::string message = j["error"]["message"].get<std::string>();
            if (message.size() > 300) message.resize(300);
            if (!message.empty()) return {std::nullopt, message};
        }
        return {std::nullopt, answer.status == 404 ? "that address doesn't speak the store API"
                                                   : answer.error};
    }
    json j = json::parse(answer.body, nullptr, false);
    if (j.is_discarded()) return {std::nullopt, "the store didn't answer with JSON"};
    return {std::move(j), {}};
}

std::optional<st::Manifest> fetch_detail(const ConfiguredStore& store, const std::string& id,
                                         std::string* error) {
    Answer answer = request(store, "GET", "/api/v1/plugins/" + st::segment(id));
    if (!answer.body) {
        *error = answer.error;
        return std::nullopt;
    }
    auto manifest = st::parse_manifest(*answer.body, store.url);
    if (!manifest || manifest->id != id) {
        *error = "the store's detail for this plugin couldn't be read";
        return std::nullopt;
    }
    return manifest;
}

// A whole refresh: every store's document and catalog, then its install sync.
// A store that fails keeps whatever it last answered -- going offline
// shouldn't empty a catalog somebody was reading, and installed plugins
// mount from their snapshots either way.
State::RefreshAnswer refresh_all(std::vector<StoreState> stores,
                                 std::vector<st::Install> installs) {
    for (StoreState& store : stores) {
        Answer document = request(store.config, "GET", "/api/v1/store");
        if (!document.body) {
            store.error = document.error;
            continue;
        }
        const auto info = st::parse_store(*document.body, store.config.url);
        if (!info) {
            store.error = "that address doesn't speak version 1 of the store API";
            continue;
        }
        store.info = *info;
        Answer catalog = request(store.config, "GET",
                                 "/api/v1/plugins?limit=" + std::to_string(st::kMaxPlugins));
        if (!catalog.body) {
            store.error = catalog.error;
            continue;
        }
        const auto parsed = st::parse_catalog(*catalog.body, store.config.url);
        if (!parsed) {
            store.error = "the store's catalog couldn't be read";
            continue;
        }
        store.catalog = parsed->plugins;
        store.rejected = parsed->rejected;
        store.truncated = parsed->truncated;
        store.loaded = true;
        store.error.clear();
        store.sync_error.clear();
        if (!info->install_sync) continue;

        Answer remote = request(store.config, "GET", "/api/v1/installs");
        if (!remote.body) {
            store.sync_error = remote.error;
            continue;
        }
        const auto records = st::parse_installs(*remote.body);
        if (!records) {
            store.sync_error = "the store's install records couldn't be read";
            continue;
        }
        const st::Merge merge = st::merge_installs(installs, store.config.url, *records);
        for (const st::SyncRecord& record : merge.apply) {
            const std::string key = key_of(store.config.url, record.plugin_id);
            const auto held = std::find_if(installs.begin(), installs.end(),
                                           [&](const st::Install& i) { return i.key() == key; });
            st::Install next;
            if (held != installs.end()) next = *held;
            next.store_url = store.config.url;
            next.store_name = info->name;
            if (!record.deleted &&
                (held == installs.end() || next.manifest.version != record.version)) {
                // A synced install this Mac hasn't seen needs its manifest
                // from the store that owns it. If that read fails the record
                // isn't adopted half-way; the next sync tries again.
                std::string error;
                const auto manifest = fetch_detail(store.config, record.plugin_id, &error);
                if (!manifest) {
                    store.sync_error = error;
                    continue;
                }
                next.manifest = *manifest;
            }
            if (next.manifest.id.empty()) continue;  // a tombstone for something never held
            next.placements.clear();
            for (st::Placement p : record.placements)
                if (next.manifest.offers(p)) next.placements.push_back(p);
            next.consented_permissions = record.consented_permissions;
            next.updated_at_ms = record.updated_at_ms;
            next.deleted = record.deleted;
            if (held == installs.end()) installs.push_back(std::move(next));
            else *held = std::move(next);
        }
        for (const st::SyncRecord& record : merge.push) {
            Answer pushed = request(store.config, "PUT",
                                    "/api/v1/installs/" + st::segment(record.plugin_id),
                                    st::sync_record_json(record).dump());
            if (!pushed.body) store.sync_error = pushed.error;
        }
        if (store.sync_error.empty()) store.synced_at_ms = now_ms();
    }
    return {std::move(stores), std::move(installs)};
}

}  // namespace

State& state() {
    static State held;
    return held;
}

std::string key_of(const std::string& store_url, const std::string& plugin_id) {
    return store_url + "\n" + plugin_id;
}

void ensure_loaded(const std::vector<api::StoreEndpoint>& file_stores) {
    State& s = state();
    const bool file_changed = file_stores.size() != s.file_stores.size() ||
                              !std::equal(file_stores.begin(), file_stores.end(),
                                          s.file_stores.begin(), [](const api::StoreEndpoint& a,
                                                                    const api::StoreEndpoint& b) {
                                              return a.url == b.url && a.token == b.token;
                                          });
    if (file_changed) s.file_stores = file_stores;
    const std::vector<std::string>& urls = Settings::get().get_store_urls();
    if (!s.loaded || file_changed || urls != s.settings_urls) {
        s.settings_urls = urls;
        rebuild_stores(s);
    }
    if (const std::string& raw = Settings::get().get_plugin_installs_json();
        !s.loaded || raw != s.installs_raw) {
        s.installs_raw = raw;
        s.installs = st::decode_installs(raw);
        for (const st::Install& i : s.installs)
            last_stamp() = std::max(last_stamp(), i.updated_at_ms);
        ++s.revision;
    }
    if (const std::string& raw = Settings::get().get_plugin_storage_json();
        !s.loaded || raw != s.storage_raw) {
        s.storage_raw = raw;
        s.storage.clear();
        const json j = json::parse(raw, nullptr, false);
        if (j.is_object())
            for (const auto& [key, values] : j.items()) {
                if (!values.is_object() || s.storage.size() >= st::kMaxInstalls) continue;
                for (const auto& [name, value] : values.items())
                    if (value.is_string() && name.size() <= 256 &&
                        value.get<std::string>().size() <= (64u << 10) &&
                        s.storage[key].size() < 256)
                        s.storage[key][name] = value.get<std::string>();
            }
    }
    s.loaded = true;
}

bool pending() { return state().busy(); }
bool ready() {
    State& s = state();
    const auto done = [](auto& job) {
        return job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    };
    return done(s.refresh_job) || done(s.detail_job);
}

void request_refresh() { state().refresh_wanted = true; }

void drive(bool may_start) {
    State& s = state();
    if (!s.loaded) return;
    if (s.refresh_job.valid() &&
        s.refresh_job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        State::RefreshAnswer answer = s.refresh_job.get();
        // The reader may have toggled or uninstalled something while the job
        // was out. Its copies are older than those changes, so installs fold
        // by the same timestamp rule a sync uses rather than being replaced.
        for (StoreState& fresh : answer.stores)
            for (StoreState& held : s.stores)
                if (held.config.url == fresh.config.url) held = std::move(fresh);
        for (st::Install& fresh : answer.installs) {
            st::Install* held = install_of(fresh.key());
            if (held == nullptr) s.installs.push_back(std::move(fresh));
            else if (fresh.updated_at_ms > held->updated_at_ms ||
                     (fresh.updated_at_ms == held->updated_at_ms && fresh.deleted &&
                      !held->deleted))
                *held = std::move(fresh);
            else if (held->updated_at_ms > fresh.updated_at_ms)
                s.refresh_wanted = true;  // a change made mid-flight still has to sync
        }
        // Details belong to the catalog they were read beside.
        s.details.clear();
        s.detail_errors.clear();
        if (resolve_conflicts(s.installs)) s.refresh_wanted = true;
        persist_installs(s);
        s.ever_refreshed = true;
    }
    if (s.detail_job.valid() &&
        s.detail_job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        State::DetailAnswer answer = s.detail_job.get();
        if (answer.manifest) s.details[answer.key] = *answer.manifest;
        else s.detail_errors[answer.key] = answer.error;
    }
    if (!may_start || s.busy()) return;
    if ((s.refresh_wanted || (!s.ever_refreshed && !s.stores.empty())) && !s.stores.empty()) {
        s.refresh_wanted = false;
        s.refresh_job = std::async(std::launch::async, refresh_all, s.stores, s.installs);
        return;
    }
    if (!s.detail_wanted.empty()) {
        const std::string key = std::exchange(s.detail_wanted, {});
        std::string id;
        const std::string url = split_key(key, &id);
        const StoreState* store = store_of(url);
        if (store == nullptr) return;
        const ConfiguredStore config = store->config;
        s.detail_job = std::async(std::launch::async, [config, id, key] {
            std::string error;
            State::DetailAnswer answer;
            answer.key = key;
            answer.manifest = fetch_detail(config, id, &error);
            answer.error = error;
            return answer;
        });
    }
}

const StoreState* store_of(const std::string& url) {
    for (const StoreState& s : state().stores)
        if (s.config.url == url) return &s;
    return nullptr;
}
st::Install* install_of(const std::string& key) {
    for (st::Install& i : state().installs)
        if (i.key() == key) return &i;
    return nullptr;
}
const st::Manifest* catalog_plugin(const std::string& key, std::string* store_url) {
    std::string id;
    const std::string url = split_key(key, &id);
    if (store_url != nullptr) *store_url = url;
    const StoreState* store = store_of(url);
    if (store == nullptr) return nullptr;
    for (const st::Manifest& m : store->catalog)
        if (m.id == id) return &m;
    return nullptr;
}
const st::Manifest* manifest_of(const std::string& key) {
    State& s = state();
    if (const auto held = s.details.find(key); held != s.details.end()) return &held->second;
    if (const st::Manifest* row = catalog_plugin(key)) return row;
    if (st::Install* i = install_of(key); i != nullptr && !i->deleted) return &i->manifest;
    return nullptr;
}
const st::Install* active(st::Placement placement) {
    const st::Install* winner = nullptr;
    for (const st::Install& i : state().installs)
        if (i.shows(placement) &&
            (winner == nullptr || i.updated_at_ms > winner->updated_at_ms))
            winner = &i;
    return winner;
}

std::string add_store(const std::string& raw_url) {
    State& s = state();
    const auto url = st::canonical_store_url(raw_url);
    if (!url)
        return "That isn't a store address Hanabi can use. It takes an https:// base URL, "
               "or http:// on this Mac, with no query or credentials in it.";
    if (store_of(*url) != nullptr) return "That store is already here.";
    if (s.stores.size() >= 32) return "Hanabi keeps at most 32 stores.";
    s.settings_urls.push_back(*url);
    Settings::get().set_store_urls(s.settings_urls);
    rebuild_stores(s);
    s.refresh_wanted = true;
    s.ever_refreshed = true;  // the refresh above is the one that matters now
    return {};
}

void remove_store(const std::string& url) {
    State& s = state();
    // Only a store added here can go from here. Installed plugins keep their
    // snapshots and placements: removing an address isn't uninstalling code
    // somebody chose, it just stops browsing and syncing there.
    std::erase(s.settings_urls, url);
    Settings::get().set_store_urls(s.settings_urls);
    rebuild_stores(s);
    if (split_key(s.selected) == url) back_to_browse();
}

void open_detail(const std::string& key) {
    State& s = state();
    s.selected = key;
    s.view = View::Detail;
    s.notice.clear();
    s.error.clear();
    if (s.details.count(key) == 0 && store_of(split_key(key)) != nullptr) {
        s.detail_errors.erase(key);
        s.detail_wanted = key;
    }
}

void open_consent(const std::string& key) {
    State& s = state();
    const st::Manifest* manifest = manifest_of(key);
    if (manifest == nullptr) return;
    s.selected = key;
    s.view = View::Consent;
    s.notice.clear();
    s.error.clear();
    if (st::Install* held = install_of(key); held != nullptr && !held->deleted) {
        s.consent_placements.clear();
        for (st::Placement p : held->placements)
            if (manifest->offers(p)) s.consent_placements.push_back(p);
    } else {
        // One quiet default. A plugin that offers every placement shouldn't
        // arrive in all three because somebody pressed Install.
        s.consent_placements = {manifest->offers(st::Placement::Panel) ? st::Placement::Panel
                                                                        : manifest->placements.front()};
    }
}

void back_to_browse() {
    State& s = state();
    s.view = View::Browse;
    s.selected.clear();
}

void consent_install(const std::string& key) {
    State& s = state();
    const st::Manifest* known = manifest_of(key);
    if (known == nullptr) return;
    const st::Manifest manifest = *known;
    const std::string url = split_key(key);
    const StoreState* store = store_of(url);
    st::Install* held = install_of(key);
    if (held == nullptr) {
        s.installs.push_back({});
        held = &s.installs.back();
    }
    held->store_url = url;
    held->store_name = store != nullptr ? store->name() : url;
    held->manifest = manifest;
    held->placements = s.consent_placements;
    std::sort(held->placements.begin(), held->placements.end(),
              [](st::Placement a, st::Placement b) {
                  return static_cast<int>(a) < static_cast<int>(b);
              });
    held->consented_permissions = manifest.permissions;
    held->updated_at_ms = now_ms();
    held->deleted = false;
    for (st::Placement p : held->placements)
        for (st::Install& other : s.installs)
            if (&other != held && other.shows(p)) {
                std::erase(other.placements, p);
                other.updated_at_ms = now_ms();
            }
    persist_installs(s);
    s.refresh_wanted = store != nullptr && store->info && store->info->install_sync;
    s.view = View::Detail;
    s.notice = manifest.name + " is installed.";
}

void set_placement(const std::string& key, st::Placement placement, bool on) {
    State& s = state();
    st::Install* held = install_of(key);
    if (held == nullptr || held->deleted || !held->manifest.offers(placement)) return;
    if (on) {
        for (st::Install& other : s.installs)
            if (&other != held && other.shows(placement)) {
                std::erase(other.placements, placement);
                other.updated_at_ms = now_ms();
            }
        if (std::find(held->placements.begin(), held->placements.end(), placement) ==
            held->placements.end())
            held->placements.push_back(placement);
        std::sort(held->placements.begin(), held->placements.end(),
                  [](st::Placement a, st::Placement b) {
                      return static_cast<int>(a) < static_cast<int>(b);
                  });
    } else {
        std::erase(held->placements, placement);
    }
    held->updated_at_ms = now_ms();
    persist_installs(s);
    const StoreState* store = store_of(held->store_url);
    s.refresh_wanted = store != nullptr && store->info && store->info->install_sync;
}

void uninstall(const std::string& key) {
    State& s = state();
    st::Install* held = install_of(key);
    if (held == nullptr) return;
    const std::string name = held->manifest.name;
    held->deleted = true;
    held->placements.clear();
    held->updated_at_ms = now_ms();
    // Its notes go with it. Keeping a removed plugin's storage around would
    // be data nobody can see or clear from anywhere.
    s.storage.erase(key);
    persist_storage(s);
    persist_installs(s);
    const StoreState* store = store_of(held->store_url);
    s.refresh_wanted = store != nullptr && store->info && store->info->install_sync;
    s.notice = name + " is removed, and its stored notes with it.";
}

std::optional<std::string> storage_get(const std::string& key, const std::string& name) {
    const auto plugin = state().storage.find(key);
    if (plugin == state().storage.end()) return std::nullopt;
    const auto value = plugin->second.find(name);
    return value == plugin->second.end() ? std::nullopt : std::optional<std::string>(value->second);
}
std::string storage_set(const std::string& key, const std::string& name,
                        const std::string& value) {
    if (name.empty() || name.size() > 256) return "a storage key is 1 to 256 characters";
    if (value.size() > (64u << 10)) return "a stored value is at most 64 KB";
    State& s = state();
    auto& values = s.storage[key];
    if (values.count(name) == 0 && values.size() >= 256)
        return "this plugin already keeps 256 values";
    std::size_t total = value.size() + name.size();
    for (const auto& [held, text] : values)
        if (held != name) total += held.size() + text.size();
    if (total > (1u << 20)) return "this plugin's storage is full at 1 MB";
    values[name] = value;
    persist_storage(s);
    return {};
}
void storage_remove(const std::string& key, const std::string& name) {
    State& s = state();
    if (const auto plugin = s.storage.find(key); plugin != s.storage.end()) {
        plugin->second.erase(name);
        if (plugin->second.empty()) s.storage.erase(plugin);
        persist_storage(s);
    }
}
std::vector<std::string> storage_keys(const std::string& key) {
    std::vector<std::string> out;
    const auto plugin = state().storage.find(key);
    if (plugin != state().storage.end())
        for (const auto& [name, value] : plugin->second) {
            (void)value;
            out.push_back(name);
        }
    return out;
}

}  // namespace hanabi::plugins
