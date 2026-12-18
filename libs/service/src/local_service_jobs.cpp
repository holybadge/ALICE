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

std::string LocalService::createDuplicateGroupJson(
    std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "create duplicate group request");
  requireObjectMembers(
      root,
      {"schemaVersion", "id", "algorithm", "algorithmVersion", "members",
       "canonicalImageId", "createdAt"},
      {"schemaVersion", "id", "algorithm", "algorithmVersion", "members",
       "createdAt"},
      "create duplicate group request");
  requireSchemaVersion(root, "create duplicate group request");
  if (!root["algorithmVersion"].isInt() || !root["members"].isArray()) {
    throw std::invalid_argument(
        "duplicate algorithmVersion must be integer and members must be array");
  }
  catalog::NewDuplicateGroup group;
  group.uuid = requiredString(root, "id", "create duplicate group request");
  group.algorithm =
      requiredString(root, "algorithm", "create duplicate group request");
  group.algorithmVersion = root["algorithmVersion"].asInt();
  group.createdAt =
      requiredInteger(root, "createdAt", "create duplicate group request");
  if (root.isMember("canonicalImageId") && !root["canonicalImageId"].isNull()) {
    group.canonicalImageUuid = requiredString(
        root, "canonicalImageId", "create duplicate group request");
  }
  for (const auto& value : root["members"]) {
    requireObjectMembers(value, {"imageId", "distance"}, {"imageId"},
                         "duplicate group member");
    catalog::DuplicateImageMatch member;
    member.imageUuid = requiredString(value, "imageId", "duplicate group member");
    if (value.isMember("distance") && !value["distance"].isNull()) {
      if (!value["distance"].isNumeric()) {
        throw std::invalid_argument("duplicate member distance must be numeric");
      }
      member.distance = value["distance"].asDouble();
    }
    group.members.push_back(std::move(member));
  }
  Json::Value response(Json::objectValue);
  response["duplicateGroup"] =
      duplicateGroupJson(database_.createDuplicateGroup(group));
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::searchFingerprintsJson(std::string_view requestJson) const {
  const auto root = parseJson(requestJson, "fingerprint search");
  requireObjectMembers(root, {"schemaVersion", "imageId", "limit"},
                       {"schemaVersion", "imageId", "limit"}, "fingerprint search");
  requireSchemaVersion(root, "fingerprint search");
  const auto imageId = requiredString(root, "imageId", "fingerprint search");
  const auto limit = requiredUnsigned(root, "limit", "fingerprint search");
  if (limit < 1 || limit > 100) {
    throw std::invalid_argument("fingerprint search limit must be within [1, 100]");
  }
  const auto result = database_.searchFingerprints(
      imageId, kDuplicateFingerprintVersion, static_cast<std::size_t>(limit));
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["referenceIndexed"] = result.referenceIndexed;
  response["compared"] = Json::UInt64(result.compared);
  response["hits"] = Json::arrayValue;
  if (!result.hits.empty()) {
    std::vector<std::string> ids;
    for (const auto& hit : result.hits) ids.push_back(hit.imageUuid);
    const auto images = database_.findImageSummaries(ids);
    for (std::size_t i = 0; i < images.size(); ++i) {
      Json::Value hit(Json::objectValue);
      hit["image"] = imageSummaryJson(images[i]);
      hit["sameContentHash"] = result.hits[i].sameContentHash;
      hit["differingBits"] = result.hits[i].differingBits;
      response["hits"].append(std::move(hit));
    }
  }
  return writeJson(response);
}

std::string LocalService::listDuplicateGroupsJson(
    std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "list duplicate groups request");
  requireObjectMembers(root, {"schemaVersion", "status", "limit"},
                       {"schemaVersion", "limit"},
                       "list duplicate groups request");
  requireSchemaVersion(root, "list duplicate groups request");
  std::optional<catalog::DuplicateGroupStatus> status;
  if (root.isMember("status") && !root["status"].isNull()) {
    status = parseDuplicateStatus(requiredString(
        root, "status", "list duplicate groups request"));
  }
  const std::uint64_t limit =
      requiredUnsigned(root, "limit", "list duplicate groups request");
  if (limit > std::numeric_limits<std::size_t>::max()) {
    throw std::invalid_argument("duplicate group list limit is too large");
  }
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  Json::Value groups(Json::arrayValue);
  for (const auto& group : database_.listDuplicateGroups(
           status, static_cast<std::size_t>(limit))) {
    groups.append(duplicateGroupJson(group));
  }
  response["duplicateGroups"] = std::move(groups);
  return writeJson(response);
}

