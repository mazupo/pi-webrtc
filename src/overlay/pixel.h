#ifndef PIXEL_H_
#define PIXEL_H_

#include <cstdint>

struct YuvColor {
    uint8_t y, u, v;
};

struct Pixel {
    uint16_t x, y;
    YuvColor color;
};

#endif // PIXEL_H_
