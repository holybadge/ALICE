#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "tagger/inference/engine_registry.hpp"
#include "tagger/inference/inference_engine.hpp"

namespace tagger::inference {

enum class OnnxExecutionProvider {
  cpu,
  cuda,
  windowsMl,
};

// Tests the loaded runtime, provider dependencies, and current GPU device.
// Model-specific session/engine availability is reported by inference jobs.
[[nodiscard]] std::vector<InferenceBackendStatus> probeOnnxInferenceBackends();

struct OnnxEngineOptions {
  std::string modelId;
  std::string revision;
  // Zero selects 1 for fixed-batch models or automaticDynamicBatchSize for a
  // dynamic batch dimension. Explicit non-zero callers retain strict behavior.
  std::size_t maximumBatchSize = 1;
  std::size_t automaticDynamicBatchSize = 4;
  OnnxExecutionProvider provider = OnnxExecutionProvider::cpu;
  int intraOpThreads = 0;
  bool cudaPreferNhwc = false;
  bool cudaTunableOp = false;
  bool applySigmoid = false;
  std::filesystem::path profilePath;
  std::filesystem::path windowsMlCacheDir;
};

void registerOnnxEngineFactory(EngineRegistry& registry,
                               const std::filesystem::path& modelPath,
                               OnnxEngineOptions options);

class OnnxEngine final : public InferenceEngine {
 public:
  OnnxEngine(const std::filesystem::path& modelPath, OnnxEngineOptions options);
  ~OnnxEngine() override;

  OnnxEngine(const OnnxEngine&) = delete;
  OnnxEngine& operator=(const OnnxEngine&) = delete;
  OnnxEngine(OnnxEngine&&) noexcept;
  OnnxEngine& operator=(OnnxEngine&&) noexcept;

  [[nodiscard]] const ModelInfo& modelInfo() const noexcept override;
  BatchConfidences predict(std::span<const TensorInput> inputs) override;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace tagger::inference
