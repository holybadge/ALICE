#include "tagger/inference/onnx_embedding_engine.hpp"

#include "onnx_runtime_loader.hpp"
#include "windows_ml_internal.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tagger::inference {
namespace {

std::size_t requirePositiveDim(std::int64_t value, const char* role) {
  if (value <= 0 || static_cast<std::uint64_t>(value) >
                        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
    throw std::runtime_error(std::string("ONNX embedding model has invalid ") + role +
                             " dimension");
  }
  return static_cast<std::size_t>(value);
}

Ort::Session createEmbeddingSession(Ort::Env& env,
                                    const std::filesystem::path& modelPath,
                                    const OnnxEmbeddingOptions& options) {
  auto configureBase = [&](Ort::SessionOptions& target) {
    target.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    if (options.intraOpThreads > 0) {
      target.SetIntraOpNumThreads(options.intraOpThreads);
    }
  };

  if (options.provider == OnnxExecutionProvider::windowsMl) {
#if defined(TAGGER_ENABLE_WINDOWS_ML) && defined(_WIN32)
    static_cast<void>(detail::registerReadyWindowsMlProviders(env));
    const auto hardwareDevices = detail::rankedWindowsMlHardwareDevices(env);
    if (hardwareDevices.empty()) {
      throw BackendUnavailableError(
          "No Windows ML hardware execution provider is available");
    }
    std::string errors;
    for (const auto& candidate : hardwareDevices) {
      const char* rawEpName = candidate.EpName();
      const std::string epName = rawEpName ? rawEpName : "unknown";
      try {
        Ort::SessionOptions candidateOptions;
        configureBase(candidateOptions);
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
        candidateOptions.AppendExecutionProvider_V2(env, {candidate}, epOptions);
        return Ort::Session(env, modelPath.c_str(), candidateOptions);
      } catch (const Ort::Exception& error) {
        if (!errors.empty()) errors.append("; ");
        errors.append(epName).append(": ").append(error.what());
      }
    }
    throw BackendUnavailableError(
        "Windows ML execution provider initialization failed: " + errors);
#else
    throw BackendUnavailableError(
        "Windows ML execution provider is not enabled in this build");
#endif
  }

  Ort::SessionOptions sessionOptions;
  configureBase(sessionOptions);
  if (options.provider == OnnxExecutionProvider::cuda) {
    const auto providers = Ort::GetAvailableProviders();
    if (std::ranges::find(providers, "CUDAExecutionProvider") == providers.end()) {
      throw BackendUnavailableError(
          "ONNX Runtime CUDA execution provider is unavailable");
    }
    const auto& api = Ort::GetApi();
    OrtCUDAProviderOptionsV2* raw = nullptr;
    Ort::ThrowOnError(api.CreateCUDAProviderOptions(&raw));
    const auto release = [&api](OrtCUDAProviderOptionsV2* ptr) {
      api.ReleaseCUDAProviderOptions(ptr);
    };
    const std::unique_ptr<OrtCUDAProviderOptionsV2, decltype(release)> owned(raw, release);
    sessionOptions.AppendExecutionProvider_CUDA_V2(*owned);
  }
#ifdef _WIN32
  return Ort::Session(env, modelPath.c_str(), sessionOptions);
#else
  return Ort::Session(env, modelPath.string().c_str(), sessionOptions);
#endif
}

std::size_t selectOutputIndex(const Ort::Session& session,
                              const std::string& requestedName,
                              std::string& selectedName,
                              std::size_t& dimension) {
  Ort::AllocatorWithDefaultOptions allocator;
  const std::size_t count = session.GetOutputCount();
  if (count == 0) {
    throw std::runtime_error("ONNX embedding model has no outputs");
  }
  std::optional<std::size_t> chosen;
  for (std::size_t i = 0; i < count; ++i) {
    const auto allocatedName = session.GetOutputNameAllocated(i, allocator);
    const std::string name(allocatedName.get());
    if (!requestedName.empty()) {
      if (name == requestedName) {
        chosen = i;
        selectedName = name;
        break;
      }
      continue;
    }
    const auto outputTypeInfo = session.GetOutputTypeInfo(i);
    const auto info = outputTypeInfo.GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) continue;
    const auto shape = info.GetShape();
    if (shape.size() == 2 && shape[1] > 0) {
      // Prefer pooled/embedding outputs over raw sequence hidden states.
      chosen = i;
      selectedName = name;
      if (name.find("embed") != std::string::npos ||
          name.find("pool") != std::string::npos) {
        break;
      }
    }
  }
  if (!chosen) {
    throw std::runtime_error(
        "ONNX embedding model has no compatible 2D float embedding output");
  }
  const auto chosenTypeInfo = session.GetOutputTypeInfo(*chosen);
  const auto info = chosenTypeInfo.GetTensorTypeAndShapeInfo();
  if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
    throw std::runtime_error("ONNX embedding output must use FP32 elements");
  }
  const auto shape = info.GetShape();
  if (shape.size() != 2) {
    throw std::runtime_error("ONNX embedding output must be rank 2 [batch, dim]");
  }
  dimension = requirePositiveDim(shape[1], "embedding");
  return *chosen;
}

