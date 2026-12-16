#pragma once

#include <span>
#include <vector>

#include "tagger/inference/model_info.hpp"
#include "tagger/inference/tensor.hpp"

namespace tagger::inference {

using ImageConfidences = std::vector<float>;
using BatchConfidences = std::vector<ImageConfidences>;

enum class EngineConcurrency {
  serializedCalls,
};

class InferenceEngine {
 public:
  virtual ~InferenceEngine() = default;

  [[nodiscard]] virtual const ModelInfo& modelInfo() const noexcept = 0;
  [[nodiscard]] virtual EngineConcurrency concurrency() const noexcept {
    return EngineConcurrency::serializedCalls;
  }

  // Inputs are borrowed only for this call and must not be retained by the engine.
  // Invalid caller input throws std::invalid_argument; backend failures throw
  // std::runtime_error or a backend-specific subclass.
  virtual BatchConfidences predict(std::span<const TensorInput> inputs) = 0;
};

void validateInferenceInputs(std::span<const TensorInput> inputs, const ModelInfo& modelInfo);
void validateBatchConfidences(const BatchConfidences& confidences,
                              std::size_t expectedBatchSize,
                              std::size_t expectedOutputCount);

}  // namespace tagger::inference
