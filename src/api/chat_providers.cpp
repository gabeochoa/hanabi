#include "chat_providers.h"

#include <branding.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

#include "../../vendor/nlohmann/json.hpp"
#include "http_client.h"

namespace api {
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace chat_provider {
namespace {

// Cut a string to `most` bytes without splitting a UTF-8 sequence.
std::string clipped(std::string s, std::size_t most) {
    if (s.size() <= most) return s;
    s.resize(most);
    while (!s.empty() &&
           (static_cast<unsigned char>(s.back()) & 0xc0) == 0x80)
        s.pop_back();
    if (!s.empty() && static_cast<unsigned char>(s.back()) >= 0xc0)
        s.pop_back();
    return s;
}

std::string flattened(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    bool space = true;  // also trims the front
    for (const unsigned char c : text) {
        if (c <= ' ' || c == 0x7f) {
            space = true;
            continue;
        }
        if (space && !out.empty()) out.push_back(' ');
        space = false;
        out.push_back(static_cast<char>(c));
    }
    return out;
}

// A server's error sentence can echo the key it refused, sometimes
// whole. The sentence is worth showing; the key in it isn't, so the
// shapes keys take come out before anyone sees this.
std::string without_secrets(std::string s) {
    const auto scrub_after = [&s](const std::string& mark, bool keep_mark) {
        std::size_t at = 0;
        while ((at = s.find(mark, at)) != std::string::npos) {
            std::size_t end = at + mark.size();
            while (end < s.size() &&
                   (std::isalnum(static_cast<unsigned char>(s[end])) != 0 ||
                    s[end] == '-' || s[end] == '_' || s[end] == '.' ||
                    s[end] == '*'))
                ++end;
            if (end == at + mark.size()) {
                at = end;
                continue;
            }
            const std::size_t from = keep_mark ? at + mark.size() : at;
            s.replace(from, end - from, "[key]");
            at = from + 5;
        }
    };
    scrub_after("sk-", false);
    scrub_after("Bearer ", true);
    scrub_after("bearer ", true);
    return s;
}

std::string cleaned(const std::string& text, std::size_t most = 320) {
    return clipped(without_secrets(flattened(text)), most);
}

std::string sentence_of(const json& node) {
    if (node.is_string()) return cleaned(node.get<std::string>());
    if (!node.is_object()) return {};
    for (const char* key : {"message", "detail", "error"}) {
        if (!node.contains(key)) continue;
        const json& held = node.at(key);
        if (held.is_string() && !held.get<std::string>().empty())
            return cleaned(held.get<std::string>());
    }
    return {};
}

std::string content_text(const json& content) {
    if (content.is_string()) return content.get<std::string>();
    if (!content.is_array()) return {};
    std::string out;
    for (const json& part : content) {
        if (!part.is_object()) continue;
        // Text parts only. A picture part isn't words, and pretending
        // its address is reply text would put a URL in the transcript
        // the model never said.
        if (part.contains("text") && part.at("text").is_string() &&
            (!part.contains("type") || !part.at("type").is_string() ||
             part.at("type").get<std::string>() == "text" ||
             part.at("type").get<std::string>() == "output_text"))
            out += part.at("text").get<std::string>();
    }
    return out;
}

}  // namespace

fs::path default_store_dir() {
    if (const char* named = std::getenv("HANABI_CHAT_PROVIDER_DIR");
        named != nullptr && *named != '\0')
        return named;
    const char* home = std::getenv("HOME");
#ifdef __APPLE__
    // Beside settings.json, which is where the app's own state lives on
    // a Mac. The disk cache's directory is the wrong home: it's scoped
    // to whichever backend is live, and these chats belong to none.
    if (home != nullptr && *home != '\0')
        return fs::path(home) / "Library" / "Application Support" /
               product_branding::kStorageName / "chat-providers";
#else
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME");
        xdg != nullptr && *xdg != '\0')
        return fs::path(xdg) / product_branding::kStorageName /
               "chat-providers";
    if (home != nullptr && *home != '\0')
        return fs::path(home) / ".config" / product_branding::kStorageName /
               "chat-providers";
#endif
    return {};
}

std::string one_line(const std::string& text) {
    return clipped(flattened(text), 160);
}

std::string auto_title(const std::string& prompt) {
    std::string line;
    std::istringstream lines(prompt);
    for (std::string held; std::getline(lines, held);) {
        line = flattened(held);
        // A prompt that opens with a heading or a quote mark shouldn't
        // wear the punctuation as its name.
        while (!line.empty() &&
               (line.front() == '#' || line.front() == '>' ||
                line.front() == ' '))
            line.erase(line.begin());
        if (!line.empty()) break;
    }
    if (line.size() <= 64) return line;
    std::string cut = clipped(line, 64);
    if (const std::size_t space = cut.rfind(' ');
        space != std::string::npos && space >= 24)
        cut.resize(space);
    while (!cut.empty() && cut.back() == ' ') cut.pop_back();
    return cut + "\xe2\x80\xa6";
}

std::string error_sentence(const std::string& body) {
    const json root = json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return {};
    if (root.contains("error")) {
        if (const std::string said = sentence_of(root.at("error"));
            !said.empty())
            return said;
    }
    return sentence_of(root);
}

std::optional<std::string> json_completion_text(const std::string& body,
                                                std::string* error) {
    const json root = json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return std::nullopt;
    if (const std::string said = error_sentence(body); !said.empty() &&
        !root.contains("choices")) {
        if (error != nullptr) *error = said;
        return std::nullopt;
    }
    if (!root.contains("choices") || !root.at("choices").is_array() ||
        root.at("choices").empty())
        return std::nullopt;
    const json& choice = root.at("choices").front();
    if (!choice.is_object()) return std::nullopt;
    if (choice.contains("message") && choice.at("message").is_object() &&
        choice.at("message").contains("content"))
        return content_text(choice.at("message").at("content"));
    if (choice.contains("text") && choice.at("text").is_string())
        return choice.at("text").get<std::string>();
    return std::nullopt;
}

namespace {

// One `data:` payload as a piece, or nothing when it isn't one this
// build reads. `readable` says whether the payload parsed at all, which
// is what tells a split event from a frame worth skipping.
std::optional<StreamPiece> piece_of(const std::string& payload,
                                    bool& readable) {
    readable = false;
    if (payload == "[DONE]") {
        readable = true;
        StreamPiece piece;
        piece.done = true;
        return piece;
    }
    const json root = json::parse(payload, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return std::nullopt;
    readable = true;
    if (root.contains("error")) {
        StreamPiece piece;
        piece.error = sentence_of(root.at("error"));
        if (piece.error.empty()) piece.error = "the server ended the reply";
        return piece;
    }
    if (!root.contains("choices") || !root.at("choices").is_array() ||
        root.at("choices").empty())
        return std::nullopt;  // a usage frame, a ping in JSON clothing
    const json& choice = root.at("choices").front();
    if (!choice.is_object()) return std::nullopt;
    StreamPiece piece;
    if (choice.contains("delta") && choice.at("delta").is_object()) {
        const json& delta = choice.at("delta");
        if (delta.contains("content"))
            piece.text = content_text(delta.at("content"));
        if (piece.text.empty() && delta.contains("reasoning_content") &&
            delta.at("reasoning_content").is_string() &&
            !delta.at("reasoning_content").get<std::string>().empty())
            piece.thinking = true;
    } else if (choice.contains("message") &&
               choice.at("message").is_object() &&
               choice.at("message").contains("content")) {
        piece.text = content_text(choice.at("message").at("content"));
    } else if (choice.contains("text") && choice.at("text").is_string()) {
        piece.text = choice.at("text").get<std::string>();
    }
    if (piece.text.empty() && !piece.thinking) return std::nullopt;
    return piece;
}

}  // namespace

std::vector<StreamPiece> SseParser::feed(const char* data, std::size_t len) {
    carry_.append(data, len);
    std::vector<StreamPiece> out;
    std::size_t at = 0;
    while (true) {
        const std::size_t nl = carry_.find('\n', at);
        if (nl == std::string::npos) break;
        std::string line = carry_.substr(at, nl - at);
        at = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) {
            pending_.clear();  // an event that never parsed isn't a reply
            continue;
        }
        if (line.front() == ':') continue;  // a keepalive
        if (line.rfind("data:", 0) != 0) continue;  // event:, id:, retry:
        saw_data_ = true;
        std::string payload = line.substr(5);
        if (!payload.empty() && payload.front() == ' ') payload.erase(0, 1);
        if (!pending_.empty()) payload = pending_ + "\n" + payload;
        bool readable = false;
        auto piece = piece_of(payload, readable);
        if (!readable) {
            // Maybe one event across several data lines. It's held
            // until it parses or the blank line gives up on it, and
            // capped so a server talking nonsense can't grow it forever.
            pending_ = payload.size() > (1u << 20) ? std::string() : payload;
            continue;
        }
        pending_.clear();
        if (piece) out.push_back(std::move(*piece));
    }
    carry_.erase(0, at);
    return out;
}

std::vector<StreamPiece> SseParser::finish() {
    std::string rest = std::move(carry_);
    carry_.clear();
    if (rest.empty() && pending_.empty()) return {};
    // A last line the server didn't end still counts.
    return feed((rest + "\n").data(), rest.size() + 1);
}

}  // namespace chat_provider

