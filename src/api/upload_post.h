#pragma once

// The one POST that carries a large body, written out by hand.
//
// WHY THIS EXISTS. The message route judges a request before it reads
// one: content type, declared length, then the credential, and only
// then the body. A refusal on any of those is a complete HTTP response
// sent while the body is still the client's problem, after which the
// server is entitled to close a connection whose body it never read.
// The vendored HTTP library can't survive that shape. It adds
// `Expect: 100-continue` over 1 KiB but waits only one second for a
// status line -- authentication is network work and can easily outrun
// it -- and it reads an end-of-file during that wait as a timeout, so
// it sends the body into a closed socket anyway. A write error then
// returns at once, without ever looking for the response that explains
// the refusal. With SIGPIPE left at its default, that write didn't
// even return: dropping a file and pressing Send killed the app.
//
// Nothing else about the request was wrong. The route, the credential
// header and the app identity match the other calls to the same host,
// the body is one JSON document under a Content-Length rather than
// chunks, and the client's caps are the server's caps. The defect was
// that an early refusal, or a proxy reset, destroyed its own evidence
// on the way to killing the process. So this transport does the three
// things the library doesn't:
//
//   * it waits properly for the interim answer, and tells a timeout
//     apart from a close;
//   * it keeps reading while it writes, so a final response arriving
//     mid-body stops the write and becomes the answer;
//   * it reports how much of the body actually left, because a body
//     that never finished leaving is a message the server cannot have
//     parsed, which is what makes restoring the draft safe.
//
// Plain HTTP only, on purpose: the socket host is reached through the
// local forward proxy exactly as the other calls reach it (an absolute
// URI in the request line), or directly when no proxy is configured,
// which is how the local round-trip test runs. Anything needing TLS
// still goes through the library.

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <netdb.h>
#include <optional>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../util/no_sigpipe.h"

