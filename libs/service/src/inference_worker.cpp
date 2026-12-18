#include "tagger/service/inference_worker.hpp"

#include <json/json.h>

#include <array>
#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/inference/embedding_engine.hpp"
#include "tagger/inference/embedding_model_registry.hpp"
#include "tagger/inference/image_pipeline.hpp"
#include "tagger/inference/onnx_embedding_engine.hpp"
#include "tagger/inference/onnx_engine.hpp"
#include "tagger/inference/opencv_image_preprocessor.hpp"
#include "tagger/inference/prediction_postprocessor.hpp"
#include "tagger/service/catalog_inference_execution.hpp"
#include "tagger/service/desktop_asset.hpp"
#ifdef TAGGER_INFERENCE_WORKER_TENSORRT
#include "tagger/inference/tensorrt_engine.hpp"
#endif
#include "tagger/service/model_catalog_bootstrap.hpp"

namespace tagger::service {
namespace {

std::int64_t nowMilliseconds() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
           std::chrono::system_clock::now().time_since_epoch())
    .count();
}

Json::Value parsePayload(std::string_view json) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["rejectDupKeys"] = true;
  builder["failIfExtra"] = true;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value value;
  std::string errors;
  if (!reader->parse(json.data(), json.data() + json.size(), &value, &errors) ||
      !value.isObject()) {
    throw std::invalid_argument("inference job payload is invalid JSON");
  }
  static const std::set<std::string, std::less<>> allowed = {
    "imageIds",  "modelId", "revision", "requestedBackend", "selectedBackend", "unavailableBackends",
    "batchSize", "timing"};
  for (const auto& name : value.getMemberNames()) {
    if (!allowed.contains(name)) {
      throw std::invalid_argument("inference job payload has an unknown field");
    }
  }
  if (!value["imageIds"].isArray() || value["imageIds"].empty() || !value["modelId"].isString() ||
      !value["revision"].isString()) {
    throw std::invalid_argument("inference job payload is invalid");
  }
  return value;
}

Json::Value parseEmbeddingIndexPayload(std::string_view json) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["rejectDupKeys"] = true;
  builder["failIfExtra"] = true;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value value;
  std::string errors;
  if (!reader->parse(json.data(), json.data() + json.size(), &value, &errors) ||
      !value.isObject()) {
    throw std::invalid_argument("embedding index job payload is invalid JSON");
  }
  if (!value["modelId"].isString() || value["modelId"].asString().empty() ||
      !value["modelRevision"].isString() || value["modelRevision"].asString().empty()) {
    throw std::invalid_argument("embedding index job payload is missing model identity");
  }
  return value;
}

struct OpenedEmbeddingEngine {
  std::unique_ptr<inference::OnnxImageEmbeddingEngine> engine;
  std::string selectedBackend;
};

OpenedEmbeddingEngine createImageEmbeddingEngine(
    const inference::InstalledEmbeddingModelPackage& package,
    const std::filesystem::path& tensorRtCacheRoot,
    std::string_view requestedBackend,
    std::size_t maxBatchSize) {
  std::vector<std::pair<inference::OnnxExecutionProvider, std::string>> candidates;
  if (requestedBackend == "windowsMl") {
    candidates.emplace_back(inference::OnnxExecutionProvider::windowsMl, "windowsMl");
  } else if (requestedBackend == "onnxCuda") {
    candidates.emplace_back(inference::OnnxExecutionProvider::cuda, "onnxCuda");
  } else if (requestedBackend == "onnxCpu") {
    candidates.emplace_back(inference::OnnxExecutionProvider::cpu, "onnxCpu");
  } else {
#if defined(TAGGER_ENABLE_WINDOWS_ML) && defined(_WIN32)
    candidates.emplace_back(inference::OnnxExecutionProvider::windowsMl, "windowsMl");
#endif
    candidates.emplace_back(inference::OnnxExecutionProvider::cuda, "onnxCuda");
    candidates.emplace_back(inference::OnnxExecutionProvider::cpu, "onnxCpu");
  }

  std::string errors;
  for (const auto& [provider, backendName] : candidates) {
    inference::OnnxEmbeddingOptions options;
    options.modelId = package.manifest.modelId;
    options.revision = package.manifest.revision;
    options.provider = provider;
    options.maximumBatchSize = maxBatchSize;
    options.inputName = package.manifest.visionInputName;
    options.outputName = package.manifest.visionOutputName;
    options.normalizeOutput = package.manifest.normalizeOutput;
    options.fallbackImageWidth = package.manifest.preprocess.width;
    options.fallbackImageHeight = package.manifest.preprocess.height;
    if (provider == inference::OnnxExecutionProvider::windowsMl &&
        !tensorRtCacheRoot.empty()) {
      options.windowsMlCacheDir =
          tensorRtCacheRoot.parent_path() / "windows-ml-rtx-v1";
    }
    try {
      auto engine = std::make_unique<inference::OnnxImageEmbeddingEngine>(
          package.visionModelPath, std::move(options));
      return {std::move(engine), backendName};
    } catch (const inference::BackendUnavailableError& error) {
      if (!errors.empty()) errors.append("; ");
      errors.append(backendName).append(": ").append(error.what());
    }
  }
  throw std::runtime_error(
      "No compatible execution provider available for embedding vision encoder: " +
      errors);
}

