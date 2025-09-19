#include "event-fd.h"
#include "test.h"

#include <functional>
#include <mutex>
#include <thread>

class EventOrder {
 public:
  enum Event { Notify, Reset };

  void push(Event);
  std::vector<Event> get() const;

 private:
  mutable std::mutex mutex;
  std::vector<Event> events;
};

void EventOrder::push(EventOrder::Event event) {
    std::lock_guard lock{mutex};
    events.push_back(event);
}

std::vector<EventOrder::Event> EventOrder::get() const {
    std::lock_guard lock{mutex};
    return events;
}

void test_causality();
// TODO: test with `poll()` too

int main() {
    test_causality();
}

void test_causality() {
    for (int i = 0; i < 100; ++i) {
        EventOrder events;
        EventFd event;
        const std::function<void()> consumer = [&]() {
            event.reset();
            events.push(EventOrder::Reset);
        };
        const std::function<void()> producer = [&]() {
            events.push(EventOrder::Notify);
            event.notify();
        };
        std::thread thread1{i % 2 ? consumer : producer};
        std::thread thread2{i % 2 ? producer : consumer};
        
        thread1.join();
        thread2.join();

        const std::vector<EventOrder::Event> results = events.get();
        assert_equal(results.size(), 2u);
        assert_equal(results[0], EventOrder::Notify);
        assert_equal(results[1], EventOrder::Reset);
    }
}
