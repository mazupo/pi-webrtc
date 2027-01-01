#include "common/frame_buffer.h"
#include "common/logging.h"

#include <api/make_ref_counted.h>
#include <third_party/libyuv/include/libyuv.h>
#if defined(USE_LIBARGUS_CAPTURE)
#include <nvbufsurface.h>
#include <nvbufsurftransform.h>
#endif

#include <cstring>

namespace {

// Aligning pointer to 64 bytes for improved performance, e.g. use SIMD.
const int kBufferAlignment = 64;

#if defined(USE_LIBARGUS_CAPTURE)

int ReadDmaBuffer(int src_dma_fd, uint8_t *dst_addr, size_t dst_size) {
    if (src_dma_fd <= 0)
        return -1;

    int ret = -1;

    NvBufSurface *nvbuf_surf = 0;
    ret = NvBufSurfaceFromFd(src_dma_fd, (void **)(&nvbuf_surf));
    if (ret != 0) {
        return -1;
    }

    int offset = 0;

    for (int plane = 0; plane < nvbuf_surf->surfaceList->planeParams.num_planes; ++plane) {
        NvBufSurfaceMap(nvbuf_surf, 0, plane, NVBUF_MAP_READ);
        NvBufSurfaceSyncForCpu(nvbuf_surf, 0, plane);

        uint8_t *src_addr = static_cast<uint8_t *>(nvbuf_surf->surfaceList->mappedAddr.addr[plane]);
        int row_size = nvbuf_surf->surfaceList->planeParams.width[plane] *
                       nvbuf_surf->surfaceList->planeParams.bytesPerPix[plane];

        for (uint row = 0; row < nvbuf_surf->surfaceList->planeParams.height[plane]; ++row) {
            memcpy(dst_addr + offset,
                   src_addr + row * nvbuf_surf->surfaceList->planeParams.pitch[plane], row_size);
            offset += row_size;
        }

        NvBufSurfaceSyncForDevice(nvbuf_surf, 0, plane);
        ret = NvBufSurfaceUnMap(nvbuf_surf, 0, plane);
        if (ret < 0) {
            ERROR_PRINT("Error while Unmapping buffer");
            return ret;
        }
    }

    return 0;
}

int NvConvertToI420(int src_dma_fd, uint8_t *dst_addr, size_t dst_size, int width, int height) {
    NvBufSurface *src_surface = nullptr;
    if (NvBufSurfaceFromFd(src_dma_fd, (void **)(&src_surface)) != 0) {
        return -1;
    }

    NvBufSurfaceAllocateParams params{};
    params.params.width = width;
    params.params.height = height;
    params.params.layout = NVBUF_LAYOUT_PITCH;
    params.params.colorFormat = NVBUF_COLOR_FORMAT_YUV420;
    params.params.memType = NVBUF_MEM_SURFACE_ARRAY;
    params.memtag = NvBufSurfaceTag_CAMERA;

    NvBufSurface *dst_surface = nullptr;
    if (NvBufSurfaceAllocate(&dst_surface, 1, &params) != 0) {
        return -1;
    }
    dst_surface->numFilled = 1;

    NvBufSurfTransformParams transform_params{};
    transform_params.transform_flag = NVBUFSURF_TRANSFORM_FILTER;
    transform_params.transform_flip = NvBufSurfTransform_None;
    transform_params.transform_filter = NvBufSurfTransformInter_Algo3;

    int ret = NvBufSurfTransform(src_surface, dst_surface, &transform_params);
    if (ret == NvBufSurfTransformError_Success) {
        ret = ReadDmaBuffer(static_cast<int>(dst_surface->surfaceList[0].bufferDesc), dst_addr,
                            dst_size);
    }

    NvBufSurfaceDestroy(dst_surface);

    return ret;
}

#endif // USE_LIBARGUS_CAPTURE

} // namespace