std::string writeJson(const Json::Value& value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
  return Json::writeString(builder, value);
}

std::string statusName(catalog::JobStatus status) {
  switch (status) {
    case catalog::JobStatus::queued:
      return "queued";
    case catalog::JobStatus::running:
      return "running";
    case catalog::JobStatus::paused:
      return "paused";
    case catalog::JobStatus::succeeded:
      return "succeeded";
    case catalog::JobStatus::failed:
      return "failed";
    case catalog::JobStatus::cancelled:
      return "cancelled";
  }
  throw std::logic_error("invalid job status");
}

inference::PredictionSelectionPolicy selectionPolicy(const inference::ModelManifest& manifest) {
  return {
    {manifest.general.threshold, manifest.general.candidateLimit, manifest.general.displayLimit},
    {manifest.character.threshold, manifest.character.candidateLimit,
     manifest.character.displayLimit}};
}

std::size_t predictionCount(const inference::SelectedPredictions& selected) {
  return selected.generalCandidates.size() + selected.characterCandidates.size() +
         (selected.rating ? 1U : 0U);
}

double elapsedMilliseconds(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
    .count();
}

inference::InferenceRuntime createRuntime(const inference::ManifestModelPackage& installed,
                                          const std::filesystem::path& tensorRtCacheRoot,
                                          std::string_view requestedBackend = {}) {
  auto modelPackage = installed.modelPackage;
  if (requestedBackend == "onnxCpu" || requestedBackend == "onnxCuda" ||
      requestedBackend == "windowsMl") {
    inference::InferenceBackend preferred = inference::InferenceBackend::onnxCpu;
    if (requestedBackend == "onnxCuda") {
      preferred = inference::InferenceBackend::onnxCuda;
    } else if (requestedBackend == "windowsMl") {
      preferred = inference::InferenceBackend::windowsMl;
    }
    // An explicit choice must never silently become a different backend.
    // Automatic selection continues to use the model's configured fallback.
    modelPackage.config.backendPreference = {preferred};
  }
  inference::EngineRegistry engines;
  for (const auto backend : modelPackage.config.backendPreference) {
    if (backend == inference::InferenceBackend::onnxCpu ||
        backend == inference::InferenceBackend::onnxCuda ||
        backend == inference::InferenceBackend::windowsMl) {
      inference::OnnxEngineOptions options;
      options.modelId = modelPackage.identity.modelId;
      options.revision = modelPackage.identity.sourceArtifactSha256;
      options.maximumBatchSize = 0;
      options.automaticDynamicBatchSize = 4;
      if (backend == inference::InferenceBackend::onnxCuda) {
        options.provider = inference::OnnxExecutionProvider::cuda;
      } else if (backend == inference::InferenceBackend::windowsMl) {
        options.provider = inference::OnnxExecutionProvider::windowsMl;
        if (!tensorRtCacheRoot.empty()) {
          options.windowsMlCacheDir =
              tensorRtCacheRoot.parent_path() / "windows-ml-rtx-v1";
        }
      } else {
        options.provider = inference::OnnxExecutionProvider::cpu;
      }
      options.cudaPreferNhwc =
          backend == inference::InferenceBackend::onnxCuda &&
          installed.manifest.input.layout == inference::TensorLayout::nhwc;
      options.applySigmoid = installed.manifest.outputActivation == "sigmoid";
      inference::registerOnnxEngineFactory(engines, modelPackage.config.sourceArtifactPath,
                                           std::move(options));
    } else {
#ifdef TAGGER_INFERENCE_WORKER_TENSORRT
      const auto identity = inference::currentTensorRtBuildIdentity(
        modelPackage.identity, 1, 4, 8, "linear-fp32", "linear-fp32", 5, -1, 0);
      inference::registerCachedTensorRtEngineFactory(engines, tensorRtCacheRoot, identity, 0);
#endif
    }
  }
  return inference::createInferenceRuntime(std::move(modelPackage), engines);
}

}  // namespace

std::size_t inferenceWorkerBatchSize(std::size_t engineMaximumBatchSize) {
  if (engineMaximumBatchSize == 0) {
    throw std::invalid_argument("inference engine maximum batch size is zero");
  }
  return std::min<std::size_t>(4, engineMaximumBatchSize);
}

