// Build and run:
//   g++ -std=c++17 -I src -o /tmp/t test/test_send_scheduler.cpp \
//       src/rtc/datachannel/send_scheduler.cpp -lpthread && /tmp/t
//
// The fake channels report sent bytes the way libwebrtc does.

#include "rtc/datachannel/send_scheduler.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

constexpr size_t kChunk = 14 * 1024;
// libwebrtc reports sent bytes when its buffer drops this much, or to zero.
constexpr uint64_t kReportStep = 100 * 1024;
int g_failures = 0;

void Check(bool ok, const std::string &what) {
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (!ok) {
        ++g_failures;
    }
}

// A message that starts with `tag`.
std::string Message(const std::string &tag, size_t size = 16) {
    return tag + std::string(size > tag.size() ? size - tag.size() : 0, '.');
}

// What was written to the sinks, in order.
class Log {
  public:
    void Add(const std::string &tag, uint64_t buffered) {
        std::lock_guard<std::mutex> lock(mutex_);
        tags_.push_back(tag);
        buffered_.push_back(buffered);
    }

    size_t Size() {
        std::lock_guard<std::mutex> lock(mutex_);
        return tags_.size();
    }

    std::string Tags() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string out;
        for (const auto &tag : tags_) {
            out += (out.empty() ? "" : " ") + tag;
        }
        return out;
    }

    int Find(const std::string &tag) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (size_t i = 0; i < tags_.size(); ++i) {
            if (tags_[i] == tag) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    // What the channel held when write `i` came.
    uint64_t BufferedAt(int i) {
        std::lock_guard<std::mutex> lock(mutex_);
        return buffered_[i];
    }

  private:
    std::mutex mutex_;
    std::vector<std::string> tags_;
    std::vector<uint64_t> buffered_;
};

bool WaitFor(const std::function<bool()> &done, std::chrono::milliseconds timeout = 1s) {
    auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (done()) {
            return true;
        }
        std::this_thread::sleep_for(1ms);
    }
    return done();
}

bool WaitForTag(Log &log, const std::string &tag) {
    return WaitFor([&] {
        return log.Find(tag) >= 0;
    });
}

bool WaitForWrites(Log &log, size_t count, std::chrono::milliseconds timeout = 1s) {
    return WaitFor(
        [&] {
            return log.Size() >= count;
        },
        timeout);
}

class FakeSink : public SendSink {
  public:
    explicit FakeSink(Log *log)
        : log_(log) {}

    bool IsOpen() const override {
        ++opens;
        return open;
    }

    void Write(const std::string &bytes) override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            log_->Add(bytes.substr(0, bytes.find('.')), actual_);
            actual_ += bytes.size();
            expected_ += bytes.size();
        }
        is_writing = true;
        while (hold) {
            std::this_thread::sleep_for(1ms);
        }
        is_writing = false;
    }

    // Sends some of what it holds, and reports it as libwebrtc would.
    void Drain(SendScheduler *scheduler, uint64_t bytes) {
        uint64_t sent = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            actual_ -= std::min(actual_, bytes);
            if ((actual_ == 0 && expected_ != 0) || expected_ - actual_ > kReportStep) {
                sent = expected_ - actual_;
                expected_ = actual_;
            }
        }
        if (sent) {
            scheduler->OnSent(this, sent);
        }
    }

    std::atomic<bool> open{true};
    mutable std::atomic<int> opens{0};
    // Write waits while this is set.
    std::atomic<bool> hold{false};
    std::atomic<bool> is_writing{false};

  private:
    Log *log_;
    std::mutex mutex_;
    uint64_t actual_ = 0;
    uint64_t expected_ = 0;
};

std::shared_ptr<FakeSink> AddSink(SendScheduler &scheduler, Log &log) {
    auto sink = std::make_shared<FakeSink>(&log);
    scheduler.AddSink(sink.get());
    return sink;
}

// Fills kLowWater, so what comes next waits for Release.
std::shared_ptr<FakeSink> Block(SendScheduler &scheduler, Log &log) {
    auto blocker = AddSink(scheduler, log);
    scheduler.Enqueue(blocker.get(), SendPriority::High, Message("F", SendScheduler::kLowWater));
    WaitForTag(log, "F");
    return blocker;
}

void Release(SendScheduler &scheduler, const std::shared_ptr<FakeSink> &blocker) {
    scheduler.OnSent(blocker.get(), SendScheduler::kLowWater);
}

