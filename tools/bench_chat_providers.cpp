// What a local chat store costs the app, at a size a person actually has.
//
// Twenty-three chats, one of them a thousand messages and the rest two
// hundred, every message about 1.5 KB of markdown-ish words: roughly ten
// megabytes of JSON, which is the shape `make muse` imports. The jobs are
// the ones the app really runs -- the catalog read behind every poll and
// every catalog snapshot, the model picker (which asks on every frame it
// stands open), New Chat (which runs on the frame thread), and opening the
// long chat.
//
// Thread CPU, not wall clock, for the reason docs/perf/TRANSCRIPT.md gives:
// a shared Mac's wall clock measures the neighbours. Each job prints its
// median, and the store is rebuilt from scratch so two binaries measure
// the same bytes.

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "../src/api/chat_providers.h"

namespace fs = std::filesystem;
using namespace api;

namespace {

double thread_ms() {
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

struct Primary : Client {
    Result<std::vector<SessionSummary>> list_sessions() override {
        return Result<std::vector<SessionSummary>>::success({});
    }
    Result<Session> get_session(const std::string& id) override {
        Session out;
        out.summary.id = id;
        return Result<Session>::success(out);
    }
    std::string backend_label() const override { return "mock"; }
};

std::string words(int seed, std::size_t about) {
    static const char* parts[] = {
        "The ledger reconciles against the noon cutoff, and the late rows "
        "land below the total rather than changing it. ",
        "- north field counted\\n- south field counted\\n",
        "Every pallet was weighed once, the duplicate reading is dropped, "
        "and the south field agrees with the sheet. ",
        "| Field | Total |\\n|---|---:|\\n| North | 412 |\\n"};
    std::string out;
    int at = seed;
    while (out.size() < about) out += parts[(at++ & 3)];
    return out;
}

void write_chat(const fs::path& dir, const std::string& chat, int messages,
                int seed) {
    std::ofstream out(dir / (chat + ".json"), std::ios::binary);
    out << "{\"version\":1,\"provider\":\"muse\",\"chat\":\"" << chat
        << "\",\"title\":\"Chat " << chat
        << "\",\"title_is_human\":false,\"model\":\"muse-spark\","
           "\"created_at\":1781500000,\"updated_at\":1781520000,"
           "\"archived\":false,\"next_seq\":"
        << messages + 1 << ",\"preview\":\"the last words\",\"messages\":[";
    for (int i = 1; i <= messages; ++i) {
        if (i > 1) out << ",";
        out << "{\"id\":" << i << ",\"role\":\""
            << (i % 2 ? "user" : "assistant") << "\",\"text\":\""
            << words(seed + i, 1500)
            << "\",\"created_at\":1781500000,\"local_id\":\"\","
               "\"complete\":true}";
    }
    out << "]}\n";
}

template <typename F>
double median_ms(int runs, F&& job) {
    std::vector<double> took;
    for (int i = 0; i < runs; ++i) {
        const double began = thread_ms();
        job();
        took.push_back(thread_ms() - began);
    }
    std::sort(took.begin(), took.end());
    return took[took.size() / 2];
}

}  // namespace

int main() {
    const fs::path store = fs::temp_directory_path() / "hanabi-provider-bench";
    fs::remove_all(store);
    const fs::path dir = store / "muse";
    fs::create_directories(dir);
    write_chat(dir, "muse-main", 1000, 0);
    for (int i = 1; i <= 22; ++i)
        write_chat(dir, "muse-chat" + std::to_string(i), 200, i);
    std::uintmax_t bytes = 0;
    for (const auto& entry : fs::directory_iterator(dir))
        bytes += fs::file_size(entry.path());
    std::printf("store: 23 chats, %.1f MB\n", bytes / 1e6);

    ChatProvider muse;
    muse.id = "muse";
    muse.name = "Muse";
    muse.base_url = "http://127.0.0.1:1/v1";
    muse.model = "muse-spark";
    muse.models = {"muse-spark"};
    auto client =
        with_chat_providers(std::make_unique<Primary>(), {muse}, store);
    const std::string main_id = "cp4_muse_muse-main";

    std::size_t rows = 0;
    const double first = median_ms(1, [&] {
        rows = client->list_sessions().value.size();
    });
    std::printf("catalog, first read        %8.3f ms  (%zu rows)\n", first,
                rows);
    std::printf("catalog, again (a poll)    %8.3f ms\n", median_ms(9, [&] {
                    rows = client->list_sessions().value.size();
                }));
    std::size_t models = 0;
    std::printf("model picker, one frame    %8.3f ms\n", median_ms(9, [&] {
                    models = client->provider_chat_models(main_id).size();
                }));
    (void)models;
    std::printf("new chat (frame thread)    %8.3f ms\n", median_ms(9, [&] {
                    (void)client->create_provider_chat("muse");
                }));
    std::size_t messages = 0;
    std::printf("open the long chat         %8.3f ms\n", median_ms(9, [&] {
                    messages = client->get_session(main_id).value.messages.size();
                }));
    std::printf("local change check         %8.3f ms\n", median_ms(99, [&] {
                    (void)client->local_store_changes();
                }));
    if (rows < 23 || messages != 1000) {
        std::printf("bench fixture didn't read back (%zu rows, %zu messages)\n",
                    rows, messages);
        return 1;
    }
    fs::remove_all(store);
    return 0;
}
