#include "tagger/inference/embedding_engine.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

#if (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
#include <immintrin.h>
#define TAGGER_X86_RUNTIME_SIMD 1
#else
#define TAGGER_X86_RUNTIME_SIMD 0
#endif

namespace tagger::inference {
namespace {

#if TAGGER_X86_RUNTIME_SIMD
bool cpuSupportsAvx2F16cFma() noexcept {
  static const bool supported = [] {
    __builtin_cpu_init();
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma") &&
           __builtin_cpu_supports("f16c");
  }();
  return supported;
}

__attribute__((target("avx2,fma"))) float horizontalSum256(__m256 v) noexcept {
  const __m128 low = _mm256_castps256_ps128(v);
  const __m128 high = _mm256_extractf128_ps(v, 1);
  __m128 sum = _mm_add_ps(low, high);
  sum = _mm_hadd_ps(sum, sum);
  sum = _mm_hadd_ps(sum, sum);
  return _mm_cvtss_f32(sum);
}

__attribute__((target("avx2,fma"))) float dotProductFp32Avx2(
    const float* left, const float* right, std::size_t size) noexcept {
  __m256 acc0 = _mm256_setzero_ps();
  __m256 acc1 = _mm256_setzero_ps();
  std::size_t i = 0;
  for (; i + 16U <= size; i += 16U) {
    acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(left + i),
                           _mm256_loadu_ps(right + i), acc0);
    acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(left + i + 8U),
                           _mm256_loadu_ps(right + i + 8U), acc1);
  }
  for (; i + 8U <= size; i += 8U) {
    acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(left + i),
                           _mm256_loadu_ps(right + i), acc0);
  }
  float total = horizontalSum256(_mm256_add_ps(acc0, acc1));
  for (; i < size; ++i) total += left[i] * right[i];
  return total;
}

__attribute__((target("avx2,fma,f16c"))) float dotProductFp16Avx2(
    const float* q, const std::uint8_t* raw, std::size_t count) noexcept {
  __m256 acc0 = _mm256_setzero_ps();
  __m256 acc1 = _mm256_setzero_ps();
  std::size_t i = 0;
  for (; i + 16U <= count; i += 16U) {
    const __m128i h0 =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(raw + i * 2U));
    const __m128i h1 = _mm_loadu_si128(
        reinterpret_cast<const __m128i*>(raw + (i + 8U) * 2U));
    acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(q + i), _mm256_cvtph_ps(h0), acc0);
    acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(q + i + 8U), _mm256_cvtph_ps(h1),
                           acc1);
  }
  for (; i + 8U <= count; i += 8U) {
    const __m128i h0 =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(raw + i * 2U));
    acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(q + i), _mm256_cvtph_ps(h0), acc0);
  }
  float total = horizontalSum256(_mm256_add_ps(acc0, acc1));
  for (; i < count; ++i) {
    std::uint16_t bits = 0;
    std::memcpy(&bits, raw + i * 2U, 2);
    const __m128i lane = _mm_cvtsi32_si128(bits);
    total += q[i] * _mm_cvtss_f32(_mm_cvtph_ps(lane));
  }
  return total;
}

__attribute__((target("avx2,fma"))) float dotProductInt8Avx2(
    const float* q, const std::int8_t* c, std::size_t count) noexcept {
  __m256 acc0 = _mm256_setzero_ps();
  __m256 acc1 = _mm256_setzero_ps();
  std::size_t i = 0;
  for (; i + 16U <= count; i += 16U) {
    const __m128i b0 =
        _mm_loadl_epi64(reinterpret_cast<const __m128i*>(c + i));
    const __m128i b1 =
        _mm_loadl_epi64(reinterpret_cast<const __m128i*>(c + i + 8U));
    const __m256 f0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(b0));
    const __m256 f1 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(b1));
    acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(q + i), f0, acc0);
    acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(q + i + 8U), f1, acc1);
  }
  for (; i + 8U <= count; i += 8U) {
    const __m128i b0 =
        _mm_loadl_epi64(reinterpret_cast<const __m128i*>(c + i));
    const __m256 f0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(b0));
    acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(q + i), f0, acc0);
  }
  float total = horizontalSum256(_mm256_add_ps(acc0, acc1));
  for (; i < count; ++i) total += q[i] * static_cast<float>(c[i]);
  return total;
}
#endif

