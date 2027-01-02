#ifndef BASE_DETECTOR_H_
#define BASE_DETECTOR_H_

#include <optional>

#include "common/frame_buffer.h"
#include "detector/detection_result.h"

class BaseDetector {
  public:
    virtual ~BaseDetector() = default;

    // Nothing if the model failed.
    virtual std::optional<DetectionResults> Detect(const FrameBufferRef &frame) = 0;
};

#endif // BASE_DETECTOR_H_
