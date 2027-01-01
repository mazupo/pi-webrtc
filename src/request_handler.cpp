#include "request_handler.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>

#include "capturer/video_capturer.h"
#include "common/logging.h"
#include "recorder/media_files.h"
#include "recorder/recorder_manager.h"
#include "tracker/object_detection.h"

namespace {

constexpr uint64_t kMaxFilePart = 1024 * 1024;

// A request can still come this long after its asker left.
constexpr auto kGoneGrace = std::chrono::seconds(2);

std::string MimeType(const std::string &path) {
    auto ext = std::filesystem::path(path).extension().string();
    if (ext == ".mp4") {
        return "video/mp4";
    }
    if (ext == ".jpg") {
        return "image/jpeg";
    }
    return "application/octet-stream";
}

void FillDetections(const ObjectDetection &detection, protocol::CameraDetections &found) {
    found.set_running(detection.running());
    found.set_overlay(detection.overlay());
    found.set_failed(detection.failed());
    const auto results = detection.GetLatestResults();
    if (!results) {
        return;
    }
    const auto age = std::chrono::steady_clock::now() - results->came_at;
    found.set_age_ms(std::chrono::duration_cast<std::chrono::milliseconds>(age).count());
    for (const auto &box : results->boxes) {
        auto *object = found.add_objects();
        object->set_class_id(box.class_id);
        object->set_label(box.label);
        object->set_confidence(box.confidence);
        object->set_x(box.x / results->src_width);
        object->set_y(box.y / results->src_height);
        object->set_width(box.w / results->src_width);
        object->set_height(box.h / results->src_height);
        if (box.track_id >= 0) {
            object->set_track_id(box.track_id);
        }
    }
}

} // namespace

std::unique_ptr<RequestHandler>
RequestHandler::Create(std::shared_ptr<VideoCapturer> camera, int stream_idx,
                       std::map<std::string, std::shared_ptr<ObjectDetection>> detections,
                       std::vector<std::string> record_paths,
                       std::vector<std::string> ondemand_paths) {
    return std::make_unique<RequestHandler>(std::move(camera), stream_idx, std::move(detections),
                                            std::move(record_paths), std::move(ondemand_paths));
}

RequestHandler::RequestHandler(std::shared_ptr<VideoCapturer> camera, int stream_idx,
                               std::map<std::string, std::shared_ptr<ObjectDetection>> detections,
                               std::vector<std::string> record_paths,
                               std::vector<std::string> ondemand_paths)
    : camera_(std::move(camera)),
      stream_idx_(stream_idx),
      detections_(std::move(detections)),
      record_paths_(std::move(record_paths)),
      ondemand_paths_(std::move(ondemand_paths)),
      thread_(webrtc::Thread::Create()) {
    if (!thread_->Start()) {
        ERROR_PRINT("Request thread start failed!");
        std::exit(EXIT_FAILURE);
    }
}

void RequestHandler::SetOnDemandRecorder(std::shared_ptr<RecorderManager> recorder) {
    ondemand_recorder_ = recorder;
}

void RequestHandler::OnRequest(const protocol::Request &request, const Answer &answer) {
    thread_->PostTask([this, request, answer]() {
        HandleRequest(request, answer);
    });
}

// On thread_, so in order with the requests.
void RequestHandler::OnAskerGone(const std::string &asker) {
    thread_->PostTask([this, asker]() {
        auto now = std::chrono::steady_clock::now();
        std::erase_if(gone_, [now](const auto &entry) {
            return now - entry.second > kGoneGrace;
        });
        gone_[asker] = now;

        auto recorder = ondemand_recorder_.lock();
        if (asker != recording_asker_ || !recorder || !recorder->is_recording()) {
            return;
        }
        DEBUG_PRINT("The client that started the on-demand recording is gone. Stopping it.");
        recorder->Stop();
    });
}

