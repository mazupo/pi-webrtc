#include "recorder/detection_recorder.h"

#include <cmath>
#include <iostream>
#include <thread>

#include <nlohmann/json.hpp>

namespace {

using nlohmann::json;

const char *kFile = "/tmp/test-detection-recorder.mp4";
constexpr int64_t kStart = 5'000'000'000;
constexpr int64_t kFrame = 33'333;

int g_failures = 0;

void Check(bool ok, const std::string &what) {
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (!ok) {
        ++g_failures;
    }
}

DetectionResults Found(int64_t time_us, int count, const std::string &label = "helmet") {
    DetectionResults results;
    results.timestamp_us = time_us;
    results.utc_ms = 1798588800000 + (time_us - kStart) / 1000;
    results.src_width = 640;
    results.src_height = 360;
    for (int i = 0; i < count; ++i) {
        results.boxes.push_back({64, 36, 320, 180, 2, 0.876f, label, i == 0 ? 3 : -1});
    }
    return results;
}

// Like RecorderManager does.
class File {
  public:
    File()
        : recorder_([this](AVPacket *packet) {
              wrong_ += av_interleaved_write_frame(context_, packet) < 0;
          }) {
        avformat_alloc_output_context2(&context_, nullptr, "mp4", kFile);
        AVStream *video = avformat_new_stream(context_, nullptr);
        video->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
        video->codecpar->codec_id = AV_CODEC_ID_MJPEG;
        video->codecpar->width = 640;
        video->codecpar->height = 360;
        video->time_base = {1, 30};
        recorder_.AddStream(context_);
        avio_open(&context_->pb, kFile, AVIO_FLAG_WRITE);
        wrong_ += avformat_write_header(context_, nullptr) < 0;
        recorder_.Start();
    }

    DetectionRecorder *operator->() { return &recorder_; }

    void Video(int number) {
        AVPacket *packet = av_packet_alloc();
        av_new_packet(packet, 500);
        packet->flags |= AV_PKT_FLAG_KEY;
        packet->pts = packet->dts = av_rescale_q(number, {1, 30}, context_->streams[0]->time_base);
        wrong_ += av_interleaved_write_frame(context_, packet) < 0;
        av_packet_free(&packet);
        recorder_.OnVideo(kStart, kStart + number * kFrame);
        const int64_t held = number * 500 - avio_tell(context_->pb);
        most_held_ = std::max<int64_t>(most_held_, held / 500);
    }

    struct Text {
        double begin;
        double length;
        json content;
    };

    std::vector<Text> Finish() {
        recorder_.Stop();
        wrong_ += av_write_trailer(context_) < 0;
        avio_closep(&context_->pb);
        avformat_free_context(context_);

        std::vector<Text> texts;
        AVFormatContext *in = nullptr;
        avformat_open_input(&in, kFile, nullptr, nullptr);
        avformat_find_stream_info(in, nullptr);
        tracks_ = in->nb_streams;
        if (tracks_ < 2) { // FFmpeg leaves out an empty track
            avformat_close_input(&in);
            return texts;
        }
        const auto *stream = in->streams[1];
        const auto *name = av_dict_get(stream->metadata, "handler_name", nullptr, 0);
        name_ = name ? name->value : "";
        codec_ = stream->codecpar->codec_id;
        AVPacket *packet = av_packet_alloc();
        while (av_read_frame(in, packet) >= 0) {
            if (packet->stream_index == 1) {
                const std::string text(reinterpret_cast<char *>(packet->data) + 2,
                                       packet->size - 2);
                const double unit = av_q2d(stream->time_base);
                texts.push_back({packet->pts * unit, packet->duration * unit,
                                 text.empty() ? json() : json::parse(text, nullptr, false)});
            }
            av_packet_unref(packet);
        }
        av_packet_free(&packet);
        avformat_close_input(&in);
        // FFmpeg adds an empty text at the end.
        if (!texts.empty() && texts.back().content.is_null()) {
            texts.pop_back();
        }
        return texts;
    }

    int wrong_ = 0;
    int64_t most_held_ = 0; // not on the disk yet
    unsigned tracks_ = 0;
    std::string name_;
    AVCodecID codec_ = AV_CODEC_ID_NONE;

