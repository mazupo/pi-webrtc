#ifndef COMMON_DROP_COUNTER_H_
#define COMMON_DROP_COUNTER_H_

#include <chrono>
#include <optional>
#include <utility>

// Counts dropped frames for a warning at the first drop, then at most every 10 s.
class DropCounter {
  public:
    // Returns how many drops to report now, or 0 to stay quiet.
    int Add() {
        count_++;
        const auto now = std::chrono::steady_clock::now();
        if (warned_at_ && now - *warned_at_ < std::chrono::seconds(10)) {
            return 0;
        }
        warned_at_ = now;
        return std::exchange(count_, 0);
    }

  private:
    int count_ = 0;
    std::optional<std::chrono::steady_clock::time_point> warned_at_;
};

#endif // COMMON_DROP_COUNTER_H_
