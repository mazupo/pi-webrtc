#ifndef LIBARGUS_CAPTURER_H_
#define LIBARGUS_CAPTURER_H_

#include <atomic>
#include <utility>
#include <vector>

#include "capturer/capture_config.h"
#include "capturer/frame_stream.h"
#include "capturer/video_capturer.h"
#include "common/subject.h"
#include "common/worker.h"

// Jetson Multimedia API
#include <Argus/Argus.h>
#include <Argus/BufferStream.h>
#include <Argus/EGLImage.h>
#include <Argus/Stream.h>
#include <EGL/egl.h>
#include <nvbufsurface.h>

class StreamHandler {
  public:
    static constexpr int kBufferCount = 6;

    StreamHandler(int stream_idx, Argus::Size2D<uint32_t> size)
        : stream_idx_(stream_idx),
          size_(size) {}

    ~StreamHandler();

    uint32_t width() const { return size_.width(); }
    uint32_t height() const { return size_.height(); }

    webrtc::scoped_refptr<webrtc::I420BufferInterface> GetI420Frame() {
        return frames_.GetI420Frame();
    }
    Subscription Subscribe(Subject<V4L2FrameBufferRef>::Callback callback) {
        return frames_.Subscribe(std::move(callback));
    }
    bool PrepareBuffers(Argus::OutputStream *stream);
    void StartCapture();
    void StopCapture();
    // After StopCapture(), when nothing reads the last frames any more.
    void ReleaseBuffers();
    // Failed tries since the last frame.
    int failures() const { return failures_; }

  private:
    struct CaptureBuffer {
        int dma_fd = -1;
        NvBufSurface *surface = nullptr;
        Argus::UniqueObj<Argus::Buffer> argus_buffer;
    };

    int stream_idx_;
    Argus::Size2D<uint32_t> size_;
    uint32_t frame_size_ = 0;

    Argus::IBufferOutputStream *i_buffer_stream_ = nullptr;

    std::vector<std::unique_ptr<CaptureBuffer>> buffers_;
    FrameStream frames_;
    std::atomic<int> failures_ = 0;

    std::unique_ptr<Worker> worker_;

    V4L2FrameBufferRef WrapBuffer(int dma_fd, timeval timestamp) const;
    void CaptureImage();
};

class LibargusCapturer : public VideoCapturer {
  public:
    static std::shared_ptr<LibargusCapturer> Create(VideoCaptureConfig config);

    LibargusCapturer(VideoCaptureConfig config);
    ~LibargusCapturer();

    int fps() const override;
    int width(int stream_idx = 0) const override;
    int height(int stream_idx = 0) const override;
    bool has_sub_stream() const override { return num_streams_ > 1; }

    webrtc::scoped_refptr<webrtc::I420BufferInterface> GetI420Frame(int stream_idx = 0) override;

    Subscription Subscribe(Subject<V4L2FrameBufferRef>::Callback callback,
                           int stream_idx = 0) override;

  private:
    int num_streams_;
    VideoCaptureConfig config_;
    std::atomic<int> fps_;

    Argus::CameraDevice *camera_device_ = nullptr;
    std::shared_ptr<Argus::UniqueObj<Argus::CameraProvider>> camera_provider_;
    Argus::UniqueObj<Argus::CaptureSession> capture_session_;
    Argus::ICaptureSession *icapture_session_ = nullptr;
    Argus::UniqueObj<Argus::Request> request_;
    std::vector<Argus::UniqueObj<Argus::OutputStream>> output_streams_;

    std::vector<std::unique_ptr<StreamHandler>> stream_handlers_;

    // Out of range is the main stream.
    StreamHandler &StreamAt(int stream_idx) const;

    void Open() override;
    bool Capture() override;
    void Close() override;
    void InitStreams();

    Argus::SensorMode *FindBestSensorMode(int req_width, int req_height, int req_fps);
};

#endif // LIBARGUS_CAPTURER_H_
