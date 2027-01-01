#include "parser.h"
#include "common/logging.h"

#include <algorithm>
#include <api/video/video_timing.h>
#include <api/video_codecs/scalability_mode_helper.h>
#include <boost/program_options.hpp>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <linux/videodev2.h>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <yaml-cpp/yaml.h>

#if defined(USE_LIBCAMERA_CAPTURE)
#include <libcamera/libcamera.h>
#endif

namespace bpo = boost::program_options;

// Bitrate defaults for adaptive streams; see the --start-bitrate / --max-bitrate help.
static constexpr int kAdaptiveStartBitrateKbps = 1000;
static constexpr int kAdaptiveMinMaxBitrateKbps = 2500;
static constexpr double kAdaptiveBitsPerPixel = 0.08;
// Jetson NVENC encodes a still scene as skip frames below max(0.013 bpp, 20 kbit) per frame.
// With adaptive scaling, JetsonVideoEncoder's resolution gears set the floor instead.
static constexpr double kJetsonMinBitsPerPixel = 0.013;
static constexpr double kJetsonMinFrameBits = 20000;

static const std::unordered_map<std::string, int> v4l2_fmt_table = {
    {"mjpeg", V4L2_PIX_FMT_MJPEG},
    {"h264", V4L2_PIX_FMT_H264},
    {"i420", V4L2_PIX_FMT_YUV420},
    {"yuyv", V4L2_PIX_FMT_YUYV},
};

static const std::unordered_map<std::string, int> record_type_table = {
    {"both", -1},
    {"video", RecordType::Video},
    {"snapshot", RecordType::Snapshot},
};

static const std::unordered_map<std::string, int> record_mode_table = {
    {"both", -1},
    {"background", RecordMode::Background},
    {"on-demand", RecordMode::OnDemand},
};

static const std::unordered_map<std::string, int> stream_source_table = {
    {"main", 0},
    {"sub", 1},
};

#if defined(USE_LIBCAMERA_CAPTURE)
static const std::unordered_map<std::string, int> ae_metering_table = {
    {"centre", libcamera::controls::AeMeteringModeCentreWeighted},
    {"spot", libcamera::controls::AeMeteringModeSpot},
    {"average", libcamera::controls::AeMeteringModeMatrix},
    {"matrix", libcamera::controls::AeMeteringModeMatrix},
    {"custom", libcamera::controls::AeMeteringModeCustom}};

static const std::unordered_map<std::string, int> exposure_table = {
    {"normal", libcamera::controls::AeExposureModeNormal},
    {"sport", libcamera::controls::AeExposureModeShort},
    {"short", libcamera::controls::AeExposureModeShort},
    {"long", libcamera::controls::AeExposureModeLong},
    {"custom", libcamera::controls::AeExposureModeCustom}};

static const std::unordered_map<std::string, int> awb_table = {
    {"auto", libcamera::controls::AwbModeAuto},
    {"normal", libcamera::controls::AwbModeAuto},
    {"incandescent", libcamera::controls::AwbModeIncandescent},
    {"tungsten", libcamera::controls::AwbModeTungsten},
    {"fluorescent", libcamera::controls::AwbModeFluorescent},
    {"indoor", libcamera::controls::AwbModeIndoor},
    {"daylight", libcamera::controls::AwbModeDaylight},
    {"cloudy", libcamera::controls::AwbModeCloudy},
    {"custom", libcamera::controls::AwbModeCustom}};

static const std::unordered_map<std::string, int> denoise_table = {
    {"auto", libcamera::controls::draft::NoiseReductionModeFast},
    {"off", libcamera::controls::draft::NoiseReductionModeOff},
    {"cdn_off", libcamera::controls::draft::NoiseReductionModeMinimal},
    {"cdn_fast", libcamera::controls::draft::NoiseReductionModeFast},
    {"cdn_hq", libcamera::controls::draft::NoiseReductionModeHighQuality}};

static const std::unordered_map<std::string, int> afMode_table = {
    {"default", -1},
    {"manual", libcamera::controls::AfModeEnum::AfModeManual},
    {"auto", libcamera::controls::AfModeEnum::AfModeAuto},
    {"continuous", libcamera::controls::AfModeEnum::AfModeContinuous}};

static const std::unordered_map<std::string, int> afRange_table = {
    {"normal", libcamera::controls::AfRangeNormal},
    {"macro", libcamera::controls::AfRangeMacro},
    {"full", libcamera::controls::AfRangeFull}};

static const std::unordered_map<std::string, int> afSpeed_table = {
    {"normal", libcamera::controls::AfSpeedNormal}, {"fast", libcamera::controls::AfSpeedFast}};
#endif

