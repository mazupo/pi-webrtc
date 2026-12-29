#ifndef COMMON_STOPPABLE_WAIT_H_
#define COMMON_STOPPABLE_WAIT_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

// A wait that Stop() ends at once.
class StoppableWait {
  public:
    void Stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopped_ = true;
        }
        cv_.notify_all();
    }

    bool stopped() const { return stopped_; }

    void For(std::chrono::nanoseconds time) {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, time, [this]() {
            return stopped_.load();
        });
    }

  private:
    std::atomic<bool> stopped_ = false;
    std::mutex mutex_;
    std::condition_variable cv_;
};

#endif // COMMON_STOPPABLE_WAIT_H_
