#include "tagger/service/catalog_inference_execution.hpp"

#include <stdexcept>

#include "tagger/core/uuid.hpp"
#include "tagger/service/desktop_asset.hpp"

namespace tagger::service {
namespace {

catalog::DesktopImageAssetReference requireCatalogSource(catalog::CatalogDatabase& database,
                                                         std::string_view imageId) {
  try {
    core::requireUuidV7(imageId, "catalog inference image ID");
  } catch (const std::invalid_argument&) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Catalog inference image ID must be UUIDv7.");
  }
  const auto asset = database.findDesktopImageAsset(imageId);
  if (!asset || asset->assetCount != 1 || !asset->fileSize || !asset->modifiedAt ||
      !desktopAssetMatchesCurrentFile(*asset)) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::imageDecodeFailed,
                                      "Catalog inference source is unavailable or changed.");
  }
  return *asset;
}

InferenceExecutionJobStatus executionStatus(catalog::InferenceExecutionStatus status) {
  switch (status) {
    case catalog::InferenceExecutionStatus::awaitingUpload:
      return InferenceExecutionJobStatus::awaitingUpload;
    case catalog::InferenceExecutionStatus::queued:
      return InferenceExecutionJobStatus::queued;
    case catalog::InferenceExecutionStatus::running:
      return InferenceExecutionJobStatus::running;
    case catalog::InferenceExecutionStatus::succeeded:
      return InferenceExecutionJobStatus::succeeded;
    case catalog::InferenceExecutionStatus::failed:
      return InferenceExecutionJobStatus::failed;
    case catalog::InferenceExecutionStatus::cancelled:
      return InferenceExecutionJobStatus::cancelled;
  }
  throw std::logic_error("invalid inference execution status");
}

InferenceExecutionJobStatus executionStatus(catalog::JobStatus status) {
  switch (status) {
    case catalog::JobStatus::queued:
    case catalog::JobStatus::paused:
      return InferenceExecutionJobStatus::queued;
    case catalog::JobStatus::running:
      return InferenceExecutionJobStatus::running;
    case catalog::JobStatus::succeeded:
      return InferenceExecutionJobStatus::succeeded;
    case catalog::JobStatus::failed:
      return InferenceExecutionJobStatus::failed;
    case catalog::JobStatus::cancelled:
      return InferenceExecutionJobStatus::cancelled;
  }
  throw std::logic_error("invalid catalog job status");
}

InferenceExecutionItemStatus itemStatus(catalog::InferenceExecutionItemStatus status) {
  switch (status) {
    case catalog::InferenceExecutionItemStatus::pending:
      return InferenceExecutionItemStatus::pending;
    case catalog::InferenceExecutionItemStatus::ready:
      return InferenceExecutionItemStatus::ready;
    case catalog::InferenceExecutionItemStatus::running:
      return InferenceExecutionItemStatus::running;
    case catalog::InferenceExecutionItemStatus::succeeded:
      return InferenceExecutionItemStatus::succeeded;
    case catalog::InferenceExecutionItemStatus::failed:
      return InferenceExecutionItemStatus::failed;
    case catalog::InferenceExecutionItemStatus::cancelled:
      return InferenceExecutionItemStatus::cancelled;
  }
  throw std::logic_error("invalid inference execution item status");
}

std::string protocolBackend(std::string_view backend) {
  if (backend == "onnx_cpu")
    return "onnxCpu";
  if (backend == "onnx_cuda")
    return "onnxCuda";
  if (backend == "onnx_winml" || backend == "onnx_directml")
    return "windowsMl";
  if (backend == "tensorrt")
    return "tensorRt";
  if (backend == "remote")
    return "remote";
  throw std::runtime_error("catalog contains an invalid inference backend");
}

InferenceExecutionModelIdentity modelIdentity(const inference::InferenceModelIdentity& model) {
  return {model.modelId, model.semanticModelSha256, model.sourceArtifactSha256,
          model.vocabularySha256, model.preprocessVersion};
}

inference::InferenceModelIdentity catalogModelIdentity(
  const InferenceExecutionModelIdentity& model) {
  return {model.modelId, model.revision, model.artifactRevision, model.vocabularyRevision,
          model.preprocessVersion};
}

std::size_t predictionCount(const inference::SelectedPredictions& predictions) {
  return predictions.generalCandidates.size() + predictions.characterCandidates.size() +
         (predictions.rating ? 1U : 0U);
}