std::string LocalService::reviewDuplicateGroupJson(
    std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "review duplicate group request");
  requireObjectMembers(root,
                       {"schemaVersion", "id", "status", "canonicalImageId", "updatedAt"},
                       {"schemaVersion", "id", "status", "updatedAt"},
                       "review duplicate group request");
  requireSchemaVersion(root, "review duplicate group request");
  const std::string id =
      requiredString(root, "id", "review duplicate group request");
  const auto status = parseDuplicateStatus(
      requiredString(root, "status", "review duplicate group request"));
  std::optional<std::string> canonical;
  if (root.isMember("canonicalImageId") && !root["canonicalImageId"].isNull()) {
    canonical = requiredString(
        root, "canonicalImageId", "review duplicate group request");
  }
  database_.reviewDuplicateGroup(
      id, status,
      canonical ? std::optional<std::string_view>(*canonical) : std::nullopt,
      requiredInteger(root, "updatedAt", "review duplicate group request"));
  const auto group = database_.findDuplicateGroup(id);
  if (!group) throw std::runtime_error("reviewed duplicate group disappeared");
  Json::Value response(Json::objectValue);
  response["duplicateGroup"] = duplicateGroupJson(*group);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::excludeDuplicatePairJson(
    std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "exclude duplicate pair request");
  requireObjectMembers(root, {"schemaVersion", "imageIdA", "imageIdB", "createdAt"},
                       {"schemaVersion", "imageIdA", "imageIdB", "createdAt"},
                       "exclude duplicate pair request");
  requireSchemaVersion(root, "exclude duplicate pair request");
  const std::string imageA =
      requiredString(root, "imageIdA", "exclude duplicate pair request");
  const std::string imageB =
      requiredString(root, "imageIdB", "exclude duplicate pair request");
  database_.excludeDuplicatePair(
      imageA, imageB,
      requiredInteger(root, "createdAt", "exclude duplicate pair request"));
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["excluded"] = true;
  return writeJson(response);
}

