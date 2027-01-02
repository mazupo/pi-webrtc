#include "capturer/video_capturer.h"

#include <algorithm>
#include <exception>
#include <utility>

#include "codecs/scaler_factory.h"
#include "common/logging.h"

// A camera that fails right after it opens is not opened more often than this.
constexpr auto kMinOpenInterval = std::chrono::seconds(5);
// As many as a hardware decoder has.
constexpr int kUploadBuffers = 8;

VideoCapturer::VideoCapturer(const VideoCaptureConfig &config, std::string name, int num_streams,
                             std::chrono::seconds retry_interval)
    : name_(std::move(name)),
      num_streams_(std::clamp(num_streams, 1, kMaxStreams)),
      live_stream_idx_(config.live_stream_idx),
      fps_(config.fps),
      retry_interval_(retry_interval) {
    SetSize(config.width, config.height, 0);
    SetSize(config.sub_width, config.sub_height, 1);
}

webrtc::scoped_refptr<webrtc::I420BufferInterface> VideoCapturer::GetI420Frame(int stream_idx) {
    auto &stream = streams_[IndexOf(stream_idx)];
    std::lock_guard<std::mutex> convert_lock(stream.convert_mutex);
    // Publish() may replace the latest frame during the conversion.
    FrameBufferRef frame;
    {
        std::lock_guard<std::mutex> lock(stream.mutex);
        frame = stream.latest;
    }
    return frame ? frame->ToI420() : nullptr;
}

Subscription VideoCapturer::Subscribe(Subject<FrameBufferRef>::Callback callback, int stream_idx) {
    return streams_[IndexOf(stream_idx)].subject.Subscribe(std::move(callback));
}

void VideoCapturer::SetSize(int width, int height, int stream_idx) {
    streams_[stream_idx].width = width;
    streams_[stream_idx].height = height;
}

void VideoCapturer::Publish(const FrameBufferRef &frame, int stream_idx) {
    const uint32_t format = frame->format();
    if (use_dma_buffers_ && frame->GetDmaFd() <= 0 &&
        (format == V4L2_PIX_FMT_YUV420 || format == V4L2_PIX_FMT_YUYV)) {
        streams_[stream_idx].Upload(frame);
    } else {
        streams_[stream_idx].Publish(frame);
    }
}

void VideoCapturer::Stream::Publish(const FrameBufferRef &frame) {
    {
        std::lock_guard<std::mutex> lock(mutex);
        latest = frame;
    }
    subject.Next(frame);
}

void VideoCapturer::Stream::Upload(const FrameBufferRef &frame) {
    if (!uploader || upload_width != frame->width() || upload_height != frame->height()) {
        upload_width = frame->width();
        upload_height = frame->height();
        uploader =
            CreateHwScaler({upload_width, upload_height, upload_width, upload_height,
                            frame->format(), false, true, frame->plane_height(), kUploadBuffers});
    }
    if (!uploader) {
        Publish(frame);
        return;
    }
    uploader->EmplaceBuffer(frame, [this](FrameBufferRef uploaded) {
        Publish(uploaded);
    });
}

void VideoCapturer::ClearFrames() {
    for (auto &stream : streams_) {
        std::scoped_lock lock(stream.convert_mutex, stream.mutex);
        stream.latest = nullptr;
    }
}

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
