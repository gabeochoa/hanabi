#pragma once

// Native chats with chat providers the reader configures.
//
// A provider is a model server that speaks the widely used
// OpenAI-shaped chat completions API: a local server somebody runs, or a
// hosted one they have a key for. Hanabi ships none and knows no
// addresses. The chats are ordinary conversations in the normal
// catalog, with real rows, tabs, splits, transcripts and composers,
// because a second kind of transcript would be a second place for every
// one of those to drift.
//
// Two pieces do the work, both in chat_providers.cpp:
//
//   * One client per provider. Its chats live in a local JSON store
//     under the app's config directory, outside every backend's cache
//     namespace, so switching backends can't make history vanish. The
//     server hears from Hanabi only when a message is sent or the model
//     picker asks what it serves.
//   * A routing decorator around the primary client. It appends provider
//     rows to the catalog and routes every call that names a
//     conversation by that id, so a provider id never reaches the
//     primary backend. Global calls forward untouched, the backend
//     label included.
//
// There's no web view anywhere in this, and no cookie. The wire is the
// published API shape and nothing else, even when the server on the other
// end is the Muse bridge in scripts/ -- that bridge drives the reader's
// own signed-in Chrome, and the app neither knows nor needs to.

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "backend_endpoints.h"
#include "../core/chat_provider_id.h"
#include "client.h"

namespace api {

// Wrap `primary` so the configured providers share its catalog. With no
// providers configured this hands the primary back as it was, so a build
// nobody configured runs exactly the client it always ran.
std::unique_ptr<Client> with_chat_providers(std::unique_ptr<Client> primary,
                                            const BackendSettings& settings);
// The same, with the store named outright. Tests point it at a scratch
// directory; the app takes the default below.
std::unique_ptr<Client> with_chat_providers(
    std::unique_ptr<Client> primary, std::vector<ChatProvider> providers,
    std::filesystem::path store_dir);

namespace chat_provider {

// Where chats live when nobody says otherwise: chat-providers/ beside
// the app's settings.json, or $HANABI_CHAT_PROVIDER_DIR when it's set.
std::filesystem::path default_store_dir();

// One parsed piece of a completions stream. A delta carries reply text;
// an error carries the server's sentence, cleaned of anything that
// isn't words a reader should see.
struct StreamPiece {
    std::string text;
    std::string error;
    bool done = false;
    bool thinking = false;  // reasoning arrived; the words haven't
};

// The reply stream, parsed without a socket anywhere near it.
//
// Servers send `data: {json}` lines and finish with `data: [DONE]`, but
// the bytes land in whatever pieces the network chose, so a line can
// split across reads and several lines can share one. Comments and
// keepalives (a line starting with a colon, an empty line) are ignored,
// CRLF reads the same as LF, and a frame this build can't read is
// skipped rather than ending a reply that was arriving fine. An error
// object in the stream is not skipped: it's the server saying the reply
// isn't coming, in its own words.
class SseParser {
  public:
    std::vector<StreamPiece> feed(const char* data, std::size_t len);
    // Whatever a final line without its newline still holds.
    std::vector<StreamPiece> finish();
    [[nodiscard]] bool saw_data() const { return saw_data_; }

  private:
    std::string carry_;
    std::string pending_;  // one event across several data lines
    bool saw_data_ = false;
};

// A completions answer that arrived as one JSON document rather than a
// stream, which some servers send whatever the request asked for.
// Answers the reply text, or nothing with `error` holding the server's
// sentence when it sent one.
std::optional<std::string> json_completion_text(const std::string& body,
                                                std::string* error = nullptr);
// The sentence inside an error body (`{"error": {"message": ...}}` and
// the flatter spellings), or empty when there isn't a readable one.
std::string error_sentence(const std::string& body);

// A new chat's title from its first prompt: the first line with real
// words in it, cut at a word rather than through one.
std::string auto_title(const std::string& prompt);
// A catalog row's one line of preview.
std::string one_line(const std::string& text);

}  // namespace chat_provider
}  // namespace api