namespace {

// Reads a time such as "20000" or "20ms"; a bare number counts in DEFAULT units.
template <typename DEFAULT> struct TimeVal {
    TimeVal()
        : value(0) {}

    void set(const std::string &s) {
        static const std::unordered_map<std::string, std::chrono::nanoseconds> match{
            {"min", std::chrono::minutes(1)},     {"sec", std::chrono::seconds(1)},
            {"s", std::chrono::seconds(1)},       {"ms", std::chrono::milliseconds(1)},
            {"us", std::chrono::microseconds(1)}, {"ns", std::chrono::nanoseconds(1)},
        };

        try {
            std::size_t end_pos;
            float f = std::stof(s, &end_pos);
            value = std::chrono::duration_cast<std::chrono::nanoseconds>(f * DEFAULT{1});

            for (const auto &m : match) {
                auto found = s.find(m.first, end_pos);
                if (found != end_pos || found + m.first.length() != s.length())
                    continue;
                value = std::chrono::duration_cast<std::chrono::nanoseconds>(f * m.second);
                break;
            }
        } catch (std::exception const &e) {
            throw std::runtime_error("Invalid time string provided");
        }
    }

    template <typename C = DEFAULT> int64_t get() const {
        return std::chrono::duration_cast<C>(value).count();
    }

    explicit constexpr operator bool() const { return !!value.count(); }

    std::chrono::nanoseconds value;
};

} // namespace

// Device and room IDs as the cf-sfu-worker accepts them.
static bool IsSfuId(const std::string &id) {
    if (id.empty() || id.size() > 64 || !isalnum(static_cast<unsigned char>(id[0]))) {
        return false;
    }
    return std::all_of(id.begin(), id.end(), [](char c) {
        return isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-';
    });
}

static constexpr size_t kMaxSfuRooms = 4;

inline int ParseEnum(const std::unordered_map<std::string, int> table, const std::string &str) {
    auto it = table.find(str);
    if (it == table.end()) {
        throw std::invalid_argument("Invalid enum string: " + str);
    }
    return it->second;
}

#if defined(USE_LIBCAMERA_CAPTURE)
// The libcamera options as controls, for the process or for one camera of a list.
static void ParseCameraControls(CameraConfig &args) {
    args.video.controls.sharpness = std::clamp(args.video.controls.sharpness, 0.0f, 15.99f);
    args.video.controls.contrast = std::clamp(args.video.controls.contrast, 0.0f, 15.99f);
    args.video.controls.brightness = std::clamp(args.video.controls.brightness, -1.0f, 1.0f);
    args.video.controls.saturation = std::clamp(args.video.controls.saturation, 0.0f, 15.99f);
    args.video.controls.ev = std::clamp(args.video.controls.ev, -10.0f, 10.0f);
    TimeVal<std::chrono::microseconds> shutter;
    shutter.set(args.shutter_);
    args.video.controls.shutter_us = shutter.get<std::chrono::microseconds>();
    args.video.controls.ae_metering_mode = ParseEnum(ae_metering_table, args.ae_metering);
    args.video.controls.ae_mode = ParseEnum(exposure_table, args.exposure);
    args.video.controls.awb_mode = ParseEnum(awb_table, args.awb);

    if (sscanf(args.awbgains.c_str(), "%f,%f", &args.video.controls.awb_gain_r,
               &args.video.controls.awb_gain_b) != 2) {
        throw std::runtime_error("Invalid AWB gains");
    }

    args.video.controls.denoise_mode = ParseEnum(denoise_table, args.denoise);

    args.video.controls.af_mode = ParseEnum(afMode_table, args.autofocus_mode);
    args.video.controls.af_range_mode = ParseEnum(afRange_table, args.af_range);
    args.video.controls.af_speed_mode = ParseEnum(afSpeed_table, args.af_speed);

    if (sscanf(args.af_window.c_str(), "%f,%f,%f,%f", &args.video.controls.af_window_x,
               &args.video.controls.af_window_y, &args.video.controls.af_window_width,
               &args.video.controls.af_window_height) != 4) {
        args.video.controls.af_window_x = args.video.controls.af_window_y =
            args.video.controls.af_window_width = args.video.controls.af_window_height = 0;
    }

    // From the option alone, as a camera may set it again over the global value.
    args.video.controls.lens_position.reset();
    args.video.controls.set_default_lens_position = false;
    float f = 0.0;
    if (std::istringstream(args.lens_position_) >> f) {
        args.video.controls.lens_position = f;
    } else if (args.lens_position_ == "default") {
        args.video.controls.set_default_lens_position = true;
    } else if (!args.lens_position_.empty()) {
        throw std::runtime_error("Invalid lens position: " + args.lens_position_);
    }
}
#endif

// Which stream the recorder and WebRTC read.
static void ParseStreamSources(CameraConfig &args) {
    args.recorder.stream_idx = ParseEnum(stream_source_table, args.record_source);
    args.video.live_stream_idx = ParseEnum(stream_source_table, args.webrtc_source);

    if (args.video.sub_width <= 0 || args.video.sub_height <= 0) {
        if (args.recorder.stream_idx != 0 || args.video.live_stream_idx != 0) {
            INFO_PRINT("No sub-stream configured, reading both consumers from the main stream.");
        }
        args.video.num_streams = 1;
        args.recorder.stream_idx = 0;
        args.video.live_stream_idx = 0;
        return;
    }

    args.video.num_streams = 2;
    if (args.video.sub_width > args.video.width || args.video.sub_height > args.video.height) {
        args.video.sub_width = args.video.width;
        args.video.sub_height = args.video.height;
        INFO_PRINT("Sub stream resolution should not be larger than main stream. Set to %dx%d",
                   args.video.sub_width, args.video.sub_height);
    }
}

