#include "overlay/box_pixels.h"

#include <algorithm>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool ok, const std::string &what) {
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (!ok) {
        ++g_failures;
    }
}

struct Picture {
    int width;
    int height;
    std::vector<int> luma; // -1 = not drawn
    bool once = true;      // none twice or outside

    Picture(BoxPixels &finder, const DetectionResults &results, int width, int height,
            size_t room = 1 << 19)
        : width(width),
          height(height),
          luma(width * height, -1) {
        std::vector<Pixel> pixels(room);
        pixels.resize(finder.Find(results, width, height, pixels));
        for (const auto &pixel : pixels) {
            once = once && pixel.x < width && pixel.y < height && At(pixel.x, pixel.y) == -1;
            if (pixel.x < width && pixel.y < height) {
                luma[pixel.y * width + pixel.x] = pixel.color.y;
            }
        }
    }

    int At(int x, int y) const { return luma[y * width + x]; }
    int Count() const {
        return std::count_if(luma.begin(), luma.end(), [](int value) {
            return value >= 0;
        });
    }
};

DetectionResults Found(std::vector<BBox> boxes, int width = 640, int height = 360) {
    DetectionResults results;
    results.boxes = std::move(boxes);
    results.src_width = width;
    results.src_height = height;
    return results;
}

void TestBox() {
    std::cout << "box" << std::endl;
    BoxPixels finder;
    const auto results = Found({{100, 100, 200, 80, 0, 0.87f, "helmet"}});

    const Picture same(finder, results, 640, 360);
    Check(same.once, "each pixel once");
    Check(same.At(100, 150) == 149 && same.At(299, 150) == 149 && same.At(200, 179) == 149,
          "a line on each side");
    Check(same.At(99, 150) == -1 && same.At(300, 150) == -1 && same.At(200, 140) == -1,
          "nothing beside it or in it");
    Check(same.At(101, 91) != -1 && same.At(101, 89) == -1, "the name is above it");

    const Picture scaled(finder, results, 1920, 1080);
    Check(scaled.once && scaled.At(300, 450) == 149 && scaled.At(899, 450) == 149 &&
              scaled.At(302, 450) == 149 && scaled.At(303, 450) == -1,
          "three times as large, with thicker lines");
    Check(Picture(finder, results, 640, 360).luma == same.luma, "the same again after that");
}

void TestEdges() {
    std::cout << "edges" << std::endl;
    BoxPixels finder;
    const Picture corners(finder,
                          Found({{0, 0, 50, 50, 0, 0.9f, "a long name at the top", 1},
                                 {600, 330, 40, 30, 0, 0.9f, "a long name at the bottom right", 2},
                                 {-20, -20, 900, 900, 0, 0.9f, "all", 3}}),
                          640, 360);
    Check(corners.once && corners.At(0, 0) != -1 && corners.At(639, 359) != -1,
          "stays in the picture");

    const std::string endless(500, 'x');
    Check(Picture(finder, Found({{10, 100, 50, 50, 0, 0.9f, endless}}), 320, 180).once,
          "a name wider than the picture");
    Check(Picture(finder,
                  Found({{10, 10, 0, 0, 0, 0.9f, "empty"},
                         {700, 100, 50, 50, 0, 0.9f, "right of it"},
                         {-80, 100, 50, 50, 0, 0.9f, "left of it"}}),
                  640, 360)
                  .Count() == 0,
          "no name for a box outside the picture");
    Check(Picture(finder, Found({}, 0, 0), 640, 360).Count() == 0, "no results");

    std::vector<BBox> crowd;
    for (int i = 0; i < 300; ++i) {
        crowd.push_back({i * 37 % 600 * 1.0f, i * 91 % 320 * 1.0f, 60, 50, 0, 0.5f, "person", i});
    }
    Check(Picture(finder, Found(crowd), 1920, 1080).once, "300 objects");
    const Picture full(finder, Found(crowd), 1920, 1080, 1000);
    Check(full.once && full.Count() == 1000, "stops when the list is full");
    Check(Picture(finder, Found(crowd), 1920, 1080).Count() > 1000, "and works again after that");
}

void TestNames() {
    std::cout << "names" << std::endl;
    BoxPixels finder;
    const auto draw = [&](const std::string &label, int class_id, float confidence, int track_id) {
        return Picture(finder, Found({{20, 60, 300, 80, class_id, confidence, label, track_id}}),
                       640, 360)
            .luma;
    };
    Check(draw("helmet", 0, 0.87f, -1) != draw("helmet", 0, 0.42f, -1), "shows the confidence");
    Check(draw("helmet", 0, 0.87f, 3) == draw("helmet", 0, 0.42f, 3), "or the track number");
    Check(draw("安全帽", 7, 0.9f, -1) == draw("class 7", 7, 0.9f, -1),
          "a name the font cannot write");
    Check(draw("a\nb", 7, 0.9f, -1) == draw("class 7", 7, 0.9f, -1), "a name with a line break");
}

} // namespace

int main() {
    TestBox();
    TestEdges();
    TestNames();
    std::cout << (g_failures ? "FAILED" : "passed") << std::endl;
    return g_failures ? 1 : 0;
}
