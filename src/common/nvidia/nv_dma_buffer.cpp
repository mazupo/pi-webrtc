#include "common/nvidia/nv_dma_buffer.h"

#include <cstring>
#include <utility>

#include <api/make_ref_counted.h>
#include <nvbufsurftransform.h>

#include "common/logging.h"

namespace {

std::unique_ptr<NvDmaBuffer> Allocate(int width, int height, NvBufSurfaceColorFormat format,
                                      NvBufSurfaceLayout layout) {
    NvBufSurfaceAllocateParams params{};
    params.params.width = width;
    params.params.height = height;
    params.params.layout = layout;
    params.params.colorFormat = format;
    params.params.memType = NVBUF_MEM_SURFACE_ARRAY;
    params.memtag = NvBufSurfaceTag_VIDEO_CONVERT;

    NvBufSurface *surface = nullptr;
    if (NvBufSurfaceAllocate(&surface, 1, &params) != 0 || !surface) {
        ERROR_PRINT("Failed to allocate a %dx%d NvBuffer", width, height);
        return nullptr;
    }
    surface->numFilled = 1;
    return std::make_unique<NvDmaBuffer>(surface);
}

class NvDmaFrame : public FrameBuffer {
  public:
    using FrameBuffer::FrameBuffer;

    webrtc::scoped_refptr<webrtc::I420BufferInterface> ToI420() override {
        auto i420 = webrtc::I420Buffer::Create(width(), height());
        auto picture = NvDmaBuffer::CreatePitch(width(), height(), NVBUF_COLOR_FORMAT_YUV420);
        if (!picture || !picture->ConvertFrom(GetDmaFd()) ||
            !picture->ReadTo(i420->MutableDataY())) {
            ERROR_PRINT("Failed to read a DMA buffer");
            i420->InitializeData();
        }
        return i420;
    }
};

} // namespace

std::unique_ptr<NvDmaBuffer> NvDmaBuffer::Create(int width, int height) {
    auto buffer = Allocate(width, height, NVBUF_COLOR_FORMAT_NV12, NVBUF_LAYOUT_BLOCK_LINEAR);
    if (buffer) {
        buffer->picture_ = CudaPicture::Map(buffer->surface_, width, height);
    }
    return buffer && buffer->picture_ ? std::move(buffer) : nullptr;
}

std::unique_ptr<NvDmaBuffer> NvDmaBuffer::CreatePitch(int width, int height,
                                                      NvBufSurfaceColorFormat format) {
    return Allocate(width, height, format, NVBUF_LAYOUT_PITCH);
}

NvDmaBuffer::~NvDmaBuffer() {
    picture_.reset();
    NvBufSurfaceDestroy(surface_);
}

bool NvDmaBuffer::CopyFrom(const CudaPicture &from, const CudaStream &stream) {
    return picture_->CopyFrom(from, stream) && stream.Wait();
}

bool NvDmaBuffer::ConvertFrom(int dma_fd) {
    NvBufSurface *from = nullptr;
    NvBufSurfTransformParams params{};
    params.transform_flag = NVBUFSURF_TRANSFORM_FILTER;
    params.transform_filter = NvBufSurfTransformInter_Algo3;
    return NvBufSurfaceFromFd(dma_fd, reinterpret_cast<void **>(&from)) == 0 &&
           NvBufSurfTransform(from, surface_, &params) == NvBufSurfTransformError_Success;
}

FrameBufferRef NvDmaBuffer::ToFrame(timeval timestamp) {
    auto frame = webrtc::make_ref_counted<NvDmaFrame>(
        width(), height(),
        FrameInfo{.size = static_cast<uint32_t>(width() * height() * 3 / 2),
                  .dma_fd = fd(),
                  .format = V4L2_PIX_FMT_NV12,
                  .timestamp = timestamp});
    frame->SetToken(shared_from_this());
    return frame;
}

bool NvDmaBuffer::ReadTo(uint8_t *dst) {
    const auto &picture = surface_->surfaceList[0];
    for (uint32_t plane = 0; plane < picture.planeParams.num_planes; ++plane) {
        if (NvBufSurfaceMap(surface_, 0, plane, NVBUF_MAP_READ) != 0) {
            return false;
        }
        NvBufSurfaceSyncForCpu(surface_, 0, plane);
        const auto *src = static_cast<const uint8_t *>(picture.mappedAddr.addr[plane]);
        const int row_size =
            picture.planeParams.width[plane] * picture.planeParams.bytesPerPix[plane];
        for (uint32_t row = 0; row < picture.planeParams.height[plane]; ++row) {
            memcpy(dst, src + row * picture.planeParams.pitch[plane], row_size);
            dst += row_size;
        }
        NvBufSurfaceUnMap(surface_, 0, plane);
    }
    return true;
}

std::shared_ptr<NvBufferQueue> CreateNvBuffers(int count, int width, int height) {
    auto queue = std::make_shared<NvBufferQueue>(count);
    for (int i = 0; i < count; ++i) {
        if (auto buffer = NvDmaBuffer::Create(width, height)) {
            queue->push(std::move(buffer));
        }
    }
    return queue;
}
