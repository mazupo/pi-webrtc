#include "libargus_capturer.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <tuple>

#include <Argus/EGLImage.h>
#include <EGL/egl.h>

#include "common/latency_tracer.h"
#include "common/logging.h"

namespace {

constexpr uint64_t kAcquireTimeoutNs = 200'000'000;
constexpr uint64_t kIdleTimeoutNs = 3'000'000'000;
// 6 s, as the sensor may need seconds to start.
constexpr int kMaxFailures = 30;

std::mutex open_mutex; // cameras open one at a time

// Argus has one provider per process, so all cameras share it.
std::shared_ptr<Argus::UniqueObj<Argus::CameraProvider>> SharedCameraProvider() {
    static std::weak_ptr<Argus::UniqueObj<Argus::CameraProvider>> shared;
    auto provider = shared.lock();
    if (!provider) {
        provider = std::make_shared<Argus::UniqueObj<Argus::CameraProvider>>(
            Argus::CameraProvider::create());
        shared = provider;
    }
    return provider;
}

EGLDisplay GetEglDisplay() {
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY) {
        ERROR_PRINT("Cannot get an EGL display for the buffer stream");
        return EGL_NO_DISPLAY;
    }
    if (eglInitialize(dpy, nullptr, nullptr) != EGL_TRUE) {
        ERROR_PRINT("Failed to initialize the EGL display");
        return EGL_NO_DISPLAY;
    }

    const char *vendor = eglQueryString(dpy, EGL_VENDOR);
    INFO_PRINT("EGL vendor: %s", vendor ? vendor : "unknown");
    return dpy;
}

int MaxFps(Argus::SensorMode *mode) {
    auto imode = Argus::interface_cast<Argus::ISensorMode>(mode);
    return static_cast<int>(std::lround(1e9 / imode->getFrameDurationRange().min()));
}

Argus::SensorMode *FindBestSensorMode(Argus::CameraDevice *camera, int req_width, int req_height,
                                      int req_fps) {
    auto icamera_properties = Argus::interface_cast<Argus::ICameraProperties>(camera);
    std::vector<Argus::SensorMode *> sensor_modes;
    icamera_properties->getAllSensorModes(&sensor_modes);

    auto rank = [&](Argus::SensorMode *mode) {
        const auto size = Argus::interface_cast<Argus::ISensorMode>(mode)->getResolution();
        const int width = size.width();
        const int height = size.height();
        const int area = width * height;
        const int fps = std::min(MaxFps(mode), req_fps);
        // Argus stretches a mode of another shape.
        const bool same_shape =
            std::abs(1.0 * width / height - 1.0 * req_width / req_height) < 0.05;
        const bool covers = width >= req_width && height >= req_height;
        return covers ? std::tuple(true, fps, same_shape, -area)
                      : std::tuple(false, area, same_shape, fps);
    };

    Argus::SensorMode *best = nullptr;
    for (auto mode : sensor_modes) {
        if (!best || rank(mode) > rank(best)) {
            best = mode;
        }
    }
    return best;
}

} // namespace

std::shared_ptr<LibargusCapturer> LibargusCapturer::Create(VideoCaptureConfig config) {
    auto ptr = std::make_shared<LibargusCapturer>(config);
    ptr->Start();
    return ptr;
}

LibargusCapturer::LibargusCapturer(VideoCaptureConfig config)
    : VideoCapturer(config, config.camera, config.num_streams),
      config_(config) {}

LibargusCapturer::~LibargusCapturer() { Stop(); }

void LibargusCapturer::Open() {
    std::lock_guard<std::mutex> lock(open_mutex);
    camera_provider_ = SharedCameraProvider();
    InitStreams();
    failures_ = 0;

    auto session = Argus::interface_cast<Argus::ICaptureSession>(capture_session_);
    if (session->repeat(request_.get()) != Argus::STATUS_OK) {
        throw std::runtime_error("failed to start repeat");
    }
}

// Argus fills all streams at the same time.
bool LibargusCapturer::Capture() {
    for (int i = 0; i < num_streams_; i++) {
        if (!CaptureStream(StreamAt(i))) {
            return failures_ < kMaxFailures || Lost("it gives no frames");
        }
    }
    failures_ = 0;
    return true;
}

