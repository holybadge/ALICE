#include "local_service_internal.hpp"

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/inference/embedding_engine.hpp"
#include "tagger/inference/embedding_model_registry.hpp"
#include "tagger/service/inference_worker.hpp"

#include <json/json.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tagger::service {
using namespace detail;

namespace {

std::int64_t currentUnixMillis() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::vector<float> parseFloatVector(const Json::Value& array,
                                    std::string_view role) {
  if (!array.isArray() || array.empty() || array.size() > 16384) {
    throw std::invalid_argument(std::string(role) +
                                " must be a non-empty array of at most 16384 floats");
  }
  std::vector<float> values;
  values.reserve(array.size());
  for (const auto& entry : array) {
    if (!entry.isNumeric()) {
      throw std::invalid_argument(std::string(role) + " elements must be numeric");
    }
    const double number = entry.asDouble();
    if (!std::isfinite(number)) {
      throw std::invalid_argument(std::string(role) + " elements must be finite");
    }
    values.push_back(static_cast<float>(number));
  }
  return values;
}

std::vector<InstalledEmbeddingModelInfo> resolveInstalledEmbeddingModels(
    const EmbeddingRuntimeHost& host,
    const std::filesystem::path& modelRoot) {
  if (host.listInstalledModels) {
    return host.listInstalledModels();
  }
  if (modelRoot.empty()) {
    return {};
  }
  std::vector<InstalledEmbeddingModelInfo> result;
  try {
    const auto registry = inference::EmbeddingModelRegistry::loadIsolated(modelRoot);
    result.reserve(registry.packages().size());
    for (const auto& pkg : registry.packages()) {
      InstalledEmbeddingModelInfo info;
      info.modelId = pkg.manifest.modelId;
      info.modelRevision = pkg.manifest.revision;
      info.displayName = pkg.manifest.displayName;
      info.dimension = pkg.manifest.dimension.value_or(0);
      info.quantization = pkg.manifest.defaultQuantization;
      info.supportsTextSearch = pkg.supportsTextSearch();
      info.supportsImageSearch = true;
      result.push_back(std::move(info));
    }
  } catch (const std::exception&) {
  }
  return result;
}

}  // namespace

std::string LocalService::listEmbeddingModelsJson() const {
  const auto indexedModels = database_.listEmbeddingModels();
  const auto installedModels =
      resolveInstalledEmbeddingModels(embeddingHost_, modelRoot_);

  catalog::CatalogImageQuery countQuery;
  countQuery.limit = 1;
  const std::uint64_t totalCatalogImages =
      database_.queryImages(countQuery).totalCount.value_or(0);

  struct MergedModel {
    std::string modelId;
    std::string modelRevision;
    std::string displayName;
    std::size_t dimension = 0;
    inference::EmbeddingQuantization quantization =
        inference::EmbeddingQuantization::fp16;
    std::uint64_t imageCount = 0;
    std::int64_t updatedAt = 0;
    bool installed = false;
    bool supportsTextSearch = false;
    bool supportsImageSearch = false;
  };

  std::map<std::pair<std::string, std::string>, MergedModel> merged;
  for (const auto& pkg : installedModels) {
    auto& entry = merged[{pkg.modelId, pkg.modelRevision}];
    entry.modelId = pkg.modelId;
    entry.modelRevision = pkg.modelRevision;
    entry.displayName = pkg.displayName.empty() ? pkg.modelId : pkg.displayName;
    entry.dimension = pkg.dimension;
    entry.quantization = pkg.quantization;
    entry.installed = true;
    entry.supportsTextSearch = pkg.supportsTextSearch;
    entry.supportsImageSearch = pkg.supportsImageSearch;
  }
  for (const auto& model : indexedModels) {
    auto& entry = merged[{model.modelId, model.modelRevision}];
    if (entry.modelId.empty()) {
      entry.modelId = model.modelId;
      entry.modelRevision = model.modelRevision;
      entry.displayName = model.modelId;
    }
    if (model.dimension > 0) entry.dimension = model.dimension;
    entry.quantization = model.quantization;
    entry.imageCount = model.imageCount;
    entry.updatedAt = model.updatedAt;
  }

  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["totalCatalogImages"] = Json::UInt64(totalCatalogImages);
  Json::Value items(Json::arrayValue);
  for (const auto& [key, model] : merged) {
    const std::string quant(inference::embeddingQuantizationName(model.quantization));
    Json::Value entry(Json::objectValue);
    entry["modelId"] = model.modelId;
    entry["modelRevision"] = model.modelRevision;
    entry["displayName"] = model.displayName;
    entry["dimension"] = Json::UInt64(model.dimension);
    entry["quantization"] = quant;
    entry["dtype"] = quant;
    entry["imageCount"] = Json::UInt64(model.imageCount);
    entry["totalCatalogImages"] = Json::UInt64(totalCatalogImages);
    entry["updatedAt"] = Json::Int64(model.updatedAt);
    entry["installed"] = model.installed;
    entry["supportsTextSearch"] = model.supportsTextSearch;
    entry["supportsImageSearch"] = model.supportsImageSearch;
    items.append(std::move(entry));
  }
  response["models"] = std::move(items);
  return writeJson(response);
}

