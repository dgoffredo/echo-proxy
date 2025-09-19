#include "event-fd.h"

#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <cstdint>
 
EventFd::EventFd() {
    if (::pipe(fds) == -1) {
        fds[0] = -errno;
    }
}

EventFd::~EventFd() {
    if (fds[0] < 0) {
        return;
    }

    for (const int fd : fds) {
        int rc;
        do {
            rc = ::close(fd);
        } while (rc == -1 && errno == EINTR);
    }
}

int EventFd::notify() const {
    const std::uint64_t value = 1;
    ssize_t rc;
    for (;;) {
        rc = ::write(fds[1], &value, sizeof value);
        if (rc == -1 && errno == EINTR) {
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
