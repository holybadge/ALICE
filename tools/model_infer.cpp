#include "tagger/inference/image_decoder.hpp"
#include "tagger/inference/image_pipeline.hpp"
#include "tagger/inference/inference_result.hpp"
#include "tagger/inference/model_registry.hpp"
#include "tagger/inference/onnx_engine.hpp"
#include "tagger/inference/prediction_postprocessor.hpp"
#ifdef TAGGER_MODEL_INFER_TENSORRT
#include "tagger/inference/tensorrt_engine.hpp"
#endif

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace tagger::inference;
namespace fs = std::filesystem;

struct Options {
  std::optional<fs::path> modelRoot;
  std::string modelId;
  std::optional<std::string> revision;
  std::vector<InferenceBackend> backends;
  std::vector<fs::path> images;
  std::size_t batchSize = 1;
  int preprocessThreads = 0;
  int intraOpThreads = 0;
  bool cudaPreferNhwc = false;
  bool cudaTunableOp = false;
  std::optional<fs::path> tensorRtCache;
  std::size_t tensorRtOptimalBatch = 4;
  std::size_t tensorRtMaximumBatch = 8;
  int deviceIndex = 0;
};

InferenceBackend parseBackend(std::string_view value) {
  if (value == "tensorRt") return InferenceBackend::tensorRt;
  if (value == "windowsMl") return InferenceBackend::windowsMl;
  if (value == "onnxCuda") return InferenceBackend::onnxCuda;
  if (value == "onnxCpu") return InferenceBackend::onnxCpu;
  throw std::invalid_argument(
      "backend must be tensorRt, windowsMl, onnxCuda, or onnxCpu");
}

std::string parseRevision(std::string value) {
  constexpr std::string_view prefix = "sha256:";
  if (value.starts_with(prefix)) value.erase(0, prefix.size());
  if (value.size() != 64 ||
      !std::ranges::all_of(value, [](char character) {
        return (character >= '0' && character <= '9') ||
               (character >= 'a' && character <= 'f');
      })) {
    throw std::invalid_argument(
        "revision must be 64 lowercase SHA-256 hex, optionally prefixed by sha256:");
  }
  return value;
}

Options parseOptions(int argc, char** argv) {
  Options options;
  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    const auto value = [&](std::string_view option) -> std::string {
      if (++index >= argc) {
        throw std::invalid_argument("missing value for " + std::string(option));
      }
      return argv[index];
    };
    if (argument == "--model-root") {
      options.modelRoot = fs::path(value(argument));
    } else if (argument == "--model-id") {
      options.modelId = value(argument);
    } else if (argument == "--revision") {
      options.revision = parseRevision(value(argument));
    } else if (argument == "--backend") {
      options.backends.push_back(parseBackend(value(argument)));
    } else if (argument == "--batch-size") {
      options.batchSize = std::stoull(value(argument));
    } else if (argument == "--preprocess-threads") {
      options.preprocessThreads = std::stoi(value(argument));
    } else if (argument == "--intra-op-threads") {
      options.intraOpThreads = std::stoi(value(argument));
    } else if (argument == "--cuda-prefer-nhwc") {
      options.cudaPreferNhwc = true;
    } else if (argument == "--cuda-tunable-op") {
      options.cudaTunableOp = true;
    } else if (argument == "--tensorrt-cache") {
      options.tensorRtCache = fs::path(value(argument));
    } else if (argument == "--tensorrt-opt-batch") {
      options.tensorRtOptimalBatch = std::stoull(value(argument));
    } else if (argument == "--tensorrt-max-batch") {
      options.tensorRtMaximumBatch = std::stoull(value(argument));
    } else if (argument == "--device") {
      options.deviceIndex = std::stoi(value(argument));
    } else if (argument == "--help" || argument == "-h") {
      std::cout
          << "usage: tagger_model_infer --model-id ID [OPTIONS] IMAGE...\n"
             "  --model-root ABSOLUTE_PATH\n"
             "  --revision [sha256:]HEX\n"
             "  --backend tensorRt|windowsMl|onnxCuda|onnxCpu (repeat for fallback order)\n"
             "  --batch-size N --preprocess-threads N --intra-op-threads N\n"
             "  --cuda-prefer-nhwc --cuda-tunable-op --device N\n"
             "  --tensorrt-cache PATH --tensorrt-opt-batch N --tensorrt-max-batch N\n";
      std::exit(0);
    } else if (!argument.empty() && argument.front() == '-') {
      throw std::invalid_argument("unknown option: " + argument);
    } else {
      options.images.emplace_back(argument);
    }
  }
  if (options.modelId.empty() || options.images.empty()) {
    throw std::invalid_argument("--model-id and at least one image are required");
  }
  if (options.backends.empty()) options.backends.push_back(InferenceBackend::onnxCpu);
  std::vector<InferenceBackend> unique;
  for (const InferenceBackend backend : options.backends) {
    if (std::ranges::find(unique, backend) != unique.end()) {
      throw std::invalid_argument("backend preference contains a duplicate");
    }
    unique.push_back(backend);
  }
  if (options.batchSize == 0 || options.preprocessThreads < 0 ||
      options.intraOpThreads < 0 || options.deviceIndex < 0 ||
      options.tensorRtOptimalBatch == 0 || options.tensorRtMaximumBatch == 0 ||
      options.tensorRtOptimalBatch > options.tensorRtMaximumBatch) {
    throw std::invalid_argument("thread, device, and batch configuration is invalid");
  }
  if (std::ranges::find(options.backends, InferenceBackend::tensorRt) !=
          options.backends.end() &&
      !options.tensorRtCache) {
    throw std::invalid_argument(
        "--tensorrt-cache is required when tensorRt is requested");
  }
  return options;
}

