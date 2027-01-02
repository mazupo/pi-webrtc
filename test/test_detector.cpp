#include <iostream>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}
#include <nvbufsurface.h>

#include "common/nvidia/nv_dma_buffer.h"
#include "detector/jetson_detector.h"

// Like a camera frame.
static FrameBufferRef LoadPicture(const char *path) {
    AVFormatContext *format = nullptr;
    AVPacket *packet = av_packet_alloc();
    if (avformat_open_input(&format, path, nullptr, nullptr) < 0 ||
        avformat_find_stream_info(format, nullptr) < 0 || av_read_frame(format, packet) < 0) {
        return nullptr;
    }
    const auto *params = format->streams[packet->stream_index]->codecpar;
    AVCodecContext *decoder = avcodec_alloc_context3(avcodec_find_decoder(params->codec_id));
    AVFrame *frame = av_frame_alloc();
    if (avcodec_parameters_to_context(decoder, params) < 0 ||
        avcodec_open2(decoder, nullptr, nullptr) < 0 || avcodec_send_packet(decoder, packet) < 0 ||
        avcodec_send_packet(decoder, nullptr) < 0 || avcodec_receive_frame(decoder, frame) < 0) {
        return nullptr;
    }

    const int width = frame->width & ~1;
    const int height = frame->height & ~1;
    std::vector<uint8_t> nv12(width * height * 3 / 2);
    uint8_t *planes[] = {nv12.data(), nv12.data() + width * height};
    int strides[] = {width, width};
    auto *scaler =
        sws_getContext(width, height, static_cast<AVPixelFormat>(frame->format), width, height,
                       AV_PIX_FMT_NV12, SWS_ACCURATE_RND, nullptr, nullptr, nullptr);
    sws_scale(scaler, frame->data, frame->linesize, 0, height, planes, strides);

    std::shared_ptr<NvDmaBuffer> picture = NvDmaBuffer::Create(width, height);
    Raw2NvBufSurface(planes[0], 0, 0, width, height, picture->surface());
    Raw2NvBufSurface(planes[1], 0, 1, width / 2, height / 2, picture->surface());
    return picture->ToFrame({});
}

// Prints score, class, x, y, width, height.
int main(int argc, char *argv[]) {
    if (argc != 3) {
        std::cerr << "Usage: " << argv[0] << " <detector-config.yml> <picture>" << std::endl;
        return 1;
    }
    av_log_set_level(AV_LOG_ERROR);
    const auto config = DetectorConfig::Load(argv[1]);
    const auto detector = config ? JetsonDetector::Create(*config) : nullptr;
    if (!detector) {
        return 1;
    }
    const auto picture = LoadPicture(argv[2]);
    if (!picture) {
        std::cerr << "Cannot read " << argv[2] << std::endl;
        return 1;
    }

    const auto results = detector->Detect(picture);
    if (!results) {
        return 1;
    }
    for (const auto &box : results->boxes) {
        printf("%.3f %s %.1f %.1f %.1f %.1f\n", box.confidence, box.label.c_str(), box.x, box.y,
               box.w, box.h);
    }
    return 0;
}
