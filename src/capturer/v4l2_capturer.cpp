#include "v4l2_capturer.h"

// Linux
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <string.h>
#include <sys/select.h>

// WebRTC
#include <third_party/libyuv/include/libyuv.h>

#include "codecs/decoder_factory.h"
#include "common/latency_tracer.h"
#include "common/logging.h"

namespace {

constexpr int kBufferCount = 4;
constexpr int kMaxDequeueFailures = 30;

struct ControlSetting {
    int id;
    int value;
    const char *name;
};

constexpr ControlSetting kH264Controls[] = {
    {V4L2_CID_MPEG_VIDEO_BITRATE_MODE, V4L2_MPEG_VIDEO_BITRATE_MODE_VBR, "VBR mode"},
    {V4L2_CID_MPEG_VIDEO_H264_PROFILE, V4L2_MPEG_VIDEO_H264_PROFILE_HIGH, "H264 profile"},
    {V4L2_CID_MPEG_VIDEO_REPEAT_SEQ_HEADER, 1, "repeat seq header"},
    {V4L2_CID_MPEG_VIDEO_H264_LEVEL, V4L2_MPEG_VIDEO_H264_LEVEL_4_0, "H264 level"},
    {V4L2_CID_MPEG_VIDEO_H264_I_PERIOD, 60, "H264 I-frame period"},
    {V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 1, "force key frame"},
};

// Why a JPEG frame cannot be sent, or nullptr. Adds the end marker some USB cameras leave off.
const char *JpegProblem(V4L2Buffer &buffer, uint32_t capacity) {
    if ((buffer.flags & V4L2_BUF_FLAG_ERROR) != 0) {
        return "the driver marked it broken";
    }
    auto *data = static_cast<uint8_t *>(buffer.start);
    if (libyuv::ValidateJpeg(data, buffer.length)) {
        return nullptr;
    }
    if (buffer.length + 2 <= capacity) {
        data[buffer.length] = 0xff;
        data[buffer.length + 1] = 0xd9;
        buffer.length += 2;
        if (libyuv::ValidateJpeg(data, buffer.length)) {
            return nullptr;
        }
    }
    return "not a whole JPEG";
}

} // namespace

std::shared_ptr<V4L2Capturer> V4L2Capturer::Create(VideoCaptureConfig config) {
    auto ptr = std::make_shared<V4L2Capturer>(config);
    ptr->Start();
    return ptr;
}

V4L2Capturer::V4L2Capturer(VideoCaptureConfig config)
    : VideoCapturer("/dev/video" + std::to_string(config.camera_id)),
      fd_(-1),
      fps_(config.fps),
      width_(config.width),
      height_(config.height),
      rotation_(config.rotation),
      hw_accel_(config.hw_accel),
      has_first_keyframe_(false),
      dequeue_failures_(0),
      requested_format_(config.format),
      format_(config.format) {}

V4L2Capturer::~V4L2Capturer() {
    Stop();
    decoder_.reset();
}

void V4L2Capturer::Open() {
    fd_ = open(name_.c_str(), O_RDWR);
    if (fd_ < 0) {
        throw std::runtime_error(strerror(errno));
    }
    format_ = requested_format_;
    if (IsCompressedFormat() && !decoder_) {
        decoder_ = CreateVideoDecoder({width_, height_, format_, hw_accel_});
        if (!decoder_) {
            throw std::runtime_error("no decoder for " + v4l2_util::FourccToString(format_));
        }
    }

    capture_ = {};
    if (!v4l2_util::InitBuffer(fd_, &capture_, V4L2_BUF_TYPE_VIDEO_CAPTURE, V4L2_MEMORY_MMAP)) {
        throw std::runtime_error("could not set up the capture buffer");
    }

    if (format_ == V4L2_PIX_FMT_H264) {
        for (const auto &control : kH264Controls) {
            if (!SetControls(control.id, control.value)) {
                WARN_PRINT("Unable to set %s", control.name);
            }
        }
    }

    if (!v4l2_util::SetFps(fd_, capture_.type, fps_)) {
        WARN_PRINT("Unable to set fps");
    }

    if (rotation_ > 0 && !v4l2_util::SetCtrl(fd_, V4L2_CID_ROTATE, rotation_)) {
        WARN_PRINT("Unable to set the rotation angle");
    }

    if (!v4l2_util::SetFormat(fd_, &capture_, width_, height_, format_)) {
        ERROR_PRINT("Unable to set the resolution: %dx%d", width_, height_);
    }
    if (decoder_ && format_ != requested_format_) {
        throw std::runtime_error("the camera does not send " +
                                 v4l2_util::FourccToString(requested_format_));
    }

    if (format_ == V4L2_PIX_FMT_H264 &&
        !SetControls(V4L2_CID_MPEG_VIDEO_BITRATE, 10 * 1024 * 1024)) {
        WARN_PRINT("Unable to set video bitrate");
    }

    if (!v4l2_util::AllocateBuffer(fd_, &capture_, kBufferCount) ||
        !v4l2_util::QueueBuffers(fd_, &capture_) || !v4l2_util::StreamOn(fd_, capture_.type)) {
        throw std::runtime_error("could not start the stream");
    }
    raw_frames_ = std::make_shared<bool>();
    has_first_keyframe_ = false;
    dequeue_failures_ = 0;
}

