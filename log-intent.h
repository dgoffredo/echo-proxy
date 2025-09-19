#pragma once

#include "circular-buffer.h"

#include <string>

class EventLoop;
struct ProxiedConnection;

struct LogIntent {
    std::string client_address; // ipv4:port, e.g. "127.0.0.1:23445"
    std::string server_interface; // e.g. "0.0.0.0:8080"
    enum { ClientToServer, ServerToClient } direction;
    CircularBuffer::View data;
    // for notifying that we logged it, and for returning this `LogIntent` to the pool
    EventLoop* event_loop;
    // so the event loop knows which proxied connection we logged
    ProxiedConnection* proxy;
    // TODO: Could indicate "this is shutdown" via empty `data`, or maybe a null `event_loop`.
};