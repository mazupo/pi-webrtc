#include "codecs/v4l2/v4l2_codec.h"
#include "common/latency_tracer.h"
#include "common/logging.h"
#include <algorithm>
#include <cstring>
#include <sys/ioctl.h>

namespace {

void CopyRows(uint8_t *dst, int dst_stride, const uint8_t *src, int src_stride, int row_bytes,
              int rows) {
    for (int i = 0; i < rows; i++) {
        memcpy(dst + i * dst_stride, src + i * src_stride, row_bytes);
    }
}

} // namespace

V4L2Codec::V4L2Codec()
    : fd_(-1),
      width_(0),
      height_(0),
      dst_fmt_(0),
      abort_(false) {}

V4L2Codec::~V4L2Codec() {
    abort_ = true;

    if (fd_ < 0) {
        return;
    }

    // Stopping the queues wakes the worker from select() instead of waiting out its timeout.
    v4l2_util::StreamOff(fd_, output_.type);
    v4l2_util::StreamOff(fd_, capture_.type);
    worker_.reset();

    v4l2_util::DeallocateBuffer(fd_, &output_);
    v4l2_util::DeallocateBuffer(fd_, &capture_);

    v4l2_util::CloseDevice(fd_);
}

bool V4L2Codec::Open(const char *file_name) {
    file_name_ = file_name;
    fd_ = v4l2_util::OpenDevice(file_name);
    if (fd_ < 0) {
        return false;
    }
    return true;
}

bool V4L2Codec::SetFps(uint32_t fps) { return v4l2_util::SetFps(fd_, output_.type, fps); }

bool V4L2Codec::SetExtCtrl(uint32_t id, int32_t value) {
    return v4l2_util::SetExtCtrl(fd_, id, value);
}

bool V4L2Codec::SetupOutputBuffer(int width, int height, uint32_t pix_fmt, v4l2_memory memory,
                                  int buffer_num, uint32_t sizeimage) {
    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    return PrepareBuffer(&output_, width, height, pix_fmt, type, memory, buffer_num, false,
                         sizeimage);
}

bool V4L2Codec::SetupCaptureBuffer(int width, int height, uint32_t pix_fmt, v4l2_memory memory,
                                   int buffer_num, bool exp_dmafd, bool allow_padding) {
    width_ = width;
    height_ = height;
    dst_fmt_ = pix_fmt;
    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    return PrepareBuffer(&capture_, width, height, pix_fmt, type, memory, buffer_num, exp_dmafd, 0,
                         allow_padding);
}

bool V4L2Codec::SetOutputCrop(int width, int height) {
    return v4l2_util::SetCrop(fd_, output_.type, width, height);
}

bool V4L2Codec::PrepareBuffer(V4L2BufferGroup *gbuffer, int width, int height, uint32_t pix_fmt,
                              v4l2_buf_type type, v4l2_memory memory, int buffer_num,
                              bool has_dmafd, uint32_t sizeimage, bool allow_padding) {
    if (!v4l2_util::InitBuffer(fd_, gbuffer, type, memory, has_dmafd)) {
        return false;
    }

    if (!v4l2_util::SetFormat(fd_, gbuffer, width, height, pix_fmt, sizeimage, allow_padding)) {
        return false;
    }

    if (!v4l2_util::AllocateBuffer(fd_, gbuffer, buffer_num)) {
        return false;
    }

    if (type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) {
        for (int i = 0; i < buffer_num; i++) {
            output_buffer_index_.push(i);
        }
    } else if (type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) {
        if (!v4l2_util::QueueBuffers(fd_, gbuffer)) {
            return false;
        }
    }

    return true;
}

bool V4L2Codec::SubscribeEvent(uint32_t ev_type) { return v4l2_util::SubscribeEvent(fd_, ev_type); }

