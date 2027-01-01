#include "detector/output_reader.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {

int g_failures = 0;

void Check(bool ok, const std::string &what) {
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (!ok) {
        ++g_failures;
    }
}

std::string Text(const std::vector<BBox> &boxes) {
    std::string text;
    for (const auto &box : boxes) {
        char line[128];
        snprintf(line, sizeof(line), "%s%s %.2f %.0f,%.0f,%.0f,%.0f", text.empty() ? "" : " | ",
                 box.label.c_str(), box.confidence, box.x, box.y, box.w, box.h);
        text += line;
    }
    return text;
}

DetectorConfig Config(OutputFormat format, std::vector<std::string> labels, float nms = 0) {
    DetectorConfig config;
    config.model = "test.engine";
    config.labels = std::move(labels);
    config.format = format;
    config.nms = nms;
    return config;
}

std::vector<float> Transpose(const std::vector<float> &rows, int columns) {
    std::vector<float> out;
    const int count = rows.size() / columns;
    for (int column = 0; column < columns; ++column) {
        for (int row = 0; row < count; ++row) {
            out.push_back(rows[row * columns + column]);
        }
    }
    return out;
}

// 100x100 input.
std::string Run(const DetectorConfig &config, const std::vector<OutputTensor> &outputs,
                const PictureFit &fit = PictureFit::Of(100, 100, 100, 100, false)) {
    auto reader = OutputReader::Create(config, outputs, 100, 100);
    return reader ? Text(reader->Read(fit)) : "refused";
}

void TestFormats() {
    std::cout << "formats" << std::endl;
    const std::vector<std::string> labels = {"helmet", "head", "person"};
    const std::string expected = "person 0.90 10,20,30,40 | helmet 0.80 50,50,20,20";

    std::vector<float> yolo;
    for (int i = 0; i < 10; ++i) {
        yolo.insert(yolo.end(), {50, 50, 10, 10, 0.1, 0.2, 0.3});
    }
    std::copy_n(std::vector<float>{60, 60, 20, 20, 0.8, 0.1, 0.2}.begin(), 7, yolo.begin() + 14);
    std::copy_n(std::vector<float>{25, 40, 30, 40, 0.1, 0.2, 0.9}.begin(), 7, yolo.begin() + 35);
    const auto turned = Transpose(yolo, 7);
    const auto yolo_config = Config(OutputFormat::Yolo, labels, 0.45);
    Check(Run(yolo_config, {{"out", {1, 10, 7}, yolo.data()}}) == expected, "yolo, by row");
    Check(Run(yolo_config, {{"out", {1, 7, 10}, turned.data()}}) == expected, "yolo, by column");

    const std::vector<float> objectness = {60, 60, 20, 20, 0.8, 1.0, 0.1, 0.2, //
                                           25, 40, 30, 40, 0.9, 0.1, 0.2, 1.0, //
                                           50, 50, 10, 10, 0.4, 1.0, 0.0, 0.0};
    Check(Run(Config(OutputFormat::YoloObjectness, labels, 0.45),
              {{"out", {1, 3, 8}, objectness.data()}}) == expected,
          "yolo-objectness multiplies the two scores");

    const auto logit = [](float p) {
        return std::log(p / (1 - p));
    };
    const std::vector<float> dets = {0.6, 0.6, 0.2, 0.2, 0.25, 0.4, 0.3, 0.4};
    const std::vector<float> logits = {logit(0.8), -5, -5, 9, -5, -5, logit(0.9), 9};
    Check(Run(Config(OutputFormat::Detr, labels),
              {{"labels", {1, 2, 4}, logits.data()}, {"dets", {1, 2, 4}, dets.data()}}) == expected,
          "detr, ignores the class without a label");

    const std::vector<float> boxes = {10, 20, 40, 60, 0.9, 2, 50, 50, 70, 70, 0.8, 0,
                                      0,  0,  0,  0,  0,   0, 10, 10, 20, 20, 0.9, 7};
    Check(Run(Config(OutputFormat::Boxes, labels), {{"out", {1, 4, 6}, boxes.data()}}) == expected,
          "boxes, ignores empty rows and unknown classes");
}

void TestOverlaps() {
    std::cout << "overlaps" << std::endl;
    const std::vector<float> boxes = {10, 10, 50, 50, 0.7, 0, 12, 12, 52, 52, 0.9, 0,
                                      12, 12, 52, 52, 0.8, 1, 60, 60, 90, 90, 0.6, 0};
    const std::vector<OutputTensor> outputs = {{"out", {1, 4, 6}, boxes.data()}};
    Check(Run(Config(OutputFormat::Boxes, {"a", "b"}, 0.45), outputs) ==
              "a 0.90 12,12,40,40 | b 0.80 12,12,40,40 | a 0.60 60,60,30,30",
          "keeps the best box of each class");
    Check(Run(Config(OutputFormat::Boxes, {"a", "b"}), outputs).find("0.70") != std::string::npos,
          "0 turns it off");
    Check(Run(Config(OutputFormat::Boxes, {"", "b"}), outputs) == "b 0.80 12,12,40,40",
          "an empty label leaves the class out");
}

