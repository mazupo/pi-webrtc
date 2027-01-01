#include "overlay/set_pixels.h"

#include <surface_indirect_functions.h>

// surf2Dwrite takes x in bytes. By default, writing outside the picture stops CUDA.
__global__ static void SetPixelsKernel(cudaSurfaceObject_t luma, cudaSurfaceObject_t chroma,
                                       const Pixel *pixels, int count) {
    const int i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= count)
        return;

    const Pixel pixel = pixels[i];
    surf2Dwrite(pixel.color.y, luma, pixel.x, pixel.y, cudaBoundaryModeZero);
    if (pixel.x % 2 == 0 && pixel.y % 2 == 0) {
        surf2Dwrite(make_uchar2(pixel.color.u, pixel.color.v), chroma, pixel.x, pixel.y / 2,
                    cudaBoundaryModeZero);
    }
}

void SetPixels(const CudaPicture &picture, const Pixel *pixels, int count, cudaStream_t stream) {
    const int block = 256;
    SetPixelsKernel<<<(count + block - 1) / block, block, 0, stream>>>(
        picture.surface(0), picture.surface(1), pixels, count);
}