BatchEmbeddings extractBatchEmbeddings(const Ort::Value& outputTensor,
                                       std::size_t expectedBatch,
                                       std::size_t expectedDim,
                                       bool normalizeOutput) {
  const auto info = outputTensor.GetTensorTypeAndShapeInfo();
  const auto shape = info.GetShape();
  if (shape.size() != 2 ||
      static_cast<std::size_t>(shape[0]) != expectedBatch ||
      static_cast<std::size_t>(shape[1]) != expectedDim) {
    throw std::runtime_error("ONNX embedding output shape did not match expected batch/dimension");
  }
  const float* data = outputTensor.GetTensorData<float>();
  BatchEmbeddings result;
  result.reserve(expectedBatch);
  for (std::size_t b = 0; b < expectedBatch; ++b) {
    EmbeddingVector vec(data + b * expectedDim, data + (b + 1) * expectedDim);
    if (normalizeOutput) {
      (void)l2Normalize(vec);
    }
    result.push_back(std::move(vec));
  }
  return result;
}

}  // namespace

class OnnxImageEmbeddingEngine::Impl {
 public:
  Impl(const std::filesystem::path& modelPath, OnnxEmbeddingOptions options)
      : env_(ORT_LOGGING_LEVEL_WARNING, "tagger-onnx-image-embedding"),
        session_(nullptr),
        normalizeOutput_(options.normalizeOutput) {
    if (!std::filesystem::is_regular_file(modelPath)) {
      throw std::invalid_argument("ONNX image embedding model path is not a regular file");
    }
    if (options.modelId.empty() || options.revision.empty()) {
      throw std::invalid_argument("ONNX embedding model identity must not be empty");
    }

    session_ = createEmbeddingSession(env_, modelPath, options);

    Ort::AllocatorWithDefaultOptions allocator;
    if (session_.GetInputCount() == 0) {
      throw std::runtime_error("ONNX image embedding model has no inputs");
    }
    std::size_t inputIndex = 0;
    if (!options.inputName.empty()) {
      bool found = false;
      for (std::size_t i = 0; i < session_.GetInputCount(); ++i) {
        const auto name = session_.GetInputNameAllocated(i, allocator);
        if (options.inputName == name.get()) {
          inputIndex = i;
          found = true;
          break;
        }
      }
      if (!found) {
        throw std::runtime_error("ONNX image embedding input not found: " + options.inputName);
      }
    }
    inputName_ = session_.GetInputNameAllocated(inputIndex, allocator).get();
    const auto inputTypeInfo = session_.GetInputTypeInfo(inputIndex);
    const auto inputInfo = inputTypeInfo.GetTensorTypeAndShapeInfo();
    if (inputInfo.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
      throw std::runtime_error("ONNX image embedding input must use FP32 elements");
    }
    const auto shape = inputInfo.GetShape();
    if (shape.size() != 4) {
      throw std::runtime_error("ONNX image embedding input must be rank 4");
    }

    auto resolveSpatialDim = [](std::int64_t dim,
                                std::optional<std::size_t> fallback,
                                const char* role) -> std::size_t {
      if (dim > 0) return requirePositiveDim(dim, role);
      if (fallback && *fallback > 0) return *fallback;
      throw std::runtime_error(
          std::string("ONNX image embedding model has dynamic ") + role +
          " dimension; specify preprocess.width/height in embedding-manifest.json");
    };
    InputTensorSpec spec;
    if (shape[1] == 3) {
      spec.layout = TensorLayout::nchw;
      spec.channels = 3;
      spec.height = resolveSpatialDim(shape[2], options.fallbackImageHeight, "height");
      spec.width = resolveSpatialDim(shape[3], options.fallbackImageWidth, "width");
    } else if (shape[3] == 3) {
      spec.layout = TensorLayout::nhwc;
      spec.height = resolveSpatialDim(shape[1], options.fallbackImageHeight, "height");
      spec.width = resolveSpatialDim(shape[2], options.fallbackImageWidth, "width");
      spec.channels = 3;
    } else if (inputName_ == "pixel_values" && shape[1] < 0 && shape[2] < 0 &&
               shape[3] < 0 && (options.modelId == "siglip2-base-patch16-256" ||
                                 options.modelId == "siglip2-so400m-patch14-384")) {
      // These exports declare NCHW symbolically. Their positional embeddings
      // still require the patch grid corresponding to the training resolution.
      const auto axes = inputInfo.GetSymbolicDimensions();
      if (std::string_view(axes[1] ? axes[1] : "") != "num_channels" ||
          std::string_view(axes[2] ? axes[2] : "") != "height" ||
          std::string_view(axes[3] ? axes[3] : "") != "width") {
        throw std::runtime_error("Unexpected symbolic axes for SigLIP 2 vision input");
      }
      const std::size_t size = options.modelId == "siglip2-base-patch16-256" ? 256 : 384;
      spec = {TensorLayout::nchw, size, size, 3};
    } else if (shape[1] <= 0 && shape[2] <= 0 && shape[3] <= 0) {
      spec.layout = TensorLayout::nchw;
      spec.channels = 3;
      spec.height = resolveSpatialDim(shape[2], options.fallbackImageHeight, "height");
      spec.width = resolveSpatialDim(shape[3], options.fallbackImageWidth, "width");
    } else {
      throw std::runtime_error("ONNX image embedding input must be 3-channel NCHW or NHWC");
    }

    std::size_t maxBatch = std::max<std::size_t>(1, options.maximumBatchSize);
    if (shape[0] > 0) {
      maxBatch = static_cast<std::size_t>(shape[0]);
      fixedBatch_ = true;
    }

    std::size_t dimension = 0;
    (void)selectOutputIndex(session_, options.outputName, outputName_, dimension);

    modelInfo_.modelId = std::move(options.modelId);
    modelInfo_.revision = std::move(options.revision);
    modelInfo_.modality = EmbeddingModality::image;
    modelInfo_.dimension = dimension;
    modelInfo_.imageInput = spec;
    modelInfo_.maxBatchSize = maxBatch;
    modelInfo_.normalized = normalizeOutput_;
  }

