#include "recorder/recorder_manager.h"

#include <chrono>
#include <condition_variable>
#include <csignal>
#include <filesystem>
#include <limits>
#include <mutex>
#include <optional>
#include <sys/statvfs.h>
#include <thread>
#include <utility>

extern "C" {
#include <libavutil/opt.h>
}

#include "codecs/jpeg/libjpeg_encoder.h"
#include "common/frame_buffer.h"
#include "common/logging.h"
#include "recorder/media_files.h"

namespace fs = std::filesystem;

namespace {

// next_file_due_us_ of a recorder that is waiting for Start().
constexpr int64_t kNoFileDue = std::numeric_limits<int64_t>::max();

constexpr unsigned long MIN_FREE_BYTE = 400 * 1024 * 1024;
// A file written this recently may still be open.
constexpr auto kStillWritten = std::chrono::seconds(10);

int64_t ToMicroseconds(const timeval &tv) { return (int64_t)tv.tv_sec * 1000000LL + tv.tv_usec; }

bool CheckDriveSpace(const std::string &file_path, unsigned long min_free_byte) {
    struct statvfs stat;
    if (statvfs(file_path.c_str(), &stat) != 0) {
        return false;
    }
    return (stat.f_bsize * stat.f_bavail) >= min_free_byte;
}

// Deletes the oldest recording, or a folder without one.
void RotateFiles(const std::vector<std::string> &folders) {
    for (const fs::path path : media_files::FindOldest(folders)) {
        if (fs::is_directory(path)) {
            fs::remove_all(path);
            INFO_PRINT("Deleted empty folder: %s", path.c_str());
            continue;
        }
        if (fs::file_time_type::clock::now() - fs::last_write_time(path) < kStillWritten) {
            continue;
        }
        fs::remove(path);
        INFO_PRINT("Deleted file: %s", path.c_str());
        // Only if they are empty now.
        std::error_code ec;
        fs::remove(path.parent_path(), ec);
        fs::remove(path.parent_path().parent_path(), ec);
    }
}

// True if the disk was full. Deletes one old recording then.
bool MakeSpace(const RecorderConfig &config) {
    static std::mutex mutex; // the recorders share the folders
    std::lock_guard<std::mutex> lock(mutex);
    if (CheckDriveSpace(config.path, MIN_FREE_BYTE)) {
        return false;
    }
    try {
        RotateFiles(config.rotated_paths);
    } catch (const fs::filesystem_error &e) {
        ERROR_PRINT("Error while deleting: %s", e.what());
    }
    return true;
}

} // namespace

// How often to look at the disk, and at a camera without frames.
constexpr auto kCheckInterval = std::chrono::seconds(5);
const char *CONTAINER_FORMAT = "mp4";
const char *PREVIEW_IMAGE_EXTENSION = ".jpg";

std::unique_ptr<RecorderManager> RecorderManager::Create(std::shared_ptr<VideoCapturer> video_src,
                                                         std::shared_ptr<AudioCapturer> audio_src,
                                                         std::shared_ptr<ObjectDetection> detection,
                                                         RecorderConfig config, bool auto_start) {
    if (!media_files::CreateFolder(config.path)) {
        return nullptr;
    }

    auto instance = std::make_unique<RecorderManager>(config);
    instance->auto_start_ = auto_start;
    // An auto-start recorder opens its first file at the first frame.
    instance->next_file_due_us_ = auto_start ? 0 : kNoFileDue;

    if (detection && config.type != RecordType::Snapshot) {
        instance->detection_recorder =
            std::make_unique<DetectionRecorder>([manager = instance.get()](AVPacket *pkt) {
                manager->WriteIntoFile(pkt);
            });
        instance->detection_subscription_ = detection->Subscribe(
            [recorder = instance->detection_recorder.get()](const DetectionResults &results) {
                recorder->OnResults(results);
            });
    }
    if (video_src) {
        instance->video_src_ = video_src;
        instance->SubscribeVideoSource();
    }
    if (audio_src) {
        instance->CreateAudioRecorder(audio_src);
        instance->SubscribeAudioSource(audio_src);
    }

    instance->StartRotationThread();
    DEBUG_PRINT("%s recorder is ready in %s", auto_start ? "Background" : "On-demand",
                config.path.c_str());

    return instance;
}

