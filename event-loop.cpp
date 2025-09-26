#include "event-loop.h"
#include "circular-buffer.h"
#include "log-intent.h"
#include "proxied-connection.h"
#include "queue.h"

#include <arpa/inet.h>
#include <asm-generic/errno.h>
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <vector>

#ifdef NDEBUG
constexpr bool debugging = false;
#else
constexpr bool debugging = true;
#endif

#define DEBUG if constexpr (debugging) std::cerr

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
    ProxiedConnection*& proxy_pool,
    EventFd& interrupted);

// Return an open socket that is bound to the specified IPv4 `address` and `port`, listening for
// new connections. Return `-errno` if an error occurs.
int listener_socket(const std::string& address, int port);

template <typename Vectory>
void remove_n(Vectory& vec, std::size_t i, std::size_t n);

// `MessageHeader` is a `::msghdr` together with its `::iovec[]`. This is what we pass to
// `::sendmsg` or `::recvmsg`. This is the POSIX version of `CircularBuffer::View`.
struct MessageHeader {
    ::msghdr header;
    ::iovec buffers[2];

    explicit MessageHeader(CircularBuffer::View view);
};

} // namespace

// TODO: put this somewhere else
namespace posix {

void close(int fd) {
    int rc;
    do {
        rc = ::close(fd);
    } while (rc == -1 && errno == EINTR);
}

// Receive bytes from `socket` into `view`.
// Return the number of bytes received if data was received.
// Return zero if the socket is shut down.
// Return `-errno` if an error occurs.
ssize_t recvmsg(int socket, CircularBuffer::View view) {
    MessageHeader header{view};
    const int flags = 0;
    int rc;
    do {
        rc = ::recvmsg(socket, &header.header, flags);
    } while (rc == -1 && errno == EINTR);

    if (rc == -1) {
        return -errno;
    }
    return rc;
}

// Send bytes to the `socket` from the `view`.
// Return the number of bytes sent on success.
// Return `errno` if an error occurs.
ssize_t sendmsg(int socket, CircularBuffer::View view) {
    const MessageHeader header{view};
    const int flags = MSG_NOSIGNAL;
    int rc;
    do {
        rc = ::sendmsg(socket, &header.header, flags);
    } while (rc == -1 && errno == EINTR);

    if (rc == -1) {
        return -errno;
    }
    return rc;
}

} // namespace posix

