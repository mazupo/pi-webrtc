#ifndef SET_PIXELS_H_
#define SET_PIXELS_H_

#include "common/nvidia/cuda_picture.h"
#include "overlay/pixel.h"

// On an NV12 picture.
void SetPixels(const CudaPicture &picture, const Pixel *pixels, int count, cudaStream_t stream);

#endif // SET_PIXELS_H_
