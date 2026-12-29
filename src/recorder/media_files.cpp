#include "recorder/media_files.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}
#include <third_party/libyuv/include/libyuv.h>

#include "codecs/jpeg/libjpeg_encoder.h"
#include "common/logging.h"

namespace fs = std::filesystem;

namespace media_files {

namespace {

std::string ToBase64(const std::string &binary_file) {
    std::string out;
    int val = 0, valb = -6;
    static const std::string base64_chars =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    for (unsigned char c : binary_file) {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0) {
            out.push_back(base64_chars[(val >> valb) & 0x3F]);
            valb -= 6;
        }
    }
    if (valb > -6)
        out.push_back(base64_chars[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4)
        out.push_back('=');
    return out;
}

// When it was finished, and where it is.
using Recording = std::pair<fs::file_time_type, fs::path>;

std::vector<Recording> GetFiles(const fs::path &folder, const std::string &extension) {
    std::vector<Recording> files;
    std::error_code ec;
    for (const auto &entry : fs::directory_iterator(folder, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == extension) {
            files.emplace_back(fs::last_write_time(entry), entry.path());
        }
    }
    std::sort(files.begin(), files.end(), std::greater<>());
    return files;
}

std::string FormatTime(std::time_t time, const char *format) {
    std::tm tm = {};
    localtime_r(&time, &tm);
    std::ostringstream oss;
    oss << std::put_time(&tm, format);
    return oss.str();
}

bool IsTimeFolder(const fs::directory_entry &entry, size_t digits) {
    const auto name = entry.path().filename().string();
    return entry.is_directory() && name.size() == digits &&
           std::all_of(name.begin(), name.end(), [](unsigned char c) {
               return std::isdigit(c);
           });
}

bool IsDateFolder(const fs::directory_entry &entry) { return IsTimeFolder(entry, 8); }

bool IsHourFolder(const fs::directory_entry &entry) { return IsTimeFolder(entry, 2); }

bool IsRecording(const fs::directory_entry &entry) {
    const auto extension = entry.path().extension();
    return entry.is_regular_file() && (extension == ".mp4" || extension == ".jpg");
}

// The date (8 digits) or hour (2 digits) folders, newest first.
std::vector<std::string> GetTimeFolders(const fs::path &folder, size_t digits) {
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto &entry : fs::directory_iterator(folder, ec)) {
        if (IsTimeFolder(entry, digits)) {
            names.push_back(entry.path().filename().string());
        }
    }
    std::sort(names.begin(), names.end(), std::greater<>());
    return names;
}

// The date and hour folder of a recording that starts at this time.
std::string ToFolderName(fs::file_time_type time) {
    const auto seconds = std::chrono::system_clock::to_time_t(
        std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            fs::file_time_type::clock::to_sys(time)));
    return FormatTime(seconds, "%Y%m%d%H");
}

// Up to `count` recordings in one folder, newest first; with `before`, only older ones.
std::vector<Recording> FindNewest(const fs::path &folder, const std::string &extension,
                                  const std::optional<Recording> &before, size_t count) {
    std::vector<Recording> found;
    const auto add = [&](const fs::path &from) {
        for (auto &file : GetFiles(from, extension)) {
            if (found.size() < count && (!before || file < *before)) {
                found.push_back(std::move(file));
            }
        }
    };

    const auto dates = GetTimeFolders(folder, 8);
    if (dates.empty()) { // timelapse videos
        add(folder);
        return found;
    }
    const auto last = before ? ToFolderName(before->first) : "9999999999";
    for (const auto &date : dates) {
        if (date > last.substr(0, 8)) {
            continue;
        }
        for (const auto &hour : GetTimeFolders(folder / date, 2)) {
            if (date + hour <= last) {
                add(folder / date / hour);
            }
            if (found.size() == count) {
                return found;
            }
        }
    }
    return found;
}

std::vector<std::string> FindNewestInAll(const std::vector<std::string> &folders,
                                         const std::string &extension, const Recording &before,
                                         size_t count) {
    std::vector<Recording> all;
    for (const auto &folder : folders) {
        auto found = FindNewest(folder, extension, before, count);
        all.insert(all.end(), found.begin(), found.end());
    }
    std::sort(all.begin(), all.end(), std::greater<>());
    all.resize(std::min(all.size(), count));

    std::vector<std::string> paths;
    for (const auto &[time, path] : all) {
        paths.push_back(path.string());
    }
    return paths;
}