void LibargusCapturer::Close() {
    if (auto session = Argus::interface_cast<Argus::ICaptureSession>(capture_session_)) {
        session->stopRepeat();
        session->waitForIdle(kIdleTimeoutNs);
    }
    if (returns_) {
        std::lock_guard<std::mutex> lock(returns_->mutex);
        returns_->open = false;
    }
    ClearFrames();
    for (auto &buffers : buffers_) {
        for (auto &buffer : buffers) {
            buffer.argus_buffer.reset();
        }
    }
    output_streams_.clear();
    request_.reset();
    capture_session_.reset();
    std::lock_guard<std::mutex> lock(open_mutex);
    camera_provider_.reset();
}

void LibargusCapturer::InitStreams() {
    auto icamera_provider = Argus::interface_cast<Argus::ICameraProvider>(*camera_provider_);
    if (!icamera_provider) {
        throw std::runtime_error("failed to create CameraProvider");
    }
    INFO_PRINT("Argus Version: %s", icamera_provider->getVersion().c_str());

    std::vector<Argus::CameraDevice *> camera_devices;
    if (icamera_provider->getCameraDevices(&camera_devices) != Argus::STATUS_OK ||
        camera_devices.empty()) {
        throw std::runtime_error("no cameras available");
    }
    if (camera_devices.size() <= static_cast<size_t>(config_.camera_id)) {
        throw std::runtime_error("camera device " + std::to_string(config_.camera_id) +
                                 " requested but only " + std::to_string(camera_devices.size()) +
                                 " available");
    }

    auto *camera = camera_devices[config_.camera_id];
    capture_session_.reset(icamera_provider->createCaptureSession(camera));
    auto session = Argus::interface_cast<Argus::ICaptureSession>(capture_session_);
    if (!session) {
        throw std::runtime_error("failed to get ICaptureSession");
    }

    Argus::UniqueObj<Argus::OutputStreamSettings> stream_settings(
        session->createOutputStreamSettings(Argus::STREAM_TYPE_BUFFER));
    auto istream_settings =
        Argus::interface_cast<Argus::IBufferOutputStreamSettings>(stream_settings);
    if (!istream_settings) {
        throw std::runtime_error("failed to get IBufferOutputStreamSettings");
    }

    istream_settings->setBufferType(Argus::BUFFER_TYPE_EGL_IMAGE);
    istream_settings->setMetadataEnable(true);

    // A new one, as old frames may still hold buffers of the last streams.
    returns_ = std::make_shared<Returns>();
    output_streams_.resize(num_streams_);
    for (int i = 0; i < num_streams_; i++) {
        output_streams_[i].reset(session->createOutputStream(stream_settings.get()));
        if (!output_streams_[i]) {
            throw std::runtime_error("failed to create Argus buffer output stream");
        }
        PrepareBuffers(i);
    }

    request_ = Argus::UniqueObj<Argus::Request>(session->createRequest());
    auto irequest = Argus::interface_cast<Argus::IRequest>(request_);
    for (int i = 0; i < num_streams_; i++) {
        irequest->enableOutputStream(output_streams_[i].get());
        auto irequest_stream_settings = Argus::interface_cast<Argus::IStreamSettings>(
            irequest->getStreamSettings(output_streams_[i].get()));
        if (!irequest_stream_settings) {
            throw std::runtime_error("failed to get IStreamSettings");
        }
        irequest_stream_settings->setPostProcessingEnable(true);
    }

    if (auto iac = Argus::interface_cast<Argus::IAutoControlSettings>(
            irequest->getAutoControlSettings())) {
        iac->setIspDigitalGainRange(Argus::Range<float>(1.0f, 1.2f));
    }

    auto isource_settings =
        Argus::interface_cast<Argus::ISourceSettings>(irequest->getSourceSettings());
    if (!isource_settings) {
        throw std::runtime_error("failed to get ISourceSettings");
    }
    auto mode = FindBestSensorMode(camera, config_.width, config_.height, config_.fps);
    if (!mode) {
        throw std::runtime_error("the camera has no sensor modes");
    }
    fps_ = std::min(MaxFps(mode), config_.fps);
    if (fps_ < config_.fps) {
        WARN_PRINT("%s gives %d fps at %dx%d, not %d.", name_.c_str(), fps_.load(), config_.width,
                   config_.height, config_.fps);
    }
    isource_settings->setSensorMode(mode);
    isource_settings->setFrameDurationRange(
        Argus::Range<uint64_t>(static_cast<uint64_t>(1e9 / config_.fps)));
    float max_gain = (config_.controls.gain > 0.0f) ? config_.controls.gain : 8.0f;
    isource_settings->setGainRange(Argus::Range<float>(1.0f, max_gain));
}