namespace {

// --- The local store ------------------------------------------------------
//
// One JSON file per chat under <store>/<provider>/<chat>.json, written
// whole and atomically. A chat is a conversation somebody had, so a torn
// write isn't allowed to cost more than the turn that was arriving when
// the power went. The key is never in here, in any field, at any time:
// the store knows the provider's id and nothing about how to reach it.

struct StoredMessage {
    std::uint64_t id = 0;  // durable and numeric, the way a seq reads
    std::string role;      // "user" or "assistant"
    std::string text;
    std::int64_t created_at = 0;
    std::string local_id;  // the send that wrote a user row, for retries
    // A reply that finished, or one the reader stopped. False while a
    // turn is arriving and after a failure cut it short, which is what
    // tells a retry to ask again rather than replay a fragment.
    bool complete = true;
    // The cards that came with a reply, kept whole. Parsing them is the
    // transcript's job; losing them here was the whole bug, because a
    // bridge could import a card perfectly and the next app write of the
    // same chat would quietly erase it.
    std::string widgets_json;
};

struct StoredChat {
    std::string chat;
    std::string title;  // empty until the first prompt names it
    bool title_is_human = false;
    std::string model;
    std::int64_t created_at = 0;
    std::int64_t updated_at = 0;
    bool archived = false;
    std::uint64_t next_seq = 1;
    std::vector<StoredMessage> messages;
};

std::int64_t now_seconds() {
    return static_cast<std::int64_t>(std::time(nullptr));
}

std::string preview_of(const StoredChat& chat) {
    for (auto it = chat.messages.rbegin(); it != chat.messages.rend(); ++it)
        if (!it->text.empty()) return chat_provider::one_line(it->text);
    return {};
}

bool write_atomic(const fs::path& path, const std::string& body) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) return false;
    fs::permissions(path.parent_path(), fs::perms::owner_all,
                    fs::perm_options::replace, ec);
    static std::atomic<std::uint64_t> serial{0};
    const fs::path held =
        path.parent_path() /
        (".held-" + std::to_string(static_cast<long long>(::getpid())) +
         "-" + std::to_string(serial.fetch_add(1)));
    {
        std::ofstream out(held, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << body;
        out.flush();
        if (!out) {
            fs::remove(held, ec);
            return false;
        }
    }
    fs::permissions(held, fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, ec);
    fs::rename(held, path, ec);
    if (ec) fs::remove(held, ec);
    return !ec;
}

std::optional<std::string> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return std::nullopt;
    const std::streamoff size = in.tellg();
    if (size < 0) return std::nullopt;
    std::string body(static_cast<std::size_t>(size), '\0');
    in.seekg(0);
    if (size > 0 && !in.read(body.data(), size)) return std::nullopt;
    return body;
}

// A store file's identity, cheaply: how big it is and when it last moved.
// Writes here are atomic renames of a whole document, so a change a reader
// could see always moves at least one of the two, and stat-ing a directory
// of chats costs microseconds where parsing them costs tens of
// milliseconds. That's the whole difference between a catalog poll the app
// can afford and one it felt.
struct FileStamp {
    std::uintmax_t size = 0;
    fs::file_time_type written{};
    bool operator==(const FileStamp&) const = default;
};

// What a catalog row needs from a chat, and nothing the transcript holds.
// Keeping this rather than the parsed chat is what stops the cache from
// becoming a second copy of every conversation a person ever had.
struct RowFacts {
    StoredChat head;  // messages left empty, always
    std::string preview;
    bool last_is_finished_reply = false;
};

RowFacts facts_of(const StoredChat& chat) {
    RowFacts out;
    out.head.chat = chat.chat;
    out.head.title = chat.title;
    out.head.title_is_human = chat.title_is_human;
    out.head.model = chat.model;
    out.head.created_at = chat.created_at;
    out.head.updated_at = chat.updated_at;
    out.head.archived = chat.archived;
    out.head.next_seq = chat.next_seq;
    out.preview = preview_of(chat);
    out.last_is_finished_reply =
        !chat.messages.empty() && chat.messages.back().role == "assistant" &&
        chat.messages.back().complete;
    return out;
}

json chat_json(const StoredChat& chat, const std::string& provider) {
    json messages = json::array();
    for (const StoredMessage& m : chat.messages) {
        json row{{"id", m.id},
                 {"role", m.role},
                 {"text", m.text},
                 {"created_at", m.created_at},
                 {"local_id", m.local_id},
                 {"complete", m.complete}};
        if (!m.widgets_json.empty()) {
            const json widgets = json::parse(m.widgets_json, nullptr, false);
            if (widgets.is_array() && !widgets.empty()) row["widgets"] = widgets;
        }
        messages.push_back(std::move(row));
    }
    return {{"version", 1},
            {"provider", provider},
            {"chat", chat.chat},
            {"title", chat.title},
            {"title_is_human", chat.title_is_human},
            {"model", chat.model},
            {"created_at", chat.created_at},
            {"updated_at", chat.updated_at},
            {"archived", chat.archived},
            {"next_seq", chat.next_seq},
            {"preview", preview_of(chat)},
            {"messages", std::move(messages)}};
}

std::optional<StoredChat> chat_of(const std::string& body,
                                  const std::string& wanted) {
    const json root = json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return std::nullopt;
    const auto text = [&root](const char* key) {
        return root.contains(key) && root.at(key).is_string()
                   ? root.at(key).get<std::string>()
                   : std::string();
    };
    const auto number = [&root](const char* key) {
        return root.contains(key) && root.at(key).is_number_integer()
                   ? root.at(key).get<std::int64_t>()
                   : std::int64_t{0};
    };
    const auto flag = [&root](const char* key) {
        return root.contains(key) && root.at(key).is_boolean() &&
               root.at(key).get<bool>();
    };
    StoredChat chat;
    chat.chat = text("chat");
    if (chat.chat != wanted || !chat_provider::valid_part(chat.chat, 128))
        return std::nullopt;
    chat.title = text("title");
    chat.title_is_human = flag("title_is_human");
    chat.model = text("model");
    chat.created_at = number("created_at");
    chat.updated_at = number("updated_at");
    chat.archived = flag("archived");
    if (!root.contains("messages") || !root.at("messages").is_array())
        return std::nullopt;
    std::uint64_t highest = 0;
    for (const json& row : root.at("messages")) {
        if (!row.is_object() || !row.contains("id") ||
            !row.at("id").is_number_unsigned() || !row.contains("role") ||
            !row.at("role").is_string() || !row.contains("text") ||
            !row.at("text").is_string())
            return std::nullopt;
        StoredMessage m;
        m.id = row.at("id").get<std::uint64_t>();
        m.role = row.at("role").get<std::string>();
        if (m.id == 0 || (m.role != "user" && m.role != "assistant"))
            return std::nullopt;
        m.text = row.at("text").get<std::string>();
        m.created_at = row.contains("created_at") &&
                               row.at("created_at").is_number_integer()
                           ? row.at("created_at").get<std::int64_t>()
                           : 0;
        m.local_id = row.contains("local_id") &&
                             row.at("local_id").is_string()
                         ? row.at("local_id").get<std::string>()
                         : std::string();
        m.complete = !row.contains("complete") ||
                     !row.at("complete").is_boolean() ||
                     row.at("complete").get<bool>();
        if (row.contains("widgets") && row.at("widgets").is_array() &&
            !row.at("widgets").empty()) {
            // Capped as a whole, so a hostile store file can't hand the
            // transcript an unbounded document. The card reader caps each
            // HTML widget at 1 MB on top of this.
            std::string widgets = row.at("widgets").dump();
            if (widgets.size() <= (8u << 20)) m.widgets_json = std::move(widgets);
        }
        highest = std::max(highest, m.id);
        chat.messages.push_back(std::move(m));
    }
    std::sort(chat.messages.begin(), chat.messages.end(),
              [](const StoredMessage& a, const StoredMessage& b) {
                  return a.id < b.id;
              });
    const std::int64_t stored = number("next_seq");
    chat.next_seq = std::max<std::uint64_t>(
        highest + 1, stored > 0 ? static_cast<std::uint64_t>(stored) : 1);
    return chat;
}

Message message_of(const StoredMessage& m, const std::string& base_url = {}) {
    Message out;
    out.id = std::to_string(m.id);
    out.role = m.role == "user" ? Role::User : Role::Assistant;
    out.text = m.text;
    out.created_at = m.created_at;
    out.local_id = m.local_id;
    out.widgets_json = m.widgets_json;
    // A loopback provider also serves the Spaces its cards point at and
    // takes widget state back. The address belongs to the configuration,
    // never to the store, so it's joined here at load and written nowhere.
    // A provider out on the network gets no such root: its cards still draw,
    // and their state simply stays on this Mac.
    if (!out.widgets_json.empty() && (base_url.rfind("http://127.0.0.1", 0) == 0 ||
                                      base_url.rfind("http://localhost", 0) == 0)) {
        std::string root = base_url;
        while (!root.empty() && root.back() == '/') root.pop_back();
        if (root.size() > 3 && root.rfind("/v1") == root.size() - 3) root.resize(root.size() - 3);
        json widgets = json::parse(out.widgets_json, nullptr, false);
        if (widgets.is_array()) {
            for (json& w : widgets)
                if (w.is_object()) w["hanabi_base"] = root;
            out.widgets_json = widgets.dump();
        }
    }
    return out;
}