// The entries with the oldest name in these folders. An MP4 file and its JPEG share a name.
std::vector<fs::path> OldestIn(const std::vector<fs::path> &folders,
                               bool (*wanted)(const fs::directory_entry &)) {
    std::vector<fs::path> oldest;
    for (const auto &folder : folders) {
        std::error_code ec;
        for (const auto &entry : fs::directory_iterator(folder, ec)) {
            const auto &path = entry.path();
            if (!wanted(entry) || (!oldest.empty() && path.stem() > oldest[0].stem())) {
                continue;
            }
            if (!oldest.empty() && path.stem() < oldest[0].stem()) {
                oldest.clear();
            }
            oldest.push_back(path);
        }
    }
    return oldest;
}

} // namespace

std::string NewFilePath(const std::string &root, const std::string &extension) {
    return fs::path(root) /
           (FormatTime(std::time(nullptr), "%Y%m%d/%H/%Y%m%d_%H%M%S.") + extension);
}

bool CreateFolder(const std::string &folder_path) {
    if (folder_path.empty()) {
        return false;
    }

    try {
        fs::create_directories(fs::path(folder_path).parent_path());
        fs::create_directory(folder_path);
        DEBUG_PRINT("Directory created: %s", folder_path.c_str());
        return true;
    } catch (const fs::filesystem_error &e) {
        std::cerr << "Failed to create directory: " << folder_path << std::endl;
        std::cerr << e.what() << std::endl;
        return false;
    }
}

std::string FileInside(const std::string &path, const std::vector<std::string> &folders) {
    std::error_code ec;
    auto file = fs::canonical(path, ec);
    if (ec || !fs::is_regular_file(file, ec)) {
        return "";
    }
    for (const auto &folder : folders) {
        if (folder.empty()) {
            continue;
        }
        auto root = fs::canonical(folder, ec);
        if (ec) {
            continue;
        }
        // Compare whole folder names, so /rec does not match /rec2.
        auto root_end = std::mismatch(root.begin(), root.end(), file.begin(), file.end()).first;
        if (root_end == root.end()) {
            return file.string();
        }
    }
    return "";
}

std::string FindLatestCompleteFile(const std::vector<std::string> &folders,
                                   const std::string &extension) {
    Recording latest;
    for (const auto &folder : folders) {
        // The newest one in date folders is still being recorded.
        const size_t skip = GetTimeFolders(folder, 8).empty() ? 0 : 1;
        auto found = FindNewest(folder, extension, std::nullopt, skip + 1);
        if (found.size() > skip && (latest.second.empty() || found[skip] > latest)) {
            latest = found[skip];
        }
    }
    return latest.second.string();
}

std::string FindFilesFromDatetime(const std::vector<std::string> &folders,
                                  const std::string &datetime) {
    std::tm tm = {};
    std::istringstream ss(datetime);
    if (!(ss >> std::get_time(&tm, "%Y%m%d_%H%M%S"))) {
        return "";
    }
    tm.tm_isdst = -1;
    const auto time = std::chrono::system_clock::from_time_t(std::mktime(&tm));
    auto found =
        FindNewestInAll(folders, ".mp4", {fs::file_time_type::clock::from_sys(time), ""}, 1);
    return found.empty() ? "" : found[0];
}

std::vector<std::string> FindOlderFiles(const std::vector<std::string> &folders,
                                        const std::string &file_path, size_t count) {
    std::error_code ec;
    const fs::path file(file_path);
    const auto time = fs::last_write_time(file, ec);
    if (ec) {
        return {};
    }
    return FindNewestInAll(folders, file.extension().string(), {time, file}, count);
}

std::vector<std::string> FindOldest(const std::vector<std::string> &folders) {
    const auto dates = OldestIn({folders.begin(), folders.end()}, IsDateFolder);
    const auto hours = OldestIn(dates, IsHourFolder);
    const auto files = OldestIn(hours, IsRecording);
    const auto &oldest = hours.empty() ? dates : files.empty() ? hours : files;
    return {oldest.begin(), oldest.end()};
}

