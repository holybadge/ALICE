#include "tagger/inference/engine_registry.hpp"

#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace tagger::inference;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

template <typename Exception, typename Function>
void requireThrows(Function&& function, std::string_view expectedMessage) {
  try {
    function();
  } catch (const Exception& error) {
    require(std::string_view(error.what()).find(expectedMessage) != std::string_view::npos,
            "exception did not contain the expected message");
    return;
  }
  throw std::runtime_error("expected exception was not thrown");
}

class FakeEngine final : public InferenceEngine {
 public:
  explicit FakeEngine(std::string revision)
      : info_{"test-model", std::move(revision), "input", "output",
              {TensorLayout::nhwc, 1, 1, 3}, 2, 4} {}

  const ModelInfo& modelInfo() const noexcept override { return info_; }
  BatchConfidences predict(std::span<const TensorInput> inputs) override {
    return BatchConfidences(inputs.size(), ImageConfidences{0.25F, 0.75F});
  }

 private:
  ModelInfo info_;
};

void testPriorityAndUnavailableFallback() {
  EngineRegistry registry;
  int cudaCalls = 0;
  int cpuCalls = 0;
  registry.registerFactory(InferenceBackend::onnxCuda, [&] {
    ++cudaCalls;
    throw BackendUnavailableError("CUDA provider is not installed");
    return std::unique_ptr<InferenceEngine>{};
  });
  registry.registerFactory(InferenceBackend::onnxCpu, [&] {
    ++cpuCalls;
    return std::make_unique<FakeEngine>("cpu-v1");
  });

  SelectedInferenceEngine selected = registry.create(
      {InferenceBackend::tensorRt, InferenceBackend::onnxCuda,
       InferenceBackend::onnxCpu});
  require(selected.backend == InferenceBackend::onnxCpu, "wrong fallback backend selected");
  require(selected.engine->modelInfo().revision == "cpu-v1", "wrong engine returned");
  require(cudaCalls == 1 && cpuCalls == 1, "factory call count is incorrect");
  require(selected.unavailableBackends.size() == 2, "fallback attempts were not recorded");
  require(selected.unavailableBackends[0].backend == InferenceBackend::tensorRt &&
              selected.unavailableBackends[1].reason == "CUDA provider is not installed",
          "fallback diagnostics are incorrect");
}

void testFirstAvailableWins() {
  EngineRegistry registry;
  int cpuCalls = 0;
  registry.registerFactory(InferenceBackend::tensorRt, [] {
    return std::make_unique<FakeEngine>("trt-v1");
  });
  registry.registerFactory(InferenceBackend::onnxCpu, [&] {
    ++cpuCalls;
    return std::make_unique<FakeEngine>("cpu-v1");
  });
  SelectedInferenceEngine selected =
      registry.create({InferenceBackend::tensorRt, InferenceBackend::onnxCpu});
  require(selected.backend == InferenceBackend::tensorRt && cpuCalls == 0,
          "registry did not stop at the first available backend");
  require(selected.unavailableBackends.empty(), "successful first attempt recorded failures");
}

void testFatalFailureDoesNotFallback() {
  EngineRegistry registry;
  int cpuCalls = 0;
  registry.registerFactory(InferenceBackend::tensorRt, []() -> std::unique_ptr<InferenceEngine> {
    throw std::runtime_error("cached plan checksum mismatch");
  });
  registry.registerFactory(InferenceBackend::onnxCpu, [&] {
    ++cpuCalls;
    return std::make_unique<FakeEngine>("cpu-v1");
  });
  requireThrows<std::runtime_error>(
      [&] {
        static_cast<void>(registry.create(
            {InferenceBackend::tensorRt, InferenceBackend::onnxCpu}));
      },
      "checksum mismatch");
  require(cpuCalls == 0, "fatal backend error was incorrectly hidden by fallback");
}

void testInvalidConfiguration() {
  EngineRegistry registry;
  requireThrows<std::invalid_argument>(
      [&] { registry.registerFactory(InferenceBackend::onnxCpu, {}); }, "must not be empty");
  registry.registerFactory(InferenceBackend::onnxCpu, [] {
    return std::make_unique<FakeEngine>("cpu-v1");
  });
  require(registry.contains(InferenceBackend::onnxCpu), "registered backend was not found");
  requireThrows<std::invalid_argument>(
      [&] {
        registry.registerFactory(InferenceBackend::onnxCpu, [] {
          return std::make_unique<FakeEngine>("duplicate");
        });
      },
      "already registered");
  requireThrows<std::invalid_argument>([&] { static_cast<void>(registry.create({})); },
                                       "must not be empty");
  requireThrows<std::invalid_argument>(
      [&] {
        static_cast<void>(registry.create(
            {InferenceBackend::onnxCpu, InferenceBackend::onnxCpu}));
      },
      "duplicate");
}

void testNoBackendAvailable() {
  EngineRegistry registry;
  registry.registerFactory(InferenceBackend::tensorRt, []() -> std::unique_ptr<InferenceEngine> {
    throw BackendUnavailableError("cache miss");
  });
  requireThrows<BackendUnavailableError>(
      [&] {
        static_cast<void>(registry.create(
            {InferenceBackend::tensorRt, InferenceBackend::onnxCuda}));
      },
      "tensorRt: cache miss; onnxCuda: backend is not registered");
  require(inferenceBackendName(InferenceBackend::tensorRt) == "tensorRt" &&
              inferenceBackendName(InferenceBackend::onnxCuda) == "onnxCuda" &&
              inferenceBackendName(InferenceBackend::onnxCpu) == "onnxCpu",
          "backend protocol names changed");
}

}  // namespace

int main() {
  try {
    testPriorityAndUnavailableFallback();
    testFirstAvailableWins();
    testFatalFailureDoesNotFallback();
    testInvalidConfiguration();
    testNoBackendAvailable();
    std::cout << "engine_registry_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "engine_registry_test failed: " << error.what() << '\n';
    return 1;
  }
}