webrtc::scoped_refptr<FrameBuffer> FrameBuffer::Create(int width, int height, int size,
                                                       uint32_t format) {
    std::unique_ptr<uint8_t, webrtc::AlignedFreeDeleter> data(
        static_cast<uint8_t *>(webrtc::AlignedMalloc(size, kBufferAlignment)));
    auto frame = Create(
        width, height, {.data = data.get(), .size = static_cast<uint32_t>(size), .format = format});
    frame->own_data_ = std::move(data);
    return frame;
}

webrtc::scoped_refptr<FrameBuffer> FrameBuffer::Create(int width, int height, FrameInfo info) {
    return webrtc::make_ref_counted<FrameBuffer>(width, height, info);
}

FrameBuffer::FrameBuffer(int width, int height, FrameInfo info)
    : width_(width),
      height_(height),
      info_(info),
      stride_(width),
      plane_height_(height) {}

webrtc::scoped_refptr<webrtc::I420BufferInterface> FrameBuffer::ToI420() {
    webrtc::scoped_refptr<webrtc::I420Buffer> i420_buffer(
        webrtc::I420Buffer::Create(width_, height_));
    i420_buffer->InitializeData();

    const uint8_t *src = static_cast<const uint8_t *>(Data());

    if (info_.format == V4L2_PIX_FMT_YUV420) {
        const uint8_t *src_u = src + stride_ * plane_height_;
        const uint8_t *src_v = src_u + (stride_ / 2) * (plane_height_ / 2);
        libyuv::I420Copy(src, stride_, src_u, stride_ / 2, src_v, stride_ / 2,
                         i420_buffer->MutableDataY(), i420_buffer->StrideY(),
                         i420_buffer->MutableDataU(), i420_buffer->StrideU(),
                         i420_buffer->MutableDataV(), i420_buffer->StrideV(), width_, height_);
        return i420_buffer;
    }

#if defined(USE_LIBARGUS_CAPTURE)
    if (info_.dma_fd > 0) {
        if (NvConvertToI420(info_.dma_fd, i420_buffer->MutableDataY(), info_.size, width_,
                            height_) < 0) {
            ERROR_PRINT("NvConvertToI420 Failed");
        }
        return i420_buffer;
    }
#endif

    if (info_.format == V4L2_PIX_FMT_NV12) {
        libyuv::NV12ToI420(src, stride_, src + stride_ * plane_height_, stride_,
                           i420_buffer->MutableDataY(), i420_buffer->StrideY(),
                           i420_buffer->MutableDataU(), i420_buffer->StrideU(),
                           i420_buffer->MutableDataV(), i420_buffer->StrideV(), width_, height_);
        return i420_buffer;
    }

    if (libyuv::ConvertToI420(src, info_.size, i420_buffer->MutableDataY(), i420_buffer->StrideY(),
                              i420_buffer->MutableDataU(), i420_buffer->StrideU(),
                              i420_buffer->MutableDataV(), i420_buffer->StrideV(), 0, 0, width_,
                              height_, width_, height_, libyuv::kRotate0, info_.format) != 0) {
        ERROR_PRINT("libyuv ConvertToI420 Failed");
    }

    return i420_buffer;
}

uint8_t *FrameBuffer::MutableData() {
    if (!own_data_) {
        throw std::runtime_error("This frame does not own its memory; write into a Clone().");
    }
    return own_data_.get();
}

void FrameBuffer::SetLayout(int stride, int plane_height) {
    stride_ = stride;
    plane_height_ = plane_height;
}

webrtc::scoped_refptr<FrameBuffer> FrameBuffer::Clone() const {
    auto clone = Create(width_, height_, info_.size, info_.format);
    memcpy(clone->MutableData(), Data(), info_.size);
    clone->SetLayout(stride_, plane_height_);
    clone->info_.is_keyframe = info_.is_keyframe;
    clone->info_.timestamp = info_.timestamp;
    return clone;
}
