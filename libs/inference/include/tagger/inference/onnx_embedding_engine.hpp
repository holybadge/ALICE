#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "tagger/inference/embedding_engine.hpp"
#include "tagger/inference/onnx_engine.hpp"

namespace tagger::inference {

struct OnnxEmbeddingOptions {
  std::string modelId;
  std::string revision;
  OnnxExecutionProvider provider = OnnxExecutionProvider::cpu;
  std::size_t maximumBatchSize = 8;
  int intraOpThreads = 0;
  std::filesystem::path windowsMlCacheDir;
  // Optional explicit tensor names; when empty, the first matching tensor is selected.
  std::string inputName;
  std::string attentionMaskName;
  std::string outputName;
  bool normalizeOutput = true;
  std::optional<std::size_t> fallbackImageWidth;
  std::optional<std::size_t> fallbackImageHeight;
};

class OnnxImageEmbeddingEngine final : public ImageEmbeddingEngine {
 public:
  OnnxImageEmbeddingEngine(const std::filesystem::path& modelPath,
                           OnnxEmbeddingOptions options);
  ~OnnxImageEmbeddingEngine() override;

  OnnxImageEmbeddingEngine(const OnnxImageEmbeddingEngine&) = delete;
  OnnxImageEmbeddingEngine& operator=(const OnnxImageEmbeddingEngine&) = delete;
  OnnxImageEmbeddingEngine(OnnxImageEmbeddingEngine&&) noexcept;
  OnnxImageEmbeddingEngine& operator=(OnnxImageEmbeddingEngine&&) noexcept;

  [[nodiscard]] const EmbeddingModelInfo& modelInfo() const noexcept override;
  BatchEmbeddings embedImages(std::span<const TensorInput> inputs) override;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

class OnnxTextEmbeddingEngine final : public TextEmbeddingEngine {
 public:
  OnnxTextEmbeddingEngine(const std::filesystem::path& modelPath,
                          OnnxEmbeddingOptions options);
  ~OnnxTextEmbeddingEngine() override;

  OnnxTextEmbeddingEngine(const OnnxTextEmbeddingEngine&) = delete;
  OnnxTextEmbeddingEngine& operator=(const OnnxTextEmbeddingEngine&) = delete;
  OnnxTextEmbeddingEngine(OnnxTextEmbeddingEngine&&) noexcept;
  OnnxTextEmbeddingEngine& operator=(OnnxTextEmbeddingEngine&&) noexcept;

  [[nodiscard]] const EmbeddingModelInfo& modelInfo() const noexcept override;
  BatchEmbeddings embedTexts(
      std::span<const TokenSequenceInput> inputs) override;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace tagger::inference
