#include "event-loop.h"
#include "log-intent.h"
#include "proxied-connection.h"
#include "queue.h"

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstddef>
#include <vector>

namespace {

struct Fatal {
    int error; // errno
};

enum HandleEventsResult { Continue, Shutdown };

// `handle_events` is most of the logic of the event loop. When `::poll()` returns with events,
// we do things. This is a free function, but it has access to all of `EventLoop`'s data members
// and several local variables from within `EventLoop::run()`.
// `handle_events` will throw a `Fatal` if a fatal error occurs.
// `handle_events` returns whether the event loop should continue or shut down.
HandleEventsResult handle_events(
    int ready_count,
    std::vector<::pollfd>& pollfds, 
    const std::vector<Listener>& listeners,
    std::vector<ProxiedConnection*>& proxies,
    Queue<LogIntent>& logger,
    EventFd& log_complete,
    Queue<LogIntent>& log_completions,
    std::list<LogIntent>& log_intent_pool,
    EventFd& interrupted);

// Return an open socket that is bound to the specified IPv4 `address` and `port`, listening for
// new connections. Return `-errno` if an error occurs.
int listener_socket(const std::string& address, int port);

} // namespace

int EventLoop::run(const std::vector<Listener>& listeners, Queue<LogIntent>& logger) {
    int rcode = 0; // what this function will return
    std::vector<ProxiedConnection*> proxies;
    // vector<::pollfd> pollfds:
    //     - [0]: interrupted.fd()
    //     - [1]: log_complete.fd()
    //     - [2:2+listeners.size()]: each of the listening sockets, in the same order as in `listeners`
    //     - [2+listeners.size():]: by pairs, sockets for the client and server of proxied connections.
    //         - e.g. [..., client1, server1, client2, server2, client3, server3, ...]
    std::vector<::pollfd> pollfds;
    pollfds.push_back({.fd = interrupted.fd(), .events = POLLIN});
    pollfds.push_back({.fd = log_complete.fd(), .events = POLLIN});
    try {
        // Add the listener sockets.
        std::transform(listeners.begin(), listeners.end(), std::back_inserter(pollfds), [](const Listener& listener) {
            const int fd = listener_socket(listener.address, listener.port);
            if (fd < 0) {
                throw Fatal{.error = -fd};
            }
            return ::pollfd{.fd = fd, .events = POLLIN};
        });

        // Here's the event loop.
        for (;;) {
            const int timeout = -1; // forever
            const int ready_count = ::poll(pollfds.data(), pollfds.size(), timeout);
            if (ready_count == -1 && errno == EINTR) {
                continue;
            } else if (ready_count == -1) {
                throw Fatal{.error = errno};
            }
            assert(ready_count > 0);
            handle_events(ready_count, pollfds, listeners, proxies, logger, log_complete, log_completions, log_intent_pool, interrupted);
        }
    } catch (const Fatal& fatal) {
        rcode = fatal.error;
    }

    // clean up
    for (const ::pollfd& poller : pollfds) {
        int rc;
        do {
            rc = ::close(poller.fd);
        } while (rc == -1 && errno == EINTR);
    }
    // TODO: `proxies`

    return rcode;
}

