#ifndef SEND_SCHEDULER_H_
#define SEND_SCHEDULER_H_

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>

enum class SendPriority {
    High,
    Medium,
    Low,
};

// A data channel, as the scheduler sees it. Neither call may block.
class SendSink {
  public:
    virtual ~SendSink() = default;
    virtual bool IsOpen() const = 0;
    virtual void Write(const std::string &bytes) = 0;
};

// One per peer. Writes only while the channels hold less than kLowWater, so a command never
// waits behind much data. It does not own the sinks: messages for a sink not added are dropped.
class SendScheduler {
  public:
    static constexpr uint64_t kLowWater = 64 * 1024;
    static constexpr int kMediumStreak = 3;

    SendScheduler() = default;
    ~SendScheduler();

    SendScheduler(const SendScheduler &) = delete;
    SendScheduler &operator=(const SendScheduler &) = delete;

    void AddSink(const SendSink *sink);
    void Enqueue(SendSink *sink, SendPriority priority, std::string bytes,
                 const std::string &stream_id = "");
    // Bytes the channel sent, from OnBufferedAmountChange.
    void OnSent(const SendSink *sink, uint64_t bytes);
    // Low bytes still waiting for the sink.
    uint64_t Queued(const SendSink *sink);
    // Drops what Queued() counts. The sink stays.
    void DropQueued(const SendSink *sink);
    // Drops the sink and its queue, and waits until it is not in use. Call it before freeing
    // the sink.
    void RemoveSink(const SendSink *sink);
    void Stop();

  private:
    struct Item {
        SendSink *sink = nullptr;
        std::string bytes;
        // Counted in Queued().
        bool is_low = false;
    };

    struct Counts {
        uint64_t buffered = 0;
        uint64_t queued = 0;
    };

    void Loop();
    bool CanWrite() const;
    bool PopNext(Item *item);
    void DropLow(const SendSink *sink);
    void DropItems(const SendSink *sink);
    static void DropFrom(std::deque<Item> &queue, const SendSink *sink);

    std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable idle_cv_;
    std::thread thread_;
    bool is_stopped_ = false;
    int medium_streak_ = 0;
    const SendSink *writing_ = nullptr;

    std::map<const SendSink *, Counts> sinks_;
    std::deque<Item> high_;
    std::deque<Item> medium_;
    std::map<std::string, std::deque<Item>> low_;
    std::deque<std::string> low_turns_;
};

#endif // SEND_SCHEDULER_H_
