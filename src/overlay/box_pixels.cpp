#include "overlay/box_pixels.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "overlay/font8x8.h"

namespace {

constexpr YuvColor kBlack = {16, 128, 128};
constexpr YuvColor kWhite = {235, 128, 128};
constexpr YuvColor kUntracked = {149, 43, 21}; // green

// by track_id
constexpr YuvColor kTracked[] = {
    {81, 90, 240},   {145, 54, 34}, {41, 240, 110}, {210, 16, 146}, {107, 202, 222}, {169, 166, 16},
    {235, 128, 128}, {149, 43, 21}, {55, 190, 198}, {179, 87, 74},  {126, 110, 185}, {63, 218, 150},
};

struct Rect {
    int x, y, w, h;
};

class Canvas {
  public:
    Canvas(int width, int height, std::vector<uint8_t> &taken, std::span<Pixel> pixels)
        : width_(width),
          height_(height),
          taken_(taken),
          pixels_(pixels) {}

    size_t count() const { return count_; }

    void Fill(const Rect &rect, YuvColor color) {
        const int left = std::max(rect.x, 0);
        const int right = std::min(rect.x + rect.w, width_);
        for (int y = std::max(rect.y, 0); y < std::min(rect.y + rect.h, height_); ++y) {
            uint8_t *taken = &taken_[static_cast<size_t>(y) * width_];
            for (int x = left; x < right && count_ < pixels_.size(); ++x) {
                if (!taken[x]) {
                    taken[x] = 1;
                    pixels_[count_++] = {static_cast<uint16_t>(x), static_cast<uint16_t>(y), color};
                }
            }
        }
    }

    void Write(const std::string &text, int x, int y, int scale, YuvColor color) {
        for (char character : text) {
            const auto &glyph = kFont8x8[character - kFirstGlyph];
            for (int row = 0; row < 8; ++row) {
                for (int column = 0; column < 8; ++column) {
                    if (glyph[row] >> column & 1) {
                        Fill({x + column * scale, y + row * scale, scale, scale}, color);
                    }
                }
            }
            x += 8 * scale;
        }
    }

  private:
    const int width_;
    const int height_;
    std::vector<uint8_t> &taken_;
    std::span<Pixel> pixels_;
    size_t count_ = 0;
};

// "helmet #3" or "helmet 87%"
std::string Label(const BBox &box) {
    // not in the font
    const bool readable = std::all_of(box.label.begin(), box.label.end(), [](char character) {
        return character >= kFirstGlyph && character <= kLastGlyph;
    });
    const std::string name = readable ? box.label : "class " + std::to_string(box.class_id);
    return box.track_id >= 0 ? name + " #" + std::to_string(box.track_id)
                             : name + " " + std::to_string(std::lround(box.confidence * 100)) + "%";
}

} // namespace

size_t BoxPixels::Find(const DetectionResults &results, int width, int height,
                       std::span<Pixel> pixels) {
    if (results.src_width <= 0 || results.src_height <= 0) {
        return 0;
    }
    const float scale_x = static_cast<float>(width) / results.src_width;
    const float scale_y = static_cast<float>(height) / results.src_height;
    const int text_scale = std::max(1, static_cast<int>(std::lround(height / 360.0)));
    const int line = std::max(2, text_scale);

    const auto inside = [](float value, int limit) {
        return static_cast<int>(std::clamp(value, 0.0f, static_cast<float>(limit)));
    };

    struct Shape {
        Rect box;
        YuvColor color;
        std::string label;
    };
    std::vector<Shape> shapes;
    for (const auto &box : results.boxes) {
        const int x1 = inside(box.x * scale_x, width);
        const int y1 = inside(box.y * scale_y, height);
        const int x2 = inside((box.x + box.w) * scale_x, width);
        const int y2 = inside((box.y + box.h) * scale_y, height);
        if (x2 > x1 && y2 > y1) {
            shapes.push_back(
                {{x1, y1, x2 - x1, y2 - y1},
                 box.track_id < 0 ? kUntracked : kTracked[box.track_id % std::size(kTracked)],
                 Label(box)});
        }
    }

    taken_.resize(width * height);
    Canvas canvas(width, height, taken_, pixels);
    // Names first, so no line crosses them.
    for (const auto &[box, color, label] : shapes) {
        const int pad = text_scale;
        const int w = static_cast<int>(label.size()) * 8 * text_scale + 2 * pad;
        const int h = 8 * text_scale + 2 * pad;
        const int x = std::clamp(box.x, 0, std::max(0, width - w));
        const int y = box.y >= h ? box.y - h : box.y; // inside at the top edge
        canvas.Write(label, x + pad, y + pad, text_scale, color.y > 120 ? kBlack : kWhite);
        canvas.Fill({x, y, w, h}, color);
    }
    for (const auto &[box, color, label] : shapes) {
        canvas.Fill({box.x, box.y, box.w, line}, color);
        canvas.Fill({box.x, box.y + box.h - line, box.w, line}, color);
        canvas.Fill({box.x, box.y, line, box.h}, color);
        canvas.Fill({box.x + box.w - line, box.y, line, box.h}, color);
    }

    for (const auto &pixel : pixels.first(canvas.count())) {
        taken_[pixel.y * width + pixel.x] = 0;
    }
    return canvas.count();
}
