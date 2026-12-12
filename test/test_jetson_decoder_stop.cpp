// Stops the decoder after 0-5 frames, at once or once decoded, within 500 ms; once decoded,
// all frames but the last (held for the next) must have come out.
#include "codecs/jetson/jetson_decoder.h"
#include "codecs/jetson/jetson_encoder.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

int main() {
    const int kWidth = 1280;
    const int kHeight = 720;
    const int kFrames = 5;

    // Encoded H.264; the first frame is IDR.
    std::vector<V4L2FrameBufferRef> h264;
    {
        std::mutex mtx;
        auto encoder = JetsonEncoder::Create(
            {.width = kWidth, .height = kHeight, .dst_pix_fmt = V4L2_PIX_FMT_H264});
        for (int i = 0; i < kFrames; i++) {
            auto frame = V4L2FrameBuffer::Create(kWidth, kHeight, kWidth * kHeight * 3 / 2,
                                                 V4L2_PIX_FMT_YUV420);
            memset(frame->MutableData(), 40 + i * 40, frame->size());
            encoder->EmplaceBuffer(frame, [&](V4L2FrameBufferRef encoded) {
                auto copy =
                    V4L2FrameBuffer::Create(kWidth, kHeight, encoded->size(), V4L2_PIX_FMT_H264);
                memcpy(copy->MutableData(), encoded->Data(), encoded->size());
                std::lock_guard<std::mutex> lock(mtx);
                h264.push_back(copy);
            });
        }
    }
    if (h264.size() != kFrames) {
        printf("FAIL: %zu frames encoded\n", h264.size());
        return 1;
    }

    const long long kMaxStopMs = 500;
    int failures = 0;
    for (int wait_ms : {0, 200}) {
        for (int round = 1; round <= 3; round++) {
            for (int frames = 0; frames <= kFrames; frames++) {
                auto decoder = JetsonDecoder::Create({.width = kWidth,
                                                      .height = kHeight,
                                                      .src_pix_fmt = V4L2_PIX_FMT_H264,
                                                      .is_dma_dst = true});
                std::atomic<int> decoded{0};
                for (int i = 0; i < frames; i++) {
                    decoder->EmplaceBuffer(h264[i], [&](V4L2FrameBufferRef) {
                        decoded++;
                    });
                    // At camera pace.
                    std::this_thread::sleep_for(std::chrono::milliseconds(33));
                }
                // With a wait, decoding finishes first.
                std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
                int before = decoded;
                auto start = std::chrono::steady_clock::now();
                decoder.reset();
                long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
                bool ok = ms <= kMaxStopMs && (wait_ms == 0 || before >= frames - 1);
                failures += ok ? 0 : 1;
                printf("%s, round %d, %d frames: %d decoded, stopped in %lld ms%s\n",
                       wait_ms ? "decoded" : "right away", round, frames, before, ms,
                       ok ? "" : " (FAILED)");
                fflush(stdout);
            }
        }
    }
    printf(failures ? "FAIL: %d stops\n" : "PASS\n", failures);
    return failures ? 1 : 0;
}
