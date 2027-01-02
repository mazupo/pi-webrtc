#ifndef RECORDER_MANAGER_H_
#define RECORDER_MANAGER_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

extern "C" {
#include <libavformat/avformat.h>
}

#include "capturer/audio_capturer.h"
#include "capturer/video_capturer.h"
#include "recorder/audio_recorder.h"
#include "recorder/detection_recorder.h"
#include "recorder/recorder_config.h"
#include "recorder/video_recorder.h"
#include "tracker/object_detection.h"

class RecorderManager {
  public:
    // Null if the folder cannot be created. `detection` may be null.
    static std::unique_ptr<RecorderManager> Create(std::shared_ptr<VideoCapturer> video_src,
                                                   std::shared_ptr<AudioCapturer> audio_src,
                                                   std::shared_ptr<ObjectDetection> detection,
                                                   RecorderConfig config, bool auto_start = true);
    RecorderManager(RecorderConfig config);
    ~RecorderManager();
    void WriteIntoFile(AVPacket *pkt);
    // False before the first frame, or if the file cannot be opened.
    bool Start();
    void Stop();
    // Also while the camera is lost.
    bool is_recording() const;
    std::string current_filepath() const;

  protected:
    std::mutex ctx_mux;
    RecorderConfig config;
    std::string record_path;
    AVFormatContext *fmt_ctx;
    std::atomic<bool> is_recording_;
    std::unique_ptr<DetectionRecorder> detection_recorder;
    std::unique_ptr<VideoRecorder> video_recorder;
    std::unique_ptr<AudioRecorder> audio_recorder;

    void CreateVideoRecorder();
    void OpenFile();
    void CloseCurrentFile();
    void CreateAudioRecorder(std::shared_ptr<AudioCapturer> audio_src);
    void SubscribeVideoSource();
    void SubscribeAudioSource(std::shared_ptr<AudioCapturer> audio_src);

  private:
    bool auto_start_;
    std::atomic<bool> header_written_;
    std::shared_ptr<VideoCapturer> video_src_;
    std::atomic<bool> has_video_;
    std::atomic<std::chrono::steady_clock::time_point> last_frame_at_{};

    // Serializes Start(), Stop() and the rotation thread's file switch.
    mutable std::mutex file_mtx_;
    int file_number_ = 0;
    int64_t base_start_us_ = 0;
    std::string current_filepath_;
    // Frame time at which the rotation thread opens the next file.
    std::atomic<int64_t> next_file_due_us_;

    std::mutex rotation_mtx_;
    std::condition_variable rotation_cv_;
    bool rotation_abort_ = false;
    std::optional<int64_t> due_frame_us_; // a frame that reached next_file_due_us_
    std::thread rotation_thread_;

    Subscription detection_subscription_;
    Subscription audio_subscription_;
    Subscription video_subscription_;

    void StartRotationThread();
    void RequestNextFile(int64_t frame_us);
    void OpenNextFile(int64_t frame_us);
    void CloseStalledFile();
    void MakePreviewImage(std::string path);
    std::string ReplaceExtension(const std::string &url, const std::string &new_extension);
};

#endif // RECORDER_MANAGER_H_
