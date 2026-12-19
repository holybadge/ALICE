#include "local_service_internal.hpp"

#include <json/json.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/inference/model_registry.hpp"
#include "tagger/service/desktop_asset.hpp"
#include "tagger/service/desktop_image_import.hpp"
#include "tagger/service/directory_scan_worker.hpp"
#include "tagger/service/duplicate_detection_worker.hpp"
#include "tagger/service/model_install_worker.hpp"
#include "tagger/service/source_pixel_format.hpp"
#include "tagger/service/thumbnail_worker.hpp"

namespace tagger::service {
namespace detail {

Json::Value parseJson(std::string_view json, std::string_view role) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["rejectDupKeys"] = true;
  builder["failIfExtra"] = true;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value root;
  std::string errors;
  if (!reader->parse(json.data(), json.data() + json.size(), &root, &errors)) {
    throw std::invalid_argument(std::string(role) + " is invalid JSON: " + errors);
  }
  return root;
}

std::string writeJson(const Json::Value& value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
  return Json::writeString(builder, value);
}

void requireObjectMembers(const Json::Value& object,
                          std::initializer_list<std::string_view> allowed,
                          std::initializer_list<std::string_view> required,
                          std::string_view role) {
  if (!object.isObject()) {
    throw std::invalid_argument(std::string(role) + " must be an object");
  }
  std::set<std::string, std::less<>> names;
  for (const auto name : allowed) names.emplace(name);
  for (const std::string& name : object.getMemberNames()) {
    if (!names.contains(name)) {
      throw std::invalid_argument(std::string(role) + " has unknown field: " + name);
    }
  }
  for (const auto name : required) {
    if (!object.isMember(std::string(name))) {
      throw std::invalid_argument(std::string(role) + " is missing field: " +
                                  std::string(name));
    }
  }
}

void requireSchemaVersion(const Json::Value& object, std::string_view role) {
  if (!object["schemaVersion"].isInt() ||
      object["schemaVersion"].asInt() != kLocalApiSchemaVersion) {
    throw std::invalid_argument(std::string(role) +
                                ".schemaVersion must be supported version 1");
  }
}

std::string requiredString(const Json::Value& object, const char* field,
                           std::string_view role) {
  const auto& value = object[field];
  if (!value.isString() || value.asString().empty()) {
    throw std::invalid_argument(std::string(role) + "." + field +
                                " must be a non-empty string");
  }
  return value.asString();
}

std::int64_t requiredInteger(const Json::Value& object, const char* field,
                             std::string_view role) {
  const auto& value = object[field];
  if (!value.isInt64()) {
    throw std::invalid_argument(std::string(role) + "." + field +
                                " must be an integer");
  }
  return value.asInt64();
}

std::uint64_t requiredUnsigned(const Json::Value& object, const char* field,
                               std::string_view role) {
  const auto& value = object[field];
  if (!value.isUInt64()) {
    throw std::invalid_argument(std::string(role) + "." + field +
                                " must be an unsigned integer");
  }
  return value.asUInt64();
}

std::vector<std::string> stringArray(const Json::Value& object, const char* field,
                                     std::string_view role) {
  const auto& value = object[field];
  if (!value.isArray()) {
    throw std::invalid_argument(std::string(role) + "." + field +
                                " must be an array");
  }
  std::vector<std::string> result;
  result.reserve(value.size());
  for (const auto& item : value) {
    if (!item.isString() || item.asString().empty()) {
      throw std::invalid_argument(std::string(role) + "." + field +
                                  " must contain non-empty strings");
    }
    result.push_back(item.asString());
  }
  return result;
}

Json::Value sortedStrings(std::vector<std::string> values) {
  std::ranges::sort(values);
  Json::Value result(Json::arrayValue);
  for (auto& value : values) result.append(std::move(value));
  return result;
}

Json::Value sortedIntegers(std::vector<int> values) {
  std::ranges::sort(values);
  Json::Value result(Json::arrayValue);
  for (const int value : values) result.append(value);
  return result;
}


Json::Value optionalIntegerJson(const std::optional<std::int64_t>& value) {
  return value ? Json::Value(Json::Int64(*value)) : Json::Value(Json::nullValue);
}

std::string jobStatusName(catalog::JobStatus status) {
  switch (status) {
    case catalog::JobStatus::queued: return "queued";
    case catalog::JobStatus::running: return "running";
    case catalog::JobStatus::paused: return "paused";
    case catalog::JobStatus::succeeded: return "succeeded";
    case catalog::JobStatus::failed: return "failed";
    case catalog::JobStatus::cancelled: return "cancelled";
  }
  throw std::invalid_argument("job status is invalid");
}

catalog::JobStatus parseJobStatus(std::string_view value) {
  if (value == "queued") return catalog::JobStatus::queued;
  if (value == "running") return catalog::JobStatus::running;
  if (value == "paused") return catalog::JobStatus::paused;
  if (value == "succeeded") return catalog::JobStatus::succeeded;
  if (value == "failed") return catalog::JobStatus::failed;
  if (value == "cancelled") return catalog::JobStatus::cancelled;
  throw std::invalid_argument("job status is invalid");
}

std::string duplicateStatusName(catalog::DuplicateGroupStatus status) {
  switch (status) {
    case catalog::DuplicateGroupStatus::candidate: return "candidate";
    case catalog::DuplicateGroupStatus::confirmed: return "confirmed";
    case catalog::DuplicateGroupStatus::ignored: return "ignored";
  }
  throw std::invalid_argument("duplicate group status is invalid");
}

catalog::DuplicateGroupStatus parseDuplicateStatus(std::string_view status) {
  if (status == "candidate") return catalog::DuplicateGroupStatus::candidate;
  if (status == "confirmed") return catalog::DuplicateGroupStatus::confirmed;
  if (status == "ignored") return catalog::DuplicateGroupStatus::ignored;
  throw std::invalid_argument("duplicate group status is invalid");
}

Json::Value duplicateGroupJson(const catalog::DuplicateGroup& group) {
  Json::Value value(Json::objectValue);
  value["id"] = group.uuid;
  value["algorithm"] = group.algorithm;
  value["algorithmVersion"] = group.algorithmVersion;
  value["status"] = duplicateStatusName(group.status);
  value["canonicalImageId"] = group.canonicalImageUuid
                                    ? Json::Value(*group.canonicalImageUuid)
                                    : Json::Value();
  Json::Value members(Json::arrayValue);
  for (const auto& member : group.members) {
    Json::Value item(Json::objectValue);
    item["imageId"] = member.imageUuid;
    item["distance"] = member.distance ? Json::Value(*member.distance)
                                        : Json::Value();
    members.append(std::move(item));
  }
  value["members"] = std::move(members);
  value["createdAt"] = Json::Int64(group.createdAt);
  value["updatedAt"] = Json::Int64(group.updatedAt);
  return value;
}

Json::Value jobJson(const catalog::Job& job) {
  Json::Value value(Json::objectValue);
  value["id"] = job.uuid;
  value["type"] = job.type;
  value["status"] = jobStatusName(job.status);
  value["priority"] = job.priority;
  value["completed"] = Json::UInt64(job.completed);
  value["total"] = Json::UInt64(job.total);
  value["payloadVersion"] = job.payloadVersion;
  const Json::Value payload = parseJson(job.payloadJson, "stored job payload");
  if (job.type == kDirectoryScanJobType) {
    Json::Value publicPayload(Json::objectValue);
    const std::filesystem::path root =
        core::pathFromPortableUtf8(payload["root"].asString());
    publicPayload["rootName"] = core::pathToPortableUtf8(root.filename());
    publicPayload["collectionId"] = payload["collectionId"];
    value["payload"] = std::move(publicPayload);
  } else if (job.type == kThumbnailJobType) {
    Json::Value publicPayload(Json::objectValue);
    publicPayload["imageCount"] = payload["imageIds"].size();
    value["payload"] = std::move(publicPayload);
  } else if (job.type == kDuplicateDetectionJobType) {
    Json::Value publicPayload(Json::objectValue);
    publicPayload["imageCount"] = payload["imageIds"].size();
    publicPayload["standard"] = payload.isMember("standard")
        ? payload["standard"] : Json::Value("strict");
    value["payload"] = std::move(publicPayload);
  } else if (job.type == "inference") {
    Json::Value publicPayload(Json::objectValue);
    publicPayload["imageCount"] = payload["imageIds"].size();
    publicPayload["modelId"] = payload["modelId"];
    publicPayload["revision"] = payload["revision"];
    publicPayload["selectedBackend"] = payload["selectedBackend"];
    publicPayload["unavailableBackends"] = payload["unavailableBackends"];
    publicPayload["batchSize"] = payload["batchSize"];
    publicPayload["timing"] = payload["timing"];
    value["payload"] = std::move(publicPayload);
  } else if (job.type == "embeddings.index") {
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
  } else if (job.type == kModelInstallJobType) {
    Json::Value publicPayload(Json::objectValue);
    publicPayload["sourceName"] = payload["sourceName"];
    publicPayload["modelId"] = payload["modelId"];
    publicPayload["revision"] = payload["revision"];
    publicPayload["requiresRestart"] = payload["requiresRestart"].isBool() ? payload["requiresRestart"] : Json::Value(false);
    value["payload"] = std::move(publicPayload);
  } else {
    value["payload"] = payload;
  }
  value["errorCode"] = job.errorCode ? Json::Value(*job.errorCode) : Json::Value();
  value["errorMessage"] = job.errorMessage ? Json::Value(*job.errorMessage) : Json::Value();
  value["createdAt"] = Json::Int64(job.createdAt);
  value["startedAt"] = optionalIntegerJson(job.startedAt);
  value["updatedAt"] = Json::Int64(job.updatedAt);
  value["completedAt"] = optionalIntegerJson(job.completedAt);
  return value;
}

Json::Value savedQueryJson(const catalog::SavedQuery& savedQuery) {
  Json::Value value(Json::objectValue);
  value["id"] = savedQuery.uuid;
  value["name"] = savedQuery.name;
  value["queryVersion"] = savedQuery.queryVersion;
  value["query"] = parseJson(savedQuery.queryJson, "stored saved query");
  value["createdAt"] = Json::Int64(savedQuery.createdAt);
  value["updatedAt"] = Json::Int64(savedQuery.updatedAt);
  return value;
}

Json::Value envelope(Json::Value body) {
  body["schemaVersion"] = kLocalApiSchemaVersion;
  return body;
}


Json::Value imageSummaryJson(const catalog::CatalogImageSummary& item) {
  Json::Value value(Json::objectValue);
  value["imageId"] = item.uuid;
  value["path"] = core::pathToPortableUtf8(item.normalizedPath);
  value["displayName"] = item.displayName;
  value["normalizedName"] = item.normalizedName;
  value["fileSize"] = item.fileSize ? Json::Value(Json::UInt64(*item.fileSize)) : Json::Value();
  value["width"] = item.width ? Json::Value(*item.width) : Json::Value();
  value["height"] = item.height ? Json::Value(*item.height) : Json::Value();
  value["modifiedAt"] = optionalIntegerJson(item.modifiedAt);
  value["createdAt"] = optionalIntegerJson(item.createdAt);
  value["mimeType"] = item.mimeType ? Json::Value(*item.mimeType) : Json::Value();
  value["tagConfidence"] = item.tagConfidence ? Json::Value(*item.tagConfidence) : Json::Value();
  value["importedAt"] = Json::Int64(item.importedAt);
  value["colorBucket"] = item.colorBucket ? Json::Value(*item.colorBucket) : Json::Value();
  value["hue"] = item.hue ? Json::Value(*item.hue) : Json::Value();
  value["saturation"] = item.saturation ? Json::Value(*item.saturation) : Json::Value();
  value["lightness"] = item.lightness ? Json::Value(*item.lightness) : Json::Value();
  value["transparentRatio"] = item.transparentRatio ? Json::Value(*item.transparentRatio) : Json::Value();
  // Primary (rank-0) dominant color, then the full palette ordered by rank.
  value["primaryRgb"] = item.primaryRgb ? Json::Value(Json::UInt64(*item.primaryRgb)) : Json::Value();
  Json::Value dominantColors(Json::arrayValue);
  for (const catalog::ColorSwatch& color : item.dominantColors) {
    Json::Value swatch(Json::objectValue);
    swatch["rank"] = color.rank;
    swatch["weight"] = color.weight;
    swatch["rgb"] = Json::UInt64(color.rgb);
    swatch["oklabL"] = color.oklabL;
    swatch["oklabA"] = color.oklabA;
    swatch["oklabB"] = color.oklabB;
    swatch["colorBucket"] = color.colorBucket ? Json::Value(*color.colorBucket) : Json::Value();
    dominantColors.append(std::move(swatch));
  }
  value["dominantColors"] = std::move(dominantColors);
  value["favorite"] = item.favorite;
  value["rating"] = item.rating ? Json::Value(*item.rating) : Json::Value();
  value["note"] = item.note;
  value["availability"] = item.availability;
  return value;
}

Json::Value imageTagDetailsJson(const catalog::ImageTagDetails& details) {
  Json::Value result(Json::objectValue);
  result["imageId"] = details.imageUuid;
  result["pixelFormat"] = details.pixelFormat;
  result["collections"] = Json::arrayValue;
  for (const auto& collection : details.collections) {
    Json::Value value(Json::objectValue);
    value["id"] = collection.uuid;
    value["name"] = collection.name;
    result["collections"].append(std::move(value));
  }
  result["effectiveTags"] = Json::arrayValue;
  for (const auto& tag : details.effectiveTags) {
    Json::Value value(Json::objectValue);
    value["tagId"] = tag.uuid;
    value["name"] = tag.name;
    value["category"] = tag.category;
    value["confidence"] = tag.confidence ? Json::Value(*tag.confidence)
                                          : Json::Value();
    value["source"] = tag.source;
    result["effectiveTags"].append(std::move(value));
  }
  result["manualDecisions"] = Json::arrayValue;
  for (const auto& decision : details.manualDecisions) {
    Json::Value value(Json::objectValue);
    value["tagId"] = decision.uuid;
    value["name"] = decision.name;
    value["category"] = decision.category;
    value["state"] = decision.state == catalog::ManualTagDecision::accepted
                         ? "accepted"
                         : "rejected";
    result["manualDecisions"].append(std::move(value));
  }
  return result;
}

Json::Value generationMetadataJson(
    const catalog::ImageGenerationMetadata& metadata) {
  Json::Value value(Json::objectValue);
  value["imageId"] = metadata.imageUuid;
  value["generator"] = metadata.generator;
  value["positivePrompt"] = metadata.positivePrompt;
  value["negativePrompt"] = metadata.negativePrompt;
  value["modelName"] = metadata.modelName;
  value["sampler"] = metadata.sampler;
  value["seed"] = metadata.seed;
  value["steps"] =
      metadata.steps ? Json::Value(*metadata.steps) : Json::Value(Json::nullValue);
  value["cfgScale"] = metadata.cfgScale ? Json::Value(*metadata.cfgScale)
                                        : Json::Value(Json::nullValue);
  value["rawJson"] = metadata.rawJson;
  value["updatedAt"] = Json::Int64(metadata.updatedAt);
  return value;
}

void applySourcePixelFormat(const catalog::CatalogDatabase& database,
                            catalog::ImageTagDetails& details) {
  const auto asset = database.findDesktopImageAsset(details.imageUuid);
  if (!asset || !desktopAssetMatchesCurrentFile(*asset)) return;
  if (const auto format = sourcePixelFormat(asset->normalizedPath)) {
    details.pixelFormat = *format;
  }
}

std::unique_ptr<CatalogLoopbackAdapter> createInferenceAdapter(
    catalog::CatalogDatabase& database,
    const inference::ModelRegistry* modelRegistry) {
  if (!modelRegistry || modelRegistry->packages().empty()) return {};
  std::vector<inference::ModelManifest> manifests;
  manifests.reserve(modelRegistry->packages().size());
  for (const auto& package : modelRegistry->packages()) {
    manifests.push_back(package.manifest);
  }
  return std::make_unique<CatalogLoopbackAdapter>(
      database,
      buildInferenceExecutionCapabilities(core::generateUuidV7(),
                                          ALICE_APPLICATION_VERSION, manifests));
}

}  // namespace detail

