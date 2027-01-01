#include "common/nvidia/nv_dma_buffer.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool ok, const std::string &what) {
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (!ok) {
        ++g_failures;
    }
}

} // namespace

int main() {
    auto queue = CreateNvBuffers(6, 1280, 720);
    std::vector<std::shared_ptr<NvDmaBuffer>> held;
    while (auto buffer = queue->borrow()) {
        held.push_back(std::move(buffer));
    }
    Check(held.size() == 6, "no more than six buffers");
    const int fd = held[2]->fd();
    held.erase(held.begin() + 2);
    Check(queue->borrow()->fd() == fd, "a buffer that nobody holds comes back");
    held.clear();
    Check(queue->size() == 6, "all came back");

    std::shared_ptr<NvDmaBuffer> picture = NvDmaBuffer::Create(1280, 720);
    std::vector<uint8_t> pixels(1280 * 720);
    for (size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = 40 + (i % 1280 + i / 1280) / 16;
    }
    std::vector<uint8_t> colors(1280 * 360, 100); // ToI420() smooths them a little
    Raw2NvBufSurface(pixels.data(), 0, 0, 1280, 720, picture->surface());
    Raw2NvBufSurface(colors.data(), 0, 1, 640, 360, picture->surface());

    auto copy = queue->borrow();
    CudaStream stream;
    Check(copy->CopyFrom(picture->picture(), stream), "a copy");
    auto frame = copy->ToFrame({12, 34});
    copy = nullptr;
    Check(frame->timestamp().tv_sec == 12 && frame->timestamp().tv_usec == 34, "its timestamp");
    const auto a = picture->ToFrame({})->ToI420();
    const auto b = frame->ToI420();
    Check(memcmp(a->DataY(), b->DataY(), 1280 * 720 * 3 / 2) == 0, "the same pixels");

    std::shared_ptr<NvDmaBuffer> small = NvDmaBuffer::Create(640, 360);
    Check(small->CopyFrom(picture->picture(), stream), "a smaller copy");
    const auto c = small->ToFrame({})->ToI420();
    bool close = c->DataU()[0] == a->DataU()[0];
    for (int y = 0; y < 360; ++y) {
        for (int x = 0; x < 640; ++x) {
            const auto *four = a->DataY() + y * 2 * 1280 + x * 2;
            const int average = (four[0] + four[1] + four[1280] + four[1281]) / 4;
            close = close && std::abs(c->DataY()[y * 640 + x] - average) <= 1;
        }
    }
    Check(close, "each pixel is the average of four");

    Check(queue->size() == 5, "the frame holds its buffer");
    std::weak_ptr<NvBufferQueue> left = queue;
    queue.reset();
    Check(!left.expired() && frame->ToI420() != nullptr, "also after the queue is let go");
    frame = nullptr;
    Check(left.expired(), "the last frame frees them all");

    std::cout << (g_failures ? "FAILED: " + std::to_string(g_failures) : "all passed") << std::endl;
    return g_failures ? 1 : 0;
}