// An empty reply row is bookkeeping, not something the model said. It
// stays in the store so a retry knows which turn it owns, and it never
// reaches a transcript.
bool visible(const StoredMessage& m) {
    return m.role == "user" || !m.text.empty() || !m.widgets_json.empty();
}

class ProviderClient : public Client {
  public:
    ProviderClient(ChatProvider config, fs::path store)
        : config_(std::move(config)), dir_(std::move(store) / config_.id) {}

    const ChatProvider& config() const { return config_; }
    std::string backend_label() const override { return config_.name; }

    bool supports_send() const override { return true; }
    bool supports_stream() const override { return true; }
    bool supports_interrupt() const override { return true; }
    bool supports_rename() const override { return true; }
    bool supports_fork() const override { return true; }
    bool supports_session_options() const override { return true; }
    bool supports_created_at() const override { return true; }
    bool supports_transcript_reads() const override { return true; }
    bool supports_overlay_writes() const override { return true; }
    // Everything else keeps the interface's honest default. There's no
    // queue but this Mac's, no steer verb in the completions API, no
    // attachments in this version, and no Spaces, folders, inbox state,
    // artifacts or live events for a chat that lives here.

    Result<std::vector<SessionSummary>> list_sessions() override {
        std::lock_guard<std::mutex> lock(mu_);
        // The directory's stamps first, the bytes second. Recording what
        // stood there before reading it means a bridge that writes during
        // this read is still news afterwards, rather than a change this
        // read claims to have seen.
        const std::map<std::string, FileStamp> store = scan_store();
        known_ = store;
        catalog_read_ = true;
        std::erase_if(rows_, [&store](const auto& held) {
            return store.count(held.first) == 0;
        });
        std::vector<SessionSummary> out;
        for (const auto& [chat, stamp] : store)
            if (const RowFacts* facts = row_facts(chat, stamp))
                out.push_back(summary_of(*facts));
        std::sort(out.begin(), out.end(),
                  [](const SessionSummary& a, const SessionSummary& b) {
                      if (a.updated_at != b.updated_at)
                          return a.updated_at > b.updated_at;
                      return a.id < b.id;
                  });
        return Result<std::vector<SessionSummary>>::success(std::move(out));
    }

    Result<Session> get_session(const std::string& id) override {
        return get_session(id, 0);
    }

    Result<Session> get_session(const std::string& id, int limit) override {
        std::lock_guard<std::mutex> lock(mu_);
        auto held = load_held(id);
        if (!held.ok) return Result<Session>::failure(held.error);
        const StoredChat& chat = held.value;
        Session out;
        out.summary = summary_of(chat);
        std::vector<const StoredMessage*> rows;
        for (const StoredMessage& m : chat.messages)
            if (visible(m)) rows.push_back(&m);
        std::size_t from = 0;
        if (limit > 0 && rows.size() > static_cast<std::size_t>(limit)) {
            from = rows.size() - static_cast<std::size_t>(limit);
            out.has_more_older = true;
        }
        for (std::size_t i = from; i < rows.size(); ++i)
            out.messages.push_back(message_of(*rows[i], config_.base_url));
        out.access = SessionAccess::Owner;
        out.model.requested = chat.model;
        out.model.serving = chat.model;
        out.model.harness_default = config_.default_model();
        out.model.model_pinned = true;
        out.snapshot_seq = chat.next_seq - 1;
        return Result<Session>::success(std::move(out));
    }

    Result<std::int64_t> session_created_at(const std::string& id) override {
        std::lock_guard<std::mutex> lock(mu_);
        if (const RowFacts* facts = row_facts(id))
            return Result<std::int64_t>::success(facts->head.created_at);
        // Missing or unreadable: the full read says which, in the words
        // this client has always used.
        auto held = load_held(id);
        if (!held.ok) return Result<std::int64_t>::failure(held.error);
        return Result<std::int64_t>::success(held.value.created_at);
    }

    // Files a bridge moved while the app was running. This is what lets
    // `make muse` open a window before it has imported anything: the
    // import lands in this directory seconds later, and a stat sweep here
    // is how the sidebar and the open transcript hear about it, instead
    // of a catalog poll five or ten minutes out. Own writes aren't news --
    // save() records the stamp it just wrote -- so a reply streaming into
    // a chat doesn't ask for a catalog read every two seconds.
    std::vector<std::string> local_store_changes() override {
        std::lock_guard<std::mutex> lock(mu_);
        if (!catalog_read_) return {};  // the first read hasn't happened
        const std::map<std::string, FileStamp> store = scan_store();
        std::vector<std::string> moved;
        for (const auto& [chat, stamp] : store) {
            const auto held = known_.find(chat);
            if (held == known_.end() || held->second != stamp)
                moved.push_back(chat_provider::make_id(config_.id, chat));
        }
        for (const auto& [chat, stamp] : known_) {
            (void)stamp;
            if (store.count(chat) == 0)
                moved.push_back(chat_provider::make_id(config_.id, chat));
        }
        known_ = store;
        return moved;
    }

    Result<SessionSummary> create_chat() {
        std::lock_guard<std::mutex> lock(mu_);
        if (dir_.empty() || dir_.parent_path().empty())
            return Result<SessionSummary>::failure(
                "Hanabi couldn't find a home directory for these chats");
        StoredChat chat;
        chat.chat = mint_chat();
        chat.model = config_.default_model();
        chat.created_at = chat.updated_at = now_seconds();
        if (!save(chat))
            return Result<SessionSummary>::failure(
                "Hanabi couldn't write the new chat to its store");
        return Result<SessionSummary>::success(summary_of(chat));
    }

    Result<std::string> delete_provider_chat(const std::string& id) override {
        std::lock_guard<std::mutex> lock(mu_);
        const auto parsed = chat_provider::parse(id);
        if (!parsed || parsed->provider != config_.id)
            return Result<std::string>::failure(
                "that conversation doesn't belong to " + config_.name);
        if (active_.count(parsed->chat) != 0)
            return Result<std::string>::failure(
                "that chat has a reply arriving; stop it first");
        std::error_code ec;
        if (!fs::remove(path_of(parsed->chat), ec) && ec)
            return Result<std::string>::failure(
                "Hanabi couldn't delete that chat from its store");
        rows_.erase(parsed->chat);
        known_.erase(parsed->chat);
        return Result<std::string>::success(id);
    }

    Result<std::string> rename_session(const std::string& id,
                                       const std::string& title) override {
        std::lock_guard<std::mutex> lock(mu_);
        auto held = load_held(id);
        if (!held.ok) return Result<std::string>::refusal(held.error);
        const std::string clean = chat_provider::one_line(title);
        if (clean.empty())
            return Result<std::string>::refusal("a chat needs a name");
        held.value.title = clean;
        held.value.title_is_human = true;
        if (!save(held.value))
            return Result<std::string>::refusal(
                "Hanabi couldn't write that name to its store");
        return Result<std::string>::success(clean);
    }

    Result<bool> set_pinned(const std::string&, bool pinned) override {
        // Pins are this Mac's own overlay already (Settings holds them),
        // so there's nothing to send anywhere and nothing to refuse.
        return Result<bool>::success(pinned);
    }

    Result<bool> set_archived(const std::string& id, bool archived) override {
        std::lock_guard<std::mutex> lock(mu_);
        auto held = load_held(id);
        if (!held.ok) return Result<bool>::failure(held.error);
        held.value.archived = archived;
        if (!save(held.value))
            return Result<bool>::failure(
                "Hanabi couldn't write that archive to its store");
        return Result<bool>::success(archived);
    }

    Result<InboxStateWrite> write_read(const std::string&) override {
        return Result<InboxStateWrite>::success(InboxStateWrite{200, "{}"});
    }
    Result<InboxStateWrite> write_unread(const std::string&) override {
        return Result<InboxStateWrite>::success(InboxStateWrite{200, "{}"});
    }

    Result<std::vector<SkillCatalogEntry>> skill_catalog(
        const std::string&) override {
        return Result<std::vector<SkillCatalogEntry>>::refusal(
            "a chat provider serves no skill catalog");
    }

    Result<TranscriptTail> read_transcript_tail(const std::string& id,
                                                int limit) override {
        auto held = get_session(id, limit);
        if (!held.ok) return Result<TranscriptTail>::failure(held.error);
        TranscriptTail tail;
        tail.complete = !held.value.has_more_older;
        tail.session = std::move(held.value);
        tail.barren = tail.session.messages.empty();
        return Result<TranscriptTail>::success(std::move(tail));
    }

    Result<SearchHarvest> read_search_text(const std::string& id,
                                           std::uint64_t after,
                                           int max_events) override {
        std::lock_guard<std::mutex> lock(mu_);
        auto held = load_held(id);
        if (!held.ok) return Result<SearchHarvest>::failure(held.error);
        SearchHarvest out;
        int taken = 0;
        for (const StoredMessage& m : held.value.messages) {
            if (m.id <= after || !visible(m)) continue;
            if (max_events > 0 && taken >= max_events) break;
            if (!out.text.empty()) out.text += "\n";
            out.text += m.text;
            out.cursor = m.id;
            ++taken;
        }
        if (out.cursor == 0) out.cursor = after;
        out.complete = out.cursor >= held.value.next_seq - 1;
        out.answered = taken > 0;
        out.barren = held.value.messages.empty();
        return Result<SearchHarvest>::success(std::move(out));
    }

