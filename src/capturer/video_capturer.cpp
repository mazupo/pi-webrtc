#include "capturer/video_capturer.h"

#include <exception>
#include <utility>

#include "common/logging.h"

// A camera that fails right after it opens is not opened more often than this.
constexpr auto kMinOpenInterval = std::chrono::seconds(5);

VideoCapturer::VideoCapturer(std::string name, std::chrono::seconds retry_interval)
    : name_(std::move(name)),
      retry_interval_(retry_interval) {}

void VideoCapturer::Start() {
    worker_ = std::make_unique<Worker>("Video Capturer", [this]() {
        KeepOpen();
    });
    worker_->Run();
}

void VideoCapturer::Stop() {
    wait_.Stop();
    worker_.reset();
}

bool VideoCapturer::Lost(const std::string &reason) {
    if (!wait_.stopped()) {
        WARN_PRINT("Lost %s (%s); opening it again.", name_.c_str(), reason.c_str());
    }
    return false;
}

void VideoCapturer::KeepOpen() {
    if (wait_.stopped()) {
        return;
    }
    try {
        Open();
    } catch (const std::exception &e) {
        Close();
        if (!wait_.stopped() && failed_opens_.Add()) {
            WARN_PRINT("Could not open %s: %s; retrying every %d s.", name_.c_str(), e.what(),
                       static_cast<int>(retry_interval_.count()));
        }
        wait_.For(retry_interval_);
        return;
    }
    INFO_PRINT("Opened %s.", name_.c_str());
    const auto opened_at = std::chrono::steady_clock::now();
    while (!wait_.stopped() && Capture()) {
    }
    Close();
    wait_.For(opened_at + kMinOpenInterval - std::chrono::steady_clock::now());
}