std::string LocalService::installEmbeddingModelJson(std::string_view requestJson) {
  if (modelRoot_.empty()) {
    throw std::invalid_argument("model installation is unavailable");
  }
  const Json::Value request = parseJson(requestJson, "embeddings.models.install request");
  if (!request.isObject()) throw std::invalid_argument("request must be an object");
  if (!request.isMember("sourceDirectory") || !request["sourceDirectory"].isString() ||
      request["sourceDirectory"].asString().empty()) {
    throw std::invalid_argument("sourceDirectory must be a non-empty string");
  }

  inference::EmbeddingModelInstallOptions options;
  if (request.isMember("preset") && !request["preset"].isNull()) {
    if (!request["preset"].isString()) {
      throw std::invalid_argument("preset must be a string");
    }
    options.preset = request["preset"].asString();
  }
  if (request.isMember("modelId") && !request["modelId"].isNull()) {
    if (!request["modelId"].isString()) {
      throw std::invalid_argument("modelId must be a string");
    }
    options.modelId = request["modelId"].asString();
  }
  if (request.isMember("revision") && !request["revision"].isNull()) {
    if (!request["revision"].isString()) {
      throw std::invalid_argument("revision must be a string");
    }
    options.revision = request["revision"].asString();
  }
  if (request.isMember("displayName") && !request["displayName"].isNull()) {
    if (!request["displayName"].isString()) {
      throw std::invalid_argument("displayName must be a string");
    }
    options.displayName = request["displayName"].asString();
  }
  if (request.isMember("quantization") && !request["quantization"].isNull()) {
    if (!request["quantization"].isString()) {
      throw std::invalid_argument("quantization must be a string");
    }
    options.quantization =
        inference::parseEmbeddingQuantization(request["quantization"].asString());
  }
  if (request.isMember("overwrite") && !request["overwrite"].isNull()) {
    if (!request["overwrite"].isBool()) {
      throw std::invalid_argument("overwrite must be a boolean");
    }
    options.overwrite = request["overwrite"].asBool();
  }

  const auto installed = inference::installEmbeddingModelRepository(
      modelRoot_,
      core::pathFromPortableUtf8(request["sourceDirectory"].asString()),
      options);

  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["modelId"] = installed.manifest.modelId;
  response["modelRevision"] = installed.manifest.revision;
  response["displayName"] = installed.manifest.displayName;
  response["dimension"] = Json::UInt64(installed.manifest.dimension.value_or(0));
  const std::string quant(
      inference::embeddingQuantizationName(installed.manifest.defaultQuantization));
  response["quantization"] = quant;
  response["dtype"] = quant;
  response["installed"] = true;
  response["supportsTextSearch"] = installed.supportsTextSearch();
  response["supportsImageSearch"] = true;
  response["packagePath"] = core::pathToPortableUtf8(installed.directory);
  return writeJson(response);
}

