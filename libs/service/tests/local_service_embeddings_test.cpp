#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/portable_path.hpp"
#include "tagger/service/local_service.hpp"

#include <json/json.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using namespace tagger::catalog;
using namespace tagger::service;
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

template <typename Fn>
void requireThrows(Fn&& fn, std::string_view expected) {
  try {
    fn();
  } catch (const std::exception& error) {
    if (std::string_view(error.what()).find(expected) == std::string_view::npos) {
      throw std::runtime_error("expected exception containing '" +
                               std::string(expected) + "', got: " + error.what());
    }
    return;
  }
  throw std::runtime_error("expected exception was not thrown");
}

Json::Value parseJson(std::string_view text) {
  Json::CharReaderBuilder builder;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value root;
  std::string errors;
  if (!reader->parse(text.data(), text.data() + text.size(), &root, &errors)) {
    throw std::runtime_error("failed to parse JSON: " + errors);
  }
  return root;
}

std::string uuid(int index) {
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer),
                "018f0000-0000-7000-8000-%012d", index);
  return std::string(buffer);
}

NewImageAsset makeImage(int index, std::string name, std::uint32_t width,
                        std::uint32_t height, int colorBucket) {
  NewImageAsset image;
  image.imageUuid = uuid(100 + index);
  image.assetUuid = uuid(200 + index);
  image.providerAssetId = "/tmp/svc-emb/" + name;
  image.normalizedPath = fs::path("/tmp/svc-emb") / name;
  image.displayName = name;
  image.normalizedName = name;
  image.extension = "png";
  image.mimeType = "image/png";
  image.fileSize = 4096;
  image.width = width;
  image.height = height;
  image.modifiedAt = 1000 + index;
  image.importedAt = 2000 + index;
  image.colorBucket = colorBucket;
  image.dominantColors.push_back(
      {0, 0.9, 0.5, 0.1, 0.1, colorBucket, 0x224488U});
  return image;
}

}  // namespace

