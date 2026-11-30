#include "capturer/pa_capturer.h"

#include <chrono>
#include <thread>
#include <unistd.h>

#include <pulse/error.h>

#include "common/logging.h"

std::shared_ptr<AudioCapturer> PaCapturer::Create(AudioCaptureConfig config) {
    auto ptr = std::make_shared<PaCapturer>(config);
    if (!ptr->CreateFloat32Source()) {
        return nullptr;
    }
    ptr->StartCapture();
    return ptr;
}

bool PaCapturer::ServerRunning(AudioCaptureConfig config) {
    pa_sample_spec ss;
    ss.format = PA_SAMPLE_FLOAT32LE;
    ss.channels = config.channels;
    ss.rate = config.sample_rate;
    // An installed server may still be starting, as at boot.
    const bool installed =
        access("/usr/bin/pulseaudio", X_OK) == 0 || access("/usr/bin/pipewire-pulse", X_OK) == 0;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(installed ? 5 : 0);
    int error = 0;
    while (true) {
        pa_simple *probe = pa_simple_new(nullptr, "Microphone", PA_STREAM_RECORD, nullptr, "probe",
                                         &ss, nullptr, nullptr, &error);
        if (probe) {
            pa_simple_free(probe);
            return true;
        }
        if (error != PA_ERR_CONNECTIONREFUSED || std::chrono::steady_clock::now() >= deadline) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    if (error == PA_ERR_CONNECTIONREFUSED || error == PA_ERR_INVALIDSERVER) {
        INFO_PRINT("No PulseAudio server: %s", pa_strerror(error));
        return false;
    }
    // Other errors, such as access denied, come from a server that runs.
    ERROR_PRINT("PulseAudio: %s", pa_strerror(error));
    return true;
}

PaCapturer::PaCapturer(AudioCaptureConfig config)
    : AudioCapturer(config.channels, config.sample_rate),
      src(nullptr) {}

PaCapturer::~PaCapturer() {
    worker_.reset();
    if (src) {
        pa_simple_free(src);
    }
}

bool PaCapturer::CreateFloat32Source() {
    int error;
    pa_sample_spec ss;
    ss.format = PA_SAMPLE_FLOAT32LE;
    ss.channels = channels_;
    ss.rate = sample_rate_;

    // Set fragsize so the PulseAudio server delivers data in exact 10ms fragments.
    const uint32_t frag_bytes = static_cast<uint32_t>(
        static_cast<size_t>(frames_per_chunk()) * static_cast<size_t>(channels_) * sizeof(float));
    pa_buffer_attr attr{};
    attr.maxlength = static_cast<uint32_t>(-1);
    attr.fragsize = frag_bytes;
    attr.tlength = static_cast<uint32_t>(-1);
    attr.prebuf = static_cast<uint32_t>(-1);
    attr.minreq = static_cast<uint32_t>(-1);

    src = pa_simple_new(nullptr, "Microphone", PA_STREAM_RECORD, nullptr, "record", &ss, nullptr,
                        &attr, &error);
    if (!src) {
        ERROR_PRINT("%s", pa_strerror(error));
        return false;
    }

    // Pre-allocate the capture buffer for exactly 10ms of stereo float32 audio.
    const size_t n_samples =
        static_cast<size_t>(frames_per_chunk()) * static_cast<size_t>(channels_);
    capture_buf_.resize(n_samples);

    INFO_PRINT("PulseAudio capture format: FLOAT32LE, %d channels, %d Hz", channels_, sample_rate_);

    return true;
}

void PaCapturer::CaptureSamples() {
    if (!src) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return;
    }

    int error;
    // Read exactly 10ms of audio per call so all consumers (WebRTC, recorder)
    const size_t n_frames = static_cast<size_t>(frames_per_chunk());
    const size_t n_samples = n_frames * static_cast<size_t>(channels_); // interleaved float32 count

    if (pa_simple_read(src, capture_buf_.data(), capture_buf_.size() * sizeof(float), &error) < 0) {
        ERROR_PRINT("pa_simple_read() failed: %s", pa_strerror(error));
        pa_simple_free(src);
        src = nullptr;
        return;
    }

    shared_buffer_ = {.start = reinterpret_cast<uint8_t *>(capture_buf_.data()),
                      .length = static_cast<unsigned int>(n_samples),
                      .channels = static_cast<unsigned int>(channels_)};
    subject_.Next(shared_buffer_);
}

void PaCapturer::StartCapture() {
    worker_ = std::make_unique<Worker>("PaCapture", [this]() {
        CaptureSamples();
    });
    worker_->Run();
}
