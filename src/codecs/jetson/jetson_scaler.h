#ifndef JETSON_SCALER_H_
#define JETSON_SCALER_H_

#include <functional>
#include <memory>

#include "codecs/frame_processor.h"
#include "common/nvidia/nv_dma_buffer.h"
#include "common/thread_safe_queue.h"
#include "common/worker.h"

class JetsonScaler : public FrameProcessor {
  public:
    struct CaptureTask {
        FrameBufferRef scaled_frame;
        std::function<void(FrameBufferRef)> on_capture;
        int64_t queued_us = 0; // only set while latency tracing is on
    };

    static std::unique_ptr<JetsonScaler> Create(ScalerConfig config);

    JetsonScaler(ScalerConfig config);
    ~JetsonScaler() override;

    void EmplaceBuffer(FrameBufferRef buffer,
                       std::function<void(FrameBufferRef)> on_capture) override;

  protected:
    bool Initialize() override;
    void CaptureBuffer();
    void Start();

  private:
    ScalerConfig config_;
    std::atomic<bool> abort_;
    // Holds a copy of each frame that arrives in CPU memory, such as from a V4L2 loopback device
    // or a raw USB camera.
    std::unique_ptr<NvDmaBuffer> upload_;
    std::unique_ptr<Worker> worker_;
    CudaStream stream_;
    std::shared_ptr<NvBufferQueue> free_buffers_;
    ThreadSafeQueue<CaptureTask> capturing_tasks_;

    // False if the frame does not fit.
    bool Upload(const FrameBufferRef &frame_buffer);
};

#endif
