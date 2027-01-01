#ifndef LIBCAMERA_CAPTURER_H_
#define LIBCAMERA_CAPTURER_H_

#include <atomic>
#include <mutex>
#include <vector>

#include <libcamera/libcamera.h>

#include "capturer/capture_config.h"
#include "capturer/video_capturer.h"
#include "common/v4l2_frame_buffer.h"

class LibcameraCapturer : public VideoCapturer {
  public:
    static std::shared_ptr<LibcameraCapturer> Create(VideoCaptureConfig config);

    LibcameraCapturer(VideoCaptureConfig config);
    ~LibcameraCapturer() override;

    bool SetControls(int key, double value) override;

  private:
    static constexpr int kBufferCount = 2;

    int camera_id_;
    int rotation_;
    uint32_t format_;
    CameraControls requested_controls_;
    std::mutex control_mutex_; // guards controls_ and is_controls_updated_
    bool is_controls_updated_;
    std::atomic<bool> capturing_; // from the first request until the camera is lost or closed

    std::shared_ptr<libcamera::CameraManager> cm_;
    std::shared_ptr<libcamera::Camera> camera_;
    std::unique_ptr<libcamera::CameraConfiguration> camera_config_;
    std::unique_ptr<libcamera::FrameBufferAllocator> allocator_;
    std::vector<std::unique_ptr<libcamera::FrameBuffer>> heap_buffers_;
    std::vector<std::unique_ptr<libcamera::Request>> requests_;
    libcamera::ControlList controls_;
    std::map<int, std::pair<void *, unsigned int>> mapped_buffers_;

    void Open() override;
    bool Capture() override;
    void Close() override;
    void InitCamera();
    void InitControls();
    void AllocateBuffer();
    // Empty without a dma heap.
    std::vector<libcamera::FrameBuffer *> AllocateHeapBuffers(unsigned int frame_size);
    std::vector<libcamera::FrameBuffer *> AllocateIspBuffers(libcamera::Stream *stream);
    void StartCamera();
    void RequestComplete(libcamera::Request *request);
};

#endif