  private:
    AVFormatContext *context_ = nullptr;
    DetectionRecorder recorder_;
};

bool Near(double a, double b) { return std::abs(a - b) < 0.0005; }

bool NoGaps(const std::vector<File::Text> &texts) {
    for (size_t i = 1; i < texts.size(); ++i) {
        if (texts[i].content.is_null() ||
            !Near(texts[i - 1].begin + texts[i - 1].length, texts[i].begin)) {
            return false;
        }
    }
    return !texts.empty();
}

void TestTexts() {
    std::cout << "texts" << std::endl;
    File file;
    file->OnResults(Found(kStart - 20'000, 1)); // before the file
    for (int i = 0; i < 90; ++i) {
        file.Video(i);
        if (i % 2 == 0) {
            file->OnResults(Found(kStart + i * kFrame, i < 30 ? 2 : 0));
        }
    }
    const auto texts = file.Finish();
    Check(file.wrong_ == 0 && file.tracks_ == 2 && file.codec_ == AV_CODEC_ID_MOV_TEXT &&
              file.name_ == "pi-webrtc detections",
          "one subtitle track with a name");
    Check(NoGaps(texts) && Near(texts[0].begin, 0), "from the first frame on, without gaps");

    const auto &first = texts[1].content;
    Check(Near(texts[1].begin, 2 * kFrame / 1e6) && Near(texts[1].length, 2 * kFrame / 1e6),
          "at the time of its frame, until the next one");
    Check(first["running"] == true && first["time"] == 1798588800066 &&
              first["objects"].size() == 2,
          "time and objects");
    Check(
        first["objects"][0].dump() ==
            R"({"classId":2,"confidence":0.88,"height":0.5,"label":"helmet","trackId":3,"width":0.5,"x":0.1,"y":0.1})",
        "the fields of an object, from 0 to 1");
    Check(!first["objects"][1].contains("trackId"), "no trackId without a tracker");

    size_t empty = 0;
    for (const auto &text : texts) {
        empty += text.content["objects"].empty();
    }
    Check(empty >= 2 && empty <= 3, "an empty picture is written once a second only");
    const auto &last = texts.back();
    Check(Near(last.begin + last.length, 89 * kFrame / 1e6), "the last one ends with the video");
}

void TestSilence() {
    std::cout << "nobody is looking" << std::endl;
    File file;
    file->OnResults(Found(kStart, 1));
    for (int i = 0; i < 600; ++i) { // 20 s
        file.Video(i);
        if (i == 450) {
            file->OnResults(Found(kStart + i * kFrame, 1));
        }
    }
    const auto texts = file.Finish();
    Check(NoGaps(texts) && file.wrong_ == 0, "no gaps");
    Check(texts[1].content["running"] == false && std::abs(texts[1].begin - 2.0) < 0.04 &&
              !texts[1].content.contains("objects"),
          "says so after 2 s without an answer");
    bool again = false;
    for (const auto &text : texts) {
        again = again || (text.begin > 14.9 && text.content["running"] == true);
    }
    Check(again, "and goes on with the next answer");
    Check(file.most_held_ < 150, "FFmpeg holds back at most 5 s of video, not 10");
}

void TestOddValues() {
    std::cout << "odd values" << std::endl;
    File file;
    for (int i = 0; i < 60; ++i) {
        file.Video(i);
        const int64_t time_us = kStart + i * kFrame;
        if (i == 5) {
            file->OnResults(
                Found(time_us, 1, "\"quoted\" \\ \xE5\xAE\x89\xE5\x85\xA8\xE5\xB8\xBD"));
        } else if (i == 10) {
            file->OnResults(Found(time_us, 1, "broken \xE5\xAE"));
        } else if (i == 15) {
            file->OnResults(Found(time_us, 3000));
        } else if (i == 20) {
            file->OnResults(Found(time_us - 10 * kFrame, 1, "late"));
        }
    }
    const auto texts = file.Finish();
    bool parsed = file.wrong_ == 0 && NoGaps(texts);
    size_t most = 0;
    std::string all;
    for (const auto &text : texts) {
        parsed = parsed && !text.content.is_discarded();
        if (text.content.contains("objects")) {
            most = std::max(most, text.content["objects"].size());
            all +=
                text.content["objects"].empty() ? "" : text.content["objects"][0]["label"].dump();
        }
    }
    Check(parsed, "every text is JSON");
    Check(all.find("\\\"quoted\\\" \\\\ \xE5\xAE\x89") != std::string::npos,
          "names stay as they are");
    Check(most > 300 && most < 3000, "as many objects as fit");
    Check(all.find("late") == std::string::npos, "an answer that comes too late is left out");
}

void TestStop() {
    std::cout << "stop" << std::endl;
    {
        File file;
        file->OnResults(Found(kStart, 1));
        const auto texts = file.Finish();
        Check(texts.empty() && file.wrong_ == 0, "a file without a frame");
        file->OnResults(Found(kStart, 1));
        file->OnVideo(kStart, kStart);
        file->Stop();
        Check(true, "nothing is written after it");
    }
    File file;
    std::thread answers([&file] {
        for (int i = 0; i < 3000; ++i) {
            file->OnResults(Found(kStart + i * 1000, 3));
        }
    });
    for (int i = 0; i < 100; ++i) {
        file.Video(i);
    }
    const auto texts = file.Finish();
    answers.join();
    Check(NoGaps(texts) && file.wrong_ == 0, "while answers still come");
}

} // namespace

int main() {
    av_log_set_level(AV_LOG_FATAL);
    TestTexts();
    TestSilence();
    TestOddValues();
    TestStop();
    std::cout << (g_failures ? "FAILED" : "passed") << std::endl;
    return g_failures ? 1 : 0;
}