void TestCommandWaitsLittle() {
    std::cout << "1. a command behind a large transfer" << std::endl;
    Log log;
    SendScheduler scheduler;
    auto sink = AddSink(scheduler, log);

    // About 8 MB/s.
    std::atomic<bool> draining{true};
    std::thread drainer([&] {
        while (draining) {
            sink->Drain(&scheduler, 8 * 1024);
            std::this_thread::sleep_for(1ms);
        }
    });

    for (int i = 0; i < 200; ++i) {
        scheduler.Enqueue(sink.get(), SendPriority::Low, Message("B" + std::to_string(i), kChunk),
                          "s");
    }
    std::this_thread::sleep_for(30ms);
    auto before = static_cast<int>(log.Size());
    scheduler.Enqueue(sink.get(), SendPriority::High, Message("C"));

    Check(WaitForTag(log, "C"), "the command goes out");
    auto at = log.Find("C");
    Check(at >= 0 && at - before <= static_cast<int>(SendScheduler::kLowWater / kChunk) + 1,
          "only chunks already let through go before it");
    Check(at >= 0 && log.BufferedAt(at) < SendScheduler::kLowWater,
          "less than kLowWater is buffered ahead of it");
    Check(before > 0 && before < 200, "the transfer was under way, not done");
    Check(WaitForWrites(log, 201, 5s), "the transfer finishes on sent reports alone");

    draining = false;
    drainer.join();
    scheduler.Stop();
}

void TestIpcOrderAndBulkTurns() {
    std::cout << "2. Medium order and Low turns" << std::endl;
    Log log;
    SendScheduler scheduler;
    auto blocker = Block(scheduler, log);
    auto sink = AddSink(scheduler, log);

    for (int i = 1; i <= 9; ++i) {
        scheduler.Enqueue(sink.get(), SendPriority::Medium, Message("I" + std::to_string(i)));
    }
    for (int i = 1; i <= 3; ++i) {
        scheduler.Enqueue(sink.get(), SendPriority::Low, Message("B" + std::to_string(i)), "x");
    }
    Release(scheduler, blocker);

    WaitForWrites(log, 13);
    auto got = log.Tags();
    Check(got == "F I1 I2 I3 B1 I4 I5 I6 B2 I7 I8 I9 B3", "order: " + got);
    scheduler.Stop();
}

void TestControlFirstAndStreamsTakeTurns() {
    std::cout << "3. High first, Low streams take turns" << std::endl;
    Log log;
    SendScheduler scheduler;
    auto blocker = Block(scheduler, log);
    auto sink = AddSink(scheduler, log);

    for (int i = 1; i <= 3; ++i) {
        scheduler.Enqueue(sink.get(), SendPriority::Low, Message("a" + std::to_string(i)), "A");
    }
    for (int i = 1; i <= 2; ++i) {
        scheduler.Enqueue(sink.get(), SendPriority::Low, Message("b" + std::to_string(i)), "B");
    }
    scheduler.Enqueue(sink.get(), SendPriority::High, Message("C"));
    Release(scheduler, blocker);

    WaitForWrites(log, 7);
    auto got = log.Tags();
    Check(got == "F C a1 b1 a2 b2 a3", "order: " + got);
    scheduler.Stop();
}

void TestRemovedAndUnopenedSinks() {
    std::cout << "4. removed sinks and sinks not open" << std::endl;
    Log log;
    SendScheduler scheduler;
    auto blocker = Block(scheduler, log);
    auto removed = AddSink(scheduler, log);
    auto unopened = AddSink(scheduler, log);
    auto open = AddSink(scheduler, log);
    unopened->open = false;

    scheduler.Enqueue(removed.get(), SendPriority::Medium, Message("r1"));
    // Fills the count if it were kept.
    scheduler.Enqueue(unopened.get(), SendPriority::High, Message("u", SendScheduler::kLowWater));
    for (int i = 0; i < 50; ++i) {
        scheduler.Enqueue(unopened.get(), SendPriority::Low, Message("u"), "u");
    }
    scheduler.Enqueue(open.get(), SendPriority::Medium, Message("o1"));
    scheduler.Enqueue(removed.get(), SendPriority::Low, Message("r2"), "s");
    scheduler.Enqueue(open.get(), SendPriority::Low, Message("o2"), "t");
    scheduler.RemoveSink(removed.get());
    Release(scheduler, blocker);

    WaitForWrites(log, 3);
    std::this_thread::sleep_for(20ms);
    auto got = log.Tags();
    Check(got == "F o1 o2", "only the open sink is written: " + got);
    Check(unopened->opens == 1, "a sink not open has its queue dropped at once");

    unopened->open = true;
    scheduler.Enqueue(unopened.get(), SendPriority::Medium, Message("u1"));
    Check(WaitForTag(log, "u1"), "and gets what comes once it opens");

    scheduler.Enqueue(open.get(), SendPriority::Low, Message("o3"), "s");
    Check(WaitForTag(log, "o3"), "a removed sink's stream id can be reused");
    scheduler.Stop();
}

void TestCountsAddUp() {
    std::cout << "5. counts add up" << std::endl;
    Log log;
    SendScheduler scheduler;
    auto a = AddSink(scheduler, log);
    auto b = AddSink(scheduler, log);

    // 14, 28, 42 and 56 KiB let the next one go; 70 KiB does not.
    for (int i = 1; i <= 6; ++i) {
        scheduler.Enqueue(a.get(), SendPriority::Low, Message("a" + std::to_string(i), kChunk),
                          "a");
    }
    WaitForWrites(log, 5);
    scheduler.Enqueue(b.get(), SendPriority::High, Message("b1"));
    std::this_thread::sleep_for(30ms);
    Check(log.Size() == 5, "70 KiB in one sink holds back another");

    scheduler.OnSent(a.get(), 5 * kChunk);
    Check(WaitForTag(log, "b1"), "OnSent lets it go");
    Check(WaitForTag(log, "a6") && log.Find("b1") < log.Find("a6"), "the command still goes first");
    scheduler.Stop();
}

