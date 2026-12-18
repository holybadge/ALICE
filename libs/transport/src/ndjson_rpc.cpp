#include "tagger/transport/ndjson_rpc.hpp"

#include <json/json.h>

#include <condition_variable>
#include <deque>
#include <istream>
#include <memory>
#include <mutex>
#include <thread>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include "tagger/core/uuid.hpp"

namespace tagger::transport {
namespace {

Json::Value parseJson(std::string_view json, std::string_view role) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["rejectDupKeys"] = true;
  builder["failIfExtra"] = true;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value root;
  std::string errors;
  if (!reader->parse(json.data(), json.data() + json.size(), &root, &errors)) {
    throw std::invalid_argument(std::string(role) + " is invalid JSON");
  }
  return root;
}

std::string writeJson(const Json::Value& value) {
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  builder["commentStyle"] = "None";
  return Json::writeString(builder, value);
}

void requireMembers(const Json::Value& object) {
  if (!object.isObject()) {
    throw std::invalid_argument("request frame must be an object");
  }
  static const std::set<std::string, std::less<>> allowed = {
      "v", "id", "method", "params"};
  for (const auto& name : object.getMemberNames()) {
    if (!allowed.contains(name)) {
      throw std::invalid_argument("request frame has an unknown field");
    }
  }
  for (const char* required : {"v", "id", "method", "params"}) {
    if (!object.isMember(required)) {
      throw std::invalid_argument("request frame is missing a required field");
    }
  }
}

std::string errorResponse(const Json::Value& id, std::string_view code,
                          std::string_view message, bool retryable = false) {
  Json::Value root(Json::objectValue);
  root["v"] = kNdjsonRpcVersion;
  root["id"] = id;
  root["ok"] = false;
  Json::Value error(Json::objectValue);
  error["code"] = std::string(code);
  error["message"] = std::string(message);
  error["retryable"] = retryable;
  root["error"] = std::move(error);
  return writeJson(root);
}

std::string successResponse(std::string_view id, std::string_view resultJson) {
  Json::Value root(Json::objectValue);
  root["v"] = kNdjsonRpcVersion;
  root["id"] = std::string(id);
  root["ok"] = true;
  root["result"] = parseJson(resultJson, "service result");
  return writeJson(root);
}

std::string dispatchMethod(service::LocalService& service,
                           std::string_view method,
                           const Json::Value& params,
                           std::string_view paramsJson) {
  const auto requireEmptyParams = [&params] {
    if (!params.empty()) {
      throw std::invalid_argument("method does not accept parameters");
    }
  };
  if (method == "health") {
    requireEmptyParams();
    return service.healthJson();
  }
  if (method == "inference.windowsMl.status") {
    requireEmptyParams();
    return service.windowsMlStatusJson();
  }
  if (method == "inference.windowsMl.installProviders") {
    requireEmptyParams();
    return service.installWindowsMlProvidersJson();
  }
  if (method == "catalog.backup") {
    return service.backupCatalogJson(paramsJson);
  }
  if (method == "catalog.relinkPrefix") {
    return service.relinkPathPrefixJson(paramsJson);
  }
  if (method == "embeddings.models.list") {
    requireEmptyParams();
    return service.listEmbeddingModelsJson();
  }
  if (method == "embeddings.models.install") {
    return service.installEmbeddingModelJson(paramsJson);
  }
  if (method == "embeddings.upsert") {
    return service.upsertEmbeddingsJson(paramsJson);
  }
  if (method == "embeddings.missing") {
    return service.listMissingEmbeddingsJson(paramsJson);
  }
  if (method == "embeddings.deleteModel") {
    return service.deleteModelEmbeddingsJson(paramsJson);
  }
  if (method == "embeddings.search") {
    return service.searchSemanticEmbeddingsJson(paramsJson);
  }
  if (method == "embeddings.clusters") {
    return service.findSemanticClustersJson(paramsJson);
  }
  if (method == "embeddings.index") {
    return service.createEmbeddingIndexJobJson(paramsJson);
  }
  if (method == "models.list") {
    requireEmptyParams();
    return service.listModelsJson();
  }
  if (method == "models.install") return service.createModelInstallJobJson(paramsJson);
  if (method == "inference.create") {
    return service.createInferenceJobJson(paramsJson);
  }
  if (method == "collections.create") {
    return service.createCollectionJson(paramsJson);
  }
  if (method == "collections.rename") {
    return service.renameCollectionJson(paramsJson);
  }
  if (method == "collections.cover.set") {
    return service.setCollectionCoverJson(paramsJson);
  }
  if (method == "collections.delete") {
    return service.deleteCollectionJson(paramsJson);
  }
  if (method == "collections.images.remove") {
    return service.removeCollectionImagesJson(paramsJson);
  }
  if (method == "collections.images.add") {
    return service.addCollectionImagesJson(paramsJson);
  }
  if (method == "images.deleteOriginals") {
    return service.deleteOriginalImagesJson(paramsJson);
  }
  if (method == "images.removeFromIndex") {
    return service.removeImagesFromIndexJson(paramsJson);
  }
  if (method == "images.files.copy") {
    return service.copyOriginalImagesJson(paramsJson);
  }
  if (method == "collections.list") {
    requireEmptyParams();
    return service.listCollectionsJson();
  }
  if (method == "savedQueries.create") {
    return service.createSavedQueryJson(paramsJson);
  }
  if (method == "savedQueries.list") {
    requireEmptyParams();
    return service.listSavedQueriesJson();
  }
  if (method == "savedQueries.rename") {
    return service.renameSavedQueryJson(paramsJson);
  }
  if (method == "savedQueries.delete") {
    return service.deleteSavedQueryJson(paramsJson);
  }
  if (method == "images.query") return service.queryImagesJson(paramsJson);
  if (method == "images.summaries") return service.imageSummariesJson(paramsJson);
  if (method == "images.attributes.update") {
    return service.updateImageUserAttributesJson(paramsJson);
  }
  if (method == "tags.search") return service.searchTagsJson(paramsJson);
  if (method == "images.tags.get") return service.getImageTagsJson(paramsJson);
  if (method == "images.tags.batchGet") {
    return service.getImageTagsBatchJson(paramsJson);
  }
  if (method == "images.generationMetadata.get") {
    return service.getImageGenerationMetadataJson(paramsJson);
  }
  if (method == "tags.sidecar.export") {
    return service.exportTagSidecarsJson(paramsJson);
  }
  if (method == "tags.sidecar.import") {
    return service.importTagSidecarsJson(paramsJson);
  }
  if (method == "images.importFiles") {
    return service.importDesktopImagesJson(paramsJson);
  }
  if (method == "directories.scan") {
    return service.createDirectoryScanJson(paramsJson);
  }
  if (method == "thumbnails.create") {
    return service.createThumbnailsJson(paramsJson);
  }
  if (method == "thumbnails.fetch") {
    return service.fetchThumbnailsJson(paramsJson);
  }
  if (method == "thumbnails.resolve") {
    return service.resolveThumbnailJson(paramsJson);
  }
  if (method == "images.preview.fetch") {
    return service.fetchImagePreviewJson(paramsJson);
  }
  if (method == "images.original.resolve") {
    return service.resolveImageOriginalJson(paramsJson);
  }
  if (method == "images.availability.check") {
    return service.checkImageAvailabilityJson(paramsJson);
  }
  if (method == "images.tags.manual") {
    return service.applyManualTagsJson(paramsJson);
  }
  if (method == "duplicates.create") {
    return service.createDuplicateGroupJson(paramsJson);
  }
  if (method == "duplicates.similar") {
    return service.searchFingerprintsJson(paramsJson);
  }
  if (method == "duplicates.list") {
    return service.listDuplicateGroupsJson(paramsJson);
  }
  if (method == "duplicates.review") {
    return service.reviewDuplicateGroupJson(paramsJson);
  }
  if (method == "duplicates.excludePair") {
    return service.excludeDuplicatePairJson(paramsJson);
  }
  if (method == "duplicates.detect") {
    return service.createDuplicateDetectionJobJson(paramsJson);
  }
  if (method == "jobs.create") return service.createJobJson(paramsJson);
  if (method == "jobs.list") return service.listJobsJson(paramsJson);
  if (method == "jobs.claim") return service.claimNextJobJson(paramsJson);
  if (method == "jobs.update") return service.updateJobJson(paramsJson);
  throw std::domain_error("method_not_found");
}

}  // namespace

