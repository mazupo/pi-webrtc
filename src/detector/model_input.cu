#include "detector/model_input.h"

#include <texture_indirect_functions.h>

// The usual grey of letterboxing.
constexpr float kGrey = 114;

__global__ static void WriteInputKernel(cudaTextureObject_t luma, cudaTextureObject_t chroma,
                                        float2 step, InputPart part, float *d_nchw, int W, int H,
                                        bool bgr, float3 mean, float3 std_dev) {
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= W || y >= H)
        return;

    float3 rgb = make_float3(kGrey, kGrey, kGrey);
    const int from_left = x - part.left;
    const int from_top = y - part.top;
    if (from_left >= 0 && from_left < part.width && from_top >= 0 && from_top < part.height) {
        const float from_x = (from_left + 0.5f) * step.x;
        const float from_y = (from_top + 0.5f) * step.y;
        // BT.601, limited range.
        const float l = 1.1644f * (tex2D<float>(luma, from_x, from_y) - 16 / 255.f);
        const float2 c = tex2D<float2>(chroma, from_x / 2, from_y / 2);
        const float u = c.x - 128 / 255.f;
        const float v = c.y - 128 / 255.f;
        rgb = make_float3(__saturatef(l + 1.596f * v) * 255,
                          __saturatef(l - 0.3918f * u - 0.813f * v) * 255,
                          __saturatef(l + 2.0172f * u) * 255);
    }

    const int plane = W * H;
    d_nchw[0 * plane + y * W + x] = ((bgr ? rgb.z : rgb.x) - mean.x) / std_dev.x;
    d_nchw[1 * plane + y * W + x] = (rgb.y - mean.y) / std_dev.y;
    d_nchw[2 * plane + y * W + x] = ((bgr ? rgb.x : rgb.z) - mean.z) / std_dev.z;
}

void WriteModelInput(const CudaPicture &picture, const InputPart &part, float *d_nchw, int W, int H,
                     bool bgr, const std::array<float, 3> &mean,
                     const std::array<float, 3> &std_dev, cudaStream_t stream) {
    const float2 step = make_float2(static_cast<float>(picture.width()) / part.width,
                                    static_cast<float>(picture.height()) / part.height);
    const dim3 block(32, 8);
    const dim3 grid((W + block.x - 1) / block.x, (H + block.y - 1) / block.y);
    WriteInputKernel<<<grid, block, 0, stream>>>(
        picture.texture(0), picture.texture(1), step, part, d_nchw, W, H, bgr,
        make_float3(mean[0], mean[1], mean[2]), make_float3(std_dev[0], std_dev[1], std_dev[2]));
}
