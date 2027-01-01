#ifndef COMMON_FRAME_BUFFER_H_
#define COMMON_FRAME_BUFFER_H_

#include <cstdint>
#include <linux/videodev2.h>
#include <memory>
#include <string>
#include <sys/time.h>
#include <utility>

#include <api/video/i420_buffer.h>
#include <rtc_base/memory/aligned_malloc.h>

struct FrameInfo {
    const void *data = nullptr; // null if only the hardware reads it
    uint32_t size = 0;
    int dma_fd = -1;
    uint32_t format = 0; // V4L2_PIX_FMT_*
    bool is_keyframe = false;
    timeval timestamp = {};
};

// A picture, or a compressed one, on its way between cameras, codecs, the recorder and WebRTC.
class FrameBuffer : public webrtc::VideoFrameBuffer {
  public:
    // Has its own memory.
    static webrtc::scoped_refptr<FrameBuffer> Create(int width, int height, int size,
                                                     uint32_t format);
    // Uses the memory of someone else.
    static webrtc::scoped_refptr<FrameBuffer> Create(int width, int height, FrameInfo info);

    Type type() const override { return Type::kNative; }
    int width() const override { return width_; }
    int height() const override { return height_; }
    webrtc::scoped_refptr<webrtc::I420BufferInterface> ToI420() override;

    uint32_t format() const { return info_.format; }
    uint32_t size() const { return info_.size; }
    bool is_keyframe() const { return info_.is_keyframe; }
    timeval timestamp() const { return info_.timestamp; }
    void SetTimestamp(timeval timestamp) { info_.timestamp = timestamp; }
    // Bytes per luma row and rows per plane; larger than width/height when the producer pads
    // them, e.g. the Pi decoder stores 1080 rows as 1088.
    int stride() const { return stride_; }
    int plane_height() const { return plane_height_; }
    void SetLayout(int stride, int plane_height);

    const void *Data() const { return info_.data; }
    // Only with its own memory.
    uint8_t *MutableData();
    int GetDmaFd() const { return info_.dma_fd; }
    // Held as long as the frame, for an owner that waits until its frames are gone.
    void SetToken(std::shared_ptr<void> token) { token_ = std::move(token); }
    void *token() const { return token_.get(); }
    // Has its own memory.
    webrtc::scoped_refptr<FrameBuffer> Clone() const;

  protected:
    FrameBuffer(int width, int height, FrameInfo info);

  private:
    const int width_;
    const int height_;
    FrameInfo info_;
    int stride_;
    int plane_height_;
    std::unique_ptr<uint8_t, webrtc::AlignedFreeDeleter> own_data_;
    std::shared_ptr<void> token_;
};

using FrameBufferRef = webrtc::scoped_refptr<FrameBuffer>;

inline timeval ToTimeval(uint64_t timestamp_ns) {
    timeval tv = {};
    tv.tv_sec = timestamp_ns / 1000000000;
    tv.tv_usec = (timestamp_ns % 1000000000) / 1000;
    return tv;
}

inline std::string FourccToString(uint32_t fourcc) {
    std::string buf(4, '\0');
    for (int i = 0; i < 4; i++) {
        buf[i] = fourcc & 0xff;
        fourcc >>= 8;
    }
    return buf;
}

#endif // COMMON_FRAME_BUFFER_H_
