#include "detector/output_reader.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "common/logging.h"

namespace {

std::string ShapeText(const std::vector<int64_t> &shape) {
    std::string text;
    for (auto size : shape) {
        text += (text.empty() ? "" : ", ") + std::to_string(size);
    }
    return "[" + text + "]";
}

std::string OutputsText(const std::vector<OutputTensor> &outputs) {
    std::string text;
    for (const auto &output : outputs) {
        text += (text.empty() ? "" : ", ") + output.name + " " + ShapeText(output.shape);
    }
    return text;
}

const OutputTensor *Find(const std::vector<OutputTensor> &outputs, const std::string &name) {
    const auto it = std::find_if(outputs.begin(), outputs.end(), [&](const OutputTensor &output) {
        return output.name == name;
    });
    return it == outputs.end() ? nullptr : &*it;
}

} // namespace

PictureFit PictureFit::Of(int picture_width, int picture_height, int input_width, int input_height,
                          bool stretch) {
    PictureFit fit{picture_width, picture_height, 0, 0, input_width, input_height};
    if (!stretch) {
        const float scale = std::min(static_cast<float>(input_width) / picture_width,
                                     static_cast<float>(input_height) / picture_height);
        // The scaler needs even numbers.
        const auto even = [scale](int size, int limit) {
            return std::min<int>(std::lround(size * scale / 2) * 2, limit);
        };
        fit.width = even(picture_width, input_width);
        fit.height = even(picture_height, input_height);
        fit.left = (input_width - fit.width) / 4 * 2;
        fit.top = (input_height - fit.height) / 4 * 2;
    }
    return fit;
}

OutputReader::OutputReader(const DetectorConfig &config, int input_width, int input_height)
    : config_(config),
      input_width_(input_width),
      input_height_(input_height) {}

std::unique_ptr<OutputReader> OutputReader::Create(const DetectorConfig &config,
                                                   const std::vector<OutputTensor> &outputs,
                                                   int input_width, int input_height) {
    std::unique_ptr<OutputReader> reader(new OutputReader(config, input_width, input_height));
    const std::string problem = reader->Bind(outputs);
    if (!problem.empty()) {
        ERROR_PRINT("%s: %s. The model has: %s", config.model.c_str(), problem.c_str(),
                    OutputsText(outputs).c_str());
        return nullptr;
    }
    return reader;
}

// Returns the problem, if any.
std::string OutputReader::Bind(const std::vector<OutputTensor> &outputs) {
    const int labels = config_.labels.size();
    const auto table = [](const OutputTensor &output) {
        return Table{output.data, static_cast<int>(output.shape[1]),
                     static_cast<int>(output.shape[2])};
    };
    const auto is_table = [](const OutputTensor *output) {
        return output && output->shape.size() == 3 && output->shape[0] == 1 &&
               output->shape[1] > 0 && output->shape[2] > 0;
    };

    if (config_.format == OutputFormat::Detr) {
        const auto *dets = Find(outputs, "dets");
        const auto *scores = Find(outputs, "labels");
        if (!is_table(dets) || !is_table(scores) || dets->shape[2] != 4 ||
            dets->shape[1] != scores->shape[1]) {
            return "format detr needs the outputs dets [1, N, 4] and labels [1, N, classes]";
        }
        boxes_ = table(*dets);
        scores_ = table(*scores);
        // RF-DETR has an extra background class.
        if (labels > scores_.columns) {
            return "the labels file has " + std::to_string(labels) + " lines, the model has only " +
                   std::to_string(scores_.columns) + " classes";
        }
        return "";
    }

    if (outputs.size() != 1 || !is_table(&outputs[0])) {
        return "this output format needs a single output, such as [1, 84, 8400]";
    }
    boxes_ = table(outputs[0]);

    if (config_.format == OutputFormat::Boxes) {
        return boxes_.columns == 6 ? "" : "format boxes needs one output [1, N, 6]";
    }

    first_score_ = config_.format == OutputFormat::Yolo ? 4 : 5;
    if (config_.format == OutputFormat::Yolo && boxes_.columns != first_score_ + labels &&
        boxes_.rows < boxes_.columns) {
        std::swap(boxes_.rows, boxes_.columns);
        boxes_.by_column = true;
    }
    if (boxes_.columns != first_score_ + labels) {
        return "the labels file has " + std::to_string(labels) +
               " lines, but read in this output format the model has " +
               std::to_string(boxes_.columns - first_score_) + " classes";
    }
    return "";
}

