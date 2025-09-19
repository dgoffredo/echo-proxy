#include "queue.h"
#include "test.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

void test_multi_producer_single_consumer();
void test_block_on_empty();

int main() {
    test_multi_producer_single_consumer();
    test_block_on_empty();
}

void test_multi_producer_single_consumer() {
    const int num_producers = 100;
    Queue<int> queue;

    std::thread consumer{[&]() {
        std::vector<int> everything;
        std::list<int> batch;
        // Each producer enqueues two elements.
        for (int consumed = 0; consumed < 2*num_producers; consumed += batch.size()) {
            batch = queue.pop_all();
            everything.insert(everything.end(), batch.begin(), batch.end());
        }

        // Each producer enqueues +i and -i, where i is in the range [0, num_producers].
        // Make sure that we got exactly the values expected.
        assert_equal(everything.size(), std::size_t(2 * num_producers));
        std::sort(everything.begin(), everything.end());
        for (int i = 0; i < num_producers; ++i) {
            // [..., -3, -2, -1, 0, 0, 1, 2, 3, ...]
            assert_equal(everything[everything.size() / 2 + i], i);
            assert_equal(everything[everything.size() / 2 - 1 - i] , -i);
        }
    }};
    
    std::vector<std::thread> producers;
    for (int i = 0; i < num_producers; ++i) {
        producers.push_back(std::thread{[=, &queue]() {
            std::list<int> ints{-i, i};
            queue.push(std::move(ints));
        }});
    }

    consumer.join();
    for (std::thread& producer : producers) {
        producer.join();
    }
}

void test_block_on_empty() {
    // When the queue is empty, a consumer never gets its result before a producer pushes it.
    
    for (int i = 0; i < 100; ++i) {
        enum Event { Push, Pop };
        std::vector<Event> events;
        std::mutex mutex;

        Queue<int> queue;

        const std::function<void()> consumer = [&]() {
            std::list<int> batch;
            batch = queue.pop_all();
            {
                std::lock_guard lock{mutex};
                events.push_back(Pop);
            }
        };
        const std::function<void()> producer = [&]() {
            std::list<int> items{1, 2, 3, 4, 5};
            {
                std::lock_guard lock{mutex};
                events.push_back(Push);
            }
            queue.push(std::move(items));
        };
        std::thread thread1{i % 2 ? consumer : producer};
        std::thread thread2{i % 2 ? producer : consumer};

        thread1.join();
        thread2.join();

        assert_equal(events.size(), 2u);
        assert_equal(events[0], Push);
        assert_equal(events[1], Pop);
    }
}