InferenceWorker::InferenceWorker(std::filesystem::path databasePath,
                                 const inference::ModelRegistry& modelRegistry,
                                 const inference::ImageDecoder& imageDecoder,
                                 std::filesystem::path tensorRtCacheRoot, EventSink eventSink,
                                 RuntimeFactory runtimeFactory,
                                 RegistryProvider registryProvider,
                                 std::filesystem::path modelRoot)
  : databasePath_(std::move(databasePath)),
    modelRegistry_(modelRegistry),
    imageDecoder_(imageDecoder),
    tensorRtCacheRoot_(std::move(tensorRtCacheRoot)),
    eventSink_(std::move(eventSink)),
    runtimeFactory_(std::move(runtimeFactory)),
    registryProvider_(std::move(registryProvider)),
    modelRoot_(std::move(modelRoot)) {}

InferenceWorker::~InferenceWorker() {
  stop();
}

void InferenceWorker::start() {
  if (thread_.joinable())
    return;
  stopping_ = false;
  thread_ = std::thread([this] { run(std::nullopt); });
}

void InferenceWorker::runUntilIdle(std::chrono::milliseconds idleTimeout) {
  stopping_ = false;
  run(idleTimeout);
}

void InferenceWorker::notify() {
  {
    std::lock_guard lock(mutex_);
    wakeRequested_ = true;
  }
  wake_.notify_one();
}

void InferenceWorker::stop() {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
    wakeRequested_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable())
    thread_.join();
}

void InferenceWorker::emitJob(const catalog::Job& job) const {
  if (!eventSink_)
    return;
  Json::Value value(Json::objectValue);
  value["id"] = job.uuid;
  value["type"] = job.type;
  value["status"] = statusName(job.status);
  value["completed"] = Json::UInt64(job.completed);
  value["total"] = Json::UInt64(job.total);
  value["updatedAt"] = Json::Int64(job.updatedAt);
  value["errorCode"] = job.errorCode ? Json::Value(*job.errorCode) : Json::Value();
  value["errorMessage"] = job.errorMessage ? Json::Value(*job.errorMessage) : Json::Value();
  if (!job.payloadJson.empty()) {
    try {
      if (job.type == kEmbeddingIndexJobType) {
        const Json::Value payload = parseEmbeddingIndexPayload(job.payloadJson);
        Json::Value publicPayload(Json::objectValue);
        publicPayload["modelId"] = payload["modelId"];
        publicPayload["modelRevision"] = payload["modelRevision"];
        publicPayload["displayName"] = payload["displayName"];
        publicPayload["quantization"] = payload["quantization"];
        if (payload.isMember("collectionId")) {
          publicPayload["collectionId"] = payload["collectionId"];
        }
        publicPayload["selectedBackend"] = payload["selectedBackend"];
        publicPayload["batchSize"] = payload["batchSize"];
        publicPayload["failedCount"] = payload["failedCount"];
        publicPayload["timing"] = payload["timing"];
        value["payload"] = std::move(publicPayload);
      } else {
        const Json::Value payload = parsePayload(job.payloadJson);
        Json::Value publicPayload(Json::objectValue);
        publicPayload["imageCount"] = payload["imageIds"].size();
        publicPayload["modelId"] = payload["modelId"];
        publicPayload["revision"] = payload["revision"];
        publicPayload["selectedBackend"] = payload["selectedBackend"];
        publicPayload["unavailableBackends"] = payload["unavailableBackends"];
        publicPayload["batchSize"] = payload["batchSize"];
        publicPayload["timing"] = payload["timing"];
        value["payload"] = std::move(publicPayload);
      }
    } catch (const std::exception&) {
    }
  }
  eventSink_("job.updated", writeJson(value));
}

