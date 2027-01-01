#ifndef BASE_TRACKER_H_
#define BASE_TRACKER_H_

#include "common/frame_buffer.h"
#include "detector/detection_result.h"

class BaseTracker {
  public:
    virtual ~BaseTracker() = default;

    // Copies the picture for the next Track().
    virtual void SetPicture(const FrameBufferRef &frame) = 0;

    // Sets track_id. Call it without boxes too, so lost objects end.
    virtual void Track(DetectionResults &results) = 0;
};

#endif // BASE_TRACKER_H_