namespace {

HandleEventsResult handle_events(
    // `ready_count` is the number of sockets that `::poll()` reported as having events.
    int ready_count,
    // `pollfds` are all of the `::pollfd` structs passed to `::poll()`.
    std::vector<::pollfd>& pollfds, 
    // `listeners` map listening interfaces to upstream servers.
    const std::vector<Listener>& listeners,
    // `proxies` are the state of pairs of connections: accepted client and connected server.
    std::vector<ProxiedConnection>& proxies,
    // `logger` is what we send log events to, i.e. "this data was transferred".
    Queue<LogIntent>& logger,
    // `log_complete` is how the logger thread wakes up `::poll()`.
    EventFd& log_complete,
    // `log_completions` has one element per logged message, enqueued by the logger thread.
    Queue<LogIntent>& log_completions,
    // `log_intent_pool` is a pool of used `LogIntent` that we can send to `logger`. When the
    // event loop is notified by `log_complete`, elements are popped from `log_completions`,
    // processed, and then added to `log_intent_pool`.
    std::list<LogIntent>& log_intent_pool,
    // `interrupted` is how another thread or signal handler tells us to shut down.
    EventFd& interrupted) {

    // vector<::pollfd>& pollfds:
    //     - [0]: interrupted.fd()
    //     - [1]: log_complete.fd()
    //     - [2:2+listeners.size()]: each of the listening sockets, in the same order as in `listeners`
    //     - [2+listeners.size():]: by pairs, sockets for the client and server of proxied connections.
    //         - e.g. [..., client1, server1, client2, server2, client3, server3, ...]
    
    // pollfds[0]: check `interrupted`
    assert(ready_count > 0);
    if (const int revents = pollfds[0].revents) {
        if (revents & (POLLNVAL | POLLHUP | POLLERR)) {
            throw Fatal{.error = EBADF};
        }
        assert(revents & POLLIN);
        if (const int error = interrupted.reset()) {
            throw Fatal{error};
        }
        return Shutdown;
    }

    // pollfds[1]: check `log_complete`
    assert(ready_count > 0);
    if (const int revents = pollfds[1].revents) {
        if (revents & (POLLNVAL | POLLHUP | POLLERR)) {
            throw Fatal{.error = EBADF};
        }
        assert(revents & POLLIN);
        if (const int error = log_complete.reset()) {
            throw Fatal{error};
        }

        // The logger thread finished some logging and put the results into `log_completions`.
        // Advance the relevant buffer cursors and then return the `LogIntent` objects to the
        // `log_intent_pool` for future use.
        std::list<LogIntent> logged = log_completions.pop_all();
        for (const LogIntent& intent : logged) {
            --intent.proxy->outstanding_log_intents;
            // If the `intent.proxy` is done, delete it.
            if (intent.proxy->outstanding_log_intents == 0 && intent.proxy->defunct()) {
                delete intent.proxy; // TODO: pool?
                continue;
            }
            switch (intent.direction) {
            case LogIntent::ClientToServer:
                intent.proxy->client_to_server.log_from += intent.data.total_size();
                break;
            case LogIntent::ServerToClient:
                intent.proxy->server_to_client.log_from += intent.data.total_size();
            }
            // We'll check `logger_done` later when iterating through this `ProxiedConnection`'s
            // file descriptors in `pollfds`. It might end up that, because the logger advanced
            // in the circular buffer, now we have more room in the buffer to `recv()` into.
            intent.proxy->logger_done = true;
            // If there are no I/O events ready on `proxy`, increment `ready_count` so that we
            // don't finish before we get to it.
            const auto proxy_index0 = 2 + listeners.size();
            const auto proxy_pollfd_i = proxy_index0 + intent.proxy->proxies_index * 2;
            if (pollfds[proxy_pollfd_i].revents == 0 && pollfds[proxy_pollfd_i].revents == 0) {
                ++ready_count;
            }
        }

        log_intent_pool.splice(log_intent_pool.end(), std::move(logged));

       if (--ready_count == 0) {
            return Continue;
        }
    }

    // pollfds[2:2+listeners.size()]: check `listeners`
    for (std::size_t i = 2; i < 2 + listeners.size() && ready_count; ++i) {
        ::pollfd& poller = pollfds[i];
        if (poller.revents == 0) {
            continue;
        }
        if (poller.revents & (POLLNVAL | POLLHUP | POLLERR)) {
            throw Fatal{.error = EBADF};
        }
        assert(poller.revents & POLLIN);
        // We can `accept()` without blocking. `accept()` until it would block. For each
        // accepted socket, create a `ProxiedConnection` and register its sockets.
        // TODO

        --ready_count;
    }

    // check `proxies` (proxied connections)
    // TODO
    
    return Continue;
}

int listener_socket(const std::string& address, int port) {
    ::sockaddr_in socket_address = {
        .sin_family = AF_INET,
        .sin_port = htons(port)
    };
    switch (::inet_pton(AF_INET, address.c_str(), &socket_address.sin_addr)) {
    case 1: break; // ok
    case 0: return -EINVAL; // not a valid address
    default: return -errno; // some other error
    }

    const int protocol = 0; // whatever the default is for the address family
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, protocol);
    if (fd == -1) {
        return -errno;
    }
    const auto cleanup = [&]() {
        int rc;
        do {
            rc = ::close(fd);
        } while (rc == -1 && errno == EINTR);
    };

    if (::bind(fd, reinterpret_cast<::sockaddr*>(&socket_address), sizeof socket_address) == -1) {
        cleanup();
        return -errno;
    }
    if (::listen(fd, SOMAXCONN) == -1) {
        cleanup();
        return -errno;
    }

    return fd;
}

} // namespace
