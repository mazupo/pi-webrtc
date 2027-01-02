#include "tracker/object_detection.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

int g_failures = 0;

void Check(bool ok, const std::string &what) {
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (!ok) {
        ++g_failures;
    }
}

// Needs 50 ms per frame.
class SlowDetector : public BaseDetector {
  public:
    explicit SlowDetector(std::vector<int64_t> &seen)
        : seen_(seen) {}

    std::optional<DetectionResults> Detect(const FrameBufferRef &frame) override {
        seen_.push_back(frame->timestamp().tv_usec);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        DetectionResults results;
        results.timestamp_us = frame->timestamp().tv_usec;
        return results;
    }

  private:
    std::vector<int64_t> &seen_;
};

class FakeCamera : public VideoCapturer {
  public:
    FakeCamera()
        : VideoCapturer({.width = 16, .height = 16, .fps = 100}, "fake") {}
    void Give(const FrameBufferRef &frame) { Publish(frame); }

  private:
    void Open() override {}
    bool Capture() override { return true; }
    void Close() override {}
};

FrameBufferRef Frame(int number, int dma_fd = 1) {
    return FrameBuffer::Create(
        16, 16, {.dma_fd = dma_fd, .format = V4L2_PIX_FMT_NV12, .timestamp = {0, number}});
}

std::unique_ptr<ObjectDetection> Detect(std::shared_ptr<FakeCamera> camera,
                                        std::vector<int64_t> &seen, bool running = true) {
    return std::make_unique<ObjectDetection>(camera, std::make_unique<SlowDetector>(seen), "",
                                             running, true);
}

void TestNewestFrame() {
    std::cout << "60 frames at 100 fps, 50 ms each" << std::endl;
    std::vector<int64_t> seen;
    auto camera = std::make_shared<FakeCamera>();
    auto detection = Detect(camera, seen);
    Check(!detection->GetLatestResults(), "no results before the first frame");

    double slowest = 0;
    for (int i = 1; i <= 60; ++i) {
        const auto start = Clock::now();
        camera->Give(Frame(i));
        const std::chrono::duration<double, std::milli> took = Clock::now() - start;
        slowest = std::max(slowest, took.count());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const auto results = detection->GetLatestResults();
    Check(slowest < 10, "the camera never waits");
    Check(results && results->timestamp_us == 60, "the last frame is not lost");

    detection.reset();
    int smallest_step = 60;
    for (size_t i = 2; i + 1 < seen.size(); ++i) {
        smallest_step = std::min<int>(smallest_step, seen[i] - seen[i - 1]);
    }
    Check(seen.size() < 20 && smallest_step >= 2, "older frames are skipped, not queued");
}

void TestStop() {
    std::cout << "stop" << std::endl;
    std::vector<int64_t> seen;
    auto camera = std::make_shared<FakeCamera>();
    Detect(camera, seen).reset();
    Check(seen.empty(), "without a frame");

    auto detection = Detect(camera, seen);
    camera->Give(Frame(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    camera->Give(Frame(2));
    detection.reset();
    Check(seen.size() == 1, "while the model runs");

    seen.clear();
    detection = Detect(camera, seen, false);
    camera->Give(Frame(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    detection.reset();
    Check(seen.empty(), "running: false reads no frames");

    detection = Detect(camera, seen);
    camera->Give(Frame(1, -1));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    detection.reset();
    Check(seen.empty(), "skips frames in CPU memory");
    camera->Give(Frame(1));
    Check(seen.empty(), "a camera that outlives it gives no more frames");
}

// Fails from the third frame on.
class BrokenDetector : public BaseDetector {
  public:
    std::optional<DetectionResults> Detect(const FrameBufferRef &) override {
        return ++count_ < 3 ? std::optional<DetectionResults>(std::in_place) : std::nullopt;
    }

  private:
    int count_ = 0;
};

void TestBrokenModel() {
    std::cout << "a model that breaks" << std::endl;
    auto camera = std::make_shared<FakeCamera>();
    ObjectDetection detection(camera, std::make_unique<BrokenDetector>(), "", true, true);
    int answers = 0;
    const auto subscription = detection.Subscribe([&](const DetectionResults &) {
        ++answers;
    });
    bool worked = false;
    for (int i = 1; i <= 5; ++i) {
        camera->Give(Frame(i));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        worked = worked || (i == 2 && detection.GetLatestResults());
    }
    Check(worked && answers == 2, "a failure is not an answer without objects");
    Check(!detection.GetLatestResults() && detection.failed(), "and the last answer goes away");
    detection.SetRunning(false);
    Check(!detection.failed(), "off: no longer failed");
}

void TestSwitch() {
    std::cout << "switched off and on" << std::endl;
    std::vector<int64_t> seen;
    auto camera = std::make_shared<FakeCamera>();
    auto detection = Detect(camera, seen, false);
    int answers = 0;
    const auto subscription = detection->Subscribe([&](const DetectionResults &) {
        ++answers;
    });
    const auto give = [&](int number, int wait_ms) {
        camera->Give(Frame(number));
        std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
    };

    detection->SetRunning(true);
    give(1, 80);
    Check(detection->GetLatestResults() && answers == 1, "looks once it is on");

    give(2, 20);
    detection->SetRunning(false);
    Check(!detection->GetLatestResults(), "off: the last answer goes away at once");
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    Check(!detection->GetLatestResults() && answers == 1, "and the one in work does not come back");
    give(3, 80);
    Check(seen.size() == 2, "off: reads no frames");

    detection->SetRunning(true);
    detection->SetRunning(true);
    give(4, 80);
    const auto results = detection->GetLatestResults();
    Check(results && results->timestamp_us == 4, "on again");
    detection->SetRunning(true);
    Check(detection->GetLatestResults() == results, "on twice changes nothing");
}

} // namespace

int main() {
    TestSwitch();
    TestBrokenModel();
    TestNewestFrame();
    TestStop();
    std::cout << (g_failures ? "FAILED" : "passed") << std::endl;
    return g_failures ? 1 : 0;
}