void TestFit() {
    std::cout << "place on the picture" << std::endl;
    const std::vector<float> boxes = {0, 25, 50, 75, 0.9, 0, 40, 10, 120, 60, 0.8, 0};
    const std::vector<OutputTensor> outputs = {{"out", {1, 2, 6}, boxes.data()}};
    const auto config = Config(OutputFormat::Boxes, {"a"});
    Check(Run(config, outputs, PictureFit::Of(200, 100, 100, 100, false)) ==
              "a 0.90 0,2,100,98 | a 0.80 80,0,120,72",
          "letterbox, cut at the edges");
    Check(Run(config, outputs, PictureFit::Of(200, 300, 100, 100, true)) ==
              "a 0.90 0,75,100,150 | a 0.80 80,30,120,150",
          "stretch");
    const auto fit = PictureFit::Of(1920, 1080, 416, 416, false);
    Check(fit.left == 0 && fit.top == 90 && fit.width == 416 && fit.height == 234,
          "even positions only");
}

void TestRefused() {
    std::cout << "refused" << std::endl;
    const std::vector<float> data(1000);
    const auto refused = [&](OutputFormat format, std::vector<OutputTensor> outputs) {
        for (auto &output : outputs) {
            output.data = data.data();
        }
        return Run(Config(format, {"a", "b"}), outputs) == "refused";
    };
    Check(refused(OutputFormat::Yolo, {{"out", {1, 7, 100}}}), "3 classes, 2 labels");
    Check(refused(OutputFormat::Yolo, {{"out", {1, 6, 100}}, {"out2", {1, 32, 8, 8}}}),
          "two outputs");
    Check(refused(OutputFormat::Yolo, {{"out", {2, 6, 80}}}), "two pictures at once");
    Check(refused(OutputFormat::YoloObjectness, {{"out", {1, 100, 6}}}), "1 class, 2 labels");
    Check(refused(OutputFormat::Detr, {{"pred_boxes", {1, 10, 4}}, {"logits", {1, 10, 2}}}),
          "detr with other names");
    Check(refused(OutputFormat::Detr, {{"dets", {1, 10, 4}}, {"labels", {1, 10, 1}}}),
          "detr with too few classes");
    Check(refused(OutputFormat::Boxes, {{"out", {1, 100, 7}}}), "boxes with 7 values");
}

void TestConfig() {
    std::cout << "config file" << std::endl;
    const auto folder = std::filesystem::temp_directory_path() / "test-output-reader";
    std::filesystem::create_directories(folder);
    const auto write = [&](const std::string &name, const std::string &text) {
        std::ofstream(folder / name) << text;
    };
    const auto load = [&](const std::string &text) {
        write("test.yml", text);
        return DetectorConfig::Load(folder / "test.yml");
    };
    write("m.engine", "x");
    write("m.txt", "helmet\r\n\nperson\n");

    const std::string files = "model: m.engine\nlabels: m.txt\n";
    const auto plain = load(files);
    Check(plain && plain->model == (folder / "m.engine").string(), "paths start at the file");
    Check(plain && plain->labels == std::vector<std::string>{"helmet", "", "person"},
          "keeps empty lines");
    Check(plain && plain->running && plain->overlay && !plain->bgr && !plain->stretch &&
              plain->std_dev[0] == 255 && plain->format == OutputFormat::Yolo &&
              plain->nms == 0.45f,
          "defaults");
    const auto full = load(files + "confidence: 0.3\nrunning: false\noverlay: false\n"
                                   "input: {color: bgr, resize: stretch, mean: [1, 2, 3], std: "
                                   "[4, 5, 6]}\noutput: {format: detr}\n");
    Check(full && full->confidence == 0.3f && !full->running && !full->overlay && full->bgr &&
              full->stretch && full->mean[2] == 3 && full->std_dev[2] == 6 &&
              full->format == OutputFormat::Detr && full->nms == 0,
          "every setting");

    for (const char *wrong :
         {"confidance: 0.3", "confidence: 1.5", "confidence: high", "input: {resize: crop}",
          "input: {mean: [1, 2]}", "input: {std: [1, 0, 1]}", "output: {format: ssd}",
          "output: yolo", "output: {nms: -1}", "confidence: ["}) {
        Check(!load(files + wrong), wrong);
    }
    write("empty.txt", "\n\n");
    Check(!load("model: m.engine\nlabels: empty.txt"), "empty labels file");
    Check(!load("labels: m.txt"), "no model");
    Check(!load("model: m.engine\nlabels: none.txt"), "no labels file");
    Check(!load(""), "empty file");
    Check(!DetectorConfig::Load(folder / "none.yml"), "no file");
    std::filesystem::remove_all(folder);
}

} // namespace

int main() {
    TestFormats();
    TestOverlaps();
    TestFit();
    TestRefused();
    TestConfig();
    std::cout << (g_failures ? "FAILED" : "passed") << std::endl;
    return g_failures ? 1 : 0;
}
