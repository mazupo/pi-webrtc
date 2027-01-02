#include "detector/detector_config.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <utility>

#include <yaml-cpp/yaml.h>

#include "common/logging.h"

namespace fs = std::filesystem;

namespace {

void CheckNames(const YAML::Node &map, const std::vector<std::string> &names) {
    if (!map.IsMap()) {
        throw YAML::Exception(map.Mark(), "expected \"name: value\" settings");
    }
    for (const auto &setting : map) {
        const auto name = setting.first.as<std::string>();
        if (std::find(names.begin(), names.end(), name) == names.end()) {
            throw YAML::Exception(setting.first.Mark(), "unknown setting \"" + name + "\"");
        }
    }
}

template <typename T> void Read(const YAML::Node &map, const std::string &name, T &value) {
    const YAML::Node node = map[name];
    if (!node) {
        return;
    }
    try {
        value = node.as<T>();
    } catch (const YAML::Exception &) {
        throw YAML::Exception(node.Mark(), "wrong value for \"" + name + "\"");
    }
}

template <typename T>
void ReadChoice(const YAML::Node &map, const std::string &name,
                const std::vector<std::pair<std::string, T>> &choices, T &value) {
    std::string chosen;
    Read(map, name, chosen);
    if (chosen.empty()) {
        return;
    }
    std::string known;
    for (const auto &[text, choice] : choices) {
        if (text == chosen) {
            value = choice;
            return;
        }
        known += (known.empty() ? "" : ", ") + text;
    }
    throw YAML::Exception(map[name].Mark(), "\"" + name + "\" must be one of: " + known);
}

void ReadFraction(const YAML::Node &map, const std::string &name, float &value) {
    Read(map, name, value);
    if (!(value >= 0.0f && value <= 1.0f)) {
        throw YAML::Exception(map[name].Mark(), "\"" + name + "\" must be from 0 to 1");
    }
}

std::string ReadPath(const YAML::Node &map, const std::string &name, const fs::path &folder) {
    std::string path;
    Read(map, name, path);
    if (path.empty()) {
        throw YAML::Exception(map.Mark(), "\"" + name + "\" is missing");
    }
    const auto full = folder / path;
    if (!fs::is_regular_file(full)) {
        throw YAML::Exception(map[name].Mark(), "no such file: " + full.string());
    }
    return full.string();
}

std::vector<std::string> ReadLabels(const std::string &path) {
    std::vector<std::string> labels;
    std::ifstream file(path);
    for (std::string line; std::getline(file, line);) {
        const auto end = line.find_last_not_of(" \t\r");
        labels.push_back(line.substr(0, end == std::string::npos ? 0 : end + 1));
    }
    return labels;
}

DetectorConfig Parse(const std::string &path) {
    const YAML::Node yaml = YAML::LoadFile(path);
    const auto folder = fs::path(path).parent_path();
    DetectorConfig config;

    CheckNames(yaml, {"model", "labels", "confidence", "running", "overlay", "input", "output"});
    config.model = ReadPath(yaml, "model", folder);
    config.labels = ReadLabels(ReadPath(yaml, "labels", folder));
    if (std::all_of(config.labels.begin(), config.labels.end(), std::mem_fn(&std::string::empty))) {
        throw YAML::Exception(yaml["labels"].Mark(), "the labels file has no class names");
    }
    ReadFraction(yaml, "confidence", config.confidence);
    Read(yaml, "running", config.running);
    Read(yaml, "overlay", config.overlay);

    if (const auto input = yaml["input"]) {
        CheckNames(input, {"color", "resize", "mean", "std"});
        ReadChoice(input, "color", {{"rgb", false}, {"bgr", true}}, config.bgr);
        ReadChoice(input, "resize", {{"letterbox", false}, {"stretch", true}}, config.stretch);
        Read(input, "mean", config.mean);
        Read(input, "std", config.std_dev);
        if (std::count(config.std_dev.begin(), config.std_dev.end(), 0.0f) > 0) {
            throw YAML::Exception(input["std"].Mark(), "\"std\" cannot be 0");
        }
    }

    const auto output = yaml["output"];
    if (output) {
        CheckNames(output, {"format", "nms"});
        ReadChoice(output, "format",
                   {{"yolo", OutputFormat::Yolo},
                    {"yolo-objectness", OutputFormat::YoloObjectness},
                    {"detr", OutputFormat::Detr},
                    {"boxes", OutputFormat::Boxes}},
                   config.format);
    }
    // Other formats have no overlaps.
    if (config.format == OutputFormat::Yolo || config.format == OutputFormat::YoloObjectness) {
        config.nms = 0.45f;
    }
    if (output) {
        ReadFraction(output, "nms", config.nms);
    }
    return config;
}

} // namespace

std::optional<DetectorConfig> DetectorConfig::Load(const std::string &path) {
    try {
        return Parse(path);
    } catch (const YAML::BadFile &) {
        ERROR_PRINT("Cannot open --detector-config %s", path.c_str());
    } catch (const YAML::Exception &ex) {
        const auto line = ex.mark.is_null() ? "" : ", line " + std::to_string(ex.mark.line + 1);
        ERROR_PRINT("%s%s: %s", path.c_str(), line.c_str(), ex.msg.c_str());
    }
    return std::nullopt;
}
