#ifndef DETECTION_RECORDER_H_
#define DETECTION_RECORDER_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
}

#include "detector/detection_result.h"

// Writes detections as JSON into a subtitle track.
class DetectionRecorder {
  public:
    explicit DetectionRecorder(std::function<void(AVPacket *)> write);

    // Only while stopped.
    void AddStream(AVFormatContext *file);
    void Start();
    void Stop();

    // Does not wait for the disk.
    void OnResults(const DetectionResults &results);
    // Call it for each video packet.
    void OnVideo(int64_t start_us, int64_t frame_us);

  private:
    enum class Content {
        NotLooking,
        Nothing,
        Objects,
    };
    struct Text {
        int64_t time_us;
        Content content;
        std::string json;
    };

    const std::function<void(AVPacket *)> write_;
    int stream_index_ = -1; // owned by the file
    std::atomic<bool> recording_ = false;

    std::mutex new_texts_mutex_;
    std::vector<Text> new_texts_;

    std::mutex write_mutex_;      // guards the rest
    std::optional<Text> current_; // not ended yet
    std::optional<int64_t> start_us_;
    int64_t video_us_ = 0;

    void PutNewTexts();
    void Put(Text next);
    void WriteCurrent(int64_t end_us);
};

#endif // DETECTION_RECORDER_H_
