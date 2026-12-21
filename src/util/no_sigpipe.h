#pragma once

// A closed peer must never kill the app.
//
// The default disposition of SIGPIPE is termination, and process state
// is the whole of it: one send() into a socket the other end has closed
// ends the process before any error handling runs. That is how a file
// drop followed by Send took hanabi down -- the upload connection closed
// during the body write, and the next chunk killed the app instead of
// returning EPIPE to code that already knew how to say the upload had
// failed.
//
// Two layers, because each covers what the other can't. Ignoring the
// signal at startup covers every descriptor this process writes to,
// pipes to children included. SO_NOSIGPIPE on each socket we make keeps
// the write itself returning EPIPE even if something later restores the
// disposition. The sockets here come from the vendored HTTP library,
// which hands callers a socket-options hook for exactly this, so no
// vendored code changes. The session socket is the platform's own
// (ws_socket.mm) and never exposes a descriptor.

#include <csignal>
#include <sys/socket.h>

namespace hanabi::net {

inline void ignore_sigpipe() { std::signal(SIGPIPE, SIG_IGN); }

inline void no_sigpipe_on(int fd) {
#ifdef SO_NOSIGPIPE
    const int on = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#else
    (void)fd;
#endif
}

// Every HTTP client this app builds goes through here before its first
// request, so the socket it is about to make carries the option.
template <typename Client>
inline void no_sigpipe(Client& client) {
    client.set_socket_options([](int fd) { no_sigpipe_on(fd); });
}

}  // namespace hanabi::net