    Result<SessionOptionsEcho> patch_session_options(
        const std::string& id, const SessionOptionsPatch& patch) override {
        std::lock_guard<std::mutex> lock(mu_);
        auto held = load_held(id);
        if (!held.ok) return Result<SessionOptionsEcho>::refusal(held.error);
        // A model is the one knob a completions server takes from here.
        // Effort and the rest are refused in words rather than accepted
        // and quietly dropped, which is the whole honesty rule for a
        // picker: the radio only moves when something really changed.
        if (patch.effort.has_value() || patch.autocompact_pct.has_value() ||
            patch.fast.has_value() ||
            (!patch.selection.empty() && patch.selection != "manual"))
            return Result<SessionOptionsEcho>::refusal(
                config_.name + " takes a model here, and nothing else");
        if (!patch.model.has_value())
            return Result<SessionOptionsEcho>::refusal("the patch is empty");
        const std::string wanted =
            patch.model->has_value() ? **patch.model
                                     : config_.default_model();
        if (wanted.empty())
            return Result<SessionOptionsEcho>::refusal(
                "that isn't a model id");
        held.value.model = wanted;
        if (!save(held.value))
            return Result<SessionOptionsEcho>::refusal(
                "Hanabi couldn't write that model to its store");
        SessionOptionsEcho echo;
        echo.model = held.value.model;
        return Result<SessionOptionsEcho>::success(std::move(echo));
    }

    std::vector<std::string> provider_chat_models(const std::string& id) override {
        discover_models();
        std::string current;
        std::vector<std::string> offered;
        {
            // The picker asks this on every frame it stands open, so it
            // has to cost a stat and a map look-up. It used to read and
            // parse the whole transcript here to learn one model name:
            // 70 ms a frame in the unoptimised app over a thousand-message
            // chat, which is a picker that can't animate at all.
            std::lock_guard<std::mutex> lock(mu_);
            if (const RowFacts* facts = row_facts(id))
                current = facts->head.model;
        }
        {
            std::lock_guard<std::mutex> lock(models_mu_);
            offered = discovered_;
        }
        if (offered.empty()) {
            offered = config_.models;
            const std::string first = config_.default_model();
            if (!first.empty() &&
                std::find(offered.begin(), offered.end(), first) == offered.end())
                offered.insert(offered.begin(), first);
        }
        // The chat's own model always has a row, even when the server
        // stopped listing it. A picker with nothing lit says the chat
        // runs on nothing, which isn't true.
        if (!current.empty() &&
            std::find(offered.begin(), offered.end(), current) == offered.end())
            offered.insert(offered.begin(), current);
        return offered;
    }

    Result<std::string> fork_session(const std::string& id) override {
        std::lock_guard<std::mutex> lock(mu_);
        auto held = load_held(id);
        if (!held.ok) return Result<std::string>::failure(held.error);
        StoredChat copy = held.value;
        copy.chat = mint_chat();
        copy.archived = false;
        copy.created_at = copy.updated_at = now_seconds();
        if (!copy.title.empty()) copy.title += " (copy)";
        // The copy owns its turns outright. Keeping the send ids would
        // let a retry of an old prompt in one chat settle a turn in the
        // other, so they don't come across.
        for (StoredMessage& m : copy.messages) m.local_id.clear();
        if (!save(copy))
            return Result<std::string>::failure(
                "Hanabi couldn't write that copy to its store");
        return Result<std::string>::success(
            chat_provider::make_id(config_.id, copy.chat));
    }

    Result<CreateOutcome> fork_with_message(
        const std::string& id, const OutgoingMessage& message,
        const std::string& title, const StreamSink& sink) override {
        auto made = fork_session(id);
        if (!made.ok) return Result<CreateOutcome>::failure(made.error);
        if (!title.empty()) (void)rename_session(made.value, title);
        CreateOutcome outcome;
        outcome.session_id = made.value;
        OutgoingMessage words = message;
        words.target.session_id = made.value;
        words.target.draft_key = made.value;
        bool failed = false;
        StreamSink held = sink;
        held.on_failure = [&](const SendFailure& failure) {
            failed = true;
            outcome.input_accepted = false;
            outcome.input_failure = failure;
        };
        held.on_error = [&](const std::string& error) {
            failed = true;
            outcome.input_accepted = false;
            outcome.input_failure = {SendFailureKind::Retryable, error};
        };
        send_message_streaming(made.value, words, held);
        (void)failed;
        return Result<CreateOutcome>::success(std::move(outcome));
    }

    Result<std::string> interrupt_session(const std::string& id) override {
        std::lock_guard<std::mutex> lock(mu_);
        const auto parsed = chat_provider::parse(id);
        const auto it =
            parsed ? stops_.find(parsed->chat) : stops_.end();
        if (it == stops_.end())
            return Result<std::string>::failure(
                "no reply is arriving in that chat");
        it->second->store(true);
        return Result<std::string>::success("stopping");
    }

    Result<Message> send_message(const std::string& id,
                                 const std::string& prompt) override {
        OutgoingMessage message;
        message.text = prompt;
        return send_message(id, message);
    }

    Result<Message> send_message(const std::string& id,
                                 const OutgoingMessage& message) override {
        Message final;
        std::string error;
        StreamSink sink;
        sink.on_done = [&final](const Message& m) { final = m; };
        sink.on_failure = [&error](const SendFailure& f) { error = f.message; };
        sink.on_error = [&error](const std::string& e) { error = e; };
        send_message_streaming(id, message, sink);
        if (!error.empty()) return Result<Message>::failure(error);
        return Result<Message>::success(std::move(final));
    }

    void send_message_streaming(const std::string& id,
                                const std::string& prompt,
                                const StreamSink& sink) override {
        OutgoingMessage message;
        message.text = prompt;
        send_message_streaming(id, message, sink);
    }

    void send_message_streaming(const std::string& id,
                                const OutgoingMessage& message,
                                const StreamSink& sink) override;

  private:
    fs::path path_of(const std::string& chat) const {
        return dir_ / (chat + ".json");
    }

    Result<StoredChat> load_held(const std::string& id) const {
        const auto parsed = chat_provider::parse(id);
        if (!parsed || parsed->provider != config_.id)
            return Result<StoredChat>::failure(
                "that conversation doesn't belong to " + config_.name);
        const auto body = read_file(path_of(parsed->chat));
        if (!body)
            return Result<StoredChat>::failure(
                "that chat isn't in " + config_.name +
                "'s store any more. It may have been deleted.");
        auto chat = chat_of(*body, parsed->chat);
        if (!chat)
            return Result<StoredChat>::failure(
                "Hanabi couldn't read that chat's store file, so it "
                "hasn't touched it");
        return Result<StoredChat>::success(std::move(*chat));
    }

    // Every chat file and its stamp, without opening one. Callers hold mu_.
    std::map<std::string, FileStamp> scan_store() const {
        std::map<std::string, FileStamp> out;
        std::error_code ec;
        if (dir_.empty() || !fs::is_directory(dir_, ec)) return out;
        for (const auto& entry : fs::directory_iterator(dir_, ec)) {
            if (ec) break;
            const fs::path path = entry.path();
            if (path.extension() != ".json") continue;
            const std::string chat = path.stem().string();
            if (!chat_provider::valid_part(chat, 128)) continue;
            if (const auto stamp = stamp_of(path)) out[chat] = *stamp;
        }
        return out;
    }

    static std::optional<FileStamp> stamp_of(const fs::path& path) {
        std::error_code ec;
        const std::uintmax_t size = fs::file_size(path, ec);
        if (ec) return std::nullopt;
        const fs::file_time_type written = fs::last_write_time(path, ec);
        if (ec) return std::nullopt;
        return FileStamp{size, written};
    }

    // A chat's row, parsed once per version of its file.
    //
    // The catalog used to read and parse every transcript whole -- every
    // message, every word -- on every poll, every catalog snapshot and
    // every catalog read a local chat asked for, then throw the words away
    // and keep a title. Over the twenty-three chats `make muse` imports
    // that was 46 ms of thread CPU at -O2 and 385 ms in the unoptimised
    // app a person was actually running, all of it under the lock the
    // frame thread also takes. A file that hasn't moved hasn't changed its
    // mind about its title, so it's answered from here.
    //
    // Validation is the full read's, on the first sight of each version: a
    // chat Hanabi couldn't parse still costs that chat's row and never the
    // list, and the file itself stays where it is, because deleting a
    // conversation it couldn't parse would be the worst possible answer to
    // a corrupt byte. The refusal is cached beside the stamp too, or a
    // corrupt megabyte would be re-parsed on every poll forever.
    const RowFacts* row_facts(const std::string& chat, FileStamp stamp) {
        const auto held = rows_.find(chat);
        if (held != rows_.end() && held->second.first == stamp)
            return held->second.second ? &*held->second.second : nullptr;
        std::optional<RowFacts> facts;
        if (const auto body = read_file(path_of(chat)))
            if (const auto parsed = chat_of(*body, chat))
                facts = facts_of(*parsed);
        // A writer that landed during the read leaves bytes this stamp
        // doesn't describe. Answering with them is fine -- they're newer --
        // but caching them under the old stamp would let the next read
        // trust a pairing that never existed.
        if (stamp_of(path_of(chat)) != std::optional<FileStamp>(stamp)) {
            rows_.erase(chat);
            scratch_ = std::move(facts);
            return scratch_ ? &*scratch_ : nullptr;
        }
        const auto placed =
            rows_.insert_or_assign(chat, std::pair{stamp, std::move(facts)});
        return placed.first->second.second ? &*placed.first->second.second
                                           : nullptr;
    }