StoredInferenceExecution storedExecution(
  const catalog::InferenceExecutionRecord& record,
  const std::optional<catalog::Job>& workerJob = std::nullopt) {
  StoredInferenceExecution result;
  result.ownerId = record.ownerId;
  result.requestHash = record.requestHash;
  result.job.jobId = record.uuid;
  result.job.requestId = record.requestUuid;
  result.job.model = modelIdentity(record.model);
  result.job.status =
    workerJob ? executionStatus(workerJob->status) : executionStatus(record.status);
  result.job.completedItems = workerJob ? workerJob->completed : 0;
  result.job.totalItems = record.items.size();
  result.job.createdAt = record.createdAt;
  result.job.updatedAt = workerJob ? workerJob->updatedAt : record.updatedAt;
  result.job.completedAt = workerJob ? workerJob->completedAt : record.completedAt;
  result.job.expiresAt = record.expiresAt;
  if (workerJob && workerJob->status == catalog::JobStatus::failed) {
    result.job.error = InferenceExecutionError{InferenceExecutionErrorCode::inferenceFailed, true};
  }
  result.items.reserve(record.items.size());
  for (const auto& item : record.items) {
    InferenceExecutionInputDescriptor descriptor;
    if (item.input.inputKind == catalog::InferenceExecutionInputKind::catalog) {
      descriptor =
        CatalogInferenceSourceDescriptor{item.input.sourceKey, item.input.sourceIdentity};
    } else {
      descriptor = UploadedInferenceInputDescriptor{item.input.encoding, item.input.byteLength,
                                                    item.input.sha256};
    }
    result.items.push_back({item.input.clientImageUuid, std::move(descriptor)});
  }
  return result;
}

std::optional<catalog::Job> matchingWorkerJob(catalog::CatalogDatabase& database,
                                              const catalog::InferenceExecutionRecord& record) {
  const auto workerJob = database.findJob(record.uuid);
  if (workerJob && workerJob->type != "inference") {
    throw std::runtime_error("inference execution and worker job state are inconsistent");
  }
  if (!workerJob && record.status != catalog::InferenceExecutionStatus::awaitingUpload &&
      record.status != catalog::InferenceExecutionStatus::cancelled) {
    throw std::runtime_error("inference execution is active without a worker job");
  }
  return workerJob;
}

}  // namespace

CatalogInferenceExecutionSource::CatalogInferenceExecutionSource(catalog::CatalogDatabase& database)
  : database_(database) {}

CatalogInferenceSourceDescriptor CatalogInferenceExecutionSource::describe(
  std::string_view catalogImageId) const {
  const auto asset = requireCatalogSource(database_, catalogImageId);
  return {asset.imageUuid, desktopAssetSourceIdentity(asset)};
}

void CatalogInferenceExecutionSource::validate(
  const InferenceExecutionInputDescriptor& input) const {
  const auto* source = std::get_if<CatalogInferenceSourceDescriptor>(&input);
  if (!source) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Catalog execution requires catalog inputs.");
  }
  static_cast<void>(resolve(*source));
}

std::filesystem::path CatalogInferenceExecutionSource::resolve(
  const CatalogInferenceSourceDescriptor& source) const {
  const auto asset = requireCatalogSource(database_, source.sourceKey);
  if (desktopAssetSourceIdentity(asset) != source.sourceIdentity) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::imageDecodeFailed,
                                      "Catalog inference source changed after job creation.");
  }
  return asset.normalizedPath;
}

std::filesystem::path CatalogInferenceExecutionSource::resolve(
  const InferenceExecutionInputDescriptor& input) const {
  const auto* source = std::get_if<CatalogInferenceSourceDescriptor>(&input);
  if (!source) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::invalidRequest,
                                      "Catalog execution requires catalog inputs.");
  }
  return resolve(*source);
}

CatalogInferenceExecutionResultSink::CatalogInferenceExecutionResultSink(
  catalog::CatalogDatabase& database)
  : database_(database) {}

void CatalogInferenceExecutionResultSink::beginItems(std::string_view executionId,
                                                     std::size_t firstOrdinal, std::size_t count,
                                                     std::int64_t startedAt) {
  database_.beginCatalogInferenceItems(executionId, firstOrdinal, count, startedAt);
}

