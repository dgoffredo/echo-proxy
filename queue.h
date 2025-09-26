#pragma once

#include <condition_variable>
#include <list>
#include <mutex>

// This is a multi-producer, single-consumer, thread-safe queue.

template <typename Value>
class Queue {
    std::list<Value> queue;
    std::mutex mutex;
    std::condition_variable unemptied;
 public:
    // Splice the specified `suffix` onto the back of the queue.
     void push(std::list<Value>& suffix);

     // Wait until the queue is nonempty, and then dequeue its entire contents and return them.
     std::list<Value> pop_all();

     // Dequeue all elements from the queue without acquiring a lock. If the queue is empty,
     // then return an empty list. The behavior is undefined if another thread concurrently
     // calls any member function of this object.
    std::list<Value> pop_all_unlocked();
};

template <typename Value>
void Queue<Value>::push(std::list<Value>& suffix) {
    bool notify;
    {
        std::lock_guard lock(mutex);
        notify = queue.empty();
        queue.splice(queue.end(), suffix);
    }
    if (notify) {
        unemptied.notify_one();
    }
}

template <typename Value>
std::list<Value> Queue<Value>::pop_all() {
    std::list<Value> result;
    {
        std::unique_lock lock(mutex);
        unemptied.wait(lock, [this]() { return !queue.empty(); });
        result.splice(result.begin(), queue);
    }
    return result;
}

template <typename Value>
std::list<Value> Queue<Value>::pop_all_unlocked() {
    std::list<Value> result;
    result.splice(result.begin(), queue);
    return result;
}
