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
#include <unordered_set>

#include "tagger/service/thumbnail_worker.hpp"

namespace tagger::service {
using namespace detail;

std::string LocalService::queryImagesJson(std::string_view requestJson) const {
  const ImageQueryRequest request = parseImageQueryRequestJson(requestJson);
  return serializeImageQueryResponseJson(
      request.query, database_.queryImages(request.query, request.cursor));
}

std::string LocalService::imageSummariesJson(
    std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "image summaries request");
  requireObjectMembers(root, {"schemaVersion", "imageIds"},
                       {"schemaVersion", "imageIds"},
                       "image summaries request");
  requireSchemaVersion(root, "image summaries request");
  const auto imageIds = stringArray(root, "imageIds", "image summaries request");
  if (imageIds.empty() || imageIds.size() > 100) {
    throw std::invalid_argument(
        "image summaries request.imageIds must contain 1 to 100 IDs");
  }
  std::set<std::string, std::less<>> unique;
  for (const auto& imageId : imageIds) {
    core::requireUuidV7(imageId, "image summary ID");
    if (!unique.insert(imageId).second) {
      throw std::invalid_argument(
          "image summaries request.imageIds must be unique");
    }
  }
  Json::Value response(Json::objectValue);
  Json::Value items(Json::arrayValue);
  for (const auto& item : database_.findImageSummaries(imageIds)) {
    items.append(imageSummaryJson(item));
  }
  response["items"] = std::move(items);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::removeImagesFromIndexJson(
    std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "remove images from index request");
  requireObjectMembers(root, {"schemaVersion", "imageIds", "confirmation"},
                       {"schemaVersion", "imageIds", "confirmation"},
                       "remove images from index request");
  requireSchemaVersion(root, "remove images from index request");
  if (requiredString(root, "confirmation", "remove images from index request") !=
      "removeFromIndexKeepFiles") {
    throw std::invalid_argument("remove images from index confirmation is invalid");
  }
  const auto imageIds =
      stringArray(root, "imageIds", "remove images from index request");
  if (imageIds.empty() || imageIds.size() > 500) {
    throw std::invalid_argument(
        "remove images from index request.imageIds must contain 1 to 500 IDs");
  }
  std::set<std::string, std::less<>> requestedIds;
  std::vector<catalog::DesktopImageAssetReference> assets;
  assets.reserve(imageIds.size());
  for (const auto& imageId : imageIds) {
    core::requireUuidV7(imageId, "index removal image ID");
    if (!requestedIds.insert(imageId).second) {
      throw std::invalid_argument(
          "remove images from index request.imageIds contains a duplicate");
    }
    const auto asset = database_.findDesktopImageAsset(imageId);
    if (!asset) throw std::invalid_argument("index removal image was not found");
    assets.push_back(*asset);
  }
  for (const auto status : {catalog::JobStatus::queued,
                            catalog::JobStatus::running,
                            catalog::JobStatus::paused}) {
    const auto jobs = database_.listJobs(status, 1000);
    if (jobs.size() == 1000) {
      throw std::runtime_error("index removal cannot safely inspect all active jobs");
    }
    for (const auto& job : jobs) {
      if (job.type == kDirectoryScanJobType) {
        throw std::invalid_argument(
            "index removal is blocked by an active directory scan");
      }
      if (job.type != "inference" && job.type != kThumbnailJobType) continue;
      const Json::Value payload =
          parseJson(job.payloadJson, "stored image job payload");
      for (const auto& value : payload["imageIds"]) {
        if (value.isString() && requestedIds.contains(value.asString())) {
          throw std::invalid_argument(
              "index removal is blocked by an active image job");
        }
      }
    }
  }
  std::size_t removed = 0;
  for (const auto& asset : assets) {
    database_.deleteDesktopImageRecord(asset.imageUuid, asset.assetUuid);
    if (thumbnailCache_) thumbnailCache_->erase(asset);
    ++removed;
  }
  Json::Value response(Json::objectValue);
  response["requestedImageCount"] = Json::UInt64(imageIds.size());
  response["removedImageCount"] = Json::UInt64(removed);
  response["originalFilesPreserved"] = true;
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::updateImageUserAttributesJson(
    std::string_view requestJson) {
  const Json::Value root =
      parseJson(requestJson, "update image attributes request");
  requireObjectMembers(
      root, {"schemaVersion", "imageId", "favorite", "rating", "note", "updatedAt"},
      {"schemaVersion", "imageId", "favorite", "rating", "note", "updatedAt"},
      "update image attributes request");
  requireSchemaVersion(root, "update image attributes request");
  const std::string imageId =
      requiredString(root, "imageId", "update image attributes request");
  core::requireUuidV7(imageId, "image attributes image ID");
  if (!root["favorite"].isBool() ||
      (!root["rating"].isNull() && !root["rating"].isInt()) ||
      !root["note"].isString()) {
    throw std::invalid_argument(
        "image attributes favorite, rating, or note has an invalid type");
  }
  std::optional<int> rating;
  if (!root["rating"].isNull()) rating = root["rating"].asInt();
  const auto attributes = database_.updateImageUserAttributes(
      imageId, root["favorite"].asBool(), rating, root["note"].asString(),
      requiredInteger(root, "updatedAt", "update image attributes request"));
  Json::Value response(Json::objectValue);
  response["imageId"] = attributes.imageUuid;
  response["favorite"] = attributes.favorite;
  response["rating"] = attributes.rating ? Json::Value(*attributes.rating)
                                           : Json::Value();
  response["note"] = attributes.note;
  response["updatedAt"] = Json::Int64(attributes.updatedAt);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::searchTagsJson(std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "tag search request");
  requireObjectMembers(root, {"schemaVersion", "query", "names", "limit"},
                       {"schemaVersion", "limit"}, "tag search request");
  requireSchemaVersion(root, "tag search request");
  const std::uint64_t limit =
      requiredUnsigned(root, "limit", "tag search request");
  if (limit == 0 || limit > 100) {
    throw std::invalid_argument(
        "tag search request.limit must be within [1, 100]");
  }

  std::vector<std::string> names;
  const bool hasNamesField =
      root.isMember("names") && !root["names"].isNull();
  if (hasNamesField) {
    const Json::Value& namesValue = root["names"];
    if (!namesValue.isArray() || namesValue.empty() ||
        namesValue.size() > 100) {
      throw std::invalid_argument(
          "tag search request.names must contain 1 to 100 tag names");
    }
    names.reserve(namesValue.size());
    for (const Json::Value& entry : namesValue) {
      if (!entry.isString()) {
        throw std::invalid_argument(
            "tag search request.names must contain strings");
      }
      names.push_back(catalog::normalizedTagName(entry.asString()));
    }
  }

  std::optional<std::string> query;
  if (root.isMember("query") && !root["query"].isNull()) {
    if (!root["query"].isString()) {
      throw std::invalid_argument(
          "tag search request.query must be a string");
    }
    const std::string rawQuery = root["query"].asString();
    if (!hasNamesField ||
        rawQuery.find_first_not_of(" \t\r\n") != std::string::npos) {
      query = catalog::normalizedTagName(rawQuery);
    }
  }

  if (!query.has_value() && names.empty()) {
    throw std::invalid_argument(
        "tag search request must provide query or names");
  }

  std::vector<catalog::TagSearchResult> merged;
  if (query.has_value() && names.empty()) {
    merged = database_.searchTags(*query, limit);
  } else if (!query.has_value()) {
    merged = database_.findTagsByNames(names);
    if (merged.size() > limit) merged.resize(limit);
  } else {
    const auto queryMatches = database_.searchTags(*query, limit);
    const auto nameMatches = database_.findTagsByNames(names);
    std::unordered_set<std::string> seen;
    seen.reserve(limit);
    auto appendUnique = [&](const catalog::TagSearchResult& tag) {
      if (merged.size() >= limit) return;
      if (seen.insert(tag.uuid).second) merged.push_back(tag);
    };
    for (const auto& tag : queryMatches) {
      if (catalog::normalizedTagName(tag.name) == *query) appendUnique(tag);
    }
    for (const auto& tag : nameMatches) appendUnique(tag);
    for (const auto& tag : queryMatches) appendUnique(tag);
  }

  Json::Value tags(Json::arrayValue);
  for (const auto& tag : merged) {
    Json::Value value(Json::objectValue);
    value["tagId"] = tag.uuid;
    value["name"] = tag.name;
    value["category"] = tag.category;
    value["sourceCount"] = Json::UInt64(tag.sourceCount);
    tags.append(std::move(value));
  }
  Json::Value response(Json::objectValue);
  response["tags"] = std::move(tags);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::getImageTagsJson(std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "image tags request");
  requireObjectMembers(root, {"schemaVersion", "imageId"},
                       {"schemaVersion", "imageId"}, "image tags request");
  requireSchemaVersion(root, "image tags request");
  const std::string imageId =
      requiredString(root, "imageId", "image tags request");
  core::requireUuidV7(imageId, "image ID");
  auto details = database_.imageTagDetails(imageId);
  applySourcePixelFormat(database_, details);
  return writeJson(envelope(imageTagDetailsJson(details)));
}

std::string LocalService::getImageTagsBatchJson(
    std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "image tags batch request");
  requireObjectMembers(root, {"schemaVersion", "imageIds"},
                       {"schemaVersion", "imageIds"},
                       "image tags batch request");
  requireSchemaVersion(root, "image tags batch request");
  const auto imageIds = stringArray(root, "imageIds", "image tags batch request");
  if (imageIds.empty() || imageIds.size() > 100) {
    throw std::invalid_argument(
        "image tags batch request.imageIds must contain 1 to 100 IDs");
  }
  Json::Value items(Json::arrayValue);
  for (auto details : database_.imageTagDetailsBatch(imageIds)) {
    applySourcePixelFormat(database_, details);
    items.append(imageTagDetailsJson(details));
  }
  Json::Value response(Json::objectValue);
  response["items"] = std::move(items);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::importDesktopImagesJson(
    std::string_view requestJson) {
  if (!imageDecoder_) {
    throw std::runtime_error("desktop image import is unavailable");
  }
  const Json::Value root = parseJson(requestJson, "desktop image import request");
  requireObjectMembers(root, {"schemaVersion", "collectionId", "paths", "importedAt"},
                       {"schemaVersion", "paths", "importedAt"},
                       "desktop image import request");
  requireSchemaVersion(root, "desktop image import request");
  std::optional<std::string> collectionId;
  if (root.isMember("collectionId") && !root["collectionId"].isNull()) {
    collectionId = requiredString(root, "collectionId", "desktop image import request");
    core::requireUuidV7(*collectionId, "collection ID");
  }
  const auto paths = stringArray(root, "paths", "desktop image import request");
  if (paths.empty() || paths.size() > 256) {
    throw std::invalid_argument("desktop image import request.paths must contain 1 to 256 paths");
  }
  const std::int64_t importedAt =
      requiredInteger(root, "importedAt", "desktop image import request");

  Json::Value items(Json::arrayValue);
  std::size_t imported = 0;
  std::size_t reused = 0;
  std::size_t failed = 0;
  constexpr std::size_t kPersistenceBatchSize = 32;
  for (std::size_t offset = 0; offset < paths.size();
       offset += kPersistenceBatchSize) {
    const std::size_t end =
        std::min(paths.size(), offset + kPersistenceBatchSize);
    std::vector<std::filesystem::path> batchPaths;
    batchPaths.reserve(end - offset);
    for (std::size_t index = offset; index < end; ++index) {
      batchPaths.push_back(core::pathFromPortableUtf8(paths[index]));
    }
    auto reusable = findReusableDesktopImages(database_, batchPaths, importedAt);
    std::vector<std::string> failureCodes(end - offset);
    auto preparedImages = prepareDesktopImages(
        *imageDecoder_, batchPaths, std::move(reusable), importedAt, &failureCodes);
    auto persisted = persistPreparedDesktopImages(
        database_, *imageDecoder_, std::move(preparedImages),
        collectionId ? std::optional<std::string_view>(*collectionId)
                     : std::nullopt, &failureCodes);
    for (std::size_t index = offset; index < end; ++index) {
      Json::Value item(Json::objectValue);
      const auto& result = persisted[index - offset];
      if (result) {
        item["status"] = result->persisted.created ? "imported" : "reused";
        item["imageId"] = result->persisted.imageUuid;
        item["displayName"] = result->displayName;
        item["width"] = result->width;
        item["height"] = result->height;
        item["membershipAdded"] = result->persisted.membershipAdded;
        if (result->persisted.created) ++imported;
        else ++reused;
      } else {
        item["status"] = "failed";
        item["displayName"] = core::pathToPortableUtf8(
            core::pathFromPortableUtf8(paths[index]).filename());
        item["code"] = failureCodes[index - offset].empty()
                           ? "catalog_write_failed"
                           : failureCodes[index - offset];
        ++failed;
      }
      items.append(std::move(item));
    }
  }

  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["imported"] = Json::UInt64(imported);
  response["reused"] = Json::UInt64(reused);
  response["failed"] = Json::UInt64(failed);
  response["items"] = std::move(items);
  return writeJson(response);
}

std::string LocalService::createDirectoryScanJson(
    std::string_view requestJson) {
  if (!imageDecoder_) {
    throw std::runtime_error("desktop directory scan is unavailable");
  }
  const Json::Value root = parseJson(requestJson, "directory scan request");
  requireObjectMembers(root,
                       {"schemaVersion", "id", "root", "collectionId", "createdAt"},
                       {"schemaVersion", "id", "root", "collectionId", "createdAt"},
                       "directory scan request");
  requireSchemaVersion(root, "directory scan request");
  const std::string id = requiredString(root, "id", "directory scan request");
  core::requireUuidV7(id, "directory scan job ID");
  std::filesystem::path directory = core::pathFromPortableUtf8(
      requiredString(root, "root", "directory scan request"));
  if (!directory.is_absolute()) {
    throw std::invalid_argument("directory scan root must be absolute");
  }
  std::error_code error;
  const auto status = std::filesystem::symlink_status(core::pathForFilesystem(directory), error);
  if (error || !std::filesystem::is_directory(status) ||
      std::filesystem::is_symlink(status)) {
    throw std::invalid_argument(
        "directory scan root must be a non-symlink directory");
  }
  directory = std::filesystem::weakly_canonical(core::pathForFilesystem(directory), error);
  if (error || !directory.is_absolute()) {
    throw std::invalid_argument("directory scan root could not be normalized");
  }
  std::optional<std::string> collectionId;
  if (!root["collectionId"].isNull()) {
    collectionId = requiredString(root, "collectionId", "directory scan request");
    core::requireUuidV7(*collectionId, "collection ID");
    const auto collections = database_.listCollections();
    const bool exists = std::ranges::any_of(
        collections, [&](const catalog::Collection& collection) {
          return collection.uuid == *collectionId;
        });
    if (!exists) throw std::invalid_argument("collection does not exist");
  }
  const std::int64_t createdAt =
      requiredInteger(root, "createdAt", "directory scan request");
  Json::Value payload(Json::objectValue);
  payload["root"] = core::pathToPortableUtf8(directory);
  payload["collectionId"] =
      collectionId ? Json::Value(*collectionId) : Json::Value();
  payload["importedAt"] = Json::Int64(createdAt);
  const std::string normalizedRoot = payload["root"].asString();
  for (const auto status : {catalog::JobStatus::queued,
                            catalog::JobStatus::running,
                            catalog::JobStatus::paused}) {
    for (const auto& active : database_.listJobs(status, 1000)) {
      if (active.type != kDirectoryScanJobType) continue;
      const Json::Value activePayload =
          parseJson(active.payloadJson, "stored directory scan payload");
      const bool sameCollection =
          (activePayload["collectionId"].isNull() && !collectionId) ||
          (collectionId && activePayload["collectionId"].isString() &&
           activePayload["collectionId"].asString() == *collectionId);
      if (activePayload["root"].asString() == normalizedRoot && sameCollection) {
        Json::Value response(Json::objectValue);
        response["job"] = jobJson(active);
        response["reused"] = true;
        return writeJson(envelope(std::move(response)));
      }
    }
  }
  catalog::NewJob job;
  job.uuid = id;
  job.type = std::string(kDirectoryScanJobType);
  job.priority = 0;
  job.total = 0;
  job.payloadVersion = 1;
  job.payloadJson = writeJson(payload);
  job.createdAt = createdAt;
  Json::Value response(Json::objectValue);
  response["job"] = jobJson(database_.createJob(job));
  response["reused"] = false;
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::createThumbnailsJson(
    std::string_view requestJson) {
  if (!thumbnailCache_) throw std::runtime_error("thumbnail cache is unavailable");
  const Json::Value root = parseJson(requestJson, "create thumbnails request");
  requireObjectMembers(root,
                       {"schemaVersion", "id", "imageIds", "priority", "profile", "createdAt"},
                       {"schemaVersion", "id", "imageIds", "createdAt"},
                       "create thumbnails request");
  requireSchemaVersion(root, "create thumbnails request");
  const std::string id = requiredString(root, "id", "create thumbnails request");
  core::requireUuidV7(id, "thumbnail job ID");
  const auto imageIds = stringArray(root, "imageIds", "create thumbnails request");
  if (imageIds.empty() || imageIds.size() > 100) {
    throw std::invalid_argument(
        "create thumbnails request.imageIds must contain 1 to 100 IDs");
  }
  if (root.isMember("priority") &&
      (!root["priority"].isInt() || root["priority"].asInt() < 0 ||
       root["priority"].asInt() > 10)) {
    throw std::invalid_argument(
        "create thumbnails request.priority must be between 0 and 10");
  }
  const int requestedPriority = root.get("priority", 0).asInt();
  if (root.isMember("profile") && !root["profile"].isString()) {
    throw std::invalid_argument("create thumbnails request.profile must be string");
  }
  const auto requestedProfile = thumbnailProfileFromName(
      root.get("profile", "balanced").asString());
  std::set<std::string, std::less<>> activeImageIds;
  std::optional<catalog::Job> existingActiveJob;
  for (const auto status : {catalog::JobStatus::queued,
                            catalog::JobStatus::running,
                            catalog::JobStatus::paused}) {
    for (const auto& active : database_.listJobs(status, 1000)) {
      if (active.type != kThumbnailJobType) continue;
      if (active.priority < requestedPriority) continue;
      if (!existingActiveJob) existingActiveJob = active;
      const Json::Value activePayload =
          parseJson(active.payloadJson, "stored thumbnail job payload");
      if (thumbnailProfileFromName(
              activePayload.get("profile", "balanced").asString()) !=
          requestedProfile) {
        continue;
      }
      for (const auto& value : activePayload["imageIds"]) {
        if (value.isString()) activeImageIds.insert(value.asString());
      }
    }
  }
  std::set<std::string, std::less<>> unique;
  Json::Value payloadIds(Json::arrayValue);
  for (const auto& imageId : imageIds) {
    core::requireUuidV7(imageId, "thumbnail image ID");
    if (!unique.insert(imageId).second || !database_.imageExists(imageId)) {
      throw std::invalid_argument("thumbnail image IDs must exist and be unique");
    }
    if (!activeImageIds.contains(imageId)) payloadIds.append(imageId);
  }
  if (payloadIds.empty()) {
    if (!existingActiveJob) {
      throw std::runtime_error("thumbnail job deduplication is inconsistent");
    }
    Json::Value response(Json::objectValue);
    response["job"] = jobJson(*existingActiveJob);
    return writeJson(envelope(std::move(response)));
  }
  const std::uint64_t queuedCount = payloadIds.size();
  Json::Value payload(Json::objectValue);
  payload["imageIds"] = std::move(payloadIds);
  payload["profile"] = std::string(thumbnailProfileName(requestedProfile));
  catalog::NewJob job;
  job.uuid = id;
  job.type = std::string(kThumbnailJobType);
  job.priority = requestedPriority;
  job.total = queuedCount;
  job.payloadVersion = 1;
  job.payloadJson = writeJson(payload);
  job.createdAt = requiredInteger(root, "createdAt", "create thumbnails request");
  Json::Value response(Json::objectValue);
  response["job"] = jobJson(database_.createJob(job));
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::fetchThumbnailsJson(
    std::string_view requestJson) const {
  if (!thumbnailCache_) throw std::runtime_error("thumbnail cache is unavailable");
  const Json::Value root = parseJson(requestJson, "fetch thumbnails request");
  requireObjectMembers(root, {"schemaVersion", "imageIds", "profile", "encoding"},
                       {"schemaVersion", "imageIds"},
                       "fetch thumbnails request");
  requireSchemaVersion(root, "fetch thumbnails request");
  const auto imageIds = stringArray(root, "imageIds", "fetch thumbnails request");
  if (root.isMember("profile") && !root["profile"].isString()) {
    throw std::invalid_argument("fetch thumbnails request.profile must be string");
  }
  if (root.isMember("encoding") && !root["encoding"].isString()) {
    throw std::invalid_argument("fetch thumbnails request.encoding must be string");
  }
  const std::string encoding = root.get("encoding", "base64").asString();
  if (encoding != "base64" && encoding != "none") {
    throw std::invalid_argument(
        "fetch thumbnails request.encoding must be 'base64' or 'none'");
  }
  const auto profile = thumbnailProfileFromName(
      root.get("profile", "balanced").asString());
  if (imageIds.empty() || imageIds.size() > 24) {
    throw std::invalid_argument(
        "fetch thumbnails request.imageIds must contain 1 to 24 IDs");
  }
  std::set<std::string, std::less<>> unique;
  Json::Value items(Json::arrayValue);
  for (const auto& imageId : imageIds) {
    core::requireUuidV7(imageId, "thumbnail image ID");
    if (!unique.insert(imageId).second) {
      throw std::invalid_argument("thumbnail image IDs must be unique");
    }
    Json::Value item(Json::objectValue);
    item["imageId"] = imageId;
    const auto asset = database_.findDesktopImageAsset(imageId);
    if (encoding == "none") {
      const auto resolved = asset ? thumbnailCache_->resolvePath(*asset, profile) : std::nullopt;
      if (resolved) {
        item["ready"] = true;
        item["mimeType"] = resolved->mimeType;
        item["base64"] = Json::Value();
      } else {
        const auto cached = asset ? thumbnailCache_->read(*asset, profile) : std::nullopt;
        item["ready"] = cached.has_value();
        item["mimeType"] = cached ? Json::Value(cached->mimeType) : Json::Value();
        item["base64"] = Json::Value();
      }
    } else {
      const auto cached = asset ? thumbnailCache_->read(*asset, profile) : std::nullopt;
      item["ready"] = cached.has_value();
      item["mimeType"] = cached ? Json::Value(cached->mimeType) : Json::Value();
      item["base64"] = cached ? Json::Value(base64Encode(cached->bytes))
                              : Json::Value();
    }
    items.append(std::move(item));
  }
  Json::Value response(Json::objectValue);
  response["items"] = std::move(items);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::resolveThumbnailJson(
    std::string_view requestJson) const {
  if (!thumbnailCache_) throw std::runtime_error("thumbnail cache is unavailable");
  const Json::Value root = parseJson(requestJson, "resolve thumbnail request");
  requireObjectMembers(root, {"schemaVersion", "imageId", "profile"},
                       {"schemaVersion", "imageId"},
                       "resolve thumbnail request");
  requireSchemaVersion(root, "resolve thumbnail request");
  const std::string imageId =
      requiredString(root, "imageId", "resolve thumbnail request");
  core::requireUuidV7(imageId, "resolve thumbnail image ID");
  if (root.isMember("profile") && !root["profile"].isString()) {
    throw std::invalid_argument("resolve thumbnail request.profile must be string");
  }
  const auto profile = thumbnailProfileFromName(
      root.get("profile", "balanced").asString());
  const auto asset = database_.findDesktopImageAsset(imageId);
  const auto resolved = asset ? thumbnailCache_->resolvePath(*asset, profile) : std::nullopt;
  Json::Value response(Json::objectValue);
  response["imageId"] = imageId;
  response["ready"] = resolved.has_value();
  response["mimeType"] = resolved ? Json::Value(resolved->mimeType) : Json::Value();
  response["path"] = resolved ? Json::Value(core::pathToPortableUtf8(resolved->path))
                              : Json::Value();
  response["fileSize"] = resolved ? Json::Value(Json::UInt64(resolved->fileSize))
                                  : Json::Value();
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::fetchImagePreviewJson(
    std::string_view requestJson) const {
  if (!thumbnailCache_) throw std::runtime_error("image preview is unavailable");
  const Json::Value root = parseJson(requestJson, "image preview request");
  requireObjectMembers(root, {"schemaVersion", "imageId"},
                       {"schemaVersion", "imageId"},
                       "image preview request");
  requireSchemaVersion(root, "image preview request");
  const std::string imageId =
      requiredString(root, "imageId", "image preview request");
  core::requireUuidV7(imageId, "image preview image ID");
  const auto asset = database_.findDesktopImageAsset(imageId);
  if (!asset || !desktopAssetMatchesCurrentFile(*asset)) {
    throw std::invalid_argument("image preview source is unavailable");
  }
  const auto preview = thumbnailCache_->renderPreview(*asset);
  Json::Value response(Json::objectValue);
  response["imageId"] = imageId;
  response["mimeType"] = preview.mimeType;
  response["base64"] = base64Encode(preview.bytes);
  response["width"] = preview.width;
  response["height"] = preview.height;
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::resolveImageOriginalJson(
    std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "image original request");
  requireObjectMembers(root, {"schemaVersion", "imageId"},
                       {"schemaVersion", "imageId"},
                       "image original request");
  requireSchemaVersion(root, "image original request");
  const std::string imageId =
      requiredString(root, "imageId", "image original request");
  core::requireUuidV7(imageId, "image original image ID");
  const auto asset = database_.findDesktopImageAsset(imageId);
  if (!asset || !desktopAssetMatchesCurrentFile(*asset)) {
    throw std::invalid_argument("image original source is unavailable");
  }
  Json::Value response(Json::objectValue);
  response["imageId"] = imageId;
  response["path"] = core::pathToPortableUtf8(asset->normalizedPath);
  response["fileSize"] = Json::UInt64(asset->fileSize.value_or(0));
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::checkImageAvailabilityJson(
    std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "image availability request");
  requireObjectMembers(root, {"schemaVersion", "imageIds"},
                       {"schemaVersion", "imageIds"},
                       "image availability request");
  requireSchemaVersion(root, "image availability request");
  const auto imageIds =
      stringArray(root, "imageIds", "image availability request");
  if (imageIds.empty() || imageIds.size() > 100) {
    throw std::invalid_argument(
        "image availability request.imageIds must contain 1 to 100 IDs");
  }
  const std::int64_t updatedAt =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count();
  std::unordered_set<std::string> unique;
  unique.reserve(imageIds.size());
  Json::Value items(Json::arrayValue);
  for (const auto& imageId : imageIds) {
    core::requireUuidV7(imageId, "image availability ID");
    if (!unique.insert(imageId).second) {
      throw std::invalid_argument("image availability IDs must be unique");
    }
    const auto asset = database_.findDesktopImageAsset(imageId);
    if (!asset) continue;
    std::error_code statusError;
    const auto status =
        std::filesystem::status(core::pathForFilesystem(asset->normalizedPath), statusError);
    std::string availability = "missing";
    if (!statusError && std::filesystem::is_regular_file(status)) {
      availability = "available";
    } else if (statusError == std::errc::permission_denied) {
      availability = "permission_denied";
    }
    database_.updateDesktopImageAvailability(imageId, availability, updatedAt);
    Json::Value item(Json::objectValue);
    item["imageId"] = imageId;
    item["availability"] = availability;
    items.append(std::move(item));
  }
  Json::Value response(Json::objectValue);
  response["items"] = std::move(items);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::applyManualTagsJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "manual tags request");
  requireObjectMembers(root,
                       {"schemaVersion", "imageIds", "tagIds", "operation", "updatedAt"},
                       {"schemaVersion", "imageIds", "tagIds", "operation", "updatedAt"},
                       "manual tags request");
  requireSchemaVersion(root, "manual tags request");
  catalog::ManualTagBatch batch;
  batch.imageUuids = stringArray(root, "imageIds", "manual tags request");
  batch.tagUuids = stringArray(root, "tagIds", "manual tags request");
  if (batch.imageUuids.empty() || batch.imageUuids.size() > 500) {
    throw std::invalid_argument(
        "manual tags request.imageIds must contain 1 to 500 IDs");
  }
  if (batch.tagUuids.empty() || batch.tagUuids.size() > 100) {
    throw std::invalid_argument(
        "manual tags request.tagIds must contain 1 to 100 IDs");
  }
  if (batch.imageUuids.size() * batch.tagUuids.size() > 5000) {
    throw std::invalid_argument(
        "manual tags request pairCount (imageIds x tagIds) must not exceed 5000");
  }
  const std::string operation = requiredString(root, "operation", "manual tags request");
  if (operation == "accept") {
    batch.decision = catalog::ManualTagDecision::accepted;
  } else if (operation == "reject") {
    batch.decision = catalog::ManualTagDecision::rejected;
  } else if (operation == "removeManualDecision") {
    batch.decision = catalog::ManualTagDecision::remove;
  } else {
    throw std::invalid_argument("manual tags operation is invalid");
  }
  batch.updatedAt = requiredInteger(root, "updatedAt", "manual tags request");
  const auto result = database_.applyManualTagBatch(batch);
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["imageCount"] = Json::UInt64(result.imageCount);
  response["tagCount"] = Json::UInt64(result.tagCount);
  response["pairCount"] = Json::UInt64(result.pairCount);
  return writeJson(response);
}

}  // namespace tagger::service
