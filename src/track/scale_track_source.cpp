#include "track/scale_track_source.h"

#include "codecs/scaler_factory.h"
#include "common/frame_buffer.h"
#include "common/latency_tracer.h"
#include "common/logging.h"

// WebRTC
#include <api/video/i420_buffer.h>

static const int kBufferAlignment = 64;

webrtc::scoped_refptr<ScaleTrackSource>
ScaleTrackSource::Create(std::shared_ptr<VideoCapturer> source, int stream_idx, bool no_adaptive,
                         bool hw_accel, std::shared_ptr<ObjectDetection> detection) {
    const bool use_hw = hw_accel && IsHwScalerAvailable();
    if (hw_accel && !use_hw) {
        WARN_PRINT("No hardware scaler found; scaling frames in software.");
    }
    auto obj = webrtc::make_ref_counted<ScaleTrackSource>(source, no_adaptive, use_hw);
#if defined(USE_TENSORRT)
    if (detection) {
        obj->painter_ = std::make_unique<BoxPainter>(std::move(detection));
    }
#endif
    obj->subscription_ = source->Subscribe(
        [self = obj.get()](FrameBufferRef frame_buffer) {
            self->OnFrameCaptured(frame_buffer);
        },
        stream_idx);
    return obj;
}

ScaleTrackSource::ScaleTrackSource(std::shared_ptr<VideoCapturer> source, bool no_adaptive,
                                   bool use_hw)
    : source_(std::move(source)),
      no_adaptive_(no_adaptive),
      use_hw_(use_hw) {}

void ScaleTrackSource::OnFrameCaptured(FrameBufferRef frame_buffer) {
    const int width = frame_buffer->width();
    const int height = frame_buffer->height();
    const int64_t now_us = webrtc::TimeMicros();
    const int64_t timestamp_us =
        timestamp_aligner_.TranslateTimestamp(now_us, webrtc::TimeMicros());

    const bool traced = latency::Enabled();
    const int64_t sensor_us = traced ? latency::SensorUs(frame_buffer->timestamp()) : 0;
    if (traced) {
        latency::SetSourceResolution(width, height);
    }
    if (sensor_us != 0) {
        latency::Record(latency::Stage::kSensorToTrackIn, now_us - sensor_us);
    }

    int out_width = width;
    int out_height = height;
    int crop_width, crop_height, crop_x, crop_y;
    if (!no_adaptive_ && !AdaptFrame(width, height, now_us, &out_width, &out_height, &crop_width,
                                     &crop_height, &crop_x, &crop_y)) {
        if (traced) {
            latency::Count(latency::Counter::kAdaptDrop);
        }
        return;
    }
    if (traced) {
        latency::SetSentResolution(out_width, out_height);
    }

#if defined(USE_TENSORRT)
    if (painter_ && frame_buffer->GetDmaFd() > 0) {
        if (no_adaptive_ && !IsWatched(width, height, now_us)) {
            return;
        }
        painter_->Paint(frame_buffer, out_width, out_height,
                        [this, timestamp_us, sensor_us](FrameBufferRef painted) {
                            Send(painted, timestamp_us, sensor_us);
                        });
        return;
    }
#endif

    // The hardware encoder reads a YUV dmabuf as it is; anything else goes through the scaler.
    const auto format = frame_buffer->format();
    const bool yuv_dma = frame_buffer->GetDmaFd() > 0 &&
                         (format == V4L2_PIX_FMT_YUV420 || format == V4L2_PIX_FMT_NV12);
    if (out_width == width && out_height == height && (no_adaptive_ || !use_hw_ || yuv_dma)) {
        hw_scaler_.reset();
        Send(frame_buffer, timestamp_us, sensor_us);
        return;
    }

    if (!use_hw_) {
        const int64_t scale_start_us = traced ? latency::NowUs() : 0;
        const int stride = (out_width + kBufferAlignment - 1) / kBufferAlignment * kBufferAlignment;
        auto i420_buffer =
            webrtc::I420Buffer::Create(out_width, out_height, stride, stride / 2, stride / 2);
        i420_buffer->ScaleFrom(*frame_buffer->ToI420());
        if (traced) {
            latency::RecordSince(latency::Stage::kI420Scale, scale_start_us);
        }
        Send(i420_buffer, timestamp_us, sensor_us);
        return;
    }

    if (!hw_scaler_ || out_width != scaled_width_ || out_height != scaled_height_) {
        scaled_width_ = out_width;
        scaled_height_ = out_height;
        hw_scaler_ =
            CreateHwScaler({width, height, out_width, out_height, format,
                            frame_buffer->GetDmaFd() > 0, true, frame_buffer->plane_height()});
        DEBUG_PRINT("New scaler is set: %dx%d -> %dx%d", width, height, out_width, out_height);
    }
    if (hw_scaler_) {
        hw_scaler_->EmplaceBuffer(frame_buffer,
                                  [this, timestamp_us, sensor_us](FrameBufferRef scaled_buffer) {
                                      Send(scaled_buffer, timestamp_us, sensor_us);
                                  });
    }
}

#if defined(USE_TENSORRT)
// AdaptFrame() may skip frames, also with a viewer.
bool ScaleTrackSource::IsWatched(int width, int height, int64_t now_us) {
    constexpr int kMaxSkipped = 30;
    int unused;
    if (AdaptFrame(width, height, now_us, &unused, &unused, &unused, &unused, &unused, &unused)) {
        unwanted_frames_ = 0;
        return true;
    }
    return ++unwanted_frames_ <= kMaxSkipped;
}
#endif

void ScaleTrackSource::Send(webrtc::scoped_refptr<webrtc::VideoFrameBuffer> frame_buffer,
                            int64_t timestamp_us, int64_t sensor_us) {
    if (sensor_us != 0) {
        latency::MarkCapture(timestamp_us, sensor_us);
        latency::Record(latency::Stage::kSensorToOnFrame, latency::NowUs() - sensor_us);
    }
    OnFrame(webrtc::VideoFrame::Builder()
                .set_video_frame_buffer(frame_buffer)
                .set_rotation(webrtc::kVideoRotation_0)
                .set_timestamp_us(timestamp_us)
                .build());
}

webrtc::MediaSourceInterface::SourceState ScaleTrackSource::state() const {
    return SourceState::kLive;
}

bool ScaleTrackSource::remote() const { return false; }

bool ScaleTrackSource::is_screencast() const { return false; }

std::optional<bool> ScaleTrackSource::needs_denoising() const { return false; }
