#pragma once

#include "assetd/ring_buffer.hpp"

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <optional>

namespace assetd {

/// Bounded multi-producer / multi-consumer queue that connects the reader thread to the
/// evaluator thread.
///
///  * push() blocks while the queue is full. That is back-pressure: a fast feed cannot grow
///    memory without limit when evaluation falls behind.
///  * pop() blocks while the queue is empty.
///  * close() wakes every waiting thread. Later pushes fail; pops drain what is left and
///    then return nullopt, which is how the consumer learns the feed has ended.
///
/// Storage is a RingBuffer, so the queue never allocates after construction. It never uses
/// the buffer's overwrite-when-full behaviour, because push() waits for space first.
template <typename T>
class BlockingQueue {
public:
    explicit BlockingQueue(std::size_t capacity) : items_(capacity) {}

    // Other threads hold references to the mutex and condition variables, so the queue can
    // be neither copied nor moved.
    BlockingQueue(const BlockingQueue&) = delete;
    BlockingQueue& operator=(const BlockingQueue&) = delete;
    BlockingQueue(BlockingQueue&&) = delete;
    BlockingQueue& operator=(BlockingQueue&&) = delete;
    ~BlockingQueue() = default;

    /// Waits for space, then enqueues. Returns false (and drops the value) if the queue is
    /// or becomes closed.
    bool push(T value) {
        std::unique_lock lock(mutex_);  // unique_lock: wait() must unlock and relock it
        not_full_.wait(lock, [this] { return closed_ || !items_.full(); });
        if (closed_) {
            return false;
        }
        items_.push(std::move(value));
        lock.unlock();  // notify after unlocking so the woken consumer can take the lock at once
        not_empty_.notify_one();
        return true;
    }

    /// Waits for an item. Returns nullopt once the queue is closed and empty.
    std::optional<T> pop() {
        std::unique_lock lock(mutex_);
        not_empty_.wait(lock, [this] { return closed_ || !items_.empty(); });
        if (items_.empty()) {
            return std::nullopt;  // closed and fully drained
        }
        std::optional<T> value(std::move(items_.front()));
        items_.pop_front();
        lock.unlock();
        not_full_.notify_one();
        return value;
    }

    /// Non-blocking pop.
    std::optional<T> try_pop() {
        std::optional<T> value;
        {
            std::lock_guard lock(mutex_);  // lock_guard: no waiting, so the simplest RAII lock
            if (items_.empty()) {
                return std::nullopt;
            }
            value.emplace(std::move(items_.front()));
            items_.pop_front();
        }
        not_full_.notify_one();
        return value;
    }

    void close() {
        {
            std::lock_guard lock(mutex_);
            closed_ = true;
        }
        not_empty_.notify_all();
        not_full_.notify_all();
    }

    [[nodiscard]] bool closed() const {
        std::lock_guard lock(mutex_);
        return closed_;
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard lock(mutex_);
        return items_.size();
    }

    /// Fixed at construction, so reading it needs no lock.
    [[nodiscard]] std::size_t capacity() const noexcept { return items_.capacity(); }

private:
    mutable std::mutex mutex_;
    std::condition_variable not_empty_;
    std::condition_variable not_full_;
    RingBuffer<T> items_;
    bool closed_ = false;
};

}  // namespace assetd