void InferenceWorker::process(catalog::CatalogDatabase& database, const catalog::Job& job) {
  Json::Value payload = parsePayload(job.payloadJson);
  const auto registrySnapshot = registryProvider_ ? registryProvider_() : nullptr;
  const auto& activeRegistry = registrySnapshot ? *registrySnapshot : modelRegistry_;
  const auto& installed =
    activeRegistry.require(payload["modelId"].asString(), payload["revision"].asString());
  const auto initializationStarted = std::chrono::steady_clock::now();
  const auto requestedBackend = payload["requestedBackend"].isString()
    ? payload["requestedBackend"].asString() : std::string{};
  auto runtime = runtimeFactory_ ? runtimeFactory_(installed, tensorRtCacheRoot_)
                                 : createRuntime(installed, tensorRtCacheRoot_, requestedBackend);
  const double initializationMilliseconds = elapsedMilliseconds(initializationStarted);
  const ModelCatalogIdentity catalogIdentity = modelCatalogIdentity(installed);
  payload["selectedBackend"] = std::string(inference::inferenceBackendName(runtime.backend()));
  Json::Value unavailable(Json::arrayValue);
  for (const auto& attempt : runtime.selectedEngine.unavailableBackends) {
    unavailable.append(std::string(inference::inferenceBackendName(attempt.backend)));
  }
  payload["unavailableBackends"] = std::move(unavailable);
  const auto& runtimeModelInfo = runtime.engine().modelInfo();
  static_cast<void>(inference::tensorElementCount(runtimeModelInfo.input));
  const std::size_t batchSize =
    inferenceWorkerBatchSize(runtimeModelInfo.maximumBatchSize);
  payload["batchSize"] = Json::UInt64(batchSize);
  Json::Value timing = payload["timing"];
  if (!timing.isObject())
    timing = Json::Value(Json::objectValue);
  timing["initializationMilliseconds"] = initializationMilliseconds;
  if (!timing["preprocessingMilliseconds"].isNumeric()) {
    timing["preprocessingMilliseconds"] = 0.0;
  }
  if (!timing["inferenceMilliseconds"].isNumeric()) {
    timing["inferenceMilliseconds"] = 0.0;
  }
  if (!timing["persistenceMilliseconds"].isNumeric()) {
    timing["persistenceMilliseconds"] = 0.0;
  }
  if (!timing["processedImages"].isUInt64()) {
    timing["processedImages"] = Json::UInt64(0);
  }
  std::uint64_t timedImages = timing["processedImages"].asUInt64();
  payload["timing"] = timing;
  database.updateJobPayload(job.uuid, 1, writeJson(payload), nowMilliseconds());
  const inference::PredictionPostprocessor postprocessor(selectionPolicy(installed.manifest));

  CatalogInferenceExecutionSource executionSource(database);
  CatalogInferenceExecutionRepository executionRepository(database);
  CatalogInferenceExecutionResultSink executionResultSink(database);
  const auto catalogExecution = executionRepository.find(job.uuid);
  if (catalogExecution) {
    if (catalogExecution->items.size() != payload["imageIds"].size() ||
        catalogExecution->job.model.modelId != payload["modelId"].asString() ||
        catalogExecution->job.model.revision != payload["revision"].asString()) {
      throw std::runtime_error("catalog inference worker payload is inconsistent");
    }
  }

  std::uint64_t completed = job.completed;
  while (completed < payload["imageIds"].size()) {
    if (stopping_)
      return;
    const auto current = database.findJob(job.uuid);
    if (!current || current->status != catalog::JobStatus::running)
      return;
    const std::size_t chunkSize =
      std::min<std::size_t>(batchSize, payload["imageIds"].size() - completed);
    if (catalogExecution) {
      struct TypedItem {
        std::size_t ordinal = 0;
        std::string imageId;
        std::optional<inference::OwnedTensorInput> tensor;
        std::optional<inference::ImageConfidences> confidences;
        std::optional<std::string> errorCode;
      };

      executionResultSink.beginItems(job.uuid, static_cast<std::size_t>(completed), chunkSize,
                                     nowMilliseconds());
      std::vector<TypedItem> items;
      items.reserve(chunkSize);
      for (std::size_t offset = 0; offset < chunkSize; ++offset) {
        const std::size_t ordinal = static_cast<std::size_t>(completed + offset);
        TypedItem item;
        item.ordinal = ordinal;
        item.imageId = payload["imageIds"][static_cast<Json::ArrayIndex>(ordinal)].asString();
        const auto& input = catalogExecution->items.at(ordinal).descriptor;
        const auto* source = std::get_if<CatalogInferenceSourceDescriptor>(&input);
        if (!source || source->sourceKey != item.imageId) {
          item.errorCode = "image_decode_failed";
        } else {
          try {
            const std::array paths = {executionSource.resolve(input)};
            auto prepared = inference::prepareOpenCvImagesForManifest(
              paths, imageDecoder_, installed.manifest, 1);
            timing["preprocessingMilliseconds"] =
              timing["preprocessingMilliseconds"].asDouble() + prepared.preprocessingMilliseconds;
            item.tensor.emplace(std::move(prepared.tensors.front()));
          } catch (const inference::ImageDecodeError&) {
            item.errorCode = "image_decode_failed";
          } catch (const InferenceExecutionException& error) {
            if (error.code() != InferenceExecutionErrorCode::imageDecodeFailed) throw;
            item.errorCode = "image_decode_failed";
          }
        }
        items.push_back(std::move(item));
      }

      inference::PreparedImageBatch prepared;
      std::vector<std::size_t> preparedItems;
      for (std::size_t index = 0; index < items.size(); ++index) {
        if (items[index].tensor) {
          prepared.paths.emplace_back(items[index].imageId);
          prepared.tensors.push_back(std::move(*items[index].tensor));
          preparedItems.push_back(index);
        }
      }
      if (!prepared.tensors.empty()) {
        std::optional<inference::InferenceRunResult> batchRun;
        try {
          batchRun.emplace(
            inference::runPreparedInference(runtime.engine(), prepared, {batchSize, 0, 1}));
        } catch (const std::runtime_error&) {
          std::exception_ptr firstSingletonFailure;
          std::size_t singletonSuccesses = 0;
          for (std::size_t index = 0; index < preparedItems.size(); ++index) {
            inference::PreparedImageBatch singleton;
            singleton.paths.push_back(prepared.paths[index]);
            singleton.tensors.push_back(std::move(prepared.tensors[index]));
            std::optional<inference::InferenceRunResult> singletonRun;
            try {
              singletonRun.emplace(
                inference::runPreparedInference(runtime.engine(), singleton, {1, 0, 1}));
            } catch (const std::runtime_error&) {
              if (!firstSingletonFailure)
                firstSingletonFailure = std::current_exception();
              items[preparedItems[index]].errorCode = "inference_failed";
              continue;
            }
            inference::validateBatchConfidences(singletonRun->confidences, 1,
                                                runtime.modelPackage.vocabulary.size());
            timing["inferenceMilliseconds"] = timing["inferenceMilliseconds"].asDouble() +
                                              singletonRun->inferenceMillisecondsPerRun;
            items[preparedItems[index]].confidences.emplace(
              std::move(singletonRun->confidences.front()));
            ++singletonSuccesses;
          }
          if (singletonSuccesses == 0 && firstSingletonFailure)
            std::rethrow_exception(firstSingletonFailure);
        }
        if (batchRun) {
          inference::validateBatchConfidences(batchRun->confidences, preparedItems.size(),
                                              runtime.modelPackage.vocabulary.size());
          timing["inferenceMilliseconds"] =
            timing["inferenceMilliseconds"].asDouble() + batchRun->inferenceMillisecondsPerRun;
          for (std::size_t index = 0; index < preparedItems.size(); ++index) {
            items[preparedItems[index]].confidences.emplace(
              std::move(batchRun->confidences[index]));
          }
        }
      }

      for (auto& item : items) {
        const auto beforePersist = database.findJob(job.uuid);
        if (!beforePersist || beforePersist->status != catalog::JobStatus::running) {
          return;
        }
        const auto persistenceStarted = std::chrono::steady_clock::now();
        if (!item.errorCode) {
          try {
            executionSource.validate(catalogExecution->items.at(item.ordinal).descriptor);
          } catch (const InferenceExecutionException& error) {
            if (error.code() != InferenceExecutionErrorCode::imageDecodeFailed) throw;
            item.errorCode = "image_decode_failed";
          }
        }
        if (item.errorCode) {
          executionResultSink.failItem(
            job.uuid, item.ordinal,
            *item.errorCode == "image_decode_failed"
              ? InferenceExecutionErrorCode::imageDecodeFailed
              : InferenceExecutionErrorCode::inferenceFailed,
            false, nowMilliseconds());
        } else {
          auto selected = postprocessor.select(*item.confidences, runtime.modelPackage.vocabulary);
          std::vector<inference::TagIndex> displayTagIndices;
          displayTagIndices.reserve(selected.generalDisplay().size() +
                                    selected.characterDisplay().size() + (selected.rating ? 1 : 0));
          for (const auto& prediction : selected.generalDisplay()) {
            displayTagIndices.push_back(prediction.tagIndex);
          }
          for (const auto& prediction : selected.characterDisplay()) {
            displayTagIndices.push_back(prediction.tagIndex);
          }
          if (selected.rating) {
            displayTagIndices.push_back(selected.rating->tagIndex);
          }
          executionResultSink.succeedItem(
            {job.uuid, item.ordinal, item.imageId, catalogExecution->job.model,
             runtime.backend(), std::move(selected), std::move(displayTagIndices),
             beforePersist->startedAt.value_or(nowMilliseconds()), nowMilliseconds()});
        }
        timing["persistenceMilliseconds"] =
          timing["persistenceMilliseconds"].asDouble() + elapsedMilliseconds(persistenceStarted);
        ++completed;
        if (const auto updated = database.findJob(job.uuid))
          emitJob(*updated);
      }
      timedImages += chunkSize;
      timing["processedImages"] = Json::UInt64(timedImages);
      payload["timing"] = timing;
      if (const auto afterBatch = database.findJob(job.uuid);
          afterBatch && afterBatch->status == catalog::JobStatus::running) {
        database.updateJobPayload(job.uuid, 1, writeJson(payload), nowMilliseconds());
      }
      continue;
    }

    std::vector<std::string> imageIds;
    std::vector<std::filesystem::path> paths;
    imageIds.reserve(chunkSize);
    paths.reserve(chunkSize);
    for (std::size_t offset = 0; offset < chunkSize; ++offset) {
      const std::string imageId =
        payload["imageIds"][static_cast<Json::ArrayIndex>(completed + offset)].asString();
      const auto asset = database.findDesktopImageAsset(imageId);
      if (!asset)
        throw std::runtime_error("inference image asset is unavailable");
      if (!desktopAssetMatchesCurrentFile(*asset)) {
        throw std::runtime_error("inference image asset changed after catalog import");
      }
      imageIds.push_back(imageId);
      paths.push_back(asset->normalizedPath);
    }
    const auto prepared =
      inference::prepareOpenCvImagesForManifest(paths, imageDecoder_, installed.manifest, 0);
    const auto run = inference::runPreparedInference(runtime.engine(), prepared, {batchSize, 0, 1});
    for (std::size_t offset = 0; offset < chunkSize; ++offset) {
      const auto beforePersist = database.findJob(job.uuid);
      if (!beforePersist || beforePersist->status != catalog::JobStatus::running) {
        return;
      }
      auto selected =
        postprocessor.select(run.confidences[offset], runtime.modelPackage.vocabulary);
      catalog::SuccessfulInferenceResult result;
      result.runUuid = core::generateUuidV7();
      result.imageUuid = imageIds[offset];
      result.modelUuid = catalogIdentity.modelUuid;
      result.backend = catalog::catalogBackend(runtime.backend());
      result.predictions = std::move(selected);
      result.startedAt = beforePersist->startedAt.value_or(nowMilliseconds());
      result.completedAt = nowMilliseconds();
      result.createdAt = result.completedAt;
      result.observationUuids.reserve(predictionCount(result.predictions));
      for (std::size_t observation = 0; observation < predictionCount(result.predictions);
           ++observation) {
        result.observationUuids.push_back(core::generateUuidV7());
      }
      const auto persistenceStarted = std::chrono::steady_clock::now();
      static_cast<void>(database.persistSuccessfulInference(result));
      timing["persistenceMilliseconds"] =
        timing["persistenceMilliseconds"].asDouble() + elapsedMilliseconds(persistenceStarted);
      ++completed;
      database.updateJobProgress(job.uuid, completed, payload["imageIds"].size(),
                                 nowMilliseconds());
      if (const auto updated = database.findJob(job.uuid))
        emitJob(*updated);
    }
    timing["preprocessingMilliseconds"] =
      timing["preprocessingMilliseconds"].asDouble() + prepared.preprocessingMilliseconds;
    timing["inferenceMilliseconds"] =
      timing["inferenceMilliseconds"].asDouble() + run.inferenceMillisecondsPerRun;
    timedImages += chunkSize;
    timing["processedImages"] = Json::UInt64(timedImages);
    payload["timing"] = timing;
    if (const auto afterBatch = database.findJob(job.uuid);
        afterBatch && afterBatch->status == catalog::JobStatus::running) {
      database.updateJobPayload(job.uuid, 1, writeJson(payload), nowMilliseconds());
    }
  }
  if (catalogExecution) {
    executionResultSink.finish(job.uuid, nowMilliseconds());
  } else {
    database.succeedJob(job.uuid, nowMilliseconds());
  }
  if (const auto succeeded = database.findJob(job.uuid))
    emitJob(*succeeded);
}

