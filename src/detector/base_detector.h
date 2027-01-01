#ifndef BASE_DETECTOR_H_
#define BASE_DETECTOR_H_

#include "common/frame_buffer.h"
#include "detector/detection_result.h"

class BaseDetector {
  public:
    virtual ~BaseDetector() = default;

    // Runs the model on one frame and waits for the answer.
    virtual DetectionResults Detect(const FrameBufferRef &frame) = 0;
};

#endif // BASE_DETECTOR_H_