void CatalogInferenceExecutionResultSink::succeedItem(SuccessfulInferenceExecutionItem item) {
  const auto modelUuid = database_.findModelUuid(catalogModelIdentity(item.model));
  if (!modelUuid) {
    throw std::runtime_error("inference execution model is not installed in the catalog");
  }
  catalog::SuccessfulInferenceResult inferenceResult;
  inferenceResult.runUuid = core::generateUuidV7();
  inferenceResult.imageUuid = std::move(item.sourceKey);
  inferenceResult.modelUuid = *modelUuid;
  inferenceResult.backend = catalog::catalogBackend(item.backend);
  inferenceResult.predictions = std::move(item.predictions);
  inferenceResult.startedAt = item.startedAt;
  inferenceResult.completedAt = item.completedAt;
  inferenceResult.createdAt = item.completedAt;
  inferenceResult.observationUuids.reserve(predictionCount(inferenceResult.predictions));
  for (std::size_t index = 0; index < predictionCount(inferenceResult.predictions); ++index) {
    inferenceResult.observationUuids.push_back(core::generateUuidV7());
  }
  static_cast<void>(database_.persistSuccessfulCatalogInferenceItem(
    {std::move(item.executionId), item.ordinal, std::move(inferenceResult),
     std::move(item.displayTagIndices)}));
}

void CatalogInferenceExecutionResultSink::failItem(std::string_view executionId,
                                                   std::size_t ordinal,
                                                   InferenceExecutionErrorCode errorCode,
                                                   bool retryable, std::int64_t completedAt) {
  if (errorCode != InferenceExecutionErrorCode::imageDecodeFailed &&
      errorCode != InferenceExecutionErrorCode::inferenceFailed) {
    throw std::invalid_argument("unsupported inference execution item error");
  }
  database_.persistFailedCatalogInferenceItem(
    {std::string(executionId), ordinal, std::string(inferenceExecutionErrorCodeName(errorCode)),
     retryable, completedAt});
}

void CatalogInferenceExecutionResultSink::finish(std::string_view executionId,
                                                 std::int64_t completedAt) {
  database_.finishCatalogInferenceExecution(executionId, completedAt);
}

void CatalogInferenceExecutionResultSink::fail(std::string_view executionId,
                                               InferenceExecutionErrorCode errorCode,
                                               bool retryable, std::int64_t completedAt) {
  database_.failCatalogInferenceExecution(
    executionId, std::string(inferenceExecutionErrorCodeName(errorCode)), retryable, completedAt);
}

CatalogInferenceExecutionRepository::CatalogInferenceExecutionRepository(
  catalog::CatalogDatabase& database)
  : database_(database) {}

StoredInferenceExecution CatalogInferenceExecutionRepository::create(
  std::string executionId, const CreateInferenceExecutionRequest& request, std::string requestHash,
  std::size_t maximumActiveJobsPerOwner, std::int64_t createdAt, std::int64_t expiresAt) {
  catalog::NewInferenceExecution execution;
  execution.uuid = std::move(executionId);
  execution.ownerId = request.ownerId;
  execution.requestUuid = request.requestId;
  execution.requestHash = std::move(requestHash);
  execution.model = {request.model.modelId, request.model.revision, request.model.artifactRevision,
                     request.model.vocabularyRevision, request.model.preprocessVersion};
  execution.items.reserve(request.items.size());
  for (const auto& item : request.items) {
    catalog::NewInferenceExecutionItem stored;
    stored.clientImageUuid = item.clientImageId;
    if (const auto* source = std::get_if<CatalogInferenceSourceDescriptor>(&item.descriptor)) {
      stored.inputKind = catalog::InferenceExecutionInputKind::catalog;
      stored.sourceKey = source->sourceKey;
      stored.sourceIdentity = source->sourceIdentity;
      stored.status = catalog::InferenceExecutionItemStatus::ready;
    } else {
      const auto& upload = std::get<UploadedInferenceInputDescriptor>(item.descriptor);
      stored.inputKind = catalog::InferenceExecutionInputKind::upload;
      stored.encoding = upload.encoding;
      stored.byteLength = upload.byteLength;
      stored.sha256 = upload.sha256;
      stored.status = catalog::InferenceExecutionItemStatus::pending;
    }
    execution.items.push_back(std::move(stored));
  }
  execution.createdAt = createdAt;
  execution.expiresAt = expiresAt;
  try {
    return storedExecution(
      database_.createInferenceExecution(execution, maximumActiveJobsPerOwner));
  } catch (const std::invalid_argument& error) {
    if (std::string_view(error.what()).find("idempotency conflict") != std::string_view::npos) {
      throw InferenceExecutionException(
        InferenceExecutionErrorCode::idempotencyConflict,
        "The inference request ID was already used for different inputs.");
    }
    throw;
  } catch (const std::runtime_error& error) {
    if (std::string_view(error.what()).find("active job limit exceeded") !=
        std::string_view::npos) {
      throw InferenceExecutionException(
        InferenceExecutionErrorCode::jobLimitExceeded,
        "The inference owner has reached its active job limit.");
    }
    throw;
  }
}