void InferenceWorker::processEmbeddingIndex(catalog::CatalogDatabase& database,
                                            const catalog::Job& job) {
  Json::Value payload = parseEmbeddingIndexPayload(job.payloadJson);
  const std::string modelId = payload["modelId"].asString();
  const std::string modelRevision = payload["modelRevision"].asString();
  std::optional<std::string> collectionId;
  if (payload.isMember("collectionId") && payload["collectionId"].isString() &&
      !payload["collectionId"].asString().empty()) {
    collectionId = payload["collectionId"].asString();
  }
  const std::string requestedBackend =
      (payload.isMember("requestedBackend") && payload["requestedBackend"].isString())
          ? payload["requestedBackend"].asString()
          : std::string{};
  std::size_t requestedBatchSize = 8;
  if (payload.isMember("batchSize") && payload["batchSize"].isUInt64()) {
    requestedBatchSize = std::clamp<std::size_t>(
        static_cast<std::size_t>(payload["batchSize"].asUInt64()), 1, 64);
  }

  const std::filesystem::path resolvedRoot =
      modelRoot_.empty() ? inference::currentPlatformModelRoot() : modelRoot_;
  const auto registry = inference::EmbeddingModelRegistry::loadIsolated(resolvedRoot);
  const auto& package = registry.require(modelId, modelRevision);

  inference::EmbeddingQuantization quantization = package.manifest.defaultQuantization;
  if (payload.isMember("quantization") && payload["quantization"].isString() &&
      !payload["quantization"].asString().empty()) {
    quantization = inference::parseEmbeddingQuantization(payload["quantization"].asString());
  }

  const auto initStart = std::chrono::steady_clock::now();
  auto opened = createImageEmbeddingEngine(package, tensorRtCacheRoot_, requestedBackend,
                                           requestedBatchSize);
  const auto& info = opened.engine->modelInfo();
  if (!info.imageInput) {
    throw std::runtime_error("embedding vision encoder did not expose an image input spec");
  }
  const std::size_t batchSize = std::max<std::size_t>(
      1, std::min<std::size_t>(requestedBatchSize, std::max<std::size_t>(1, info.maxBatchSize)));

  payload["selectedBackend"] = opened.selectedBackend;
  payload["batchSize"] = Json::UInt64(batchSize);
  Json::Value timing = payload["timing"].isObject() ? payload["timing"] : Json::Value(Json::objectValue);
  timing["initializationMilliseconds"] = elapsedMilliseconds(initStart);
  if (!timing["preprocessingMilliseconds"].isNumeric()) timing["preprocessingMilliseconds"] = 0.0;
  if (!timing["inferenceMilliseconds"].isNumeric()) timing["inferenceMilliseconds"] = 0.0;
  if (!timing["persistenceMilliseconds"].isNumeric()) timing["persistenceMilliseconds"] = 0.0;
  std::uint64_t processedCount = timing["processedImages"].isUInt64()
                                     ? timing["processedImages"].asUInt64()
                                     : 0U;
  std::uint64_t failedCount =
      payload["failedCount"].isUInt64() ? payload["failedCount"].asUInt64() : 0U;
  payload["failedCount"] = Json::UInt64(failedCount);
  payload["timing"] = timing;
  database.updateJobPayload(job.uuid, 1, writeJson(payload), nowMilliseconds());
  if (const auto updated = database.findJob(job.uuid)) {
    emitJob(*updated);
  }

  std::optional<catalog::MissingEmbeddingCursor> missingCursor;
  std::uint64_t completed = job.completed;
  const std::uint64_t totalTarget = std::max<std::uint64_t>(job.total, completed);

  while (!stopping_) {
    const auto currentJob = database.findJob(job.uuid);
    if (!currentJob || currentJob->status != catalog::JobStatus::running) {
      return;
    }

    const auto page = database.listImageUuidsMissingEmbeddingPage(
        modelId, modelRevision, batchSize,
        collectionId ? std::optional<std::string_view>(*collectionId) : std::nullopt,
        missingCursor);
    const auto& chunkIds = page.imageUuids;
    if (chunkIds.empty()) {
      break;
    }
    const bool hasMorePages = page.nextCursor.has_value();
    missingCursor = page.nextCursor;

    const auto preprocessStart = std::chrono::steady_clock::now();
    struct PreparedEmbeddingItem {
      std::string imageId;
      std::string sourceIdentity;
    };
    std::vector<PreparedEmbeddingItem> validItems;
    std::vector<inference::OwnedTensorInput> ownedTensors;
    validItems.reserve(chunkIds.size());
    ownedTensors.reserve(chunkIds.size());
    for (const auto& imageId : chunkIds) {
      try {
        const auto asset = database.findDesktopImageAsset(imageId);
        if (!asset || !desktopAssetMatchesCurrentFile(*asset)) {
          throw std::runtime_error("image asset missing or changed after catalog import");
        }
        const std::string expectedIdentity = desktopAssetSourceIdentity(*asset);
        const auto decoded = imageDecoder_.decodeFirstFrame(asset->normalizedPath);
        ownedTensors.push_back(inference::preprocessEmbeddingImage(
            decoded, *info.imageInput, package.manifest.preprocess));
        validItems.push_back({imageId, expectedIdentity});
      } catch (const std::exception&) {
        ++failedCount;
        ++completed;
      }
    }
    timing["preprocessingMilliseconds"] =
        timing["preprocessingMilliseconds"].asDouble() + elapsedMilliseconds(preprocessStart);

    if (!validItems.empty()) {
      std::vector<inference::TensorInput> views;
      views.reserve(ownedTensors.size());
      for (const auto& tensor : ownedTensors) {
        views.push_back(tensor.view());
      }

      const auto inferStart = std::chrono::steady_clock::now();
      struct SucceededEmbeddingItem {
        std::string imageId;
        std::string sourceIdentity;
        inference::EmbeddingVector vector;
      };
      std::vector<SucceededEmbeddingItem> succeededVectors;
      succeededVectors.reserve(validItems.size());
      try {
        auto batchEmbeddings = opened.engine->embedImages(views);
        if (batchEmbeddings.size() != validItems.size()) {
          throw std::runtime_error("embedding batch output count mismatch");
        }
        for (std::size_t idx = 0; idx < validItems.size(); ++idx) {
          succeededVectors.push_back(
              {validItems[idx].imageId, validItems[idx].sourceIdentity,
               std::move(batchEmbeddings[idx])});
        }
      } catch (const std::exception&) {
        // Fallback to per-image inference so one bad item does not poison the batch.
        for (std::size_t idx = 0; idx < validItems.size(); ++idx) {
          try {
            const std::array<inference::TensorInput, 1> single{views[idx]};
            auto singleOut = opened.engine->embedImages(single);
            if (singleOut.size() != 1) {
              throw std::runtime_error("singleton embedding output mismatch");
            }
            succeededVectors.push_back(
                {validItems[idx].imageId, validItems[idx].sourceIdentity,
                 std::move(singleOut.front())});
          } catch (const std::exception&) {
            ++failedCount;
            ++completed;
          }
        }
      }
      timing["inferenceMilliseconds"] =
          timing["inferenceMilliseconds"].asDouble() + elapsedMilliseconds(inferStart);

      if (!succeededVectors.empty()) {
        const auto persistStart = std::chrono::steady_clock::now();
        const std::int64_t now = nowMilliseconds();
        std::vector<catalog::ImageEmbeddingInput> batchInputs;
        batchInputs.reserve(succeededVectors.size());
        for (const auto& item : succeededVectors) {
          // Guard against same-path file overwrite while decoding/inferring:
          // do not stamp stale vectors onto a replaced file.
          const auto currentAsset = database.findDesktopImageAsset(item.imageId);
          if (!currentAsset || !desktopAssetMatchesCurrentFile(*currentAsset) ||
              desktopAssetSourceIdentity(*currentAsset) != item.sourceIdentity) {
            ++failedCount;
            ++completed;
            continue;
          }
          auto encoded = inference::encodeEmbedding(item.vector, quantization);
          catalog::ImageEmbeddingInput entry;
          entry.imageUuid = item.imageId;
          entry.modelId = modelId;
          entry.modelRevision = modelRevision;
          entry.quantization = encoded.quantization;
          entry.dimension = encoded.dimension;
          entry.vectorBlob = std::move(encoded.bytes);
          entry.scale = encoded.scale;
          entry.l2Norm = encoded.l2Norm;
          entry.updatedAt = now;
          batchInputs.push_back(std::move(entry));
        }
        if (!batchInputs.empty()) {
          static_cast<void>(database.upsertImageEmbeddings(batchInputs));
          processedCount += batchInputs.size();
          completed += batchInputs.size();
        }
        timing["persistenceMilliseconds"] =
            timing["persistenceMilliseconds"].asDouble() + elapsedMilliseconds(persistStart);
      }
    }

    const std::uint64_t effectiveTotal = std::max(totalTarget, completed);
    database.updateJobProgress(job.uuid, completed, effectiveTotal, nowMilliseconds());
    timing["processedImages"] = Json::UInt64(processedCount);
    payload["failedCount"] = Json::UInt64(failedCount);
    payload["timing"] = timing;
    if (const auto afterChunk = database.findJob(job.uuid);
        afterChunk && afterChunk->status == catalog::JobStatus::running) {
      database.updateJobPayload(job.uuid, 1, writeJson(payload), nowMilliseconds());
      emitJob(*afterChunk);
    }
    if (!hasMorePages) {
      break;
    }
  }

  if (stopping_) {
    return;
  }
  const auto beforeFinish = database.findJob(job.uuid);
  if (!beforeFinish || beforeFinish->status != catalog::JobStatus::running) {
    return;
  }
  // completed counts attempts, not persisted vectors. Keep partial indexes usable,
  // but never report success when every decode or inference attempt failed.
  if (failedCount > 0 && processedCount == 0) {
    throw std::runtime_error(
        "No image embeddings were indexed; verify the images, model and inference backend.");
  }
  database.succeedJob(job.uuid, nowMilliseconds());
  if (const auto succeeded = database.findJob(job.uuid)) {
    emitJob(*succeeded);
  }
}

