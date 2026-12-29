#include "recorder/recorder_manager.h"

#include <chrono>
#include <condition_variable>
#include <csignal>
#include <filesystem>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <sys/statvfs.h>
#include <thread>
#include <utility>

extern "C" {
#include <libavutil/opt.h>
}

#include "codecs/jpeg/libjpeg_encoder.h"
#include "common/logging.h"
#include "common/utils.h"
#include "common/v4l2_frame_buffer.h"

namespace fs = std::filesystem;

namespace {

// next_file_due_us_ of a recorder that is waiting for Start().
constexpr int64_t kNoFileDue = std::numeric_limits<int64_t>::max();

int64_t ToMicroseconds(const timeval &tv) { return (int64_t)tv.tv_sec * 1000000LL + tv.tv_usec; }

std::string PrefixZero(int src, int digits) {
    std::string str = std::to_string(src);
    std::string n_zero(digits - str.length(), '0');
    return n_zero + str;
}

bool CheckDriveSpace(const std::string &file_path, unsigned long min_free_byte) {
    struct statvfs stat;
    if (statvfs(file_path.c_str(), &stat) != 0) {
        return false;
    }
    return (stat.f_bsize * stat.f_bavail) >= min_free_byte;
}

void RotateFiles(const std::string &folder_path) {
    fs::path oldest_date_folder;
    for (const auto &entry : fs::directory_iterator(folder_path)) {
        if (entry.is_directory() &&
            (oldest_date_folder.empty() || entry.path() < oldest_date_folder)) {
            oldest_date_folder = entry.path();
        }
    }

    if (oldest_date_folder.empty()) {
        return;
    }

    fs::path oldest_hour_folder;
    for (const auto &hour_entry : fs::directory_iterator(oldest_date_folder)) {
        if (hour_entry.is_directory() &&
            (oldest_hour_folder.empty() || hour_entry.path() < oldest_hour_folder)) {
            oldest_hour_folder = hour_entry.path();
        }
    }

    try {
        if (oldest_hour_folder.empty()) {
            fs::remove_all(oldest_date_folder);
            INFO_PRINT("Deleted empty date folder: %s", oldest_date_folder.string().c_str());
            return;
        }
        fs::path oldest_file;
        for (const auto &file : fs::directory_iterator(oldest_hour_folder)) {
            if (file.is_regular_file()) {
                const auto &ext = file.path().extension();
                if (ext == ".mp4" || ext == ".jpg") {
                    if (oldest_file.empty() || file.path().filename() < oldest_file.filename()) {
                        oldest_file = file.path();
                    }
                }
            }
        }

        if (oldest_file.empty()) {
            fs::remove_all(oldest_hour_folder);
            INFO_PRINT("Deleted empty hour folder: %s", oldest_hour_folder.string().c_str());
            return;
        }

        fs::remove(oldest_file);
        INFO_PRINT("Deleted file: %s", oldest_file.string().c_str());

        fs::path counterpart = oldest_file;
        counterpart.replace_extension(oldest_file.extension() == ".mp4" ? ".jpg" : ".mp4");
        if (fs::remove(counterpart)) {
            INFO_PRINT("Deleted counterpart file: %s", counterpart.string().c_str());
        }

        // clean up empty folders
        if (fs::is_empty(oldest_hour_folder)) {
            fs::remove(oldest_hour_folder);
            INFO_PRINT("Deleted empty hour folder: %s", oldest_hour_folder.string().c_str());

            if (fs::is_empty(oldest_date_folder)) {
                fs::remove(oldest_date_folder);
                INFO_PRINT("Deleted empty date folder: %s", oldest_date_folder.string().c_str());
            }
        }
    } catch (const fs::filesystem_error &e) {
        ERROR_PRINT("Error while deleting: %s", e.what());
    }
}

/* Builds a timestamped `<root>/<date>/<hour>/<YYYYMMDD_HHMMSS>.<ext>` path. */
class FileInfo {
    std::string root;
    std::string date;
    std::string hour;
    std::string filename;
    std::string extension;

  public:
    FileInfo(const std::string &root, const std::string &extension = "mp4")
        : root(root),
          extension(extension) {
        time_t now = time(0);
        tm ltm_buf{};
        localtime_r(&now, &ltm_buf);
        tm *ltm = &ltm_buf;

        std::string year = PrefixZero(1900 + ltm->tm_year, 4);
        std::string month = PrefixZero(1 + ltm->tm_mon, 2);
        std::string day = PrefixZero(ltm->tm_mday, 2);
        std::string hour = PrefixZero(ltm->tm_hour, 2);
        std::string min = PrefixZero(ltm->tm_min, 2);
        std::string sec = PrefixZero(ltm->tm_sec, 2);