void RequestHandler::HandleRequest(const protocol::Request &request, const Answer &answer) {
    switch (request.payload_case()) {
        case protocol::Request::kTakeSnapshot:
            return TakeSnapshot(request.take_snapshot(), answer);
        case protocol::Request::kQueryFile:
            return QueryFile(request.query_file(), answer);
        case protocol::Request::kTransferFile:
            return TransferFile(request.transfer_file(), answer);
        case protocol::Request::kControlCamera:
            return ControlCamera(request.control_camera());
        case protocol::Request::kStartRecording:
            return StartRecording(answer);
        case protocol::Request::kStopRecording:
            return StopRecording(answer);
        case protocol::Request::kSetDetection:
            return SetDetection(request.set_detection(), answer);
        case protocol::Request::kGetDetections:
            return GetDetections(request.get_detections().camera(), answer);
        default:
            ERROR_PRINT("Unknown request payload case %d",
                        static_cast<int>(request.payload_case()));
            return answer.Fail("unknown request");
    }
}

void RequestHandler::TakeSnapshot(const protocol::TakeSnapshotRequest &request,
                                  const Answer &answer) {
    try {
        if (!camera_) {
            ERROR_PRINT("No camera available for snapshot");
            answer.Fail("no snapshot");
            return;
        }
        auto quality = std::clamp(request.quality(), 0u, 100u);

        auto i420buff = camera_->GetI420Frame(stream_idx_);
        if (!i420buff) {
            ERROR_PRINT("No frame yet for a snapshot.");
            answer.Fail("no snapshot");
            return;
        }
        auto jpg_buffer = libjpeg_encoder::ConvertYuvToJpeg(i420buff->DataY(), i420buff->width(),
                                                            i420buff->height(), quality);
        answer.Send(std::move(jpg_buffer));
    } catch (const std::exception &e) {
        ERROR_PRINT("%s", e.what());
        answer.Fail("no snapshot");
    }
}

void RequestHandler::QueryFile(const protocol::QueryFileRequest &request, const Answer &answer) {
    if (record_paths_.empty()) {
        ERROR_PRINT("Recording path is not set, unable to query files.");
        answer.Fail("no recordings");
        return;
    }

    auto type = request.type();
    const bool is_timelapse = (request.mode() == protocol::VideoMode::TIMELAPSE);
    const std::string &parameter = request.parameter();

    DEBUG_PRINT("Received query request: mode=%s, type=%d, param=%s",
                (is_timelapse ? "TIMELAPSE" : "RECORDING"), type, parameter.c_str());

    auto folders = record_paths_;
    if (is_timelapse) {
        for (auto &folder : folders) {
            folder += "timelapse";
        }
    }
    std::vector<std::string> paths;
    if (type == protocol::QueryFileType::LATEST_FILE || parameter.empty()) {
        paths.push_back(media_files::FindLatestCompleteFile(folders, ".mp4"));
    } else if (type == protocol::QueryFileType::BEFORE_TIME) {
        paths.push_back(media_files::FindFilesFromDatetime(folders, parameter));
    } else if (type == protocol::QueryFileType::BEFORE_FILE) {
        // On-demand recordings are listed on their own.
        if (!media_files::FileInside(parameter, ondemand_paths_).empty()) {
            folders = ondemand_paths_;
        }
        if (!media_files::FileInside(parameter, folders).empty()) {
            paths = media_files::FindOlderFiles(folders, parameter, 8);
        }
    }
    ResponseQueryFile(answer, paths, request.mode());
}

// One answer per request, so every file goes in it.
void RequestHandler::ResponseQueryFile(const Answer &answer, const std::vector<std::string> &paths,
                                       protocol::VideoMode mode) {
    protocol::QueryFileResponse resp;
    resp.set_mode(mode);
    for (const auto &path : paths) {
        if (path.empty()) {
            continue;
        }
        auto *file = resp.add_files();
        file->set_filepath(path);
        file->set_duration_sec(media_files::GetVideoDuration(path));

        std::string base64_data = media_files::GetThumbnailBase64(path);
        if (!base64_data.empty()) {
            file->set_thumbnail("data:image/jpeg;base64," + base64_data);
        }
    }
    answer.Send(resp);
}