std::uint16_t float32ToFloat16Bits(float value) noexcept {
  const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
  const std::uint32_t sign = (bits >> 16U) & 0x8000U;
  const std::uint32_t exponent = (bits >> 23U) & 0xffU;
  std::uint32_t mantissa = bits & 0x007fffffU;

  if (exponent == 0xffU) {
    // NaN or Inf
    if (mantissa != 0) {
      return static_cast<std::uint16_t>(sign | 0x7e00U | (mantissa >> 13U));
    }
    return static_cast<std::uint16_t>(sign | 0x7c00U);
  }

  const int unbiased = static_cast<int>(exponent) - 127;
  if (unbiased > 15) {
    // Clamp overflow to max finite FP16 (65504.0) for embeddings rather than Inf.
    return static_cast<std::uint16_t>(sign | 0x7bffU);
  }
  if (unbiased < -24) {
    return static_cast<std::uint16_t>(sign);
  }
  if (unbiased < -14) {
    // Subnormal binary16
    const std::uint32_t fullMantissa = mantissa | 0x00800000U;
    const int shift = -14 - unbiased;
    const std::uint32_t halfMantissa = fullMantissa >> (shift + 13);
    const std::uint32_t remainder = fullMantissa & ((1U << (shift + 13)) - 1U);
    const std::uint32_t halfway = 1U << (shift + 12);
    const std::uint32_t rounded =
        halfMantissa +
        ((remainder > halfway || (remainder == halfway && (halfMantissa & 1U) != 0U))
             ? 1U
             : 0U);
    return static_cast<std::uint16_t>(sign | rounded);
  }

  const std::uint32_t halfExp = static_cast<std::uint32_t>(unbiased + 15);
  const std::uint32_t roundBits = mantissa & 0x1fffU;
  std::uint32_t halfMantissa = mantissa >> 13U;
  if (roundBits > 0x1000U || (roundBits == 0x1000U && (halfMantissa & 1U) != 0U)) {
    ++halfMantissa;
    if (halfMantissa == 0x0400U) {
      halfMantissa = 0;
      if (halfExp + 1U >= 31U) {
        return static_cast<std::uint16_t>(sign | 0x7bffU);
      }
      return static_cast<std::uint16_t>(sign | ((halfExp + 1U) << 10U));
    }
  }
  return static_cast<std::uint16_t>(sign | (halfExp << 10U) | halfMantissa);
}

float float16BitsToFloat32(std::uint16_t bits) noexcept {
  const std::uint32_t sign = static_cast<std::uint32_t>(bits & 0x8000U) << 16U;
  const std::uint32_t exponent = (bits >> 10U) & 0x1fU;
  const std::uint32_t mantissa = bits & 0x03ffU;

  if (exponent == 0U) {
    if (mantissa == 0U) {
      return std::bit_cast<float>(sign);
    }
    // Subnormal
    float scaled = static_cast<float>(mantissa) * (1.0F / 16777216.0F);
    return sign != 0U ? -scaled : scaled;
  }
  if (exponent == 31U) {
    const std::uint32_t outBits = sign | 0x7f800000U | (mantissa << 13U);
    return std::bit_cast<float>(outBits);
  }
  const std::uint32_t outExp = (exponent + 112U) << 23U;
  const std::uint32_t outMantissa = mantissa << 13U;
  return std::bit_cast<float>(sign | outExp | outMantissa);
}

const std::array<float, 65536>& fp16LookupTable() noexcept {
  static const std::array<float, 65536> table = [] {
    std::array<float, 65536> values{};
    for (std::uint32_t i = 0; i < 65536U; ++i) {
      values[i] = float16BitsToFloat32(static_cast<std::uint16_t>(i));
    }
    return values;
  }();
  return table;
}

void requireFiniteNonEmpty(std::span<const float> values, const char* role) {
  if (values.empty()) {
    throw std::invalid_argument(std::string(role) + " must not be empty");
  }
  for (const float value : values) {
    if (!std::isfinite(value)) {
      throw std::invalid_argument(std::string(role) + " must contain only finite values");
    }
  }
}

}  // namespace

std::string_view embeddingQuantizationName(EmbeddingQuantization quantization) {
  switch (quantization) {
    case EmbeddingQuantization::fp16:
      return "fp16";
    case EmbeddingQuantization::int8:
      return "int8";
    case EmbeddingQuantization::fp32:
      return "fp32";
  }
  throw std::invalid_argument("unknown embedding quantization");
}

EmbeddingQuantization parseEmbeddingQuantization(std::string_view name) {
  if (name == "fp16") return EmbeddingQuantization::fp16;
  if (name == "int8") return EmbeddingQuantization::int8;
  if (name == "fp32") return EmbeddingQuantization::fp32;
  throw std::invalid_argument("unsupported embedding quantization: " + std::string(name));
}