// Bitrates that are not given come from the size and the frame rate of the live stream.
static void ParseBitrates(CameraConfig &args, bool no_adaptive) {
    const bool sub = args.video.live_stream_idx == 1;
    const double pixels = static_cast<double>(sub ? args.video.sub_width : args.video.width) *
                          (sub ? args.video.sub_height : args.video.height);

    // WebRTC's defaults lock an adaptive stream at a low resolution: below 500 kbps it scales
    // anything over VGA down before the first frame, and its max caps at 2500 whatever the fps.
    if (!no_adaptive && args.max_bitrate <= 0) {
        const int bpp_kbps =
            static_cast<int>(pixels * args.video.fps * kAdaptiveBitsPerPixel / 1000);
        args.max_bitrate = std::max(kAdaptiveMinMaxBitrateKbps, bpp_kbps);
    }
#if defined(USE_JETSON_HW_ENCODER)
    if (args.video.hw_accel && no_adaptive && args.min_bitrate <= 0) {
        const double frame_bits = std::max(pixels * kJetsonMinBitsPerPixel, kJetsonMinFrameBits);
        args.min_bitrate = static_cast<int>(frame_bits * args.video.fps / 1000);
    }
#endif
    if (!no_adaptive && args.start_bitrate <= 0) {
        args.start_bitrate = std::max(kAdaptiveStartBitrateKbps, args.min_bitrate);
    }

    // BitrateSettings is rejected outright unless 0 <= min <= start <= max, so an inconsistent
    // pair is pulled into range rather than silently disabling every bound.
    if (args.max_bitrate > 0) {
        args.start_bitrate = std::min(args.start_bitrate, args.max_bitrate);
        args.min_bitrate = std::min(args.min_bitrate, args.max_bitrate);
    }
    if (args.start_bitrate > 0) {
        args.min_bitrate = std::min(args.min_bitrate, args.start_bitrate);
    }
    if (args.min_bitrate > 0 || args.start_bitrate > 0 || args.max_bitrate > 0) {
        INFO_PRINT("Video bitrate: min %d, start %d, max %d kbps (0 keeps WebRTC's default).",
                   args.min_bitrate, args.start_bitrate, args.max_bitrate);
    }
}

static void ParseCamera(CameraConfig &args, bool no_adaptive) {
#if defined(USE_LIBCAMERA_CAPTURE)
    ParseCameraControls(args);
#endif
    ParseStreamSources(args);
    Parser::ParseDevice(args);
    ParseBitrates(args, no_adaptive);
}

// Each camera in the list starts from the global options.
static std::vector<CameraConfig> ParseCameras(const YAML::Node &list, const AppConfig &args) {
    static const std::regex alias_pattern("[A-Za-z0-9_-]{1,32}");
    std::vector<CameraConfig> cameras;
    std::set<std::string> aliases;

    for (const auto &item : list) {
        CameraConfig camera = args;
        const auto set = [&item]<typename T>(const char *key, T &field) {
            if (item[key]) {
                field = item[key].as<T>();
            }
        };
        set("alias", camera.alias);
        set("webrtc", camera.enable_webrtc);
        set("record", camera.enable_record);
        set("detect", camera.enable_detect);
        set("detector-config", camera.detector_config_path);
        set("tracker-config", camera.tracker_config_path);
        set("camera", camera.camera);
        set("v4l2-format", camera.v4l2_format);
        set("fps", camera.video.fps);
        set("width", camera.video.width);
        set("height", camera.video.height);
        set("rotation", camera.video.rotation);
        set("sub-width", camera.video.sub_width);
        set("sub-height", camera.video.sub_height);
        set("record-source", camera.record_source);
        set("webrtc-source", camera.webrtc_source);
#if defined(USE_LIBCAMERA_CAPTURE)
        set("sharpness", camera.video.controls.sharpness);
        set("contrast", camera.video.controls.contrast);
        set("brightness", camera.video.controls.brightness);
        set("saturation", camera.video.controls.saturation);
        set("ev", camera.video.controls.ev);
        set("shutter", camera.shutter_);
        set("gain", camera.video.controls.gain);
        set("metering", camera.ae_metering);
        set("exposure", camera.exposure);
        set("awb", camera.awb);
        set("awbgains", camera.awbgains);
        set("denoise", camera.denoise);
        set("autofocus-mode", camera.autofocus_mode);
        set("autofocus-range", camera.af_range);
        set("autofocus-speed", camera.af_speed);
        set("autofocus-window", camera.af_window);
        set("lens-position", camera.lens_position_);
#endif
        ParseCamera(camera, args.encoder.no_adaptive);

        if (camera.alias.empty()) {
            camera.alias = "cam" + std::to_string(cameras.size());
        }
        // Also the recording folder and the WHEP path, where `sessions` is taken.
        if (!std::regex_match(camera.alias, alias_pattern) || camera.alias == "sessions") {
            throw std::runtime_error("Camera alias '" + camera.alias +
                                     "' must be 1-32 letters, digits, '-' or '_', and not "
                                     "'sessions'.");
        }
        if (!aliases.insert(camera.alias).second) {
            throw std::runtime_error("Camera alias '" + camera.alias +
                                     "' is used by more than one camera.");
        }

        if (!camera.recorder.path.empty()) {
            camera.recorder.path += camera.alias + "/";
        }
        if (!camera.record_ondemand_path.empty()) {
            camera.record_ondemand_path += camera.alias + "/";
        }
        cameras.push_back(std::move(camera));
    }
    return cameras;
}

