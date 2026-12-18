#include "tagger/inference/onnx_engine.hpp"

#include "onnx_runtime_loader.hpp"
#include "tagger/inference/engine_registry.hpp"
#include "windows_ml_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tagger::inference {
namespace {

std::size_t positiveDimension(std::int64_t value, const char* name) {
  if (value <= 0 || static_cast<std::uint64_t>(value) >
                        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
    throw std::runtime_error(std::string("ONNX model has invalid ") + name + " dimension");
  }
  return static_cast<std::size_t>(value);
}

void requireFloatTensor(const Ort::TypeInfo& typeInfo, const char* role) {
  const auto tensorInfo = typeInfo.GetTensorTypeAndShapeInfo();
  if (tensorInfo.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
    throw std::runtime_error(std::string("ONNX ") + role + " must use FP32 elements");
  }
}

void appendCudaProvider(Ort::SessionOptions& sessionOptions,
                        const std::unordered_map<std::string, std::string>& options) {
  // Use the stable API table: the CUDAProviderOptions C++ wrapper is absent
  // from ORT 1.22, even though its V2 CUDA API is available.
  const auto& api = Ort::GetApi();
  OrtCUDAProviderOptionsV2* raw = nullptr;
  Ort::ThrowOnError(api.CreateCUDAProviderOptions(&raw));
  const auto release = [&api](OrtCUDAProviderOptionsV2* value) {
    api.ReleaseCUDAProviderOptions(value);
  };
  const std::unique_ptr<OrtCUDAProviderOptionsV2, decltype(release)> owned(raw, release);
  std::vector<const char*> keys, values;
  for (const auto& [key, value] : options) {
    keys.push_back(key.c_str());
    values.push_back(value.c_str());
  }
  if (!keys.empty()) {
    Ort::ThrowOnError(api.UpdateCUDAProviderOptions(
        owned.get(), keys.data(), values.data(), keys.size()));
  }
  sessionOptions.AppendExecutionProvider_CUDA_V2(*owned);
}

}  // namespace

std::vector<InferenceBackendStatus> probeOnnxInferenceBackends() {
  detail::ensureOnnxRuntimeApiInitialized();
  std::vector<InferenceBackendStatus> result;
  const auto providers = Ort::GetAvailableProviders();

#if defined(TAGGER_ENABLE_WINDOWS_ML) && defined(_WIN32)
  {
    InferenceBackendStatus winml{"windowsMl", "Windows ML", true, false, {}};
    try {
      Ort::Env environment(ORT_LOGGING_LEVEL_WARNING, "tagger-winml-probe");
      const auto status = detail::registerReadyWindowsMlProviders(environment);
      if (status.hardwareAccelerated && !status.activeProvider.empty()) {
        winml.name = "Windows ML (" +
                     detail::friendlyWindowsMlProviderLabel(status.activeProvider) +
                     ")";
        winml.available = true;
      } else {
        winml.reason = !status.error.empty()
                           ? status.error
                           : "No compatible Windows ML or DirectML GPU/NPU device was detected.";
      }
    } catch (const Ort::Exception& error) {
      winml.reason = std::string("Windows ML initialization failed: ") + error.what();
    } catch (const std::exception& error) {
      winml.reason = std::string("Windows ML initialization failed: ") + error.what();
    }
    result.push_back(std::move(winml));
  }
  if (std::ranges::find(providers, "CUDAExecutionProvider") != providers.end()) {
    InferenceBackendStatus cuda{"onnxCuda", "ONNX Runtime CUDA", true, false, {}};
    try {
      Ort::Env environment(ORT_LOGGING_LEVEL_WARNING, "tagger-backend-probe");
      Ort::SessionOptions sessionOptions;
      appendCudaProvider(sessionOptions, {});
      int deviceId = 0;
      Ort::ThrowOnError(Ort::GetApi().GetCurrentGpuDeviceId(&deviceId));
      cuda.available = true;
    } catch (const Ort::Exception& error) {
      cuda.reason = std::string("CUDA initialization failed: ") + error.what();
    }
    result.push_back(std::move(cuda));
  }
#else
  {
    InferenceBackendStatus cuda{"onnxCuda", "ONNX Runtime CUDA", true, false, {}};
    try {
      if (std::ranges::find(providers, "CUDAExecutionProvider") == providers.end()) {
        cuda.reason = "The loaded ONNX Runtime is CPU-only; install a CUDA-enabled runtime.";
      } else {
        Ort::Env environment(ORT_LOGGING_LEVEL_WARNING, "tagger-backend-probe");
        Ort::SessionOptions sessionOptions;
        appendCudaProvider(sessionOptions, {});
        int deviceId = 0;
        Ort::ThrowOnError(Ort::GetApi().GetCurrentGpuDeviceId(&deviceId));
        cuda.available = true;
      }
    } catch (const Ort::Exception& error) {
      cuda.reason = std::string("CUDA initialization failed: ") + error.what();
    }
    result.push_back(std::move(cuda));
  }
#endif

  result.push_back({"onnxCpu", "ONNX Runtime CPU", false, true, {}});
  return result;
}

