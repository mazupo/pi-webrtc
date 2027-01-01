#include "tracker/object_detection.h"

#include <utility>

#include "common/logging.h"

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
      running_(running),
      overlay_(overlay),
      worker_("Object detection", [this](const FrameBufferRef &frame) {
          Handle(frame);
      }) {
    subscription_ = source_->Subscribe(
        [this](const FrameBufferRef &frame) {
            if (running_ && frame->GetDmaFd() > 0) {
                worker_.Put(frame);
            }
        },
        source_->has_sub_stream() ? 1 : 0);
}

void ObjectDetection::Handle(const FrameBufferRef &frame) {
    if (!tracker_config_.empty() &&
        (frame->width() != tracker_width_ || frame->height() != tracker_height_)) {
        CreateTracker(frame->width(), frame->height());
        return; // the camera may reuse this frame by now
    }

    // Copies the picture before the camera reuses it.
    if (tracker_) {
        tracker_->SetPicture(frame);
    }
    auto results = detector_->Detect(frame);
    if (tracker_) {
        tracker_->Track(results);
    }
    latest_results_ = std::make_shared<const DetectionResults>(std::move(results));
}

// Once per size: an RTSP camera has none before its first frame, and may change it.
void ObjectDetection::CreateTracker(int width, int height) {
    tracker_width_ = width;
    tracker_height_ = height;
    tracker_.reset();
#if defined(USE_DEEPSTREAM)
    tracker_ = NvMotTracker::Create(tracker_config_, width, height);
#endif
}
