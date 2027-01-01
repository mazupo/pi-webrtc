#ifndef MODEL_INPUT_H_
#define MODEL_INPUT_H_

#include <array>

#include "common/nvidia/cuda_picture.h"

// Where the picture goes in the input. The rest is grey.
struct InputPart {
    int left, top, width, height;
};

// Writes (color - mean) / std_dev, 3 * W * H floats, in RGB or BGR order.
void WriteModelInput(const CudaPicture &picture, const InputPart &part, float *d_nchw, int W, int H,
                     bool bgr, const std::array<float, 3> &mean,
                     const std::array<float, 3> &std_dev, cudaStream_t stream);

#endif // MODEL_INPUT_H_
