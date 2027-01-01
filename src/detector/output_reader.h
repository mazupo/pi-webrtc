#ifndef OUTPUT_READER_H_
#define OUTPUT_READER_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "detector/detection_result.h"
#include "detector/detector_config.h"

// Where the picture is in the model input.
struct PictureFit {
    int picture_width = 0;
    int picture_height = 0;
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;

    static PictureFit Of(int picture_width, int picture_height, int input_width, int input_height,
                         bool stretch);
};

struct OutputTensor {
    std::string name;
    std::vector<int64_t> shape;
    const float *data = nullptr;
};

class OutputReader {
  public:
    // Null if the outputs do not fit. Their data must stay in place.
    static std::unique_ptr<OutputReader> Create(const DetectorConfig &config,
                                                const std::vector<OutputTensor> &outputs,
                                                int input_width, int input_height);

    std::vector<BBox> Read(const PictureFit &fit);

  private:
    // One row per box.
    struct Table {
        const float *data = nullptr;
        int rows = 0;
        int columns = 0;
        bool by_column = false; // column after column

        float At(int row, int column) const {
            return by_column ? data[column * rows + row] : data[row * columns + column];
        }
    };
    struct Candidate {
        float x1, y1, x2, y2; // in the model input
        float score;
        int class_id;
    };

    DetectorConfig config_;
    int input_width_;
    int input_height_;
    Table boxes_;
    Table scores_; // Detr only
    int first_score_ = 0;
    bool warned_ = false;

    OutputReader(const DetectorConfig &config, int input_width, int input_height);

    std::string Bind(const std::vector<OutputTensor> &outputs);
    void FindBestClasses(std::vector<float> &scores, std::vector<int> &classes) const;
    std::vector<Candidate> FindCandidates() const; // best first
    void RemoveOverlaps(std::vector<Candidate> &candidates) const;
};

#endif // OUTPUT_READER_H_
