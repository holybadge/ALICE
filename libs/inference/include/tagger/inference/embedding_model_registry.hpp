#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/inference/embedding_engine.hpp"
#include "tagger/inference/text_tokenizer.hpp"

namespace tagger::inference {

enum class EmbeddingColorOrder {
  rgb,
  bgr,
};

enum class EmbeddingResizeMode {
  stretch,
  centerCrop,
  letterbox,
  stretchBilinear,
  stretchBicubic,
};

// Defaults match SigLIP / SigLIP 2 standard image preprocessing:
// RGB, stretch resize, rescale 1/255, mean=0.5, std=0.5.
struct EmbeddingImagePreprocess {
  EmbeddingColorOrder colorOrder = EmbeddingColorOrder::rgb;
  EmbeddingResizeMode resizeMode = EmbeddingResizeMode::stretch;
  std::array<float, 3> mean = {0.5F, 0.5F, 0.5F};
  std::array<float, 3> std = {0.5F, 0.5F, 0.5F};
  float rescale = 1.0F / 255.0F;
  std::optional<std::size_t> width;
  std::optional<std::size_t> height;
};

struct EmbeddingModelManifest {
  int schemaVersion = 1;
  std::string modelId;
  std::string revision;
  std::string displayName;
  std::optional<std::size_t> dimension;
  std::string visionModelRelativePath;
  std::optional<std::string> textModelRelativePath;
  std::optional<std::string> tokenizerRelativePath;
  EmbeddingQuantization defaultQuantization = EmbeddingQuantization::fp16;
  std::size_t maxTokenLength = 64;
  bool padToMaxLength = true;
  TextTokenizerOptions tokenizerOptions;
  EmbeddingImagePreprocess preprocess;
  std::string visionInputName;
  std::string visionOutputName;
  std::string textInputName;
  std::string textAttentionMaskName;
  std::string textOutputName;
  bool normalizeOutput = true;
};

struct InstalledEmbeddingModelPackage {
  std::filesystem::path directory;
  std::filesystem::path manifestPath;
  EmbeddingModelManifest manifest;
  std::filesystem::path visionModelPath;
  std::optional<std::filesystem::path> textModelPath;
  std::optional<std::filesystem::path> tokenizerPath;

  [[nodiscard]] bool supportsTextSearch() const noexcept {
    return textModelPath.has_value() && tokenizerPath.has_value();
  }
};

struct EmbeddingRegistryIssue {
  std::string code;
  std::string path;
  std::string message;
};

struct EmbeddingRegistryDiagnostics {
  std::size_t invalidPackageCount = 0;
  std::vector<EmbeddingRegistryIssue> issues;
};

struct EmbeddingModelInstallOptions {
  std::string preset = "auto";  // "auto", "siglip2", "siglip", "clip"
  std::optional<std::string> modelId;
  std::optional<std::string> revision;
  std::optional<std::string> displayName;
  std::optional<EmbeddingQuantization> quantization;
  bool overwrite = false;
  bool preferHardlink = true;
};

// Loads and validates a single `embedding-manifest.json` package.
[[nodiscard]] InstalledEmbeddingModelPackage loadEmbeddingModelManifest(
    const std::filesystem::path& manifestPath);

// Installs an embedding model repository (either a pre-packaged directory with
// `embedding-manifest.json` or a raw HuggingFace/ONNX model directory containing
// vision_model*.onnx and optional text_model*.onnx + tokenizer.json) into
// `<modelRoot>/embeddings/<modelId>/<revision>/` atomically.
[[nodiscard]] InstalledEmbeddingModelPackage installEmbeddingModelRepository(
    const std::filesystem::path& modelRoot,
    const std::filesystem::path& sourceDirectory,
    const EmbeddingModelInstallOptions& options = {});

// Discovers installed embedding packages under `<modelRoot>/embeddings/`.
// Supports `<modelRoot>/embeddings/<model-id>/<revision>/embedding-manifest.json`
// as well as `<modelRoot>/embeddings/<dir>/embedding-manifest.json`.
class EmbeddingModelRegistry {
 public:
  static EmbeddingModelRegistry loadIsolated(
      const std::filesystem::path& modelRoot,
      EmbeddingRegistryDiagnostics* diagnostics = nullptr);

  [[nodiscard]] std::span<const InstalledEmbeddingModelPackage> packages() const noexcept;
  [[nodiscard]] const InstalledEmbeddingModelPackage* find(
      std::string_view modelId,
      std::string_view revision) const noexcept;
  [[nodiscard]] const InstalledEmbeddingModelPackage& require(
      std::string_view modelId,
      std::string_view revision) const;

 private:
  explicit EmbeddingModelRegistry(std::vector<InstalledEmbeddingModelPackage> packages);
  std::vector<InstalledEmbeddingModelPackage> packages_;
};

}  // namespace tagger::inference
