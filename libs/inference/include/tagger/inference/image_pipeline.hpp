#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <vector>

#include "tagger/inference/image_decoder.hpp"
#include "tagger/inference/inference_engine.hpp"
#include "tagger/inference/inference_runtime.hpp"

namespace tagger::inference {

inline constexpr int kLegacyExactPreprocessVersion = 1;
inline constexpr int kBoundedExperimentalPreprocessVersion = 2;

enum class ImagePreprocessMode {
  legacyExact,
  boundedExperimental,
};

[[nodiscard]] constexpr int preprocessVersion(ImagePreprocessMode mode) noexcept {
  return mode == ImagePreprocessMode::legacyExact
             ? kLegacyExactPreprocessVersion
             : kBoundedExperimentalPreprocessVersion;
}

struct PreparedImageBatch {
  std::vector<std::filesystem::path> paths;
  std::vector<OwnedTensorInput> tensors;
  double preprocessingMilliseconds = 0.0;
};

struct InferenceRunOptions {
  std::size_t maximumBatchSize = 0;
  int warmupRuns = 0;
  int measuredRuns = 1;
};

struct InferenceRunResult {
  BatchConfidences confidences;
  double inferenceMillisecondsPerRun = 0.0;
};

[[nodiscard]] PreparedImageBatch prepareOpenCvImages(
    std::span<const std::filesystem::path> paths,
    const ImageDecoder& decoder,
    const InputTensorSpec& inputSpec,
    ImagePreprocessMode mode = ImagePreprocessMode::legacyExact,
    int threadCount = 0);

// Manifest-driven image preprocessing: preserves exact legacy WD v3 behavior
// for preprocessVersion == 1, and applies NCHW/NHWC + RGB/BGR + rescale/mean/std
// normalization for preprocessVersion == 2 (e.g., PixAI Tagger v0.9).
[[nodiscard]] PreparedImageBatch prepareOpenCvImagesForManifest(
    std::span<const std::filesystem::path> paths,
    const ImageDecoder& decoder,
    const ModelManifest& manifest,
    int threadCount = 0);

[[nodiscard]] InferenceRunResult runPreparedInference(
    InferenceEngine& engine,
    const PreparedImageBatch& prepared,
    const InferenceRunOptions& options = {});

}  // namespace tagger::inference
