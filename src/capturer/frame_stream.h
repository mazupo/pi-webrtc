#ifndef FRAME_STREAM_H_
#define FRAME_STREAM_H_

#include <mutex>
#include <utility>

#include "common/subject.h"
#include "common/v4l2_frame_buffer.h"

// The newest frame of a stream, and its subscribers.
class FrameStream {
  public:
    void Publish(const V4L2FrameBufferRef &frame_buffer) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            latest_ = frame_buffer;
        }
        subject_.Next(frame_buffer);
    }

    Subscription Subscribe(Subject<V4L2FrameBufferRef>::Callback callback) {
        return subject_.Subscribe(std::move(callback));
    }

    // Null before the first frame.
    webrtc::scoped_refptr<webrtc::I420BufferInterface> GetI420Frame() {
        // Publish() may replace latest_ during the conversion.
        V4L2FrameBufferRef frame_buffer;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            frame_buffer = latest_;
        }
        return frame_buffer ? frame_buffer->ToI420() : nullptr;
    }

  private:
    std::mutex mutex_; // guards latest_
    V4L2FrameBufferRef latest_;
    Subject<V4L2FrameBufferRef> subject_;
};

#endif // FRAME_STREAM_H_