std::string LocalService::upsertEmbeddingsJson(std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "embeddings upsert request");
  requireObjectMembers(root, {"schemaVersion", "items"},
                       {"schemaVersion", "items"}, "embeddings upsert request");
  requireSchemaVersion(root, "embeddings upsert request");
  const auto& items = root["items"];
  if (!items.isArray() || items.empty() || items.size() > 500) {
    throw std::invalid_argument(
        "embeddings upsert request.items must contain between 1 and 500 items");
  }

  const std::int64_t now = currentUnixMillis();
  std::vector<catalog::ImageEmbeddingInput> batch;
  batch.reserve(items.size());
  for (const auto& entry : items) {
    requireObjectMembers(
        entry,
        {"imageId", "modelId", "modelRevision", "vector", "quantization", "updatedAt"},
        {"imageId", "modelId", "modelRevision", "vector"},
        "embeddings upsert item");
    const std::string imageId =
        requiredString(entry, "imageId", "embeddings upsert item");
    const std::string modelId =
        requiredString(entry, "modelId", "embeddings upsert item");
    const std::string modelRevision =
        requiredString(entry, "modelRevision", "embeddings upsert item");
    const std::vector<float> vector =
        parseFloatVector(entry["vector"], "embeddings upsert item.vector");
    auto quantization = inference::EmbeddingQuantization::fp16;
    if (entry.isMember("quantization")) {
      quantization = inference::parseEmbeddingQuantization(
          requiredString(entry, "quantization", "embeddings upsert item"));
    }
    const std::int64_t updatedAt =
        entry.isMember("updatedAt")
            ? requiredInteger(entry, "updatedAt", "embeddings upsert item")
            : now;
    auto encoded = inference::encodeEmbedding(vector, quantization);
    catalog::ImageEmbeddingInput input;
    input.imageUuid = imageId;
    input.modelId = modelId;
    input.modelRevision = modelRevision;
    input.quantization = encoded.quantization;
    input.dimension = encoded.dimension;
    input.vectorBlob = std::move(encoded.bytes);
    input.scale = encoded.scale;
    input.l2Norm = encoded.l2Norm;
    input.updatedAt = updatedAt;
    batch.push_back(std::move(input));
  }

  const std::size_t upserted = database_.upsertImageEmbeddings(batch);
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["upserted"] = Json::UInt64(upserted);
  return writeJson(response);
}

std::string LocalService::listMissingEmbeddingsJson(
    std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "embeddings missing request");
  requireObjectMembers(
      root, {"schemaVersion", "modelId", "modelRevision", "collectionId", "limit"},
      {"schemaVersion", "modelId", "modelRevision"},
      "embeddings missing request");
  requireSchemaVersion(root, "embeddings missing request");
  const std::string modelId =
      requiredString(root, "modelId", "embeddings missing request");
  const std::string modelRevision =
      requiredString(root, "modelRevision", "embeddings missing request");
  std::optional<std::string> collectionId;
  if (root.isMember("collectionId") && !root["collectionId"].isNull()) {
    collectionId = requiredString(root, "collectionId", "embeddings missing request");
  }
  std::size_t limit = 256;
  if (root.isMember("limit")) {
    const std::uint64_t raw =
        requiredUnsigned(root, "limit", "embeddings missing request");
    if (raw == 0 || raw > 10000) {
      throw std::invalid_argument(
          "embeddings missing request.limit must be within [1, 10000]");
    }
    limit = static_cast<std::size_t>(raw);
  }

  const auto missing = database_.listImageUuidsMissingEmbedding(
      modelId, modelRevision, limit,
      collectionId ? std::optional<std::string_view>(*collectionId) : std::nullopt);
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["modelId"] = modelId;
  response["modelRevision"] = modelRevision;
  Json::Value ids(Json::arrayValue);
  for (const auto& id : missing) ids.append(id);
  response["imageIds"] = std::move(ids);
  return writeJson(response);
}

std::string LocalService::deleteModelEmbeddingsJson(
    std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "embeddings delete request");
  requireObjectMembers(root, {"schemaVersion", "modelId", "modelRevision"},
                       {"schemaVersion", "modelId", "modelRevision"},
                       "embeddings delete request");
  requireSchemaVersion(root, "embeddings delete request");
  const std::string modelId =
      requiredString(root, "modelId", "embeddings delete request");
  const std::string modelRevision =
      requiredString(root, "modelRevision", "embeddings delete request");
  const std::size_t deleted =
      database_.deleteImageEmbeddingsForModel(modelId, modelRevision);
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["modelId"] = modelId;
  response["modelRevision"] = modelRevision;
  response["deleted"] = Json::UInt64(deleted);
  return writeJson(response);
}

