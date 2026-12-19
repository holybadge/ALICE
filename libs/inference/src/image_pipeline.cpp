#include "tagger/inference/image_pipeline.hpp"

#include "tagger/inference/opencv_image_preprocessor.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <iterator>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace tagger::inference {
namespace {

double milliseconds(std::chrono::steady_clock::duration duration) {
  return std::chrono::duration<double, std::milli>(duration).count();
}

OwnedTensorInput preprocess(const DecodedImage& decoded, const InputTensorSpec& spec,
                            ImagePreprocessMode mode) {
  switch (mode) {
    case ImagePreprocessMode::legacyExact:
      return preprocessEvaLegacyWhiteSquare(decoded, spec);
    case ImagePreprocessMode::boundedExperimental:
      return preprocessEvaWhiteSquare(decoded, spec);
  }
  throw std::invalid_argument("unsupported image preprocessing mode");
}

OwnedTensorInput preprocessForManifest(const DecodedImage& decoded,
                                       const ModelManifest& manifest) {
  if (manifest.preprocessVersion == kLegacyExactPreprocessVersion) {
    return preprocessEvaLegacyWhiteSquare(decoded, manifest.input);
  }
  if (manifest.preprocessVersion == 2) {
    EmbeddingImagePreprocess spec;
    spec.colorOrder = manifest.channelOrder == "bgr"
                          ? EmbeddingColorOrder::bgr
                          : EmbeddingColorOrder::rgb;
    if (manifest.fit == "stretch") {
      spec.resizeMode = manifest.resize == "bilinear"
                            ? EmbeddingResizeMode::stretchBilinear
                            : EmbeddingResizeMode::stretchBicubic;
    } else if (manifest.fit == "centerCrop") {
      spec.resizeMode = EmbeddingResizeMode::centerCrop;
    } else {
      spec.resizeMode = EmbeddingResizeMode::letterbox;
    }
    spec.rescale = manifest.rescale;
    spec.mean = manifest.mean.value_or(std::array<float, 3>{0.5F, 0.5F, 0.5F});
    spec.std = manifest.std.value_or(std::array<float, 3>{0.5F, 0.5F, 0.5F});
    return preprocessEmbeddingImage(decoded, manifest.input, spec);
  }
  throw std::invalid_argument("unsupported manifest preprocessVersion");
}

template <typename Fn>
PreparedImageBatch runParallelPreprocess(std::span<const std::filesystem::path> paths,
                                         const InputTensorSpec& inputSpec,
                                         int threadCount,
                                         Fn&& processOne) {
  if (paths.empty()) throw std::invalid_argument("image path batch must not be empty");
  if (threadCount < 0) throw std::invalid_argument("preprocessing thread count must not be negative");
  static_cast<void>(tensorElementCount(inputSpec));

  PreparedImageBatch result;
  result.paths.assign(paths.begin(), paths.end());
  std::vector<std::optional<OwnedTensorInput>> slots(paths.size());

  const unsigned int hardwareThreads = std::max(1U, std::thread::hardware_concurrency());
  const unsigned int automaticThreads = std::min(8U, hardwareThreads);
  const std::size_t workers = std::min(
      paths.size(), static_cast<std::size_t>(threadCount == 0 ? automaticThreads : threadCount));
  const auto start = std::chrono::steady_clock::now();
  if (workers == 1) {
    for (std::size_t index = 0; index < paths.size(); ++index) {
      slots[index] = processOne(paths[index]);
    }
  } else {
    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    std::exception_ptr error;
    std::mutex errorMutex;
    std::vector<std::thread> threads;
    threads.reserve(workers);
    for (std::size_t worker = 0; worker < workers; ++worker) {
      threads.emplace_back([&] {
        while (!failed.load(std::memory_order_relaxed)) {
          const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
          if (index >= paths.size()) break;
          try {
            slots[index] = processOne(paths[index]);
          } catch (...) {
            std::lock_guard<std::mutex> lock(errorMutex);
            if (!error) error = std::current_exception();
            failed.store(true, std::memory_order_relaxed);
          }
        }
      });
    }
    for (auto& thread : threads) thread.join();
    if (error) std::rethrow_exception(error);
  }
  result.preprocessingMilliseconds = milliseconds(std::chrono::steady_clock::now() - start);
  result.tensors.reserve(slots.size());
  for (auto& slot : slots) {
    if (!slot) throw std::runtime_error("preprocessing did not produce every requested tensor");
    result.tensors.push_back(std::move(*slot));
  }
  return result;
}

}  // namespace

PreparedImageBatch prepareOpenCvImages(std::span<const std::filesystem::path> paths,
                                       const ImageDecoder& decoder,
                                       const InputTensorSpec& inputSpec,
                                       ImagePreprocessMode mode,
                                       int threadCount) {
  return runParallelPreprocess(paths, inputSpec, threadCount, [&](const std::filesystem::path& p) {
    return preprocess(decoder.decodeFirstFrame(p), inputSpec, mode);
  });
}

PreparedImageBatch prepareOpenCvImagesForManifest(std::span<const std::filesystem::path> paths,
                                                  const ImageDecoder& decoder,
                                                  const ModelManifest& manifest,
                                                  int threadCount) {
  return runParallelPreprocess(
      paths, manifest.input, threadCount, [&](const std::filesystem::path& p) {
        return preprocessForManifest(decoder.decodeFirstFrame(p), manifest);
      });
}

InferenceRunResult runPreparedInference(InferenceEngine& engine,
                                        const PreparedImageBatch& prepared,
                                        const InferenceRunOptions& options) {
  if (prepared.tensors.empty() || prepared.paths.size() != prepared.tensors.size()) {
    throw std::invalid_argument("prepared image batch is empty or inconsistent");
  }
  if (options.warmupRuns < 0 || options.measuredRuns < 1) {
    throw std::invalid_argument("inference warmup must be non-negative and measured runs positive");
  }
  const std::size_t requestedBatch =
      options.maximumBatchSize == 0 ? engine.modelInfo().maximumBatchSize : options.maximumBatchSize;
  if (requestedBatch == 0 || requestedBatch > engine.modelInfo().maximumBatchSize) {
    throw std::invalid_argument("requested batch size exceeds engine maximum batch size");
  }
  for (const OwnedTensorInput& tensor : prepared.tensors) {
    validateTensorInput(tensor.view(), engine.modelInfo().input);
  }

  const auto run = [&] {
    BatchConfidences result;
    result.reserve(prepared.tensors.size());
    std::vector<TensorInput> views;
    views.reserve(requestedBatch);
    for (std::size_t begin = 0; begin < prepared.tensors.size(); begin += requestedBatch) {
      const std::size_t end = std::min(prepared.tensors.size(), begin + requestedBatch);
      views.clear();
      for (std::size_t index = begin; index < end; ++index) {
        views.push_back(prepared.tensors[index].view());
      }
      BatchConfidences chunk = engine.predict(views);
      result.insert(result.end(), std::make_move_iterator(chunk.begin()),
                    std::make_move_iterator(chunk.end()));
    }
    return result;
  };

  for (int index = 0; index < options.warmupRuns; ++index) static_cast<void>(run());
  const auto start = std::chrono::steady_clock::now();
  BatchConfidences confidences;
  for (int index = 0; index < options.measuredRuns; ++index) confidences = run();
  const double elapsed = milliseconds(std::chrono::steady_clock::now() - start);
  return {std::move(confidences), elapsed / options.measuredRuns};
}

}  // namespace tagger::inference
