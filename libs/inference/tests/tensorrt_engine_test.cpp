#include "tagger/inference/tensorrt_engine.hpp"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace tagger::inference;

void require(bool value, std::string_view message) {
  if (!value) throw std::runtime_error(std::string(message));
}



}  // namespace

int main(int argc, char** argv) {
  try {
    require(argc == 2, "expected TensorRT PLAN argument");
    TensorRtEngineOptions options;
    options.modelId = "wd-eva02-large-tagger-v3";
    options.revision = "fp16-test";
    TensorRtEngine engine(std::filesystem::path(argv[1]), options);
    const ModelInfo& info = engine.modelInfo();
    require(info.input.layout == TensorLayout::nhwc && info.input.height == 448 &&
                info.input.width == 448 && info.input.channels == 3,
            "unexpected TensorRT input metadata");
    require(info.outputCount == 10861 && info.maximumBatchSize == 2,
            "unexpected TensorRT output or batch metadata");
    require(info.inputName == "input" && info.outputName == "output",
            "unexpected TensorRT tensor names");

    OwnedTensorInput input(info.input, std::vector<float>(tensorElementCount(info.input), 0.0F));
    const BatchConfidences single = engine.predict(std::vector<TensorInput>{input.view()});
    validateBatchConfidences(single, 1, info.outputCount);
    const BatchConfidences batch =
        engine.predict(std::vector<TensorInput>{input.view(), input.view()});
    validateBatchConfidences(batch, 2, info.outputCount);
    require(batch[0] == batch[1], "identical TensorRT batch inputs produced different outputs");

    try {
      static_cast<void>(engine.predict(
          std::vector<TensorInput>{input.view(), input.view(), input.view()}));
      throw std::runtime_error("oversized TensorRT batch was accepted");
    } catch (const std::invalid_argument&) {
    }
    std::cout << "tensorrt_engine_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "tensorrt_engine_test failed: " << error.what() << '\n';
    return 1;
  }
}