std::string LocalService::searchSemanticEmbeddingsJson(
    std::string_view requestJson) const {
  const auto startedAt = std::chrono::steady_clock::now();
  const Json::Value root = parseJson(requestJson, "embeddings search request");
  requireObjectMembers(
      root,
      {"schemaVersion", "modelId", "modelRevision", "queryVector",
       "queryText", "referenceImagePath",
       "positiveImageIds", "negativeImageIds", "negativeWeight",
       "excludeSeeds", "excludeImageIds", "filter", "minimumScore", "limit"},
      {"schemaVersion", "modelId", "modelRevision"},
      "embeddings search request");
  requireSchemaVersion(root, "embeddings search request");

  const std::string modelId =
      requiredString(root, "modelId", "embeddings search request");
  const std::string modelRevision =
      requiredString(root, "modelRevision", "embeddings search request");

  std::vector<inference::EmbeddingVector> positiveVectors;
  std::vector<inference::EmbeddingVector> negativeVectors;

  if (root.isMember("queryVector") && !root["queryVector"].isNull()) {
    auto queryVec =
        parseFloatVector(root["queryVector"], "embeddings search request.queryVector");
    (void)inference::l2Normalize(queryVec);
    positiveVectors.push_back(std::move(queryVec));
  }

  if (root.isMember("queryText") && !root["queryText"].isNull()) {
    const std::string queryText =
        requiredString(root, "queryText", "embeddings search request");
    if (queryText.size() > 2048) {
      throw std::invalid_argument(
          "embeddings search.queryText must not exceed 2048 bytes");
    }
    if (!embeddingHost_.encodeText) {
      throw std::runtime_error(
          "text embedding search is unavailable in this runtime");
    }
    auto textVec = embeddingHost_.encodeText(modelId, modelRevision, queryText);
    if (textVec.empty()) {
      throw std::runtime_error("text encoder returned an empty embedding vector");
    }
    (void)inference::l2Normalize(textVec);
    positiveVectors.push_back(std::move(textVec));
  }

  if (root.isMember("referenceImagePath") && !root["referenceImagePath"].isNull()) {
    const std::string rawPath =
        requiredString(root, "referenceImagePath", "embeddings search request");
    if (!embeddingHost_.encodeImageFile) {
      throw std::runtime_error(
          "external reference image search is unavailable in this runtime");
    }
    const auto imagePath = core::pathFromPortableUtf8(rawPath);
    if (!imagePath.is_absolute()) {
      throw std::invalid_argument(
          "embeddings search.referenceImagePath must be an absolute path");
    }
    auto refVec = embeddingHost_.encodeImageFile(modelId, modelRevision, imagePath);
    if (refVec.empty()) {
      throw std::runtime_error("image encoder returned an empty embedding vector");
    }
    (void)inference::l2Normalize(refVec);
    positiveVectors.push_back(std::move(refVec));
  }

  std::vector<std::string> positiveImageIds;
  std::vector<std::string> negativeImageIds;
  if (root.isMember("positiveImageIds")) {
    positiveImageIds =
        stringArray(root, "positiveImageIds", "embeddings search request");
    if (positiveImageIds.size() > 32) {
      throw std::invalid_argument(
          "embeddings search accepts at most 32 positiveImageIds");
    }
  }
  if (root.isMember("negativeImageIds")) {
    negativeImageIds =
        stringArray(root, "negativeImageIds", "embeddings search request");
    if (negativeImageIds.size() > 32) {
      throw std::invalid_argument(
          "embeddings search accepts at most 32 negativeImageIds");
    }
  }

  if (positiveVectors.empty() && positiveImageIds.empty()) {
    throw std::invalid_argument(
        "embeddings search requires queryVector, queryText, referenceImagePath, "
        "or at least one positiveImageIds entry");
  }

  if (!positiveImageIds.empty() || !negativeImageIds.empty()) {
    std::vector<std::string> lookupIds;
    std::unordered_set<std::string> seen;
    for (const auto& id : positiveImageIds) {
      if (seen.insert(id).second) lookupIds.push_back(id);
    }
    for (const auto& id : negativeImageIds) {
      if (seen.insert(id).second) lookupIds.push_back(id);
    }
    const auto records =
        database_.findImageEmbeddingsBatch(lookupIds, modelId, modelRevision);
    std::unordered_map<std::string, inference::EmbeddingVector> decodedByUuid;
    decodedByUuid.reserve(records.size());
    for (const auto& record : records) {
      auto vec = inference::decodeEmbedding(record.quantization,
                                            record.vectorBlob, record.scale);
      (void)inference::l2Normalize(vec);
      decodedByUuid.emplace(record.imageUuid, std::move(vec));
    }
    for (const auto& id : positiveImageIds) {
      const auto it = decodedByUuid.find(id);
      if (it == decodedByUuid.end()) {
        throw SeedNotIndexed("positive seed image has no embedding for requested model");
      }
      positiveVectors.push_back(it->second);
    }
    for (const auto& id : negativeImageIds) {
      const auto it = decodedByUuid.find(id);
      if (it == decodedByUuid.end()) {
        throw SeedNotIndexed("negative seed image has no embedding for requested model");
      }
      negativeVectors.push_back(it->second);
    }
  }

  float negativeWeight = 0.5F;
  if (root.isMember("negativeWeight")) {
    if (!root["negativeWeight"].isNumeric()) {
      throw std::invalid_argument("embeddings search.negativeWeight must be numeric");
    }
    const double rawWeight = root["negativeWeight"].asDouble();
    if (!std::isfinite(rawWeight) || rawWeight < 0.0 || rawWeight > 2.0) {
      throw std::invalid_argument(
          "embeddings search.negativeWeight must be within [0, 2]");
    }
    negativeWeight = static_cast<float>(rawWeight);
  }

  catalog::SemanticSearchRequest searchReq;
  searchReq.modelId = modelId;
  searchReq.modelRevision = modelRevision;
  searchReq.queryVector = inference::combineQueryVectors(
      positiveVectors, negativeVectors, negativeWeight);
  const std::size_t queryDimension = searchReq.queryVector.size();

  bool excludeSeeds = !positiveImageIds.empty();
  if (root.isMember("excludeSeeds")) {
    if (!root["excludeSeeds"].isBool()) {
      throw std::invalid_argument("embeddings search.excludeSeeds must be boolean");
    }
    excludeSeeds = root["excludeSeeds"].asBool();
  }
  std::unordered_set<std::string> excludedSet;
  if (excludeSeeds) {
    for (const auto& id : positiveImageIds) excludedSet.insert(id);
    for (const auto& id : negativeImageIds) excludedSet.insert(id);
  }
  if (root.isMember("excludeImageIds")) {
    for (const auto& id :
         stringArray(root, "excludeImageIds", "embeddings search request")) {
      excludedSet.insert(id);
    }
  }
  searchReq.excludeImageUuids.assign(excludedSet.begin(), excludedSet.end());

  if (root.isMember("filter") && !root["filter"].isNull()) {
    searchReq.filter = detail::parseCatalogImageQueryObject(root["filter"], false);
  }
  if (root.isMember("minimumScore") && !root["minimumScore"].isNull()) {
    if (!root["minimumScore"].isNumeric()) {
      throw std::invalid_argument("embeddings search.minimumScore must be numeric");
    }
    searchReq.minimumScore = root["minimumScore"].asDouble();
  }
  if (root.isMember("limit")) {
    const std::uint64_t raw =
        requiredUnsigned(root, "limit", "embeddings search request");
    if (raw == 0 || raw > 500) {
      throw std::invalid_argument("embeddings search.limit must be within [1, 500]");
    }
    searchReq.limit = static_cast<std::size_t>(raw);
  }

  const auto result = database_.searchSemanticEmbeddings(searchReq);
  const double elapsedMs =
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - startedAt)
          .count();
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["modelId"] = modelId;
  response["modelRevision"] = modelRevision;
  response["dimension"] = Json::UInt64(queryDimension);
  response["totalIndexedCount"] = Json::UInt64(result.totalIndexedCount);
  response["scannedCount"] = Json::UInt64(result.scannedCount);
  response["candidateCount"] = Json::UInt64(result.scannedCount);
  response["elapsedMs"] = elapsedMs;
  Json::Value hits(Json::arrayValue);
  for (const auto& hit : result.hits) {
    Json::Value item(Json::objectValue);
    item["image"] = imageSummaryJson(hit.image);
    item["score"] = hit.score;
    hits.append(std::move(item));
  }
  response["hits"] = std::move(hits);
  return writeJson(response);
}

