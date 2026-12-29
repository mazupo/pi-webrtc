#ifndef VIDEO_CAPTURER_H_
#define VIDEO_CAPTURER_H_

#include <chrono>
#include <memory>
#include <string>

#include "capturer/frame_source.h"
#include "common/drop_counter.h"
#include "common/stoppable_wait.h"
#include "common/worker.h"

// A camera or stream on its own thread. It opens again after it fails, so the others keep running.
class VideoCapturer : public FrameSource {
  public:
    virtual bool SetControls(int key, double value) { return false; };

  protected:
    // How long an encoder may still read the last frames.
    static constexpr auto kLastFrames = std::chrono::milliseconds(500);

    const std::string name_; // for the log, e.g. /dev/video0
    StoppableWait wait_;

    explicit VideoCapturer(std::string name,
                           std::chrono::seconds retry_interval = std::chrono::seconds(5));

    // Throws if the camera cannot be used now.
    virtual void Open() = 0;
    // One step while the camera is open. False if it is lost.
    virtual bool Capture() = 0;
    // Also after a failed Open().
    virtual void Close() = 0;

    void Start();
    // First in every destructor, because the thread uses the subclass.
    void Stop();
    // Always false, for Capture() to return.
    bool Lost(const std::string &reason);

  private:
    std::chrono::seconds retry_interval_;
    DropCounter failed_opens_;
    std::unique_ptr<Worker> worker_;

    void KeepOpen();
};

#endif