void InferenceWorker::run(std::optional<std::chrono::milliseconds> idleTimeout) {
  auto database = catalog::CatalogDatabase::open(databasePath_);
  auto lastActivity = std::chrono::steady_clock::now();
  while (!stopping_) {
    auto job = database.claimNextJobOfType(kInferenceJobType, nowMilliseconds());
    if (!job) {
      job = database.claimNextJobOfType(kEmbeddingIndexJobType, nowMilliseconds());
    }
    if (!job) {
      if (idleTimeout) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - lastActivity);
        if (elapsed >= *idleTimeout) {
          return;
        }
        const auto remaining = *idleTimeout - elapsed;
        const auto waitSlice = std::min(remaining, std::chrono::milliseconds(500));
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, waitSlice,
                       [this] { return stopping_.load() || wakeRequested_; });
        wakeRequested_ = false;
      } else {
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, std::chrono::milliseconds(500),
                       [this] { return stopping_.load() || wakeRequested_; });
        wakeRequested_ = false;
      }
      continue;
    }
    emitJob(*job);
    try {
      if (job->type == kEmbeddingIndexJobType) {
        processEmbeddingIndex(database, *job);
      } else {
        process(database, *job);
      }
    } catch (const std::exception& error) {
      if (const auto current = database.findJob(job->uuid);
          current && current->status == catalog::JobStatus::running) {
        CatalogInferenceExecutionRepository executionRepository(database);
        if (executionRepository.find(job->uuid)) {
          CatalogInferenceExecutionResultSink resultSink(database);
          resultSink.fail(job->uuid, InferenceExecutionErrorCode::inferenceFailed, true,
                          nowMilliseconds());
        } else if (job->type == kEmbeddingIndexJobType) {
          database.failJob(job->uuid, "embedding_index_failed", error.what(),
                           nowMilliseconds());
        } else {
          database.failJob(job->uuid, "inference_failed",
                           "Local inference failed; verify the model and image are usable.",
                           nowMilliseconds());
        }
        if (const auto failed = database.findJob(job->uuid))
          emitJob(*failed);
      }
    }
    lastActivity = std::chrono::steady_clock::now();
  }
}

}  // namespace tagger::service
