#ifndef COMMON_NVIDIA_SCALE_KERNEL_H_
#define COMMON_NVIDIA_SCALE_KERNEL_H_

#include "common/nvidia/cuda_picture.h"

// Also changes the colors to those that encoders expect.
void ScalePicture(const CudaPicture &from, const CudaPicture &to, cudaStream_t stream);

#endif // COMMON_NVIDIA_SCALE_KERNEL_H_