namespace api::upload_post {

struct Target {
    std::string host;  // bare host, optionally host:port
    std::string proxy_host;
    int proxy_port = 0;
};

struct Response {
    int status = 0;  // 0 when no final response arrived
    // The final head's fields, names lowercased. A refusal's code and the
    // app-id state the server echoed ride here rather than in the body, so
    // dropping them would leave the caller with a sentence that reads the
    // same for three different blockers.
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    std::string transport_error;
    std::size_t sent = 0;
    bool body_complete = false;
    bool cancelled = false;
};

namespace detail {

using Clock = std::chrono::steady_clock;

inline std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

struct Head {
    int status = 0;
    std::int64_t content_length = -1;
    bool chunked = false;
    std::size_t bytes = 0;  // including the blank line
    std::vector<std::pair<std::string, std::string>> headers;
};

// A response head, once the blank line is in. Nothing before that is a
// head, however much of it has arrived.
inline std::optional<Head> parse_head(const std::string& in) {
    const std::size_t end = in.find("\r\n\r\n");
    if (end == std::string::npos) return std::nullopt;
    Head head;
    head.bytes = end + 4;
    const std::size_t line_end = in.find("\r\n");
    const std::string line = in.substr(0, line_end);
    const std::size_t sp = line.find(' ');
    if (sp == std::string::npos || line.rfind("HTTP/", 0) != 0)
        return std::nullopt;
    head.status = std::atoi(line.c_str() + sp + 1);
    if (head.status <= 0) return std::nullopt;
    std::size_t at = line_end + 2;
    while (at < end) {
        const std::size_t next = in.find("\r\n", at);
        const std::string field = in.substr(at, next - at);
        at = next + 2;
        const std::size_t colon = field.find(':');
        if (colon == std::string::npos) continue;
        const std::string name = lower(field.substr(0, colon));
        std::string value = field.substr(colon + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
            value.erase(value.begin());
        head.headers.emplace_back(name, value);
        if (name == "content-length")
            head.content_length = std::atoll(value.c_str());
        else if (name == "transfer-encoding" &&
                 lower(value).find("chunked") != std::string::npos)
            head.chunked = true;
    }
    return head;
}

// The decoded body, once every chunk is in.
inline std::optional<std::string> decode_chunked(const std::string& in) {
    std::string out;
    std::size_t at = 0;
    for (;;) {
        const std::size_t eol = in.find("\r\n", at);
        if (eol == std::string::npos) return std::nullopt;
        const std::size_t size = static_cast<std::size_t>(
            std::strtoull(in.substr(at, eol - at).c_str(), nullptr, 16));
        at = eol + 2;
        if (size == 0) return out;
        if (in.size() < at + size + 2) return std::nullopt;
        out.append(in, at, size);
        at += size + 2;
    }
}

inline std::pair<std::string, int> split_host(const std::string& host,
                                              int fallback_port) {
    if (!host.empty() && host.front() == '[') {
        const std::size_t close = host.find(']');
        if (close != std::string::npos && close + 1 < host.size() &&
            host[close + 1] == ':')
            return {host.substr(1, close - 1),
                    std::atoi(host.c_str() + close + 2)};
        return {host.substr(1, close == std::string::npos ? close : close - 1),
                fallback_port};
    }
    const std::size_t colon = host.rfind(':');
    if (colon != std::string::npos &&
        host.find(':') == colon && colon + 1 < host.size())
        return {host.substr(0, colon), std::atoi(host.c_str() + colon + 1)};
    return {host, fallback_port};
}

inline int connect_to(const std::string& host, int port, std::string* error) {
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    addrinfo* found = nullptr;
    const std::string service = std::to_string(port);
    if (::getaddrinfo(host.c_str(), service.c_str(), &hints, &found) != 0 ||
        found == nullptr) {
        *error = "could not resolve " + host;
        return -1;
    }
    int fd = -1;
    for (addrinfo* at = found; at != nullptr && fd < 0; at = at->ai_next) {
        const int candidate = ::socket(at->ai_family, at->ai_socktype, at->ai_protocol);
        if (candidate < 0) continue;
        hanabi::net::no_sigpipe_on(candidate);
        ::fcntl(candidate, F_SETFL, ::fcntl(candidate, F_GETFL, 0) | O_NONBLOCK);
        if (::connect(candidate, at->ai_addr, at->ai_addrlen) != 0) {
            if (errno != EINPROGRESS) {
                ::close(candidate);
                continue;
            }
            pollfd p{candidate, POLLOUT, 0};
            int so_error = 0;
            socklen_t len = sizeof(so_error);
            if (::poll(&p, 1, 5000) <= 0 ||
                ::getsockopt(candidate, SOL_SOCKET, SO_ERROR, &so_error, &len) != 0 ||
                so_error != 0) {
                ::close(candidate);
                continue;
            }
        }
        fd = candidate;
    }
    ::freeaddrinfo(found);
    if (fd < 0) *error = "could not connect to " + host;
    return fd;
}

// One connection's reading side. `closed` means the peer is gone -- an
// end of file or a reset -- which is a different fact from "nothing
// arrived yet", and telling them apart is most of this file.
struct Wire {
    int fd = -1;
    std::string in;
    bool closed = false;
    std::string close_error;

    ~Wire() {
        if (fd >= 0) ::close(fd);
    }

    // Waits up to `ms` for readability and/or writability.
    int wait(bool want_write, int ms) {
        pollfd p{fd, static_cast<short>(POLLIN | (want_write ? POLLOUT : 0)), 0};
        if (::poll(&p, 1, ms) <= 0) return 0;
        return p.revents;
    }
    void drain() {
        char buf[16384];
        for (;;) {
            const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n > 0) {
                in.append(buf, static_cast<std::size_t>(n));
                continue;
            }
            if (n == 0) {
                closed = true;
                close_error = "the connection closed";
            } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                closed = true;
                close_error = std::string("the connection ended (") +
                              std::strerror(errno) + ")";
            }
            return;
        }
    }
    // The final head in hand, consuming any interim 100 on the way.
    std::optional<Head> final_head(bool* saw_continue) {
        for (;;) {
            auto head = parse_head(in);
            if (!head) return std::nullopt;
            if (head->status != 100) return head;
            *saw_continue = true;
            in.erase(0, head->bytes);
        }
    }
};

inline int ms_until(Clock::time_point deadline) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                          deadline - Clock::now())
                          .count();
    return left <= 0 ? 0 : static_cast<int>(std::min<std::int64_t>(left, 1000));
}

}  // namespace detail

