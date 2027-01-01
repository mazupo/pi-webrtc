#ifndef COMMON_NVIDIA_CUDA_PICTURE_H_
#define COMMON_NVIDIA_CUDA_PICTURE_H_

#include <memory>

#include <cuda_runtime.h>
#include <nvbufsurface.h>

// Work for the GPU, done in order. Goes before the work of a model.
class CudaStream {
  public:
    CudaStream();
    ~CudaStream();
    CudaStream(const CudaStream &) = delete;
    CudaStream &operator=(const CudaStream &) = delete;

    operator cudaStream_t() const { return stream_; }
    // False if it failed.
    bool Wait() const;

  private:
    cudaStream_t stream_ = nullptr;
};

// Turns other colors, and more bits, into what encoders expect: BT.601, limited range, 8 bits.
struct ColorMatrix {
    float y = 1, y_u = 0, y_v = 0, y_add = 0;
    float u = 1, u_v = 0;
    float v = 1, v_u = 0;
    bool same = true; // changes nothing
};

// Lets the GPU read and write an NV12 picture. Must go before the picture.
class CudaPicture {
  public:
    // Null if it is not NV12 of 8 or 10 bits, and on failure. The size is the part to read.
    static std::unique_ptr<CudaPicture> Map(NvBufSurface *surface, int width, int height);
    ~CudaPicture();
    CudaPicture(const CudaPicture &) = delete;
    CudaPicture &operator=(const CudaPicture &) = delete;

    int width() const { return width_; }
    int height() const { return height_; }
    // Plane 0 has the brightness, plane 1 the colors.
    cudaSurfaceObject_t surface(int plane) const { return planes_[plane].surface; }
    cudaTextureObject_t texture(int plane) const { return planes_[plane].texture; }

    const ColorMatrix &colors() const { return colors_; }

    // Scales if the sizes differ. Done after stream.Wait().
    bool CopyFrom(const CudaPicture &from, const CudaStream &stream);

  private:
    struct Plane {
        cudaArray_t array = nullptr;
        cudaSurfaceObject_t surface = 0;
        cudaTextureObject_t texture = 0;
    };

    NvBufSurface *const picture_;
    const int width_;
    const int height_;
    cudaGraphicsResource_t resource_ = nullptr;
    Plane planes_[2];
    const ColorMatrix colors_;

    CudaPicture(NvBufSurface *picture, int width, int height);
    bool Init();
};

#endif // COMMON_NVIDIA_CUDA_PICTURE_H_
