#include "v4l2_capturer.h"

// Linux
#include <errno.h>
#include <linux/videodev2.h>
#include <string.h>
#include <sys/select.h>

// WebRTC
#include <third_party/libyuv/include/libyuv.h>

#include "codecs/decoder_factory.h"
#include "common/latency_tracer.h"
#include "common/logging.h"

constexpr int kMaxDequeueFailures = 30;

namespace {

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
    ptr->Initialize();
    ptr->StartCapture();
    return ptr;
}

V4L2Capturer::V4L2Capturer(VideoCaptureConfig config)
    : camera_id_(config.camera_id),
      fd_(-1),
      fps_(config.fps),
      width_(config.width),
      height_(config.height),
      rotation_(config.rotation),
      buffer_count_(4),
      hw_accel_(config.hw_accel),
      has_first_keyframe_(false),
      dequeue_failures_(0),
      format_(config.format) {}

V4L2Capturer::~V4L2Capturer() {
    worker_.reset();
    decoder_.reset();
    v4l2_util::StreamOff(fd_, capture_.type);
    v4l2_util::DeallocateBuffer(fd_, &capture_);
    v4l2_util::CloseDevice(fd_);
}

void V4L2Capturer::Initialize() {
    if (IsCompressedFormat()) {
        decoder_ = CreateVideoDecoder({width_, height_, format_, hw_accel_});
    }
    if (IsCompressedFormat() && !decoder_) {
        ERROR_PRINT("Unable to create a decoder for the %s camera input.",
                    v4l2_util::FourccToString(format_).c_str());
        exit(EXIT_FAILURE);
    }

    std::string devicePath = "/dev/video" + std::to_string(camera_id_);
    fd_ = v4l2_util::OpenDevice(devicePath.c_str());
    if (fd_ < 0) {
        ERROR_PRINT("Unable to open camera device: %s", devicePath.c_str());
        exit(EXIT_FAILURE);
    }

    if (!v4l2_util::InitBuffer(fd_, &capture_, V4L2_BUF_TYPE_VIDEO_CAPTURE, V4L2_MEMORY_MMAP)) {
        ERROR_PRINT("Could not setup v4l2 capture buffer");
        exit(EXIT_FAILURE);
    }

    if (format_ == V4L2_PIX_FMT_H264) {
        if (!SetControls(V4L2_CID_MPEG_VIDEO_BITRATE_MODE, V4L2_MPEG_VIDEO_BITRATE_MODE_VBR)) {
            WARN_PRINT("Unable to set VBR mode");
        }
        if (!SetControls(V4L2_CID_MPEG_VIDEO_H264_PROFILE, V4L2_MPEG_VIDEO_H264_PROFILE_HIGH)) {
            WARN_PRINT("Unable to set H264 profile");
        }
        if (!SetControls(V4L2_CID_MPEG_VIDEO_REPEAT_SEQ_HEADER, true)) {
            WARN_PRINT("Unable to set repeat seq header");
        }
        if (!SetControls(V4L2_CID_MPEG_VIDEO_H264_LEVEL, V4L2_MPEG_VIDEO_H264_LEVEL_4_0)) {
            WARN_PRINT("Unable to set H264 level");
        }
        if (!SetControls(V4L2_CID_MPEG_VIDEO_H264_I_PERIOD, 60)) {
            WARN_PRINT("Unable to set H264 I-frame period");
        }
        if (!SetControls(V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 1)) {
            WARN_PRINT("Unable to force set to key frame");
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

    if (format_ == V4L2_PIX_FMT_H264 &&
        !SetControls(V4L2_CID_MPEG_VIDEO_BITRATE, 10 * 1024 * 1024)) {
        WARN_PRINT("Unable to set video bitrate");
    }
}

int V4L2Capturer::fps() const { return fps_; }

int V4L2Capturer::width(int stream_idx) const { return width_; }

int V4L2Capturer::height(int stream_idx) const { return height_; }

uint32_t V4L2Capturer::format() const { return format_; }

bool V4L2Capturer::IsCompressedFormat() const {
    return format_ == V4L2_PIX_FMT_MJPEG || format_ == V4L2_PIX_FMT_H264;
}

bool V4L2Capturer::CheckMatchingDevice(std::string unique_name) {
    struct v4l2_capability cap;
    if (v4l2_util::QueryCapabilities(fd_, &cap) && cap.bus_info[0] != 0 &&
        strcmp((const char *)cap.bus_info, unique_name.c_str()) == 0) {
        return true;
    }
    return false;
}

int V4L2Capturer::GetCameraIndex(webrtc::VideoCaptureModule::DeviceInfo *device_info) {
    for (int i = 0; i < device_info->NumberOfDevices(); i++) {
        char device_name[256];
        char unique_name[256];
        if (device_info->GetDeviceName(static_cast<uint32_t>(i), device_name, sizeof(device_name),
                                       unique_name, sizeof(unique_name)) == 0 &&
            CheckMatchingDevice(unique_name)) {
            DEBUG_PRINT("GetDeviceName(%d): device_name=%s, unique_name=%s", i, device_name,
                        unique_name);
            return i;
        }
    }
    return -1;
}

void V4L2Capturer::CaptureImage() {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(fd_, &fds);
    timeval tv = {};
    tv.tv_sec = 0;
    tv.tv_usec = 200000;
    int r = select(fd_ + 1, &fds, NULL, NULL, &tv);
    if (r == -1) {
        if (errno == EINTR) {
            return;
        }
        ERROR_PRINT("select failed: %s", strerror(errno));
        exit(EXIT_FAILURE);
    } else if (r == 0) { // timeout
        DEBUG_PRINT("capture timeout");
        return;
    }

    v4l2_buffer buf = {};
    buf.type = capture_.type;
    buf.memory = capture_.memory;

    if (!v4l2_util::DequeueBuffer(fd_, &buf)) {
        if (errno == ENODEV || ++dequeue_failures_ >= kMaxDequeueFailures) {
            ERROR_PRINT("Camera /dev/video%d stopped giving frames. Exiting.", camera_id_);
            exit(EXIT_FAILURE);
        }
        return;
    }
    dequeue_failures_ = 0;

    auto buffer = V4L2Buffer::FromV4L2((uint8_t *)capture_.buffers[buf.index].start, buf, format_);
    if (format_ == V4L2_PIX_FMT_MJPEG) {
        if (auto problem = JpegProblem(buffer, capture_.buffers[buf.index].length)) {
            if (int dropped = dropped_frames_.Add()) {
                WARN_PRINT("Dropped %d MJPEG frames from /dev/video%d. The last one: %s.", dropped,
                           camera_id_, problem);
            }
            v4l2_util::QueueBuffer(fd_, &buf);
            return;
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
            return;
        }
    }

    if (decoder_) {
        decoder_->EmplaceBuffer(frame_buffer, [this, buffer](V4L2FrameBufferRef decoded_buffer) {
            // hw decoder doesn't output timestamps.
            decoded_buffer->SetTimestamp(buffer.timestamp);
            SetFrameBuffer(decoded_buffer);
            stream_subject_.Next(decoded_buffer);
        });
    } else {
        SetFrameBuffer(frame_buffer);
        stream_subject_.Next(frame_buffer);
    }

    if (!v4l2_util::QueueBuffer(fd_, &buf)) {
        return;
    }
}

bool V4L2Capturer::SetControls(int key, int value) {
    return v4l2_util::SetExtCtrl(fd_, key, value);
}

void V4L2Capturer::SetFrameBuffer(V4L2FrameBufferRef frame_buffer) {
    std::lock_guard<std::mutex> lock(frame_mtx_);
    frame_buffer_ = std::move(frame_buffer);
}

webrtc::scoped_refptr<webrtc::I420BufferInterface> V4L2Capturer::GetI420Frame(int stream_idx) {
    V4L2FrameBufferRef frame_buffer;
    {
        std::lock_guard<std::mutex> lock(frame_mtx_);
        frame_buffer = frame_buffer_;
    }
    if (!frame_buffer) {
        auto blank = webrtc::I420Buffer::Create(width_, height_);
        webrtc::I420Buffer::SetBlack(blank.get());
        return blank;
    }
    return frame_buffer->ToI420();
}

Subscription V4L2Capturer::Subscribe(Subject<V4L2FrameBufferRef>::Callback callback,
                                     int stream_idx) {
    return stream_subject_.Subscribe(std::move(callback));
}

void V4L2Capturer::StartCapture() {
    if (!v4l2_util::AllocateBuffer(fd_, &capture_, buffer_count_) ||
        !v4l2_util::QueueBuffers(fd_, &capture_)) {
        exit(0);
    }

    v4l2_util::StreamOn(fd_, capture_.type);

    worker_ = std::make_unique<Worker>("V4L2 Capturer", [this]() {
        CaptureImage();
    });
    worker_->Run();
}