void TestRemoveWaitsForUse() {
    std::cout << "6. RemoveSink while the sink is in use" << std::endl;
    Log log;
    SendScheduler scheduler;
    auto sink = AddSink(scheduler, log);
    sink->hold = true;
    scheduler.Enqueue(sink.get(), SendPriority::Medium, Message("x"));
    scheduler.Enqueue(sink.get(), SendPriority::Medium, Message("y"));
    WaitFor([&] {
        return sink->is_writing.load();
    });

    std::atomic<bool> removed{false};
    std::thread remover([&] {
        scheduler.RemoveSink(sink.get());
        removed = true;
    });
    std::this_thread::sleep_for(30ms);
    Check(!removed, "it waits while the sink is written");

    sink->hold = false;
    remover.join();
    Check(removed, "it returns once the write is done");
    std::this_thread::sleep_for(20ms);
    scheduler.Enqueue(sink.get(), SendPriority::High, Message("z"));
    std::this_thread::sleep_for(20ms);
    Check(log.Tags() == "x", "nothing more is written to it");
    scheduler.Stop();
}

void TestStop() {
    std::cout << "7. stop" << std::endl;
    Log log;
    SendScheduler scheduler;
    auto blocker = Block(scheduler, log);
    auto sink = AddSink(scheduler, log);
    for (int i = 0; i < 100; ++i) {
        scheduler.Enqueue(sink.get(), SendPriority::Low, Message("B"), "s");
    }

    auto start = std::chrono::steady_clock::now();
    scheduler.Stop();
    Check(std::chrono::steady_clock::now() - start < 100ms, "returns at once");

    scheduler.Enqueue(sink.get(), SendPriority::High, Message("C"));
    std::this_thread::sleep_for(20ms);
    Check(log.Tags() == "F", "writes nothing after");
}

void TestQueued() {
    std::cout << "8. Queued" << std::endl;
    Log log;
    SendScheduler scheduler;
    auto blocker = Block(scheduler, log);
    auto sink = AddSink(scheduler, log);
    auto unopened = AddSink(scheduler, log);
    unopened->open = false;

    scheduler.Enqueue(sink.get(), SendPriority::Low, Message("a", 100), "s");
    scheduler.Enqueue(sink.get(), SendPriority::Medium, Message("b", 50));
    scheduler.Enqueue(sink.get(), SendPriority::High, Message("c", 30));
    scheduler.Enqueue(unopened.get(), SendPriority::Low, Message("u", 10), "t");
    scheduler.Enqueue(unopened.get(), SendPriority::Low, Message("v", 10), "t");
    Check(scheduler.Queued(sink.get()) == 100, "counts only Low");
    Check(scheduler.Queued(unopened.get()) == 20, "of each sink");

    Release(scheduler, blocker);
    WaitForWrites(log, 4);
    Check(log.Tags() == "F c b a", "order: " + log.Tags());
    Check(scheduler.Queued(sink.get()) == 0, "not what was written");
    Check(scheduler.Queued(unopened.get()) == 0, "or dropped");
    scheduler.Stop();
}

void TestDropQueued() {
    std::cout << "9. DropQueued" << std::endl;
    Log log;
    SendScheduler scheduler;
    auto blocker = Block(scheduler, log);
    auto reply = AddSink(scheduler, log);
    auto other = AddSink(scheduler, log);

    scheduler.Enqueue(reply.get(), SendPriority::High, Message("h"));
    scheduler.Enqueue(reply.get(), SendPriority::Medium, Message("m"));
    scheduler.Enqueue(reply.get(), SendPriority::Low, Message("r1", 100), "s");
    scheduler.Enqueue(other.get(), SendPriority::Low, Message("o1"), "t");
    scheduler.DropQueued(reply.get());
    Check(scheduler.Queued(reply.get()) == 0, "clears its count");

    scheduler.Enqueue(reply.get(), SendPriority::Low, Message("r2"), "s");
    Release(scheduler, blocker);
    WaitForWrites(log, 5);
    std::this_thread::sleep_for(20ms);
    Check(log.Tags() == "F h m o1 r2", "drops only the waiting Low, keeps the sink: " + log.Tags());
    scheduler.Stop();
}

} // namespace

int main() {
    TestCommandWaitsLittle();
    TestIpcOrderAndBulkTurns();
    TestControlFirstAndStreamsTakeTurns();
    TestRemovedAndUnopenedSinks();
    TestCountsAddUp();
    TestRemoveWaitsForUse();
    TestStop();
    TestQueued();
    TestDropQueued();

    std::cout << (g_failures ? "FAILED: " + std::to_string(g_failures) : "all passed") << std::endl;
    return g_failures ? 1 : 0;
}
