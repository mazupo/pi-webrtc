#ifndef JETSON_DECODER_H_
#define JETSON_DECODER_H_

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "codecs/frame_processor.h"
#include "common/frame_buffer.h"
#include "common/nvidia/nv_dma_buffer.h"
#include "common/thread_safe_queue.h"

#include <NvVideoDecoder.h>

class JetsonDecoder : public FrameProcessor {
  public:
    static std::unique_ptr<JetsonDecoder> Create(DecoderConfig config);

    JetsonDecoder(DecoderConfig config, std::string name);
    ~JetsonDecoder() override;

    void EmplaceBuffer(FrameBufferRef frame_buffer,
                       std::function<void(FrameBufferRef)> on_capture) override;

  protected:
    bool Initialize() override;

  private:
    // Lets the capture thread reach this decoder; emptied and leaked if the thread never stops.
    struct CaptureLink {
        std::mutex mutex;
        JetsonDecoder *decoder;
    };
    NvVideoDecoder *decoder_;
    CaptureLink *capture_link_;
    // Indexes of the input buffers the decoder does not hold.
    std::vector<uint32_t> free_inputs_;
    std::string name_;
    DecoderConfig config_;
    std::atomic<bool> abort_;
    std::atomic<bool> capture_ready_;
    // When the first frame was queued while waiting for the stream size.
    std::chrono::steady_clock::time_point first_input_time_;
    bool waiting_for_size_;
    bool warned_slow_start_;
    // The buffers of the capture plane. Null if CUDA cannot read them.
    std::vector<std::unique_ptr<CudaPicture>> decoded_;
    CudaStream stream_;
    std::shared_ptr<NvBufferQueue> free_buffers_;
    ThreadSafeQueue<std::function<void(FrameBufferRef)>> capturing_tasks_;

    bool CreateVideoDecoder();
    bool AllocateFrameBuffers();
    void Start();
    bool EnsureCapturePlane();
    bool SetupCapturePlane();
    bool PrepareCaptureBuffer();
    void Copy(const NvBuffer &decoded, const std::function<void(FrameBufferRef)> &on_capture);
    bool Stop();
    static bool CapturePlaneDqCallback(struct v4l2_buffer *v4l2_buf, NvBuffer *buffer,
                                       NvBuffer *shared_buffer, void *arg);
};

#endif // JETSON_DECODER_H_