std::string LocalService::findSemanticClustersJson(
    std::string_view requestJson) const {
  const Json::Value root = parseJson(requestJson, "embeddings clusters request");
  requireObjectMembers(
      root,
      {"schemaVersion", "modelId", "modelRevision", "collectionId",
       "minimumSimilarity", "maxGroupSize", "limit", "maxCandidateCount",
       "excludeExactDuplicates", "respectDuplicateExclusions"},
      {"schemaVersion", "modelId", "modelRevision"},
      "embeddings clusters request");
  requireSchemaVersion(root, "embeddings clusters request");

  catalog::SemanticClusterRequest req;
  req.modelId = requiredString(root, "modelId", "embeddings clusters request");
  req.modelRevision =
      requiredString(root, "modelRevision", "embeddings clusters request");
  if (root.isMember("collectionId") && !root["collectionId"].isNull()) {
    req.collectionUuid =
        requiredString(root, "collectionId", "embeddings clusters request");
  }
  if (root.isMember("minimumSimilarity")) {
    if (!root["minimumSimilarity"].isNumeric()) {
      throw std::invalid_argument(
          "embeddings clusters.minimumSimilarity must be numeric");
    }
    req.minimumSimilarity = root["minimumSimilarity"].asDouble();
  }
  if (root.isMember("maxGroupSize")) {
    req.maxGroupSize = static_cast<std::size_t>(
        requiredUnsigned(root, "maxGroupSize", "embeddings clusters request"));
  }
  if (root.isMember("limit")) {
    req.limit = static_cast<std::size_t>(
        requiredUnsigned(root, "limit", "embeddings clusters request"));
  }
  if (root.isMember("maxCandidateCount")) {
    req.maxCandidateCount = static_cast<std::size_t>(
        requiredUnsigned(root, "maxCandidateCount", "embeddings clusters request"));
  }
  if (root.isMember("excludeExactDuplicates")) {
    if (!root["excludeExactDuplicates"].isBool()) {
      throw std::invalid_argument(
          "embeddings clusters.excludeExactDuplicates must be boolean");
    }
    req.excludeExactDuplicates = root["excludeExactDuplicates"].asBool();
  }
  if (root.isMember("respectDuplicateExclusions")) {
    if (!root["respectDuplicateExclusions"].isBool()) {
      throw std::invalid_argument(
          "embeddings clusters.respectDuplicateExclusions must be boolean");
    }
    req.respectDuplicateExclusions = root["respectDuplicateExclusions"].asBool();
  }

  const auto clusters = database_.findSemanticNeighborClusters(req);

  std::vector<std::string> allMemberIds;
  std::unordered_set<std::string> seenIds;
  for (const auto& cluster : clusters) {
    for (const auto& member : cluster.members) {
      if (seenIds.insert(member.imageUuid).second) {
        allMemberIds.push_back(member.imageUuid);
      }
    }
  }
  std::unordered_map<std::string, catalog::CatalogImageSummary> summaryByUuid;
  if (!allMemberIds.empty()) {
    for (auto& summary : database_.findImageSummaries(allMemberIds)) {
      summaryByUuid.emplace(summary.uuid, std::move(summary));
    }
  }

  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["modelId"] = req.modelId;
  response["modelRevision"] = req.modelRevision;
  response["minimumSimilarity"] = req.minimumSimilarity;
  Json::Value items(Json::arrayValue);
  for (const auto& cluster : clusters) {
    Json::Value entry(Json::objectValue);
    entry["anchorImageId"] = cluster.anchorImageUuid;
    entry["averageSimilarity"] = cluster.averageSimilarity;
    Json::Value members(Json::arrayValue);
    Json::Value images(Json::arrayValue);
    for (const auto& member : cluster.members) {
      Json::Value m(Json::objectValue);
      m["imageId"] = member.imageUuid;
      m["similarity"] = member.similarity;
      members.append(std::move(m));
      if (const auto it = summaryByUuid.find(member.imageUuid);
          it != summaryByUuid.end()) {
        images.append(imageSummaryJson(it->second));
      }
    }
    entry["members"] = std::move(members);
    entry["images"] = std::move(images);
    items.append(std::move(entry));
  }
  response["clusters"] = std::move(items);
  return writeJson(response);
}

