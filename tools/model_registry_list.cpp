#include "tagger/inference/model_registry.hpp"

#include <filesystem>
#include <iostream>
#include <stdexcept>

int main(int argc, char** argv) {
  try {
    if (argc > 2) {
      throw std::invalid_argument(
          "usage: tagger_model_registry_list [MODEL_ROOT]");
    }
    const std::filesystem::path modelRoot =
        tagger::inference::currentPlatformModelRoot(
            argc == 2 ? std::optional<std::filesystem::path>(argv[1])
                      : std::nullopt);
    if (argc == 1) {
      std::filesystem::create_directories(modelRoot);
    }
    const tagger::inference::ModelRegistry registry =
        tagger::inference::ModelRegistry::load(
            modelRoot, {tagger::inference::InferenceBackend::onnxCpu});
    std::cout << "modelRoot=" << modelRoot << '\n'
              << "modelCount=" << registry.modelIds().size() << '\n'
              << "packageCount=" << registry.packages().size() << '\n';
    for (const auto& package : registry.packages()) {
      std::cout << "modelId=" << package.manifest.modelId << '\n'
                << "semanticRevision="
                << package.manifest.semanticModelRevision << '\n'
                << "artifactRevision=" << package.manifest.artifactRevision
                << '\n'
                << "vocabularyRevision="
                << package.manifest.vocabularyRevision << '\n'
                << "preprocessVersion="
                << package.manifest.preprocessVersion << '\n'
                << "sourceArtifact="
                << package.modelPackage.config.sourceArtifactPath << '\n';
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Model registry inspection failed: " << error.what() << '\n';
    return 1;
  }
}
