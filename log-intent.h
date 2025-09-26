#pragma once

#include "circular-buffer.h"

#include <string>

class EventLoop;
struct ProxiedConnection;

struct LogIntent {
    enum { ClientToServer, ServerToClient } direction;
    // TODO: repeat the addresses here?
    ProxiedConnection* proxy;
    CircularBuffer::View data;
    // for notifying that we logged it, and for returning this `LogIntent` to the pool
    EventLoop* event_loop; // TODO: assume one event loop only?
    // TODO: Could indicate "this is shutdown" via empty `data`
};