std::string LocalService::createDuplicateDetectionJobJson(
    std::string_view requestJson) {
  if (!imageDecoder_) {
    throw std::runtime_error("duplicate detection is unavailable");
  }
  const Json::Value root = parseJson(requestJson, "duplicate detection request");
  requireObjectMembers(root, {"schemaVersion", "id", "imageIds", "standard", "createdAt"},
                       {"schemaVersion", "id", "imageIds", "createdAt"},
                       "duplicate detection request");
  requireSchemaVersion(root, "duplicate detection request");
  const std::string id = requiredString(root, "id", "duplicate detection request");
  core::requireUuidV7(id, "duplicate detection job ID");
  const auto imageIds = stringArray(root, "imageIds", "duplicate detection request");
  const std::string standard = root.isMember("standard")
      ? requiredString(root, "standard", "duplicate detection request")
      : "strict";
  if (standard != "strict" && standard != "variants") {
    throw std::invalid_argument(
        "duplicate detection standard must be strict or variants");
  }
  if (imageIds.size() < 2 || imageIds.size() > 10000) {
    throw std::invalid_argument(
        "duplicate detection request.imageIds must contain 2 to 10000 IDs");
  }
  std::set<std::string, std::less<>> unique;
  for (const auto& imageId : imageIds) {
    core::requireUuidV7(imageId, "duplicate detection image ID");
    if (!unique.insert(imageId).second || !database_.imageExists(imageId)) {
      throw std::invalid_argument(
          "duplicate detection image IDs must exist and be unique");
    }
  }
  for (const auto status : {catalog::JobStatus::queued,
                            catalog::JobStatus::running,
                            catalog::JobStatus::paused}) {
    for (const auto& active : database_.listJobs(status, 1000)) {
      if (active.type != kDuplicateDetectionJobType) continue;
      const Json::Value payload =
          parseJson(active.payloadJson, "stored duplicate detection payload");
      for (const auto& value : payload["imageIds"]) {
        if (value.isString() && unique.contains(value.asString())) {
          throw std::invalid_argument(
              "an active duplicate detection job already contains an image");
        }
      }
    }
  }
  Json::Value payload(Json::objectValue);
  payload["imageIds"] = Json::arrayValue;
  for (const auto& imageId : imageIds) payload["imageIds"].append(imageId);
  payload["standard"] = standard;
  catalog::NewJob job;
  job.uuid = id;
  job.type = std::string(kDuplicateDetectionJobType);
  job.total = imageIds.size();
  job.payloadVersion = 1;
  job.payloadJson = writeJson(payload);
  job.createdAt = requiredInteger(root, "createdAt", "duplicate detection request");
  Json::Value response(Json::objectValue);
  response["job"] = jobJson(database_.createJob(job));
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::createJobJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "create job request");
  requireObjectMembers(root,
                       {"schemaVersion", "id", "type", "priority", "total",
                        "payloadVersion", "payload", "createdAt"},
                       {"schemaVersion", "id", "type", "priority", "total",
                        "payloadVersion", "payload", "createdAt"},
                       "create job request");
  requireSchemaVersion(root, "create job request");
  if (!root["priority"].isInt() || !root["payloadVersion"].isInt()) {
    throw std::invalid_argument("job priority and payloadVersion must be integers");
  }
  catalog::NewJob job;
  job.uuid = requiredString(root, "id", "create job request");
  job.type = requiredString(root, "type", "create job request");
  if (job.type == kDirectoryScanJobType || job.type == kThumbnailJobType ||
      job.type == "inference" || job.type == kModelInstallJobType) {
    throw std::invalid_argument(
        "reserved jobs must use their dedicated service method");
  }
  job.priority = root["priority"].asInt();
  job.total = requiredUnsigned(root, "total", "create job request");
  job.payloadVersion = root["payloadVersion"].asInt();
  job.payloadJson = writeJson(root["payload"]);
  job.createdAt = requiredInteger(root, "createdAt", "create job request");
  Json::Value response(Json::objectValue);
  response["job"] = jobJson(database_.createJob(job));
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::getJobJson(std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "get job request");
  requireObjectMembers(root, {"schemaVersion", "id"}, {"schemaVersion", "id"},
                       "get job request");
  requireSchemaVersion(root, "get job request");
  const std::string id = requiredString(root, "id", "get job request");
  const auto job = database_.findJob(id);
  if (!job) {
    throw std::out_of_range("job was not found");
  }
  Json::Value response(Json::objectValue);
  response["job"] = jobJson(*job);
  return writeJson(envelope(std::move(response)));
}

std::string LocalService::listJobsJson(std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "list jobs request");
  requireObjectMembers(root, {"schemaVersion", "status", "limit"},
                       {"schemaVersion", "limit"}, "list jobs request");
  requireSchemaVersion(root, "list jobs request");
  std::optional<catalog::JobStatus> status;
  if (root.isMember("status") && !root["status"].isNull()) {
    status = parseJobStatus(requiredString(root, "status", "list jobs request"));
  }
  const std::uint64_t limit = requiredUnsigned(root, "limit", "list jobs request");
  if (limit > std::numeric_limits<std::size_t>::max()) {
    throw std::invalid_argument("list jobs request.limit is too large");
  }
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  Json::Value jobs(Json::arrayValue);
  for (const auto& job : database_.listJobs(status, static_cast<std::size_t>(limit))) {
    jobs.append(jobJson(job));
  }
  response["jobs"] = std::move(jobs);
  return writeJson(response);
}

std::string LocalService::claimNextJobJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "claim job request");
  requireObjectMembers(root, {"schemaVersion", "startedAt"},
                       {"schemaVersion", "startedAt"}, "claim job request");
  requireSchemaVersion(root, "claim job request");
  const auto job = database_.claimNextJob(
      requiredInteger(root, "startedAt", "claim job request"));
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["job"] = job ? jobJson(*job) : Json::Value();
  return writeJson(response);
}

