#include "tagger/inference/model_registry.hpp"

#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>

int main(int argc, char** argv) {
  try {
    if (argc < 2 || argc > 4) {
      throw std::invalid_argument(
          "usage: tagger_model_package_install SOURCE_MANIFEST [MODEL_ROOT]\n"
          "   or: tagger_model_package_install repository SOURCE_DIRECTORY [MODEL_ROOT]");
    }
    const bool repositoryMode = std::string_view(argv[1]) == "repository";
    if ((repositoryMode && (argc < 3 || argc > 4)) ||
        (!repositoryMode && argc > 3)) {
      throw std::invalid_argument("model install command arguments are invalid");
    }
    const int sourceIndex = repositoryMode ? 2 : 1;
    const int rootIndex = repositoryMode ? 3 : 2;
    const std::filesystem::path source =
        std::filesystem::absolute(argv[sourceIndex]).lexically_normal();
    const std::filesystem::path modelRoot =
        tagger::inference::currentPlatformModelRoot(
            argc > rootIndex
                ? std::optional<std::filesystem::path>(argv[rootIndex])
                : std::nullopt);
    const std::vector<tagger::inference::InferenceBackend> backends{
        tagger::inference::InferenceBackend::onnxCpu};
    const tagger::inference::InstalledModelPackage installed = repositoryMode
        ? tagger::inference::installModelRepository(
              modelRoot, source,
              tagger::inference::kEva02V3RepositoryProfile, backends)
        : tagger::inference::installModelPackage(modelRoot, source, backends);
    std::cout << "state=" << (installed.reused ? "reused" : "installed")
              << '\n'
              << "sourceKind=" << (repositoryMode ? "repository" : "manifest")
              << '\n'
              << "modelId=" << installed.package.manifest.modelId << '\n'
              << "semanticRevision="
              << installed.package.manifest.semanticModelRevision << '\n'
              << "directory=" << installed.directory << '\n'
              << "manifest=" << installed.manifestPath << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Model package installation failed: " << error.what() << '\n';
    return 1;
  }
}
