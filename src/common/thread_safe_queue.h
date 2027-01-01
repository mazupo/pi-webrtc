#ifndef COMMON_THREAD_SAFE_QUEUE_H_
#define COMMON_THREAD_SAFE_QUEUE_H_

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <utility>

template <typename T>
class ThreadSafeQueue : public std::enable_shared_from_this<ThreadSafeQueue<T>> {
  public:
    explicit ThreadSafeQueue(size_t max_size = 8)
        : max_size_(max_size) {}

    // Disable copy constructor and assignment operator
    ThreadSafeQueue(const ThreadSafeQueue &) = delete;
    ThreadSafeQueue &operator=(const ThreadSafeQueue &) = delete;

    // Return false when the queue is full.
    bool push(T t) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (queue_.size() >= max_size_) {
                return false;
            }
            queue_.push(std::move(t));
        }
        cv_.notify_one();
        return true;
    }

    // blocking pop with timeout
    std::optional<T> pop(int timeout_ms) {
        std::unique_lock<std::mutex> lock(mutex_);
        auto timeout = std::chrono::milliseconds(timeout_ms);
        bool notified = cv_.wait_for(lock, timeout, [this] {
            return !queue_.empty();
        });

        if (!notified) {
            return std::nullopt;
        }
        T t = std::move(queue_.front());
        queue_.pop();
        return t;
    }

    // non-blocking pop
    std::optional<T> pop() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) {
            return std::nullopt;
        }
        T t = std::move(queue_.front());
        queue_.pop();
        return t;
    }

    // Takes an item that goes back into the queue when nobody holds it. Null if there is none.
    auto borrow() {
        auto give_back = [queue = this->shared_from_this()](typename T::pointer item) mutable {
            // Also lets go of the queue, which the item may keep alive.
            std::exchange(queue, nullptr)->push(T(item));
        };
        auto item = pop();
        return item ? std::shared_ptr<typename T::element_type>(item->release(), give_back)
                    : nullptr;
    }

    std::optional<T> front() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) {
            return std::nullopt;
        }
        T t = queue_.front();
        return t;
    }

    bool full() {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size() >= max_size_;
    }

    bool empty() {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.empty();
    }

    size_t size() {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_ = std::queue<T>();
    }

  private:
    std::queue<T> queue_;
    std::mutex mutex_;
    std::condition_variable cv_;
    const size_t max_size_;
};

#endif // COMMON_THREAD_SAFE_QUEUE_H_
