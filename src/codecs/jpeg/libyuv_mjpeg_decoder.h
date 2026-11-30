#ifndef LIBYUV_MJPEG_DECODER_H_
#define LIBYUV_MJPEG_DECODER_H_

#include "codecs/frame_processor.h"
#include "common/drop_counter.h"

// Decodes MJPEG to I420 when there is no hardware decoder.
class LibyuvMjpegDecoder : public FrameProcessor {
  public:
    explicit LibyuvMjpegDecoder(DecoderConfig config);

    void EmplaceBuffer(V4L2FrameBufferRef frame_buffer,
                       std::function<void(V4L2FrameBufferRef)> on_capture) override;

  protected:
    bool Initialize() override;

  private:
    DecoderConfig config_;
    DropCounter dropped_frames_;
};

#endif // LIBYUV_MJPEG_DECODER_H_