void LibargusCapturer::PrepareBuffers(int stream_idx) {
    auto stream = Argus::interface_cast<Argus::IBufferOutputStream>(output_streams_[stream_idx]);
    if (!stream) {
        throw std::runtime_error("failed to get IBufferOutputStream");
    }

    EGLDisplay egl_display = GetEglDisplay();
    if (egl_display == EGL_NO_DISPLAY) {
        throw std::runtime_error("no EGL display");
    }

    Argus::UniqueObj<Argus::BufferSettings> buffer_settings(stream->createBufferSettings());
    auto ibuffer_settings = Argus::interface_cast<Argus::IEGLImageBufferSettings>(buffer_settings);
    if (!ibuffer_settings) {
        throw std::runtime_error("failed to create IEGLImageBufferSettings");
    }
    ibuffer_settings->setEGLDisplay(egl_display);

    for (auto &buffer : buffers_[stream_idx]) {
        // The same memory each time the camera opens, as an encoder can only know so many buffers.
        if (!buffer.memory) {
            buffer.memory = NvDmaBuffer::Create(width(stream_idx), height(stream_idx));
        }
        if (!buffer.memory) {
            throw std::runtime_error("no memory for the capture buffers");
        }
        ibuffer_settings->setEGLImage(buffer.memory->surface()->surfaceList[0].mappedAddr.eglImage);
        buffer.argus_buffer.reset(stream->createBuffer(buffer_settings.get()));

        auto ibuffer = Argus::interface_cast<Argus::IBuffer>(buffer.argus_buffer);
        if (!ibuffer) {
            throw std::runtime_error("failed to create an Argus Buffer");
        }

        // The acquired Buffer is matched back to its dmabuf through this pointer.
        ibuffer->setClientData(&buffer);

        // Hand the buffer to Argus so it can be filled by the first capture.
        if (stream->releaseBuffer(buffer.argus_buffer.get()) != Argus::STATUS_OK) {
            throw std::runtime_error("failed to release a Buffer for capture use");
        }
    }
    INFO_PRINT("stream %d initialized: %dx%d (zero-copy, %d buffers)", stream_idx,
               width(stream_idx), height(stream_idx), kBufferCount);
}

bool LibargusCapturer::CaptureStream(int stream_idx) {
    auto stream = Argus::interface_cast<Argus::IBufferOutputStream>(output_streams_[stream_idx]);
    Argus::Status status = Argus::STATUS_OK;
    Argus::Buffer *buffer = stream->acquireBuffer(kAcquireTimeoutNs, &status);
    if (status != Argus::STATUS_OK || !buffer) {
        if (status == Argus::STATUS_TIMEOUT) {
            failures_++;
        } else {
            failures_ += kMaxFailures / 2; // lost if it fails again
            wait_.For(std::chrono::milliseconds(100));
        }
        return false;
    }

    // Argus wrote this capture directly into our NvBufSurface, so there is no copy here at all.
    // The fd handed downstream is the one the sensor pipeline just filled.
    auto ibuffer = Argus::interface_cast<Argus::IBuffer>(buffer);
    const auto &memory = static_cast<const CaptureBuffer *>(ibuffer->getClientData())->memory;
    timeval timestamp{};
    if (auto *metadata = Argus::interface_cast<const Argus::ICaptureMetadata>(
            const_cast<Argus::CaptureMetadata *>(ibuffer->getMetadata()))) {
        timestamp = ToTimeval(metadata->getSensorTimestamp());
    }
    auto frame_buffer = memory->ToFrame(timestamp);
    // Argus fills the buffer again when nobody holds the frame.
    frame_buffer->SetToken(std::shared_ptr<NvDmaBuffer>(
        memory.get(), [stream, buffer, returns = returns_, keep = memory](NvDmaBuffer *) {
            std::lock_guard<std::mutex> lock(returns->mutex);
            if (returns->open) {
                stream->releaseBuffer(buffer);
            }
        }));

    if (latency::Enabled() && stream_idx == live_stream_idx_) {
        latency::RecordCapture(latency::SensorUs(timestamp), latency::NowUs());
    }

    Publish(frame_buffer, stream_idx);
    return true;
}