using namespace detail;

LocalService::LocalService(catalog::CatalogDatabase& database,
                           const inference::ImageDecoder* imageDecoder,
                           const ThumbnailCache* thumbnailCache,
                           const inference::ModelRegistry* modelRegistry,
                           std::filesystem::path modelRoot,
                           inference::ModelRegistryDiagnostics modelDiagnostics,
                           std::vector<inference::InferenceBackendStatus> inferenceBackends,
                           WindowsMlRuntimeHost windowsMlHost,
                           EmbeddingRuntimeHost embeddingHost)
    : database_(database),
      imageDecoder_(imageDecoder),
      thumbnailCache_(thumbnailCache),
      modelRegistry_(modelRegistry),
      inferenceAdapter_(createInferenceAdapter(database, modelRegistry)),
      modelRoot_(std::move(modelRoot)),
      modelDiagnostics_(std::move(modelDiagnostics)),
      inferenceBackends_(std::move(inferenceBackends)),
      windowsMlHost_(std::move(windowsMlHost)),
      embeddingHost_(std::move(embeddingHost)) {}

void LocalService::reloadModelRegistry(
    std::shared_ptr<const inference::ModelRegistry> modelRegistry,
    inference::ModelRegistryDiagnostics modelDiagnostics) {
  std::lock_guard lock(modelRegistryMutex_);
  ownedModelRegistry_ = std::move(modelRegistry);
  modelRegistry_ = ownedModelRegistry_.get();
  modelDiagnostics_ = std::move(modelDiagnostics);
  inferenceAdapter_ = createInferenceAdapter(database_, modelRegistry_);
}