void RecorderManager::StartRotationThread() {
    rotation_thread_ = std::thread([this]() {
        while (true) {
            // Delete one file per pass, so a due file never waits behind a long cleanup.
            const bool low_space = MakeSpace(config);

            std::optional<int64_t> frame_us;
            {
                std::unique_lock<std::mutex> lock(rotation_mtx_);
                auto timeout = low_space ? std::chrono::milliseconds(100)
                                         : std::chrono::milliseconds(kCheckInterval);
                rotation_cv_.wait_for(lock, timeout, [this]() {
                    return rotation_abort_ || due_frame_us_.has_value();
                });
                if (rotation_abort_) {
                    break;
                }
                frame_us = std::exchange(due_frame_us_, std::nullopt);
            }
            if (frame_us) {
                OpenNextFile(*frame_us);
            } else {
                CloseStalledFile();
            }
        }
    });
}

void RecorderManager::RequestNextFile(int64_t frame_us) {
    {
        std::lock_guard<std::mutex> lock(rotation_mtx_);
        due_frame_us_ = frame_us;
    }
    rotation_cv_.notify_one();
}

void RecorderManager::OpenNextFile(int64_t frame_us) {
    std::lock_guard<std::mutex> lock(file_mtx_);

    // The frame was reported before the last switch, or after Stop().
    if (frame_us < next_file_due_us_) {
        return;
    }

    // Start() has already opened the first file of an on-demand recording.
    if (file_number_ > 0 || !is_recording_) {
        CloseCurrentFile();
        OpenFile();
    }
    const int64_t duration_us = config.file_duration * 1000000LL;
    // The files that a gap skipped are not made up for.
    if (file_number_ == 0 || frame_us >= next_file_due_us_ + duration_us) {
        base_start_us_ = frame_us;
        file_number_ = 0;
    }
    ++file_number_;
    next_file_due_us_ = base_start_us_ + file_number_ * duration_us;
}

// Finishes the file of a lost camera. The next frame opens a new one.
void RecorderManager::CloseStalledFile() {
    std::lock_guard<std::mutex> lock(file_mtx_);
    if (!is_recording_ ||
        std::chrono::steady_clock::now() - last_frame_at_.load() < kCheckInterval) {
        return;
    }
    CloseCurrentFile();
    file_number_ = 0;
    next_file_due_us_ = 0;
}

// After the first frame, when the size and rate are known.
void RecorderManager::CreateVideoRecorder() {
    video_recorder = VideoRecorder::Create(video_src_->width(config.stream_idx),
                                           video_src_->height(config.stream_idx), video_src_->fps(),
                                           config.hw_accel);
    video_recorder->OnPacketed([this](AVPacket *pkt) {
        const int64_t elapsed_us =
            av_rescale_q(pkt->pts, video_recorder->time_base(), {1, 1000000});
        this->WriteIntoFile(pkt);
        if (detection_recorder) {
            const int64_t start_us = ToMicroseconds(video_recorder->start_time());
            detection_recorder->OnVideo(start_us, start_us + elapsed_us);
        }
    });
}

void RecorderManager::CreateAudioRecorder(std::shared_ptr<AudioCapturer> audio_src) {
    audio_recorder = ([this, &audio_src]() -> std::unique_ptr<AudioRecorder> {
        if (config.type == RecordType::Snapshot) {
            return nullptr;
        } else {
            return AudioRecorder::Create(audio_src->sample_rate());
        }
    })();
}

RecorderManager::RecorderManager(RecorderConfig config)
    : config(config),
      fmt_ctx(nullptr),
      auto_start_(true),
      header_written_(false),
      has_video_(false),
      is_recording_(false),
      record_path(config.path),
      next_file_due_us_(0) {}