  [[nodiscard]] const EmbeddingModelInfo& modelInfo() const noexcept {
    return modelInfo_;
  }

  BatchEmbeddings embedImages(std::span<const TensorInput> inputs) {
    if (inputs.empty()) {
      throw std::invalid_argument("embedding input batch must not be empty");
    }
    if (inputs.size() > modelInfo_.maxBatchSize) {
      throw std::invalid_argument("embedding input batch exceeds maximum batch size");
    }
    if (fixedBatch_ && inputs.size() != modelInfo_.maxBatchSize) {
      throw std::invalid_argument("fixed-batch image embedding model requires exact batch size");
    }
    const auto& spec = *modelInfo_.imageInput;
    const std::size_t singleElements = tensorElementCount(spec);
    std::vector<float> contiguous(inputs.size() * singleElements);
    for (std::size_t i = 0; i < inputs.size(); ++i) {
      validateTensorInput(inputs[i], spec);
      std::memcpy(contiguous.data() + i * singleElements,
                  inputs[i].values.data(),
                  singleElements * sizeof(float));
    }

    std::array<std::int64_t, 4> dims{};
    dims[0] = static_cast<std::int64_t>(inputs.size());
    if (spec.layout == TensorLayout::nchw) {
      dims[1] = static_cast<std::int64_t>(spec.channels);
      dims[2] = static_cast<std::int64_t>(spec.height);
      dims[3] = static_cast<std::int64_t>(spec.width);
    } else {
      dims[1] = static_cast<std::int64_t>(spec.height);
      dims[2] = static_cast<std::int64_t>(spec.width);
      dims[3] = static_cast<std::int64_t>(spec.channels);
    }

    Ort::MemoryInfo memInfo =
        Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    Ort::Value inputTensor = Ort::Value::CreateTensor<float>(
        memInfo, contiguous.data(), contiguous.size(), dims.data(), dims.size());

    const char* inputNames[] = {inputName_.c_str()};
    const char* outputNames[] = {outputName_.c_str()};
    auto outputs = session_.Run(Ort::RunOptions{nullptr}, inputNames, &inputTensor, 1,
                                outputNames, 1);
    return extractBatchEmbeddings(outputs[0], inputs.size(), modelInfo_.dimension,
                                  normalizeOutput_);
  }

