#ifndef COMMON_SUBJECT_H_
#define COMMON_SUBJECT_H_

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

// Unsubscribes when reset, replaced or destroyed. Waits for a running callback.
using Subscription = std::shared_ptr<void>;

template <typename T> class Subject {
  public:
    using Callback = std::function<void(const T &)>;

    Subscription Subscribe(Callback callback) {
        auto observer = std::make_shared<Observer>();
        observer->callback = std::move(callback);

        std::lock_guard<std::mutex> lock(mutex_);
        observers_.push_back(observer);
        return Subscription(observer.get(), [observer](void *) {
            std::lock_guard<std::recursive_mutex> lock(observer->mutex);
            observer->active = false;
        });
    }

    void Next(const T &value) {
        std::vector<std::shared_ptr<Observer>> snapshot;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            std::erase_if(observers_, [](const auto &observer) {
                return !observer->active;
            });
            snapshot = observers_;
        }

        for (auto &observer : snapshot) {
            std::lock_guard<std::recursive_mutex> lock(observer->mutex);
            if (observer->active) {
                observer->callback(value);
            }
        }
    }

  private:
    struct Observer {
        Callback callback;
        std::recursive_mutex mutex; // recursive: a callback may unsubscribe itself
        std::atomic<bool> active = true;
    };

    std::mutex mutex_;
    std::vector<std::shared_ptr<Observer>> observers_;
};

#endif // COMMON_SUBJECT_H_