    const RowFacts* row_facts(const std::string& id) {
        const auto parsed = chat_provider::parse(id);
        if (!parsed || parsed->provider != config_.id) return nullptr;
        const auto stamp = stamp_of(path_of(parsed->chat));
        return stamp ? row_facts(parsed->chat, *stamp) : nullptr;
    }

    // Callers hold mu_. The row this write just made true goes into the
    // cache under the stamp it landed with, so the catalog read a send
    // asks for doesn't parse the transcript back, and the change check
    // doesn't mistake Hanabi's own words for a bridge's.
    bool save(const StoredChat& chat) const {
        if (dir_.empty()) return false;
        if (!write_atomic(path_of(chat.chat),
                          chat_json(chat, config_.id).dump(1) + "\n"))
            return false;
        if (const auto stamp = stamp_of(path_of(chat.chat))) {
            rows_[chat.chat] = {*stamp, facts_of(chat)};
            if (catalog_read_) known_[chat.chat] = *stamp;
        } else {
            rows_.erase(chat.chat);
        }
        return true;
    }

    // Chat names are counted, not random, and the count is kept. A
    // deleted chat's name is never minted again, so an old layout tab
    // or draft can't wake up holding a conversation nobody wrote in it.
    std::string mint_chat() {
        std::uint64_t next = 1;
        if (const auto held = read_file(dir_ / "next-chat.txt")) {
            const long long read = std::atoll(held->c_str());
            if (read > 0) next = static_cast<std::uint64_t>(read);
        }
        // Names come from filenames. Minting one used to parse every
        // transcript in the store to learn them, on the frame thread,
        // which put most of a second between New Chat and its tab. A file
        // Hanabi can't parse keeps its name reserved here too, which the
        // parse never did.
        for (const auto& [chat, stamp] : scan_store()) {
            (void)stamp;
            if (chat.size() > 1 && chat.front() == 'c') {
                const long long read = std::atoll(chat.c_str() + 1);
                if (read > 0)
                    next = std::max(next, static_cast<std::uint64_t>(read) + 1);
            }
        }
        (void)write_atomic(dir_ / "next-chat.txt",
                           std::to_string(next + 1) + "\n");
        return "c" + std::to_string(next);
    }

    SessionSummary summary_of(const StoredChat& chat) const {
        return summary_of(facts_of(chat));
    }

    SessionSummary summary_of(const RowFacts& facts) const {
        const StoredChat& chat = facts.head;
        SessionSummary out;
        out.id = chat_provider::make_id(config_.id, chat.chat);
        out.title = chat.title.empty() ? "New chat" : chat.title;
        out.title_is_human = chat.title_is_human;
        out.updated_at = chat.updated_at;
        out.created_at = chat.created_at;
        out.last_seq = static_cast<std::int64_t>(chat.next_seq - 1);
        out.preview = facts.preview;
        const bool arriving = active_.count(chat.chat) != 0;
        out.status = chat.archived ? "archived" : arriving ? "active" : "idle";
        out.state = chat.archived ? ThreadState::Archived
                    : arriving    ? ThreadState::Running
                                  : ThreadState::Unknown;
        out.tag = ThreadTag::None;
        if (chat.updated_at > 0) {
            out.last_event_unix_ms = chat.updated_at * 1000;
            if (facts.last_is_finished_reply)
                out.last_run_complete_unix_ms = chat.updated_at * 1000;
        }
        // An authoritative empty policy set: this chat runs under no
        // backend's policy at all, and saying so plainly keeps the
        // storage admission check from treating it as unknown.
        out.control_modes = std::vector<std::string>{};
        return out;
    }

    std::string key() const {
        if (!config_.api_key.empty()) return config_.api_key;
        if (config_.api_key_env.empty()) return {};
        const char* held = std::getenv(config_.api_key_env.c_str());
        return held != nullptr ? held : "";
    }

    // The generic scrub catches key shapes; this catches the exact
    // configured key whatever shape it has, because a server can echo
    // back a short local token the shape rules would never notice.
    std::string without_own_key(std::string text) const {
        const std::string secret = key();
        if (!secret.empty()) {
            std::size_t at = 0;
            while ((at = text.find(secret, at)) != std::string::npos) {
                text.replace(at, secret.size(), "[key]");
                at += 5;
            }
        }
        return text;
    }

    std::string base() const {
        std::string held = config_.base_url;
        while (held.size() > 1 && held.back() == '/') held.pop_back();
        return held;
    }

    // What the server serves, asked off the frame the first time a
    // picker wants it and kept for the process. A server that doesn't
    // answer leaves the configured models standing, and the ask isn't
    // repeated for a minute, because a picker opening shouldn't become
    // a poll against a server that's down.
    void discover_models() {
        {
            std::lock_guard<std::mutex> lock(models_mu_);
            const auto at = std::chrono::steady_clock::now();
            if (models_asking_ ||
                (models_asked_ && !discovered_.empty()) ||
                (models_asked_ &&
                 at - models_at_ < std::chrono::minutes(1)))
                return;
            models_asking_ = true;
            models_asked_ = true;
            models_at_ = at;
        }
        const std::string root = base();
        const std::string secret = key();
        // The thread owns nothing of this client but the cache it lands
        // in, held by shared pointer, so a backend switch that retires
        // the client mid-ask can't leave it writing into freed memory.
        auto cache = models_cache_;
        std::thread([cache, root, secret] {
            std::string body;
            const HttpStreamAnswer answer = http_stream_request(
                "GET", root, "/models", secret, {},
                [&body](const char* data, std::size_t len) {
                    if (body.size() < (4u << 20)) body.append(data, len);
                    return true;
                },
                10, "application/json");
            std::vector<std::string> found;
            if (answer.ok) {
                const json root_doc = json::parse(body, nullptr, false);
                const json* rows = nullptr;
                if (root_doc.is_array()) rows = &root_doc;
                else if (root_doc.is_object() && root_doc.contains("data") &&
                         root_doc.at("data").is_array())
                    rows = &root_doc.at("data");
                else if (root_doc.is_object() && root_doc.contains("models") &&
                         root_doc.at("models").is_array())
                    rows = &root_doc.at("models");
                std::set<std::string> seen;
                if (rows != nullptr)
                    for (const json& row : *rows) {
                        std::string id;
                        if (row.is_string()) id = row.get<std::string>();
                        else if (row.is_object() && row.contains("id") &&
                                 row.at("id").is_string())
                            id = row.at("id").get<std::string>();
                        else if (row.is_object() && row.contains("name") &&
                                 row.at("name").is_string())
                            id = row.at("name").get<std::string>();
                        if (!id.empty() && id.size() <= 256 &&
                            seen.insert(id).second && found.size() < 512)
                            found.push_back(std::move(id));
                    }
            }
            std::lock_guard<std::mutex> lock(cache->mu);
            if (!found.empty()) cache->models = std::move(found);
            cache->asking = false;
        }).detach();
    }

    ChatProvider config_;
    fs::path dir_;
    mutable std::mutex mu_;
    // Rows by chat, each beside the stamp of the file it was read from;
    // what the catalog last saw, for telling a bridge's writes from ours;
    // and one row that couldn't be cached because its file moved mid-read.
    // All three live under mu_, which is why they're mutable: save() is
    // const and still has to keep them true.
    mutable std::map<std::string,
                     std::pair<FileStamp, std::optional<RowFacts>>>
        rows_;
    mutable std::map<std::string, FileStamp> known_;
    mutable std::optional<RowFacts> scratch_;
    mutable bool catalog_read_ = false;
    std::set<std::string> active_;
    std::map<std::string, std::shared_ptr<std::atomic<bool>>> stops_;
    // The model cache is shared with the discovery thread, so it's one
    // object rather than fields this client might not outlive.
    struct ModelsCache {
        std::mutex mu;
        std::vector<std::string> models;
        bool asking = false;
    };
    std::shared_ptr<ModelsCache> models_cache_ =
        std::make_shared<ModelsCache>();
    std::mutex& models_mu_ = models_cache_->mu;
    std::vector<std::string>& discovered_ = models_cache_->models;
    bool& models_asking_ = models_cache_->asking;
    bool models_asked_ = false;
    std::chrono::steady_clock::time_point models_at_{};
};