// POSTs one JSON body. `progress` runs after each chunk leaves and
// answers false to cancel. The interim wait is generous because the
// server authenticates before it reads; a peer that ignores Expect
// altogether costs that wait once, and then the body goes anyway.
inline Response post_json(
    const Target& target, const std::string& path,
    const std::vector<std::pair<std::string, std::string>>& headers,
    const std::string& body,
    const std::function<bool(std::size_t, std::size_t)>& progress,
    int expect_wait_ms = 8000) {
    using namespace detail;
    Response out;
    const bool proxied = !target.proxy_host.empty() && target.proxy_port > 0;
    const auto [host, port] = split_host(target.host, 80);
    std::string error;
    Wire wire;
    wire.fd = proxied ? connect_to(target.proxy_host, target.proxy_port, &error)
                      : connect_to(host, port, &error);
    if (wire.fd < 0) {
        out.transport_error = error;
        return out;
    }

    const bool expect = body.size() >= 1024;
    std::string head = "POST " +
                       (proxied ? "http://" + target.host + path : path) +
                       " HTTP/1.1\r\nHost: " + target.host +
                       "\r\nAccept: application/json\r\n"
                       "Content-Type: application/json\r\nContent-Length: " +
                       std::to_string(body.size()) + "\r\n";
    if (expect) head += "Expect: 100-continue\r\n";
    for (const auto& [name, value] : headers) {
        std::string clean;
        for (const char c : value)
            if (c != '\r' && c != '\n') clean.push_back(c);
        head += name + ": " + clean + "\r\n";
    }
    head += "Connection: close\r\n\r\n";

    // Writes as much of `data` as the socket takes before `deadline`,
    // reading whatever arrives meanwhile. Answers the bytes that left.
    const auto write_some = [&](const char* data, std::size_t size,
                                Clock::time_point deadline) {
        std::size_t sent = 0;
        while (sent < size && !wire.closed && Clock::now() < deadline) {
            const int ready = wire.wait(true, ms_until(deadline));
            if (ready & (POLLIN | POLLHUP | POLLERR)) wire.drain();
            if (!(ready & POLLOUT) || wire.closed) continue;
            const ssize_t n = ::send(wire.fd, data + sent, size - sent, 0);
            if (n > 0) {
                sent += static_cast<std::size_t>(n);
            } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
                       errno != EINTR) {
                wire.closed = true;
                wire.close_error = std::string("the connection closed during the upload (") +
                                   std::strerror(errno) + ")";
            }
        }
        return sent;
    };

    if (write_some(head.data(), head.size(),
                   Clock::now() + std::chrono::seconds(30)) < head.size()) {
        out.transport_error = wire.closed ? wire.close_error
                                          : "the upload timed out before it started";
        return out;
    }

    bool saw_continue = false;
    std::optional<Head> final;
    if (expect && !wire.closed) {
        const auto deadline =
            Clock::now() + std::chrono::milliseconds(expect_wait_ms);
        while (Clock::now() < deadline && !wire.closed && !saw_continue &&
               !(final = wire.final_head(&saw_continue))) {
            if (wire.wait(false, ms_until(deadline)) & (POLLIN | POLLHUP | POLLERR))
                wire.drain();
        }
        if (!final) final = wire.final_head(&saw_continue);
    }

    // The body, unless the server already answered or already left. A
    // final response landing mid-body stops the write: those bytes
    // could only turn a graceful close into a reset.
    std::size_t sent = 0;
    auto idle_deadline = Clock::now() + std::chrono::seconds(120);
    while (!final && !wire.closed && sent < body.size()) {
        if (Clock::now() >= idle_deadline) break;
        const std::size_t chunk = std::min<std::size_t>(16384, body.size() - sent);
        const std::size_t wrote =
            write_some(body.data() + sent, chunk, idle_deadline);
        if (wrote > 0) {
            sent += wrote;
            idle_deadline = Clock::now() + std::chrono::seconds(120);
            if (progress && !progress(sent, body.size())) {
                out.sent = sent;
                out.cancelled = true;
                return out;
            }
        }
        if (wrote < chunk && !wire.closed) break;  // the idle deadline
        final = wire.final_head(&saw_continue);
    }
    out.sent = sent;
    out.body_complete = sent == body.size();

    // Whatever is still coming. A response already in hand only needs
    // its body; without one, this wait is the server doing its work.
    idle_deadline = Clock::now() + std::chrono::seconds(120);
    for (;;) {
        if (!final) final = wire.final_head(&saw_continue);
        if (final) {
            out.headers = final->headers;
            const std::string rest = wire.in.substr(final->bytes);
            if (final->chunked) {
                if (auto decoded = decode_chunked(rest)) {
                    out.status = final->status;
                    out.body = *decoded;
                    return out;
                }
            } else if (final->content_length >= 0) {
                if (static_cast<std::int64_t>(rest.size()) >= final->content_length) {
                    out.status = final->status;
                    out.body = rest.substr(
                        0, static_cast<std::size_t>(final->content_length));
                    return out;
                }
            } else if (wire.closed) {
                out.status = final->status;
                out.body = rest;
                return out;
            }
            if (wire.closed) break;  // a body cut short is no answer
        } else if (wire.closed) {
            break;
        }
        if (Clock::now() >= idle_deadline) break;
        if (wire.wait(false, ms_until(idle_deadline)) & (POLLIN | POLLHUP | POLLERR)) {
            const std::size_t before = wire.in.size();
            wire.drain();
            if (wire.in.size() != before)
                idle_deadline = Clock::now() + std::chrono::seconds(120);
        }
    }
    out.transport_error =
        wire.closed ? wire.close_error : "the upload timed out waiting for an answer";
    return out;
}

// One field off a response, by its lowercased name, or nothing.
inline std::string header_value(const Response& response, const char* name) {
    for (const auto& [key, value] : response.headers)
        if (key == name) return value;
    return {};
}

}  // namespace api::upload_post
