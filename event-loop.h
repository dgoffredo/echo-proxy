#pragma once

#include "event-fd.h"
#include "log-intent.h"
#include "proxied-connection.h"
#include "queue.h"

#include <list>
#include <string>
#include <vector>

struct Listener {
    // Accept connections on <address>:<port> (e.g. 0.0.0.0:8080) and for each establish a
    // connection to <upstream_address>:<upstream_port> (e.g. 127.0.0.1:1337), and then forward
    // data between the two connections.
    std::string address;
    std::uint16_t port;
    std::string upstream_address;
    std::uint16_t upstream_port;
};

class EventLoop {
    EventFd log_complete;
    Queue<LogIntent> log_completions;
    std::list<LogIntent> log_intent_pool;
    ProxiedConnection *proxy_pool = nullptr;
    EventFd interrupted;

 public:
  // Shutdown all connections and close all files.
  ~EventLoop();

  // Start listening on the specified `listeners`, accept connections, for each accepted
  // connection establish a connection to the corresponding configured upstream and transfer
  // data between the paired connections. Log transferred data to the specified `logger`. Return
  // zero when `interrupt` is called, or return `errno` if an error occurs.
  // The behavior is undefined if `run` has been invoked previously.
  int run(const std::vector<Listener>& listeners, Queue<LogIntent>& logger);

  // Make the current or next call to `run` return zero. Return zero on success or `errno` if an
  // error occurs.
  // The behavior is undefined if the logger thread is still running when `interrupt` is called.
  int interrupt();

  // Notify this event loop (namely a thread currently executing `run`) that the specified
  // `completed` log intents were logged. The elements of `completed` will be spliced out of the
  // list. Return zero on success or `errno` if an error occurs.
  int logged(std::list<LogIntent>& completed);
};

inline
int EventLoop::interrupt() {
    return interrupted.notify();
}

inline
int EventLoop::logged(std::list<LogIntent>& completed) {
    log_completions.push(completed);
    return log_complete.notify();
}