std::size_t embeddingByteSize(EmbeddingQuantization quantization,
                              std::size_t dimension) {
  if (dimension == 0) {
    throw std::invalid_argument("embedding dimension must be positive");
  }
  switch (quantization) {
    case EmbeddingQuantization::int8:
      return dimension;
    case EmbeddingQuantization::fp16:
      return dimension * sizeof(std::uint16_t);
    case EmbeddingQuantization::fp32:
      return dimension * sizeof(float);
  }
  throw std::invalid_argument("unknown embedding quantization");
}

float l2Normalize(std::span<float> values) {
  requireFiniteNonEmpty(values, "embedding vector");
  double sumSquares = 0.0;
  for (const float value : values) {
    sumSquares += static_cast<double>(value) * static_cast<double>(value);
  }
  if (!std::isfinite(sumSquares) || sumSquares <= 0.0) {
    throw std::invalid_argument("embedding vector must have positive L2 norm");
  }
  const float norm = static_cast<float>(std::sqrt(sumSquares));
  if (!std::isfinite(norm) || norm <= 0.0F) {
    throw std::invalid_argument("embedding vector L2 norm is invalid");
  }
  const float invNorm = 1.0F / norm;
  for (float& value : values) {
    value *= invNorm;
  }
  return norm;
}

EncodedEmbedding encodeEmbedding(std::span<const float> values,
                                 EmbeddingQuantization quantization) {
  requireFiniteNonEmpty(values, "embedding vector");
  std::vector<float> normalized(values.begin(), values.end());
  const float originalNorm = l2Normalize(normalized);

  EncodedEmbedding encoded;
  encoded.quantization = quantization;
  encoded.dimension = normalized.size();
  encoded.l2Norm = originalNorm;
  switch (quantization) {
    case EmbeddingQuantization::fp16:
      encoded.bytes = encodeEmbeddingFp16(normalized);
      encoded.scale = 1.0F;
      break;
    case EmbeddingQuantization::int8: {
      auto quantized = encodeEmbeddingInt8(normalized);
      encoded.bytes = std::move(quantized.bytes);
      encoded.scale = quantized.scale;
      break;
    }
    case EmbeddingQuantization::fp32:
      encoded.bytes = encodeEmbeddingFp32(normalized);
      encoded.scale = 1.0F;
      break;
  }
  return encoded;
}

std::vector<std::uint8_t> encodeEmbeddingFp16(std::span<const float> values) {
  requireFiniteNonEmpty(values, "FP16 embedding vector");
  std::vector<std::uint8_t> bytes(values.size() * sizeof(std::uint16_t));
  for (std::size_t i = 0; i < values.size(); ++i) {
    const std::uint16_t half = float32ToFloat16Bits(values[i]);
    bytes[i * 2] = static_cast<std::uint8_t>(half & 0xffU);
    bytes[i * 2 + 1] = static_cast<std::uint8_t>((half >> 8U) & 0xffU);
  }
  return bytes;
}

std::vector<float> decodeEmbeddingFp16(std::span<const std::uint8_t> bytes) {
  if (bytes.empty() || (bytes.size() % sizeof(std::uint16_t)) != 0) {
    throw std::invalid_argument("FP16 embedding blob size is invalid");
  }
  const auto& lut = fp16LookupTable();
  const std::size_t dimension = bytes.size() / sizeof(std::uint16_t);
  std::vector<float> values(dimension);
  for (std::size_t i = 0; i < dimension; ++i) {
    const std::uint16_t bits = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[i * 2]) |
        (static_cast<std::uint16_t>(bytes[i * 2 + 1]) << 8U));
    values[i] = lut[bits];
  }
  return values;
}

QuantizedInt8Embedding encodeEmbeddingInt8(std::span<const float> values) {
  requireFiniteNonEmpty(values, "INT8 embedding vector");
  float maxAbs = 0.0F;
  for (const float value : values) {
    maxAbs = std::max(maxAbs, std::abs(value));
  }
  const float scale = maxAbs > 0.0F ? (maxAbs / 127.0F) : 1.0F;
  const float invScale = 1.0F / scale;
  QuantizedInt8Embedding result;
  result.scale = scale;
  result.bytes.resize(values.size());
  for (std::size_t i = 0; i < values.size(); ++i) {
    const long rounded = std::lround(values[i] * invScale);
    const auto clamped = static_cast<std::int8_t>(std::clamp(rounded, -127L, 127L));
    result.bytes[i] = static_cast<std::uint8_t>(clamped);
  }
  return result;
}

