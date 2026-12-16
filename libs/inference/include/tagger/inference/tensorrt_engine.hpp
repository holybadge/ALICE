#pragma once

#include <filesystem>
#include <memory>
#include <string>

#include "tagger/inference/engine_registry.hpp"
#include "tagger/inference/inference_engine.hpp"
#include "tagger/inference/tensorrt_cache.hpp"

namespace tagger::inference {

struct InferenceModelIdentity;

[[nodiscard]] TensorRtPlatformIdentity currentTensorRtPlatformIdentity(int deviceIndex = 0);

[[nodiscard]] TensorRtBuildIdentity currentTensorRtBuildIdentity(
    const InferenceModelIdentity& modelIdentity,
    std::size_t minimumBatchSize,
    std::size_t optimalBatchSize,
    std::size_t maximumBatchSize,
    std::string inputFormat = "linear-fp32",
    std::string outputFormat = "linear-fp32",
    int builderOptimizationLevel = 5,
    int maximumAuxStreams = -1,
    int deviceIndex = 0);

[[nodiscard]] TensorRtBuildIdentity currentTensorRtBuildIdentity(
    std::string modelId,
    const std::filesystem::path& semanticModelPath,
    const std::filesystem::path& sourceArtifactPath,
    const std::filesystem::path& vocabularyPath,
    int preprocessVersion,
    std::size_t minimumBatchSize,
    std::size_t optimalBatchSize,
    std::size_t maximumBatchSize,
    std::string inputFormat = "linear-fp32",
    std::string outputFormat = "linear-fp32",
    int builderOptimizationLevel = 5,
    int maximumAuxStreams = -1,
    int deviceIndex = 0);

struct TensorRtEngineOptions {
  std::string modelId;
  std::string revision;
  int deviceIndex = 0;
};

// Loads a TensorRT plan built for the current GPU/runtime environment.
// Plan construction and cache identity validation intentionally remain outside
// this runtime class.
class TensorRtEngine final : public InferenceEngine {
 public:
  TensorRtEngine(const std::filesystem::path& planPath, TensorRtEngineOptions options);
  ~TensorRtEngine() override;

  TensorRtEngine(const TensorRtEngine&) = delete;
  TensorRtEngine& operator=(const TensorRtEngine&) = delete;
  TensorRtEngine(TensorRtEngine&&) noexcept;
  TensorRtEngine& operator=(TensorRtEngine&&) noexcept;

  [[nodiscard]] const ModelInfo& modelInfo() const noexcept override;
  BatchConfidences predict(std::span<const TensorInput> inputs) override;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

// Verifies the current platform identity and every cache artifact checksum
// before deserializing the plan.
[[nodiscard]] TensorRtEngine loadCachedTensorRtEngine(
    const std::filesystem::path& cacheRoot,
    const TensorRtBuildIdentity& identity,
    int deviceIndex = 0);

// A missing cache key is safely unavailable and may fall back. An existing but
// invalid artifact remains a fatal error and is never hidden by the registry.
void registerCachedTensorRtEngineFactory(EngineRegistry& registry,
                                         const std::filesystem::path& cacheRoot,
                                         TensorRtBuildIdentity identity,
                                         int deviceIndex = 0);

}  // namespace tagger::inference
