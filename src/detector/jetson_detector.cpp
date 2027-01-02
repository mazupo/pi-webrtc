#include "detector/jetson_detector.h"

#include <fstream>

#include <NvInfer.h>
#include <cuda_runtime_api.h>

#include "common/logging.h"
#include "common/nvidia/nv_dma_buffer.h"
#include "common/shared_library.h"
#include "detector/model_input.h"
#include "detector/output_reader.h"

#define CUDA_CHECK(call)                                                                           \
    do {                                                                                           \
        cudaError_t err = (call);                                                                  \
        if (err != cudaSuccess) {                                                                  \
            ERROR_PRINT("CUDA error %s:%d: %s", __FILE__, __LINE__, cudaGetErrorString(err));      \
            return false;                                                                          \
        }                                                                                          \
    } while (0)

class TrtLogger : public nvinfer1::ILogger {
  public:
    void log(Severity severity, const char *msg) noexcept override {
        switch (severity) {
            case Severity::kINTERNAL_ERROR:
            case Severity::kERROR:
                ERROR_PRINT("[TRT] %s", msg);
                break;
            case Severity::kWARNING:
                DEBUG_PRINT("[TRT] %s", msg);
                break;
            default:
                break;
        }
    }
};

static TrtLogger g_trt_logger;

static nvinfer1::IRuntime *CreateRuntime() {
    const std::string name = "libnvinfer.so." + std::to_string(NV_TENSORRT_MAJOR);
    void *library = OpenSharedLibrary(name.c_str());
    if (!library) {
        ERROR_PRINT("Object detection needs TensorRT %d: %s", NV_TENSORRT_MAJOR, dlerror());
        return nullptr;
    }

    decltype(createInferRuntime_INTERNAL) *create = nullptr;
    if (!LoadFunction(library, "createInferRuntime_INTERNAL", create)) {
        ERROR_PRINT("%s is not a TensorRT library", name.c_str());
        return nullptr;
    }
    return static_cast<nvinfer1::IRuntime *>(create(&g_trt_logger, NV_TENSORRT_VERSION));
}

static int64_t Volume(const nvinfer1::Dims &dims) {
    int64_t volume = 1;
    for (int i = 0; i < dims.nbDims; ++i) {
        volume *= dims.d[i];
    }
    return volume;
}

struct JetsonDetector::TrtEngine {
    std::unique_ptr<nvinfer1::IRuntime> runtime;
    std::unique_ptr<nvinfer1::ICudaEngine> engine;
    std::unique_ptr<nvinfer1::IExecutionContext> context;
    cudaStream_t stream = nullptr;

    void *d_input = nullptr;

    struct Output {
        void *d_data = nullptr;
        std::vector<float> h_data;
    };
    std::vector<Output> outputs;
    std::unique_ptr<OutputReader> reader;

    ~TrtEngine() {
        if (d_input)
            cudaFree(d_input);
        for (auto &output : outputs) {
            cudaFree(output.d_data);
        }
        if (stream)
            cudaStreamDestroy(stream);
    }
};

std::unique_ptr<JetsonDetector> JetsonDetector::Create(const DetectorConfig &config) {
    std::unique_ptr<JetsonDetector> detector(new JetsonDetector(config));
    if (!detector->InitEngine()) {
        return nullptr;
    }
    INFO_PRINT("Object detection uses %s", config.model.c_str());
    return detector;
}

JetsonDetector::JetsonDetector(const DetectorConfig &config)
    : config_(config),
      engine_(std::make_unique<TrtEngine>()) {}

JetsonDetector::~JetsonDetector() = default;

