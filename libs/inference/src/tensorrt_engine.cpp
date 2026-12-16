#include "tagger/inference/tensorrt_engine.hpp"

#include "tagger/inference/inference_runtime.hpp"

#include <NvInferRuntime.h>
#include <cuda_runtime_api.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace tagger::inference {
namespace {

class TensorRtLogger final : public nvinfer1::ILogger {
 public:
  void log(Severity severity, const char* message) noexcept override {
    if (severity <= Severity::kERROR) {
      try {
        lastError = message == nullptr ? "unknown TensorRT error" : message;
      } catch (...) {
      }
    }
  }

  std::string lastError;
};

[[noreturn]] void throwCuda(cudaError_t error, const char* operation) {
  throw std::runtime_error(std::string(operation) + " failed: " + cudaGetErrorString(error));
}

void checkCuda(cudaError_t error, const char* operation) {
  if (error != cudaSuccess) throwCuda(error, operation);
}

std::vector<std::byte> readPlan(const std::filesystem::path& path) {
  if (!std::filesystem::is_regular_file(path)) {
    throw std::invalid_argument("TensorRT plan path is not a regular file");
  }
  const std::uintmax_t rawSize = std::filesystem::file_size(path);
  if (rawSize == 0 || rawSize > static_cast<std::uintmax_t>(std::numeric_limits<std::size_t>::max())) {
    throw std::invalid_argument("TensorRT plan size is invalid");
  }
  std::vector<std::byte> bytes(static_cast<std::size_t>(rawSize));
  std::ifstream file(path, std::ios::binary);
  if (!file || !file.read(reinterpret_cast<char*>(bytes.data()),
                          static_cast<std::streamsize>(bytes.size()))) {
    throw std::runtime_error("Failed to read TensorRT plan: " + path.string());
  }
  return bytes;
}

std::size_t positiveDimension(std::int64_t value, const char* role) {
  if (value <= 0 || static_cast<std::uint64_t>(value) >
                        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
    throw std::runtime_error(std::string("TensorRT plan has invalid ") + role + " dimension");
  }
  return static_cast<std::size_t>(value);
}

}  // namespace

class TensorRtEngine::Impl {
 public:
  Impl(const std::filesystem::path& planPath, TensorRtEngineOptions options) {
    if (options.modelId.empty() || options.revision.empty()) {
      throw std::invalid_argument("TensorRT model identity must not be empty");
    }
    if (options.deviceIndex < 0) {
      throw std::invalid_argument("TensorRT CUDA device index must not be negative");
    }
    checkCuda(cudaSetDevice(options.deviceIndex), "cudaSetDevice");
    deviceIndex_ = options.deviceIndex;

    const std::vector<std::byte> plan = readPlan(planPath);
    runtime_.reset(nvinfer1::createInferRuntime(logger_));
    if (!runtime_) throwTensorRt("TensorRT runtime creation failed");
    engine_.reset(runtime_->deserializeCudaEngine(plan.data(), plan.size()));
    if (!engine_) throwTensorRt("TensorRT plan deserialization failed");
    context_.reset(engine_->createExecutionContext());
    if (!context_) throwTensorRt("TensorRT execution context creation failed");

    initializeModelInfo(std::move(options));
    checkCuda(cudaStreamCreateWithFlags(&stream_, cudaStreamNonBlocking), "cudaStreamCreateWithFlags");
  }

  ~Impl() {
    if (deviceIndex_ >= 0) static_cast<void>(cudaSetDevice(deviceIndex_));
    if (stream_ != nullptr) static_cast<void>(cudaStreamDestroy(stream_));
    if (deviceOutput_ != nullptr) static_cast<void>(cudaFree(deviceOutput_));
    if (deviceInput_ != nullptr) static_cast<void>(cudaFree(deviceInput_));
  }

  const ModelInfo& modelInfo() const noexcept { return modelInfo_; }

