#ifndef DETECTION_RESULT_H_
#define DETECTION_RESULT_H_

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

struct BBox {
    float x; // top left, in pixels
    float y;
    float w;
    float h;
    int class_id;
    float confidence;
    std::string label;
    int track_id = -1; // not tracked
};

struct DetectionResults {
    std::vector<BBox> boxes;
    int64_t timestamp_us = 0;
    int64_t utc_ms = 0;
    std::chrono::steady_clock::time_point came_at{};
    int src_width = 0; // the boxes are for this size
    int src_height = 0;
};

#endif // DETECTION_RESULT_H_
