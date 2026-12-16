#pragma once

#include <cstddef>
#include <string>

#include "tagger/inference/tensor.hpp"

namespace tagger::inference {

struct ModelInfo {
  std::string modelId;
  std::string revision;
  std::string inputName;
  std::string outputName;
  InputTensorSpec input;
  std::size_t outputCount = 0;
  std::size_t maximumBatchSize = 0;
};

void validateModelInfo(const ModelInfo& modelInfo);

}  // namespace tagger::inference
