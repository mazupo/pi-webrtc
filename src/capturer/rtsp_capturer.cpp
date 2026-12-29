#include "capturer/rtsp_capturer.h"

#include <chrono>
#include <cmath>
#include <cstring>

extern "C" {
#include <libavutil/opt.h>
}

#include "codecs/decoder_factory.h"
#include "common/latency_tracer.h"
#include "common/logging.h"
#include "common/v4l2_buffer.h"

namespace {

constexpr int64_t kSocketTimeoutUs = 5'000'000;
constexpr auto kRetryInterval = std::chrono::seconds(1);

std::string ErrorString(int err) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(err, buf, sizeof(buf));
    return buf;
}

uint32_t ToFourcc(AVCodecID codec_id) {
    switch (codec_id) {
        case AV_CODEC_ID_H264:
            return V4L2_PIX_FMT_H264;
        case AV_CODEC_ID_HEVC:
            return V4L2_PIX_FMT_HEVC;
        case AV_CODEC_ID_MJPEG:
            return V4L2_PIX_FMT_MJPEG;
        default:
            return 0;
    }
}

// The URL to log, without the user and password.
std::string HideLogin(const std::string &url) {
    const auto at = url.rfind('@');
    return at == std::string::npos ? url
                                   : url.substr(0, url.find("://") + 3) + "***" + url.substr(at);
}

bool IsAnnexB(const uint8_t *data, int size) {
    return (size >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1) ||
           (size >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1);
}

} // namespace

std::shared_ptr<RtspCapturer> RtspCapturer::Create(VideoCaptureConfig config) {
    auto ptr = std::make_shared<RtspCapturer>(config);
    ptr->StartCapture();
    return ptr;
}

RtspCapturer::RtspCapturer(VideoCaptureConfig config)
    : config_(config),
      width_(0),
      height_(0),
      fps_(0),
      format_(0),
      has_first_keyframe_(false),
      stream_index_(-1),
      fmt_ctx_(nullptr),
      packet_(av_packet_alloc()),
      stopping_(false) {}

RtspCapturer::~RtspCapturer() {
    stopping_ = true;
    retry_cv_.notify_all();
    worker_.reset();
    decoder_.reset();
    avformat_close_input(&fmt_ctx_);
    av_packet_free(&packet_);
}

bool RtspCapturer::Connect() {
    if (!Open()) {
        return false;
    }

    AVStream *stream = fmt_ctx_->streams[stream_index_];
    const int width = stream->codecpar->width;
    const int height = stream->codecpar->height;
    if (width <= 0 || height <= 0) {
        return FailToOpen("the stream did not report its resolution");
    }
    const uint32_t format = ToFourcc(stream->codecpar->codec_id);
    if (format == 0) {
        return FailToOpen("the stream uses a codec other than H264, H265 or MJPEG");
    }

    const auto codec = v4l2_util::FourccToString(format);
    if (!decoder_) {
        decoder_ = CreateVideoDecoder({width, height, format, config_.hw_accel});
        if (!decoder_) {
            return FailToOpen("no decoder for " + codec);
        }
        const AVRational rate = av_guess_frame_rate(fmt_ctx_, stream, nullptr);
        const double fps = rate.num > 0 && rate.den > 0 ? av_q2d(rate) : 0;
        format_ = format;
        width_ = width;
        height_ = height;
        // Streams without VUI timing often report the 90 kHz RTP clock instead.
        fps_ = fps >= 1 && fps <= 120 ? static_cast<int>(std::lround(fps)) : config_.fps;
        INFO_PRINT("RTSP stream: %s %dx%d@%d; --width, --height and --fps do not apply to RTSP.",
                   codec.c_str(), width, height, fps_.load());
    } else if (format != format_ || width != width_ || height != height_) {
        // The decoder and the recorder keep the first size and codec.
        ERROR_PRINT("The RTSP stream changed from %s %dx%d to %s %dx%d; restart to follow it.",
                    v4l2_util::FourccToString(format_).c_str(), width_.load(), height_.load(),
                    codec.c_str(), width, height);
        exit(EXIT_FAILURE);
    } else {
        // The decoder stays: the first packet is a keyframe.
        INFO_PRINT("Reconnected to %s", HideLogin(config_.camera).c_str());
    }
    return true;
}

bool RtspCapturer::FailToOpen(const std::string &reason) {
    if (!stopping_ && failed_opens_.Add()) {
        WARN_PRINT("Could not open %s: %s; retrying every second.",
                   HideLogin(config_.camera).c_str(), reason.c_str());
    }
    return false;
}

