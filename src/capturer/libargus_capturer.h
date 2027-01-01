#ifndef LIBARGUS_CAPTURER_H_
#define LIBARGUS_CAPTURER_H_

#include <atomic>
#include <vector>

#include "capturer/capture_config.h"
#include "capturer/video_capturer.h"
#include "common/worker.h"

// Jetson Multimedia API
#include <Argus/Argus.h>
#include <Argus/BufferStream.h>
#include <Argus/EGLImage.h>
#include <Argus/Stream.h>
#include <EGL/egl.h>
#include <nvbufsurface.h>

class LibargusCapturer : public VideoCapturer {
  public:
    static std::shared_ptr<LibargusCapturer> Create(VideoCaptureConfig config);

    LibargusCapturer(VideoCaptureConfig config);
    ~LibargusCapturer();

  private:
    // One output stream, on its own thread.
    class StreamHandler {
      public:
        static constexpr int kBufferCount = 6;

        StreamHandler(LibargusCapturer &capturer, int stream_idx)
            : capturer_(capturer),
              stream_idx_(stream_idx) {}
        ~StreamHandler();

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

        LibargusCapturer &capturer_;
        const int stream_idx_;
        Argus::IBufferOutputStream *i_buffer_stream_ = nullptr;
        std::vector<std::unique_ptr<CaptureBuffer>> buffers_;
        std::atomic<int> failures_ = 0;
        std::unique_ptr<Worker> worker_;

        int width() const { return capturer_.width(stream_idx_); }
        int height() const { return capturer_.height(stream_idx_); }
        V4L2FrameBufferRef WrapBuffer(int dma_fd, timeval timestamp) const;
        void CaptureImage();
    };

    VideoCaptureConfig config_;

    Argus::CameraDevice *camera_device_ = nullptr;
    std::shared_ptr<Argus::UniqueObj<Argus::CameraProvider>> camera_provider_;
    Argus::UniqueObj<Argus::CaptureSession> capture_session_;
    Argus::ICaptureSession *icapture_session_ = nullptr;
    Argus::UniqueObj<Argus::Request> request_;
    std::vector<Argus::UniqueObj<Argus::OutputStream>> output_streams_;

    std::vector<std::unique_ptr<StreamHandler>> stream_handlers_;

    void Open() override;
    bool Capture() override;
    void Close() override;
    void InitStreams();

    Argus::SensorMode *FindBestSensorMode(int req_width, int req_height, int req_fps);
};

#endif // LIBARGUS_CAPTURER_H_
