#ifndef RTSP_CAPTURER_H_
#define RTSP_CAPTURER_H_

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>

extern "C" {
#include <libavformat/avformat.h>
}

#include "capturer/capture_config.h"
#include "capturer/frame_stream.h"
#include "capturer/video_capturer.h"
#include "codecs/frame_processor.h"
#include "common/drop_counter.h"
#include "common/subject.h"
#include "common/v4l2_frame_buffer.h"
#include "common/worker.h"

// Connects and reconnects in the background.
class RtspCapturer : public VideoCapturer {
  public:
    static std::shared_ptr<RtspCapturer> Create(VideoCaptureConfig config);

    RtspCapturer(VideoCaptureConfig config);
    ~RtspCapturer() override;

    int fps() const override;
    int width(int stream_idx = 0) const override;
    int height(int stream_idx = 0) const override;

    webrtc::scoped_refptr<webrtc::I420BufferInterface> GetI420Frame(int stream_idx = 0) override;
    Subscription Subscribe(Subject<V4L2FrameBufferRef>::Callback callback,
                           int stream_idx = 0) override;

  private:
    VideoCaptureConfig config_;
    // 0 until the stream opens.
    std::atomic<int> width_;
    std::atomic<int> height_;
    std::atomic<int> fps_;
    uint32_t format_;
    bool has_first_keyframe_;
    DropCounter failed_opens_;
    int stream_index_;
    AVFormatContext *fmt_ctx_;
    AVPacket *packet_;
    std::atomic<bool> stopping_;
    std::mutex retry_mtx_;
    std::condition_variable retry_cv_;
    std::unique_ptr<FrameProcessor> decoder_;
    FrameStream frames_;
    std::unique_ptr<Worker> worker_;

    void StartCapture() override;
    bool Connect();
    bool Open();
    bool FailToOpen(const std::string &reason);
    void CloseAndWait();
    void ReadPacket();
    void OnFrame(V4L2FrameBufferRef frame_buffer, timeval timestamp);
    static int Interrupt(void *opaque);
};

#endif // RTSP_CAPTURER_H_
