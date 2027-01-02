#include "overlay/box_painter.h"

#include <span>

#include <cuda_runtime.h>

#include "common/logging.h"
#include "overlay/set_pixels.h"

namespace {

// About 50 objects at 1080p.
constexpr size_t kMaxPixels = 1 << 19;
// The encoder holds some.
constexpr int kCanvasCount = 4;

} // namespace

struct BoxPainter::Gpu {
    CudaStream stream;
    Pixel *pixels = nullptr; // shared with the GPU

    Gpu() {
        const auto error = cudaHostAlloc(reinterpret_cast<void **>(&pixels),
                                         kMaxPixels * sizeof(Pixel), cudaHostAllocDefault);
        if (error != cudaSuccess) {
            ERROR_PRINT("Found objects are not drawn: %s", cudaGetErrorString(error));
        }
    }
    ~Gpu() { cudaFreeHost(pixels); }
};

BoxPainter::BoxPainter(std::shared_ptr<ObjectDetection> detection)
    : detection_(std::move(detection)),
      gpu_(std::make_unique<Gpu>()),
      worker_("Box painter", [this](const Task &task) {
          Handle(task);
      }) {}

BoxPainter::~BoxPainter() = default;

void BoxPainter::Paint(const FrameBufferRef &frame, int width, int height, Callback on_painted) {
    worker_.Put({frame, width, height, std::move(on_painted)});
}

void BoxPainter::Handle(const Task &task) {
    const auto results = detection_->overlay() ? detection_->GetLatestResults() : nullptr;
    const bool has_boxes = results && !results->boxes.empty();
    const bool same_size = task.width == task.frame->width() && task.height == task.frame->height();
    if (same_size && !has_boxes) {
        task.on_painted(task.frame);
        return;
    }

    auto canvas = CopyToCanvas(task);
    if (canvas && has_boxes) {
        Draw(*results, *canvas);
    }
    if (canvas && gpu_->stream.Wait()) {
        task.on_painted(canvas->ToFrame(task.frame->timestamp()));
        return;
    }
    if (const int count = failures_.Add()) {
        ERROR_PRINT("Found objects were not drawn on %d frames of %dx%d", count, task.width,
                    task.height);
    }
    if (same_size) {
        task.on_painted(task.frame);
    }
}

// Null if the encoders still read them all.
std::shared_ptr<NvDmaBuffer> BoxPainter::CopyToCanvas(const Task &task) {
    if (task.width != canvas_width_ || task.height != canvas_height_) {
        canvas_width_ = task.width;
        canvas_height_ = task.height;
        free_canvases_ = CreateNvBuffers(kCanvasCount, task.width, task.height);
    }
    auto canvas = free_canvases_->borrow();
    const auto &picture = static_cast<NvDmaBuffer *>(task.frame->token())->picture();
    const bool copied = canvas && canvas->picture().CopyFrom(picture, gpu_->stream);
    return copied ? canvas : nullptr;
}

void BoxPainter::Draw(const DetectionResults &results, const NvDmaBuffer &canvas) {
    if (!gpu_->pixels) {
        return;
    }
    const size_t count = box_pixels_.Find(results, canvas_width_, canvas_height_,
                                          std::span(gpu_->pixels, kMaxPixels));
    if (count > 0) {
        SetPixels(canvas.picture(), gpu_->pixels, count, gpu_->stream);
    }
}
