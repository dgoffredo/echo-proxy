#pragma once

#include "circular-buffer.h"
#include "log-intent.h"
#include "proxied-connection.h"
#include "queue.h"

#include <iosfwd>

struct Logger {
    Queue<LogIntent> work;
    std::ostream* sink;
    // TODO?
};