NdjsonRpcDispatcher::NdjsonRpcDispatcher(service::LocalService& service,
                                         std::size_t maximumFrameBytes)
    : service_(service), maximumFrameBytes_(maximumFrameBytes) {
  if (maximumFrameBytes_ == 0) {
    throw std::invalid_argument("maximum frame size must be positive");
  }
}

struct NdjsonRpcDispatcher::WindowsMlQueue {
  std::mutex mutex;
  std::condition_variable_any ready;
  std::deque<std::string> frames;
};

void NdjsonRpcDispatcher::dispatchStream(
    std::istream& input, const std::function<void(std::string_view)>& respond,
    const std::function<void()>& notifyWorkers) const {
  // Only catalog operations can leave the reader thread. They never touch the
  // service's SQLite connection and must stay ordered with respect to each other.
  WindowsMlQueue queue;
  std::jthread worker([&](std::stop_token stop) {
    for (;;) {
      std::unique_lock lock(queue.mutex);
      queue.ready.wait(lock, stop, [&] { return !queue.frames.empty(); });
      if (queue.frames.empty()) return;
      auto frame = std::move(queue.frames.front());
      queue.frames.pop_front();
      lock.unlock();
      respond(dispatchLine(frame));
    }
  });
  std::string line;
  while (std::getline(input, line)) {
    const auto response = dispatchFrame(line, &queue);
    if (response.empty()) continue;  // The catalog worker owns the reply.
    respond(response);
    notifyWorkers();
  }
}