std::optional<StoredInferenceExecution> CatalogInferenceExecutionRepository::find(
  std::string_view ownerId, std::string_view executionId) const {
  const auto record = database_.findInferenceExecutionByUuid(ownerId, executionId);
  if (!record)
    return std::nullopt;
  return storedExecution(*record, matchingWorkerJob(database_, *record));
}

std::optional<StoredInferenceExecution> CatalogInferenceExecutionRepository::find(
  std::string_view executionId) const {
  const auto record = database_.findInferenceExecutionByUuid(executionId);
  if (!record)
    return std::nullopt;
  return storedExecution(*record, matchingWorkerJob(database_, *record));
}

InferenceExecutionJob CatalogInferenceExecutionRepository::commit(std::string_view ownerId,
                                                                  std::string_view executionId,
                                                                  std::int64_t committedAt) {
  const auto record = database_.findInferenceExecutionByUuid(ownerId, executionId);
  if (!record) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::jobNotFound,
                                      "The inference execution was not found.");
  }
  try {
    static_cast<void>(
      database_.commitCatalogInferenceExecution(ownerId, record->requestUuid, committedAt));
  } catch (const std::invalid_argument& error) {
    if (std::string_view(error.what()).find("inputs are incomplete") != std::string_view::npos) {
      throw InferenceExecutionException(InferenceExecutionErrorCode::inputsIncomplete,
                                        "Inference execution inputs are incomplete.");
    }
    throw;
  }
  const auto current = find(ownerId, executionId);
  if (!current)
    throw std::runtime_error("committed inference execution disappeared");
  return current->job;
}

InferenceExecutionJob CatalogInferenceExecutionRepository::cancel(std::string_view ownerId,
                                                                  std::string_view executionId,
                                                                  std::int64_t cancelledAt) {
  const auto record = database_.findInferenceExecutionByUuid(ownerId, executionId);
  if (!record) {
    throw InferenceExecutionException(InferenceExecutionErrorCode::jobNotFound,
                                      "The inference execution was not found.");
  }
  static_cast<void>(
    database_.cancelCatalogInferenceExecution(ownerId, record->requestUuid, cancelledAt));
  const auto current = find(ownerId, executionId);
  if (!current)
    throw std::runtime_error("cancelled inference execution disappeared");
  return current->job;
}

StoredInferenceExecutionResultPage CatalogInferenceExecutionRepository::results(
  std::string_view ownerId, std::string_view executionId, std::optional<std::size_t> afterOrdinal,
  std::size_t limit) const {
  const auto persisted =
    database_.listInferenceExecutionResults(ownerId, executionId, afterOrdinal, limit);
  StoredInferenceExecutionResultPage result;
  result.nextOrdinal = persisted.nextOrdinal;
  result.items.reserve(persisted.items.size());
  for (const auto& stored : persisted.items) {
    InferenceExecutionItemResult item;
    item.clientImageId = stored.clientImageUuid;
    item.status = itemStatus(stored.status);
    if (stored.backend)
      item.backend = protocolBackend(*stored.backend);
    item.completedAt = stored.completedAt;
    for (const auto& tag : stored.tags) {
      item.tags.push_back({tag.tagIndex, tag.name, tag.category, tag.confidence});
    }
    for (const auto& tag : stored.displayTags) {
      item.displayTags.push_back({tag.tagIndex, tag.name, tag.category, tag.confidence});
    }
    if (stored.errorCode) {
      item.error = InferenceExecutionError{*stored.errorCode == "image_decode_failed"
                                             ? InferenceExecutionErrorCode::imageDecodeFailed
                                             : InferenceExecutionErrorCode::inferenceFailed,
                                           stored.retryable.value_or(false)};
    }
    result.items.push_back(std::move(item));
  }
  return result;
}

}  // namespace tagger::service
