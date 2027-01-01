#ifndef SCALE_TRACK_SOURCE_H_
#define SCALE_TRACK_SOURCE_H_

#include <memory>

#include <media/base/adapted_video_track_source.h>
#include <rtc_base/timestamp_aligner.h>

#include "capturer/video_capturer.h"
#include "codecs/frame_processor.h"
#include "tracker/object_detection.h"

#if defined(USE_TENSORRT)
#include "overlay/box_painter.h"
#endif

class ScaleTrackSource : public webrtc::AdaptedVideoTrackSource {
  public:
    // `detection` may be null.
    static webrtc::scoped_refptr<ScaleTrackSource>
    Create(std::shared_ptr<VideoCapturer> source, int stream_idx, bool no_adaptive, bool hw_accel,
           std::shared_ptr<ObjectDetection> detection);
    ScaleTrackSource(std::shared_ptr<VideoCapturer> source, bool no_adaptive, bool use_hw);

    SourceState state() const override;
    bool remote() const override;
    bool is_screencast() const override;
    std::optional<bool> needs_denoising() const override;

  private:
    std::shared_ptr<VideoCapturer> source_;
    bool no_adaptive_;
    bool use_hw_;
    webrtc::TimestampAligner timestamp_aligner_;
    std::unique_ptr<FrameProcessor> hw_scaler_;
    int scaled_width_ = 0;
    int scaled_height_ = 0;
#if defined(USE_TENSORRT)
    std::unique_ptr<BoxPainter> painter_;
    int unwanted_frames_ = 0;
#endif
    // Last, so it ends before the members its callback uses.
    Subscription subscription_;

    void OnFrameCaptured(FrameBufferRef frame_buffer);
#if defined(USE_TENSORRT)
    bool IsWatched(int width, int height, int64_t now_us);
#endif
    void Send(webrtc::scoped_refptr<webrtc::VideoFrameBuffer> frame_buffer, int64_t timestamp_us,
              int64_t sensor_us);
};

#endif