std::string LocalService::healthJson() const {
  std::lock_guard lock(modelRegistryMutex_);
  Json::Value root(Json::objectValue);
  root["schemaVersion"] = kLocalApiSchemaVersion;
  root["status"] = modelDiagnostics_.invalidPackageCount == 0 ? "ok"
                                                               : "degraded";
  root["apiVersion"] = std::string(kLocalApiVersion);
  root["applicationVersion"] = std::string(ALICE_APPLICATION_VERSION);
  root["catalogSchemaVersion"] = database_.schemaVersion();
  Json::Value capabilities(Json::arrayValue);
  capabilities.append("catalog.query.v1");
  capabilities.append("embeddings.semantic.v1");
  capabilities.append("jobs.v1");
  if (!modelRoot_.empty()) capabilities.append("models.install.v1");
  if (modelRegistry_ && !modelRegistry_->packages().empty()) {
    capabilities.append("models.catalog.v1");
    capabilities.append("inference.jobs.v1");
  }
  if (imageDecoder_) {
    capabilities.append("desktop.import-files.v1");
    capabilities.append("desktop.directory-scan.v1");
    capabilities.append("desktop.originals.v1");
    capabilities.append("desktop.files-copy.v1");
    capabilities.append("collections.cover.v1");
    capabilities.append("duplicates.similar.v1");
    capabilities.append("duplicates.detection.v1");
    if (thumbnailCache_) capabilities.append("desktop.thumbnails.v1");
  }
  if (windowsMlHost_.inspectStatus) {
    capabilities.append("inference.windowsMl.v1");
  }
  if (embeddingHost_.encodeText) {
    capabilities.append("embeddings.textSearch.v1");
  }
  if (embeddingHost_.listInstalledModels) {
    capabilities.append("embeddings.index.v1");
  }
  root["capabilities"] = std::move(capabilities);
  // Discovery is supplied by the runtime host. The service stays independent
  // of any provider library and new backends retain the same response shape.
  Json::Value inferenceBackends(Json::arrayValue);
  for (const auto& backend : inferenceBackends_) {
    Json::Value value(Json::objectValue);
    value["id"] = backend.id;
    value["name"] = backend.name;
    value["hardwareAccelerated"] = backend.hardwareAccelerated;
    value["available"] = backend.available;
    value["reason"] = backend.reason;
    inferenceBackends.append(std::move(value));
  }
  root["inferenceBackends"] = std::move(inferenceBackends);
  if (modelDiagnostics_.invalidPackageCount != 0) {
    Json::Value diagnostics(Json::objectValue);
    diagnostics["invalidPackageCount"] =
        Json::UInt64(modelDiagnostics_.invalidPackageCount);
    Json::Value issues(Json::arrayValue);
    for (const auto& issue : modelDiagnostics_.issues) {
      Json::Value value(Json::objectValue);
      value["code"] = issue.code;
      value["modelId"] = issue.modelId ? Json::Value(*issue.modelId)
                                        : Json::Value();
      value["revision"] = issue.revision ? Json::Value(*issue.revision)
                                          : Json::Value();
      issues.append(std::move(value));
    }
    diagnostics["issues"] = std::move(issues);
    root["modelDiagnostics"] = std::move(diagnostics);
  }
  return writeJson(root);
}