// One turn, from the durable rows to the settled reply.
//
// The user row and an empty reply row go to the store first, under
// numeric ids, because a finished stream owes the pane a refetch and
// that refetch has to find the bubbles already on screen. It's the same
// shape the mock's prepare_stream keeps, for the same reason.
//
// Where a failure leaves those rows is decided by what the reader can
// do next:
//
//   * The server answered and refused (a status, an error in the
//     stream, an empty reply), and no words arrived. Nothing was
//     delivered, so the turn comes back out of the store and the
//     failure reads as rejected, which is what puts the draft and a
//     Retry back in the composer with the server's own sentence.
//   * Nothing answered at all. The turn stays, incomplete, and the
//     failure reads as retryable, so the outbox keeps the words and
//     asks again on its own clock. A retry finds its user row by the
//     send's local id and reuses the whole turn, so asking twice never
//     writes the prompt twice.
//   * Words arrived and then the connection died. The fragment stays in
//     the transcript, because the reader watched it arrive, and the
//     error says it was cut short.
//   * The reader pressed Stop. The fragment is the reply, settled as a
//     finished turn rather than cancelled, because the loader erases
//     the bubbles of a cancelled stream.
inline void ProviderClient::send_message_streaming(
    const std::string& id, const OutgoingMessage& message,
    const StreamSink& sink) {
    if (!message.attachments.empty()) {
        sink.emit_failure(
            SendFailureKind::Rejected,
            config_.name + " takes text only in this version. The files "
                           "are still in the composer.");
        return;
    }
    struct Turn {
        std::string chat;
        std::uint64_t user = 0;
        std::uint64_t reply = 0;
        std::string model;
        json history;
        bool replay = false;
        Message replayed;
    };
    Turn turn;
    auto stop = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto held = load_held(id);
        if (!held.ok) {
            sink.emit_failure(SendFailureKind::Rejected, held.error);
            return;
        }
        StoredChat& chat = held.value;
        turn.chat = chat.chat;
        if (active_.count(chat.chat) != 0) {
            sink.emit_failure(SendFailureKind::Retryable,
                              "a reply is already arriving in that chat");
            return;
        }
        StoredMessage* user = nullptr;
        if (!message.local_id.empty())
            for (StoredMessage& m : chat.messages)
                if (m.role == "user" && m.local_id == message.local_id)
                    user = &m;
        if (user == nullptr) {
            StoredMessage row;
            row.id = chat.next_seq++;
            row.role = "user";
            row.text = message.text;
            row.created_at = now_seconds();
            row.local_id = message.local_id;
            chat.messages.push_back(std::move(row));
            user = &chat.messages.back();
            if (chat.title.empty())
                chat.title = chat_provider::auto_title(message.text);
        }
        turn.user = user->id;
        StoredMessage* reply = nullptr;
        for (StoredMessage& m : chat.messages)
            if (m.id > turn.user && m.role == "assistant" &&
                (reply == nullptr || m.id < reply->id))
                reply = &m;
        // Only the row directly after this prompt is its reply. A later
        // one belongs to a later prompt, which can exist when an old
        // retry comes back after the reader moved on.
        if (reply != nullptr)
            for (const StoredMessage& m : chat.messages)
                if (m.id > turn.user && m.id < reply->id) reply = nullptr;
        if (reply != nullptr && reply->complete && !reply->text.empty()) {
            turn.replay = true;
            turn.replayed = message_of(*reply, config_.base_url);
            turn.reply = reply->id;
        } else {
            if (reply == nullptr) {
                StoredMessage row;
                row.id = chat.next_seq++;
                row.role = "assistant";
                row.created_at = now_seconds();
                row.complete = false;
                chat.messages.push_back(std::move(row));
                reply = &chat.messages.back();
            }
            reply->text.clear();
            reply->complete = false;
            reply->created_at = now_seconds();
            turn.reply = reply->id;
        }
        std::sort(chat.messages.begin(), chat.messages.end(),
                  [](const StoredMessage& a, const StoredMessage& b) {
                      return a.id < b.id;
                  });
        chat.updated_at = now_seconds();
        turn.model = chat.model.empty() ? config_.default_model() : chat.model;
        turn.history = json::array();
        for (const StoredMessage& m : chat.messages) {
            if (m.id > turn.user) break;
            if (m.text.empty()) continue;
            turn.history.push_back({{"role", m.role}, {"content", m.text}});
        }
        if (!turn.replay && !save(chat)) {
            sink.emit_failure(SendFailureKind::Rejected,
                              "Hanabi couldn't write that message to its "
                              "store, so it wasn't sent");
            return;
        }
        if (!turn.replay) {
            active_.insert(chat.chat);
            stops_[chat.chat] = stop;
        }
    }
    if (turn.replay) {
        // The turn finished before anything could confirm it, which can
        // only mean a crash in between. The store already holds the
        // whole exchange, so the retry settles from here and the server
        // isn't asked to say it again.
        sink.emit_accepted(turn.user);
        sink.emit_done(turn.replayed);
        return;
    }
    const auto release = [this, &turn] {
        std::lock_guard<std::mutex> lock(mu_);
        active_.erase(turn.chat);
        stops_.erase(turn.chat);
    };
    const auto settle = [this, &turn](const std::string& text, bool complete,
                                      bool drop_turn) {
        std::lock_guard<std::mutex> lock(mu_);
        const std::string id = chat_provider::make_id(config_.id, turn.chat);
        auto held = load_held(id);
        if (!held.ok) return;
        StoredChat& chat = held.value;
        if (drop_turn) {
            std::erase_if(chat.messages, [&turn](const StoredMessage& m) {
                return m.id == turn.user || m.id == turn.reply;
            });
        } else {
            for (StoredMessage& m : chat.messages)
                if (m.id == turn.reply) {
                    m.text = text;
                    m.complete = complete;
                    m.created_at = now_seconds();
                }
        }
        chat.updated_at = now_seconds();
        (void)save(chat);
    };

    sink.emit_event(StreamEvent{StreamEventKind::Thinking, ""});
    chat_provider::SseParser parser;
    std::string raw;
    std::string text;
    std::string stream_error;
    bool thinking_said = false;
    bool accepted = false;
    const auto take = [&](std::vector<chat_provider::StreamPiece> pieces) {
        for (auto& piece : pieces) {
            if (!piece.error.empty() && stream_error.empty())
                stream_error = without_own_key(piece.error);
            if (piece.thinking && !thinking_said) {
                thinking_said = true;
                sink.emit_event(StreamEvent{StreamEventKind::Thinking, ""});
            }
            if (piece.text.empty()) continue;
            if (!accepted) {
                accepted = true;
                sink.emit_accepted(turn.user);
            }
            text += piece.text;
            sink.emit_delta(piece.text);
        }
    };
    auto last_save = std::chrono::steady_clock::now();
    json body = {{"model", turn.model},
                 {"messages", std::move(turn.history)},
                 {"stream", true}};
    // Only a loopback bridge that asked in its settings row hears this,
    // and the parser is what keeps that true. The id is the chat's local
    // name alone -- no backend, no account, nothing a bridge could use
    // anywhere else -- and it's what lets two chats holding identical
    // words stay two conversations on the other side.
    if (config_.send_chat_id) body["hanabi_chat"] = turn.chat;
    const HttpStreamAnswer answer = http_stream_request(
        "POST", base(), "/chat/completions", key(), body.dump(),
        [&](const char* data, std::size_t len) {
            if (stop->load() || sink.cancelled()) return false;
            if (raw.size() < (8u << 20)) raw.append(data, len);
            take(parser.feed(data, len));
            // A long reply shouldn't be one crash away from nothing.
            const auto at = std::chrono::steady_clock::now();
            if (!text.empty() && at - last_save > std::chrono::seconds(2)) {
                last_save = at;
                settle(text, false, false);
            }
            return !stop->load() && !sink.cancelled();
        },
        120, "text/event-stream",
        [&] { return stop->load() || sink.cancelled(); });
    const bool stopped = answer.stopped || stop->load() || sink.cancelled();
    if (!stopped) take(parser.finish());

    // Some servers answer one JSON document whatever the request asked
    // for. That isn't a failure, and it shouldn't read as one.
    if (text.empty() && stream_error.empty() && answer.ok && !stopped) {
        std::string said;
        if (const auto whole = chat_provider::json_completion_text(raw, &said);
            whole && !whole->empty()) {
            accepted = true;
            sink.emit_accepted(turn.user);
            text = *whole;
            sink.emit_delta(text);
        } else if (!said.empty()) {
            stream_error = without_own_key(said);
        }
    }
    release();

    if (stopped) {
        settle(text, true, false);
        Message final;
        final.id = std::to_string(turn.reply);
        final.role = Role::Assistant;
        final.text = text;
        final.created_at = now_seconds();
        if (!accepted) sink.emit_accepted(turn.user);
        sink.emit_done(final);
        return;
    }
    if (!answer.ok && answer.status == 0) {
        settle(text, false, false);
        sink.emit_failure(
            SendFailureKind::Retryable,
            "Couldn't reach " + config_.name +
                ". Your message is kept and Hanabi will retry it.");
        return;
    }
    if (!answer.ok) {
        const std::string said =
            without_own_key(chat_provider::error_sentence(answer.body));
        settle(text, false, text.empty());
        const std::string why =
            config_.name + " answered " + std::to_string(answer.status) +
            (said.empty() ? std::string(".") : ": " + said);
        if (text.empty())
            sink.emit_failure(SendFailureKind::Rejected, why);
        else
            sink.emit_error(why + " The reply above is what arrived first.");
        return;
    }
    if (!stream_error.empty() || !answer.error.empty()) {
        const std::string why =
            !stream_error.empty()
                ? config_.name + ": " + stream_error
                : "The connection to " + config_.name + " closed mid-reply.";
        settle(text, false, text.empty() && !stream_error.empty());
        if (text.empty() && !stream_error.empty())
            sink.emit_failure(SendFailureKind::Rejected, why);
        else if (text.empty())
            sink.emit_failure(SendFailureKind::Retryable,
                              why + " Your message is kept and Hanabi will "
                                    "retry it.");
        else
            sink.emit_error(why + " The reply above is what arrived first.");
        return;
    }
    if (text.empty()) {
        settle(text, false, true);
        sink.emit_failure(SendFailureKind::Rejected,
                          config_.name + " returned an empty reply.");
        return;
    }
    settle(text, true, false);
    Message final;
    final.id = std::to_string(turn.reply);
    final.role = Role::Assistant;
    final.text = text;
    final.created_at = now_seconds();
    sink.emit_done(final);
}