void Parser::ParseArgs(int argc, char *argv[], AppConfig &args) {
    bpo::options_description opts("Options");

    // clang-format off
    opts.add_options()
        ("help,h", "Display the help message")
        ("camera", bpo::value<std::string>(&args.camera)->default_value(args.camera),
            "Specify the camera using V4L2, Libcamera or an RTSP URL. "
            "e.g. \"libcamera:0\" for Libcamera, \"v4l2:0\" for V4L2 at `/dev/video0`, "
            "\"rtsp://user:pass@192.168.1.10:554/stream\" for an RTSP camera.")
        ("v4l2-format", bpo::value<std::string>(&args.v4l2_format)->default_value(args.v4l2_format),
            "The input format (`i420`, `yuyv`, `mjpeg`, `h264`) of the V4L2 camera.")
        ("uid", bpo::value<std::string>(&args.uid)->default_value(args.uid),
            "The unique id to identify the device.")
        ("fps", bpo::value<int>(&args.fps)->default_value(args.fps), "Specify the camera frames per second.")
        ("width", bpo::value<int>(&args.video.width)->default_value(args.video.width), "Set camera frame width.")
        ("height", bpo::value<int>(&args.video.height)->default_value(args.video.height), "Set camera frame height.")
        ("rotation", bpo::value<int>(&args.video.rotation)->default_value(args.video.rotation),
            "Set the rotation angle of the camera (0, 90, 180, 270).")
        ("sub-width", bpo::value<int>(&args.video.sub_width)->default_value(args.video.sub_width),
            "Set sub stream frame width for AI processing, default is 0 (disabled).")
        ("sub-height", bpo::value<int>(&args.video.sub_height)->default_value(args.video.sub_height),
            "Set sub stream frame height for AI processing, default is 0 (disabled).")
        ("record-source", bpo::value<std::string>(&args.record_source)->default_value(args.record_source),
            "Which capture stream the recorder consumes: 'main' or 'sub'. "
            "'sub' needs --sub-width and --sub-height.")
        ("webrtc-source", bpo::value<std::string>(&args.webrtc_source)->default_value(args.webrtc_source),
            "Which capture stream WebRTC publishes: 'main' or 'sub'. "
            "'sub' needs --sub-width and --sub-height.")
        ("sample-rate", bpo::value<int>(&args.audio.sample_rate)->default_value(args.audio.sample_rate),
            "Set the microphone sample rate (in Hz).")
        ("no-audio", bpo::bool_switch(&args.no_audio)->default_value(args.no_audio), "Runs without audio source.")
        ("force-alsa", bpo::bool_switch(&args.force_alsa)->default_value(args.force_alsa),
            "Use ALSA for audio even when PulseAudio runs.")
#if defined(USE_LIBCAMERA_CAPTURE)
        ("sharpness", bpo::value<float>(&args.video.controls.sharpness)->default_value(args.video.controls.sharpness),
            "Adjust the sharpness of the libcamera output in range 0.0 to 15.99")
        ("contrast", bpo::value<float>(&args.video.controls.contrast)->default_value(args.video.controls.contrast),
            "Adjust the contrast of the libcamera output in range 0.0 to 15.99")
        ("brightness", bpo::value<float>(&args.video.controls.brightness)->default_value(args.video.controls.brightness),
            "Adjust the brightness of the libcamera output in range -1.0 to 1.0")
        ("saturation", bpo::value<float>(&args.video.controls.saturation)->default_value(args.video.controls.saturation),
            "Adjust the saturation of the libcamera output in range 0.0 to 15.99")
        ("ev", bpo::value<float>(&args.video.controls.ev)->default_value(args.video.controls.ev),
            "Set the EV (exposure value compensation) in range -10.0 to 10.0")
        ("shutter", bpo::value<std::string>(&args.shutter_)->default_value(args.shutter_),
            "Set manual shutter speed in microseconds (0 = auto)")
        ("gain", bpo::value<float>(&args.video.controls.gain)->default_value(args.video.controls.gain),
            "Set manual analog gain (0 = auto)")
        ("metering", bpo::value<std::string>(&args.ae_metering)->default_value(args.ae_metering),
            "Metering mode: centre, spot, average, custom")
        ("exposure", bpo::value<std::string>(&args.exposure)->default_value(args.exposure),
            "Exposure mode: normal, sport, short, long, custom")
        ("awb", bpo::value<std::string>(&args.awb)->default_value(args.awb),
            "Awb mode: auto, incandescent, tungsten, fluorescent, indoor, daylight, cloudy, custom")
        ("awbgains", bpo::value<std::string>(&args.awbgains)->default_value(args.awbgains),
            "Custom AWB gains as comma-separated Red, Blue values. e.g. '1.2,1.5'")
        ("denoise", bpo::value<std::string>(&args.denoise)->default_value(args.denoise),
            "Denoise mode: off, cdn_off, cdn_fast, cdn_hq, auto")
        ("tuning-file", bpo::value<std::string>(&args.tuning_file)->default_value(args.tuning_file),
			"Name of camera tuning file to use, omit this option for libcamera default behaviour")
        ("autofocus-mode", bpo::value<std::string>(&args.autofocus_mode)->default_value(args.autofocus_mode),
            "Autofocus mode: default, manual, auto, continuous")
        ("autofocus-range", bpo::value<std::string>(&args.af_range)->default_value(args.af_range),
            "Autofocus range: normal, macro, full")
        ("autofocus-speed", bpo::value<std::string>(&args.af_speed)->default_value(args.af_speed),
            "Autofocus speed: normal, fast")
        ("autofocus-window", bpo::value<std::string>(&args.af_window)->default_value(args.af_window),
            "Autofocus window as x,y,width,height. e.g. '0.3,0.3,0.4,0.4'")
        ("lens-position", bpo::value<std::string>(&args.lens_position_)->default_value(args.lens_position_),
            "Set the lens to a particular focus position, \"0\" moves the lens to infinity, or \"default\" for the hyperfocal distance")
#endif
        ("record-type", bpo::value<std::string>(&args.record_type_str)->default_value(args.record_type_str),
            "Recording type: 'video' to record MP4 files, 'snapshot' to save periodic JPEG images, "
            "or 'both' to do both simultaneously.")
        ("record-mode", bpo::value<std::string>(&args.record_mode_str)->default_value(args.record_mode_str),
            "Recording mode: 'background', 'on-demand' (DataChannel controlled), or 'both'.")
        ("record-path", bpo::value<std::string>(&args.recorder.path)->default_value(args.recorder.path),
            "Set the path where background recording video files will be saved. "
            "If the value is empty or unavailable, the background recorder will not start.")
        ("record-ondemand-path", bpo::value<std::string>(&args.record_ondemand_path)->default_value(args.record_ondemand_path),
            "Path for on-demand recordings triggered via DataChannel. "
            "Defaults to ${record-path}/on-demand/ if not set.")
        ("file-duration", bpo::value<int>(&args.recorder.file_duration)->default_value(args.recorder.file_duration),
            "The duration (in seconds) of each video file, or the interval between snapshots.")
        ("jpeg-quality", bpo::value<int>(&args.recorder.jpeg_quality)->default_value(args.recorder.jpeg_quality),
            "Set the quality of the snapshot and thumbnail images in range 0 to 100.")
        ("peer-timeout", bpo::value<int>(&args.peer_timeout)->default_value(args.peer_timeout),
            "The connection timeout (in seconds) after receiving a remote offer")
        ("max-bitrate", bpo::value<int>(&args.max_bitrate)->default_value(args.max_bitrate),
            "Maximum video bitrate of each camera (kbps). 0: 0.08 bpp with adaptive scaling "
            "(~10 Mbps at 1080p60, min. 2.5 Mbps), or 2.5 Mbps with --no-adaptive.")
        ("start-bitrate", bpo::value<int>(&args.start_bitrate)->default_value(args.start_bitrate),
            "Initial bandwidth estimate for each camera (kbps). 0: 1 Mbps with adaptive scaling, or "
            "300 kbps with --no-adaptive, but never below --min-bitrate. Below 500 kbps, sources "
            "above VGA may be downscaled permanently.")
        ("min-bitrate", bpo::value<int>(&args.min_bitrate)->default_value(args.min_bitrate),
            "Floor (in kbps) for the bandwidth estimate and the video bitrate of each camera. "
            "0: WebRTC's default, except on Jetson with --hw-accel and --no-adaptive, where it keeps "
            "the encoder from freezing.")
        ("hw-accel", bpo::bool_switch(&args.hw_accel)->default_value(args.hw_accel),
            "Enable hardware acceleration by sharing DMA buffers between the decoder, "
            "scaler, and encoder to reduce CPU usage.")
        ("no-adaptive", bpo::bool_switch(&args.encoder.no_adaptive)->default_value(args.encoder.no_adaptive),
            "Disable WebRTC's adaptive resolution scaling. When enabled, "
            "the output resolution will remain fixed regardless of network or device conditions.")
        ("scalability-mode", bpo::value<std::string>(&args.encoder.scalability_mode)->default_value(args.encoder.scalability_mode),
            "Temporal layers for the software video encoders, e.g. L1T2 or L1T3. "
            "Not supported with --hw-accel. Empty keeps WebRTC's default (L1T1).")
        ("min-playout-delay-ms", bpo::value<int>(&args.encoder.min_playout_delay_ms)->default_value(args.encoder.min_playout_delay_ms),
            "Lower bound of the playout delay requested from the receiver, in milliseconds. "
            "Clamped to --max-playout-delay-ms; ignored when that is -1.")
        ("max-playout-delay-ms", bpo::value<int>(&args.encoder.max_playout_delay_ms)->default_value(args.encoder.max_playout_delay_ms),
            "Upper bound of the playout delay requested from the receiver via the playout-delay "
            "RTP header extension, in milliseconds. The receiver adapts its jitter buffer "
            "within [min, max]; 0 for both (default) asks it to render as soon as possible. "
            "-1 does not send the extension.")
        ("latency-trace", bpo::bool_switch(&args.latency_trace)->default_value(args.latency_trace),
            "Measure per-frame latency from the sensor timestamp through capture, scaling, "
            "encoding and the handoff to WebRTC, and print p50/p95/max for each stage.")
        ("latency-trace-interval", bpo::value<int>(&args.latency_trace_interval)->default_value(args.latency_trace_interval),
            "How often (in seconds) --latency-trace prints its summary.")
        ("enable-ipc", bpo::bool_switch(&args.enable_ipc)->default_value(args.enable_ipc),
            "Enable IPC over WebRTC DataChannels.")
        ("socket-path", bpo::value<std::string>(&args.socket_path)->default_value(args.socket_path),
            "Unix socket for IPC messages.")
        ("enable-gamepad", bpo::bool_switch(&args.enable_gamepad)->default_value(args.enable_gamepad),
            "Enable browser gamepad input on a Unix socket as newline-delimited JSON. "
            "Implies --enable-ipc.")
        ("gamepad-socket-path", bpo::value<std::string>(&args.gamepad_socket_path)->default_value(args.gamepad_socket_path),
            "Unix socket for gamepad input.")
        ("stun-url", bpo::value<std::string>(&args.stun_url)->default_value(args.stun_url),
            "Set the STUN server URL for WebRTC. e.g. `stun:xxx.xxx.xxx`.")
        ("turn-url", bpo::value<std::string>(&args.turn_url)->default_value(args.turn_url),
            "Set the TURN server URL for WebRTC. e.g. `turn:xxx.xxx.xxx:3478?transport=tcp`.") 
        ("turn-username", bpo::value<std::string>(&args.turn_username)->default_value(args.turn_username),
            "Set the TURN server username for WebRTC authentication.")
        ("turn-password", bpo::value<std::string>(&args.turn_password)->default_value(args.turn_password),
            "Set the TURN server password for WebRTC authentication.")
        ("use-mqtt", bpo::bool_switch(&args.use_mqtt)->default_value(args.use_mqtt),
            "Use MQTT to exchange sdp and ice candidates.")
        ("mqtt-host", bpo::value<std::string>(&args.mqtt.host)->default_value(args.mqtt.host),
            "Set the MQTT server host.")
        ("mqtt-port", bpo::value<int>(&args.mqtt.port)->default_value(args.mqtt.port), "Set the MQTT server port.")
        ("mqtt-tls", bpo::bool_switch(&args.mqtt.tls)->default_value(args.mqtt.tls),
            "Connect to the MQTT server with TLS. Always on for port 8883.")
        ("mqtt-username", bpo::value<std::string>(&args.mqtt.username)->default_value(args.mqtt.username),
            "Set the MQTT server username.")
        ("mqtt-password", bpo::value<std::string>(&args.mqtt.password)->default_value(args.mqtt.password),
            "Set the MQTT server password.")
        ("use-whep", bpo::bool_switch(&args.use_whep)->default_value(args.use_whep),
            "Use WHEP (WebRTC-HTTP Egress Protocol) to exchange SDP and ICE candidates.")
        ("whep-port", bpo::value<uint16_t>(&args.whep.port)->default_value(args.whep.port),
            "Local HTTP server port that serves WHEP signaling.")
        ("use-sfu", bpo::bool_switch(&args.use_sfu)->default_value(args.use_sfu),
            "Publish to an SFU through the server at --sfu-url, for many viewers at once. The "
            "device publishes only while someone watches one of its rooms. Requires --sfu-url, "
            "--sfu-key and --sfu-room.")
        ("sfu-room", bpo::value<std::vector<std::string>>(&args.sfu.rooms),
            "A room this device joins. Viewers watch a room. Give the option once per room, up to "
            "4 rooms. To let people watch only this device, add a room that only this device joins.")
        ("sfu-url", bpo::value<std::string>(&args.sfu.api_url)->default_value(args.sfu.api_url),
            "The SFU server's API URL, e.g. https://api.mazupo.com/sfu.")
        ("sfu-key", bpo::value<std::string>(&args.sfu.api_key)->default_value(args.sfu.api_key),
            "The server's device public key.")
        ("detector-config", bpo::value<std::string>(&args.detector_config_path)->default_value(args.detector_config_path),
            "Path to a YAML file with the model that detects objects, its class names and its settings.")
        ("tracker-config", bpo::value<std::string>(&args.tracker_config_path)->default_value(args.tracker_config_path),
            "Path to NvMOT YAML config file for tracker (e.g. config/tracker_NvDCF.yml or config/tracker_NvDeepSORT.yml).")
        ("config", bpo::value<std::string>()->default_value(""),
            "Path to a YAML configuration file. All CLI options can be specified as YAML keys. "
            "Command-line arguments take priority over values in the config file.");
    // clang-format on

    bpo::variables_map vm;
    YAML::Node yaml;
    try {
        // Store CLI arguments first so they take priority over config file values
        bpo::store(bpo::parse_command_line(argc, argv, opts), vm);

        // Load YAML config file if --config was provided
        const std::string config_path = vm["config"].as<std::string>();
        if (!config_path.empty()) {
            yaml = YAML::LoadFile(config_path);
            if (!yaml.IsMap()) {
                ERROR_PRINT("Config file '%s' must be a YAML mapping.", config_path.c_str());
                exit(1);
            }
            // Values go to boost as is. Its config file parser would cut them at "#".
            // bpo::store will not overwrite keys already set by the CLI above.
            bpo::parsed_options parsed(&opts);
            const auto add = [&](const std::string &key, const YAML::Node &value) {
                bpo::option option(key, {value.as<std::string>()});
                // Unknown keys are skipped.
                option.unregistered = opts.find_nothrow(key, false) == nullptr;
                parsed.options.push_back(std::move(option));
            };
            for (auto it = yaml.begin(); it != yaml.end(); ++it) {
                const auto key = it->first.as<std::string>();
                if (it->second.IsScalar()) {
                    add(key, it->second);
                } else if (it->second.IsSequence()) {
                    // A list gives one value per item, e.g. `sfu-room: [lab, door]`.
                    for (const auto &item : it->second) {
                        if (item.IsScalar()) {
                            add(key, item);
                        }
                    }
                }
            }
            bpo::store(parsed, vm);
        }

        bpo::notify(vm);
    } catch (const YAML::Exception &ex) {
        ERROR_PRINT("Loading config file: %s", ex.what());
        exit(1);
    } catch (const bpo::error &ex) {
        ERROR_PRINT("Parsing arguments: %s", ex.what());
        exit(1);
    }

    if (vm.count("help")) {
        std::ostringstream oss;
        oss << opts;
        printf("%s\n", oss.str().c_str());
        exit(0);
    }

    if (!args.encoder.scalability_mode.empty()) {
        if (!webrtc::ScalabilityModeStringToEnum(args.encoder.scalability_mode)) {
            ERROR_PRINT("Unknown --scalability-mode: %s", args.encoder.scalability_mode.c_str());
            exit(1);
        }
    }

    if (args.uid.empty()) {
        ERROR_PRINT("--uid is required.");
        exit(1);
    }

    // Normalized once here so every consumer can just concatenate a path.
    while (!args.sfu.api_url.empty() && args.sfu.api_url.back() == '/') {
        args.sfu.api_url.pop_back();
    }

    if (args.sfu.api_url.empty()) {
        if (!args.sfu.api_key.empty()) {
            ERROR_PRINT("--sfu-key needs --sfu-url.");
            exit(1);
        }
    } else {
        if (args.sfu.api_url.rfind("https://", 0) != 0 &&
            args.sfu.api_url.rfind("http://", 0) != 0) {
            ERROR_PRINT("--sfu-url must be a full url, e.g. https://api.mazupo.com/sfu.");
            exit(1);
        }
        if (args.sfu.api_key.empty()) {
            ERROR_PRINT("--sfu-key is required when --sfu-url is specified.");
            exit(1);
        }
    }

    if (args.use_sfu) {
        if (args.sfu.api_url.empty()) {
            ERROR_PRINT("--sfu-url is required when --use-sfu is specified.");
            exit(1);
        }
        if (!IsSfuId(args.uid)) {
            ERROR_PRINT("With --use-sfu, --uid must be 1 to 64 letters, digits, '.', '_' "
                        "or '-', and start with a letter or digit.");
            exit(1);
        }
        std::vector<std::string> rooms;
        for (const auto &room : args.sfu.rooms) {
            if (!IsSfuId(room)) {
                ERROR_PRINT("Invalid --sfu-room \"%s\": use 1 to 64 letters, digits, '.', "
                            "'_' or '-', and start with a letter or digit.",
                            room.c_str());
                exit(1);
            }
            if (std::find(rooms.begin(), rooms.end(), room) == rooms.end()) {
                rooms.push_back(room);
            }
        }
        if (rooms.empty()) {
            ERROR_PRINT("--sfu-room is required when --use-sfu is specified.");
            exit(1);
        }
        if (rooms.size() > kMaxSfuRooms) {
            ERROR_PRINT("A device can join up to %zu rooms; got %zu --sfu-room options.",
                        kMaxSfuRooms, rooms.size());
            exit(1);
        }
        args.sfu.rooms = rooms;
    }

    if (args.use_mqtt) {
        if (args.mqtt.host.empty()) {
            ERROR_PRINT("--mqtt-host is required when --use-mqtt is specified.");
            exit(1);
        }
    }

    if (!args.stun_url.empty() && args.stun_url.substr(0, 4) != "stun") {
        INFO_PRINT("Stun url should not be empty and start with \"stun:\"");
        exit(1);
    }

    if (!args.turn_url.empty() && args.turn_url.substr(0, 4) != "turn") {
        INFO_PRINT("Turn url should start with \"turn:\"");
        exit(1);
    }

    if (!args.recorder.path.empty()) {
        if (args.recorder.path.front() != '/') {
            INFO_PRINT("The file path needs to start with a \"/\" character");
            exit(1);
        }
        if (args.recorder.path.back() != '/') {
            args.recorder.path += '/';
        }
    }

#if defined(USE_LIBCAMERA_CAPTURE)
    if (args.tuning_file != "-") {
        setenv("LIBCAMERA_RPI_TUNING_FILE", args.tuning_file.c_str(), 1);
    }
#endif

    if (args.enable_gamepad) {
        args.enable_ipc = true;
    }

    args.recorder.jpeg_quality = std::clamp(args.recorder.jpeg_quality, 0, 100);
    args.latency_trace_interval = std::clamp(args.latency_trace_interval, 1, 3600);
    if (args.encoder.max_playout_delay_ms >= 0) {
        args.encoder.max_playout_delay_ms =
            std::clamp(args.encoder.max_playout_delay_ms, 0,
                       static_cast<int>(webrtc::VideoPlayoutDelay::kMax.ms()));
        args.encoder.min_playout_delay_ms =
            std::clamp(args.encoder.min_playout_delay_ms, 0, args.encoder.max_playout_delay_ms);
    }

    args.recorder.type = ParseEnum(record_type_table, args.record_type_str);
    args.record_mode = ParseEnum(record_mode_table, args.record_mode_str);

    // Resolve on-demand path fallback
    if (args.record_mode != RecordMode::Background && args.record_ondemand_path.empty() &&
        !args.recorder.path.empty()) {
        args.record_ondemand_path = args.recorder.path + "on-demand/";
    }
    if (!args.record_ondemand_path.empty() && args.record_ondemand_path.back() != '/') {
        args.record_ondemand_path += '/';
    }

    CopySharedOptions(args);

    if (yaml.IsMap() && yaml["cameras"].IsSequence()) {
        args.cameras = ParseCameras(yaml["cameras"], args);
    }
    if (args.cameras.empty()) {
        ParseCamera(args, args.encoder.no_adaptive);
        args.cameras = {args};
    }
    for (const auto &camera : args.cameras) {
        args.encoder.max_bitrate = std::max(args.encoder.max_bitrate, camera.max_bitrate);
        args.encoder.fps = std::max(args.encoder.fps, camera.video.fps);
    }
}