  BatchConfidences predict(std::span<const TensorInput> inputs) {
    validateInferenceInputs(inputs, modelInfo_);
    checkCuda(cudaSetDevice(deviceIndex_), "cudaSetDevice");
    const std::size_t imageElements = tensorElementCount(modelInfo_.input);
    if (inputs.size() > std::numeric_limits<std::size_t>::max() / imageElements) {
      throw std::invalid_argument("TensorRT batch tensor element count overflows size_t");
    }
    const std::size_t inputElements = inputs.size() * imageElements;
    const std::size_t outputElements = inputs.size() * modelInfo_.outputCount;
    resizeDeviceBuffer(deviceInput_, inputCapacityBytes_, inputElements * sizeof(float));
    resizeDeviceBuffer(deviceOutput_, outputCapacityBytes_, outputElements * sizeof(float));
    hostInput_.resize(inputElements);
    hostOutput_.resize(outputElements);
    for (std::size_t index = 0; index < inputs.size(); ++index) {
      std::memcpy(hostInput_.data() + index * imageElements, inputs[index].values.data(),
                  imageElements * sizeof(float));
    }

    const nvinfer1::Dims4 inputShape(static_cast<std::int32_t>(inputs.size()),
                                    static_cast<std::int32_t>(modelInfo_.input.height),
                                    static_cast<std::int32_t>(modelInfo_.input.width),
                                    static_cast<std::int32_t>(modelInfo_.input.channels));
    if (!context_->setInputShape(modelInfo_.inputName.c_str(), inputShape)) {
      throwTensorRt("TensorRT rejected the requested input shape");
    }
    const nvinfer1::Dims outputShape = context_->getTensorShape(modelInfo_.outputName.c_str());
    if (outputShape.nbDims != 2 || outputShape.d[0] != static_cast<std::int64_t>(inputs.size()) ||
        outputShape.d[1] != static_cast<std::int64_t>(modelInfo_.outputCount)) {
      throw std::runtime_error("TensorRT runtime output shape does not match model metadata");
    }
    const nvinfer1::Dims inputStrides = context_->getTensorStrides(modelInfo_.inputName.c_str());
    const nvinfer1::Dims outputStrides = context_->getTensorStrides(modelInfo_.outputName.c_str());
    const std::int64_t expectedImageStride =
        static_cast<std::int64_t>(modelInfo_.input.height * modelInfo_.input.width *
                                  modelInfo_.input.channels);
    if (inputStrides.nbDims != 4 || inputStrides.d[0] != expectedImageStride ||
        inputStrides.d[1] != static_cast<std::int64_t>(modelInfo_.input.width *
                                                       modelInfo_.input.channels) ||
        inputStrides.d[2] != static_cast<std::int64_t>(modelInfo_.input.channels) ||
        inputStrides.d[3] != 1 || outputStrides.nbDims != 2 ||
        outputStrides.d[0] != static_cast<std::int64_t>(modelInfo_.outputCount) ||
        outputStrides.d[1] != 1) {
      throw std::runtime_error("TensorRT tensor strides are not contiguous row-major storage");
    }
    if (!context_->setTensorAddress(modelInfo_.inputName.c_str(), deviceInput_) ||
        !context_->setTensorAddress(modelInfo_.outputName.c_str(), deviceOutput_)) {
      throwTensorRt("TensorRT failed to bind tensor addresses");
    }

    checkCuda(cudaMemcpyAsync(deviceInput_, hostInput_.data(), inputElements * sizeof(float),
                              cudaMemcpyHostToDevice, stream_),
              "TensorRT input copy");
    if (!context_->enqueueV3(stream_)) throwTensorRt("TensorRT enqueue failed");
    checkCuda(cudaMemcpyAsync(hostOutput_.data(), deviceOutput_, outputElements * sizeof(float),
                              cudaMemcpyDeviceToHost, stream_),
              "TensorRT output copy");
    checkCuda(cudaStreamSynchronize(stream_), "TensorRT stream synchronization");

    BatchConfidences result(inputs.size(), ImageConfidences(modelInfo_.outputCount));
    for (std::size_t index = 0; index < result.size(); ++index) {
      std::copy_n(hostOutput_.data() + index * modelInfo_.outputCount, modelInfo_.outputCount,
                  result[index].begin());
    }
    validateBatchConfidences(result, inputs.size(), modelInfo_.outputCount);
    return result;
  }