class OnnxEngine::Impl {
 public:
  Impl(const std::filesystem::path& modelPath, OnnxEngineOptions options)
      : env_(ORT_LOGGING_LEVEL_WARNING, "tagger-onnx-engine"), session_(nullptr) {
    if (!std::filesystem::is_regular_file(modelPath)) {
      throw std::invalid_argument("ONNX model path is not a regular file");
    }
    if (options.modelId.empty() || options.revision.empty()) {
      throw std::invalid_argument("ONNX model identity must not be empty");
    }
    if (options.maximumBatchSize >
            static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()) ||
        options.automaticDynamicBatchSize == 0 ||
        options.automaticDynamicBatchSize >
            static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())) {
      throw std::invalid_argument("ONNX maximum batch size is outside the supported range");
    }
    if (options.intraOpThreads < 0) {
      throw std::invalid_argument("ONNX intra-op thread count must not be negative");
    }

    auto configureBaseSessionOptions = [&](Ort::SessionOptions& target) {
      if (options.intraOpThreads > 0) {
        target.SetIntraOpNumThreads(options.intraOpThreads);
      }
      target.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
      if (!options.profilePath.empty()) {
        target.EnableProfiling(options.profilePath.c_str());
      }
    };

    if (options.provider == OnnxExecutionProvider::windowsMl) {
#if defined(TAGGER_ENABLE_WINDOWS_ML) && defined(_WIN32)
      static_cast<void>(detail::registerReadyWindowsMlProviders(env_));
      const auto hardwareDevices = detail::rankedWindowsMlHardwareDevices(env_);
      if (hardwareDevices.empty()) {
        throw BackendUnavailableError(
            "No Windows ML hardware execution provider is available");
      }
      std::string errors;
      bool initialized = false;
      for (const auto& candidate : hardwareDevices) {
        const char* rawEpName = candidate.EpName();
        const std::string epName = rawEpName ? rawEpName : "unknown";
        try {
          Ort::SessionOptions candidateOptions;
          configureBaseSessionOptions(candidateOptions);
          std::unordered_map<std::string, std::string> epOptions;
          if (epName == "DmlExecutionProvider") {
            candidateOptions.DisableMemPattern();
            candidateOptions.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
          } else if (epName == "NvTensorRTRTXExecutionProvider" ||
                     epName == "NvTensorRtRtxExecutionProvider") {
            if (!options.windowsMlCacheDir.empty()) {
              std::error_code ec;
              std::filesystem::create_directories(options.windowsMlCacheDir, ec);
              if (!ec) {
                const auto u8 = options.windowsMlCacheDir.u8string();
                epOptions["nv_runtime_cache_path"] = std::string(
                    reinterpret_cast<const char*>(u8.data()), u8.size());
              }
            }
          }
          candidateOptions.AppendExecutionProvider_V2(env_, {candidate}, epOptions);
          Ort::Session candidateSession(env_, modelPath.c_str(), candidateOptions);
          sessionOptions_ = std::move(candidateOptions);
          session_ = std::move(candidateSession);
          initialized = true;
          break;
        } catch (const Ort::Exception& error) {
          if (!errors.empty()) errors.append("; ");
          errors.append(epName).append(": ").append(error.what());
        }
      }
      if (!initialized) {
        throw BackendUnavailableError(
            "Windows ML execution provider initialization failed: " + errors);
      }
      try {
        initializeModelInfo(std::move(options));
      } catch (const Ort::Exception& error) {
        throw std::runtime_error(std::string("ONNX Runtime initialization failed: ") +
                                 error.what());
      }
      return;
#else
      throw BackendUnavailableError(
          "Windows ML execution provider is not enabled in this build");
#endif
    }

    configureBaseSessionOptions(sessionOptions_);
    if (options.provider == OnnxExecutionProvider::cuda) {
      const auto providers = Ort::GetAvailableProviders();
      if (std::ranges::find(providers, "CUDAExecutionProvider") ==
          providers.end()) {
        throw BackendUnavailableError(
            "ONNX Runtime CUDA execution provider is unavailable");
      }
      try {
        std::unordered_map<std::string, std::string> providerOptions;
        if (options.cudaPreferNhwc) providerOptions["prefer_nhwc"] = "1";
        if (options.cudaTunableOp) {
          providerOptions["tunable_op_enable"] = "1";
          providerOptions["tunable_op_tuning_enable"] = "1";
        }
        appendCudaProvider(sessionOptions_, providerOptions);
      } catch (const Ort::Exception& error) {
        throw BackendUnavailableError(
            std::string("ONNX Runtime CUDA execution provider could not start: ") +
            error.what());
      }
    }

    try {
      session_ = Ort::Session(env_, modelPath.c_str(), sessionOptions_);
      initializeModelInfo(std::move(options));
    } catch (const Ort::Exception& error) {
      throw std::runtime_error(std::string("ONNX Runtime initialization failed: ") + error.what());
    }
  }

  const ModelInfo& modelInfo() const noexcept { return modelInfo_; }

  BatchConfidences predict(std::span<const TensorInput> inputs) {
    validateInferenceInputs(inputs, modelInfo_);
    const std::size_t imageElements = tensorElementCount(modelInfo_.input);
    if (inputs.size() > std::numeric_limits<std::size_t>::max() / imageElements) {
      throw std::invalid_argument("ONNX batch tensor element count overflows size_t");
    }
    batchBuffer_.resize(inputs.size() * imageElements);
    for (std::size_t index = 0; index < inputs.size(); ++index) {
      std::memcpy(batchBuffer_.data() + index * imageElements, inputs[index].values.data(),
                  imageElements * sizeof(float));
    }

    const std::array<std::int64_t, 4> shape =
        modelInfo_.input.layout == TensorLayout::nchw
            ? std::array<std::int64_t, 4>{
                  static_cast<std::int64_t>(inputs.size()),
                  static_cast<std::int64_t>(modelInfo_.input.channels),
                  static_cast<std::int64_t>(modelInfo_.input.height),
                  static_cast<std::int64_t>(modelInfo_.input.width),
              }
            : std::array<std::int64_t, 4>{
                  static_cast<std::int64_t>(inputs.size()),
                  static_cast<std::int64_t>(modelInfo_.input.height),
                  static_cast<std::int64_t>(modelInfo_.input.width),
                  static_cast<std::int64_t>(modelInfo_.input.channels),
              };
    auto memoryInfo = Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeCPU);
    Ort::Value input = Ort::Value::CreateTensor<float>(
        memoryInfo, batchBuffer_.data(), batchBuffer_.size(), shape.data(), shape.size());
    const char* inputNames[]{modelInfo_.inputName.c_str()};
    const char* outputNames[]{modelInfo_.outputName.c_str()};

    try {
      auto outputs = session_.Run(Ort::RunOptions{nullptr}, inputNames, &input, 1, outputNames, 1);
      if (outputs.size() != 1 || !outputs.front().IsTensor()) {
        throw std::runtime_error("ONNX Runtime returned an unexpected output value");
      }
      const auto outputInfo = outputs.front().GetTensorTypeAndShapeInfo();
      const auto outputShape = outputInfo.GetShape();
      if (outputInfo.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
          outputShape.size() != 2 || outputShape[0] != static_cast<std::int64_t>(inputs.size()) ||
          outputShape[1] != static_cast<std::int64_t>(modelInfo_.outputCount)) {
        throw std::runtime_error("ONNX Runtime output shape or type does not match model metadata");
      }

      const float* data = outputs.front().GetTensorData<float>();
      BatchConfidences result(inputs.size(), ImageConfidences(modelInfo_.outputCount));
      for (std::size_t index = 0; index < result.size(); ++index) {
        const float* row = data + index * modelInfo_.outputCount;
        if (applySigmoid_) {
          for (std::size_t col = 0; col < modelInfo_.outputCount; ++col) {
            const float logit = std::clamp(row[col], -88.0F, 88.0F);
            result[index][col] = 1.0F / (1.0F + std::exp(-logit));
          }
        } else {
          std::copy_n(row, modelInfo_.outputCount, result[index].begin());
        }
      }
      validateBatchConfidences(result, inputs.size(), modelInfo_.outputCount);
      return result;
    } catch (const Ort::Exception& error) {
      throw std::runtime_error(std::string("ONNX Runtime inference failed: ") + error.what());
    }
  }

 private:
  void initializeModelInfo(OnnxEngineOptions options) {
    applySigmoid_ = options.applySigmoid;
    if (session_.GetInputCount() != 1 || session_.GetOutputCount() != 1) {
      throw std::runtime_error("ONNX engine requires exactly one input and one output");
    }
    Ort::AllocatorWithDefaultOptions allocator;
    const auto inputName = session_.GetInputNameAllocated(0, allocator);
    const auto outputName = session_.GetOutputNameAllocated(0, allocator);
    requireFloatTensor(session_.GetInputTypeInfo(0), "input");
    requireFloatTensor(session_.GetOutputTypeInfo(0), "output");
    const auto inputShape = session_.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
    const auto outputShape = session_.GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
    if (inputShape.size() != 4 || (inputShape[3] != 3 && inputShape[1] != 3)) {
      throw std::runtime_error(
          "ONNX engine requires NHWC [batch, height, width, 3] or NCHW [batch, 3, height, width] input");
    }
    const bool isNhwc = inputShape[3] == 3;
    const TensorLayout inputLayout = isNhwc ? TensorLayout::nhwc : TensorLayout::nchw;
    const std::size_t inputHeight =
        positiveDimension(isNhwc ? inputShape[1] : inputShape[2], "input height");
    const std::size_t inputWidth =
        positiveDimension(isNhwc ? inputShape[2] : inputShape[3], "input width");
    if (outputShape.size() != 2) {
      throw std::runtime_error("ONNX engine requires output shaped [batch, tags]");
    }
    if (inputShape[0] != -1 && inputShape[0] != 1) {
      throw std::runtime_error("ONNX engine does not support a fixed batch size greater than one");
    }
    if (outputShape[0] != -1 && outputShape[0] != inputShape[0]) {
      throw std::runtime_error("ONNX output batch dimension does not match input");
    }
    if (inputShape[0] == 1 && options.maximumBatchSize != 0 &&
        options.maximumBatchSize != 1) {
      throw std::invalid_argument("fixed batch-one ONNX model requires maximumBatchSize=1");
    }
    const std::size_t maximumBatchSize =
        options.maximumBatchSize != 0
            ? options.maximumBatchSize
            : inputShape[0] == 1 ? 1 : options.automaticDynamicBatchSize;

    modelInfo_ = {
        std::move(options.modelId),
        std::move(options.revision),
        inputName.get(),
        outputName.get(),
        {inputLayout, inputHeight, inputWidth, 3},
        positiveDimension(outputShape[1], "output"),
        maximumBatchSize,
    };
    validateModelInfo(modelInfo_);
  }

  detail::OrtRuntimeGuard ortGuard_;
  Ort::Env env_;
  Ort::SessionOptions sessionOptions_;
  Ort::Session session_;
  ModelInfo modelInfo_;
  bool applySigmoid_ = false;
  std::vector<float> batchBuffer_;
};

