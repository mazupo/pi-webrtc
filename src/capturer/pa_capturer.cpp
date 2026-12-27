#include "capturer/pa_capturer.h"

#include <chrono>
#include <thread>
#include <unistd.h>

#include <pulse/error.h>

#include "common/logging.h"

namespace {

pa_sample_spec Float32Spec(int channels, int sample_rate) {
    pa_sample_spec spec;
    spec.format = PA_SAMPLE_FLOAT32LE;
    spec.channels = channels;
    spec.rate = sample_rate;
    return spec;
}

} // namespace

std::shared_ptr<AudioCapturer> PaCapturer::Create(AudioCaptureConfig config) {
    auto ptr = std::make_shared<PaCapturer>(config);
    if (!ptr->CreateFloat32Source()) {
        return nullptr;
    }
    ptr->StartCapture();
    return ptr;
}

bool PaCapturer::ServerRunning(AudioCaptureConfig config) {
    const pa_sample_spec ss = Float32Spec(config.channels, config.sample_rate);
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
    const pa_sample_spec ss = Float32Spec(channels_, sample_rate_);
    capture_buf_.resize(samples_per_chunk());

    // Set fragsize so the PulseAudio server delivers data in exact 10ms fragments.
    pa_buffer_attr attr{};
    attr.maxlength = static_cast<uint32_t>(-1);
    attr.fragsize = static_cast<uint32_t>(capture_buf_.size() * sizeof(float));
    attr.tlength = static_cast<uint32_t>(-1);
    attr.prebuf = static_cast<uint32_t>(-1);
    attr.minreq = static_cast<uint32_t>(-1);

    src = pa_simple_new(nullptr, "Microphone", PA_STREAM_RECORD, nullptr, "record", &ss, nullptr,
                        &attr, &error);
    if (!src) {
        ERROR_PRINT("%s", pa_strerror(error));
        return false;
    }

    INFO_PRINT("PulseAudio capture format: FLOAT32LE, %d channels, %d Hz", channels_, sample_rate_);

    return true;
}

void PaCapturer::CaptureSamples() {
    if (!src) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return;
    }

    int error;
    if (pa_simple_read(src, capture_buf_.data(), capture_buf_.size() * sizeof(float), &error) < 0) {
        ERROR_PRINT("pa_simple_read() failed: %s", pa_strerror(error));
        pa_simple_free(src);
        src = nullptr;
        return;
    }

    Publish(capture_buf_);
}

void PaCapturer::StartCapture() {
    worker_ = std::make_unique<Worker>("PaCapture", [this]() {
        CaptureSamples();
    });
    worker_->Run();
}
