#ifndef JETSON_DETECTOR_H_
#define JETSON_DETECTOR_H_

#include <memory>

#include "detector/base_detector.h"
#include "detector/detector_config.h"
#include "detector/output_reader.h"

// Call it from one thread only.
class JetsonDetector : public BaseDetector {
  public:
    // Null on failure.
    static std::unique_ptr<JetsonDetector> Create(const DetectorConfig &config);

    ~JetsonDetector() override;

    DetectionResults Detect(const FrameBufferRef &frame) override;

  private:
    struct TrtEngine;

    const DetectorConfig config_;
    std::unique_ptr<TrtEngine> engine_;
    int infer_width_ = 0;
    int infer_height_ = 0;

    explicit JetsonDetector(const DetectorConfig &config);

    bool InitEngine();
};

#endif // JETSON_DETECTOR_H_