bool RtspCapturer::Open() {
    fmt_ctx_ = avformat_alloc_context();
    if (!fmt_ctx_) {
        return FailToOpen("out of memory");
    }
    fmt_ctx_->interrupt_callback.callback = &RtspCapturer::Interrupt;
    fmt_ctx_->interrupt_callback.opaque = this;

    AVDictionary *options = nullptr;
    av_dict_set(&options, "rtsp_flags", "prefer_tcp", 0);
    av_dict_set(&options, "allowed_media_types", "video", 0);
    av_dict_set(&options, "fflags", "nobuffer", 0);
    // FFmpeg 4.4 calls the socket timeout `stimeout`; its `timeout` would switch to listen mode.
    const AVInputFormat *rtsp = av_find_input_format("rtsp");
    bool has_stimeout = rtsp && av_opt_find((void *)&rtsp->priv_class, "stimeout", nullptr, 0,
                                            AV_OPT_SEARCH_FAKE_OBJ);
    av_dict_set_int(&options, has_stimeout ? "stimeout" : "timeout", kSocketTimeoutUs, 0);

    int ret = avformat_open_input(&fmt_ctx_, config_.camera.c_str(), nullptr, &options);
    av_dict_free(&options);
    if (ret < 0) {
        return FailToOpen(ErrorString(ret));
    }

    if ((ret = avformat_find_stream_info(fmt_ctx_, nullptr)) < 0 ||
        (ret = av_find_best_stream(fmt_ctx_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0)) < 0) {
        return FailToOpen("no video stream (" + ErrorString(ret) + ")");
    }
    stream_index_ = ret;

    return true;
}

void RtspCapturer::CloseAndWait() {
    avformat_close_input(&fmt_ctx_);
    has_first_keyframe_ = false;
    std::unique_lock<std::mutex> lock(retry_mtx_);
    retry_cv_.wait_for(lock, kRetryInterval, [this]() {
        return stopping_.load();
    });
}

int RtspCapturer::Interrupt(void *opaque) {
    return static_cast<RtspCapturer *>(opaque)->stopping_.load() ? 1 : 0;
}

void RtspCapturer::ReadPacket() {
    if (stopping_) {
        return;
    }
    if (!fmt_ctx_ && !Connect()) {
        CloseAndWait();
        return;
    }

    int ret = av_read_frame(fmt_ctx_, packet_);
    if (ret < 0) {
        if (!stopping_) {
            WARN_PRINT("Lost the RTSP stream (%s); reconnecting.", ErrorString(ret).c_str());
        }
        CloseAndWait();
        return;
    }
    if (packet_->stream_index != stream_index_) {
        av_packet_unref(packet_);
        return;
    }

    bool keyframe = packet_->flags & AV_PKT_FLAG_KEY;
    if (!has_first_keyframe_ && !keyframe) {
        av_packet_unref(packet_);
        return;
    }

    timeval timestamp = ToTimeval(latency::NowUs() * 1000);
    if (latency::Enabled()) {
        latency::RecordCapture(latency::SensorUs(timestamp), latency::NowUs());
    }

    uint32_t flags = keyframe ? V4L2_BUF_FLAG_KEYFRAME : 0;
    const AVCodecParameters *codecpar = fmt_ctx_->streams[stream_index_]->codecpar;
    bool prepend = !has_first_keyframe_ && IsAnnexB(codecpar->extradata, codecpar->extradata_size);
    has_first_keyframe_ = true;

    V4L2FrameBufferRef frame_buffer;
    if (!prepend) {
        // Decoders copy or decode the packet inside EmplaceBuffer(), so no copy is needed here.
        frame_buffer = V4L2FrameBuffer::Create(
            width_, height_,
            V4L2Buffer(packet_->data, format_, packet_->size, -1, flags, timestamp));
    } else {
        // Copied to prepend the parameter sets.
        size_t prefix = codecpar->extradata_size;
        frame_buffer = V4L2FrameBuffer::Create(width_, height_, prefix + packet_->size, format_);
        memcpy(frame_buffer->MutableData(), codecpar->extradata, prefix);
        memcpy(frame_buffer->MutableData() + prefix, packet_->data, packet_->size);
        frame_buffer->SetTimestamp(timestamp);
    }

    OnFrame(frame_buffer, timestamp);
    av_packet_unref(packet_);
}

void RtspCapturer::OnFrame(V4L2FrameBufferRef frame_buffer, timeval timestamp) {
    decoder_->EmplaceBuffer(frame_buffer, [this, timestamp](V4L2FrameBufferRef decoded_buffer) {
        decoded_buffer->SetTimestamp(timestamp);
        frames_.Publish(decoded_buffer);
    });
}

int RtspCapturer::fps() const { return fps_; }

int RtspCapturer::width(int stream_idx) const { return width_; }

int RtspCapturer::height(int stream_idx) const { return height_; }

webrtc::scoped_refptr<webrtc::I420BufferInterface> RtspCapturer::GetI420Frame(int stream_idx) {
    return frames_.GetI420Frame();
}

Subscription RtspCapturer::Subscribe(Subject<V4L2FrameBufferRef>::Callback callback,
                                     int stream_idx) {
    return frames_.Subscribe(std::move(callback));
}

void RtspCapturer::StartCapture() {
    INFO_PRINT("Connecting to RTSP camera %s", HideLogin(config_.camera).c_str());
    worker_ = std::make_unique<Worker>("RTSP Capturer", [this]() {
        ReadPacket();
    });
    worker_->Run();
}
