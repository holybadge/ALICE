#include "tagger/inference/embedding_engine.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace tagger::inference;

void require(bool condition, std::string_view message) {
  if (!condition) {
    throw std::runtime_error(std::string(message));
  }
}

template <typename Fn>
void requireThrows(Fn&& fn, std::string_view expected) {
  try {
    fn();
  } catch (const std::exception& error) {
    if (std::string_view(error.what()).find(expected) == std::string_view::npos) {
      throw std::runtime_error("expected exception containing '" +
                               std::string(expected) + "', got: " + error.what());
    }
    return;
  }
  throw std::runtime_error("expected exception was not thrown");
}

std::vector<float> syntheticVector(std::size_t dimension, std::uint32_t seed) {
  std::vector<float> vec(dimension);
  std::uint32_t state = seed * 1664525U + 1013904223U;
  for (std::size_t i = 0; i < dimension; ++i) {
    state = state * 1664525U + 1013904223U;
    vec[i] = static_cast<float>(static_cast<std::int32_t>(state) >> 16) / 32768.0F;
  }
  (void)l2Normalize(vec);
  return vec;
}

}  // namespace

int main() {
  try {
    // 1. L2 normalization & error checks
    {
      std::vector<float> vec{3.0F, 4.0F};
      const float norm = l2Normalize(vec);
      require(std::abs(norm - 5.0F) < 1e-5F, "original norm mismatch");
      require(std::abs(vec[0] - 0.6F) < 1e-5F && std::abs(vec[1] - 0.8F) < 1e-5F,
              "normalized components mismatch");

      std::vector<float> zero{0.0F, 0.0F};
      requireThrows([&] { (void)l2Normalize(zero); }, "positive L2 norm");
      std::vector<float> empty;
      requireThrows([&] { (void)l2Normalize(empty); }, "must not be empty");
    }

    // 2. Quantization round-trip & dot product accuracy (768-d SigLIP size)
    {
      constexpr std::size_t kDim = 768;
      const auto q = syntheticVector(kDim, 1);
      const auto t = syntheticVector(kDim, 2);
      const float exactDot = dotProductFp32(q, t);

      const auto fp16 = encodeEmbedding(t, EmbeddingQuantization::fp16);
      require(fp16.bytes.size() == kDim * 2, "fp16 byte size mismatch");
      const auto fp16Decoded = decodeEmbedding(fp16.quantization, fp16.bytes, fp16.scale);
      require(fp16Decoded.size() == kDim, "fp16 decode size mismatch");
      const float fp16Dot = dotProductEncoded(q, fp16.quantization, fp16.bytes, fp16.scale);
      require(std::abs(fp16Dot - exactDot) < 1e-3F,
              "fp16 dot product accuracy exceeded 1e-3");

      const auto int8 = encodeEmbedding(t, EmbeddingQuantization::int8);
      require(int8.bytes.size() == kDim, "int8 byte size mismatch");
      const auto int8Decoded = decodeEmbedding(int8.quantization, int8.bytes, int8.scale);
      require(int8Decoded.size() == kDim, "int8 decode size mismatch");
      const float int8Dot = dotProductEncoded(q, int8.quantization, int8.bytes, int8.scale);
      require(std::abs(int8Dot - exactDot) < 1e-2F,
              "int8 dot product accuracy exceeded 1e-2");

      const auto fp32 = encodeEmbedding(t, EmbeddingQuantization::fp32);
      require(fp32.bytes.size() == kDim * 4, "fp32 byte size mismatch");
      const float fp32Dot = dotProductEncoded(q, fp32.quantization, fp32.bytes, fp32.scale);
      require(std::abs(fp32Dot - exactDot) < 1e-6F, "fp32 dot product mismatch");

      // Self similarity is ~1.0
      const auto qFp16 = encodeEmbedding(q, EmbeddingQuantization::fp16);
      require(std::abs(dotProductFp16(q, qFp16.bytes) - 1.0F) < 2e-3F,
              "fp16 self dot product mismatch");

      // SIMD & scalar tail parity across non-aligned lengths
      for (const std::size_t len :
           {1U, 3U, 7U, 8U, 15U, 16U, 17U, 31U, 33U, 512U, 1152U}) {
        const auto u = syntheticVector(len, static_cast<std::uint32_t>(len + 11));
        const auto v = syntheticVector(len, static_cast<std::uint32_t>(len + 29));
        float refDot = 0.0F;
        for (std::size_t i = 0; i < len; ++i) refDot += u[i] * v[i];
        require(std::abs(dotProductFp32(u, v) - refDot) < 1e-4F,
                "dotProductFp32 mismatch on length " + std::to_string(len));
        const auto vFp16 = encodeEmbedding(v, EmbeddingQuantization::fp16);
        require(std::abs(dotProductFp16(u, vFp16.bytes) - refDot) < 2e-3F,
                "dotProductFp16 mismatch on length " + std::to_string(len));
        const auto vInt8 = encodeEmbedding(v, EmbeddingQuantization::int8);
        require(std::abs(dotProductInt8(u, vInt8.bytes, vInt8.scale) - refDot) < 1e-2F,
                "dotProductInt8 mismatch on length " + std::to_string(len));
      }
    }

    // 3. Multi-vector positive + negative query combination
    {
      const EmbeddingVector a{1.0F, 0.0F, 0.0F};
      const EmbeddingVector b{0.0F, 1.0F, 0.0F};
      const EmbeddingVector neg{0.0F, 0.0F, 1.0F};
      const auto combined = combineQueryVectors(
          std::array<EmbeddingVector, 2>{a, b},
          std::array<EmbeddingVector, 1>{neg}, 0.5F);
      require(combined.size() == 3, "combined vector dim mismatch");
      require(combined[0] > 0.5F && combined[1] > 0.5F && combined[2] < -0.5F,
              "combined vector direction mismatch");
      const float norm = dotProductFp32(combined, combined);
      require(std::abs(norm - 1.0F) < 1e-5F, "combined vector not unit normalized");
    }

    // 4. 100,000 x 768-d scan latency smoke (verify fast inner loop)
    {
      constexpr std::size_t kCount = 100000;
      constexpr std::size_t kDim = 768;
      const auto query = syntheticVector(kDim, 42);
      const auto sampleInt8 = encodeEmbedding(syntheticVector(kDim, 7),
                                              EmbeddingQuantization::int8);
      std::vector<std::uint8_t> arena(kCount * kDim);
      for (std::size_t i = 0; i < kCount; ++i) {
        std::copy(sampleInt8.bytes.begin(), sampleInt8.bytes.end(),
                  arena.begin() + static_cast<std::ptrdiff_t>(i * kDim));
      }
      const auto start = std::chrono::steady_clock::now();
      float best = -2.0F;
      for (std::size_t i = 0; i < kCount; ++i) {
        const float score = dotProductInt8(
            query, std::span<const std::uint8_t>(arena.data() + i * kDim, kDim),
            sampleInt8.scale);
        if (score > best) best = score;
      }
      const auto elapsedMs = std::chrono::duration<double, std::milli>(
                                 std::chrono::steady_clock::now() - start)
                                 .count();
      std::cout << "100k x 768 int8 scan: " << elapsedMs << " ms (best=" << best << ")\n";
      require(std::isfinite(best), "benchmark score is not finite");
    }

    return 0;
  } catch (const std::exception& error) {
    std::cerr << "embedding_engine_test failed: " << error.what() << '\n';
    return 1;
  }
}
