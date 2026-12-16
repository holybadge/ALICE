#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

namespace tagger::inference {

struct TensorRtPlatformIdentity {
  std::string tensorRtVersion;
  int cudaRuntimeVersion = 0;
  int cudaDriverVersion = 0;
  std::string gpuUuid;
  int computeCapabilityMajor = 0;
  int computeCapabilityMinor = 0;

  friend bool operator==(const TensorRtPlatformIdentity&,
                         const TensorRtPlatformIdentity&) = default;
};

struct TensorRtBuildIdentity {
  std::string modelId;
  std::string semanticModelSha256;
  std::string sourceArtifactSha256;
  std::string vocabularySha256;
  int preprocessVersion = 0;
  TensorRtPlatformIdentity platform;
  std::size_t minimumBatchSize = 1;
  std::size_t optimalBatchSize = 1;
  std::size_t maximumBatchSize = 1;
  std::string inputFormat = "linear-fp32";
  std::string outputFormat = "linear-fp32";
  int builderOptimizationLevel = 5;
  int maximumAuxStreams = -1;

  friend bool operator==(const TensorRtBuildIdentity&,
                         const TensorRtBuildIdentity&) = default;
};

struct TensorRtCacheArtifact {
  std::filesystem::path directory;
  std::filesystem::path planPath;
  std::filesystem::path manifestPath;
  std::string cacheKey;
  std::string planSha256;
  std::uintmax_t planBytes = 0;
};

void validateTensorRtBuildIdentity(const TensorRtBuildIdentity& identity);
[[nodiscard]] std::string tensorRtCacheKey(const TensorRtBuildIdentity& identity);
[[nodiscard]] std::string sha256File(const std::filesystem::path& path);

// Copies a completed plan into a same-filesystem staging directory, writes and
// verifies its immutable manifest, then publishes the directory with rename().
// An already-published matching artifact is reused; mismatches are rejected.
[[nodiscard]] TensorRtCacheArtifact publishTensorRtPlan(
    const std::filesystem::path& cacheRoot,
    const std::filesystem::path& completedPlan,
    const TensorRtBuildIdentity& identity);

// Validates identity, manifest, size, and plan SHA-256 before returning a path
// that may be passed to TensorRtEngine.
[[nodiscard]] TensorRtCacheArtifact loadTensorRtPlan(
    const std::filesystem::path& cacheRoot,
    const TensorRtBuildIdentity& identity);

}  // namespace tagger::inference
