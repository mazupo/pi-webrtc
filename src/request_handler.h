#ifndef REQUEST_HANDLER_H_
#define REQUEST_HANDLER_H_

#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <rtc_base/thread.h>

#include "rtc/datachannel/request_sink.h"

class ObjectDetection;
class RecorderManager;
class VideoCapturer;

// Runs requests one at a time on its own thread.
class RequestHandler : public RequestSink {
  public:
    static std::unique_ptr<RequestHandler>
    Create(std::shared_ptr<VideoCapturer> camera, int stream_idx,
           std::map<std::string, std::shared_ptr<ObjectDetection>> detections,
           std::vector<std::string> record_paths, std::vector<std::string> ondemand_paths);

    RequestHandler(std::shared_ptr<VideoCapturer> camera, int stream_idx,
                   std::map<std::string, std::shared_ptr<ObjectDetection>> detections,
                   std::vector<std::string> record_paths, std::vector<std::string> ondemand_paths);

    void SetOnDemandRecorder(std::shared_ptr<RecorderManager> recorder);
    void OnRequest(const protocol::Request &request, const Answer &answer) override;
    void OnAskerGone(const std::string &asker) override;

  private:
    void HandleRequest(const protocol::Request &request, const Answer &answer);
    void TakeSnapshot(const protocol::TakeSnapshotRequest &request, const Answer &answer);
    void QueryFile(const protocol::QueryFileRequest &request, const Answer &answer);
    void ResponseQueryFile(const Answer &answer, const std::vector<std::string> &paths,
                           protocol::VideoMode mode);
    void TransferFile(const protocol::TransferFileRequest &request, const Answer &answer);
    void ControlCamera(const protocol::ControlCameraRequest &request);
    void StartRecording(const Answer &answer);
    void StopRecording(const Answer &answer);
    void SetDetection(const protocol::SetDetectionRequest &request, const Answer &answer);
    void GetDetections(const std::string &camera, const Answer &answer);

    std::shared_ptr<VideoCapturer> camera_; // the first one
    int stream_idx_;
    std::map<std::string, std::shared_ptr<ObjectDetection>> detections_; // by camera alias
    std::vector<std::string> record_paths_;
    std::vector<std::string> ondemand_paths_;
    std::weak_ptr<RecorderManager> ondemand_recorder_;

    // Used only on thread_.
    // Who started the on-demand recording.
    std::string recording_asker_;
    // Askers that just left, and when.
    std::map<std::string, std::chrono::steady_clock::time_point> gone_;

    // Last, so it stops before the members its tasks use.
    std::unique_ptr<webrtc::Thread> thread_;
};

#endif // REQUEST_HANDLER_H_
