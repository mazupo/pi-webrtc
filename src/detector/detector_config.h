#ifndef DETECTOR_CONFIG_H_
#define DETECTOR_CONFIG_H_

#include <array>
#include <optional>
#include <string>
#include <vector>

enum class OutputFormat {
    Yolo,           // [1, 4 + classes, N] or [1, N, 4 + classes]: cx, cy, w, h, scores
    YoloObjectness, // [1, N, 5 + classes]: cx, cy, w, h, objectness, scores
    Detr,           // dets [1, N, 4], labels [1, N, classes]
    Boxes,          // [1, N, 6]: x1, y1, x2, y2, score, class
};

struct DetectorConfig {
    std::string model;
    std::vector<std::string> labels; // empty = ignore the class
    float confidence = 0.5f;
    bool running = true;
    bool overlay = true;

    bool bgr = false;
    bool stretch = false; // else pad with grey
    std::array<float, 3> mean = {0, 0, 0};
    std::array<float, 3> std_dev = {255, 255, 255};

    OutputFormat format = OutputFormat::Yolo;
    float nms = 0; // 0 = off

    // Nothing if the file is wrong.
    static std::optional<DetectorConfig> Load(const std::string &path);
};

#endif // DETECTOR_CONFIG_H_