void RecorderManager::SubscribeVideoSource() {
    video_subscription_ = video_src_->Subscribe(
        [this](FrameBufferRef buffer) {
            has_video_ = true;
            last_frame_at_ = std::chrono::steady_clock::now();
            // Files are opened and closed by the rotation thread, never by this one.
            int64_t frame_us = ToMicroseconds(buffer->timestamp());
            if (frame_us >= next_file_due_us_) {
                RequestNextFile(frame_us);
            }

            if (is_recording_ && video_recorder) {
                video_recorder->OnBuffer(buffer);
            }
        },
        config.stream_idx);
}

void RecorderManager::SubscribeAudioSource(std::shared_ptr<AudioCapturer> audio_src) {
    if (!audio_recorder) {
        return;
    }

    audio_subscription_ = audio_src->Subscribe([this](AudioBuffer buffer) {
        if (is_recording_) {
            audio_recorder->OnBuffer(buffer);
        }
    });

    audio_recorder->OnPacketed([this](AVPacket *pkt) {
        this->WriteIntoFile(pkt);
    });
}

void RecorderManager::WriteIntoFile(AVPacket *pkt) {
    std::lock_guard<std::mutex> lock(ctx_mux);

    if (!fmt_ctx || !is_recording_)
        return;

    if (!header_written_) {
        AVCodecParameters *codecpar = fmt_ctx->streams[pkt->stream_index]->codecpar;

        // A file with video starts at a video keyframe, which also carries the AV1 extradata.
        bool is_video = codecpar->codec_type == AVMEDIA_TYPE_VIDEO;
        if (!(pkt->flags & AV_PKT_FLAG_KEY) || (video_recorder && !is_video)) {
            return;
        }

        if (codecpar->codec_id == AV_CODEC_ID_AV1) {
            av_free(codecpar->extradata);
            codecpar->extradata = (uint8_t *)av_malloc(pkt->size + AV_INPUT_BUFFER_PADDING_SIZE);
            memcpy(codecpar->extradata, pkt->data, pkt->size);
            memset(codecpar->extradata + pkt->size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
            codecpar->extradata_size = pkt->size;
        }

        if (avformat_write_header(fmt_ctx, nullptr) < 0) {
            ERROR_PRINT("Error writing header, close context to avoid corrupt muxer state");
            avio_closep(&fmt_ctx->pb);
            avformat_free_context(fmt_ctx);
            fmt_ctx = nullptr;
            return;
        }
        header_written_ = true;
    }

    int ret;
    if (fmt_ctx->nb_streams > pkt->stream_index &&
        (ret = av_interleaved_write_frame(fmt_ctx, pkt)) < 0) {
        char err_buf[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(ret, err_buf, sizeof(err_buf));
        fprintf(stderr, "Error occurred: %s\n", err_buf);
    }
}

bool RecorderManager::Start() {
    std::lock_guard<std::mutex> lock(file_mtx_);
    if (video_src_ && !has_video_) {
        return false;
    }
    OpenFile();
    if (is_recording_) {
        // The first frame anchors the file timeline.
        file_number_ = 0;
        next_file_due_us_ = 0;
    }
    return is_recording_;
}

void RecorderManager::OpenFile() {
    current_filepath_ = media_files::NewFilePath(record_path, CONTAINER_FORMAT);
    media_files::CreateFolder(fs::path(current_filepath_).parent_path());

    if (config.type != RecordType::Snapshot) {
        if (video_src_ && !video_recorder) {
            CreateVideoRecorder();
        }
        std::lock_guard<std::mutex> lock(ctx_mux);
        if (avformat_alloc_output_context2(&fmt_ctx, nullptr, CONTAINER_FORMAT,
                                           current_filepath_.c_str()) < 0) {
            ERROR_PRINT("Could not alloc output context");
            fmt_ctx = nullptr;
            usleep(1000);
            return;
        }

        if (av_opt_find(fmt_ctx->priv_data, "hybrid_fragmented", "movflags", 0, 0)) {
            av_opt_set(fmt_ctx->priv_data, "movflags", "+hybrid_fragmented", 0);
            // Writes each fragment out whole, so a crash leaves no half fragment.
            fmt_ctx->flush_packets = 1;
        }

        if (!(fmt_ctx->oformat->flags & AVFMT_NOFILE) &&
            avio_open(&fmt_ctx->pb, current_filepath_.c_str(), AVIO_FLAG_WRITE) < 0) {
            ERROR_PRINT("Could not open %s", current_filepath_.c_str());
            avformat_free_context(fmt_ctx);
            fmt_ctx = nullptr;
            usleep(1000);
            return;
        }

        if (video_recorder) {
            video_recorder->AddStream(fmt_ctx);
        }
        if (audio_recorder) {
            audio_recorder->AddStream(fmt_ctx);
        }
        if (detection_recorder) {
            detection_recorder->AddStream(fmt_ctx);
        }

        header_written_ = false;

        av_dump_format(fmt_ctx, 0, current_filepath_.c_str(), 1);
    }

    if (video_recorder) {
        video_recorder->Start();
    }
    if (audio_recorder) {
        audio_recorder->Start();
    }
    if (detection_recorder) {
        detection_recorder->Start();
    }

    if (config.type != RecordType::Video) {
        auto image_path = ReplaceExtension(current_filepath_, PREVIEW_IMAGE_EXTENSION);
        MakePreviewImage(image_path);
    }

    is_recording_ = true;
}

void RecorderManager::CloseCurrentFile() {
    // First, as it still writes.
    if (detection_recorder) {
        detection_recorder->Stop();
    }
    is_recording_ = false;

    if (video_recorder) {
        video_recorder->Stop();
    }
    if (audio_recorder) {
        audio_recorder->Stop();
    }

    {
        std::lock_guard<std::mutex> lock(ctx_mux);
        if (fmt_ctx) {
            // av_write_trailer walks muxer state that only avformat_write_header allocates.
            if (header_written_) {
                av_write_trailer(fmt_ctx);
            } else {
                ERROR_PRINT("Closing a container with no header written; the file is empty.");
            }

            if (!(fmt_ctx->oformat->flags & AVFMT_NOFILE)) {
                avio_closep(&fmt_ctx->pb);
            }
            avformat_free_context(fmt_ctx);
            fmt_ctx = nullptr;
        }
        header_written_ = false;
    }
}

void RecorderManager::Stop() {
    std::lock_guard<std::mutex> lock(file_mtx_);
    CloseCurrentFile();
    current_filepath_.clear();

    file_number_ = 0;
    next_file_due_us_ = auto_start_ ? 0 : kNoFileDue;
}

RecorderManager::~RecorderManager() {
    printf("~RecorderManager\n");
    detection_subscription_.reset();
    video_subscription_.reset();
    audio_subscription_.reset();
    // Join the rotation thread first, so it cannot open a file after Stop().
    {
        std::lock_guard<std::mutex> lock(rotation_mtx_);
        rotation_abort_ = true;
    }
    rotation_cv_.notify_one();
    if (rotation_thread_.joinable()) {
        rotation_thread_.join();
    }
    Stop();
}

std::string RecorderManager::current_filepath() const {
    std::lock_guard<std::mutex> lock(file_mtx_);
    return current_filepath_;
}

bool RecorderManager::is_recording() const { return next_file_due_us_ != kNoFileDue; }

void RecorderManager::MakePreviewImage(std::string path) {
    // Weak, so the camera can stop meanwhile.
    std::weak_ptr<VideoCapturer> weak_src = video_src_;
    auto record_stream_idx = config.stream_idx;
    auto jpeg_quality = config.jpeg_quality;
    std::thread([weak_src, path, record_stream_idx, jpeg_quality]() {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        auto video_src = weak_src.lock();
        if (!video_src) {
            return;
        }
        auto i420buff = video_src->GetI420Frame(record_stream_idx);
        if (!i420buff) {
            return;
        }
        libjpeg_encoder::CreateJpegImage(i420buff->DataY(), i420buff->width(), i420buff->height(),
                                         path, jpeg_quality);
    }).detach();
}

std::string RecorderManager::ReplaceExtension(const std::string &url,
                                              const std::string &new_extension) {
    size_t last_dot_pos = url.find_last_of('.');
    if (last_dot_pos == std::string::npos) {
        // No extension found, append the new extension
        return url + new_extension;
    } else {
        // Replace the existing extension
        return url.substr(0, last_dot_pos) + new_extension;
    }
}
