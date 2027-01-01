#ifndef NV_MOT_TRACKER_H_
#define NV_MOT_TRACKER_H_

#include <memory>
#include <string>
#include <unordered_map>

#include "common/drop_counter.h"
#include "common/nvidia/nv_dma_buffer.h"
#include "tracker/base_tracker.h"

struct NvMOTContext;

// NvDCF, NvDeepSORT, NvSORT or IOU, as the config says.
class NvMotTracker : public BaseTracker {
  public:
    // Null on failure.
    static std::unique_ptr<NvMotTracker> Create(const std::string &config_path, int width,
                                                int height);

    ~NvMotTracker() override;

    void SetPicture(const FrameBufferRef &frame) override;
    void Track(DetectionResults &results) override;

  private:
    NvMOTContext *context_ = nullptr;
    std::unique_ptr<NvDmaBuffer> picture_;
    bool has_picture_ = false;
    uint32_t max_targets_ = 150;
    uint32_t frame_num_ = 0;
    DropCounter failures_;
    std::unordered_map<int, std::string> labels_;

    NvMotTracker() = default;

    bool Init(const std::string &config_path, int width, int height);
};

#endif // NV_MOT_TRACKER_H_
