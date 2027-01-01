#ifndef OBJECT_DETECTION_H_
#define OBJECT_DETECTION_H_

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>

#include "capturer/video_capturer.h"
#include "common/frame_buffer.h"
#include "common/newest_worker.h"
#include "detector/base_detector.h"
#include "tracker/base_tracker.h"

// For one camera, on its own thread.
class ObjectDetection {
  public:
    // Needs DMA buffers. No track_id without `tracker_config`.
    ObjectDetection(std::shared_ptr<VideoCapturer> source, std::unique_ptr<BaseDetector> detector,
                    const std::string &tracker_config, bool running, bool overlay);

    // Null without an answer.
    std::shared_ptr<const DetectionResults> GetLatestResults() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return latest_results_;
    }

    void SetRunning(bool running);
    bool running() const { return running_; }
    // For the last frame.
    bool failed() const { return failed_; }

    // On the detection thread.
    Subscription Subscribe(Subject<DetectionResults>::Callback callback) {
        return results_subject_.Subscribe(std::move(callback));
    }

    void SetOverlay(bool overlay) { overlay_ = overlay; }
    bool overlay() const { return overlay_; }

  private:
    const std::shared_ptr<VideoCapturer> source_;
    const std::unique_ptr<BaseDetector> detector_;
    const std::string tracker_config_;
    std::atomic<bool> overlay_;

    mutable std::mutex state_mutex_; // no late answer after a stop
    std::atomic<bool> running_;
    std::atomic<bool> failed_ = false;
    std::atomic<bool> forget_tracks_ = false;
    std::shared_ptr<const DetectionResults> latest_results_;
    Subject<DetectionResults> results_subject_;

    // Worker only.
    std::unique_ptr<BaseTracker> tracker_;
    int tracker_width_ = 0;
    int tracker_height_ = 0;
    int last_track_id_ = -1;
    int first_track_id_ = 0; // so no ID is used twice

    struct Frame {
        FrameBufferRef buffer;
        int64_t utc_ms;
        std::chrono::steady_clock::time_point came_at;
    };
    NewestWorker<Frame> worker_;
    Subscription subscription_; // must be last

    void Handle(const Frame &frame);
    void Track(DetectionResults &results);
    void CreateTracker(int width, int height);
};

#endif // OBJECT_DETECTION_H_