        std::stringstream filenameStream;
        filenameStream << year << month << day << "_" << hour << min << sec;
        filenameStream >> filename;

        date = year + month + day;
        this->hour = hour;
    }

    std::string GetFullPath() const {
        return fs::path(root) / fs::path(date) / fs::path(hour) / (filename + "." + extension);
    }

    std::string GetFolderPath() const { return fs::path(root) / fs::path(date) / fs::path(hour); }
};

} // namespace

const int ROTATION_PERIOD = 60;
const unsigned long MIN_FREE_BYTE = 400 * 1024 * 1024;
const char *CONTAINER_FORMAT = "mp4";
const char *PREVIEW_IMAGE_EXTENSION = ".jpg";

std::unique_ptr<RecorderManager> RecorderManager::Create(std::shared_ptr<FrameSource> video_src,
                                                         std::shared_ptr<AudioCapturer> audio_src,
                                                         RecorderConfig config, bool auto_start) {
    auto instance = std::make_unique<RecorderManager>(config);
    instance->auto_start_ = auto_start;
    // An auto-start recorder opens its first file at the first frame.
    instance->next_file_due_us_ = auto_start ? 0 : kNoFileDue;

    if (video_src) {
        instance->video_src_ = video_src;
        instance->SubscribeVideoSource();
    }
    if (audio_src) {
        instance->CreateAudioRecorder(audio_src);
        instance->SubscribeAudioSource(audio_src);
    }

    instance->StartRotationThread();

    return instance;
}

void RecorderManager::StartRotationThread() {
    rotation_thread_ = std::thread([this]() {
        while (true) {
            // Delete one file per pass, so a due file never waits behind a long cleanup.
            bool low_space = !CheckDriveSpace(config.path, MIN_FREE_BYTE);
            if (low_space) {
                RotateFiles(config.path);
            }

            std::optional<int64_t> frame_us;
            {
                std::unique_lock<std::mutex> lock(rotation_mtx_);
                auto timeout = low_space ? std::chrono::milliseconds(100)
                                         : std::chrono::milliseconds(ROTATION_PERIOD * 1000);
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

    if (file_number_ == 0) {
        base_start_us_ = frame_us;
    }
    // Start() has already opened the first file of an on-demand recording.
    if (file_number_ > 0 || !is_recording_) {
        CloseCurrentFile();
        OpenFile();
    }
    ++file_number_;
    next_file_due_us_ = base_start_us_ + file_number_ * (int64_t)config.file_duration * 1000000LL;
}

// After the first frame, when the size and rate are known.
void RecorderManager::CreateVideoRecorder() {
    video_recorder = VideoRecorder::Create(video_src_->width(config.stream_idx),
                                           video_src_->height(config.stream_idx), video_src_->fps(),
                                           config.hw_accel);
    video_recorder->OnPacketed([this](AVPacket *pkt) {
        this->WriteIntoFile(pkt);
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
        [this](V4L2FrameBufferRef buffer) {
            has_video_ = true;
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
    FileInfo new_file(record_path, CONTAINER_FORMAT);
    auto folder = new_file.GetFolderPath();
    utils::CreateFolder(folder);
    current_filepath_ = new_file.GetFullPath();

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

        header_written_ = false;

        av_dump_format(fmt_ctx, 0, current_filepath_.c_str(), 1);
    }

    if (video_recorder) {
        video_recorder->Start();
    }
    if (audio_recorder) {
        audio_recorder->Start();
    }

    if (config.type != RecordType::Video) {
        auto image_path = ReplaceExtension(current_filepath_, PREVIEW_IMAGE_EXTENSION);
        MakePreviewImage(image_path);
    }

    is_recording_ = true;
}

void RecorderManager::CloseCurrentFile() {
    is_recording_ = false;
    current_filepath_.clear();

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

    file_number_ = 0;
    next_file_due_us_ = auto_start_ ? 0 : kNoFileDue;
}

RecorderManager::~RecorderManager() {
    printf("~RecorderManager\n");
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
    video_recorder.reset();
    audio_recorder.reset();
}

std::string RecorderManager::current_filepath() const {
    std::lock_guard<std::mutex> lock(file_mtx_);
    return current_filepath_;
}

bool RecorderManager::is_recording() const { return is_recording_.load(); }

void RecorderManager::MakePreviewImage(std::string path) {
    // Capture video_src_ by value (shared_ptr copy) so the thread holds its own
    // reference, preventing use-after-free if RecorderManager is destroyed
    // before the 3-second delay completes.
    auto video_src = video_src_;
    auto record_stream_idx = config.stream_idx;
    auto jpeg_quality = config.jpeg_quality;
    std::thread([video_src, path, record_stream_idx, jpeg_quality]() {
        std::this_thread::sleep_for(std::chrono::seconds(3));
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