 private:
  template <typename T>
  using TrtPtr = std::unique_ptr<T>;

  [[noreturn]] void throwTensorRt(const char* message) const {
    if (logger_.lastError.empty()) throw std::runtime_error(message);
    throw std::runtime_error(std::string(message) + ": " + logger_.lastError);
  }

  void initializeModelInfo(TensorRtEngineOptions options) {
    if (engine_->getNbIOTensors() != 2 || engine_->getNbOptimizationProfiles() != 1) {
      throw std::runtime_error(
          "TensorRT engine requires exactly one input, one output, and one optimization profile");
    }
    const char* inputName = nullptr;
    const char* outputName = nullptr;
    for (std::int32_t index = 0; index < engine_->getNbIOTensors(); ++index) {
      const char* name = engine_->getIOTensorName(index);
      if (name == nullptr) throw std::runtime_error("TensorRT plan contains an unnamed I/O tensor");
      switch (engine_->getTensorIOMode(name)) {
        case nvinfer1::TensorIOMode::kINPUT:
          if (inputName != nullptr) throw std::runtime_error("TensorRT plan has multiple inputs");
          inputName = name;
          break;
        case nvinfer1::TensorIOMode::kOUTPUT:
          if (outputName != nullptr) throw std::runtime_error("TensorRT plan has multiple outputs");
          outputName = name;
          break;
        default:
          throw std::runtime_error("TensorRT plan has a tensor with unknown I/O mode");
      }
    }
    if (inputName == nullptr || outputName == nullptr) {
      throw std::runtime_error("TensorRT plan input/output discovery failed");
    }
    if (engine_->getTensorDataType(inputName) != nvinfer1::DataType::kFLOAT ||
        engine_->getTensorDataType(outputName) != nvinfer1::DataType::kFLOAT) {
      throw std::runtime_error("TensorRT public input and output tensors must use FP32 elements");
    }
    if (engine_->getTensorFormat(inputName, 0) != nvinfer1::TensorFormat::kLINEAR ||
        engine_->getTensorFormat(outputName, 0) != nvinfer1::TensorFormat::kLINEAR ||
        engine_->getTensorVectorizedDim(inputName, 0) != -1 ||
        engine_->getTensorVectorizedDim(outputName, 0) != -1) {
      throw std::runtime_error(
          "TensorRT runtime currently requires non-vectorized kLINEAR input and output plans");
    }

    const nvinfer1::Dims input = engine_->getTensorShape(inputName);
    const nvinfer1::Dims output = engine_->getTensorShape(outputName);
    const nvinfer1::Dims minimum =
        engine_->getProfileShape(inputName, 0, nvinfer1::OptProfileSelector::kMIN);
    const nvinfer1::Dims maximum =
        engine_->getProfileShape(inputName, 0, nvinfer1::OptProfileSelector::kMAX);
    if (input.nbDims != 4 || input.d[0] != -1 || input.d[3] != 3 || output.nbDims != 2 ||
        output.d[0] != -1 || minimum.nbDims != 4 || minimum.d[0] != 1 ||
        minimum.d[1] != input.d[1] || minimum.d[2] != input.d[2] ||
        minimum.d[3] != input.d[3] || maximum.nbDims != 4 ||
        maximum.d[0] > std::numeric_limits<std::int32_t>::max() ||
        maximum.d[1] != input.d[1] || maximum.d[2] != input.d[2] ||
        maximum.d[3] != input.d[3]) {
      throw std::runtime_error(
          "TensorRT engine requires dynamic NHWC input [batch,height,width,3] and output [batch,tags]");
    }

    modelInfo_ = {
        std::move(options.modelId),
        std::move(options.revision),
        inputName,
        outputName,
        {TensorLayout::nhwc, positiveDimension(input.d[1], "input height"),
         positiveDimension(input.d[2], "input width"), 3},
        positiveDimension(output.d[1], "output"),
        positiveDimension(maximum.d[0], "maximum batch"),
    };
    validateModelInfo(modelInfo_);
  }

