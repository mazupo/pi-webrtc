#include "rtc/datachannel/send_scheduler.h"

#include <algorithm>

SendScheduler::~SendScheduler() { Stop(); }

void SendScheduler::AddSink(const SendSink *sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    sinks_.emplace(sink, Counts{});
}

void SendScheduler::Enqueue(SendSink *sink, SendPriority priority, std::string bytes,
                            const std::string &stream_id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sinks_.find(sink);
        if (is_stopped_ || it == sinks_.end()) {
            return;
        }
        bool is_low = priority == SendPriority::Low;
        if (is_low) {
            it->second.queued += bytes.size();
        }
        if (!thread_.joinable()) {
            thread_ = std::thread(&SendScheduler::Loop, this);
        }
        Item item{sink, std::move(bytes), is_low};
        switch (priority) {
            case SendPriority::High:
                high_.push_back(std::move(item));
                break;
            case SendPriority::Medium:
                medium_.push_back(std::move(item));
                break;
            case SendPriority::Low: {
                auto &queue = low_[stream_id];
                if (queue.empty()) {
                    low_turns_.push_back(stream_id);
                }
                queue.push_back(std::move(item));
                break;
            }
        }
    }
    cv_.notify_one();
}

void SendScheduler::OnSent(const SendSink *sink, uint64_t bytes) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sinks_.find(sink);
        if (it == sinks_.end()) {
            return;
        }
        it->second.buffered -= std::min(it->second.buffered, bytes);
    }
    cv_.notify_one();
}

uint64_t SendScheduler::Queued(const SendSink *sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sinks_.find(sink);
    return it == sinks_.end() ? 0 : it->second.queued;
}

void SendScheduler::DropQueued(const SendSink *sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    DropLow(sink);
}

void SendScheduler::RemoveSink(const SendSink *sink) {
    {
        std::unique_lock<std::mutex> lock(mutex_);
        sinks_.erase(sink);
        DropItems(sink);
        idle_cv_.wait(lock, [this, sink] {
            return writing_ != sink;
        });
    }
    cv_.notify_one();
}

void SendScheduler::Stop() {
    std::thread thread;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        is_stopped_ = true;
        high_.clear();
        medium_.clear();
        low_.clear();
        low_turns_.clear();
        sinks_.clear();
        thread = std::move(thread_);
    }
    cv_.notify_one();
    if (thread.joinable()) {
        thread.join();
    }
}

bool SendScheduler::CanWrite() const {
    if (high_.empty() && medium_.empty() && low_turns_.empty()) {
        return false;
    }
    uint64_t buffered = 0;
    for (const auto &[sink, counts] : sinks_) {
        buffered += counts.buffered;
    }
    return buffered < kLowWater;
}

bool SendScheduler::PopNext(Item *item) {
    bool low_waiting = !low_turns_.empty();

    if (!high_.empty()) {
        *item = std::move(high_.front());
        high_.pop_front();
        return true;
    }

    if (!medium_.empty() && (!low_waiting || medium_streak_ < kMediumStreak)) {
        *item = std::move(medium_.front());
        medium_.pop_front();
        medium_streak_ = low_waiting ? medium_streak_ + 1 : 0;
        return true;
    }

    if (!low_waiting) {
        return false;
    }
    auto stream_id = std::move(low_turns_.front());
    low_turns_.pop_front();
    auto &queue = low_[stream_id];
    *item = std::move(queue.front());
    queue.pop_front();
    if (queue.empty()) {
        low_.erase(stream_id);
    } else {
        low_turns_.push_back(std::move(stream_id));
    }
    medium_streak_ = 0;
    return true;
}

void SendScheduler::DropLow(const SendSink *sink) {
    if (auto it = sinks_.find(sink); it != sinks_.end()) {
        it->second.queued = 0;
    }
    for (auto it = low_.begin(); it != low_.end();) {
        DropFrom(it->second, sink);
        if (!it->second.empty()) {
            ++it;
            continue;
        }
        low_turns_.erase(std::remove(low_turns_.begin(), low_turns_.end(), it->first),
                         low_turns_.end());
        it = low_.erase(it);
    }
}

void SendScheduler::DropItems(const SendSink *sink) {
    DropFrom(high_, sink);
    DropFrom(medium_, sink);
    DropLow(sink);
}

void SendScheduler::DropFrom(std::deque<Item> &queue, const SendSink *sink) {
    queue.erase(std::remove_if(queue.begin(), queue.end(),
                               [sink](const Item &item) {
                                   return item.sink == sink;
                               }),
                queue.end());
}

void SendScheduler::Loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        cv_.wait(lock, [this] {
            return is_stopped_ || CanWrite();
        });
        if (is_stopped_) {
            return;
        }

        Item item;
        PopNext(&item);
        if (auto it = sinks_.find(item.sink); it != sinks_.end()) {
            if (item.is_low) {
                it->second.queued -= std::min<uint64_t>(it->second.queued, item.bytes.size());
            }
            it->second.buffered += item.bytes.size();
        }
        // RemoveSink waits while this is set.
        writing_ = item.sink;
        lock.unlock();

        bool is_open = item.sink->IsOpen();
        if (is_open) {
            item.sink->Write(item.bytes);
        }

        lock.lock();
        if (!is_open) {
            // Not open: drop its queue, but keep the sink until RemoveSink.
            DropItems(item.sink);
            if (auto it = sinks_.find(item.sink); it != sinks_.end()) {
                it->second.buffered -= std::min<uint64_t>(it->second.buffered, item.bytes.size());
            }
        }
        writing_ = nullptr;
        idle_cv_.notify_all();
    }
}
