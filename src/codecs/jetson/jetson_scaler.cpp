#include "codecs/jetson/jetson_scaler.h"

#include <cstring>

#include "common/frame_buffer.h"
#include "common/latency_tracer.h"
#include "common/logging.h"

// The encoder, the model and the latest picture may hold some.
constexpr int kBufferCount = 6;
constexpr size_t kMaxQueuedFrames = 2;

std::unique_ptr<JetsonScaler> JetsonScaler::Create(ScalerConfig config) {
    auto scaler = std::make_unique<JetsonScaler>(config);
    if (!scaler->Initialize()) {
        return nullptr;
    }
    scaler->Start();
    return scaler;
}

JetsonScaler::JetsonScaler(ScalerConfig config)
    : config_(config),
      abort_(false),
      capturing_tasks_(kMaxQueuedFrames) {}

JetsonScaler::~JetsonScaler() {
    abort_ = true;
    worker_.reset();

    if (upload_) {
        NvBufSurfaceUnMap(upload_->surface(), 0, -1);
    }

    DEBUG_PRINT("~JetsonScaler");
}

bool JetsonScaler::Initialize() {
    free_buffers_ = CreateNvBuffers(kBufferCount, config_.dst_width, config_.dst_height);
    return !free_buffers_->empty();
}

void JetsonScaler::Start() {
    worker_ = std::make_unique<Worker>("NvTransform", [this]() {
        CaptureBuffer();
    });
    worker_->Run();
}

void JetsonScaler::EmplaceBuffer(FrameBufferRef frame_buffer,
                                 std::function<void(FrameBufferRef)> on_capture) {
    if (abort_) {
        return;
    }

    const bool traced = latency::Enabled();

    auto buffer = free_buffers_->borrow();
    if (!buffer) {
        if (traced) {
            latency::Count(latency::Counter::kScalerNoBuffer);
        }
        return;
    }

    const int64_t transform_start_us = traced ? latency::NowUs() : 0;
    bool scaled;
    if (frame_buffer->GetDmaFd() > 0) {
        const auto &picture = static_cast<NvDmaBuffer *>(frame_buffer->token())->picture();
        scaled = buffer->CopyFrom(picture, stream_);
    } else {
        scaled = Upload(frame_buffer) && buffer->ConvertFrom(upload_->fd());
    }
    if (traced) {
        latency::RecordSince(latency::Stage::kNvTransform, transform_start_us);
    }
    if (!scaled) {
        ERROR_PRINT("Failed to scale a frame");
        return;
    }

    CaptureTask task{buffer->ToFrame(frame_buffer->timestamp()), std::move(on_capture),
                     traced ? latency::NowUs() : 0};
    if (!capturing_tasks_.push(std::move(task)) && traced) {
        latency::Count(latency::Counter::kScalerQueueFull);
    }
}

bool JetsonScaler::Upload(const FrameBufferRef &frame_buffer) {
    const uint32_t format = frame_buffer->format();
    if (!upload_) {
        NvBufSurfaceColorFormat color_format;
        if (format == V4L2_PIX_FMT_YUV420) {
            color_format = NVBUF_COLOR_FORMAT_YUV420;
        } else if (format == V4L2_PIX_FMT_YUYV) {
            color_format = NVBUF_COLOR_FORMAT_YUYV;
        } else {
            ERROR_PRINT("The Jetson scaler cannot read %s frames from CPU memory",
                        FourccToString(format).c_str());
            abort_ = true;
            return false;
        }
        upload_ = NvDmaBuffer::CreatePitch(config_.src_width, config_.src_height, color_format);
        if (!upload_ || NvBufSurfaceMap(upload_->surface(), 0, -1, NVBUF_MAP_WRITE) != 0) {
            ERROR_PRINT("Failed to map the NvBuffer for CPU frames");
            abort_ = true;
            return false;
        }
        INFO_PRINT("Copying %s frames from CPU memory to the hardware scaler",
                   FourccToString(format).c_str());
    }

    // Where each plane of the frame starts, and its bytes per row.
    const auto *src = static_cast<const uint8_t *>(frame_buffer->Data());
    const int stride = frame_buffer->stride();
    const int plane_height = frame_buffer->plane_height();
    const uint8_t *src_planes[3] = {src, nullptr, nullptr};
    int src_pitches[3] = {stride, stride / 2, stride / 2};
    uint32_t frame_size = stride * plane_height * 3 / 2;
    if (format == V4L2_PIX_FMT_YUYV) {
        src_pitches[0] = stride * 2;
        frame_size = stride * 2 * plane_height;
    } else {
        src_planes[1] = src + stride * plane_height;
        src_planes[2] = src_planes[1] + (stride / 2) * (plane_height / 2);
    }
    if (!src || frame_buffer->size() < frame_size) {
        ERROR_PRINT("Dropped a %u-byte frame; a %dx%d %s frame needs %u bytes",
                    frame_buffer->size(), config_.src_width, config_.src_height,
                    FourccToString(format).c_str(), frame_size);
        return false;
    }

    // The NvBuffer pads each row to its own pitch, so copy one row at a time.
    NvBufSurfaceParams &surface = upload_->surface()->surfaceList[0];
    for (uint32_t p = 0; p < surface.planeParams.num_planes; ++p) {
        auto *dst = static_cast<uint8_t *>(surface.mappedAddr.addr[p]);
        const uint32_t row_bytes =
            surface.planeParams.width[p] * surface.planeParams.bytesPerPix[p];
        for (uint32_t row = 0; row < surface.planeParams.height[p]; ++row) {
            memcpy(dst + row * surface.planeParams.pitch[p], src_planes[p] + row * src_pitches[p],
                   row_bytes);
        }
    }
    NvBufSurfaceSyncForDevice(upload_->surface(), 0, -1);

    return true;
}

void JetsonScaler::CaptureBuffer() {
    if (auto task = capturing_tasks_.pop(1)) {
        if (task->queued_us != 0) {
            latency::RecordSince(latency::Stage::kScalerDwell, task->queued_us);
        }
        task->on_capture(std::move(task->scaled_frame));
    }
}