namespace {

Json::Value serializeWindowsMlStatus(
    const inference::WindowsMlStatus& status,
    const std::vector<inference::InferenceBackendStatus>& backends) {
  Json::Value root(Json::objectValue);
  root["schemaVersion"] = kLocalApiSchemaVersion;
  root["supported"] = status.supported;
  root["hardwareAccelerated"] = status.hardwareAccelerated;
  root["activeProvider"] = status.activeProvider.empty()
                               ? Json::Value()
                               : Json::Value(status.activeProvider);
  root["summary"] = status.summary;
  root["error"] = status.error.empty() ? Json::Value() : Json::Value(status.error);

  Json::Value providers(Json::arrayValue);
  for (const auto& provider : status.catalogProviders) {
    Json::Value item(Json::objectValue);
    item["name"] = provider.name;
    item["version"] = provider.version;
    item["packageFamilyName"] = provider.packageFamilyName;
    item["readyState"] = provider.readyState;
    item["certification"] = provider.certification;
    item["error"] = provider.error.empty() ? Json::Value() : Json::Value(provider.error);
    providers.append(std::move(item));
  }
  root["catalogProviders"] = std::move(providers);

  Json::Value epDevices(Json::arrayValue);
  for (const auto& device : status.epDevices) {
    Json::Value item(Json::objectValue);
    item["epName"] = device.epName;
    item["epVendor"] = device.epVendor;
    item["deviceType"] = device.deviceType;
    item["deviceVendor"] = device.deviceVendor;
    epDevices.append(std::move(item));
  }
  root["epDevices"] = std::move(epDevices);

  Json::Value inferenceBackends(Json::arrayValue);
  for (const auto& backend : backends) {
    Json::Value value(Json::objectValue);
    value["id"] = backend.id;
    value["name"] = backend.name;
    value["hardwareAccelerated"] = backend.hardwareAccelerated;
    value["available"] = backend.available;
    value["reason"] = backend.reason;
    inferenceBackends.append(std::move(value));
  }
  root["inferenceBackends"] = std::move(inferenceBackends);
  return root;
}

}  // namespace