EventLoop::~EventLoop() {
    // Destroy the pool of free `ProxiedConnection`s.
    for (ProxiedConnection *it = proxy_pool, *to_delete; it;) {
        to_delete = it;
        it = it->free_list_next;
        delete to_delete;
    }

    // TODO: other stuff, no doubt
}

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
            if (Shutdown == handle_events(ready_count, pollfds, listeners, proxies, logger, log_complete, log_completions, log_intent_pool, proxy_pool, interrupted)) {
                break;
            }
        }
    } catch (const Fatal& fatal) {
        rcode = fatal.error;
    }

    //  TODO: If we're not shutting down, there's a race with the logger.
    //  Well, it doesn't have to be. If we keep the proxies and the listeners as data members
    //  (instead of on the stack), then whoever called `run` can deal with making sure that the
    //  logger and the `EventLoop` are destroyed in a sensible order.

    // clean up file descriptors
    for (const ::pollfd& poller : pollfds) {
        int rc;
        do {
            rc = ::close(poller.fd);
        } while (rc == -1 && errno == EINTR);
    }
    // TODO: clean up `log_completions`
    // TODO: clean up `log_intent_pool`
    // TODO: clean up `proxies`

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
    std::vector<ProxiedConnection*>& proxies,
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
    // `proxy_pool` is a forward list of free `ProxiedConnection` objects.
    ProxiedConnection*& proxy_pool,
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
            --intent.proxy->state.outstanding_log_intents;
            // If the `intent.proxy` is done, add it to the free list.
            if (intent.proxy->state.outstanding_log_intents == 0 && intent.proxy->state.defunct) {
                intent.proxy->free_list_next = proxy_pool;
                proxy_pool = intent.proxy;
                continue;
            }
            switch (intent.direction) {
            case LogIntent::ClientToServer:
                intent.proxy->client_to_server.log_from += intent.data.total_size();
                break;
            case LogIntent::ServerToClient:
                intent.proxy->server_to_client.log_from += intent.data.total_size();
            }

            const auto proxy_index0 = 2 + listeners.size();
            const auto proxy_pollfd_i = proxy_index0 + intent.proxy->state.proxies_index * 2;
            constexpr short logger_done = POLLHUP;
            // We'll check the `logger_done` bit later when iterating through this `ProxiedConnection`'s
            // file descriptors in `pollfds`. It might end up that, because the logger advanced
            // in the circular buffer, now we have more room in the buffer to `recv()` into.
            ::pollfd& server = pollfds[proxy_pollfd_i + 1];
            server.events |= logger_done;
            // If there are no I/O events ready on `proxy`, increment `ready_count` so that we
            // don't finish before we get to it.
            if (pollfds[proxy_pollfd_i].revents == 0 && pollfds[proxy_pollfd_i + 1].revents == 0) {
                ++ready_count;
            }
        }

        log_intent_pool.splice(log_intent_pool.end(), logged);

       if (--ready_count == 0) {
            return Continue;
        }
    }

    // pollfds[2:2+listeners.size()]: check `listeners`
    for (std::size_t i = 2; i < 2 + listeners.size(); ++i) {
        ::pollfd& poller = pollfds[i];
        if (poller.revents == 0) {
            continue;
        }
        if (poller.revents & (POLLNVAL | POLLHUP | POLLERR)) {
            throw Fatal{.error = EBADF};
        }
        assert(poller.revents & POLLIN);

        // We can `accept()` without blocking. Keep `accept()`ing until it would block. For each
        // accepted socket, connect to the upstream server, create a `ProxiedConnection`, and
        // register its sockets.
        for (;;) {
            ::sockaddr_in client_address;
            ::socklen_t address_length = sizeof client_address;
            int client_fd = ::accept(poller.fd, (::sockaddr*)&client_address, &address_length);
            if (client_fd == -1) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break; // no more `accept`
                } else if (errno == EINTR) {
                    continue; // can this even happen with a nonblocking listening socket?
                } else {
                    throw Fatal{.error=errno};
                }
            }

            // Set the client socket to non-blocking.
            int flags = ::fcntl(client_fd, F_GETFL, 0);
            ::fcntl(client_fd, F_SETFL, flags | O_NONBLOCK);

            // Connect to the upstream server.
            const Listener& listener = listeners[i - 2];
            sockaddr_in server_address;
            server_address.sin_family = AF_INET;
            server_address.sin_port = htons(listener.upstream_port);
            int rc = ::inet_pton(AF_INET, listener.upstream_address.c_str(), &server_address.sin_addr);
            // AF_INET is valid, so that rules out the only possible errno (rc is not -1).
            // `upstream_address` is valid, because we checked it already (rc is not 0).
            // The only remaining possibility is success (rc is 1).
            assert(rc == 1);

            const int protocol = 0; // whatever the default is for the address family
            const int server_fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, protocol);
            if (server_fd == -1) {
                // This is probably fatal, but let's treat it the same as a connection failure.
                posix::close(client_fd);
                continue;
            }
            rc = ::connect(server_fd, (sockaddr*)&server_address, sizeof server_address);
            bool connected;
            if (rc == 0) {
                connected = true; // connection established immediately
            } else {
                assert(rc == -1);
                if (errno != EINPROGRESS && errno != EINTR) {
                    // an error occurred
                    // TODO: log?
                    posix::close(server_fd);
                    posix::close(client_fd);
                    continue;
                }
                connected = false; // connection will proceed asynchronously
            }

            // Create a `ProxiedConnection` and register its file descriptors in `pollfds`.
            ProxiedConnection* proxy = proxy_pool;
            if (proxy) {
                proxy_pool = proxy->free_list_next;
            } else {
                proxy = new ProxiedConnection;
            }

            proxies.push_back(proxy);

            // set `proxy->client_address`
            // "<ip>..."
            const char* const result = ::inet_ntop(AF_INET, &client_address.sin_addr, proxy->client_address, sizeof client_address);
            // Can't fail: the address is valid and the destination buffer is large enough.
            assert(result == proxy->client_address);
            // "...:<port>"
            const std::size_t ip_length = std::strlen(proxy->client_address);
            std::snprintf(proxy->client_address + ip_length, sizeof proxy->client_address -  ip_length, ":%hu", ntohs(client_address.sin_port));

            // set `proxy->server_interface`
            // "<ip>:<port>"
            std::snprintf(proxy->server_interface, sizeof proxy->server_interface, "%s:%hu", listener.upstream_address.c_str(), listener.upstream_port);

            // set `proxy->state`
            proxy->state.server_connected = connected;
            proxy->state.proxies_index = proxies.size() - 1; // we were `.push_back`'d
            proxy->state.defunct = false;
            proxy->state.outstanding_log_intents = 0;

            // Register `proxy`'s file descriptors with `pollfds`.
            // The order is client first, server second.
            pollfds.push_back(::pollfd{
                .fd = client_fd,
                .events = POLLIN // to recv, for then sending to server
            });
            pollfds.push_back(::pollfd{
                .fd = server_fd,
                .events = short(connected ?
                    POLLIN // to recv, for sending to client
                  : POLLOUT) // to connect
            });
        }

       if (--ready_count == 0) {
            return Continue;
        }
    }

    // The loop below might want to send some `LogIntent` objects to the `logger`.
    // Collect them here and then enqueue the lot all at once afterward.
    std::list<LogIntent> messagesToLog;

    // [2+listeners.size():]: check `proxies` (proxied connections)
    for (std::size_t i = listeners.size() + 2; i < pollfds.size();) {
        ::pollfd& client = pollfds[i];
        ::pollfd& server =  pollfds[i+1];

        // TODO: ah, we have to look at `proxy `
        // It would be nice if we could somehow utilize `revents` without confusion.
        // We could probably use the most significant bit of `revents`, but it wouldn't
        // technicallty be portable...
        // We could set some otherwise unused bit on `events`, though...
        // Awkward, but could work:
        constexpr short logger_done = POLLHUP;
        if (client.revents == 0 && server.revents == 0 && (server.events & logger_done) == 0) {
            continue; // nothing to see
        }
        // TODO: Clear the `logger_done` bit in `server.events`, or depend on the `.events`
        // logic later on to effectively do that.

        const std::size_t proxy_i = (i - (listeners.size() + 2)) / 2;
        ProxiedConnection* const proxy = proxies[proxy_i];
        // Handle `client.revents`
        if (client.revents & POLLERR || client.revents & POLLHUP || client.revents & POLLNVAL) {
            // Client is gone, or invalid, or otherwise inaccessible.
            DEBUG << "Connection [" << proxy->client_address << " <-> " << proxy->server_interface << "] is done.\n";
            posix::close(client.fd);
            posix::close(server.fd);
            remove_n(proxies, i, 1);
            remove_n(pollfds, i, 2);
            if (proxies.size() != proxy_i) {
                // We moved the back of `proxies` into the slot previously occupied by `proxy`.
                // We need to update the bookkeeping of the `ProxiedConnection` whose pointer
                // was moved.
                // Also, don't increment `i`. We'll visit the moved proxy next time around the loop.
                proxies[proxy_i]->state.proxies_index = proxy_i;
                continue;
            }
            break;
        }
        if (client.revents & POLLIN) {
            // TODO: recvmsg into proxy->client_to_server.room_to_recv_into()
            const int rc = posix::recvmsg(client.fd, proxy->client_to_server.room_to_recv_into());
            if (rc < 1) {
                // TODO: shut things down, as above. We'll go around the loop again or break.
            }
            // otherwise...
            proxy->client_to_server.recv_into += rc;
        }
        if (client.revents & POLLOUT) {
            // TODO: sendmsg from proxy->server_to_client.room_to_send_from()
            const int rc = posix::sendmsg(client.fd, proxy->server_to_client.room_to_send_from());
            if (rc < 0) {
                // TODO: shut things down, as above. We'll go around the loop again or break.
            }
            // otherwise...
            proxy->server_to_client.send_from += rc;
            // We sent some data that we have previously received. Time to log it.
            ++proxy->state.outstanding_log_intents;
            messagesToLog.push_back(LogIntent{
                .direction = LogIntent::ServerToClient,
                .proxy = proxy,
                .data = TODO,
                .event_loop = TODO
            });
            // TODO: enqueue a `LogIntent` onto `logger`
            // - actually, probably better to build a `std::list<LogIntent>` and then send it
            //   all at once at the end of `handle_events`.
            // - make sure that we don't return early without doing that.
        }

        // TODO: These two cases are the same -- factor it out once you've written the client case.
        // ::pollfd& me
        // CircularBuffer& from_me
        // CircularBuffer& to_me

        // Handle `server.revents`
        // TODO: Actually, special case if the server is not yet connected and POLLOUT.
        if (server.revents & POLLERR || client.revents & POLLHUP || client.revents & POLLNVAL) {
            // Server is gone, or invalid, or otherwise inaccessible.
            // TODO: shut down the whole `ProxiedConnection`
        }
        if (server.revents & POLLIN) {
            // TODO: recvmsg
        }
        if (server.revents & POLLOUT) {
            // TODO: sendmsg
        }

        // TODO: the following two TODOs probably can also be factored into a function called twice.

        // TODO: set `client.events`
        // - If `proxy->client_to_server.room_to_recv_into()` is nonempty, POLLIN
        // - If `proxy->server_to_client.room_to_send_from()` is nonempty, POLLOUT
        // TODO: set `server.events`
        // - If `proxy->server_to_client.room_to_recv_into()` is nonempty, POLLIN
        // - If `proxy->client_to_server.room_to_send_from()` is nonempty, POLLOUT

        i += 2;
    }

    if (!messagesToLog.empty()) {
        logger.push(messagesToLog);
    }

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

    if (::bind(fd, reinterpret_cast<::sockaddr*>(&socket_address), sizeof socket_address) == -1) {
        posix::close(fd);
        return -errno;
    }
    if (::listen(fd, SOMAXCONN) == -1) {
        posix::close(fd);
        return -errno;
    }

    return fd;
}

template <typename Vectory>
void remove_n(Vectory& vec, std::size_t i, std::size_t n) {
    const auto begin = std::begin(vec);
    const auto end = std::end(vec);
    const std::size_t size = end - begin;
    if (i + n != size) {
        std::move(end - n, end, begin + i);
    }
    vec.resize(size - n);
}

MessageHeader::MessageHeader(CircularBuffer::View view) {
    for (std::size_t i = 0; i < view.count; ++i) {
        const std::span<char> span = view.spans[i];
        buffers[i] = ::iovec{
            .iov_base = span.data(),
            .iov_len = span.size()
        };
    }
    header = ::msghdr{
       .msg_name = nullptr,
       .msg_namelen = 0,
       .msg_iov = buffers,
       .msg_iovlen = view.count
    };
}

} // namespace
