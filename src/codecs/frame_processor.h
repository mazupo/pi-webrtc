#ifndef FRAME_PROCESSOR_H_
#define FRAME_PROCESSOR_H_

#include <functional>

#include <linux/videodev2.h>

#include "common/frame_buffer.h"

struct EncoderConfig {
    int width;
    int height;
    int fps = 30;
    int bitrate = 2 * 1024 * 1024;
    int max_bitrate = 0;
    int keyframe_interval = 600;
    int idr_interval = 256;
    bool frame_dropping = true;
    int thread_count = 4;
    bool is_dma_src = false;
    uint32_t src_pix_fmt = 0;
    int src_plane_height = 0; // rows per source plane when the producer pads the height
    uint32_t dst_pix_fmt = 0;
    v4l2_mpeg_video_bitrate_mode rc_mode = V4L2_MPEG_VIDEO_BITRATE_MODE_CBR;
    int temporal_layers = 1;
};

struct ScalerConfig {
    int src_width;
    int src_height;
    int dst_width;
    int dst_height;
    uint32_t src_pix_fmt = 0;
    bool is_dma_src = false;
    bool is_dma_dst = false;
    int src_plane_height = 0; // rows per source plane when the producer pads the height
    int num_buffers = 6;      // that others hold at once, on Jetson
};

struct DecoderConfig {
    int width;
    int height;
    uint32_t src_pix_fmt = 0;
    bool is_dma_dst = false;
};

class FrameProcessor {
  public:
    virtual ~FrameProcessor() = default;

    /**
     * Submits a frame buffer to a processing unit (e.g., ISP, encoder).
     *
     * This method enqueues the given frame buffer into the hardware pipeline. The callback will be
     * triggered with the resulting buffer when processing is completed.
     *
     * @param frame_buffer Frame buffer to be processed by the device.
     * @param on_capture Callback invoked with the resulting frame buffer.
     */
    virtual void EmplaceBuffer(FrameBufferRef frame_buffer,
                               std::function<void(FrameBufferRef)> on_capture) = 0;

  protected:
    virtual bool Initialize() = 0;
};

#endif
