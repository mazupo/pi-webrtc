#ifndef BOX_PAINTER_H_
#define BOX_PAINTER_H_

#include <functional>
#include <memory>

#include "common/drop_counter.h"
#include "common/newest_worker.h"
#include "common/nvidia/nv_dma_buffer.h"
#include "overlay/box_pixels.h"
#include "tracker/object_detection.h"

// Draws on a copy: the recorder and the model read the same frames.
class BoxPainter {
  public:
    using Callback = std::function<void(FrameBufferRef)>;

    explicit BoxPainter(std::shared_ptr<ObjectDetection> detection);
    ~BoxPainter();

    // Needs DMA buffers. Skips old frames.
    void Paint(const FrameBufferRef &frame, int width, int height, Callback on_painted);

  private:
    struct Task {
        FrameBufferRef frame;
        int width;
        int height;
        Callback on_painted;
    };
    struct Gpu;

    const std::shared_ptr<ObjectDetection> detection_;
    const std::unique_ptr<Gpu> gpu_;
    // All of this size.
    std::shared_ptr<NvBufferQueue> free_canvases_;
    int canvas_width_ = 0;
    int canvas_height_ = 0;
    BoxPixels box_pixels_;
    DropCounter failures_;
    NewestWorker<Task> worker_; // must be last

    void Handle(const Task &task);
    // Both are done after stream.Wait().
    std::shared_ptr<NvDmaBuffer> CopyToCanvas(const Task &task);
    void Draw(const DetectionResults &results, const NvDmaBuffer &canvas);
};

#endif // BOX_PAINTER_H_