std::string LocalService::updateJobJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "update job request");
  requireObjectMembers(root,
                       {"schemaVersion", "id", "action", "at", "completed", "total",
                        "errorCode", "errorMessage"},
                       {"schemaVersion", "id", "action", "at"},
                       "update job request");
  requireSchemaVersion(root, "update job request");
  const std::string id = requiredString(root, "id", "update job request");
  const std::string action = requiredString(root, "action", "update job request");
  const std::int64_t at = requiredInteger(root, "at", "update job request");
  const auto existing = database_.findJob(id);
  if (!existing) throw std::out_of_range("update job request job was not found");
  const auto inferenceExecution = existing->type == "inference"
      ? database_.findInferenceExecutionByUuid(id)
      : std::nullopt;
  const bool reservedWorkerJob =
      existing->type == kDirectoryScanJobType ||
      existing->type == kThumbnailJobType ||
      existing->type == "inference" || existing->type == kModelInstallJobType;
  const auto rejectUnexpected = [&](std::initializer_list<std::string_view> actionFields) {
    std::set<std::string, std::less<>> allowed = {"schemaVersion", "id", "action", "at"};
    for (const auto field : actionFields) allowed.emplace(field);
    for (const std::string& field : root.getMemberNames()) {
      if (!allowed.contains(field)) {
        throw std::invalid_argument("update job action has unexpected field: " + field);
      }
    }
  };
  if (action == "progress") {
    rejectUnexpected({"completed", "total"});
    if (reservedWorkerJob) {
      throw std::invalid_argument(
          "worker-owned job progress cannot be updated through the service");
    }
    if (!root.isMember("completed") || !root.isMember("total")) {
      throw std::invalid_argument("progress action requires completed and total");
    }
    database_.updateJobProgress(id, requiredUnsigned(root, "completed", "update job request"),
                                requiredUnsigned(root, "total", "update job request"), at);
  } else if (action == "pause") {
    rejectUnexpected({});
    if (inferenceExecution) {
      database_.pauseCatalogInferenceExecution(id, at);
    } else {
      database_.pauseJob(id, at);
    }
  } else if (action == "resume") {
    rejectUnexpected({});
    if (inferenceExecution) {
      database_.resumeCatalogInferenceExecution(id, at);
    } else {
      database_.resumeJob(id, at);
    }
  } else if (action == "cancel") {
    rejectUnexpected({});
    if (inferenceExecution) {
      std::lock_guard lock(modelRegistryMutex_);
      if (inferenceExecution->ownerId == "catalog-loopback" && inferenceAdapter_) {
        static_cast<void>(inferenceAdapter_->cancel(id, at));
      } else {
        static_cast<void>(database_.cancelCatalogInferenceExecution(
            inferenceExecution->ownerId, inferenceExecution->requestUuid, at));
      }
    } else {
      database_.cancelJob(id, at);
    }
  } else if (action == "succeed") {
    rejectUnexpected({});
    if (reservedWorkerJob) {
      throw std::invalid_argument(
          "worker-owned jobs cannot be succeeded through the service");
    }
    database_.succeedJob(id, at);
  } else if (action == "fail") {
    rejectUnexpected({"errorCode", "errorMessage"});
    if (reservedWorkerJob) {
      throw std::invalid_argument(
          "worker-owned jobs cannot be failed through the service");
    }
    if (!root.isMember("errorCode") || !root.isMember("errorMessage")) {
      throw std::invalid_argument("fail action requires errorCode and errorMessage");
    }
    database_.failJob(id, requiredString(root, "errorCode", "update job request"),
                      requiredString(root, "errorMessage", "update job request"), at);
  } else if (action == "retry") {
    rejectUnexpected({});
    if (inferenceExecution) {
      database_.retryCatalogInferenceExecution(id, at);
    } else if (existing->type == "inference") {
      database_.retryJobFromProgress(id, at);
    } else {
      database_.retryJob(id, at);
    }
  } else {
    throw std::invalid_argument("update job action is invalid");
  }
  const auto job = database_.findJob(id);
  if (!job) throw std::runtime_error("updated job disappeared");
  Json::Value response(Json::objectValue);
  response["job"] = jobJson(*job);
  return writeJson(envelope(std::move(response)));
}


}  // namespace tagger::service
