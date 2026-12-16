#include "tagger/inference/onnx_engine.hpp"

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
    require(argc == 3, "expected MODEL and cpu|cuda|fallback arguments");
    const std::string_view providerName(argv[2]);
    require(providerName == "cpu" || providerName == "cuda" ||
                providerName == "fallback",
            "invalid provider argument");
    OnnxEngineOptions options;
    options.modelId = "wd-eva02-large-tagger-v3";
    options.revision = "v3";
    options.maximumBatchSize = 0;
    options.automaticDynamicBatchSize = 4;
    options.provider = providerName == "cuda" ? OnnxExecutionProvider::cuda
                                               : OnnxExecutionProvider::cpu;
    EngineRegistry registry;
    if (providerName == "fallback") {
      OnnxEngineOptions cuda = options;
      cuda.provider = OnnxExecutionProvider::cuda;
      registerOnnxEngineFactory(registry, std::filesystem::path(argv[1]), cuda);
      registerOnnxEngineFactory(registry, std::filesystem::path(argv[1]), options);
    } else {
      registerOnnxEngineFactory(registry, std::filesystem::path(argv[1]), options);
    }
    SelectedInferenceEngine selected = registry.create(
        providerName == "fallback"
            ? std::vector{InferenceBackend::onnxCuda, InferenceBackend::onnxCpu}
            : std::vector{providerName == "cuda" ? InferenceBackend::onnxCuda
                                                   : InferenceBackend::onnxCpu});
    if (providerName == "fallback") {
      require(selected.backend == InferenceBackend::onnxCpu &&
                  selected.unavailableBackends.size() == 1 &&
                  selected.unavailableBackends.front().backend ==
                      InferenceBackend::onnxCuda,
              "CPU-only ONNX registry did not fall back from CUDA to CPU");
    } else {
      require(selected.unavailableBackends.empty(),
              "ONNX registry unexpectedly fell back");
    }
    InferenceEngine& engine = *selected.engine;
    const ModelInfo& info = engine.modelInfo();
    require(info.input.layout == TensorLayout::nhwc && info.input.height == 448 &&
                info.input.width == 448 && info.input.channels == 3,
            "unexpected EVA02 input metadata");
    require(info.outputCount == 10861 && info.maximumBatchSize == 4,
            "unexpected EVA02 output or batch metadata");
    require(!info.inputName.empty() && !info.outputName.empty(), "missing tensor names");

    OwnedTensorInput input(info.input, std::vector<float>(tensorElementCount(info.input), 0.0F));
    const std::vector<TensorInput> inputs{input.view()};
    const BatchConfidences result = engine.predict(inputs);
    validateBatchConfidences(result, 1, 10861);

    const std::vector<TensorInput> batch{input.view(), input.view()};
    const BatchConfidences batchResult = engine.predict(batch);
    validateBatchConfidences(batchResult, 2, 10861);
    require(batchResult[0] == batchResult[1], "identical batch inputs produced different outputs");

    try {
      const std::vector<TensorInput> tooLarge{
          input.view(), input.view(), input.view(), input.view(), input.view()};
      static_cast<void>(engine.predict(tooLarge));
      throw std::runtime_error("oversized ONNX batch was accepted");
    } catch (const std::invalid_argument&) {
    }
    try {
      OnnxEngineOptions invalid = options;
      invalid.automaticDynamicBatchSize = 0;
      static_cast<void>(OnnxEngine(std::filesystem::path(argv[1]), invalid));
      throw std::runtime_error("zero automatic ONNX batch size was accepted");
    } catch (const std::invalid_argument&) {
    }
    std::cout << "onnx_engine_test passed (" << providerName << ")\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "onnx_engine_test failed: " << error.what() << '\n';
    return 1;
  }
}
