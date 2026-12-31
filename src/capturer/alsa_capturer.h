#ifndef ALSA_CAPTURER_H_
#define ALSA_CAPTURER_H_

#include <alsa/asoundlib.h>

#include <cstdint>
#include <vector>

#include "capturer/audio_capturer.h"
#include "capturer/capture_config.h"
#include "common/drop_counter.h"

class AlsaCapturer : public AudioCapturer {
  public:
    static std::shared_ptr<AudioCapturer> Create(AudioCaptureConfig config);

    AlsaCapturer(AudioCaptureConfig config);
    ~AlsaCapturer();

  protected:
    void StartCapture() override;

  private:
    snd_pcm_t *pcm_handle_;
    snd_pcm_format_t sample_format_ = SND_PCM_FORMAT_FLOAT_LE;
    std::vector<uint8_t> raw_capture_buffer_;
    std::vector<float> float_capture_buffer_;
    // Frames read so far into the 10 ms chunk.
    size_t frames_filled_ = 0;
    DropCounter overruns_;

    bool CreateFloat32Source(bool quiet = false);
    void CaptureSamples();
};

#endif
