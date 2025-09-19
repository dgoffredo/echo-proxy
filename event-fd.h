#pragma once

class EventFd {
    // On Linux, `fds[0]` is an `eventfd(...)` and `fds[1]` is unused.
    // On other platforms, `fds` is a `pipe()`.
    int fds[2];

 public:
    // Initialize this object. On success, subsequent calls to `fd()` will return a file
    // descriptor whose value is non-negative. On failure, subsequent calls to `fd()` will
    // return `-errno`, where `errno` is the error that occurred during initialization.
    EventFd();

    // Close the file(s) managed by this object.
    ~EventFd();

    // Return a file descriptor that can be polled for readability, e.g. `poll()`'s `POLLIN`.
    // When the returned file descriptor is ready for reading, `.recv()` can be called on this
    // object and it will not block.
    // If this object failed to initialize, then return `-errno`, where `errno` is the error
    // that occurred during initialization.
    int fd() const;

    // Write a nonzero value to the event. Return zero on success, or `errno` if an error
    // occurs.
    int notify() const;

    // Read the value of the event. Return zero on success, or `errno` if an error occurs. Note
    // that `reset()` might block if `fd()` is not ready for reading.
    int reset() const;
};

inline int EventFd::fd() const {
    return fds[0];
}
