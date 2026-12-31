#include "capturer/alsa_capturer.h"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <limits>
#include <thread>

#include "common/logging.h"

namespace {

bool SetParams(snd_pcm_t *pcm, snd_pcm_format_t format, int channels, int sample_rate) {
    unsigned int period_us = AudioCapturer::kChunkDurationMs * 1000;
    // Several dsnoop periods, which are always 21 ms.
    unsigned int buffer_us = 200000;
    snd_pcm_hw_params_t *params;
    snd_pcm_hw_params_alloca(&params);
    return snd_pcm_hw_params_any(pcm, params) >= 0 &&
           snd_pcm_hw_params_set_access(pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED) >= 0 &&
           snd_pcm_hw_params_set_format(pcm, params, format) >= 0 &&
           snd_pcm_hw_params_set_channels(pcm, params, channels) >= 0 &&
           snd_pcm_hw_params_set_rate(pcm, params, sample_rate, 0) >= 0 &&
           snd_pcm_hw_params_set_period_time_near(pcm, params, &period_us, nullptr) >= 0 &&
           snd_pcm_hw_params_set_buffer_time_near(pcm, params, &buffer_us, nullptr) >= 0 &&
           snd_pcm_hw_params(pcm, params) >= 0;
}

// Scales integer samples to [-1, 1).
template <typename T> void ToFloat(const std::vector<uint8_t> &raw, std::vector<float> &samples) {
    constexpr float scale = -1.0f / static_cast<float>(std::numeric_limits<T>::min());
    for (size_t i = 0; i < samples.size(); ++i) {
        T value;
        std::memcpy(&value, raw.data() + i * sizeof(T), sizeof(T));
        samples[i] = static_cast<float>(value) * scale;
    }
}

} // namespace

std::shared_ptr<AudioCapturer> AlsaCapturer::Create(AudioCaptureConfig config) {
    auto ptr = std::make_shared<AlsaCapturer>(config);
    if (!ptr->CreateFloat32Source()) {
        return nullptr;
    }
    ptr->StartCapture();
    return ptr;
}

AlsaCapturer::AlsaCapturer(AudioCaptureConfig config)
    : AudioCapturer(config.channels, config.sample_rate),
      pcm_handle_(nullptr) {}

AlsaCapturer::~AlsaCapturer() {
    worker_.reset();
    if (pcm_handle_) {
        snd_pcm_close(pcm_handle_);
        pcm_handle_ = nullptr;
    }
}

bool AlsaCapturer::CreateFloat32Source(bool quiet) {
    int ret = snd_pcm_open(&pcm_handle_, "default", SND_PCM_STREAM_CAPTURE, 0);
    if (ret < 0) {
        if (!quiet) {
            ERROR_PRINT("ALSA open failed: %s", snd_strerror(ret));
        }
        pcm_handle_ = nullptr;
        return false;
    }

    for (auto format : {SND_PCM_FORMAT_FLOAT_LE, SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_S16_LE}) {
        if (!SetParams(pcm_handle_, format, channels_, sample_rate_)) {
            continue;
        }
        INFO_PRINT("ALSA capture format: %s", snd_pcm_format_name(format));
        sample_format_ = format;
        // 10 ms, in the widest format.
        raw_capture_buffer_.resize(samples_per_chunk() * sizeof(float));
        float_capture_buffer_.resize(samples_per_chunk());
        return true;
    }

    if (!quiet) {
        ERROR_PRINT("ALSA set params failed for FLOAT_LE/S32_LE/S16_LE");
    }
    snd_pcm_close(pcm_handle_);
    pcm_handle_ = nullptr;
    return false;
}

void AlsaCapturer::CaptureSamples() {
    if (!pcm_handle_) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (CreateFloat32Source(true)) {
            INFO_PRINT("ALSA capture is back.");
        }
        return;
    }

    const size_t frames_per_buffer = static_cast<size_t>(frames_per_chunk()); // 10ms

    // A short read, as before an overrun, is filled by the next one.
    const auto frames_read = snd_pcm_readi(pcm_handle_,
                                           raw_capture_buffer_.data() +
                                               snd_pcm_frames_to_bytes(pcm_handle_, frames_filled_),
                                           frames_per_buffer - frames_filled_);
    if (frames_read == -EAGAIN) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return;
    }
    if (frames_read < 0) {
        frames_filled_ = 0;
        const int error = static_cast<int>(frames_read);
        // An overrun or a suspend recovers in place.
        if (snd_pcm_recover(pcm_handle_, error, 1) == 0) {
            if (int overruns = overruns_.Add()) {
                WARN_PRINT("ALSA lost some sound %d times. The last one: %s.", overruns,
                           snd_strerror(error));
            }
            return;
        }
        // Such as an unplugged USB microphone.
        ERROR_PRINT("ALSA read failed: %s. Trying to reopen it every second.", snd_strerror(error));
        snd_pcm_close(pcm_handle_);
        pcm_handle_ = nullptr;
        return;
    }

    frames_filled_ += static_cast<size_t>(frames_read);
    if (frames_filled_ < frames_per_buffer) {
        return;
    }
    frames_filled_ = 0;

    if (sample_format_ == SND_PCM_FORMAT_FLOAT_LE) {
        std::memcpy(float_capture_buffer_.data(), raw_capture_buffer_.data(),
                    raw_capture_buffer_.size());
    } else if (sample_format_ == SND_PCM_FORMAT_S32_LE) {
        ToFloat<int32_t>(raw_capture_buffer_, float_capture_buffer_);
    } else {
        ToFloat<int16_t>(raw_capture_buffer_, float_capture_buffer_);
    }
    Publish(float_capture_buffer_);
}

void AlsaCapturer::StartCapture() {
    worker_ = std::make_unique<Worker>("AlsaCapture", [this]() {
        CaptureSamples();
    });
    worker_->Run();
}
