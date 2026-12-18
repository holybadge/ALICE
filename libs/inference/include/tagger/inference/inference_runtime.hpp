#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "tagger/inference/engine_registry.hpp"
#include "tagger/inference/tag_vocabulary.hpp"
#include "tagger/inference/tensor.hpp"

namespace tagger::inference {

struct InferenceModelConfig {
  std::string modelId;
  std::filesystem::path semanticModelPath;
  std::filesystem::path sourceArtifactPath;
  std::filesystem::path vocabularyPath;
  int preprocessVersion = 0;
  std::optional<InputTensorSpec> expectedInput;
  std::vector<InferenceBackend> backendPreference;
};

struct InferenceModelIdentity {
  std::string modelId;
  std::string semanticModelSha256;
  std::string sourceArtifactSha256;
  std::string vocabularySha256;
  int preprocessVersion = 0;

  friend bool operator==(const InferenceModelIdentity&,
                         const InferenceModelIdentity&) = default;
};

struct InferenceModelPackage {
  InferenceModelConfig config;
  InferenceModelIdentity identity;
  TagVocabulary vocabulary;
};

struct ModelCategoryPolicy {
  std::string name;
  float threshold = 0.0F;
  std::size_t candidateLimit = 0;
  std::size_t displayLimit = 0;
  std::string selection;
};

struct ModelManifest {
  int schemaVersion = 0;
  std::string modelId;
  std::string semanticModelRevision;
  std::string artifactRevision;
  std::string vocabularyId;
  std::string vocabularyRevision;
  std::size_t tagCount = 0;
  InputTensorSpec input;
  std::string tensorType;
  std::string channelOrder;
  int preprocessVersion = 0;
  std::string orientation;
  std::string alphaComposite;
  std::string fit;
  std::string padding;
  std::string resize;
  float rescale = 1.0F;
  std::optional<std::array<float, 3>> mean;
  std::optional<std::array<float, 3>> std;
  std::string outputActivation = "none";
  std::vector<std::string> acceptedUploadEncodings;
  ModelCategoryPolicy general;
  ModelCategoryPolicy character;
  ModelCategoryPolicy rating;
  std::filesystem::path semanticModelRelativePath;
  std::filesystem::path sourceArtifactRelativePath;
  std::filesystem::path vocabularyRelativePath;
};

struct ManifestModelPackage {
  ModelManifest manifest;
  InferenceModelPackage modelPackage;
};

// Strict layout: MODEL_ROOT/<model-id>/<revision>/manifest.json. Discovery does
// not follow symlink directories and returns paths in deterministic order.
[[nodiscard]] std::vector<std::filesystem::path> discoverModelManifests(
    const std::filesystem::path& modelRoot);

// Unknown/missing JSON fields, unsupported algorithms, unsafe relative paths,
// and content hash/tag-count mismatches are rejected.
[[nodiscard]] ManifestModelPackage loadInferenceModelManifest(
    const std::filesystem::path& manifestPath,
    std::vector<InferenceBackend> backendPreference);

// Loads and validates all provider-independent model assets. Hashes are content
// identities without the "sha256:" protocol prefix used by external JSON.
[[nodiscard]] InferenceModelPackage loadInferenceModelPackage(
    InferenceModelConfig config);

struct InferenceRuntime {
  InferenceModelPackage modelPackage;
  SelectedInferenceEngine selectedEngine;

  [[nodiscard]] InferenceEngine& engine() noexcept {
    return *selectedEngine.engine;
  }
  [[nodiscard]] const InferenceEngine& engine() const noexcept {
    return *selectedEngine.engine;
  }
  [[nodiscard]] InferenceBackend backend() const noexcept {
    return selectedEngine.backend;
  }
};

// Selects a registered backend and checks its runtime metadata against the
// provider-independent package before any image preprocessing is performed.
[[nodiscard]] InferenceRuntime createInferenceRuntime(
    InferenceModelPackage modelPackage,
    const EngineRegistry& registry);

}  // namespace tagger::inference