void registerOnnxEngineFactory(EngineRegistry& registry,
                               const std::filesystem::path& modelPath,
                               OnnxEngineOptions options) {
  InferenceBackend backend = InferenceBackend::onnxCpu;
  if (options.provider == OnnxExecutionProvider::cuda) {
    backend = InferenceBackend::onnxCuda;
  } else if (options.provider == OnnxExecutionProvider::windowsMl) {
    backend = InferenceBackend::windowsMl;
  }
  registry.registerFactory(backend, [modelPath, options = std::move(options)] {
    return std::make_unique<OnnxEngine>(modelPath, options);
  });
}

OnnxEngine::OnnxEngine(const std::filesystem::path& modelPath, OnnxEngineOptions options)
    : impl_(std::make_unique<Impl>(modelPath, std::move(options))) {}

OnnxEngine::~OnnxEngine() = default;
OnnxEngine::OnnxEngine(OnnxEngine&&) noexcept = default;
OnnxEngine& OnnxEngine::operator=(OnnxEngine&&) noexcept = default;

const ModelInfo& OnnxEngine::modelInfo() const noexcept { return impl_->modelInfo(); }

BatchConfidences OnnxEngine::predict(std::span<const TensorInput> inputs) {
  return impl_->predict(inputs);
}

}  // namespace tagger::inference
