#include "event-fd.h"

#include <sys/eventfd.h>
#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <cstdint>
 
EventFd::EventFd() {
    const int initial_value = 0;
    const int flags = 0;
    const int rc = ::eventfd(initial_value, flags);
    fds[0] = rc == -1 ? -errno : rc;
}

EventFd::~EventFd() {
    if (fds[0] < 0) {
        return;
    }
    int rc;
    do {
        rc = ::close(fds[0]);
    } while (rc == -1 && errno == EINTR);
}

int EventFd::notify() const {
    const std::uint64_t value = 1;
    for (;;) {
        const ssize_t rc = ::write(fds[0], &value, sizeof value);
        if (rc  == -1 && errno == EINTR) {
            continue;
        } else if (rc == -1) {
            return errno;
        }
        assert(rc == sizeof value);
        return 0;
    }
}

int EventFd::reset() const {
    std::uint64_t value;
    for (;;) {
        const ssize_t rc = ::read(fds[0], &value, sizeof value);
        if (rc == -1 && errno == EINTR) {
            continue;
        } else if (rc == -1) {
            return errno;
        }
        assert(rc == sizeof value);
        return 0;
    }
}
