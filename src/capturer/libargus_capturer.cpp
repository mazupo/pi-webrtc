#include "libargus_capturer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>

#include "common/latency_tracer.h"
#include "common/logging.h"

namespace {

constexpr uint64_t kAcquireBufferTimeoutNs = 3'000'000'000;
// Acquiring a frame may fail once, e.g. while the sensor starts.
constexpr int kMaxFailures = 2;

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

} // namespace

std::shared_ptr<LibargusCapturer> LibargusCapturer::Create(VideoCaptureConfig config) {
    auto ptr = std::make_shared<LibargusCapturer>(config);
    ptr->Start();
    return ptr;
}

LibargusCapturer::LibargusCapturer(VideoCaptureConfig config)
    : VideoCapturer(config.camera),
      num_streams_(config.num_streams),
      config_(config),
      fps_(config.fps) {
    // Not in Open(), which runs on a thread of its own.
    if (const char *x11 = getenv("DISPLAY"); x11 && *x11) {
        INFO_PRINT("Ignoring DISPLAY=%s; capturing on the Tegra device display.", x11);
        unsetenv("DISPLAY");
    }

    stream_handlers_.emplace_back(
        std::make_unique<StreamHandler>(0, Argus::Size2D<uint32_t>(config_.width, config_.height)));

    if (has_sub_stream()) {
        stream_handlers_.emplace_back(std::make_unique<StreamHandler>(
            1, Argus::Size2D<uint32_t>(config_.sub_width, config_.sub_height)));
    }
}

LibargusCapturer::~LibargusCapturer() { Stop(); }

// The frames come on the threads of the stream handlers.
bool LibargusCapturer::Capture() {
    wait_.For(std::chrono::seconds(1));
    for (const auto &handler : stream_handlers_) {
        if (handler->failures() >= kMaxFailures) {
            return Lost("it gives no frames");
        }
    }
    return true;
}

void LibargusCapturer::Open() {
    std::lock_guard<std::mutex> lock(open_mutex);
    camera_provider_ = SharedCameraProvider();
    InitStreams();

    for (auto &handler : stream_handlers_) {
        handler->StartCapture();
    }
    if (icapture_session_->repeat(request_.get()) != Argus::STATUS_OK) {
        throw std::runtime_error("failed to start repeat");
    }
}