std::string LocalService::windowsMlStatusJson() const {
  inference::WindowsMlStatus status;
  if (windowsMlHost_.inspectStatus) {
    status = windowsMlHost_.inspectStatus();
  }
  std::lock_guard lock(modelRegistryMutex_);
  return writeJson(serializeWindowsMlStatus(status, inferenceBackends_));
}

std::string LocalService::installWindowsMlProvidersJson() {
  inference::WindowsMlStatus status;
  if (windowsMlHost_.installProviders) {
    status = windowsMlHost_.installProviders();
  }
  if (windowsMlHost_.reprobeBackends) {
    auto updatedBackends = windowsMlHost_.reprobeBackends();
    std::lock_guard lock(modelRegistryMutex_);
    inferenceBackends_ = std::move(updatedBackends);
    return writeJson(serializeWindowsMlStatus(status, inferenceBackends_));
  }
  std::lock_guard lock(modelRegistryMutex_);
  return writeJson(serializeWindowsMlStatus(status, inferenceBackends_));
}

std::string LocalService::listModelsJson() const {
  std::lock_guard lock(modelRegistryMutex_);
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  Json::Value models(Json::arrayValue);
  if (modelRegistry_) {
    for (const auto& package : modelRegistry_->packages()) {
      Json::Value model(Json::objectValue);
      model["modelId"] = package.manifest.modelId;
      model["revision"] = package.manifest.semanticModelRevision;
      model["tagCount"] = Json::UInt64(package.manifest.tagCount);
      Json::Value preference(Json::arrayValue);
      for (const auto backend : package.modelPackage.config.backendPreference) {
        preference.append(std::string(inference::inferenceBackendName(backend)));
      }
      model["backendPreference"] = std::move(preference);
      models.append(std::move(model));
    }
  }
  response["models"] = std::move(models);
  return writeJson(response);
}

