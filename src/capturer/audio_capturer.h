#ifndef AUDIO_CAPTURER_H_
#define AUDIO_CAPTURER_H_

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

#include "common/subject.h"
#include "common/worker.h"

struct AudioBuffer {
    const float *start;  // interleaved
    unsigned int length; // samples of all channels
    unsigned int channels;
};

class AudioCapturer {
  public:
    virtual ~AudioCapturer() = default;

    static constexpr int kChunkDurationMs = 10;

    int channels() const { return channels_; }
    int sample_rate() const { return sample_rate_; }
    int frames_per_chunk() const { return sample_rate_ * kChunkDurationMs / 1000; }
    size_t samples_per_chunk() const {
        return static_cast<size_t>(frames_per_chunk()) * static_cast<size_t>(channels_);
    }
    Subscription Subscribe(Subject<AudioBuffer>::Callback callback) {
        return subject_.Subscribe(std::move(callback));
    }

  protected:
    AudioCapturer(int channels, int sample_rate)
        : channels_(channels),
          sample_rate_(sample_rate) {}
    virtual void StartCapture() = 0;
    void Publish(const std::vector<float> &samples) {
        subject_.Next({.start = samples.data(),
                       .length = static_cast<unsigned int>(samples.size()),
                       .channels = static_cast<unsigned int>(channels_)});
    }

    int channels_;
    int sample_rate_;
    Subject<AudioBuffer> subject_;
    std::unique_ptr<Worker> worker_;
};

#endif