uint32_t GetVideoDuration(const std::string &filePath) {
    AVFormatContext *formatContext = nullptr;
    if (avformat_open_input(&formatContext, filePath.c_str(), nullptr, nullptr) != 0) {
        std::cerr << "Could not open file: " << filePath << std::endl;
        return 0;
    }

    if (avformat_find_stream_info(formatContext, nullptr) < 0) {
        std::cerr << "Could not find stream information" << std::endl;
        avformat_close_input(&formatContext);
        return 0;
    }

    int64_t duration = formatContext->duration;
    int durationInSeconds = static_cast<int>(duration / AV_TIME_BASE);

    avformat_close_input(&formatContext);

    return durationInSeconds;
}

std::string GetThumbnailBase64(const std::string &file_path, int scale_denom, int quality) {
    AVFormatContext *fmt_ctx = nullptr;
    AVCodecContext *codec_ctx = nullptr;
    AVPacket *pkt = nullptr;
    AVFrame *frame = nullptr;
    std::string result;

    auto cleanup = [&]() {
        if (frame)
            av_frame_free(&frame);
        if (pkt)
            av_packet_free(&pkt);
        if (codec_ctx)
            avcodec_free_context(&codec_ctx);
        if (fmt_ctx)
            avformat_close_input(&fmt_ctx);
    };

    if (avformat_open_input(&fmt_ctx, file_path.c_str(), nullptr, nullptr) < 0) {
        return "";
    }

    if (avformat_find_stream_info(fmt_ctx, nullptr) < 0) {
        cleanup();
        return "";
    }

    int video_stream_idx = av_find_best_stream(fmt_ctx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (video_stream_idx < 0) {
        cleanup();
        return "";
    }

    AVStream *video_stream = fmt_ctx->streams[video_stream_idx];
    const AVCodec *codec = avcodec_find_decoder(video_stream->codecpar->codec_id);
    if (!codec) {
        cleanup();
        return "";
    }

    codec_ctx = avcodec_alloc_context3(codec);
    if (!codec_ctx) {
        cleanup();
        return "";
    }

    if (avcodec_parameters_to_context(codec_ctx, video_stream->codecpar) < 0) {
        cleanup();
        return "";
    }

    if (avcodec_open2(codec_ctx, codec, nullptr) < 0) {
        cleanup();
        return "";
    }

    if (fmt_ctx->duration > 0) {
        int64_t seek_ts = fmt_ctx->duration / 10;
        av_seek_frame(fmt_ctx, -1, seek_ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(codec_ctx);
    }

    pkt = av_packet_alloc();
    frame = av_frame_alloc();
    if (!pkt || !frame) {
        cleanup();
        return "";
    }

    bool got_frame = false;
    int max_packets = 200;
    while (av_read_frame(fmt_ctx, pkt) >= 0 && !got_frame && max_packets-- > 0) {
        if (pkt->stream_index == video_stream_idx) {
            if (avcodec_send_packet(codec_ctx, pkt) == 0) {
                if (avcodec_receive_frame(codec_ctx, frame) == 0) {
                    got_frame = true;
                }
            }
        }
        av_packet_unref(pkt);
    }

    if (!got_frame) {
        cleanup();
        return "";
    }

    // Recordings are 4:2:0 (H264 or AV1); other layouts get no thumbnail.
    if (frame->format != AV_PIX_FMT_YUV420P && frame->format != AV_PIX_FMT_YUVJ420P) {
        cleanup();
        return "";
    }

    int src_w = frame->width;
    int src_h = frame->height;
    int dst_w = std::max(2, (src_w / scale_denom) & ~1);
    int dst_h = std::max(2, (src_h / scale_denom) & ~1);

    std::vector<uint8_t> i420(dst_w * dst_h * 3 / 2);
    uint8_t *dst_y = i420.data();
    uint8_t *dst_u = dst_y + dst_w * dst_h;
    uint8_t *dst_v = dst_u + dst_w * dst_h / 4;
    libyuv::I420Scale(frame->data[0], frame->linesize[0], frame->data[1], frame->linesize[1],
                      frame->data[2], frame->linesize[2], src_w, src_h, dst_y, dst_w, dst_u,
                      dst_w / 2, dst_v, dst_w / 2, dst_w, dst_h, libyuv::kFilterBilinear);

    auto jpeg = libjpeg_encoder::ConvertYuvToJpeg(i420.data(), dst_w, dst_h, quality);
    if (jpeg.start && jpeg.length > 0) {
        result = ToBase64(std::string(reinterpret_cast<char *>(jpeg.start.get()), jpeg.length));
    }

    cleanup();
    return result;
}
} // namespace media_files
