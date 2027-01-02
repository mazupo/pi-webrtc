#ifndef VIDEO_RECORDER_H_
#define VIDEO_RECORDER_H_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>

extern "C" {
#include <libavcodec/avcodec.h>
}

#include "codecs/frame_processor.h"
#include "common/frame_buffer.h"
#include "common/thread_safe_queue.h"
#include "recorder/recorder.h"
#if defined(JETSON_PLATFORM)
#include "common/nvidia/nv_dma_buffer.h"
#endif

class VideoRecorder : public Recorder<FrameBufferRef> {
  public:
    // Records with the hardware encoder when hw_accel is set and the device has one.
    static std::unique_ptr<VideoRecorder> Create(int width, int height, int fps, bool hw_accel);
    VideoRecorder(int width, int height, int fps, bool use_hw);
    void OnBuffer(FrameBufferRef buffer) override;
    void OnStart() override final;
    void OnStop() override final;
    // Only in OnPacketed().
    timeval start_time() const { return base_time_; }

  protected:
    bool ConsumeBuffer() override;

  private:
    int fps;
    int width;
    int height;
    bool use_hw_;
    uint32_t format_;
    struct QueuedFrame {
        FrameBufferRef frame;
        std::chrono::steady_clock::time_point encode_at;
    };
    ThreadSafeQueue<QueuedFrame> frame_buffer_queue;
#if defined(JETSON_PLATFORM)
    std::unique_ptr<CudaStream> stream_;
    std::shared_ptr<NvBufferQueue> free_buffers_;
#endif
    std::mutex encoder_mtx_;
    struct timeval base_time_;
    std::atomic<bool> base_time_initialized;
    int64_t last_pts_ = -1;
    std::unique_ptr<FrameProcessor> encoder_;

    void InitializeEncoderCtx(AVCodecContext *&encoder) override;
    FrameBufferRef Copy(const FrameBufferRef &frame);
    void Encode(FrameBufferRef frame_buffer);
    void OnEncoded(const void *start, uint32_t length, timeval timestamp, bool is_keyframe);
    bool IsEncoderReady();
};

#endif // VIDEO_RECORDER_H_