 private:
  detail::OrtRuntimeGuard ortGuard_;
  Ort::Env env_;
  Ort::Session session_;
  std::string inputName_;
  std::string outputName_;
  bool fixedBatch_ = false;
  bool normalizeOutput_ = true;
  EmbeddingModelInfo modelInfo_;
};

OnnxImageEmbeddingEngine::OnnxImageEmbeddingEngine(
    const std::filesystem::path& modelPath,
    OnnxEmbeddingOptions options)
    : impl_(std::make_unique<Impl>(modelPath, std::move(options))) {}

OnnxImageEmbeddingEngine::~OnnxImageEmbeddingEngine() = default;
OnnxImageEmbeddingEngine::OnnxImageEmbeddingEngine(OnnxImageEmbeddingEngine&&) noexcept = default;
OnnxImageEmbeddingEngine& OnnxImageEmbeddingEngine::operator=(
    OnnxImageEmbeddingEngine&&) noexcept = default;

const EmbeddingModelInfo& OnnxImageEmbeddingEngine::modelInfo() const noexcept {
  return impl_->modelInfo();
}

BatchEmbeddings OnnxImageEmbeddingEngine::embedImages(
    std::span<const TensorInput> inputs) {
  return impl_->embedImages(inputs);
}

class OnnxTextEmbeddingEngine::Impl {
 public:
  Impl(const std::filesystem::path& modelPath, OnnxEmbeddingOptions options)
      : env_(ORT_LOGGING_LEVEL_WARNING, "tagger-onnx-text-embedding"),
        session_(nullptr),
        normalizeOutput_(options.normalizeOutput) {
    if (!std::filesystem::is_regular_file(modelPath)) {
      throw std::invalid_argument("ONNX text embedding model path is not a regular file");
    }
    if (options.modelId.empty() || options.revision.empty()) {
      throw std::invalid_argument("ONNX embedding model identity must not be empty");
    }

    session_ = createEmbeddingSession(env_, modelPath, options);

    Ort::AllocatorWithDefaultOptions allocator;
    const std::size_t inputCount = session_.GetInputCount();
    if (inputCount == 0) {
      throw std::runtime_error("ONNX text embedding model has no inputs");
    }
    std::optional<std::size_t> idsIdx;
    std::optional<std::size_t> maskIdx;
    for (std::size_t i = 0; i < inputCount; ++i) {
      const std::string name(session_.GetInputNameAllocated(i, allocator).get());
      if (!options.inputName.empty() && name == options.inputName) {
        idsIdx = i;
        inputIdsName_ = name;
      } else if (!options.attentionMaskName.empty() &&
                 name == options.attentionMaskName) {
        maskIdx = i;
        attentionMaskName_ = name;
      } else if (options.inputName.empty() &&
                 (name == "input_ids" || !idsIdx)) {
        idsIdx = i;
        inputIdsName_ = name;
      } else if (options.attentionMaskName.empty() && name == "attention_mask") {
        maskIdx = i;
        attentionMaskName_ = name;
      }
    }
    if (!idsIdx) {
      throw std::runtime_error("ONNX text embedding model missing input_ids tensor");
    }
    const auto idsTypeInfo = session_.GetInputTypeInfo(*idsIdx);
    const auto idsInfo = idsTypeInfo.GetTensorTypeAndShapeInfo();
    idsElemType_ = idsInfo.GetElementType();
    if (idsElemType_ != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64 &&
        idsElemType_ != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32) {
      throw std::runtime_error("ONNX text embedding input_ids must be int64 or int32");
    }
    const auto shape = idsInfo.GetShape();
    if (shape.size() != 2) {
      throw std::runtime_error("ONNX text embedding input_ids must be rank 2 [batch, seq]");
    }
    if (maskIdx) {
      hasAttentionMask_ = true;
      const auto maskTypeInfo = session_.GetInputTypeInfo(*maskIdx);
      maskElemType_ = maskTypeInfo.GetTensorTypeAndShapeInfo().GetElementType();
    }

    std::size_t maxSeq = shape[1] > 0 ? static_cast<std::size_t>(shape[1]) : 64;
    fixedSeq_ = shape[1] > 0;
    std::size_t maxBatch = std::max<std::size_t>(1, options.maximumBatchSize);
    if (shape[0] > 0) {
      maxBatch = static_cast<std::size_t>(shape[0]);
      fixedBatch_ = true;
    }

    std::size_t dimension = 0;
    (void)selectOutputIndex(session_, options.outputName, outputName_, dimension);

    modelInfo_.modelId = std::move(options.modelId);
    modelInfo_.revision = std::move(options.revision);
    modelInfo_.modality = EmbeddingModality::text;
    modelInfo_.dimension = dimension;
    modelInfo_.maxTokenLength = maxSeq;
    modelInfo_.maxBatchSize = maxBatch;
    modelInfo_.normalized = normalizeOutput_;
  }