std::string LocalService::createEmbeddingIndexJobJson(
    std::string_view requestJson) {
  const Json::Value root = parseJson(requestJson, "embeddings index request");
  requireObjectMembers(
      root,
      {"schemaVersion", "id", "modelId", "modelRevision", "collectionId",
       "batchSize", "requestedBackend", "createdAt"},
      {"schemaVersion", "modelId", "modelRevision"},
      "embeddings index request");
  requireSchemaVersion(root, "embeddings index request");

  const std::string modelId =
      requiredString(root, "modelId", "embeddings index request");
  const std::string modelRevision =
      requiredString(root, "modelRevision", "embeddings index request");

  const auto installed =
      resolveInstalledEmbeddingModels(embeddingHost_, modelRoot_);
  const auto match = std::ranges::find_if(
      installed, [&](const InstalledEmbeddingModelInfo& info) {
        return info.modelId == modelId && info.modelRevision == modelRevision;
      });
  if (match == installed.end()) {
    throw std::out_of_range(
        "requested embedding model is not installed in the model directory");
  }

  std::optional<std::string> collectionId;
  if (root.isMember("collectionId") && !root["collectionId"].isNull()) {
    collectionId =
        requiredString(root, "collectionId", "embeddings index request");
  }

  std::uint64_t batchSize = 8;
  if (root.isMember("batchSize") && !root["batchSize"].isNull()) {
    batchSize = requiredUnsigned(root, "batchSize", "embeddings index request");
    if (batchSize == 0 || batchSize > 64) {
      throw std::invalid_argument(
          "embeddings index.batchSize must be within [1, 64]");
    }
  }

  std::string requestedBackend;
  if (root.isMember("requestedBackend") && !root["requestedBackend"].isNull()) {
    requestedBackend =
        requiredString(root, "requestedBackend", "embeddings index request");
    if (requestedBackend == "auto") {
      requestedBackend.clear();
    } else if (requestedBackend != "windowsMl" &&
               requestedBackend != "onnxCuda" &&
               requestedBackend != "onnxCpu") {
      throw std::invalid_argument(
          "embeddings index.requestedBackend must be auto, windowsMl, onnxCuda, or onnxCpu");
    }
  }

  const std::uint64_t missingCount = database_.countImagesMissingEmbedding(
      modelId, modelRevision,
      collectionId ? std::optional<std::string_view>(*collectionId) : std::nullopt);
  if (missingCount == 0) {
    Json::Value response(Json::objectValue);
    response["schemaVersion"] = kLocalApiSchemaVersion;
    response["alreadyIndexed"] = true;
    response["missingCount"] = Json::UInt64(0);
    response["job"] = Json::Value();
    return writeJson(response);
  }

  const std::string jobId =
      (root.isMember("id") && !root["id"].isNull())
          ? requiredString(root, "id", "embeddings index request")
          : core::generateUuidV7();
  const std::int64_t createdAt =
      (root.isMember("createdAt") && !root["createdAt"].isNull())
          ? requiredInteger(root, "createdAt", "embeddings index request")
          : currentUnixMillis();

  Json::Value payload(Json::objectValue);
  payload["modelId"] = modelId;
  payload["modelRevision"] = modelRevision;
  payload["displayName"] = match->displayName;
  payload["quantization"] =
      std::string(inference::embeddingQuantizationName(match->quantization));
  payload["batchSize"] = Json::UInt64(batchSize);
  if (collectionId) {
    payload["collectionId"] = *collectionId;
  }
  if (!requestedBackend.empty()) {
    payload["requestedBackend"] = requestedBackend;
  }

  catalog::NewJob newJob;
  newJob.uuid = jobId;
  newJob.type = std::string(kEmbeddingIndexJobType);
  newJob.payloadVersion = 1;
  newJob.payloadJson = writeJson(payload);
  newJob.total = missingCount;
  newJob.createdAt = createdAt;

  const auto created = database_.createJob(newJob);
  Json::Value response(Json::objectValue);
  response["schemaVersion"] = kLocalApiSchemaVersion;
  response["alreadyIndexed"] = false;
  response["missingCount"] = Json::UInt64(missingCount);
  response["job"] = jobJson(created);
  return writeJson(response);
}

}  // namespace tagger::service
