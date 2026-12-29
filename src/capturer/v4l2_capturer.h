#ifndef V4L2_CAPTURER_H_
#define V4L2_CAPTURER_H_

#include <atomic>

#include "capturer/capture_config.h"
#include "capturer/frame_stream.h"
#include "capturer/video_capturer.h"
#include "codecs/frame_processor.h"
#include "common/drop_counter.h"
#include "common/subject.h"
#include "common/v4l2_frame_buffer.h"
#include "v4l2/v4l2_utils.h"

class V4L2Capturer : public VideoCapturer {
  public:
    static std::shared_ptr<V4L2Capturer> Create(VideoCaptureConfig config);

    V4L2Capturer(VideoCaptureConfig config);
    ~V4L2Capturer() override;

    int fps() const override;
    int width(int stream_idx = 0) const override;
    int height(int stream_idx = 0) const override;

    bool SetControls(int key, double value) override;

    webrtc::scoped_refptr<webrtc::I420BufferInterface> GetI420Frame(int stream_idx = 0) override;
    Subscription Subscribe(Subject<V4L2FrameBufferRef>::Callback callback,
                           int stream_idx = 0) override;

  private:
    std::atomic<int> fd_; // -1 while the camera is not open
    int fps_;
    int width_;
    int height_;
    int rotation_;
    bool hw_accel_;
    bool has_first_keyframe_;
    int dequeue_failures_;
    const uint32_t requested_format_;
    uint32_t format_; // what the camera sends
    DropCounter dropped_frames_;
    V4L2BufferGroup capture_;
    std::shared_ptr<void> raw_frames_; // also held by each frame that uses capture_
    std::unique_ptr<FrameProcessor> decoder_;

    FrameStream frames_;

    void Open() override;
    bool Capture() override;
    void Close() override;
    bool IsCompressedFormat() const;
};

#endif