void RequestHandler::TransferFile(const protocol::TransferFileRequest &request,
                                  const Answer &answer) {
    auto folders = record_paths_;
    folders.insert(folders.end(), ondemand_paths_.begin(), ondemand_paths_.end());
    auto path = media_files::FileInside(request.filepath(), folders);
    std::ifstream file(path, std::ios::binary);
    if (path.empty() || !file.is_open()) {
        ERROR_PRINT("Refusing to send %s: not a file in the recording folders.",
                    request.filepath().c_str());
        answer.Fail("not found");
        return;
    }
    auto length = request.length() ? std::min(request.length(), kMaxFilePart) : kMaxFilePart;
    answer.SendFile(file, request.offset(), length, MimeType(path));
}

void RequestHandler::ControlCamera(const protocol::ControlCameraRequest &request) {
    int key = request.id();
    double value = request.value();
    DEBUG_PRINT("parse meta cmd message => %d, %f", key, value);

    try {
        if (!camera_) {
            throw std::runtime_error("No camera available.");
        }
        // Every control's type holds a number in this range.
        const bool fits = std::abs(value) <= std::numeric_limits<int32_t>::max();
        if (!fits || !camera_->SetControls(key, value)) {
            ERROR_PRINT("The camera has no control %d, or does not take %f for it.", key, value);
        }
    } catch (const std::exception &e) {
        ERROR_PRINT("%s", e.what());
    }
}

void RequestHandler::StartRecording(const Answer &answer) {
    // Its asker just left, so nothing would stop it.
    if (auto it = gone_.find(answer.asker());
        it != gone_.end() && std::chrono::steady_clock::now() - it->second <= kGoneGrace) {
        DEBUG_PRINT("Not starting the on-demand recording: the client that asked just left.");
        answer.Fail("gone");
        return;
    }
    auto recorder = ondemand_recorder_.lock();
    if (!recorder) {
        ERROR_PRINT("On-demand recorder is not set.");
        answer.Fail("no recorder");
        return;
    }
    if (!recorder->Start()) {
        ERROR_PRINT("Could not start the on-demand recording: no video yet, or no file.");
        answer.Fail("not recording");
        return;
    }
    recording_asker_ = answer.asker();
    DEBUG_PRINT("On-demand recording started.");

    protocol::Response resp;
    auto *recording = resp.mutable_recording();
    recording->set_is_recording(true);
    recording->set_filepath(recorder->current_filepath());
    answer.Send(resp);
}

void RequestHandler::StopRecording(const Answer &answer) {
    auto recorder = ondemand_recorder_.lock();
    if (!recorder) {
        ERROR_PRINT("On-demand recorder is not set.");
        answer.Fail("no recorder");
        return;
    }
    const std::string filepath = recorder->current_filepath();
    recorder->Stop();
    DEBUG_PRINT("On-demand recording stopped.");

    protocol::Response resp;
    auto *recording = resp.mutable_recording();
    recording->set_is_recording(false);
    recording->set_filepath(filepath);
    answer.Send(resp);
}

void RequestHandler::SetDetection(const protocol::SetDetectionRequest &request,
                                  const Answer &answer) {
    for (const auto &[camera, detection] : detections_) {
        if (!request.camera().empty() && request.camera() != camera) {
            continue;
        }
        if (request.has_running()) {
            detection->SetRunning(request.running());
        }
        if (request.has_overlay()) {
            detection->SetOverlay(request.overlay());
        }
        INFO_PRINT("Object detection on %s: %s, boxes %s",
                   camera.empty() ? "the camera" : camera.c_str(),
                   detection->running() ? "on" : "off", detection->overlay() ? "on" : "off");
    }
    GetDetections(request.camera(), answer);
}

// Empty = all cameras.
void RequestHandler::GetDetections(const std::string &camera, const Answer &answer) {
    protocol::DetectionsResponse response;
    for (const auto &[alias, detection] : detections_) {
        if (camera.empty() || camera == alias) {
            auto *found = response.add_cameras();
            found->set_camera(alias);
            FillDetections(*detection, *found);
        }
    }
    if (response.cameras().empty()) {
        answer.Fail("no detection");
        return;
    }
    answer.Send(response);
}
