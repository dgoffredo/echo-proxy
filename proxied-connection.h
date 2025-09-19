#pragma once

#include "circular-buffer.h"

#include <cstdint>
#include <string>

struct ProxiedConnection {
    std::int32_t proxies_index: 31;
    bool server_connected: 1; // always `true` once connected
    std::int32_t outstanding_log_intents: 31;
    bool logger_done: 1; // the logger finished logging a message that we sent to it.
    CircularBuffer client_to_server;
    CircularBuffer server_to_client;
    std::string client_address; // ipv4:port, e.g. "127.0.0.1:23445"
    std::string server_interface; // e.g. "0.0.0.0:8080"
    
    bool defunct() const {
        return proxies_index == -1;
    }
};
