#include "common/nvidia/cuda_picture.h"

#include <array>

#include <cuda_egl_interop.h>

#include "common/logging.h"
#include "common/nvidia/scale_kernel.h"

namespace {

bool Ok(cudaError_t error) {
    if (error != cudaSuccess) {
        ERROR_PRINT("CUDA failed: %s", cudaGetErrorString(error));
    }
    return error == cudaSuccess;
}

// The shares of red and blue in the brightness.
struct ColorStandard {
    double red, blue;
};
constexpr ColorStandard kBt601{0.299, 0.114};
constexpr ColorStandard kBt709{0.2126, 0.0722};
constexpr ColorStandard kBt2020{0.2627, 0.0593};

ColorMatrix FromColors(const ColorStandard &from, bool full_range, int bits) {
    // Blue and red differences of 1, in BT.601.
    const double green = 1 - from.red - from.blue;
    const auto convert = [&](double u, double v) {
        const double r = 2 * (1 - from.red) * v;
        const double b = 2 * (1 - from.blue) * u;
        const double g = -(from.red * r + from.blue * b) / green;
        const double y = kBt601.red * r + (1 - kBt601.red - kBt601.blue) * g + kBt601.blue * b;
        return std::array{y, (b - y) / (2 * (1 - kBt601.blue)), (r - y) / (2 * (1 - kBt601.red))};
    };
    const auto u = convert(1, 0);
    const auto v = convert(0, 1);

    // Samples of 10 bits are the high bits of 16.
    const double unit = bits == 8 ? 1 : 65535.0 / (255 * 256);
    const double y_scale = full_range ? 219.0 / 255 : 1;
    const double uv_scale = full_range ? 224.0 / 255 : 1;
    const double uv_to_y = 219.0 / (full_range ? 255 : 224);
    ColorMatrix matrix;
    matrix.y = unit * y_scale;
    matrix.y_add = full_range ? 16.0 / 255 : 0;
    matrix.y_u = unit * uv_to_y * u[0];
    matrix.y_v = unit * uv_to_y * v[0];
    matrix.u = unit * uv_scale * u[1];
    matrix.u_v = unit * uv_scale * v[1];
    matrix.v = unit * uv_scale * v[2];
    matrix.v_u = unit * uv_scale * u[2];
    matrix.same = false;
    return matrix;
}

ColorMatrix ColorsOf(NvBufSurfaceColorFormat format) {
    switch (format) {
        case NVBUF_COLOR_FORMAT_NV12_ER:
            return FromColors(kBt601, true, 8);
        case NVBUF_COLOR_FORMAT_NV12_709:
            return FromColors(kBt709, false, 8);
        case NVBUF_COLOR_FORMAT_NV12_709_ER:
            return FromColors(kBt709, true, 8);
        case NVBUF_COLOR_FORMAT_NV12_2020:
            return FromColors(kBt2020, false, 8);
        case NVBUF_COLOR_FORMAT_NV12_10LE:
            return FromColors(kBt601, false, 10);
        case NVBUF_COLOR_FORMAT_NV12_10LE_ER:
            return FromColors(kBt601, true, 10);
        case NVBUF_COLOR_FORMAT_NV12_10LE_709:
            return FromColors(kBt709, false, 10);
        case NVBUF_COLOR_FORMAT_NV12_10LE_709_ER:
            return FromColors(kBt709, true, 10);
        case NVBUF_COLOR_FORMAT_NV12_10LE_2020:
            return FromColors(kBt2020, false, 10);
        default:
            return {};
    }
}

} // namespace

CudaStream::CudaStream() {
    int lowest = 0;
    int highest = 0;
    Ok(cudaDeviceGetStreamPriorityRange(&lowest, &highest));
    Ok(cudaStreamCreateWithPriority(&stream_, cudaStreamNonBlocking, highest));
}

CudaStream::~CudaStream() {
    if (stream_) {
        cudaStreamDestroy(stream_);
    }
}

bool CudaStream::Wait() const { return cudaStreamSynchronize(stream_) == cudaSuccess; }

std::unique_ptr<CudaPicture> CudaPicture::Map(NvBufSurface *surface, int width, int height) {
    const auto format = surface->surfaceList[0].colorFormat;
    if (format != NVBUF_COLOR_FORMAT_NV12 && ColorsOf(format).same) {
        return nullptr;
    }
    std::unique_ptr<CudaPicture> picture(new CudaPicture(surface, width, height));
    return picture->Init() ? std::move(picture) : nullptr;
}

CudaPicture::CudaPicture(NvBufSurface *picture, int width, int height)
    : picture_(picture),
      width_(width),
      height_(height),
      colors_(ColorsOf(picture->surfaceList[0].colorFormat)) {}

CudaPicture::~CudaPicture() {
    for (const auto &plane : planes_) {
        if (plane.surface) {
            cudaDestroySurfaceObject(plane.surface);
        }
        if (plane.texture) {
            cudaDestroyTextureObject(plane.texture);
        }
    }
    if (resource_) {
        cudaGraphicsUnregisterResource(resource_);
    }
    NvBufSurfaceUnMapEglImage(picture_, 0);
}

bool CudaPicture::Init() {
    if (NvBufSurfaceMapEglImage(picture_, 0) != 0) {
        ERROR_PRINT("Failed to map a %dx%d picture", width_, height_);
        return false;
    }
    cudaEglFrame frame;
    if (!Ok(cudaGraphicsEGLRegisterImage(&resource_, picture_->surfaceList[0].mappedAddr.eglImage,
                                         cudaGraphicsRegisterFlagsNone)) ||
        !Ok(cudaGraphicsResourceGetMappedEglFrame(&frame, resource_, 0, 0))) {
        return false;
    }
    if (frame.frameType != cudaEglFrameTypeArray || frame.planeCount != 2) {
        return false;
    }

    cudaTextureDesc linear{};
    linear.addressMode[0] = linear.addressMode[1] = cudaAddressModeClamp;
    linear.filterMode = cudaFilterModeLinear;
    linear.readMode = cudaReadModeNormalizedFloat;
    for (int i = 0; i < 2; ++i) {
        auto &plane = planes_[i];
        plane.array = frame.frame.pArray[i];
        cudaResourceDesc resource{};
        resource.resType = cudaResourceTypeArray;
        resource.res.array.array = plane.array;
        if (!Ok(cudaCreateSurfaceObject(&plane.surface, &resource)) ||
            !Ok(cudaCreateTextureObject(&plane.texture, &resource, &linear, nullptr))) {
            return false;
        }
    }
    return true;
}

bool CudaPicture::CopyFrom(const CudaPicture &from, const CudaStream &stream) {
    if (from.width_ != width_ || from.height_ != height_ || !from.colors_.same) {
        ScalePicture(from, *this, stream);
        return Ok(cudaGetLastError());
    }
    for (int i = 0; i < 2; ++i) {
        cudaMemcpy3DParms copy{};
        copy.srcArray = from.planes_[i].array;
        copy.dstArray = planes_[i].array;
        copy.extent = make_cudaExtent(width_ >> i, height_ >> i, 1);
        copy.kind = cudaMemcpyDeviceToDevice;
        if (!Ok(cudaMemcpy3DAsync(&copy, stream))) {
            return false;
        }
    }
    return true;
}