void V4L2Codec::HandleEvent() {
    struct v4l2_event ev;
    while (!ioctl(fd_, VIDIOC_DQEVENT, &ev)) {
        switch (ev.type) {
            case V4L2_EVENT_SOURCE_CHANGE:
                DEBUG_PRINT("Source changed!");
                v4l2_util::StreamOff(fd_, capture_.type);
                v4l2_util::DeallocateBuffer(fd_, &capture_);
                v4l2_util::SetFormat(fd_, &capture_, 0, 0, dst_fmt_);
                v4l2_util::AllocateBuffer(fd_, &capture_, capture_.buffers.size());
                v4l2_util::StreamOn(fd_, capture_.type);
                break;
            case V4L2_EVENT_EOS:
                DEBUG_PRINT("EOS!");
                exit(EXIT_FAILURE);
                break;
        }
    }
}

void V4L2Codec::Start() {
    if (output_.type != V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) {
        ERROR_PRINT("Output buffer is not set for device: %s", file_name_);
        exit(EXIT_FAILURE);
    }
    if (capture_.type != V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) {
        ERROR_PRINT("Capture buffer is not set for device: %s", file_name_);
        exit(EXIT_FAILURE);
    }

    v4l2_util::StreamOn(fd_, output_.type);
    v4l2_util::StreamOn(fd_, capture_.type);

    abort_ = false;
    worker_ = std::make_unique<Worker>(file_name_, [this]() {
        CaptureBuffer();
    });
    worker_->Run();
}

void V4L2Codec::EmplaceBuffer(FrameBufferRef buffer,
                              std::function<void(FrameBufferRef)> on_capture) {
    auto item =
        input_wait_ms_ > 0 ? output_buffer_index_.pop(input_wait_ms_) : output_buffer_index_.pop();
    if (!item) {
        if (latency::Enabled()) {
            latency::Count(latency::Counter::kV4L2NoBuffer);
        }
        return;
    }
    auto index = item.value();

    v4l2_buffer *buf = &output_.buffers[index].inner;
    if (output_.memory == V4L2_MEMORY_DMABUF) {
        // An odd-height frame's payload is a few bytes short of sizeimage, which vb2 needs as the
        // plane length; the dmabuf itself is page-aligned and holds it.
        buf->m.planes[0].m.fd = buffer->GetDmaFd();
        buf->m.planes[0].length = std::max(buffer->size(), output_.sizeimage);
        buf->m.planes[0].bytesused = buffer->size();
    } else if (NeedsRepack(buffer)) {
        CopyPlanes(buffer, static_cast<uint8_t *>(output_.buffers[index].start));
        buf->m.planes[0].bytesused = output_.sizeimage;
    } else {
        if (buffer->size() > output_.buffers[index].length) {
            ERROR_PRINT("Frame (%u bytes) exceeds the input buffer (%u bytes) of %s",
                        buffer->size(), output_.buffers[index].length, file_name_);
            output_buffer_index_.push(index);
            return;
        }
        memcpy((uint8_t *)output_.buffers[index].start, (uint8_t *)buffer->Data(), buffer->size());
        buf->m.planes[0].bytesused = buffer->size();
    }

    if (!v4l2_util::QueueBuffer(fd_, buf)) {
        ERROR_PRINT("QueueBuffer V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE. fd(%d) at index %d", fd_,
                    index);
        output_buffer_index_.push(index);
        return;
    }

    if (latency::Enabled()) {
        const int64_t queued_us = latency::NowUs();
        const latency::Stage stage = dwell_stage_;
        capturing_tasks_.push([on_capture, queued_us, stage](FrameBufferRef encoded_buffer) {
            latency::RecordSince(stage, queued_us);
            on_capture(encoded_buffer);
        });
        return;
    }

    capturing_tasks_.push(on_capture);
}

bool V4L2Codec::NeedsRepack(FrameBufferRef buffer) const {
    auto format = buffer->format();
    return (format == V4L2_PIX_FMT_YUV420 || format == V4L2_PIX_FMT_NV12) &&
           (buffer->stride() != static_cast<int>(output_.bytesperline) ||
            buffer->plane_height() != static_cast<int>(output_.height));
}

