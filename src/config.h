#ifndef CONFIG_H_
#define CONFIG_H_

#include <string>
#include <vector>

#include "capturer/capture_config.h"
#include "codecs/rtc_encoder_config.h"
#include "recorder/recorder_config.h"
#include "signaling/signaling_config.h"

enum RecordMode {
    Background = 0,
    OnDemand = 1,
};

enum class CameraSource {
    LibCamera,
    LibArgus,
    V4L2,
    Rtsp,
};

// What each camera in the `cameras:` list can set.
struct CameraConfig {
    std::string alias = ""; // empty without the list
    bool enable_webrtc = true;
    bool enable_record = true;
    bool enable_detect = true;

    // video input
    CameraSource camera_source = CameraSource::LibCamera;
    std::string camera = "libcamera:0";
    std::string v4l2_format = "i420";

    // which capture stream each consumer reads from: "main" or "sub"
    std::string record_source = "main";
    std::string webrtc_source = "main";

    // libcamera control options, parsed into video.controls
    std::string shutter_ = "0";
    std::string ae_metering = "centre";
    std::string exposure = "normal";
    std::string awb = "auto";
    std::string autofocus_mode = "default";
    std::string awbgains = "0,0";
    std::string denoise = "auto";
    std::string af_range = "normal";
    std::string af_speed = "normal";
    std::string af_window = "0,0,0,0";
    std::string lens_position_ = "";

    std::string record_ondemand_path = "";

    // object detection and tracking
    std::string detector_config_path = "";
    std::string tracker_config_path = "";

    // video sender, in kbps; 0 leaves WebRTC's own default in place
    int min_bitrate = 0;
    int start_bitrate = 0;
    int max_bitrate = 0;

    VideoCaptureConfig video;
    RecorderConfig recorder;
};

// The process options. The inherited ones are the defaults for every camera.
struct AppConfig : CameraConfig {
    std::vector<CameraConfig> cameras; // never empty after parsing

    // shared by several modules; the parser copies them into each module config
    int fps = 30;
    bool hw_accel = false;
    std::string uid = "";
    bool enable_ipc = false;
    bool no_audio = false;

    // audio
    bool force_alsa = false;

    // libcamera
    std::string tuning_file = "-";

    // recording
    std::string record_type_str = "both";
    std::string record_mode_str = "both";
    int record_mode = -1;

    // ipc
    std::string socket_path = "/tmp/pi-webrtc-ipc.sock";
    bool enable_gamepad = false;
    std::string gamepad_socket_path = "/tmp/pi-webrtc-gamepad.sock";

    // webrtc
    int peer_timeout = 60;
    bool latency_trace = false;
    int latency_trace_interval = 5;
    std::string stun_url = "stun:stun.l.google.com:19302";
    std::string turn_url = "";
    std::string turn_username = "";
    std::string turn_password = "";

    // signaling; each service's own settings are in mqtt, whep and sfu
    bool use_mqtt = false;
    bool use_whep = false;
    bool use_sfu = false;

    // settings handed to each module
    AudioCaptureConfig audio;
    RtcEncoderConfig encoder;
    MqttConfig mqtt;
    WhepConfig whep;
    SfuConfig sfu;
};

#endif // CONFIG_H_
