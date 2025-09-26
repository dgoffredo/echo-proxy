#pragma once

#include "circular-buffer.h"

#include <cstdint>
#include <string>

struct ProxiedConnection {
    // When this `ProxiedConnection` is "done," i.e. `defunct == true` (both sockets are closed)
    // and `outstanding_log_intents == 0`, instead of destroying it we add it to a pool.
    // When that happens, `free_list_next` is the next pointer in the pool's free list.
    union {
        ProxiedConnection* free_list_next;
        struct {
            std::int32_t proxies_index : 30;
            bool defunct : 1; // connections are done
            bool server_connected : 1; // starts false, but once true always true
            std::int32_t outstanding_log_intents;
        } state;
    };

    CircularBuffer client_to_server;
    CircularBuffer server_to_client;
    // The max size of an "ipv4:port" would  be 255.255.255.255:65535 -> 21 chars + 1 for the
    // null terminator, so that's how large `client_address` and `server_interface` are.
    char client_address[21+1]; // ipv4:port, e.g. "127.0.0.1:23445"
    char server_interface[21+1]; // e.g. "0.0.0.0:8080"
};