void LibargusCapturer::Close() {
    if (icapture_session_) {
        icapture_session_->stopRepeat();
        icapture_session_->waitForIdle(kAcquireBufferTimeoutNs);
        icapture_session_ = nullptr;
    }
    for (auto &handler : stream_handlers_) {
        handler->StopCapture();
    }
    wait_.For(kLastFrames);
    for (auto &handler : stream_handlers_) {
        handler->ReleaseBuffers();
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

    camera_device_ = camera_devices[config_.camera_id];
    capture_session_.reset(icamera_provider->createCaptureSession(camera_device_));
    icapture_session_ = Argus::interface_cast<Argus::ICaptureSession>(capture_session_);
    if (!icapture_session_) {
        throw std::runtime_error("failed to get ICaptureSession");
    }

    Argus::UniqueObj<Argus::OutputStreamSettings> stream_settings(
        icapture_session_->createOutputStreamSettings(Argus::STREAM_TYPE_BUFFER));
    auto istream_settings =
        Argus::interface_cast<Argus::IBufferOutputStreamSettings>(stream_settings);
    if (!istream_settings) {
        throw std::runtime_error("failed to get IBufferOutputStreamSettings");
    }

    istream_settings->setBufferType(Argus::BUFFER_TYPE_EGL_IMAGE);
    istream_settings->setMetadataEnable(true);

    output_streams_.resize(num_streams_);
    for (int i = 0; i < num_streams_; i++) {
        output_streams_[i].reset(icapture_session_->createOutputStream(stream_settings.get()));
        if (!output_streams_[i]) {
            throw std::runtime_error("failed to create Argus buffer output stream");
        }
        if (!stream_handlers_[i]->PrepareBuffers(output_streams_[i].get())) {
            throw std::runtime_error("failed to prepare capture buffers");
        }
    }

    request_ = Argus::UniqueObj<Argus::Request>(icapture_session_->createRequest());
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
    auto mode = FindBestSensorMode(config_.width, config_.height, config_.fps);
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

bool StreamHandler::PrepareBuffers(Argus::OutputStream *stream) {
    i_buffer_stream_ = Argus::interface_cast<Argus::IBufferOutputStream>(stream);
    if (!i_buffer_stream_) {
        ERROR_PRINT("Failed to get IBufferOutputStream");
        return false;
    }

    EGLDisplay egl_display = GetEglDisplay();
    if (egl_display == EGL_NO_DISPLAY) {
        return false;
    }

    Argus::UniqueObj<Argus::BufferSettings> buffer_settings(
        i_buffer_stream_->createBufferSettings());
    auto ibuffer_settings = Argus::interface_cast<Argus::IEGLImageBufferSettings>(buffer_settings);
    if (!ibuffer_settings) {
        ERROR_PRINT("Failed to create IEGLImageBufferSettings");
        return false;
    }

    frame_size_ = size_.width() * size_.height() * 3 / 2;

    for (int i = 0; i < kBufferCount; i++) {
        buffers_.push_back(std::make_unique<CaptureBuffer>());
        CaptureBuffer &buffer = *buffers_.back();

        // NV12 block-linear is what NVENC consumes, so nothing downstream has to convert.
        NvBufSurfaceAllocateParams params{};
        params.params.width = size_.width();
        params.params.height = size_.height();
        params.params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
        params.params.layout = NVBUF_LAYOUT_BLOCK_LINEAR;
        params.params.memType = NVBUF_MEM_SURFACE_ARRAY;
        params.memtag = NvBufSurfaceTag_CAMERA;

        if (NvBufSurfaceAllocate(&buffer.surface, 1, &params) != 0 || !buffer.surface) {
            ERROR_PRINT("Failed to allocate NvBuffer for the capture pool");
            return false;
        }
        buffer.surface->numFilled = 1;
        buffer.dma_fd = static_cast<int>(buffer.surface->surfaceList[0].bufferDesc);

        if (NvBufSurfaceMapEglImage(buffer.surface, 0) != 0) {
            ERROR_PRINT("NvBufSurfaceMapEglImage failed for fd %d", buffer.dma_fd);
            return false;
        }

        EGLImageKHR egl_image = buffer.surface->surfaceList[0].mappedAddr.eglImage;
        if (egl_image == EGL_NO_IMAGE_KHR) {
            ERROR_PRINT("Failed to map an EGLImage for fd %d", buffer.dma_fd);
            return false;
        }

        ibuffer_settings->setEGLImage(egl_image);
        ibuffer_settings->setEGLDisplay(egl_display);
        buffer.argus_buffer.reset(i_buffer_stream_->createBuffer(buffer_settings.get()));

        auto ibuffer = Argus::interface_cast<Argus::IBuffer>(buffer.argus_buffer);
        if (!ibuffer || !Argus::interface_cast<Argus::IEGLImageBuffer>(buffer.argus_buffer)) {
            ERROR_PRINT("Failed to create an Argus Buffer");
            return false;
        }

        // The acquired Buffer is matched back to its dmabuf through this pointer.
        ibuffer->setClientData(&buffer);

        // Hand the buffer to Argus so it can be filled by the first capture.
        if (i_buffer_stream_->releaseBuffer(buffer.argus_buffer.get()) != Argus::STATUS_OK) {
            ERROR_PRINT("Failed to release a Buffer for capture use");
            return false;
        }
    }

    return true;
}

V4L2FrameBufferRef StreamHandler::WrapBuffer(int dma_fd, timeval timestamp) const {
    auto v4l2_buffer =
        V4L2Buffer::FromCapturedPlane(nullptr, frame_size_, dma_fd, 0, V4L2_PIX_FMT_NV12);
    v4l2_buffer.timestamp = timestamp;
    return V4L2FrameBuffer::Create(size_.width(), size_.height(), v4l2_buffer);
}

void StreamHandler::CaptureImage() {
    Argus::Status status = Argus::STATUS_OK;
    Argus::Buffer *buffer = i_buffer_stream_->acquireBuffer(kAcquireBufferTimeoutNs, &status);
    if (status != Argus::STATUS_OK || !buffer) {
        failures_++;
        if (status != Argus::STATUS_TIMEOUT) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return;
    }
    failures_ = 0;

    auto ibuffer = Argus::interface_cast<Argus::IBuffer>(buffer);
    if (!ibuffer) {
        i_buffer_stream_->releaseBuffer(buffer);
        return;
    }

    auto *capture_buffer =
        static_cast<CaptureBuffer *>(const_cast<void *>(ibuffer->getClientData()));
    if (!capture_buffer) {
        i_buffer_stream_->releaseBuffer(buffer);
        return;
    }

    // Argus wrote this capture directly into our NvBufSurface, so there is no copy here at all.
    // The fd handed downstream is the one the sensor pipeline just filled.
    timeval timestamp{};
    if (auto *metadata = Argus::interface_cast<const Argus::ICaptureMetadata>(
            const_cast<Argus::CaptureMetadata *>(ibuffer->getMetadata()))) {
        timestamp = ToTimeval(metadata->getSensorTimestamp());
    }
    // A fresh handle per capture. It costs one small allocation and keeps consumers that are still
    // holding the previous frame from seeing its timestamp rewritten when Argus hands the same pool
    // slot back a few captures later.
    auto frame_buffer = WrapBuffer(capture_buffer->dma_fd, timestamp);

    if (latency::Enabled()) {
        latency::RecordCapture(latency::SensorUs(timestamp), latency::NowUs());
    }

    frames_.Publish(frame_buffer);

    i_buffer_stream_->releaseBuffer(buffer);
}

void StreamHandler::StartCapture() {
    failures_ = 0;
    INFO_PRINT("stream %d initialized: %dx%d (zero-copy, %d buffers)", stream_idx_, width(),
               height(), kBufferCount);

    worker_ =
        std::make_unique<Worker>("argus buffer stream: " + std::to_string(stream_idx_), [this]() {
            CaptureImage();
        });
    worker_->Run();
}

void StreamHandler::ReleaseBuffers() {
    for (auto &buffer : buffers_) {
        buffer->argus_buffer.reset();

        if (buffer->surface) {
            NvBufSurfaceUnMapEglImage(buffer->surface, 0);
            NvBufSurfaceDestroy(buffer->surface);
        }
    }
    buffers_.clear();
}

StreamHandler::~StreamHandler() {
    StopCapture();
    ReleaseBuffers();
}

void StreamHandler::StopCapture() {
    if (i_buffer_stream_) {
        // Unblocks a worker parked in acquireBuffer().
        i_buffer_stream_->endOfStream();
    }
    worker_.reset();
    frames_.Clear();
    i_buffer_stream_ = nullptr;
}

int LibargusCapturer::fps() const { return fps_; }

StreamHandler &LibargusCapturer::StreamAt(int stream_idx) const {
    return *stream_handlers_[stream_idx > 0 && stream_idx < num_streams_ ? stream_idx : 0];
}

int LibargusCapturer::width(int stream_idx) const { return StreamAt(stream_idx).width(); }

int LibargusCapturer::height(int stream_idx) const { return StreamAt(stream_idx).height(); }

webrtc::scoped_refptr<webrtc::I420BufferInterface> LibargusCapturer::GetI420Frame(int stream_idx) {
    return StreamAt(stream_idx).GetI420Frame();
}

Subscription LibargusCapturer::Subscribe(Subject<V4L2FrameBufferRef>::Callback callback,
                                         int stream_idx) {
    return StreamAt(stream_idx).Subscribe(std::move(callback));
}

Argus::SensorMode *LibargusCapturer::FindBestSensorMode(int req_width, int req_height,
                                                        int req_fps) {
    auto icamera_properties = Argus::interface_cast<Argus::ICameraProperties>(camera_device_);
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