bool JetsonDetector::InitEngine() {
    std::ifstream file(config_.model, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        ERROR_PRINT("Cannot open engine file: %s", config_.model.c_str());
        return false;
    }

    size_t file_size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<char> engine_data(file_size);
    if (!file.read(engine_data.data(), file_size)) {
        ERROR_PRINT("Failed to read engine file: %s", config_.model.c_str());
        return false;
    }
    file.close();
    INFO_PRINT("Loaded engine file: %s (%zu bytes)", config_.model.c_str(), file_size);

    engine_->runtime.reset(CreateRuntime());
    if (!engine_->runtime) {
        return false;
    }

    engine_->engine.reset(
        engine_->runtime->deserializeCudaEngine(engine_data.data(), engine_data.size()));
    if (!engine_->engine) {
        ERROR_PRINT("Cannot load %s. Convert the model again with the TensorRT of this Jetson.",
                    config_.model.c_str());
        return false;
    }

    engine_->context.reset(engine_->engine->createExecutionContext());
    if (!engine_->context) {
        ERROR_PRINT("Failed to create execution context");
        return false;
    }

    CUDA_CHECK(cudaStreamCreateWithFlags(&engine_->stream, cudaStreamNonBlocking));

    auto &engine = *engine_->engine;
    auto &context = *engine_->context;
    std::vector<OutputTensor> outputs;
    std::string input_name;
    for (int i = 0; i < engine.getNbIOTensors(); ++i) {
        const char *name = engine.getIOTensorName(i);
        if (engine.getTensorDataType(name) != nvinfer1::DataType::kFLOAT) {
            ERROR_PRINT("%s: \"%s\" is not FP32. Export the model with FP32 input and output.",
                        config_.model.c_str(), name);
            return false;
        }
        if (engine.getTensorIOMode(name) == nvinfer1::TensorIOMode::kOUTPUT) {
            outputs.push_back({name});
        } else if (input_name.empty()) {
            input_name = name;
        } else {
            ERROR_PRINT("%s has more than one input", config_.model.c_str());
            return false;
        }
    }

    auto input = engine.getTensorShape(input_name.c_str());
    if (input.nbDims == 4 && input.d[0] == -1) {
        input.d[0] = 1;
        context.setInputShape(input_name.c_str(), input);
    }
    if (input.nbDims != 4 || input.d[0] != 1 || input.d[1] != 3 || input.d[2] <= 0 ||
        input.d[3] <= 0) {
        ERROR_PRINT("%s: the input must be [1, 3, height, width] with a fixed size",
                    config_.model.c_str());
        return false;
    }
    infer_height_ = input.d[2];
    infer_width_ = input.d[3];
    CUDA_CHECK(cudaMalloc(&engine_->d_input, Volume(input) * sizeof(float)));
    context.setTensorAddress(input_name.c_str(), engine_->d_input);

    engine_->outputs.resize(outputs.size());
    for (size_t i = 0; i < outputs.size(); ++i) {
        const auto shape = context.getTensorShape(outputs[i].name.c_str());
        if (Volume(shape) <= 0) {
            ERROR_PRINT("%s: the output \"%s\" must have a fixed size", config_.model.c_str(),
                        outputs[i].name.c_str());
            return false;
        }
        auto &output = engine_->outputs[i];
        output.h_data.resize(Volume(shape));
        CUDA_CHECK(cudaMalloc(&output.d_data, output.h_data.size() * sizeof(float)));
        context.setTensorAddress(outputs[i].name.c_str(), output.d_data);
        outputs[i].shape.assign(shape.d, shape.d + shape.nbDims);
        outputs[i].data = output.h_data.data();
    }

    engine_->reader = OutputReader::Create(config_, outputs, infer_width_, infer_height_);
    return engine_->reader != nullptr;
}

bool JetsonDetector::RunModel(const FrameBufferRef &frame, const PictureFit &fit) {
    const auto &picture = static_cast<NvDmaBuffer *>(frame->token())->picture();
    WriteModelInput(picture, {fit.left, fit.top, fit.width, fit.height},
                    static_cast<float *>(engine_->d_input), infer_width_, infer_height_,
                    config_.bgr, config_.mean, config_.std_dev, engine_->stream);
    if (!engine_->context->enqueueV3(engine_->stream)) {
        return false;
    }
    for (auto &output : engine_->outputs) {
        if (cudaMemcpyAsync(output.h_data.data(), output.d_data,
                            output.h_data.size() * sizeof(float), cudaMemcpyDeviceToHost,
                            engine_->stream) != cudaSuccess) {
            return false;
        }
    }
    return cudaStreamSynchronize(engine_->stream) == cudaSuccess;
}

std::optional<DetectionResults> JetsonDetector::Detect(const FrameBufferRef &frame) {
    const auto fit = PictureFit::Of(frame->width(), frame->height(), infer_width_, infer_height_,
                                    config_.stretch);
    if (!RunModel(frame, fit)) {
        if (const int count = failures_.Add()) {
            ERROR_PRINT("%s failed on %d frames. CUDA says: %s", config_.model.c_str(), count,
                        cudaGetErrorString(cudaGetLastError()));
        }
        return std::nullopt;
    }
    DetectionResults results;
    results.boxes = engine_->reader->Read(fit);
    results.src_width = frame->width();
    results.src_height = frame->height();
    results.timestamp_us =
        frame->timestamp().tv_sec * int64_t{1000000} + frame->timestamp().tv_usec;
    return results;
}