void OutputReader::FindBestClasses(std::vector<float> &scores, std::vector<int> &classes) const {
    const Table &table = config_.format == OutputFormat::Detr ? scores_ : boxes_;
    const int count = config_.labels.size();
    const auto keep_better = [&](int row, int class_id, float score) {
        const bool better = score > scores[row];
        scores[row] = better ? score : scores[row];
        classes[row] = better ? class_id : classes[row];
    };
    if (table.by_column) {
        for (int class_id = 0; class_id < count; ++class_id) {
            const float *column = table.data + (first_score_ + class_id) * table.rows;
            for (int row = 0; row < table.rows; ++row) {
                keep_better(row, class_id, column[row]);
            }
        }
    } else {
        for (int row = 0; row < table.rows; ++row) {
            const float *values = table.data + row * table.columns + first_score_;
            for (int class_id = 0; class_id < count; ++class_id) {
                keep_better(row, class_id, values[class_id]);
            }
        }
    }
}

std::vector<OutputReader::Candidate> OutputReader::FindCandidates() const {
    const bool detr = config_.format == OutputFormat::Detr;
    const float w = detr ? input_width_ : 1;
    const float h = detr ? input_height_ : 1;
    std::vector<float> scores(boxes_.rows, -std::numeric_limits<float>::infinity());
    std::vector<int> classes(boxes_.rows);
    if (config_.format != OutputFormat::Boxes) {
        FindBestClasses(scores, classes);
    }

    std::vector<Candidate> candidates;
    for (int row = 0; row < boxes_.rows; ++row) {
        float score = scores[row];
        switch (config_.format) {
            case OutputFormat::Yolo:
                break;
            case OutputFormat::YoloObjectness:
                score *= boxes_.At(row, 4);
                break;
            case OutputFormat::Detr:
                score = 1.0f / (1.0f + std::exp(-score));
                break;
            case OutputFormat::Boxes:
                score = boxes_.At(row, 4);
                classes[row] = static_cast<int>(boxes_.At(row, 5));
                break;
        }
        if (!(score >= config_.confidence)) {
            continue;
        }

        const float a = boxes_.At(row, 0);
        const float b = boxes_.At(row, 1);
        const float c = boxes_.At(row, 2);
        const float d = boxes_.At(row, 3);
        if (config_.format == OutputFormat::Boxes) {
            candidates.push_back({a, b, c, d, score, classes[row]});
        } else {
            candidates.push_back({(a - c / 2) * w, (b - d / 2) * h, (a + c / 2) * w,
                                  (b + d / 2) * h, score, classes[row]});
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate &x, const Candidate &y) {
        return x.score > y.score;
    });
    return candidates;
}

void OutputReader::RemoveOverlaps(std::vector<Candidate> &candidates) const {
    const auto overlap = [](const Candidate &a, const Candidate &b) {
        const float w = std::min(a.x2, b.x2) - std::max(a.x1, b.x1);
        const float h = std::min(a.y2, b.y2) - std::max(a.y1, b.y1);
        if (w <= 0 || h <= 0) {
            return 0.0f;
        }
        const float both = w * h;
        return both / ((a.x2 - a.x1) * (a.y2 - a.y1) + (b.x2 - b.x1) * (b.y2 - b.y1) - both);
    };
    std::vector<Candidate> kept;
    for (const auto &candidate : candidates) {
        const bool repeats = std::any_of(kept.begin(), kept.end(), [&](const Candidate &other) {
            return other.class_id == candidate.class_id && overlap(other, candidate) > config_.nms;
        });
        if (!repeats) {
            kept.push_back(candidate);
        }
    }
    candidates = std::move(kept);
}

std::vector<BBox> OutputReader::Read(const PictureFit &fit) {
    auto candidates = FindCandidates();
    if (config_.nms > 0) {
        RemoveOverlaps(candidates);
    }

    const float scale_x = static_cast<float>(fit.picture_width) / fit.width;
    const float scale_y = static_cast<float>(fit.picture_height) / fit.height;
    const auto to_picture = [](float value, int start, float scale, int end) {
        return std::clamp((value - start) * scale, 0.0f, static_cast<float>(end));
    };

    std::vector<BBox> boxes;
    for (const auto &candidate : candidates) {
        const int class_id = candidate.class_id;
        if (class_id < 0 || class_id >= static_cast<int>(config_.labels.size())) {
            if (!std::exchange(warned_, true)) {
                ERROR_PRINT("%s found class %d, but the labels file has only %zu lines",
                            config_.model.c_str(), class_id, config_.labels.size());
            }
            continue;
        }
        const float x1 = to_picture(candidate.x1, fit.left, scale_x, fit.picture_width);
        const float y1 = to_picture(candidate.y1, fit.top, scale_y, fit.picture_height);
        const float x2 = to_picture(candidate.x2, fit.left, scale_x, fit.picture_width);
        const float y2 = to_picture(candidate.y2, fit.top, scale_y, fit.picture_height);
        const std::string &label = config_.labels[class_id];
        if (!label.empty() && x2 > x1 && y2 > y1) {
            boxes.push_back({x1, y1, x2 - x1, y2 - y1, class_id, candidate.score, label});
        }
    }
    return boxes;
}