int main() {
  const fs::path root =
      fs::temp_directory_path() /
      ("tagger-service-embeddings-" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(root);
    const fs::path dbPath = fs::absolute(root / "catalog.sqlite3");
    {
      CatalogDatabase db = CatalogDatabase::open(dbPath);
      const std::string colA = uuid(1);
      const std::string colB = uuid(2);
      (void)db.createCollection(colA, "Nature", 100);
      (void)db.createCollection(colB, "City", 101);
      (void)db.addDesktopImageAsset(makeImage(1, "forest-a.png", 1920, 1080, 3), colA);
      (void)db.addDesktopImageAsset(makeImage(2, "forest-b.png", 1920, 1080, 3), colA);
      (void)db.addDesktopImageAsset(makeImage(3, "neon-city.png", 1080, 1920, 7), colB);
      (void)db.addDesktopImageAsset(makeImage(4, "snow-peak.png", 1920, 1080, 1), colA);

      LocalService service(db);

      // Health advertises embeddings.semantic.v1
      const auto health = parseJson(service.healthJson());
      bool hasSemanticCap = false;
      for (const auto& cap : health["capabilities"]) {
        if (cap.asString() == "embeddings.semantic.v1") hasSemanticCap = true;
      }
      require(hasSemanticCap, "health must advertise embeddings.semantic.v1");

      const std::string modelId = "siglip2-base-patch16-224";
      const std::string rev = std::string(64, 'e');

      // Missing embeddings list
      const auto missing = parseJson(service.listMissingEmbeddingsJson(
          "{\"schemaVersion\":1,\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"collectionId\":\"" + colA +
          "\",\"limit\":10}"));
      require(missing["imageIds"].size() == 3, "expected 3 missing in colA");

      // Upsert 4 embeddings
      const auto upsertRes = parseJson(service.upsertEmbeddingsJson(
          "{\"schemaVersion\":1,\"items\":["
          "{\"imageId\":\"" + uuid(101) + "\",\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"vector\":[0.95,0.25,0.05,0.0],\"quantization\":\"fp16\"},"
          "{\"imageId\":\"" + uuid(102) + "\",\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"vector\":[0.93,0.30,0.08,0.0],\"quantization\":\"fp16\"},"
          "{\"imageId\":\"" + uuid(103) + "\",\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"vector\":[0.05,0.10,0.98,0.10],\"quantization\":\"int8\"},"
          "{\"imageId\":\"" + uuid(104) + "\",\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"vector\":[0.55,0.80,0.10,0.20],\"quantization\":\"fp32\"}"
          "]}"));
      require(upsertRes["upserted"].asUInt64() == 4, "expected 4 upserted");

      // List models
      const auto models = parseJson(service.listEmbeddingModelsJson());
      require(models["models"].size() == 1 &&
                  models["models"][0]["modelId"].asString() == modelId &&
                  models["models"][0]["imageCount"].asUInt64() == 4,
              "embedding model list mismatch");

      // Image-to-image search with positive + negative seeds + deterministic filter
      const auto searchRes = parseJson(service.searchSemanticEmbeddingsJson(
          "{\"schemaVersion\":1,\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev +
          "\",\"positiveImageIds\":[\"" + uuid(101) + "\"],"
          "\"negativeImageIds\":[\"" + uuid(104) + "\"],"
          "\"negativeWeight\":0.5,"
          "\"filter\":{\"collectionId\":\"" + colA + "\",\"orientation\":\"landscape\"},"
          "\"limit\":10}"));
      require(searchRes["totalIndexedCount"].asUInt64() == 4 &&
                  searchRes["hits"].size() == 1 &&
                  searchRes["hits"][0]["image"]["imageId"].asString() == uuid(102),
              "positive/negative seed search with filter should exclude seeds and return forest-b");

      // Validation: neither queryVector nor positiveImageIds fails
      requireThrows(
          [&] {
            (void)service.searchSemanticEmbeddingsJson(
                "{\"schemaVersion\":1,\"modelId\":\"" + modelId +
                "\",\"modelRevision\":\"" + rev + "\"}");
          },
          "queryVector");

      // L3 semantic clusters
      const auto clusters = parseJson(service.findSemanticClustersJson(
          "{\"schemaVersion\":1,\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"minimumSimilarity\":0.95}"));
      require(clusters["clusters"].size() == 1 &&
                  clusters["clusters"][0]["members"].size() == 2,
              "expected 1 semantic cluster with 2 members");

      // L3 semantic clusters candidate cap protection
      bool caughtScopeTooLarge = false;
      try {
        (void)service.findSemanticClustersJson(
            "{\"schemaVersion\":1,\"modelId\":\"" + modelId +
            "\",\"modelRevision\":\"" + rev +
            "\",\"minimumSimilarity\":0.95,\"maxCandidateCount\":2}");
      } catch (const tagger::catalog::SemanticClusterScopeTooLarge& err) {
        caughtScopeTooLarge =
            (err.candidateCount() == 4 && err.maxCandidateCount() == 2);
      }
      require(caughtScopeTooLarge,
              "findSemanticClustersJson must enforce maxCandidateCount");

      // Delete model embeddings
      const auto deleted = parseJson(service.deleteModelEmbeddingsJson(
          "{\"schemaVersion\":1,\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\"}"));
      require(deleted["deleted"].asUInt64() == 4, "expected 4 deleted embeddings");

      // Test EmbeddingRuntimeHost: installed model listing, text search, external image search, and index job creation
      EmbeddingRuntimeHost embHost;
      embHost.listInstalledModels = [&]() {
        InstalledEmbeddingModelInfo info;
        info.modelId = modelId;
        info.modelRevision = rev;
        info.displayName = "SigLIP 2 Base (224)";
        info.dimension = 4;
        info.quantization = tagger::inference::EmbeddingQuantization::fp16;
        info.supportsTextSearch = true;
        info.supportsImageSearch = true;
        return std::vector<InstalledEmbeddingModelInfo>{info};
      };
      embHost.encodeText = [&](std::string_view mId, std::string_view mRev,
                               std::string_view text) -> tagger::inference::EmbeddingVector {
        require(mId == modelId && mRev == rev, "unexpected model in encodeText");
        if (text.find("neon") != std::string_view::npos) {
          return {0.05F, 0.10F, 0.98F, 0.10F};
        }
        return {0.95F, 0.25F, 0.05F, 0.0F};
      };
      embHost.encodeImageFile = [&](std::string_view mId, std::string_view mRev,
                                    const fs::path& imagePath) -> tagger::inference::EmbeddingVector {
        require(mId == modelId && mRev == rev, "unexpected model in encodeImageFile");
        require(imagePath.is_absolute(), "encodeImageFile expects absolute path");
        return {0.55F, 0.80F, 0.10F, 0.20F};
      };

      LocalService hostedService(db, nullptr, nullptr, nullptr, {}, {}, {}, {}, embHost);

      // Health advertises textSearch & index capabilities when host is present
      const auto hostedHealth = parseJson(hostedService.healthJson());
      bool hasTextCap = false;
      bool hasIndexCap = false;
      for (const auto& cap : hostedHealth["capabilities"]) {
        if (cap.asString() == "embeddings.textSearch.v1") hasTextCap = true;
        if (cap.asString() == "embeddings.index.v1") hasIndexCap = true;
      }
      require(hasTextCap && hasIndexCap,
              "hosted health must advertise embeddings.textSearch.v1 and embeddings.index.v1");

      // Installed model appears even with 0 indexed vectors
      const auto installedOnly = parseJson(hostedService.listEmbeddingModelsJson());
      require(installedOnly["totalCatalogImages"].asUInt64() == 4 &&
                  installedOnly["models"].size() == 1 &&
                  installedOnly["models"][0]["installed"].asBool() &&
                  installedOnly["models"][0]["supportsTextSearch"].asBool() &&
                  installedOnly["models"][0]["imageCount"].asUInt64() == 0,
              "installed embedding model metadata mismatch");

      // Create embeddings.index job for colA (3 missing images)
      const auto indexJobRes = parseJson(hostedService.createEmbeddingIndexJobJson(
          "{\"schemaVersion\":1,\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"collectionId\":\"" + colA +
          "\",\"batchSize\":4,\"requestedBackend\":\"onnxCpu\"}"));
      require(!indexJobRes["alreadyIndexed"].asBool() &&
                  indexJobRes["missingCount"].asUInt64() == 3 &&
                  indexJobRes["job"]["type"].asString() == "embeddings.index" &&
                  indexJobRes["job"]["total"].asUInt64() == 3,
              "embeddings.index job creation mismatch");

      // Uninstalled model rejected for embeddings.index
      requireThrows(
          [&] {
            (void)hostedService.createEmbeddingIndexJobJson(
                "{\"schemaVersion\":1,\"modelId\":\"missing-model\",\"modelRevision\":\"" +
                rev + "\"}");
          },
          "not installed");

      // Re-upsert embeddings to test text + referenceImagePath search
      static_cast<void>(hostedService.upsertEmbeddingsJson(
          "{\"schemaVersion\":1,\"items\":["
          "{\"imageId\":\"" + uuid(101) + "\",\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"vector\":[0.95,0.25,0.05,0.0]},"
          "{\"imageId\":\"" + uuid(102) + "\",\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"vector\":[0.93,0.30,0.08,0.0]},"
          "{\"imageId\":\"" + uuid(103) + "\",\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"vector\":[0.05,0.10,0.98,0.10]},"
          "{\"imageId\":\"" + uuid(104) + "\",\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"vector\":[0.55,0.80,0.10,0.20]}"
          "]}"));

      // Once all indexed, createEmbeddingIndexJobJson returns alreadyIndexed = true
      const auto alreadyRes = parseJson(hostedService.createEmbeddingIndexJobJson(
          "{\"schemaVersion\":1,\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\"}"));
      require(alreadyRes["alreadyIndexed"].asBool() &&
                  alreadyRes["missingCount"].asUInt64() == 0 &&
                  alreadyRes["job"].isNull(),
              "expected alreadyIndexed=true when no images are missing");

      // Natural language queryText search returns neon-city first
      const auto textRes = parseJson(hostedService.searchSemanticEmbeddingsJson(
          "{\"schemaVersion\":1,\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev +
          "\",\"queryText\":\"neon cyberpunk night\",\"limit\":4}"));
      require(textRes["hits"].size() == 4 &&
                  textRes["hits"][0]["image"]["imageId"].asString() == uuid(103) &&
                  textRes["dimension"].asUInt64() == 4,
              "queryText search did not rank neon-city first");

      // External referenceImagePath search returns snow-peak first
      const std::string extPath =
          tagger::core::pathToPortableUtf8(fs::absolute(root / "external-ref.png"));
      Json::Value refReq(Json::objectValue);
      refReq["schemaVersion"] = 1;
      refReq["modelId"] = modelId;
      refReq["modelRevision"] = rev;
      refReq["referenceImagePath"] = extPath;
      refReq["limit"] = 4;
      Json::StreamWriterBuilder writer;
      writer["indentation"] = "";
      const auto refRes = parseJson(
          hostedService.searchSemanticEmbeddingsJson(Json::writeString(writer, refReq)));
      require(refRes["hits"].size() == 4 &&
                  refRes["hits"][0]["image"]["imageId"].asString() == uuid(104),
              "referenceImagePath search did not rank snow-peak first");

      // Clusters response includes images array matching members
      const auto clustersWithImages = parseJson(hostedService.findSemanticClustersJson(
          "{\"schemaVersion\":1,\"modelId\":\"" + modelId +
          "\",\"modelRevision\":\"" + rev + "\",\"minimumSimilarity\":0.95}"));
      require(clustersWithImages["clusters"].size() == 1 &&
                  clustersWithImages["clusters"][0]["images"].size() == 2,
              "clusters response must include images array");
    }

    fs::remove_all(tagger::core::pathForDirectoryTraversal(root));
    std::cout << "local_service_embeddings_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(tagger::core::pathForDirectoryTraversal(root), ignored);
    std::cerr << "local_service_embeddings_test failed: " << error.what() << '\n';
    return 1;
  }
}