std::string LocalService::backupCatalogJson(std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "catalog backup request");
  requireObjectMembers(root, {"schemaVersion", "destination"},
                       {"schemaVersion", "destination"},
                       "catalog backup request");
  requireSchemaVersion(root, "catalog backup request");
  const std::filesystem::path destination = core::pathFromPortableUtf8(
      requiredString(root, "destination", "catalog backup request"));
  database_.backupTo(destination);
  catalog::CatalogImageQuery countQuery;
  countQuery.limit = 1;
  const std::uint64_t imageCount =
      database_.queryImages(countQuery).totalCount.value_or(0);
  const auto collections = database_.listCollections();
  Json::Value response(Json::objectValue);
  response["path"] = core::pathToPortableUtf8(destination.lexically_normal());
  response["schemaVersionDb"] = database_.schemaVersion();
  response["fileSize"] = Json::UInt64(std::filesystem::file_size(destination));
  response["imageCount"] = Json::UInt64(imageCount);
  response["collectionCount"] = Json::UInt64(collections.size());
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::relinkPathPrefixJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "catalog relink request");
  requireObjectMembers(
      root,
      {"schemaVersion", "oldPrefix", "newPrefix", "dryRun", "verifyDisk",
       "updatedAt", "sampleLimit"},
      {"schemaVersion", "oldPrefix", "newPrefix"}, "catalog relink request");
  requireSchemaVersion(root, "catalog relink request");
  const std::string oldPrefix =
      requiredString(root, "oldPrefix", "catalog relink request");
  const std::string newPrefix =
      requiredString(root, "newPrefix", "catalog relink request");
  bool dryRun = true;
  if (root.isMember("dryRun")) {
    if (!root["dryRun"].isBool()) {
      throw std::invalid_argument("catalog relink request.dryRun must be boolean");
    }
    dryRun = root["dryRun"].asBool();
  }
  bool verifyDisk = true;
  if (root.isMember("verifyDisk")) {
    if (!root["verifyDisk"].isBool()) {
      throw std::invalid_argument(
          "catalog relink request.verifyDisk must be boolean");
    }
    verifyDisk = root["verifyDisk"].asBool();
  }
  std::int64_t updatedAt =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count();
  if (root.isMember("updatedAt")) {
    updatedAt = requiredInteger(root, "updatedAt", "catalog relink request");
  }
  std::size_t sampleLimit = 10;
  if (root.isMember("sampleLimit")) {
    const auto rawLimit =
        requiredUnsigned(root, "sampleLimit", "catalog relink request");
    sampleLimit = static_cast<std::size_t>(std::min<std::uint64_t>(rawLimit, 50));
  }
  const auto result = database_.relinkPathPrefix(
      oldPrefix, newPrefix, dryRun, verifyDisk, updatedAt, sampleLimit);
  Json::Value response(Json::objectValue);
  response["matchedCount"] = Json::UInt64(result.matchedCount);
  response["updatedCount"] = Json::UInt64(result.updatedCount);
  response["conflictCount"] = Json::UInt64(result.conflictCount);
  response["existingTargetCount"] = Json::UInt64(result.existingTargetCount);
  response["missingTargetCount"] = Json::UInt64(result.missingTargetCount);
  response["dryRun"] = result.dryRun;
  Json::Value samples(Json::arrayValue);
  for (const auto& s : result.samples) {
    Json::Value item(Json::objectValue);
    item["imageId"] = s.imageUuid;
    item["oldPath"] = s.oldPath;
    item["newPath"] = s.newPath;
    item["targetExists"] = s.targetExists;
    samples.append(std::move(item));
  }
  response["samples"] = std::move(samples);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::createModelInstallJobJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "create model install request");
  if (!root["schemaVersion"].isInt()) {
    throw std::invalid_argument(
        "create model install request.schemaVersion must be an integer");
  }
  const int schemaVersion = root["schemaVersion"].asInt();
  if (schemaVersion == 1) {
    requireObjectMembers(root, {"schemaVersion", "id", "manifestPath", "createdAt"},
                         {"schemaVersion", "id", "manifestPath", "createdAt"},
                         "create model install request");
  } else if (schemaVersion == 2) {
    requireObjectMembers(
        root, {"schemaVersion", "id", "sourceDirectory", "profile", "createdAt"},
        {"schemaVersion", "id", "sourceDirectory", "profile", "createdAt"},
        "create model repository import request");
  } else {
    throw std::invalid_argument(
        "create model install request.schemaVersion must be supported version 1 or 2");
  }
  if (modelRoot_.empty()) throw std::invalid_argument("model installation is unavailable");
  const std::string id = requiredString(root, "id", "create model install request");
  core::requireUuidV7(id, "model install job ID");
  Json::Value payload(Json::objectValue);
  if (schemaVersion == 1) {
    const std::filesystem::path manifest = core::pathFromPortableUtf8(
        requiredString(root, "manifestPath", "create model install request"));
    if (!manifest.is_absolute()) {
      throw std::invalid_argument("model install manifestPath must be absolute");
    }
    std::error_code error;
    const auto status = std::filesystem::symlink_status(manifest, error);
    if (error || !std::filesystem::is_regular_file(status) ||
        std::filesystem::is_symlink(status) ||
        manifest.filename() != "manifest.json") {
      throw std::invalid_argument(
          "model install manifestPath must be a regular manifest.json file");
    }
    payload["sourceKind"] = "manifest";
    payload["manifestPath"] = core::pathToPortableUtf8(manifest);
    payload["sourceName"] = core::pathToPortableUtf8(manifest.filename());
  } else {
    const std::filesystem::path sourceDirectory = core::pathFromPortableUtf8(
        requiredString(root, "sourceDirectory",
                       "create model repository import request"));
    const std::string profile = requiredString(
        root, "profile", "create model repository import request");
    if (profile != inference::kEva02V3RepositoryProfile) {
      throw std::invalid_argument("model repository profile is unsupported");
    }
    if (!sourceDirectory.is_absolute()) {
      throw std::invalid_argument("model repository sourceDirectory must be absolute");
    }
    std::error_code error;
    const auto status = std::filesystem::symlink_status(sourceDirectory, error);
    if (error || !std::filesystem::is_directory(status) ||
        std::filesystem::is_symlink(status)) {
      throw std::invalid_argument(
          "model repository sourceDirectory must be a non-symlink directory");
    }
    payload["sourceKind"] = "repository";
    payload["sourceDirectory"] = core::pathToPortableUtf8(sourceDirectory);
    payload["profile"] = profile;
    payload["sourceName"] =
        core::pathToPortableUtf8(sourceDirectory.filename());
  }
  payload["modelId"] = Json::Value();
  payload["revision"] = Json::Value();
  payload["requiresRestart"] = false;
  catalog::NewJob job;
  job.uuid = id;
  job.type = kModelInstallJobType;
  job.total = 1;
  job.payloadVersion = 2;
  job.payloadJson = writeJson(payload);
  job.createdAt = requiredInteger(root, "createdAt", "create model install request");
  Json::Value response(Json::objectValue);
  response["job"] = jobJson(database_.createJob(job));
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::createInferenceJobJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "create inference job request");
  requireObjectMembers(
      root, {"schemaVersion", "id", "imageIds", "modelId", "revision", "backend", "createdAt"},
      {"schemaVersion", "id", "imageIds", "modelId", "revision", "createdAt"},
      "create inference job request");
  requireSchemaVersion(root, "create inference job request");
  std::lock_guard lock(modelRegistryMutex_);
  if (!modelRegistry_ || modelRegistry_->packages().empty()) {
    throw std::invalid_argument("local inference requires an installed model package");
  }
  const std::string id = requiredString(root, "id", "create inference job request");
  core::requireUuidV7(id, "inference job ID");
  const auto imageIds = stringArray(root, "imageIds", "create inference job request");
  if (imageIds.empty() || imageIds.size() > 10000) {
    throw std::invalid_argument(
        "create inference job request.imageIds must contain 1 to 10000 IDs");
  }
  std::set<std::string, std::less<>> uniqueImages;
  for (const auto& imageId : imageIds) {
    core::requireUuidV7(imageId, "inference image ID");
    if (!uniqueImages.insert(imageId).second) {
      throw std::invalid_argument(
          "create inference job request.imageIds contains a duplicate");
    }
  }
  const std::string modelId =
      requiredString(root, "modelId", "create inference job request");
  const std::string revision =
      requiredString(root, "revision", "create inference job request");
  std::string requestedBackend;
  if (root["backend"].isString()) requestedBackend = root["backend"].asString();
  if (!requestedBackend.empty() && requestedBackend != "onnxCpu" &&
      requestedBackend != "onnxCuda" && requestedBackend != "windowsMl") {
    throw std::invalid_argument(
        "create inference job request.backend must be onnxCpu, onnxCuda, or windowsMl");
  }
  const auto& installed = modelRegistry_->require(modelId, revision);
  for (const auto& imageId : imageIds) {
    if (!database_.imageExists(imageId)) {
      throw std::out_of_range("inference image was not found");
    }
  }
  if (!inferenceAdapter_) {
    throw std::runtime_error("catalog inference adapter is unavailable");
  }
  if (const auto existing = database_.findInferenceExecution("catalog-loopback", id)) {
    const bool sameModel = existing->model == installed.modelPackage.identity;
    const bool sameItems = existing->items.size() == imageIds.size() &&
        std::ranges::equal(existing->items, imageIds, {},
                          [](const catalog::InferenceExecutionItemRecord& item) {
                            return item.input.sourceKey;
                          });
    if (!sameModel || !sameItems) {
      throw std::invalid_argument(
          "inference request ID was already used for different inputs");
    }
    try {
      static_cast<void>(inferenceAdapter_->commit(
          existing->uuid,
          requiredInteger(root, "createdAt", "create inference job request"), requestedBackend));
    } catch (const InferenceExecutionException& error) {
      throw std::invalid_argument(error.what());
    }
    const auto workerJob = database_.findJob(existing->uuid);
    if (!workerJob) throw std::runtime_error("committed inference worker job was not found");
    Json::Value response(Json::objectValue);
    response["job"] = jobJson(*workerJob);
    return writeJson(envelope(std::move(response)));
  }
  for (const auto status : {catalog::JobStatus::queued,
                            catalog::JobStatus::running,
                            catalog::JobStatus::paused}) {
    for (const auto& active : database_.listJobs(status, 1000)) {
      if (active.type != "inference") continue;
      const Json::Value activePayload =
          parseJson(active.payloadJson, "stored inference job payload");
      if (activePayload["modelId"].asString() != modelId ||
          activePayload["revision"].asString() != revision) {
        continue;
      }
      std::set<std::string, std::less<>> activeImages;
      for (const auto& value : activePayload["imageIds"]) {
        if (value.isString()) activeImages.insert(value.asString());
      }
      if (std::ranges::any_of(imageIds, [&](const std::string& imageId) {
            return activeImages.contains(imageId);
          })) {
        throw std::invalid_argument(
            "an active inference job already contains an image for this model revision");
      }
    }
  }

  std::vector<CatalogLoopbackItem> items;
  items.reserve(imageIds.size());
  for (const auto& imageId : imageIds) {
    items.push_back({core::generateUuidV7(), imageId});
  }
  InferenceExecutionJob execution;
  const auto createdAt =
      requiredInteger(root, "createdAt", "create inference job request");
  try {
    execution = inferenceAdapter_->create(
        id,
        {installed.manifest.modelId,
         installed.manifest.semanticModelRevision,
         installed.manifest.artifactRevision,
         installed.manifest.vocabularyRevision,
         installed.manifest.preprocessVersion},
        items, createdAt);
    execution = inferenceAdapter_->commit(execution.jobId, createdAt, requestedBackend);
  } catch (const InferenceExecutionException& error) {
    throw std::invalid_argument(error.what());
  }
  const auto workerJob = database_.findJob(execution.jobId);
  if (!workerJob) throw std::runtime_error("committed inference worker job was not found");
  Json::Value response(Json::objectValue);
  response["job"] = jobJson(*workerJob);
  return writeJson(envelope(std::move(response)));
}

}  // namespace tagger::service
