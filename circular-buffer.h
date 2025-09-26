#pragma once

#include <cassert>
#include <concepts>
#include <cstddef>
#include <memory>
#include <span>

class CircularBuffer {
    static constexpr std::size_t SIZE = 4096;
    std::unique_ptr<char[]> buffer;

 public:
    static constexpr std::size_t size();
    static constexpr auto is_power_of_2 = [](auto n) { return n && ((n & (n - 1)) == 0); };
    static_assert(is_power_of_2(SIZE));

    struct Cursor {
         // forever increasing until unsigned overflow
        std::size_t position = 0;

        template <std::integral Number>
        Cursor& operator+=(Number amount);
    };

    Cursor recv_into; // next position to recv() into
    Cursor log_from; // next position to cout.write(...) from
    Cursor send_from; // next position to send() from

    CircularBuffer();

    std::size_t offset(Cursor cursor) const;

    struct View {
        // Use `std::span<char>` instead of `struct iovec` to defer POSIX headers to components
        // that will actually do I/O.
        std::span<char> spans[2];
        std::size_t count = 0; // really it will be either 1 or 2

        std::size_t total_size() const;
        // TODO: document
        void remove_prefix(std::size_t bytes);
        // TODO: we need a `remove_suffix` too
    };

    View room_to_recv_into() const;
    View room_to_log_from() const;
    View room_to_send_from() const;
};

inline
constexpr std::size_t CircularBuffer::size() {
    return SIZE;
}

inline
std::size_t CircularBuffer::offset(CircularBuffer::Cursor cursor) const {
    return cursor.position & (size() - 1);
}

template <std::integral Number>
CircularBuffer::Cursor& CircularBuffer::Cursor::operator+=(Number amount) {
    position += amount;
    return *this;
}

inline
std::size_t CircularBuffer::View::total_size() const {
    std::size_t result = 0;
    for (std::size_t i = 0; i < count; ++i) {
        result += spans[i].size();
    }
    return result;
}

inline
void CircularBuffer::View::remove_prefix(std::size_t bytes) {
    for (std::size_t i = 0; i < count && bytes; ++i) {
        const std::size_t taken = std::min(bytes, spans[i].size());
        bytes -= taken;
        spans[i] = spans[i].last(spans[i].size() - taken);
    }
}

inline
CircularBuffer::CircularBuffer()
: buffer(new char[size()]) {
}

inline
CircularBuffer::View CircularBuffer::room_to_recv_into() const {
    // `recv_into` is special because it will be the first cursor to move. The fact that the
    // other cursors are also at zero doesn't mean they're "in the way," it means we haven't
    // started, and the whole buffer is available.
    if (recv_into.position == 0) {
        return {
            .spans = {{buffer.get(), size()}},
            .count = 1
        };
    }

    // We're the head of the pack.
    // `log_from` is the cursor we might bump into, because it's the back of the pack. We won't
    // bump into `send_from`, because that is never behind `log_from` (though they could be
    // equal, in which case we're bumping into both).
    const std::size_t ahead = offset(log_from);
    const std::size_t me = offset(recv_into);
    if (ahead >= me) {
        // It's ahead of us in the linear buffer, so the only room we have is
        // between us and it.
        return {
            .spans = {{buffer.get() + me, ahead - me}},
            .count = 1
        };
    }

    // It's behind us in the linear buffer, so we have to the end of the buffer, and then from
    // the beginning to it.
    return {
        .spans = {
            {buffer.get() + me, size() - me},
            {buffer.get(), ahead}},
        .count = 2
    };
}

inline
CircularBuffer::View CircularBuffer::room_to_log_from() const {
    // `send_from` is the cursor we might bump into. Its cyclic distance ahead of us is its
    // position minus our position. Then we figure out whether that's one segment ahead of us,
    // or two segments: one to the end and another from the beginning to `send_from`'s offset.
    // It cannot have lapped us more than once.
    const std::size_t distance = send_from.position - log_from.position;
    const std::size_t me = offset(log_from);
    if (distance > size() - me) {
        return {
            .spans = {
                {buffer.get() + me, size() - me},
                {buffer.get(), distance - (size() - me)}},
            .count = 2
        };
    }
    return {
        .spans = {{buffer.get() + me, distance}},
        .count = 1
    };
}

inline
CircularBuffer::View CircularBuffer::room_to_send_from() const {
    // This is analogous to `room_to_log_from()`, but it is `recv_into` that is immediately
    // ahead of us (and we are `send_from`).
    const std::size_t distance = recv_into.position - send_from.position;
    const std::size_t me = offset(send_from);
    if (distance > size() - me) {
        return {
            .spans = {
                {buffer.get() + me, size() - me},
                {buffer.get(), distance - (size() - me)}},
            .count = 2
        };
    }
    return {
        .spans = {{buffer.get() + me, distance}},
        .count = 1
    };
}
