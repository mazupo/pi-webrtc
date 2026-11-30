#ifndef ALSA_CAPTURER_H_
#define ALSA_CAPTURER_H_

#include <alsa/asoundlib.h>

#include <cstdint>
#include <vector>

#include "capturer/audio_capturer.h"
#include "capturer/capture_config.h"

class AlsaCapturer : public AudioCapturer {
  public:
    static std::shared_ptr<AudioCapturer> Create(AudioCaptureConfig config);

    AlsaCapturer(AudioCaptureConfig config);
    ~AlsaCapturer();

  protected:
    void StartCapture() override;

  private:
    enum class SampleFormat {
        Float32,
        S32,
        S16,
    };

    snd_pcm_t *pcm_handle_;
    SampleFormat sample_format_ = SampleFormat::Float32;
    std::vector<uint8_t> raw_capture_buffer_;
    std::vector<float> float_capture_buffer_;
    // Frames read so far into the 10 ms chunk.
    size_t frames_filled_ = 0;

    bool CreateFloat32Source(bool quiet = false);
    size_t BytesPerFrame() const;
    void CaptureSamples();
};

#endif