void Parser::CopySharedOptions(AppConfig &args) {
    args.video.fps = args.fps;
    args.video.hw_accel = args.hw_accel;
    args.encoder.hw_accel = args.hw_accel;
    args.recorder.hw_accel = args.hw_accel;
    args.mqtt.uid = args.uid;
    args.sfu.uid = args.uid;
    args.sfu.no_audio = args.no_audio;
}

void Parser::ParseDevice(CameraConfig &args) {
    args.video.camera = args.camera;
    if (args.camera.rfind("rtsp://", 0) == 0 || args.camera.rfind("rtsps://", 0) == 0) {
        args.camera_source = CameraSource::Rtsp;
        return;
    }

    size_t pos = args.camera.find(':');
    if (pos == std::string::npos) {
        throw std::runtime_error("Invalid camera string: " + args.camera +
                                 ". Expected format: libcamera:<id> or v4l2:<id>");
    }

    std::string prefix = args.camera.substr(0, pos);
    std::string id = args.camera.substr(pos + 1);

    try {
        args.video.camera_id = std::stoi(id);
    } catch (const std::exception &e) {
        throw std::runtime_error("Invalid camera ID: " + id);
    }

    if (prefix == "libcamera") {
#if defined(USE_LIBCAMERA_CAPTURE)
        args.camera_source = CameraSource::LibCamera;
        args.video.format = V4L2_PIX_FMT_YUV420;
        INFO_PRINT("Using libcamera, ID: %d", args.video.camera_id);
#elif defined(JETSON_PLATFORM)
        throw std::runtime_error("Jetson does not support libcamera. Use v4l2:<id> instead.");
#else
        throw std::runtime_error("libcamera is not supported on this platform.");
#endif

    } else if (prefix == "libargus") {
#if defined(USE_LIBARGUS_CAPTURE)
        args.camera_source = CameraSource::LibArgus;
        args.video.format = V4L2_PIX_FMT_NV12;
#elif defined(RPI_PLATFORM)
        throw std::runtime_error("Raspberry Pi does not support libargus. Use v4l2:<id> instead.");
#else
        throw std::runtime_error("libargus is not supported on this platform.");
#endif
    } else if (prefix == "v4l2") {
        args.camera_source = CameraSource::V4L2;
        args.video.format = ParseEnum(v4l2_fmt_table, args.v4l2_format);
        INFO_PRINT("Using V4L2, ID: %d", args.video.camera_id);
        INFO_PRINT("V4L2 format: %s", args.v4l2_format.c_str());

    } else {
        throw std::runtime_error("Unknown camera type: " + prefix +
                                 ". Expected 'libcamera', 'libargus', 'v4l2' or an rtsp:// URL");
    }
}