// Soon after a loss, or the camera gets another number when it comes back.
void V4L2Capturer::Close() {
    if (fd_ < 0) {
        return;
    }
    frames_.Clear();
    // At most kLastFrames, until nobody reads a raw frame.
    const std::weak_ptr<void> in_use = std::exchange(raw_frames_, nullptr);
    for (int i = 0; i < 50 && !in_use.expired(); i++) {
        wait_.For(kLastFrames / 50);
    }
    v4l2_util::StreamOff(fd_, capture_.type);
    v4l2_util::DeallocateBuffer(fd_, &capture_);
    v4l2_util::CloseDevice(fd_);
    fd_ = -1;
}

int V4L2Capturer::fps() const { return fps_; }

int V4L2Capturer::width(int stream_idx) const { return width_; }

int V4L2Capturer::height(int stream_idx) const { return height_; }

bool V4L2Capturer::IsCompressedFormat() const {
    return format_ == V4L2_PIX_FMT_MJPEG || format_ == V4L2_PIX_FMT_H264;
}

bool V4L2Capturer::Capture() {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(fd_, &fds);
    timeval tv = {};
    tv.tv_sec = 0;
    tv.tv_usec = 200000;
    int r = select(fd_ + 1, &fds, NULL, NULL, &tv);
    if (r == -1) {
        return errno == EINTR || Lost(strerror(errno));
    } else if (r == 0) { // timeout
        DEBUG_PRINT("capture timeout");
        return true;
    }

    v4l2_buffer buf = {};
    buf.type = capture_.type;
    buf.memory = capture_.memory;

    if (!v4l2_util::DequeueBuffer(fd_, &buf)) {
        if (errno == ENODEV || ++dequeue_failures_ >= kMaxDequeueFailures) {
            return Lost(strerror(errno));
        }
        return true;
    }
    dequeue_failures_ = 0;

    auto buffer = V4L2Buffer::FromV4L2((uint8_t *)capture_.buffers[buf.index].start, buf, format_);
    if (format_ == V4L2_PIX_FMT_MJPEG) {
        if (auto problem = JpegProblem(buffer, capture_.buffers[buf.index].length)) {
            if (int dropped = dropped_frames_.Add()) {
                WARN_PRINT("Dropped %d MJPEG frames from %s. The last one: %s.", dropped,
                           name_.c_str(), problem);
            }
            v4l2_util::QueueBuffer(fd_, &buf);
            return true;
        }
    }
    auto frame_buffer = V4L2FrameBuffer::Create(width_, height_, buffer);

    if (latency::Enabled()) {
        latency::RecordCapture(latency::SensorUs(buffer.timestamp), latency::NowUs());
    }
    if (decoder_ && format_ == V4L2_PIX_FMT_H264) {
        if ((buffer.flags & V4L2_BUF_FLAG_KEYFRAME) != 0) {
            has_first_keyframe_ = true;
        }
        if (!has_first_keyframe_) {
            v4l2_util::QueueBuffer(fd_, &buf);
            return true;
        }
    }

    if (decoder_) {
        decoder_->EmplaceBuffer(
            frame_buffer, [this, timestamp = buffer.timestamp](V4L2FrameBufferRef decoded_buffer) {
                // hw decoder doesn't output timestamps.
                decoded_buffer->SetTimestamp(timestamp);
                frames_.Publish(decoded_buffer);
            });
    } else {
        frame_buffer->SetToken(raw_frames_);
        frames_.Publish(frame_buffer);
    }

    v4l2_util::QueueBuffer(fd_, &buf);
    return true;
}

bool V4L2Capturer::SetControls(int key, double value) {
    return v4l2_util::SetExtCtrl(fd_, key, static_cast<int>(value));
}

webrtc::scoped_refptr<webrtc::I420BufferInterface> V4L2Capturer::GetI420Frame(int stream_idx) {
    return frames_.GetI420Frame();
}

Subscription V4L2Capturer::Subscribe(Subject<V4L2FrameBufferRef>::Callback callback,
                                     int stream_idx) {
    return frames_.Subscribe(std::move(callback));
}
