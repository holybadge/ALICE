#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tagger/inference/tensor.hpp"

namespace tagger::inference {

enum class EmbeddingModality {
  image,
  text,
};

enum class EmbeddingQuantization {
  fp16,
  int8,
  fp32,
};

[[nodiscard]] std::string_view embeddingQuantizationName(
    EmbeddingQuantization quantization);
[[nodiscard]] EmbeddingQuantization parseEmbeddingQuantization(
    std::string_view name);
[[nodiscard]] std::size_t embeddingByteSize(
    EmbeddingQuantization quantization,
    std::size_t dimension);

struct EmbeddingModelInfo {
  std::string modelId;
  std::string revision;
  EmbeddingModality modality = EmbeddingModality::image;
  std::size_t dimension = 0;
  std::optional<InputTensorSpec> imageInput;
  std::size_t maxTokenLength = 0;
  std::size_t maxBatchSize = 1;
  bool normalized = true;
};

struct TokenSequenceInput {
  std::span<const std::int64_t> inputIds;
  std::span<const std::int64_t> attentionMask;
};

using EmbeddingVector = std::vector<float>;
using BatchEmbeddings = std::vector<EmbeddingVector>;

class ImageEmbeddingEngine {
 public:
  virtual ~ImageEmbeddingEngine() = default;

  [[nodiscard]] virtual const EmbeddingModelInfo& modelInfo() const noexcept = 0;
  virtual BatchEmbeddings embedImages(std::span<const TensorInput> inputs) = 0;
};

class TextEmbeddingEngine {
 public:
  virtual ~TextEmbeddingEngine() = default;

  [[nodiscard]] virtual const EmbeddingModelInfo& modelInfo() const noexcept = 0;
  virtual BatchEmbeddings embedTexts(
      std::span<const TokenSequenceInput> inputs) = 0;
};

// Normalizes `values` in-place to unit L2 length and returns the original norm.
// Throws std::invalid_argument for empty, non-finite, or zero-norm vectors.
[[nodiscard]] float l2Normalize(std::span<float> values);

struct EncodedEmbedding {
  EmbeddingQuantization quantization = EmbeddingQuantization::fp16;
  std::size_t dimension = 0;
  std::vector<std::uint8_t> bytes;
  float scale = 1.0F;
  float l2Norm = 1.0F;
};

// Encodes a finite non-zero embedding vector after L2 normalization.
[[nodiscard]] EncodedEmbedding encodeEmbedding(
    std::span<const float> values,
    EmbeddingQuantization quantization);

[[nodiscard]] std::vector<std::uint8_t> encodeEmbeddingFp16(
    std::span<const float> values);
[[nodiscard]] std::vector<float> decodeEmbeddingFp16(
    std::span<const std::uint8_t> bytes);

struct QuantizedInt8Embedding {
  std::vector<std::uint8_t> bytes;
  float scale = 1.0F;
};

[[nodiscard]] QuantizedInt8Embedding encodeEmbeddingInt8(
    std::span<const float> values);
[[nodiscard]] std::vector<float> decodeEmbeddingInt8(
    std::span<const std::uint8_t> bytes,
    float scale);

[[nodiscard]] std::vector<std::uint8_t> encodeEmbeddingFp32(
    std::span<const float> values);
[[nodiscard]] std::vector<float> decodeEmbeddingFp32(
    std::span<const std::uint8_t> bytes);

[[nodiscard]] std::vector<float> decodeEmbedding(
    EmbeddingQuantization quantization,
    std::span<const std::uint8_t> bytes,
    float scale = 1.0F);

// High-throughput dot-product kernels for unit-normalized query vectors.
// Callers must pass matching dimensions (checked via embeddingByteSize).
[[nodiscard]] float dotProductFp32(std::span<const float> query,
                                   std::span<const float> target) noexcept;
[[nodiscard]] float dotProductFp16(
    std::span<const float> query,
    std::span<const std::uint8_t> fp16Bytes) noexcept;
[[nodiscard]] float dotProductInt8(
    std::span<const float> query,
    std::span<const std::uint8_t> int8Bytes,
    float scale) noexcept;
[[nodiscard]] float dotProductEncoded(
    std::span<const float> query,
    EmbeddingQuantization quantization,
    std::span<const std::uint8_t> bytes,
    float scale = 1.0F) noexcept;

// Combines positive and negative seed embeddings into a single unit query
// vector: normalize(mean(positives) - negativeWeight * mean(negatives)).
[[nodiscard]] EmbeddingVector combineQueryVectors(
    std::span<const EmbeddingVector> positives,
    std::span<const EmbeddingVector> negatives = {},
    float negativeWeight = 0.5F);

}  // namespace tagger::inference
