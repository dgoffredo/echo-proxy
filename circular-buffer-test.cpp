#include "circular-buffer.h"
#include "test.h"

#include <cstddef>

void test_construct();
void test_initial_room();
void test_staggered_room();
void test_wrapped_room();

int main() {
    test_construct();
    test_initial_room();
    test_staggered_room();
    test_wrapped_room();
}

void test_construct() {
    const std::size_t size = 4096;
    CircularBuffer buf{size};
    (void)buf;
}

void test_initial_room() {
    const std::size_t size = 4096;
    CircularBuffer buf{size};
    CircularBuffer::View room = buf.room_to_recv_into();
    assert_equal(room.count, std::size_t(1));
    assert_equal(room.spans[0].size(), size);
    
    room = buf.room_to_send_from();
    assert_equal(room.count, std::size_t(1));
    assert_equal(room.spans[0].size(), std::size_t(0));

    room = buf.room_to_log_from();
    assert_equal(room.count, std::size_t(1));
    assert_equal(room.spans[0].size(), std::size_t(0));
}

void test_staggered_room() {
    // Start empty, then recv some bytes, but not enough to fill the buffer.
    // Then advance the send cursor by less, and the log cursor by even less.
    // Verify that:
    // - The room ahead of the send cursor is the distance to the recv cursor.
    // - The room ahead of the log cursor is the distance to the send cursor.
    // - The room ahead of the recv cursor is to the end of the buffer, plus wrapping around to
    //   the log cursor.

    const std::size_t size = 4096;
    CircularBuffer buf{size};

    buf.recv_into += 100;
    buf.send_from += 50;
    buf.log_from += 25;

    CircularBuffer::View room  = buf.room_to_send_from();
    assert_equal(room.count, std::size_t(1));
    assert_equal(room.spans[0].size(), std::size_t(100 - 50));
    
    room = buf.room_to_log_from();
    assert_equal(room.count, std::size_t(1));
    assert_equal(room.spans[0].size(), std::size_t(50 - 25));
    
    room = buf.room_to_recv_into();
    assert_equal(room.count, std::size_t(2));
    assert_equal(room.spans[0].size(), std::size_t(size - 100));
    assert_equal(room.spans[1].size(), std::size_t(25));
}

void test_wrapped_room() {
    // Advance the recv cursor towards the end of the buffer.
    // Then advance the other cursors so that they're not at the begining of the buffer.
    // Then advance the recv cursor so that it wraps around behind the other cursors.
    // Verify that the room ahead of the recv cursor is to the log cursor.
    // Verify that the room ahead of the send cursor wraps around to the recv cursor.
    // Verify that the room ahead of the log cursor is to the send cursor.
    
    const std::size_t size = 4096;
    CircularBuffer buf{size};
    
    buf.recv_into += 2048;
    buf.send_from += 1024;
    buf.log_from += 1024;
    buf.recv_into += 2048 + 128;

    CircularBuffer::View room = buf.room_to_recv_into();
    assert_equal(room.count, std::size_t(1));
    assert_equal(room.spans[0].size(), std::size_t(1024 - 128));

    room = buf.room_to_send_from();
    assert_equal(room.count, std::size_t(2));
    assert_equal(room.spans[0].size(), std::size_t(size - 1024));
    assert_equal(room.spans[1].size(), std::size_t(128));

    room = buf.room_to_log_from();
    assert_equal(room.total_size(), std::size_t(0));
}