std::string NdjsonRpcDispatcher::dispatchLine(std::string_view line) const {
  return dispatchFrame(line, nullptr);
}

std::string NdjsonRpcDispatcher::dispatchFrame(std::string_view line,
                                               WindowsMlQueue* queue) const {
  Json::Value responseId;
  if (line.empty()) {
    return errorResponse(responseId, "invalid_request",
                         "request frame must not be blank");
  }
  if (line.size() > maximumFrameBytes_) {
    return errorResponse(responseId, "frame_too_large",
                         "request frame exceeds the maximum size");
  }

  Json::Value root;
  try {
    root = parseJson(line, "request frame");
    if (root.isObject() && root.isMember("id") && root["id"].isString() &&
        core::isUuidV7(root["id"].asString())) {
      responseId = root["id"];
    }
    requireMembers(root);
    if (!root["v"].isInt() || root["v"].asInt() != kNdjsonRpcVersion) {
      throw std::invalid_argument("unsupported protocol version");
    }
    if (!root["id"].isString() || !core::isUuidV7(root["id"].asString())) {
      responseId = Json::Value();
      throw std::invalid_argument("request id must be an RFC 9562 UUIDv7");
    }
    if (!root["method"].isString() || root["method"].asString().empty()) {
      throw std::invalid_argument("request method must be a non-empty string");
    }
    if (!root["params"].isObject()) {
      return errorResponse(responseId, "invalid_params",
                           "request params must be an object");
    }

    const auto method = root["method"].asString();
    if (queue && (method == "inference.windowsMl.installProviders" ||
                  method == "inference.windowsMl.status")) {
      std::lock_guard lock(queue->mutex);
      if (queue->frames.size() >= 16) {
        return errorResponse(responseId, "service_error", "Windows ML queue is full");
      }
      queue->frames.emplace_back(line);
      queue->ready.notify_one();
      return {};
    }
    const std::string paramsJson = writeJson(root["params"]);
    try {
      return successResponse(
          root["id"].asString(),
          dispatchMethod(service_, method, root["params"], paramsJson));
    } catch (const service::SeedNotIndexed&) {
      return errorResponse(responseId, "seed_not_indexed",
                           "reference image is not indexed for this model");
    } catch (const catalog::SemanticClusterScopeTooLarge& error) {
      return errorResponse(responseId, "cluster_scope_too_large", error.what());
    } catch (const std::domain_error& error) {
      if (std::string_view(error.what()) == "method_not_found") {
        return errorResponse(responseId, "method_not_found",
                             "requested method is not supported");
      }
      return errorResponse(responseId, "service_error",
                           "request could not be completed");
    } catch (const std::invalid_argument&) {
      return errorResponse(responseId, "invalid_params",
                           "request parameters are invalid");
    } catch (const std::exception&) {
      return errorResponse(responseId, "service_error",
                           "request could not be completed");
    }
  } catch (const std::invalid_argument& error) {
    return errorResponse(responseId, "invalid_request", error.what());
  } catch (const std::exception&) {
    return errorResponse(responseId, "invalid_request",
                         "request frame is invalid");
  }
}

std::string serializeEventFrame(std::string_view event,
                                std::string_view dataJson) {
  if (event.empty()) throw std::invalid_argument("event name must not be empty");
  Json::Value data = parseJson(dataJson, "event data");
  if (!data.isObject()) {
    throw std::invalid_argument("event data must be an object");
  }
  Json::Value root(Json::objectValue);
  root["v"] = kNdjsonRpcVersion;
  root["event"] = std::string(event);
  root["data"] = std::move(data);
  return writeJson(root);
}

}  // namespace tagger::transport