// A chat whose provider left the local file. The tab keeps its place and
// the pane says what's missing, the way a page whose panel left the file
// does. Every capability stays off, so nothing offers to send words to a
// server nobody configured, and the store on disk isn't touched: put
// the row back in .settings.json and the chat comes back with it.
class MissingProviderClient : public Client {
  public:
    Result<std::vector<SessionSummary>> list_sessions() override {
        return Result<std::vector<SessionSummary>>::success({});
    }
    Result<Session> get_session(const std::string& id) override {
        const auto parsed = chat_provider::parse(id);
        return Result<Session>::failure(
            "This chat belongs to the \"" +
            (parsed ? parsed->provider : std::string("missing")) +
            "\" chat provider, which isn't in .settings.json any more. "
            "The chat is still on this Mac. Put that provider back in "
            ".settings.json and reopen the tab.");
    }
    std::string backend_label() const override { return "unavailable"; }
};

// The router. One catalog, two kinds of conversation, and one rule that
// doesn't bend: a provider id never reaches the primary backend. Every
// id-bearing call routes by the id it carries, including the ones that
// only fail cleanly, because a subscription or a read-state write aimed
// at the wrong server is still this Mac telling that server about a
// chat it has no business knowing exists.
class RoutingClient : public Client {
  public:
    RoutingClient(
        std::unique_ptr<Client> primary,
        std::shared_ptr<std::vector<std::unique_ptr<ProviderClient>>> providers)
        : primary_(std::move(primary)), providers_(std::move(providers)) {}

    const Client* client_for(std::string_view id) const override {
        if (const auto parsed = chat_provider::parse(id)) {
            if (const ProviderClient* held = provider(parsed->provider))
                return held;
            return &missing_;
        }
        return primary_.get();
    }

    Result<std::vector<SessionSummary>> list_sessions() override {
        auto held = primary_->list_sessions();
        // A primary failure stays a failure. The loader already paints
        // the saved catalog behind one, provider rows included, and
        // answering success with only the local chats would tell the
        // reader their backend conversations were gone.
        if (!held.ok) return held;
        held.value = with_local_rows(std::move(held.value));
        return held;
    }

    std::unique_ptr<EventSubscription> subscribe_catalog(
        CatalogSink sink) override {
        CatalogSink routed;
        routed.on_live = sink.on_live;
        auto providers = providers_;
        routed.on_update = [providers, sink](CatalogUpdate update) {
            if (update.snapshot) {
                update.roots =
                    with_local_rows(*providers, std::move(update.roots));
            } else {
                // A delta from the primary backend has nothing to say
                // about local chats, in either direction. Local changes
                // ask for a catalog read of their own.
                const auto local = [](const SessionSummary& s) {
                    return chat_provider::is_id(s.id);
                };
                std::erase_if(update.roots, local);
                std::erase_if(update.children, local);
                std::erase_if(update.removed, [](const std::string& id) {
                    return chat_provider::is_id(id);
                });
            }
            if (sink.on_update) sink.on_update(std::move(update));
        };
        return primary_->subscribe_catalog(std::move(routed));
    }

    Result<SessionSummary> create_provider_chat(
        const std::string& provider_id) override {
        if (ProviderClient* held = provider(provider_id)) return held->create_chat();
        return Result<SessionSummary>::failure(
            "that chat provider isn't in .settings.json");
    }
    Result<std::string> delete_provider_chat(const std::string& id) override {
        const auto parsed = chat_provider::parse(id);
        if (parsed)
            if (ProviderClient* held = provider(parsed->provider))
                return held->delete_provider_chat(id);
        return Result<std::string>::failure(
            "that conversation doesn't belong to a configured chat provider");
    }
    std::vector<std::string> provider_chat_models(const std::string& id) override {
        const auto parsed = chat_provider::parse(id);
        if (parsed)
            if (ProviderClient* held = provider(parsed->provider))
                return held->provider_chat_models(id);
        return {};
    }

    // --- Everything that names a conversation routes by that id ---
    Result<Session> get_session(const std::string& id) override {
        return owner(id)->get_session(id);
    }
    Result<Session> get_session(const std::string& id, int limit) override {
        return owner(id)->get_session(id, limit);
    }
    Result<Session> get_session_since(const std::string& id,
                                      std::uint64_t since, int window) override {
        return owner(id)->get_session_since(id, since, window);
    }
    Result<std::string> attach_node(const std::string& id,
                                    const std::string& node) override {
        return owner(id)->attach_node(id, node);
    }
    Result<std::string> fork_session(const std::string& id) override {
        return owner(id)->fork_session(id);
    }
    Result<std::string> fork_with_prompt(const std::string& id,
                                         const std::string& prompt,
                                         const std::string& title) override {
        return owner(id)->fork_with_prompt(id, prompt, title);
    }
    Result<CreateOutcome> fork_with_message(const std::string& id,
                                            const OutgoingMessage& m,
                                            const std::string& title,
                                            const StreamSink& sink) override {
        return owner(id)->fork_with_message(id, m, title, sink);
    }
    Result<std::int64_t> session_created_at(const std::string& id) override {
        return owner(id)->session_created_at(id);
    }
    Result<Message> send_message(const std::string& id,
                                 const std::string& prompt) override {
        return owner(id)->send_message(id, prompt);
    }
    Result<Message> send_message(const std::string& id,
                                 const OutgoingMessage& m) override {
        return owner(id)->send_message(id, m);
    }
    Result<Message> steer(const std::string& id,
                          const std::string& prompt) override {
        return owner(id)->steer(id, prompt);
    }
    Result<Message> steer(const std::string& id,
                          const OutgoingMessage& m) override {
        return owner(id)->steer(id, m);
    }
    Result<std::string> rename_session(const std::string& id,
                                       const std::string& title) override {
        return owner(id)->rename_session(id, title);
    }
    Result<std::string> compact_session(const std::string& id,
                                        const CompactionRequest& r) override {
        return owner(id)->compact_session(id, r);
    }
    Result<SessionOptionsEcho> patch_session_options(
        const std::string& id, const SessionOptionsPatch& p) override {
        return owner(id)->patch_session_options(id, p);
    }
    Result<std::string> interrupt_session(const std::string& id) override {
        return owner(id)->interrupt_session(id);
    }
    Result<std::uint64_t> send_input(const std::string& id,
                                     const OutgoingMessage& m) override {
        return owner(id)->send_input(id, m);
    }
    Result<std::string> queue_op(const std::string& id, QueueOpKind op,
                                 std::uint64_t input,
                                 const std::string& text = "") override {
        return owner(id)->queue_op(id, op, input, text);
    }
    Result<std::vector<SkillCatalogEntry>> skill_catalog(
        const std::string& id) override {
        return owner(id)->skill_catalog(id);
    }
    Result<std::string> switch_to_sensitive(const std::string& id) override {
        return owner(id)->switch_to_sensitive(id);
    }
    Result<std::string> exec_clear(const std::string& id,
                                   const OutgoingMessage& m) override {
        return owner(id)->exec_clear(id, m);
    }
    Result<SessionGoal> send_goal_verb(const std::string& id,
                                       hanabi::goal::Verb verb) override {
        return owner(id)->send_goal_verb(id, verb);
    }
    hanabi::halt::Outcome set_halt_state(const std::string& id,
                                         hanabi::halt::Intent intent) override {
        return owner(id)->set_halt_state(id, intent);
    }
    Result<std::string> resolve_ask(const std::string& id, const PendingAsk& ask,
                                    AskAction action,
                                    const AskAnswer& answer) override {
        return owner(id)->resolve_ask(id, ask, action, answer);
    }
    Result<ArtifactContent> fetch_artifact(const std::string& id,
                                           const ArtifactRef& ref) override {
        return owner(id)->fetch_artifact(id, ref);
    }
    Result<std::uint64_t> download_artifact(const std::string& id,
                                            const ArtifactRef& ref,
                                            const std::string& dest) override {
        return owner(id)->download_artifact(id, ref, dest);
    }
    Result<bool> set_pinned(const std::string& id, bool pinned) override {
        return owner(id)->set_pinned(id, pinned);
    }
    Result<bool> set_archived(const std::string& id, bool archived) override {
        return owner(id)->set_archived(id, archived);
    }
    Result<std::string> send_element_event(
        const std::string& id, const ElementEventRequest& r) override {
        return owner(id)->send_element_event(id, r);
    }
    Result<bool> refile_session(const std::string& id,
                                const std::string& space) override {
        return owner(id)->refile_session(id, space);
    }
    Result<InboxStateWrite> write_read(const std::string& id) override {
        return owner(id)->write_read(id);
    }
    Result<InboxStateWrite> write_unread(const std::string& id) override {
        return owner(id)->write_unread(id);
    }
    Result<InboxStateWrite> write_snooze(
        const std::string& id, std::optional<int64_t> until) override {
        return owner(id)->write_snooze(id, until);
    }
    std::unique_ptr<EventSubscription> subscribe_events(
        const std::string& id, EventSink sink) override {
        return owner(id)->subscribe_events(id, std::move(sink));
    }
    Result<TranscriptTail> read_transcript_tail(const std::string& id,
                                                int limit) override {
        return owner(id)->read_transcript_tail(id, limit);
    }
    Result<SearchHarvest> read_search_text(const std::string& id,
                                           std::uint64_t after,
                                           int most) override {
        return owner(id)->read_search_text(id, after, most);
    }
    void send_message_streaming(const std::string& id,
                                const std::string& prompt,
                                const StreamSink& sink) override {
        owner(id)->send_message_streaming(id, prompt, sink);
    }
    void send_message_streaming(const std::string& id,
                                const OutgoingMessage& m,
                                const StreamSink& sink) override {
        owner(id)->send_message_streaming(id, m, sink);
    }

