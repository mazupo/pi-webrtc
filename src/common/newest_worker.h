#ifndef COMMON_NEWEST_WORKER_H_
#define COMMON_NEWEST_WORKER_H_

#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "common/worker.h"

// One thread that only takes the newest item.
template <typename T> class NewestWorker {
  public:
    NewestWorker(std::string name, std::function<void(T &)> handle)
        : handle_(std::move(handle)),
          worker_(std::move(name), [this]() {
              HandleNext();
          }) {
        worker_.Run();
    }

    ~NewestWorker() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_one();
    }

    void Put(T item) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            next_ = std::move(item);
        }
        wake_.notify_one();
    }

  private:
    const std::function<void(T &)> handle_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<T> next_;
    bool stopping_ = false;
    Worker worker_; // must be last

    void HandleNext() {
        std::optional<T> item;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this]() {
                return next_ || stopping_;
            });
            if (stopping_) {
                return;
            }
            item = std::exchange(next_, std::nullopt);
        }
        handle_(*item);
    }
};

#endif // COMMON_NEWEST_WORKER_H_
