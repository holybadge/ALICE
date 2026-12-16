#include "tagger/inference/inference_engine.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace tagger::inference {
namespace {

std::size_t checkedMultiply(std::size_t left, std::size_t right) {
  if (left != 0 && right > std::numeric_limits<std::size_t>::max() / left) {
    throw std::invalid_argument("tensor element count overflows size_t");
  }
  return left * right;
}

}  // namespace

std::size_t tensorElementCount(const InputTensorSpec& spec) {
  if (spec.height == 0 || spec.width == 0 || spec.channels == 0) {
    throw std::invalid_argument("tensor dimensions must be greater than zero");
  }
  return checkedMultiply(checkedMultiply(spec.height, spec.width), spec.channels);
}

void validateTensorInput(const TensorInput& input, const InputTensorSpec& expected) {
  if (input.layout != expected.layout) {
    throw std::invalid_argument("tensor layout does not match model input");
  }
  if (input.height != expected.height || input.width != expected.width ||
      input.channels != expected.channels) {
    throw std::invalid_argument("tensor shape does not match model input");
  }
  if (input.values.size() != tensorElementCount(expected)) {
    throw std::invalid_argument("tensor value count does not match model input");
  }
}

OwnedTensorInput::OwnedTensorInput(InputTensorSpec spec, std::vector<float> values)
    : spec_(spec), values_(std::move(values)) {
  validateTensorInput(view(), spec_);
}

const InputTensorSpec& OwnedTensorInput::spec() const noexcept {
  return spec_;
}

std::span<const float> OwnedTensorInput::values() const noexcept {
  return values_;
}

TensorInput OwnedTensorInput::view() const noexcept {
  return {values_, spec_.layout, spec_.height, spec_.width, spec_.channels};
}

void validateModelInfo(const ModelInfo& modelInfo) {
  if (modelInfo.modelId.empty()) {
    throw std::invalid_argument("model ID must not be empty");
  }
  if (modelInfo.revision.empty()) {
    throw std::invalid_argument("model revision must not be empty");
  }
  if (modelInfo.inputName.empty() || modelInfo.outputName.empty()) {
    throw std::invalid_argument("model tensor names must not be empty");
  }
  static_cast<void>(tensorElementCount(modelInfo.input));
  if (modelInfo.outputCount == 0) {
    throw std::invalid_argument("model output count must be greater than zero");
  }
  if (modelInfo.maximumBatchSize == 0) {
    throw std::invalid_argument("model maximum batch size must be greater than zero");
  }
}

void validateInferenceInputs(std::span<const TensorInput> inputs, const ModelInfo& modelInfo) {
  validateModelInfo(modelInfo);
  if (inputs.empty()) {
    throw std::invalid_argument("inference batch must not be empty");
  }
  if (inputs.size() > modelInfo.maximumBatchSize) {
    throw std::invalid_argument("inference batch exceeds model maximum batch size");
  }
  for (const TensorInput& input : inputs) {
    validateTensorInput(input, modelInfo.input);
  }
}

void validateBatchConfidences(const BatchConfidences& confidences,
                              std::size_t expectedBatchSize,
                              std::size_t expectedOutputCount) {
  if (confidences.size() != expectedBatchSize) {
    throw std::runtime_error("engine output batch size does not match input batch size");
  }
  for (const auto& image : confidences) {
    if (image.size() != expectedOutputCount) {
      throw std::runtime_error("engine output count does not match model metadata");
    }
    for (const float confidence : image) {
      if (!std::isfinite(confidence) || confidence < 0.0F || confidence > 1.0F) {
        throw std::runtime_error("engine confidence must be finite and within [0, 1]");
      }
    }
  }
}

}  // namespace tagger::inference