    // --- Global questions stay the primary backend's ---
    // The label matters most: a windowed run's guard reads it to prove
    // the mock is what's on screen, and a provider beside the mock
    // doesn't change that answer.
    std::string backend_label() const override {
        return primary_->backend_label();
    }
    Result<std::string> create_session(const std::string& prompt) override {
        return primary_->create_session(prompt);
    }
    Result<CreateOutcome> create_with_message(const OutgoingMessage& m,
                                              const StreamSink& sink) override {
        return primary_->create_with_message(m, sink);
    }
    Result<std::vector<NodeInfo>> list_nodes() override {
        return primary_->list_nodes();
    }
    Result<std::vector<SessionSummary>> list_subagents(std::size_t limit) override {
        return primary_->list_subagents(limit);
    }
    Result<ModelMenu> model_menu() override { return primary_->model_menu(); }
    Result<memory::Listing> memory_list(const std::string& path) override {
        return primary_->memory_list(path);
    }
    Result<memory::Document> memory_read(const std::string& path,
                                         const std::string& key) override {
        return primary_->memory_read(path, key);
    }
    Result<memory::Document> memory_write(const std::string& path,
                                          const std::string& key,
                                          const std::string& content,
                                          const std::string& version) override {
        return primary_->memory_write(path, key, content, version);
    }
    Result<WebReply> web_call(const std::string& method, const std::string& path,
                              const std::string& body) override {
        return primary_->web_call(method, path, body);
    }
    std::string file_image_path() const override {
        return primary_->file_image_path();
    }
    Result<WebReply> fetch_web_image(const std::string& path) override {
        return primary_->fetch_web_image(path);
    }
    Result<json> graphql(const std::string& body) override {
        return primary_->graphql(body);
    }
    Result<json> graphql_field(const std::string& body, const char* field) override {
        return primary_->graphql_field(body, field);
    }
    Result<std::string> fetch_person_photo(const std::string& person,
                                           const std::string& dir) override {
        return primary_->fetch_person_photo(person, dir);
    }
    Result<std::optional<link_preview::Card>> fetch_link_preview(
        const link_preview::Ref& ref, int* ttl) override {
        return primary_->fetch_link_preview(ref, ttl);
    }
    Result<std::vector<spaces::Space>> list_spaces() override {
        return primary_->list_spaces();
    }
    Result<InboxStateRead> read_inbox_state() override {
        return primary_->read_inbox_state();
    }
    Result<UserSettings> get_settings() override {
        return primary_->get_settings();
    }
    bool update_settings(const UserSettings& s) override {
        return primary_->update_settings(s);
    }
    double catalog_poll_seconds() const override {
        return primary_->catalog_poll_seconds();
    }
    double catalog_reconcile_seconds() const override {
        return primary_->catalog_reconcile_seconds();
    }
    void note_app_active(bool active) override {
        primary_->note_app_active(active);
    }
    std::vector<std::string> local_store_changes() override {
        std::vector<std::string> moved = primary_->local_store_changes();
        for (const auto& held : *providers_)
            for (std::string& id : held->local_store_changes())
                moved.push_back(std::move(id));
        return moved;
    }
    void refresh_credential() override { primary_->refresh_credential(); }

    bool supports_fork() const override { return primary_->supports_fork(); }
    bool supports_subagents() const override {
        return primary_->supports_subagents();
    }
    bool supports_created_at() const override {
        return primary_->supports_created_at();
    }
    bool supports_rename() const override { return primary_->supports_rename(); }
    bool supports_compact() const override { return primary_->supports_compact(); }
    bool supports_model_menu() const override {
        return primary_->supports_model_menu();
    }
    bool supports_session_options() const override {
        return primary_->supports_session_options();
    }
    bool supports_interrupt() const override {
        return primary_->supports_interrupt();
    }
    bool supports_server_queue() const override {
        return primary_->supports_server_queue();
    }
    bool supports_goal_verbs() const override {
        return primary_->supports_goal_verbs();
    }
    bool supports_halt() const override { return primary_->supports_halt(); }
    bool supports_resolve_ask() const override {
        return primary_->supports_resolve_ask();
    }
    bool supports_artifacts() const override {
        return primary_->supports_artifacts();
    }
    bool supports_memory() const override { return primary_->supports_memory(); }
    bool supports_overlay_writes() const override {
        return primary_->supports_overlay_writes();
    }
    bool supports_element_events() const override {
        return primary_->supports_element_events();
    }
    bool supports_web_routes() const override {
        return primary_->supports_web_routes();
    }
    bool supports_refile() const override { return primary_->supports_refile(); }
    bool supports_graphql() const override { return primary_->supports_graphql(); }
    bool supports_link_previews() const override {
        return primary_->supports_link_previews();
    }
    bool supports_spaces() const override { return primary_->supports_spaces(); }
    bool supports_inbox_state() const override {
        return primary_->supports_inbox_state();
    }
    bool supports_send() const override { return primary_->supports_send(); }
    bool supports_attachments() const override {
        return primary_->supports_attachments();
    }
    bool supports_steer() const override { return primary_->supports_steer(); }
    bool supports_stream() const override { return primary_->supports_stream(); }
    bool supports_events() const override { return primary_->supports_events(); }
    bool supports_settings() const override {
        return primary_->supports_settings();
    }
    bool supports_settings_write() const override {
        return primary_->supports_settings_write();
    }
    bool supports_catalog_feed() const override {
        return primary_->supports_catalog_feed();
    }
    bool supports_transcript_reads() const override {
        return primary_->supports_transcript_reads();
    }

  private:
    using Providers = std::vector<std::unique_ptr<ProviderClient>>;

    ProviderClient* provider(const std::string& id) {
        for (auto& held : *providers_)
            if (held->config().id == id) return held.get();
        return nullptr;
    }
    const ProviderClient* provider(const std::string& id) const {
        for (const auto& held : *providers_)
            if (held->config().id == id) return held.get();
        return nullptr;
    }
    Client* owner(std::string_view id) {
        if (const auto parsed = chat_provider::parse(id)) {
            if (ProviderClient* held = provider(parsed->provider)) return held;
            return &missing_;
        }
        return primary_.get();
    }

    // The local rows, in the file's provider order, after the primary
    // catalog. A primary row that somehow carries a provider-shaped id
    // doesn't stand: the local store owns that namespace, and two rows
    // for one id would leave the sidebar choosing by accident.
    static std::vector<SessionSummary> with_local_rows(
        const Providers& providers, std::vector<SessionSummary> rows) {
        std::erase_if(rows, [](const SessionSummary& s) {
            return chat_provider::is_id(s.id);
        });
        for (const auto& held : providers)
            if (auto local = held->list_sessions(); local.ok)
                for (auto& row : local.value) rows.push_back(std::move(row));
        return rows;
    }
    std::vector<SessionSummary> with_local_rows(
        std::vector<SessionSummary> rows) const {
        return with_local_rows(*providers_, std::move(rows));
    }

    std::unique_ptr<Client> primary_;
    // Shared with the catalog sink, whose worker can outlive a client a
    // backend switch retired.
    std::shared_ptr<Providers> providers_;
    MissingProviderClient missing_;
};

}  // namespace

std::unique_ptr<Client> with_chat_providers(
    std::unique_ptr<Client> primary, std::vector<ChatProvider> providers,
    fs::path store_dir) {
    if (providers.empty() || !primary) return primary;
    auto held = std::make_shared<std::vector<std::unique_ptr<ProviderClient>>>();
    for (ChatProvider& config : providers)
        held->push_back(
            std::make_unique<ProviderClient>(std::move(config), store_dir));
    return std::make_unique<RoutingClient>(std::move(primary), std::move(held));
}

std::unique_ptr<Client> with_chat_providers(std::unique_ptr<Client> primary,
                                            const BackendSettings& settings) {
    return with_chat_providers(std::move(primary), settings.chat_providers,
                               chat_provider::default_store_dir());
}

}  // namespace api
