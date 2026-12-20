// Catalog scale at the measured account shape, through the real client and
// a local socket. scripts/bench_catalog.sh starts the harness in its real
// mode: 499 active roots, 2,900 archived roots, and 2,008 children of one
// parent, served 500 rows a page.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <thread>
#include <sys/resource.h>
#include <mach/mach.h>

#include "../src/api/agentcloud_client.h"
#include "../src/ws_socket.h"

namespace {
double ms_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now() - start)
        .count();
}
long peak_rss_kib() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_maxrss / 1024;  // macOS reports bytes
}
long rss_mib() {
    mach_task_basic_info info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS)
        return 0;
    return static_cast<long>(info.resident_size / 1024 / 1024);
}
void no_text(void*, const char*, size_t) {}
void no_close(void*, const char*) {}
void mutate(const std::string& host) {
    const std::string url = "ws://" + host + "/ws/chat?v=1";
    ws_config wc{};
    wc.url = url.c_str();
    wc.proxy_host = "";
    wc.on_text = no_text;
    wc.on_close = no_close;
    ws_conn* conn = ws_open(&wc);
    if (conn == nullptr) std::exit(3);
    const std::string wire = R"({"sub":0,"payload":{"cmd":"mutate_fleet","title":"one changed title"}})";
    ws_send_text(conn, wire.data(), wire.size());
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ws_close(conn);
}
void report(const char* name, double ms, const api::AgentcloudClient::CatalogCost& c,
            std::size_t roots) {
    std::printf("%-18s %8.1f ms  pages=%zu wire_rows=%zu decoded=%zu held=%zu roots=%zu coverage=%s rss=%ld MiB peak_rss=%ld MiB\n",
                name, ms, c.pages, c.wire_rows, c.decoded, c.held, roots,
                c.coverage == api::fleet::Coverage::Whole ? "whole" :
                c.coverage == api::fleet::Coverage::Head ? "head" : "partial",
                rss_mib(), peak_rss_kib() / 1024);
}
}  // namespace

int main() {
    const char* port = std::getenv("HANABI_AC_LOCAL_PORT");
    if (port == nullptr || *port == '\0') return 2;
    api::agentcloud::AuthConfig cfg;
    cfg.proxy_host.clear();
    cfg.proxy_port = 0;
    cfg.mint_host = "local";
    cfg.verifier = "local";
    cfg.host = std::string("127.0.0.1:") + port;
    const std::string host = cfg.host;
    api::agentcloud::Token token;
    token.value = "local-test-token";
    token.expires_at = static_cast<int64_t>(std::time(nullptr)) + 3600;
    api::AgentcloudClient client(std::move(cfg), std::move(token));
    client.note_app_active(true);
    std::printf("sizeof(SessionSummary)=%zu bytes; rows=5407 (499 active roots, 2900 archived roots, 2008 children); page cap=500\n",
                sizeof(api::SessionSummary));

    std::printf("before catalog rss=%ld MiB\n", rss_mib());
    auto start = std::chrono::steady_clock::now();
    auto roots = client.list_sessions();
    if (!roots.ok) { std::fprintf(stderr, "%s\n", roots.error.c_str()); return 1; }
    report("cold whole walk", ms_since(start), client.catalog_cost(), roots.value.size());

    start = std::chrono::steady_clock::now();
    const auto children = client.list_subagents(20000);
    std::printf("%-18s %8.1f ms  children=%zu (same held walk)\n", "children read",
                ms_since(start), children.ok ? children.value.size() : 0);

    start = std::chrono::steady_clock::now();
    roots = client.list_sessions();
    report("unchanged head", ms_since(start), client.catalog_cost(), roots.value.size());

    mutate(host);
    start = std::chrono::steady_clock::now();
    roots = client.list_sessions();
    report("one changed row", ms_since(start), client.catalog_cost(), roots.value.size());
    return roots.ok && roots.value.size() == 3399 && children.ok &&
                   children.value.size() == 2008
               ? 0
               : 1;
}