  [[nodiscard]] const EmbeddingModelInfo& modelInfo() const noexcept {
    return modelInfo_;
  }

  BatchEmbeddings embedTexts(std::span<const TokenSequenceInput> inputs) {
    if (inputs.empty()) {
      throw std::invalid_argument("text embedding batch must not be empty");
    }
    if (inputs.size() > modelInfo_.maxBatchSize) {
      throw std::invalid_argument("text embedding batch exceeds maximum batch size");
    }
    if (fixedBatch_ && inputs.size() != modelInfo_.maxBatchSize) {
      throw std::invalid_argument("fixed-batch text embedding model requires exact batch size");
    }

    std::size_t seqLen = fixedSeq_ ? modelInfo_.maxTokenLength : 0;
    for (const auto& item : inputs) {
      if (item.inputIds.empty()) {
        throw std::invalid_argument("text token sequence must not be empty");
      }
      if (!item.attentionMask.empty() &&
          item.attentionMask.size() != item.inputIds.size()) {
        throw std::invalid_argument("attentionMask length must match inputIds length");
      }
      if (fixedSeq_ && item.inputIds.size() > modelInfo_.maxTokenLength) {
        throw std::invalid_argument("text token sequence exceeds fixed model sequence length");
      }
      if (!fixedSeq_) {
        seqLen = std::max(seqLen, item.inputIds.size());
      }
    }

    const std::size_t total = inputs.size() * seqLen;
    std::array<std::int64_t, 2> dims{
        static_cast<std::int64_t>(inputs.size()),
        static_cast<std::int64_t>(seqLen)};
    Ort::MemoryInfo memInfo =
        Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

    std::vector<std::int64_t> ids64;
    std::vector<std::int32_t> ids32;
    std::vector<std::int64_t> mask64;
    std::vector<std::int32_t> mask32;

    std::vector<const char*> inputNames;
    std::vector<Ort::Value> inputTensors;
    inputNames.push_back(inputIdsName_.c_str());

    if (idsElemType_ == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64) {
      ids64.assign(total, 0);
      for (std::size_t b = 0; b < inputs.size(); ++b) {
        std::copy(inputs[b].inputIds.begin(), inputs[b].inputIds.end(),
                  ids64.begin() + static_cast<std::ptrdiff_t>(b * seqLen));
      }
      inputTensors.push_back(Ort::Value::CreateTensor<std::int64_t>(
          memInfo, ids64.data(), ids64.size(), dims.data(), dims.size()));
    } else {
      ids32.assign(total, 0);
      for (std::size_t b = 0; b < inputs.size(); ++b) {
        for (std::size_t j = 0; j < inputs[b].inputIds.size(); ++j) {
          ids32[b * seqLen + j] = static_cast<std::int32_t>(inputs[b].inputIds[j]);
        }
      }
      inputTensors.push_back(Ort::Value::CreateTensor<std::int32_t>(
          memInfo, ids32.data(), ids32.size(), dims.data(), dims.size()));
    }

    if (hasAttentionMask_) {
      inputNames.push_back(attentionMaskName_.c_str());
      if (maskElemType_ == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64) {
        mask64.assign(total, 0);
        for (std::size_t b = 0; b < inputs.size(); ++b) {
          if (!inputs[b].attentionMask.empty()) {
            std::copy(inputs[b].attentionMask.begin(), inputs[b].attentionMask.end(),
                      mask64.begin() + static_cast<std::ptrdiff_t>(b * seqLen));
          } else {
            std::fill_n(mask64.begin() + static_cast<std::ptrdiff_t>(b * seqLen),
                        inputs[b].inputIds.size(), 1);
          }
        }
        inputTensors.push_back(Ort::Value::CreateTensor<std::int64_t>(
            memInfo, mask64.data(), mask64.size(), dims.data(), dims.size()));
      } else {
        mask32.assign(total, 0);
        for (std::size_t b = 0; b < inputs.size(); ++b) {
          if (!inputs[b].attentionMask.empty()) {
            for (std::size_t j = 0; j < inputs[b].attentionMask.size(); ++j) {
              mask32[b * seqLen + j] = static_cast<std::int32_t>(inputs[b].attentionMask[j]);
            }
          } else {
            std::fill_n(mask32.begin() + static_cast<std::ptrdiff_t>(b * seqLen),
                        inputs[b].inputIds.size(), 1);
          }
        }
        inputTensors.push_back(Ort::Value::CreateTensor<std::int32_t>(
            memInfo, mask32.data(), mask32.size(), dims.data(), dims.size()));
      }
    }

    const char* outputNames[] = {outputName_.c_str()};
    auto outputs = session_.Run(Ort::RunOptions{nullptr}, inputNames.data(),
                                inputTensors.data(), inputTensors.size(),
                                outputNames, 1);
    return extractBatchEmbeddings(outputs[0], inputs.size(), modelInfo_.dimension,
                                  normalizeOutput_);
  }

