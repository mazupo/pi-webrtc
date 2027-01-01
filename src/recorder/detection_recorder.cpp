#include "recorder/detection_recorder.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include <nlohmann/json.hpp>

#include "common/utc_time.h"

namespace {

constexpr AVRational kMicroseconds = {1, 1000000};
constexpr AVRational kTimeBase = {1, 90000};
// Repeat the text, or FFmpeg holds the video in memory.
constexpr int64_t kRepeatUs = 1'000'000;
// No answer for this long: not running.
constexpr int64_t kSilenceUs = 2'000'000;
// The format allows 65535 bytes.
constexpr size_t kMaxObjectsSize = 65000;
constexpr size_t kMaxNewTexts = 1000;

// 3GPP timed text: plain white.
constexpr uint8_t kSampleDescription[] = {
    0, 0,    0,    0,                                // display flags
    1, 0xff,                                         // centered, at the bottom
    0, 0,    0,    0,                                // no background
    0, 0,    0,    0,    0,    0,    0,   0,         // text box
    0, 0,    0,    0,    0,    1,                    // font 1 for all characters
    0, 18,   0xff, 0xff, 0xff, 0xff,                 // plain, size 18, white
    0, 0,    0,    18,   'f',  't',  'a', 'b', 0, 1, // one font
    0, 1,    5,    'S',  'e',  'r',  'i', 'f',
};

double Round(double value, double digits) { return std::round(value * digits) / digits; }

// Same names as in the SDK.
std::string Json(const DetectionResults &results) {
    std::string objects;
    for (const auto &box : results.boxes) {
        nlohmann::ordered_json object = {
            {"classId", box.class_id},
            {"label", box.label},
            {"confidence", Round(box.confidence, 100)},
            {"x", Round(box.x / results.src_width, 10000)},
            {"y", Round(box.y / results.src_height, 10000)},
            {"width", Round(box.w / results.src_width, 10000)},
            {"height", Round(box.h / results.src_height, 10000)},
        };
        if (box.track_id >= 0) {
            object["trackId"] = box.track_id;
        }
        // Labels may not be valid UTF-8.
        const std::string text =
            object.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
        if (objects.size() + text.size() > kMaxObjectsSize) {
            break;
        }
        objects += (objects.empty() ? "" : ",") + text;
    }
    return "{\"time\":" + std::to_string(results.utc_ms) + ",\"running\":true,\"objects\":[" +
           objects + "]}";
}

} // namespace

DetectionRecorder::DetectionRecorder(std::function<void(AVPacket *)> write)
    : write_(std::move(write)) {}

void DetectionRecorder::AddStream(AVFormatContext *file) {
    stream_index_ = -1;
    AVStream *stream = avformat_new_stream(file, nullptr);
    if (!stream) {
        return;
    }
    auto *params = stream->codecpar;
    params->codec_type = AVMEDIA_TYPE_SUBTITLE;
    params->codec_id = AV_CODEC_ID_MOV_TEXT;
    params->extradata = static_cast<uint8_t *>(
        av_mallocz(sizeof(kSampleDescription) + AV_INPUT_BUFFER_PADDING_SIZE));
    if (params->extradata) {
        std::memcpy(params->extradata, kSampleDescription, sizeof(kSampleDescription));
        params->extradata_size = sizeof(kSampleDescription);
    }
    stream->time_base = kTimeBase;
    stream_index_ = stream->index;
    av_dict_set(&stream->metadata, "handler_name", "pi-webrtc detections", 0);
}

void DetectionRecorder::Start() {
    std::lock_guard<std::mutex> lock(write_mutex_);
    {
        // From the last file.
        std::lock_guard<std::mutex> new_texts_lock(new_texts_mutex_);
        new_texts_.clear();
    }
    current_.reset();
    start_us_.reset();
    recording_ = stream_index_ >= 0;
}

void DetectionRecorder::Stop() {
    std::lock_guard<std::mutex> lock(write_mutex_);
    if (!recording_.exchange(false)) {
        return;
    }
    PutNewTexts();
    WriteCurrent(video_us_);
}

void DetectionRecorder::OnResults(const DetectionResults &results) {
    if (!recording_) {
        return;
    }
    Text text{results.timestamp_us, results.boxes.empty() ? Content::Nothing : Content::Objects,
              Json(results)};
    std::lock_guard<std::mutex> lock(new_texts_mutex_);
    if (new_texts_.size() < kMaxNewTexts) {
        new_texts_.push_back(std::move(text));
    }
}

void DetectionRecorder::OnVideo(int64_t start_us, int64_t frame_us) {
    std::lock_guard<std::mutex> lock(write_mutex_);
    if (!recording_) {
        return;
    }
    start_us_ = start_us;
    video_us_ = frame_us;
    PutNewTexts();
    if (frame_us - (current_ ? current_->time_us : start_us) >= kSilenceUs) {
        Put({frame_us, Content::NotLooking,
             "{\"time\":" + std::to_string(UtcMs()) + ",\"running\":false}"});
    }
}

void DetectionRecorder::PutNewTexts() {
    std::vector<Text> texts;
    {
        std::lock_guard<std::mutex> lock(new_texts_mutex_);
        texts.swap(new_texts_);
    }
    for (auto &text : texts) {
        Put(std::move(text));
    }
}

void DetectionRecorder::Put(Text next) {
    if (current_) {
        const int64_t age_us = next.time_us - current_->time_us;
        const bool repeats = next.content == current_->content && next.content != Content::Objects;
        if (age_us <= 0 || (repeats && age_us < kRepeatUs)) {
            return;
        }
        WriteCurrent(next.time_us);
    }
    current_ = std::move(next);
}

void DetectionRecorder::WriteCurrent(int64_t end_us) {
    if (!current_ || !start_us_) {
        return;
    }
    const auto to_file = [this](int64_t time_us) {
        return av_rescale_q(time_us - *start_us_, kMicroseconds, kTimeBase);
    };
    // It may be from before the first frame.
    const int64_t begin = to_file(std::max(current_->time_us, *start_us_));
    const int64_t end = to_file(end_us);
    const std::string &json = current_->json;
    AVPacket *packet = av_packet_alloc();
    if (end > begin && packet && av_new_packet(packet, static_cast<int>(json.size()) + 2) == 0) {
        packet->data[0] = json.size() >> 8;
        packet->data[1] = json.size() & 0xff;
        std::memcpy(packet->data + 2, json.data(), json.size());
        packet->stream_index = stream_index_;
        packet->pts = packet->dts = begin;
        packet->duration = end - begin;
        packet->flags |= AV_PKT_FLAG_KEY;
        write_(packet);
    }
    av_packet_free(&packet);
}
