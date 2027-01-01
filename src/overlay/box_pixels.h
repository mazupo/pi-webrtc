#ifndef BOX_PIXELS_H_
#define BOX_PIXELS_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "detector/detection_result.h"
#include "overlay/pixel.h"

class BoxPixels {
  public:
    // Returns how many it needs. None comes twice.
    size_t Find(const DetectionResults &results, int width, int height, std::span<Pixel> pixels);

  private:
    std::vector<uint8_t> taken_; // empty between calls
};

#endif // BOX_PIXELS_H_
