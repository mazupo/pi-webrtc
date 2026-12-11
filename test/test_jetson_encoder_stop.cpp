// Stops the encoder after 0-5 copied or DMA frames; all must come out, then EOS, within 500 ms.
#include "capturer/libargus_capturer.h"
#include "codecs/jetson/jetson_encoder.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>

int main() {
    VideoCaptureConfig config{
        .camera_id = 0,
        .width = 1920,
        .height = 1080,
        .fps = 30,
        .hw_accel = false,
    };
    auto capturer = LibargusCapturer::Create(config);

    std::mutex mtx;
    std::condition_variable frame_came;
    V4L2FrameBufferRef latest;
    int frames_seen = 0;
    auto observer = capturer->Subscribe([&](V4L2FrameBufferRef frame_buffer) {
        std::lock_guard<std::mutex> lock(mtx);
        latest = frame_buffer;
        frames_seen++;
        frame_came.notify_all();
    });
    auto next_frame = [&]() {
        std::unique_lock<std::mutex> lock(mtx);
        int seen = frames_seen;
        frame_came.wait(lock, [&] {
            return frames_seen > seen;
        });
        return latest;
    };

    const long long kMaxStopMs = 500;
    int failures = 0;
    for (bool dma : {false, true}) {
        for (int round = 1; round <= 3; round++) {
            for (int frames = 0; frames <= 5; frames++) {
                auto encoder = JetsonEncoder::Create({.width = config.width,
                                                      .height = config.height,
                                                      .is_dma_src = dma,
                                                      .dst_pix_fmt = V4L2_PIX_FMT_H264});
                std::atomic<int> encoded{0};
                for (int i = 0; i < frames; i++) {
                    encoder->EmplaceBuffer(next_frame(), [&](V4L2FrameBufferRef) {
                        encoded++;
                    });
                }
                auto start = std::chrono::steady_clock::now();
                encoder.reset();
                long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
                bool ok = ms <= kMaxStopMs && encoded == frames;
                failures += ok ? 0 : 1;
                printf("%s, round %d, %d frames: %d out, stopped in %lld ms%s\n",
                       dma ? "dma" : "copied", round, frames, encoded.load(), ms,
                       ok ? "" : " (FAILED)");
                fflush(stdout);
            }
        }
    }
    printf(failures ? "FAIL: %d stops\n" : "PASS\n", failures);
    return failures ? 1 : 0;
}
