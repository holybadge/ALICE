#include "tagger/inference/inference_runtime.hpp"
#include "tagger/inference/tensorrt_engine.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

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

TensorRtBuildIdentity currentTestIdentity() {
  TensorRtBuildIdentity identity;
  identity.modelId = "test-model";
  identity.semanticModelSha256 = std::string(64, '1');
  identity.sourceArtifactSha256 = std::string(64, '2');
  identity.vocabularySha256 = std::string(64, '3');
  identity.preprocessVersion = 1;
  identity.platform = currentTensorRtPlatformIdentity();
  identity.minimumBatchSize = 1;
  identity.optimalBatchSize = 1;
  identity.maximumBatchSize = 1;
  return identity;
}

}  // namespace

int main() {
  namespace fs = std::filesystem;
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-trt-registry-test-" + std::to_string(
                            std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(root);
    const TensorRtBuildIdentity identity = currentTestIdentity();

    const fs::path semantic = root / "semantic.onnx";
    const fs::path artifact = root / "artifact.onnx";
    const fs::path vocabulary = root / "tags.csv";
    std::ofstream(semantic, std::ios::binary) << "semantic";
    std::ofstream(artifact, std::ios::binary) << "artifact";
    std::ofstream(vocabulary, std::ios::binary)
        << "tag_id,name,category,count\n1,tag,0,1\n";
    InferenceModelPackage modelPackage = loadInferenceModelPackage(
        {"test-model", semantic, artifact, vocabulary, 1, std::nullopt,
         {InferenceBackend::tensorRt}});
    const TensorRtBuildIdentity fromPackage = currentTensorRtBuildIdentity(
        modelPackage.identity, 1, 2, 4);
    const TensorRtBuildIdentity fromPaths = currentTensorRtBuildIdentity(
        "test-model", semantic, artifact, vocabulary, 1, 1, 2, 4);
    require(fromPackage == fromPaths,
            "model package and path build identities differ");

    EngineRegistry missingRegistry;
    registerCachedTensorRtEngineFactory(missingRegistry, root, identity);
    requireThrows<BackendUnavailableError>(
        [&] { static_cast<void>(missingRegistry.create({InferenceBackend::tensorRt})); },
        "cache miss");

    const fs::path invalidDirectory = root / tensorRtCacheKey(identity);
    fs::create_directory(invalidDirectory);
    std::ofstream(invalidDirectory / "engine.plan", std::ios::binary) << "invalid";
    EngineRegistry corruptRegistry;
    registerCachedTensorRtEngineFactory(corruptRegistry, root, identity);
    requireThrows<std::runtime_error>(
        [&] { static_cast<void>(corruptRegistry.create({InferenceBackend::tensorRt})); },
        "manifest");

    fs::remove_all(root);
    std::cout << "tensorrt_registry_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "tensorrt_registry_test failed: " << error.what() << '\n';
    return 1;
  }
}