void V4L2Codec::CopyPlanes(FrameBufferRef buffer, uint8_t *dst) const {
    const auto *src = static_cast<const uint8_t *>(buffer->Data());
    int width = buffer->width();
    int height = buffer->height();
    int src_stride = buffer->stride();
    int dst_stride = output_.bytesperline;
    const uint8_t *src_chroma = src + src_stride * buffer->plane_height();
    uint8_t *dst_chroma = dst + dst_stride * output_.height;

    CopyRows(dst, dst_stride, src, src_stride, width, height);
    if (buffer->format() == V4L2_PIX_FMT_NV12) {
        CopyRows(dst_chroma, dst_stride, src_chroma, src_stride, width, height / 2);
        return;
    }
    int src_u_size = (src_stride / 2) * (buffer->plane_height() / 2);
    int dst_u_size = (dst_stride / 2) * (output_.height / 2);
    CopyRows(dst_chroma, dst_stride / 2, src_chroma, src_stride / 2, width / 2, height / 2);
    CopyRows(dst_chroma + dst_u_size, dst_stride / 2, src_chroma + src_u_size, src_stride / 2,
             width / 2, height / 2);
}

bool V4L2Codec::CaptureBuffer() {

    if (abort_) {
        return false;
    }

    fd_set rd_fds; /* capture done */
    fd_set wr_fds; /* output done */
    fd_set ex_fds; /* events */
    FD_ZERO(&rd_fds);
    FD_SET(fd_, &rd_fds);
    FD_ZERO(&wr_fds);
    FD_SET(fd_, &wr_fds);
    FD_ZERO(&ex_fds);
    FD_SET(fd_, &ex_fds);
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 200000;

    int r = select(fd_ + 1, &rd_fds, &wr_fds, &ex_fds, &tv);

    if (abort_) {
        return false;
    } else if (r <= 0) { // failed or timeout
        return false;
    }

    // A decoder holds several inputs before its first output, so free each side as it completes.
    if (FD_ISSET(fd_, &wr_fds)) {
        struct v4l2_buffer buf = {};
        struct v4l2_plane planes = {};
        buf.memory = output_.memory;
        buf.length = 1;
        buf.m.planes = &planes;
        buf.type = output_.type;
        if (v4l2_util::DequeueBuffer(fd_, &buf)) {
            output_buffer_index_.push(buf.index);
        }
    }

    if (FD_ISSET(fd_, &rd_fds)) {
        struct v4l2_buffer buf = {};
        struct v4l2_plane planes = {};
        buf.memory = capture_.memory;
        buf.length = 1;
        buf.m.planes = &planes;
        buf.type = capture_.type;
        if (!v4l2_util::DequeueBuffer(fd_, &buf)) {
            return false;
        }

        const auto &memory = capture_.buffers[buf.index];
        auto frame_buffer =
            FrameBuffer::Create(width_, height_,
                                {.data = memory.start,
                                 .size = buf.m.planes[0].bytesused,
                                 .dma_fd = memory.dmafd,
                                 .format = dst_fmt_,
                                 .is_keyframe = (buf.flags & V4L2_BUF_FLAG_KEYFRAME) != 0});
        if (capture_.bytesperline > 0) {
            frame_buffer->SetLayout(capture_.bytesperline, capture_.height);
        }

        if (abort_) {
            return false;
        }

        auto item = capturing_tasks_.pop();
        if (item) {
            auto task = item.value();
            task(frame_buffer);
        }

        if (!v4l2_util::QueueBuffer(fd_, &capture_.buffers[buf.index].inner)) {
            return false;
        }
    }

    if (FD_ISSET(fd_, &ex_fds)) {
        ERROR_PRINT("Exception in fd(%d).", fd_);
        HandleEvent();
    }

    return true;
}
