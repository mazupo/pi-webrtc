#ifndef COMMON_NVIDIA_NV_DMA_BUFFER_H_
#define COMMON_NVIDIA_NV_DMA_BUFFER_H_

#include <cstdint>
#include <memory>

#include <nvbufsurface.h>

#include "common/frame_buffer.h"
#include "common/nvidia/cuda_picture.h"
#include "common/thread_safe_queue.h"

// A picture in the memory of the Jetson hardware.
class NvDmaBuffer : public std::enable_shared_from_this<NvDmaBuffer> {
  public:
    // Null on failure. NV12, as the video encoder reads it.
    static std::unique_ptr<NvDmaBuffer> Create(int width, int height);
    // Any format, row by row, for the CPU or other libraries. Has no picture().
    static std::unique_ptr<NvDmaBuffer> CreatePitch(int width, int height,
                                                    NvBufSurfaceColorFormat format);
    explicit NvDmaBuffer(NvBufSurface *surface)
        : surface_(surface) {}
    ~NvDmaBuffer();
    NvDmaBuffer(const NvDmaBuffer &) = delete;
    NvDmaBuffer &operator=(const NvDmaBuffer &) = delete;

    int width() const { return surface_->surfaceList[0].width; }
    int height() const { return surface_->surfaceList[0].height; }
    int fd() const { return static_cast<int>(surface_->surfaceList[0].bufferDesc); }
    NvBufSurface *surface() const { return surface_; }
    CudaPicture &picture() const { return *picture_; }

    // Scales if the sizes differ.
    bool CopyFrom(const CudaPicture &from, const CudaStream &stream);
    // From any format, but slower.
    bool ConvertFrom(int dma_fd);
    // The frame holds this buffer as its token.
    FrameBufferRef ToFrame(timeval timestamp);
    // Writes the planes one after the other, without padding.
    bool ReadTo(uint8_t *dst);

  private:
    NvBufSurface *const surface_;
    std::unique_ptr<CudaPicture> picture_;
};

using NvBufferQueue = ThreadSafeQueue<std::unique_ptr<NvDmaBuffer>>;

// Fewer if there is no memory for all.
std::shared_ptr<NvBufferQueue> CreateNvBuffers(int count, int width, int height);

#endif // COMMON_NVIDIA_NV_DMA_BUFFER_H_