std::vector<float> decodeEmbeddingInt8(std::span<const std::uint8_t> bytes,
                                       float scale) {
  if (bytes.empty() || !std::isfinite(scale) || scale <= 0.0F) {
    throw std::invalid_argument("INT8 embedding blob or scale is invalid");
  }
  std::vector<float> values(bytes.size());
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    values[i] = static_cast<float>(static_cast<std::int8_t>(bytes[i])) * scale;
  }
  return values;
}

std::vector<std::uint8_t> encodeEmbeddingFp32(std::span<const float> values) {
  requireFiniteNonEmpty(values, "FP32 embedding vector");
  std::vector<std::uint8_t> bytes(values.size() * sizeof(float));
  for (std::size_t i = 0; i < values.size(); ++i) {
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(values[i]);
    bytes[i * 4] = static_cast<std::uint8_t>(bits & 0xffU);
    bytes[i * 4 + 1] = static_cast<std::uint8_t>((bits >> 8U) & 0xffU);
    bytes[i * 4 + 2] = static_cast<std::uint8_t>((bits >> 16U) & 0xffU);
    bytes[i * 4 + 3] = static_cast<std::uint8_t>((bits >> 24U) & 0xffU);
  }
  return bytes;
}

std::vector<float> decodeEmbeddingFp32(std::span<const std::uint8_t> bytes) {
  if (bytes.empty() || (bytes.size() % sizeof(float)) != 0) {
    throw std::invalid_argument("FP32 embedding blob size is invalid");
  }
  const std::size_t dimension = bytes.size() / sizeof(float);
  std::vector<float> values(dimension);
  for (std::size_t i = 0; i < dimension; ++i) {
    const std::uint32_t bits =
        static_cast<std::uint32_t>(bytes[i * 4]) |
        (static_cast<std::uint32_t>(bytes[i * 4 + 1]) << 8U) |
        (static_cast<std::uint32_t>(bytes[i * 4 + 2]) << 16U) |
        (static_cast<std::uint32_t>(bytes[i * 4 + 3]) << 24U);
    values[i] = std::bit_cast<float>(bits);
  }
  return values;
}

std::vector<float> decodeEmbedding(EmbeddingQuantization quantization,
                                   std::span<const std::uint8_t> bytes,
                                   float scale) {
  switch (quantization) {
    case EmbeddingQuantization::fp16:
      return decodeEmbeddingFp16(bytes);
    case EmbeddingQuantization::int8:
      return decodeEmbeddingInt8(bytes, scale);
    case EmbeddingQuantization::fp32:
      return decodeEmbeddingFp32(bytes);
  }
  throw std::invalid_argument("unknown embedding quantization");
}

float dotProductFp32(std::span<const float> query,
                     std::span<const float> target) noexcept {
  const std::size_t n = std::min(query.size(), target.size());
#if TAGGER_X86_RUNTIME_SIMD
  if (n >= 16U && cpuSupportsAvx2F16cFma()) {
    return dotProductFp32Avx2(query.data(), target.data(), n);
  }
#endif
  const float* q = query.data();
  const float* t = target.data();
  float acc0 = 0.0F;
  float acc1 = 0.0F;
  float acc2 = 0.0F;
  float acc3 = 0.0F;
  std::size_t i = 0;
  for (; i + 4 <= n; i += 4) {
    acc0 += q[i] * t[i];
    acc1 += q[i + 1] * t[i + 1];
    acc2 += q[i + 2] * t[i + 2];
    acc3 += q[i + 3] * t[i + 3];
  }
  float sum = (acc0 + acc1) + (acc2 + acc3);
  for (; i < n; ++i) {
    sum += q[i] * t[i];
  }
  return sum;
}

float dotProductFp16(std::span<const float> query,
                     std::span<const std::uint8_t> fp16Bytes) noexcept {
  const std::size_t n = std::min(query.size(), fp16Bytes.size() / sizeof(std::uint16_t));
#if TAGGER_X86_RUNTIME_SIMD
  if (n >= 16U && cpuSupportsAvx2F16cFma()) {
    return dotProductFp16Avx2(query.data(), fp16Bytes.data(), n);
  }
#endif
  const float* q = query.data();
  const std::uint8_t* raw = fp16Bytes.data();
  const float* lut = fp16LookupTable().data();

  float acc0 = 0.0F;
  float acc1 = 0.0F;
  float acc2 = 0.0F;
  float acc3 = 0.0F;
  std::size_t i = 0;
  for (; i + 4 <= n; i += 4) {
    std::uint16_t h0 = 0, h1 = 0, h2 = 0, h3 = 0;
    std::memcpy(&h0, raw + (i + 0) * 2, sizeof(h0));
    std::memcpy(&h1, raw + (i + 1) * 2, sizeof(h1));
    std::memcpy(&h2, raw + (i + 2) * 2, sizeof(h2));
    std::memcpy(&h3, raw + (i + 3) * 2, sizeof(h3));
    acc0 += q[i + 0] * lut[h0];
    acc1 += q[i + 1] * lut[h1];
    acc2 += q[i + 2] * lut[h2];
    acc3 += q[i + 3] * lut[h3];
  }
  float sum = (acc0 + acc1) + (acc2 + acc3);
  for (; i < n; ++i) {
    std::uint16_t h = 0;
    std::memcpy(&h, raw + i * 2, sizeof(h));
    sum += q[i] * lut[h];
  }
  return sum;
}