 private:
  detail::OrtRuntimeGuard ortGuard_;
  Ort::Env env_;
  Ort::Session session_;
  std::string inputIdsName_;
  std::string attentionMaskName_;
  std::string outputName_;
  ONNXTensorElementDataType idsElemType_ = ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64;
  ONNXTensorElementDataType maskElemType_ = ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64;
  bool hasAttentionMask_ = false;
  bool fixedBatch_ = false;
  bool fixedSeq_ = false;
  bool normalizeOutput_ = true;
  EmbeddingModelInfo modelInfo_;
};

OnnxTextEmbeddingEngine::OnnxTextEmbeddingEngine(
    const std::filesystem::path& modelPath,
    OnnxEmbeddingOptions options)
    : impl_(std::make_unique<Impl>(modelPath, std::move(options))) {}

OnnxTextEmbeddingEngine::~OnnxTextEmbeddingEngine() = default;
OnnxTextEmbeddingEngine::OnnxTextEmbeddingEngine(OnnxTextEmbeddingEngine&&) noexcept = default;
OnnxTextEmbeddingEngine& OnnxTextEmbeddingEngine::operator=(
    OnnxTextEmbeddingEngine&&) noexcept = default;

const EmbeddingModelInfo& OnnxTextEmbeddingEngine::modelInfo() const noexcept {
  return impl_->modelInfo();
}

BatchEmbeddings OnnxTextEmbeddingEngine::embedTexts(
    std::span<const TokenSequenceInput> inputs) {
  return impl_->embedTexts(inputs);
}

}  // namespace tagger::inference