  static void resizeDeviceBuffer(void*& pointer, std::size_t& capacity, std::size_t required) {
    if (required <= capacity) return;
    if (pointer != nullptr) checkCuda(cudaFree(pointer), "cudaFree");
    pointer = nullptr;
    capacity = 0;
    checkCuda(cudaMalloc(&pointer, required), "cudaMalloc");
    capacity = required;
  }

  TensorRtLogger logger_;
  TrtPtr<nvinfer1::IRuntime> runtime_;
  TrtPtr<nvinfer1::ICudaEngine> engine_;
  TrtPtr<nvinfer1::IExecutionContext> context_;
  ModelInfo modelInfo_;
  int deviceIndex_ = -1;
  cudaStream_t stream_ = nullptr;
  void* deviceInput_ = nullptr;
  void* deviceOutput_ = nullptr;
  std::size_t inputCapacityBytes_ = 0;
  std::size_t outputCapacityBytes_ = 0;
  std::vector<float> hostInput_;
  std::vector<float> hostOutput_;
};

TensorRtPlatformIdentity currentTensorRtPlatformIdentity(int deviceIndex) {
  if (deviceIndex < 0) {
    throw std::invalid_argument("TensorRT CUDA device index must not be negative");
  }
  checkCuda(cudaSetDevice(deviceIndex), "cudaSetDevice");
  int runtimeVersion = 0;
  int driverVersion = 0;
  int major = 0;
  int minor = 0;
  cudaDeviceProp properties{};
  checkCuda(cudaRuntimeGetVersion(&runtimeVersion), "cudaRuntimeGetVersion");
  checkCuda(cudaDriverGetVersion(&driverVersion), "cudaDriverGetVersion");
  checkCuda(cudaDeviceGetAttribute(&major, cudaDevAttrComputeCapabilityMajor, deviceIndex),
            "CUDA compute capability major query");
  checkCuda(cudaDeviceGetAttribute(&minor, cudaDevAttrComputeCapabilityMinor, deviceIndex),
            "CUDA compute capability minor query");
  checkCuda(cudaGetDeviceProperties(&properties, deviceIndex), "cudaGetDeviceProperties");
  constexpr char hex[] = "0123456789abcdef";
  std::string gpuUuid = "GPU-";
  gpuUuid.reserve(36 + 4);
  for (int index = 0; index < 16; ++index) {
    if (index == 4 || index == 6 || index == 8 || index == 10) gpuUuid.push_back('-');
    const unsigned char value = static_cast<unsigned char>(properties.uuid.bytes[index]);
    gpuUuid.push_back(hex[value >> 4]);
    gpuUuid.push_back(hex[value & 0x0f]);
  }
  return {std::to_string(NV_TENSORRT_MAJOR) + "." + std::to_string(NV_TENSORRT_MINOR) +
              "." + std::to_string(NV_TENSORRT_PATCH),
          runtimeVersion, driverVersion, std::move(gpuUuid), major, minor};
}