float dotProductInt8(std::span<const float> query,
                     std::span<const std::uint8_t> int8Bytes,
                     float scale) noexcept {
  const std::size_t n = std::min(query.size(), int8Bytes.size());
  const float* q = query.data();
  const auto* t = reinterpret_cast<const std::int8_t*>(int8Bytes.data());
#if TAGGER_X86_RUNTIME_SIMD
  if (n >= 16U && cpuSupportsAvx2F16cFma()) {
    return dotProductInt8Avx2(q, t, n) * scale;
  }
#endif
  float acc0 = 0.0F;
  float acc1 = 0.0F;
  float acc2 = 0.0F;
  float acc3 = 0.0F;
  std::size_t i = 0;
  for (; i + 4 <= n; i += 4) {
    acc0 += q[i + 0] * static_cast<float>(t[i + 0]);
    acc1 += q[i + 1] * static_cast<float>(t[i + 1]);
    acc2 += q[i + 2] * static_cast<float>(t[i + 2]);
    acc3 += q[i + 3] * static_cast<float>(t[i + 3]);
  }
  float sum = (acc0 + acc1) + (acc2 + acc3);
  for (; i < n; ++i) {
    sum += q[i] * static_cast<float>(t[i]);
  }
  return sum * scale;
}

float dotProductEncoded(std::span<const float> query,
                        EmbeddingQuantization quantization,
                        std::span<const std::uint8_t> bytes,
                        float scale) noexcept {
  switch (quantization) {
    case EmbeddingQuantization::fp16:
      return dotProductFp16(query, bytes);
    case EmbeddingQuantization::int8:
      return dotProductInt8(query, bytes, scale);
    case EmbeddingQuantization::fp32: {
      const std::size_t n = std::min(query.size(), bytes.size() / sizeof(float));
      if constexpr (std::endian::native == std::endian::little) {
        if (reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(float) == 0) {
          return dotProductFp32(
              query.first(n),
              std::span<const float>(reinterpret_cast<const float*>(bytes.data()), n));
        }
      }
      const float* q = query.data();
      const std::uint8_t* raw = bytes.data();
      float sum = 0.0F;
      for (std::size_t i = 0; i < n; ++i) {
        float value = 0.0F;
        std::memcpy(&value, raw + i * sizeof(float), sizeof(float));
        sum += q[i] * value;
      }
      return sum;
    }
  }
  return 0.0F;
}

EmbeddingVector combineQueryVectors(
    std::span<const EmbeddingVector> positives,
    std::span<const EmbeddingVector> negatives,
    float negativeWeight) {
  if (positives.empty()) {
    throw std::invalid_argument("at least one positive query vector is required");
  }
  if (!std::isfinite(negativeWeight) || negativeWeight < 0.0F) {
    throw std::invalid_argument("negative query vector weight must be non-negative");
  }
  const std::size_t dimension = positives.front().size();
  if (dimension == 0) {
    throw std::invalid_argument("query vector must not be empty");
  }

  EmbeddingVector combined(dimension, 0.0F);
  const float posWeight = 1.0F / static_cast<float>(positives.size());
  for (const auto& vector : positives) {
    if (vector.size() != dimension) {
      throw std::invalid_argument("positive query vector dimensions do not match");
    }
    requireFiniteNonEmpty(vector, "positive query vector");
    for (std::size_t i = 0; i < dimension; ++i) {
      combined[i] += vector[i] * posWeight;
    }
  }
  if (!negatives.empty() && negativeWeight > 0.0F) {
    const float negScale = negativeWeight / static_cast<float>(negatives.size());
    for (const auto& vector : negatives) {
      if (vector.size() != dimension) {
        throw std::invalid_argument("negative query vector dimensions do not match");
      }
      requireFiniteNonEmpty(vector, "negative query vector");
      for (std::size_t i = 0; i < dimension; ++i) {
        combined[i] -= vector[i] * negScale;
      }
    }
  }
  (void)l2Normalize(combined);
  return combined;
}

}  // namespace tagger::inference
