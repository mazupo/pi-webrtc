#ifndef LIBARGUS_CAPTURER_H_
#define LIBARGUS_CAPTURER_H_

#include <array>
#include <memory>
#include <mutex>
#include <vector>

#include "capturer/capture_config.h"
#include "capturer/video_capturer.h"
#include "common/nvidia/nv_dma_buffer.h"

// Jetson Multimedia API
#include <Argus/Argus.h>
#include <Argus/BufferStream.h>
#include <Argus/Stream.h>

class LibargusCapturer : public VideoCapturer {
  public:
    static std::shared_ptr<LibargusCapturer> Create(VideoCaptureConfig config);

    LibargusCapturer(VideoCaptureConfig config);
    ~LibargusCapturer();

  private:
    // Argus needs 3, and up to 3 frames are in use.
    static constexpr int kBufferCount = 8;

    struct CaptureBuffer {
        std::shared_ptr<NvDmaBuffer> memory;
        Argus::UniqueObj<Argus::Buffer> argus_buffer;
    };

    // Takes buffers back from any thread, until the streams are gone.
    struct Returns {
        std::mutex mutex;
        bool open = true;
    };

    VideoCaptureConfig config_;

    std::shared_ptr<Argus::UniqueObj<Argus::CameraProvider>> camera_provider_;
    Argus::UniqueObj<Argus::CaptureSession> capture_session_;
    Argus::UniqueObj<Argus::Request> request_;
    std::vector<Argus::UniqueObj<Argus::OutputStream>> output_streams_;
    std::array<std::array<CaptureBuffer, kBufferCount>, kMaxStreams> buffers_;
    std::shared_ptr<Returns> returns_;
    int failures_ = 0; // since the last frame

    void Open() override;
    bool Capture() override;
    void Close() override;
    void InitStreams();
    void PrepareBuffers(int stream_idx);
    bool CaptureStream(int stream_idx);
};

#endif // LIBARGUS_CAPTURER_H_
