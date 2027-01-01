#include "common/nvidia/scale_kernel.h"

#include <surface_indirect_functions.h>
#include <texture_indirect_functions.h>

struct Source {
    cudaTextureObject_t luma;
    cudaTextureObject_t chroma;
    float2 step;
    ColorMatrix colors;
};

// No color is 128.
__device__ static float2 Chroma(const Source &from, float x, float y) {
    const float2 chroma = tex2D<float2>(from.chroma, x, y);
    return make_float2(chroma.x - 128 / 255.f, chroma.y - 128 / 255.f);
}

__device__ static unsigned char ToByte(float value) {
    return static_cast<unsigned char>(__saturatef(value) * 255 + 0.5f);
}

__global__ static void ScaleLuma(Source from, cudaSurfaceObject_t to, int width, int height) {
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || y >= height)
        return;
    const float from_x = (x + 0.5f) * from.step.x;
    const float from_y = (y + 0.5f) * from.step.y;
    const ColorMatrix &m = from.colors;
    float luma = tex2D<float>(from.luma, from_x, from_y) * m.y + m.y_add;
    if (!m.same) {
        const float2 chroma = Chroma(from, from_x / 2, from_y / 2);
        luma += chroma.x * m.y_u + chroma.y * m.y_v;
    }
    surf2Dwrite(ToByte(luma), to, x, y);
}

// surf2Dwrite takes x in bytes.
__global__ static void ScaleChroma(Source from, cudaSurfaceObject_t to, int width, int height) {
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= width || y >= height)
        return;
    const float2 chroma = Chroma(from, (x + 0.5f) * from.step.x, (y + 0.5f) * from.step.y);
    const ColorMatrix &m = from.colors;
    surf2Dwrite(make_uchar2(ToByte(chroma.x * m.u + chroma.y * m.u_v + 128 / 255.f),
                            ToByte(chroma.y * m.v + chroma.x * m.v_u + 128 / 255.f)),
                to, x * 2, y);
}

void ScalePicture(const CudaPicture &from, const CudaPicture &to, cudaStream_t stream) {
    const int width = to.width();
    const int height = to.height();
    const Source source{from.texture(0), from.texture(1),
                        make_float2(static_cast<float>(from.width()) / width,
                                    static_cast<float>(from.height()) / height),
                        from.colors()};
    const dim3 block(32, 8);
    const dim3 blocks((width + block.x - 1) / block.x, (height + block.y - 1) / block.y);
    ScaleLuma<<<blocks, block, 0, stream>>>(source, to.surface(0), width, height);
    ScaleChroma<<<blocks, block, 0, stream>>>(source, to.surface(1), width / 2, height / 2);
}
