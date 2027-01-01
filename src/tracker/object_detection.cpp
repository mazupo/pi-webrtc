#include "tracker/object_detection.h"

#include <algorithm>
#include <utility>

#include "common/logging.h"
#include "common/utc_time.h"

#if defined(USE_DEEPSTREAM)
#include <yaml-cpp/yaml.h>

#include "tracker/nv_mot_tracker.h"
#endif

// Empty if the file is wrong.
static std::string CheckedTrackerConfig(const std::string &path) {
    if (path.empty()) {
        return "";
    }
#if defined(USE_DEEPSTREAM)
    std::string problem = "it has no settings";
    try {
        if (YAML::LoadFile(path).IsMap()) {
            return path;
        }
    } catch (const YAML::Exception &ex) {
        problem = ex.what();
    }
    ERROR_PRINT("Objects are not tracked. --tracker-config %s: %s", path.c_str(), problem.c_str());
#else
    ERROR_PRINT("This build has no object tracking.");
#endif
    return "";
}

ObjectDetection::ObjectDetection(std::shared_ptr<VideoCapturer> source,
                                 std::unique_ptr<BaseDetector> detector,
                                 const std::string &tracker_config, bool running, bool overlay)
    : source_(std::move(source)),
      detector_(std::move(detector)),
      tracker_config_(CheckedTrackerConfig(tracker_config)),
      overlay_(overlay),
      running_(running),
      worker_("Object detection", [this](const Frame &frame) {
          Handle(frame);
      }) {
    subscription_ = source_->Subscribe(
        [this](const FrameBufferRef &frame) {
            if (running_ && frame->GetDmaFd() > 0) {
                worker_.Put({frame, UtcMs(), std::chrono::steady_clock::now()});
            }
        },
        source_->has_sub_stream() ? 1 : 0);
}

void ObjectDetection::SetRunning(bool running) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (running_.exchange(running) == running) {
        return;
    }
    failed_ = false;
    latest_results_ = nullptr;
    forget_tracks_ = true;
}

void ObjectDetection::Handle(const Frame &frame) {
    if (!running_) {
        return;
    }
    const auto &picture = frame.buffer;
    const bool new_tracker = forget_tracks_.exchange(false) || picture->width() != tracker_width_ ||
                             picture->height() != tracker_height_;
    if (!tracker_config_.empty() && new_tracker) {
        CreateTracker(picture->width(), picture->height());
        return; // the camera may reuse this frame by now
    }

    // Copies the picture before the camera reuses it.
    if (tracker_) {
        tracker_->SetPicture(picture);
    }
    auto answer = detector_->Detect(picture);
    std::shared_ptr<DetectionResults> results;
    if (answer) {
        results = std::make_shared<DetectionResults>(std::move(*answer));
        results->utc_ms = frame.utc_ms;
        results->came_at = frame.came_at;
        if (tracker_) {
            Track(*results);
        }
    }
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!running_) {
            return;
        }
        failed_ = !results;
        latest_results_ = results;
    }
    if (results) {
        results_subject_.Next(*results);
    }
}

void ObjectDetection::Track(DetectionResults &results) {
    tracker_->Track(results);
    for (auto &box : results.boxes) {
        if (box.track_id >= 0) {
            box.track_id += first_track_id_;
            last_track_id_ = std::max(last_track_id_, box.track_id);
        }
    }
}

// RTSP cameras may change size.
void ObjectDetection::CreateTracker(int width, int height) {
    tracker_width_ = width;
    tracker_height_ = height;
    tracker_.reset();
    first_track_id_ = last_track_id_ + 1;
#if defined(USE_DEEPSTREAM)
    tracker_ = NvMotTracker::Create(tracker_config_, width, height);
#endif
}
