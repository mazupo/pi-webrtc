#ifndef VIDEO_CAPTURER_H_
#define VIDEO_CAPTURER_H_

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>

#include "capturer/capture_config.h"
#include "codecs/frame_processor.h"
#include "common/drop_counter.h"
#include "common/frame_buffer.h"
#include "common/stoppable_wait.h"
#include "common/subject.h"
#include "common/worker.h"

// A camera or stream on its own thread. It opens again after it fails, so the others keep running.
class VideoCapturer {
  public:
    virtual ~VideoCapturer() = default;

    // Size and rate are 0 until an RTSP source connects.
    int fps() const { return fps_; }
    int width(int stream_idx = 0) const { return streams_[IndexOf(stream_idx)].width; }
    int height(int stream_idx = 0) const { return streams_[IndexOf(stream_idx)].height; }
    bool has_sub_stream() const { return num_streams_ > 1; }
    // Null before the first frame.
    webrtc::scoped_refptr<webrtc::I420BufferInterface> GetI420Frame(int stream_idx = 0);
    Subscription Subscribe(Subject<FrameBufferRef>::Callback callback, int stream_idx = 0);
    // Copies the frames in CPU memory into DMA buffers, for a model on the GPU.
    void UseDmaBuffers() { use_dma_buffers_ = true; }

    virtual bool SetControls(int key, double value) { return false; };

  protected:
    static constexpr int kMaxStreams = 2; // main and sub
    // How long an encoder may still read the last frames.
    static constexpr auto kLastFrames = std::chrono::milliseconds(500);

    const std::string name_; // for the log, e.g. /dev/video0
    const int num_streams_;
    const int live_stream_idx_;
    std::atomic<int> fps_;
    StoppableWait wait_;

    VideoCapturer(const VideoCaptureConfig &config, std::string name, int num_streams = 1,
                  std::chrono::seconds retry_interval = std::chrono::seconds(5));

    // Throws if the camera cannot be used now.
    virtual void Open() = 0;
    // One step while the camera is open. False if it is lost.
    virtual bool Capture() = 0;
    // Also after a failed Open().
    virtual void Close() = 0;

    void Start();
    // First in every destructor, because the thread uses the subclass.
    void Stop();
    // Always false, for Capture() to return.
    bool Lost(const std::string &reason);

    // The order to publish the streams in: the live one first, as each takes up to 1 ms.
    int StreamAt(int i) const { return (live_stream_idx_ + i) % num_streams_; }
    void SetSize(int width, int height, int stream_idx = 0);
    void Publish(const FrameBufferRef &frame, int stream_idx = 0);
    // Call it before the memory of the last frames goes away.
    void ClearFrames();

  private:
    struct Stream {
        std::atomic<int> width = 0;
        std::atomic<int> height = 0;
        std::mutex convert_mutex; // held while a frame is converted
        std::mutex mutex;         // guards latest
        FrameBufferRef latest;
        Subject<FrameBufferRef> subject;
        int upload_width = 0;
        int upload_height = 0;
        std::unique_ptr<FrameProcessor> uploader; // must be last

        void Publish(const FrameBufferRef &frame);
        void Upload(const FrameBufferRef &frame);
    };

    std::array<Stream, kMaxStreams> streams_;
    std::atomic<bool> use_dma_buffers_ = false;
    std::chrono::seconds retry_interval_;
    DropCounter failed_opens_;
    std::unique_ptr<Worker> worker_;

    // Out of range is the main stream.
    int IndexOf(int stream_idx) const {
        return stream_idx > 0 && stream_idx < num_streams_ ? stream_idx : 0;
    }
    void KeepOpen();
};

#endif
