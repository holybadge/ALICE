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
using namespace detail;

std::string LocalService::createCollectionJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "create collection request");
  requireObjectMembers(root, {"schemaVersion", "id", "name", "createdAt"},
                       {"schemaVersion", "id", "name", "createdAt"},
                       "create collection request");
  requireSchemaVersion(root, "create collection request");
  const std::string id = requiredString(root, "id", "create collection request");
  core::requireUuidV7(id, "collection ID");
  const auto collection = database_.createCollection(
      id, requiredString(root, "name", "create collection request"),
      requiredInteger(root, "createdAt", "create collection request"));
  Json::Value value(Json::objectValue);
  value["id"] = collection.uuid;
  value["name"] = collection.name;
  value["createdAt"] = Json::Int64(collection.createdAt);
  value["updatedAt"] = Json::Int64(collection.updatedAt);
  value["imageCount"] = Json::UInt64(collection.imageCount);
  value["coverImageId"] = collection.coverImageUuid
                                ? Json::Value(*collection.coverImageUuid)
                                : Json::Value(Json::nullValue);
  Json::Value response(Json::objectValue);
  response["collection"] = std::move(value);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::renameCollectionJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "rename collection request");
  requireObjectMembers(root, {"schemaVersion", "id", "name", "updatedAt"},
                       {"schemaVersion", "id", "name", "updatedAt"},
                       "rename collection request");
  requireSchemaVersion(root, "rename collection request");
  const auto collection = database_.renameCollection(
      requiredString(root, "id", "rename collection request"),
      requiredString(root, "name", "rename collection request"),
      requiredInteger(root, "updatedAt", "rename collection request"));
  Json::Value value(Json::objectValue);
  value["id"] = collection.uuid;
  value["name"] = collection.name;
  value["createdAt"] = Json::Int64(collection.createdAt);
  value["updatedAt"] = Json::Int64(collection.updatedAt);
  value["imageCount"] = Json::UInt64(collection.imageCount);
  value["coverImageId"] = collection.coverImageUuid
                                ? Json::Value(*collection.coverImageUuid)
                                : Json::Value(Json::nullValue);
  Json::Value response(Json::objectValue);
  response["collection"] = std::move(value);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::setCollectionCoverJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "set collection cover request");
  requireObjectMembers(root, {"schemaVersion", "id", "imageId", "updatedAt"},
                       {"schemaVersion", "id", "imageId", "updatedAt"},
                       "set collection cover request");
  requireSchemaVersion(root, "set collection cover request");
  const std::string id = requiredString(root, "id", "set collection cover request");
  core::requireUuidV7(id, "collection ID");
  std::optional<std::string> imageId;
  if (!root["imageId"].isNull()) {
    imageId = requiredString(root, "imageId", "set collection cover request");
    core::requireUuidV7(*imageId, "cover image ID");
  }
  const auto collection = database_.setCollectionCover(
      id, imageId ? std::optional<std::string_view>(*imageId) : std::nullopt,
      requiredInteger(root, "updatedAt", "set collection cover request"));
  Json::Value value(Json::objectValue);
  value["id"] = collection.uuid;
  value["name"] = collection.name;
  value["createdAt"] = Json::Int64(collection.createdAt);
  value["updatedAt"] = Json::Int64(collection.updatedAt);
  value["imageCount"] = Json::UInt64(collection.imageCount);
  value["coverImageId"] = collection.coverImageUuid
                                ? Json::Value(*collection.coverImageUuid)
                                : Json::Value(Json::nullValue);
  Json::Value response(Json::objectValue);
  response["collection"] = std::move(value);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::deleteCollectionJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "delete collection request");
  requireObjectMembers(root, {"schemaVersion", "id"},
                       {"schemaVersion", "id"},
                       "delete collection request");
  requireSchemaVersion(root, "delete collection request");
  const std::string id = requiredString(root, "id", "delete collection request");
  core::requireUuidV7(id, "collection ID");
  for (const auto status : {catalog::JobStatus::queued,
                            catalog::JobStatus::running,
                            catalog::JobStatus::paused}) {
    for (const auto& job : database_.listJobs(status, 1000)) {
      if (job.type != kDirectoryScanJobType) continue;
      const Json::Value payload =
          parseJson(job.payloadJson, "stored directory scan job payload");
      if (payload["collectionId"].isString() &&
          payload["collectionId"].asString() == id) {
        throw std::invalid_argument(
            "collection has an active directory scan job");
      }
    }
  }
  Json::Value response(Json::objectValue);
  response["collectionId"] = id;
  const auto deleted = database_.deleteCollection(id);
  response["removedImageCount"] = Json::UInt64(deleted.removedImageCount);
  response["deletedSavedQueryCount"] =
      Json::UInt64(deleted.deletedSavedQueryCount);
  response["deletedImageCount"] = Json::UInt64(deleted.deletedImageCount);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::removeCollectionImagesJson(
    std::string_view requestJson) {
  const Json::Value root =
      parseJson(requestJson, "remove collection images request");
  requireObjectMembers(root, {"schemaVersion", "collectionId", "imageIds"},
                       {"schemaVersion", "collectionId", "imageIds"},
                       "remove collection images request");
  requireSchemaVersion(root, "remove collection images request");
  const std::string collectionId = requiredString(
      root, "collectionId", "remove collection images request");
  core::requireUuidV7(collectionId, "collection ID");
  const auto imageIds =
      stringArray(root, "imageIds", "remove collection images request");
  if (imageIds.empty() || imageIds.size() > 500) {
    throw std::invalid_argument(
        "remove collection images request.imageIds must contain 1 to 500 IDs");
  }
  std::set<std::string, std::less<>> unique;
  for (const auto& imageId : imageIds) {
    core::requireUuidV7(imageId, "image ID");
    if (!unique.insert(imageId).second) {
      throw std::invalid_argument(
          "remove collection images request.imageIds contains a duplicate");
    }
  }
  Json::Value response(Json::objectValue);
  response["collectionId"] = collectionId;
  response["requestedImageCount"] = Json::UInt64(imageIds.size());
  response["removedImageCount"] = Json::UInt64(
      database_.removeImagesFromCollection(collectionId, imageIds));
  response["deletedImageCount"] = Json::UInt64(0);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::addCollectionImagesJson(std::string_view requestJson) {
  const Json::Value root =
      parseJson(requestJson, "add collection images request");
  requireObjectMembers(
      root, {"schemaVersion", "collectionId", "imageIds", "addedAt"},
      {"schemaVersion", "collectionId", "imageIds", "addedAt"},
      "add collection images request");
  requireSchemaVersion(root, "add collection images request");
  const std::string collectionId =
      requiredString(root, "collectionId", "add collection images request");
  core::requireUuidV7(collectionId, "collection ID");
  const auto imageIds =
      stringArray(root, "imageIds", "add collection images request");
  if (imageIds.empty() || imageIds.size() > 500) {
    throw std::invalid_argument(
        "add collection images request.imageIds must contain 1 to 500 IDs");
  }
  std::set<std::string, std::less<>> unique;
  for (const auto& imageId : imageIds) {
    core::requireUuidV7(imageId, "image ID");
    if (!unique.insert(imageId).second) {
      throw std::invalid_argument(
          "add collection images request.imageIds contains a duplicate");
    }
  }
  Json::Value response(Json::objectValue);
  response["collectionId"] = collectionId;
  response["requestedImageCount"] = Json::UInt64(imageIds.size());
  response["addedImageCount"] = Json::UInt64(database_.addImagesToCollection(
      collectionId, imageIds,
      requiredInteger(root, "addedAt", "add collection images request")));
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::deleteOriginalImagesJson(
    std::string_view requestJson) {
  const Json::Value root =
      parseJson(requestJson, "delete original images request");
  requireObjectMembers(root, {"schemaVersion", "imageIds", "confirmation"},
                       {"schemaVersion", "imageIds", "confirmation"},
                       "delete original images request");
  requireSchemaVersion(root, "delete original images request");
  if (requiredString(root, "confirmation", "delete original images request") !=
      "deleteOriginalFiles") {
    throw std::invalid_argument(
        "delete original images request confirmation is invalid");
  }
  const auto imageIds =
      stringArray(root, "imageIds", "delete original images request");
  if (imageIds.empty() || imageIds.size() > 100) {
    throw std::invalid_argument(
        "delete original images request.imageIds must contain 1 to 100 IDs");
  }
  std::set<std::string, std::less<>> requestedIds;
  std::vector<catalog::DesktopImageAssetReference> assets;
  assets.reserve(imageIds.size());
  for (const auto& imageId : imageIds) {
    core::requireUuidV7(imageId, "physical deletion image ID");
    if (!requestedIds.insert(imageId).second) {
      throw std::invalid_argument(
          "delete original images request.imageIds contains a duplicate");
    }
    const auto asset = database_.findDesktopImageAsset(imageId);
    if (!asset || asset->assetCount != 1 || !asset->fileSize ||
        !asset->modifiedAt || !desktopAssetMatchesCurrentFile(*asset)) {
      throw std::invalid_argument(
          "physical deletion requires an unchanged regular desktop file");
    }
    assets.push_back(*asset);
  }

  for (const auto status : {catalog::JobStatus::queued,
                            catalog::JobStatus::running,
                            catalog::JobStatus::paused}) {
    const auto jobs = database_.listJobs(status, 1000);
    if (jobs.size() == 1000) {
      throw std::runtime_error(
          "physical deletion cannot safely inspect all active jobs");
    }
    for (const auto& job : jobs) {
      if (job.type == kDirectoryScanJobType) {
        throw std::invalid_argument(
            "physical deletion is blocked by an active directory scan");
      }
      if (job.type != "inference" && job.type != kThumbnailJobType) continue;
      const Json::Value payload =
          parseJson(job.payloadJson, "stored image job payload");
      if (!payload["imageIds"].isArray()) {
        throw std::runtime_error("stored image job payload is invalid");
      }
      for (const auto& value : payload["imageIds"]) {
        if (value.isString() && requestedIds.contains(value.asString())) {
          throw std::invalid_argument(
              "physical deletion is blocked by an active image job");
        }
      }
    }
  }

  Json::Value failures(Json::arrayValue);
  std::size_t deletedFileCount = 0;
  std::size_t deletedCount = 0;
  for (const auto& asset : assets) {
    std::string failureCode;
    if (!desktopAssetMatchesCurrentFile(asset)) {
      failureCode = "asset_changed";
    } else {
      std::error_code error;
      const bool removed = std::filesystem::remove(core::pathForFilesystem(asset.normalizedPath), error);
      if (error || !removed) {
        failureCode = "file_delete_failed";
      } else {
        ++deletedFileCount;
        try {
          database_.deleteDesktopImageRecord(asset.imageUuid, asset.assetUuid);
          ++deletedCount;
        } catch (const std::exception&) {
          failureCode = "catalog_cleanup_failed";
        }
        if (thumbnailCache_) thumbnailCache_->erase(asset);
      }
    }
    if (!failureCode.empty()) {
      Json::Value failure(Json::objectValue);
      failure["imageId"] = asset.imageUuid;
      failure["code"] = failureCode;
      failures.append(std::move(failure));
    }
  }

  Json::Value response(Json::objectValue);
  response["requestedImageCount"] = Json::UInt64(assets.size());
  response["deletedFileCount"] = Json::UInt64(deletedFileCount);
  response["deletedImageCount"] = Json::UInt64(deletedCount);
  response["failedImageCount"] = Json::UInt64(failures.size());
  response["complete"] = failures.empty();
  response["failures"] = std::move(failures);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::copyOriginalImagesJson(
    std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "copy original images request");
  requireObjectMembers(root, {"schemaVersion", "imageIds", "destination"},
                       {"schemaVersion", "imageIds", "destination"},
                       "copy original images request");
  requireSchemaVersion(root, "copy original images request");
  const auto imageIds =
      stringArray(root, "imageIds", "copy original images request");
  if (imageIds.empty() || imageIds.size() > 500) {
    throw std::invalid_argument(
        "copy original images request.imageIds must contain 1 to 500 IDs");
  }
  std::set<std::string, std::less<>> unique;
  for (const auto& imageId : imageIds) {
    core::requireUuidV7(imageId, "copy original image ID");
    if (!unique.insert(imageId).second) {
      throw std::invalid_argument(
          "copy original images request.imageIds contains a duplicate");
    }
  }
  const std::filesystem::path destination = core::pathFromPortableUtf8(
      requiredString(root, "destination", "copy original images request"));
  std::error_code error;
  const auto destinationStatus = std::filesystem::symlink_status(core::pathForFilesystem(destination), error);
  if (!destination.is_absolute() || error ||
      !std::filesystem::is_directory(destinationStatus) ||
      std::filesystem::is_symlink(destinationStatus)) {
    throw std::invalid_argument(
        "copy original images destination must be an existing absolute directory");
  }
  std::size_t copied = 0;
  std::size_t failed = 0;
  for (const auto& imageId : imageIds) {
    const auto asset = database_.findDesktopImageAsset(imageId);
    if (!asset || !desktopAssetMatchesCurrentFile(*asset)) {
      ++failed;
      continue;
    }
    std::filesystem::path target = destination / asset->normalizedPath.filename();
    const std::filesystem::path stem = target.stem();
    const std::filesystem::path extension = target.extension();
    for (std::size_t suffix = 1; std::filesystem::exists(core::pathForFilesystem(target), error) && !error;
         ++suffix) {
      target = destination /
          (stem.native() + std::filesystem::path(
               " (" + std::to_string(suffix) + ")").native() +
           extension.native());
    }
    error.clear();
    if (std::filesystem::copy_file(core::pathForFilesystem(asset->normalizedPath), core::pathForFilesystem(target),
                                   std::filesystem::copy_options::none, error)) {
      ++copied;
    } else {
      ++failed;
    }
  }
  Json::Value response(Json::objectValue);
  response["requestedImageCount"] = Json::UInt64(imageIds.size());
  response["copiedFileCount"] = Json::UInt64(copied);
  response["failedImageCount"] = Json::UInt64(failed);
  response["complete"] = failed == 0;
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::listCollectionsJson() const {
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  Json::Value collections(Json::arrayValue);
  for (const auto& collection : database_.listCollections()) {
    Json::Value value(Json::objectValue);
    value["id"] = collection.uuid;
    value["name"] = collection.name;
    value["createdAt"] = Json::Int64(collection.createdAt);
    value["updatedAt"] = Json::Int64(collection.updatedAt);
    value["imageCount"] = Json::UInt64(collection.imageCount);
    value["coverImageId"] = collection.coverImageUuid
                                  ? Json::Value(*collection.coverImageUuid)
                                  : Json::Value(Json::nullValue);
    value["hasExplicitCover"] = collection.hasExplicitCover;
    value["automaticCoverImageId"] = collection.automaticCoverImageUuid
                                         ? Json::Value(*collection.automaticCoverImageUuid)
                                         : Json::Value(Json::nullValue);
    collections.append(std::move(value));
  }
  response["collections"] = std::move(collections);
  return writeJson(response);
}

std::string LocalService::createSavedQueryJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "create saved query request");
  requireObjectMembers(
      root, {"schemaVersion", "id", "name", "queryVersion", "query", "createdAt"},
      {"schemaVersion", "id", "name", "queryVersion", "query", "createdAt"},
      "create saved query request");
  requireSchemaVersion(root, "create saved query request");
  const std::string id = requiredString(root, "id", "create saved query request");
  core::requireUuidV7(id, "saved query ID");
  const std::string name = requiredString(root, "name", "create saved query request");
  if (name.size() > 120) {
    throw std::invalid_argument("saved query name is too long");
  }
  if (!root["queryVersion"].isInt() || root["queryVersion"].asInt() != 1) {
    throw std::invalid_argument("saved query version must be 1");
  }
  const Json::Value& query = root["query"];
  requireObjectMembers(query, {"collectionId", "draft"},
                       {"collectionId", "draft"}, "saved query");
  if (!query["collectionId"].isNull()) {
    const std::string collectionId =
        requiredString(query, "collectionId", "saved query");
    core::requireUuidV7(collectionId, "saved query collection ID");
    if (!std::ranges::any_of(database_.listCollections(),
                             [&](const catalog::Collection& collection) {
                               return collection.uuid == collectionId;
                             })) {
      throw std::out_of_range("saved query collection was not found");
    }
  }
  if (!query["draft"].isObject()) {
    throw std::invalid_argument("saved query draft must be an object");
  }
  const std::string queryJson = writeJson(query);
  if (queryJson.size() > 64 * 1024) {
    throw std::invalid_argument("saved query exceeds 64 KiB");
  }
  Json::Value response(Json::objectValue);
  response["savedQuery"] = savedQueryJson(database_.createSavedQuery(
      id, name, 1, queryJson,
      requiredInteger(root, "createdAt", "create saved query request")));
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::listSavedQueriesJson() const {
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  Json::Value items(Json::arrayValue);
  for (const auto& savedQuery : database_.listSavedQueries()) {
    items.append(savedQueryJson(savedQuery));
  }
  response["savedQueries"] = std::move(items);
  return writeJson(response);
}

std::string LocalService::renameSavedQueryJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "rename saved query request");
  requireObjectMembers(root, {"schemaVersion", "id", "name", "updatedAt"},
                       {"schemaVersion", "id", "name", "updatedAt"},
                       "rename saved query request");
  requireSchemaVersion(root, "rename saved query request");
  const std::string name = requiredString(root, "name", "rename saved query request");
  if (name.size() > 120) throw std::invalid_argument("saved query name is too long");
  const std::string id = requiredString(root, "id", "rename saved query request");
  core::requireUuidV7(id, "saved query ID");
  Json::Value response(Json::objectValue);
  response["savedQuery"] = savedQueryJson(database_.renameSavedQuery(
      id, name,
      requiredInteger(root, "updatedAt", "rename saved query request")));
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::deleteSavedQueryJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "delete saved query request");
  requireObjectMembers(root, {"schemaVersion", "id"},
                       {"schemaVersion", "id"},
                       "delete saved query request");
  requireSchemaVersion(root, "delete saved query request");
  const std::string id = requiredString(root, "id", "delete saved query request");
  core::requireUuidV7(id, "saved query ID");
  database_.deleteSavedQuery(id);
  Json::Value response(Json::objectValue);
  response["id"] = id;
  response["deleted"] = true;
  return writeJson(envelope(std::move(response)));
}

}  // namespace tagger::service