PredictionSelectionPolicy selectionPolicy(const ModelManifest& manifest) {
  return {{manifest.general.threshold, manifest.general.candidateLimit,
           manifest.general.displayLimit},
          {manifest.character.threshold, manifest.character.candidateLimit,
           manifest.character.displayLimit}};
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const Options options = parseOptions(argc, argv);
    const fs::path modelRoot = currentPlatformModelRoot(options.modelRoot);
    const ModelRegistry models = ModelRegistry::load(modelRoot, options.backends);
    const ManifestModelPackage& installed = options.revision
        ? models.require(options.modelId, *options.revision)
        : models.requireUnique(options.modelId);
    InferenceModelPackage modelPackage = installed.modelPackage;
    const ModelManifest manifest = installed.manifest;

    EngineRegistry engines;
    for (const InferenceBackend backend : options.backends) {
      if (backend == InferenceBackend::onnxCpu ||
          backend == InferenceBackend::onnxCuda ||
          backend == InferenceBackend::windowsMl) {
        OnnxEngineOptions engineOptions;
        engineOptions.modelId = modelPackage.identity.modelId;
        engineOptions.revision = modelPackage.identity.sourceArtifactSha256;
        engineOptions.maximumBatchSize = options.batchSize;
        if (backend == InferenceBackend::onnxCuda) {
          engineOptions.provider = OnnxExecutionProvider::cuda;
        } else if (backend == InferenceBackend::windowsMl) {
          engineOptions.provider = OnnxExecutionProvider::windowsMl;
          if (options.tensorRtCache) {
            engineOptions.windowsMlCacheDir = *options.tensorRtCache;
          }
        } else {
          engineOptions.provider = OnnxExecutionProvider::cpu;
        }
        engineOptions.intraOpThreads = options.intraOpThreads;
        engineOptions.cudaPreferNhwc = options.cudaPreferNhwc;
        engineOptions.cudaTunableOp = options.cudaTunableOp;
        registerOnnxEngineFactory(
            engines, modelPackage.config.sourceArtifactPath,
            std::move(engineOptions));
      } else {
#ifdef TAGGER_MODEL_INFER_TENSORRT
        const TensorRtBuildIdentity identity = currentTensorRtBuildIdentity(
            modelPackage.identity, 1, options.tensorRtOptimalBatch,
            options.tensorRtMaximumBatch, "linear-fp32", "linear-fp32", 5,
            -1, options.deviceIndex);
        registerCachedTensorRtEngineFactory(
            engines, *options.tensorRtCache, identity, options.deviceIndex);
#else
        throw std::runtime_error(
            "this build does not include standalone TensorRT support");
#endif
      }
    }

    InferenceRuntime runtime =
        createInferenceRuntime(std::move(modelPackage), engines);
    const PreparedImageBatch prepared = prepareOpenCvImages(
        options.images, opencvImageDecoder(), runtime.engine().modelInfo().input,
        ImagePreprocessMode::legacyExact, options.preprocessThreads);
    const InferenceRunResult result = runPreparedInference(
        runtime.engine(), prepared, {options.batchSize, 0, 1});
    const PredictionPostprocessor postprocessor(selectionPolicy(manifest));
    for (std::size_t index = 0; index < result.confidences.size(); ++index) {
      const SelectedPredictions selected = postprocessor.select(
          result.confidences[index], runtime.modelPackage.vocabulary);
      std::cout << serializeLocalInferenceResultJson(
                       prepared.paths[index], manifest,
                       runtime.modelPackage.identity, runtime.backend(),
                       runtime.selectedEngine.unavailableBackends, selected,
                       runtime.modelPackage.vocabulary)
                << '\n';
    }
    std::cerr << "backend=" << inferenceBackendName(runtime.backend())
              << " images=" << result.confidences.size()
              << " preprocessMs=" << prepared.preprocessingMilliseconds
              << " inferenceMs=" << result.inferenceMillisecondsPerRun << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Model inference failed: " << error.what() << '\n';
    return 1;
  }
}
