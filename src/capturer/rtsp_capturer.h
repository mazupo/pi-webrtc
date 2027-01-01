#ifndef RTSP_CAPTURER_H_
#define RTSP_CAPTURER_H_

#include <string>

extern "C" {
#include <libavformat/avformat.h>
}

#include "capturer/capture_config.h"
#include "capturer/video_capturer.h"
#include "codecs/frame_processor.h"
#include "common/v4l2_frame_buffer.h"

class RtspCapturer : public VideoCapturer {
  public:
    static std::shared_ptr<RtspCapturer> Create(VideoCaptureConfig config);

    RtspCapturer(VideoCaptureConfig config);
    ~RtspCapturer() override;

  private:
    VideoCaptureConfig config_;
    uint32_t format_;
    bool has_first_keyframe_;
    int stream_index_;
    AVFormatContext *fmt_ctx_;
    AVPacket *packet_;
    std::unique_ptr<FrameProcessor> decoder_;

    void Open() override;
    bool Capture() override;
    void Close() override;
    void OpenStream();
    void OnFrame(V4L2FrameBufferRef frame_buffer, timeval timestamp);
    static int Interrupt(void *opaque);
};

#endif // RTSP_CAPTURER_H_
