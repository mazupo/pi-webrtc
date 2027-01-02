#include "common/frame_buffer.h"
#include "common/logging.h"

#include <api/make_ref_counted.h>
#include <third_party/libyuv/include/libyuv.h>

#include <cstring>

namespace {

// Aligning pointer to 64 bytes for improved performance, e.g. use SIMD.
const int kBufferAlignment = 64;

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
        i420_buffer->InitializeData();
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