TensorRtBuildIdentity currentTensorRtBuildIdentity(
    const InferenceModelIdentity& modelIdentity,
    std::size_t minimumBatchSize, std::size_t optimalBatchSize,
    std::size_t maximumBatchSize, std::string inputFormat,
    std::string outputFormat, int builderOptimizationLevel,
    int maximumAuxStreams, int deviceIndex) {
  TensorRtBuildIdentity identity{
      modelIdentity.modelId,
      modelIdentity.semanticModelSha256,
      modelIdentity.sourceArtifactSha256,
      modelIdentity.vocabularySha256,
      modelIdentity.preprocessVersion,
      currentTensorRtPlatformIdentity(deviceIndex),
      minimumBatchSize,
      optimalBatchSize,
      maximumBatchSize,
      std::move(inputFormat),
      std::move(outputFormat),
      builderOptimizationLevel,
      maximumAuxStreams,
  };
  validateTensorRtBuildIdentity(identity);
  return identity;
}

TensorRtBuildIdentity currentTensorRtBuildIdentity(
    std::string modelId, const std::filesystem::path& semanticModelPath,
    const std::filesystem::path& sourceArtifactPath,
    const std::filesystem::path& vocabularyPath, int preprocessVersion,
    std::size_t minimumBatchSize, std::size_t optimalBatchSize,
    std::size_t maximumBatchSize, std::string inputFormat,
    std::string outputFormat, int builderOptimizationLevel,
    int maximumAuxStreams, int deviceIndex) {
  const InferenceModelIdentity modelIdentity{
      std::move(modelId),
      sha256File(semanticModelPath),
      sha256File(sourceArtifactPath),
      sha256File(vocabularyPath),
      preprocessVersion,
  };
  return currentTensorRtBuildIdentity(
      modelIdentity, minimumBatchSize, optimalBatchSize, maximumBatchSize,
      std::move(inputFormat), std::move(outputFormat), builderOptimizationLevel,
      maximumAuxStreams, deviceIndex);
}

TensorRtEngine::TensorRtEngine(const std::filesystem::path& planPath,
                               TensorRtEngineOptions options)
    : impl_(std::make_unique<Impl>(planPath, std::move(options))) {}

TensorRtEngine::~TensorRtEngine() = default;
TensorRtEngine::TensorRtEngine(TensorRtEngine&&) noexcept = default;
TensorRtEngine& TensorRtEngine::operator=(TensorRtEngine&&) noexcept = default;

const ModelInfo& TensorRtEngine::modelInfo() const noexcept { return impl_->modelInfo(); }

BatchConfidences TensorRtEngine::predict(std::span<const TensorInput> inputs) {
  return impl_->predict(inputs);
}

void registerCachedTensorRtEngineFactory(EngineRegistry& registry,
                                         const std::filesystem::path& cacheRoot,
                                         TensorRtBuildIdentity identity,
                                         int deviceIndex) {
  registry.registerFactory(
      InferenceBackend::tensorRt,
      [cacheRoot, identity = std::move(identity), deviceIndex]() mutable
          -> std::unique_ptr<InferenceEngine> {
        const std::filesystem::path artifactDirectory =
            cacheRoot / tensorRtCacheKey(identity);
        if (!std::filesystem::exists(artifactDirectory)) {
          throw BackendUnavailableError("TensorRT plan cache miss");
        }
        return std::make_unique<TensorRtEngine>(
            loadCachedTensorRtEngine(cacheRoot, identity, deviceIndex));
      });
}

TensorRtEngine loadCachedTensorRtEngine(const std::filesystem::path& cacheRoot,
                                        const TensorRtBuildIdentity& identity,
                                        int deviceIndex) {
  if (identity.platform != currentTensorRtPlatformIdentity(deviceIndex)) {
    throw std::invalid_argument(
        "TensorRT cache identity does not match the current runtime or GPU");
  }
  const TensorRtCacheArtifact artifact = loadTensorRtPlan(cacheRoot, identity);
  return TensorRtEngine(artifact.planPath,
                        {identity.modelId, artifact.cacheKey, deviceIndex});
}

}  // namespace tagger::inference
