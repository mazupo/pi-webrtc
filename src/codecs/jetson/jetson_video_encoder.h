#ifndef JETSON_VIDEO_ENCODER_H_
#define JETSON_VIDEO_ENCODER_H_

// WebRTC
#include <api/video/video_timing.h>
#include <api/video_codecs/video_encoder.h>

#include <atomic>
#include <optional>

#include "codecs/jetson/jetson_encoder.h"
#include "codecs/rtc_encoder_config.h"
#include "common/frame_buffer.h"

class JetsonVideoEncoder : public webrtc::VideoEncoder {
  public:
    static std::unique_ptr<webrtc::VideoEncoder>
    Create(RtcEncoderConfig config, webrtc::VideoCodecType codec_type = webrtc::kVideoCodecGeneric);
    JetsonVideoEncoder(RtcEncoderConfig config,
                       webrtc::VideoCodecType codec_type = webrtc::kVideoCodecGeneric);

    int32_t InitEncode(const webrtc::VideoCodec *codec_settings,
                       const VideoEncoder::Settings &settings) override;
    int32_t RegisterEncodeCompleteCallback(webrtc::EncodedImageCallback *callback) override;
    int32_t Release() override;
    int32_t Encode(const webrtc::VideoFrame &frame,
                   const std::vector<webrtc::VideoFrameType> *frame_types) override;
    void SetRates(const RateControlParameters &parameters) override;
    webrtc::VideoEncoder::EncoderInfo GetEncoderInfo() const override;

  protected:
    int width_;
    int height_;
    int target_fps_;
    int target_bitrate_bps_;
    int max_bitrate_kbps_;
    bool is_dma_;
    std::string name_;
    webrtc::VideoCodec codec_;
    webrtc::EncodedImage encoded_image_;
    std::atomic<webrtc::EncodedImageCallback *> callback_;
    std::optional<webrtc::VideoPlayoutDelay> playout_delay_;
    std::unique_ptr<JetsonEncoder> encoder_;
    bool adaptive_;
    std::vector<webrtc::VideoEncoder::ResolutionBitrateLimits> bitrate_limits_;

    virtual void SendFrame(const webrtc::VideoFrame &frame, const FrameBuffer &encoded_buffer);

  private:
    static uint32_t GetV4L2CodecFormat(webrtc::VideoCodecType codec);
};

#endif
