#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/portable_path.hpp"
#include "tagger/inference/embedding_engine.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace tagger::catalog;
using namespace tagger::inference;
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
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
  image.providerAssetId = "/tmp/emb-test/" + name;
  image.normalizedPath = fs::path("/tmp/emb-test") / name;
  image.displayName = name;
  image.normalizedName = name;
  image.extension = "png";
  image.mimeType = "image/png";
  image.fileSize = 2048;
  image.width = width;
  image.height = height;
  image.modifiedAt = 1000 + index;
  image.importedAt = 2000 + index;
  image.colorBucket = colorBucket;
  image.dominantColors.push_back(
      {0, 0.85, 0.5, 0.1, 0.1, colorBucket, 0x336699U});
  return image;
}

ImageEmbeddingInput makeEmbedding(std::string imageUuid,
                                  std::string modelId,
                                  std::string revision,
                                  const std::vector<float>& values,
                                  EmbeddingQuantization quantization,
                                  std::int64_t updatedAt) {
  auto encoded = encodeEmbedding(values, quantization);
  ImageEmbeddingInput input;
  input.imageUuid = std::move(imageUuid);
  input.modelId = std::move(modelId);
  input.modelRevision = std::move(revision);
  input.quantization = encoded.quantization;
  input.dimension = encoded.dimension;
  input.vectorBlob = std::move(encoded.bytes);
  input.scale = encoded.scale;
  input.l2Norm = encoded.l2Norm;
  input.updatedAt = updatedAt;
  return input;
}

}  // namespace

int main() {
  const fs::path root =
      fs::temp_directory_path() /
      ("tagger-catalog-embeddings-" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(root);
    const fs::path dbPath = fs::absolute(root / "catalog.sqlite3");
    {
    CatalogDatabase db = CatalogDatabase::open(dbPath);
    require(db.schemaVersion() == 10, "schema version should be 10");

    const std::string colA = uuid(1);
    const std::string colB = uuid(2);
    (void)db.createCollection(colA, "Nature", 100);
    (void)db.createCollection(colB, "City", 101);

    // 4 images with different resolutions, collections, and color buckets
    (void)db.addDesktopImageAsset(makeImage(1, "forest-sunrise.png", 1920, 1080, 3), colA);
    (void)db.addDesktopImageAsset(makeImage(2, "forest-variant.png", 1920, 1080, 3), colA);
    (void)db.addDesktopImageAsset(makeImage(3, "cyberpunk-night.png", 1080, 1920, 7), colB);
    (void)db.addDesktopImageAsset(makeImage(4, "portrait-sketch.png", 800, 1200, 1), colB);

    const std::string modelId = "siglip2-so400m-patch14-384";
    const std::string rev = std::string(64, 'a');

    // Missing embeddings before indexing
    auto missing = db.listImageUuidsMissingEmbedding(modelId, rev, 10);
    require(missing.size() == 4, "expected 4 images missing embedding");
    auto missingColA = db.listImageUuidsMissingEmbedding(modelId, rev, 10, colA);
    require(missingColA.size() == 2, "expected 2 images in colA missing embedding");

    // Upsert embeddings (mix of FP16 and INT8 across vectors)
    std::vector<ImageEmbeddingInput> batch;
    batch.push_back(makeEmbedding(uuid(101), modelId, rev, {0.95F, 0.30F, 0.05F, 0.02F},
                                  EmbeddingQuantization::fp16, 3001));
    batch.push_back(makeEmbedding(uuid(102), modelId, rev, {0.93F, 0.34F, 0.08F, 0.03F},
                                  EmbeddingQuantization::fp16, 3002));
    batch.push_back(makeEmbedding(uuid(103), modelId, rev, {0.05F, 0.10F, 0.98F, 0.12F},
                                  EmbeddingQuantization::int8, 3003));
    batch.push_back(makeEmbedding(uuid(104), modelId, rev, {-0.10F, 0.95F, 0.15F, 0.25F},
                                  EmbeddingQuantization::fp16, 3004));
    const std::size_t upserted = db.upsertImageEmbeddings(batch);
    require(upserted == 4, "expected 4 embeddings upserted");

    // Verify lookup & model listing
    auto found = db.findImageEmbedding(uuid(101), modelId, rev);
    require(found && found->dimension == 4 &&
                found->quantization == EmbeddingQuantization::fp16,
            "single embedding lookup failed");
    auto foundBatch = db.findImageEmbeddingsBatch({uuid(101), uuid(103)}, modelId, rev);
    require(foundBatch.size() == 2, "batch embedding lookup failed");
    auto models = db.listEmbeddingModels();
    require(models.size() == 1 && models[0].modelId == modelId &&
                models[0].imageCount == 4 && models[0].dimension == 4,
            "embedding model summary mismatch");
    require(db.listImageUuidsMissingEmbedding(modelId, rev, 10).empty(),
            "missing embeddings should be empty after indexing");

    // 1. Pure semantic search (query close to cyberpunk-night)
    {
      SemanticSearchRequest req;
      req.modelId = modelId;
      req.modelRevision = rev;
      req.queryVector = {0.0F, 0.1F, 1.0F, 0.1F};
      req.limit = 10;
      const auto res = db.searchSemanticEmbeddings(req);
      require(res.totalIndexedCount == 4 && res.scannedCount == 4 && res.hits.size() == 4,
              "semantic search hit count mismatch");
      require(res.hits[0].image.uuid == uuid(103) && res.hits[0].score > 0.98,
              "top semantic hit should be cyberpunk-night");
      require(!res.hits[0].image.dominantColors.empty(),
              "semantic hit should hydrate dominant colors");
    }

    // 2. Deterministic filter x semantic rerank (collection + landscape + color bucket)
    {
      SemanticSearchRequest req;
      req.modelId = modelId;
      req.modelRevision = rev;
      req.queryVector = {0.95F, 0.30F, 0.05F, 0.02F};
      req.excludeImageUuids = {uuid(101)};  // e.g. "find similar" excluding anchor
      CatalogImageQuery filter;
      filter.collectionUuid = colA;
      filter.orientation = ImageOrientation::landscape;
      filter.colorBuckets = {3};
      req.filter = filter;
      req.limit = 10;
      const auto res = db.searchSemanticEmbeddings(req);
      require(res.totalIndexedCount == 4 && res.scannedCount == 1 && res.hits.size() == 1,
              "filtered semantic search should scan only 1 non-excluded candidate");
      require(res.hits[0].image.uuid == uuid(102) && res.hits[0].score > 0.99,
              "filtered find-similar should return forest-variant");
    }

    // 3. L3 semantic neighbor clustering + duplicate_exclusions respect
    {
      SemanticClusterRequest req;
      req.modelId = modelId;
      req.modelRevision = rev;
      req.minimumSimilarity = 0.95;
      const auto clusters = db.findSemanticNeighborClusters(req);
      require(clusters.size() == 1 && clusters[0].members.size() == 2 &&
                  clusters[0].anchorImageUuid == uuid(101) &&
                  clusters[0].members[1].imageUuid == uuid(102) &&
                  clusters[0].averageSimilarity > 0.99,
              "expected forest-sunrise and forest-variant to cluster together");

      // Respect duplicate_exclusions
      db.excludeDuplicatePair(uuid(101), uuid(102), 4000);
      const auto afterExclude = db.findSemanticNeighborClusters(req);
      require(afterExclude.empty(),
              "excluded pair must not appear in L3 semantic clusters");

      // Transitive exclusion test: bridge image similar to both 101 and 102
      // must not pull the excluded pair (101, 102) into the same cluster.
      (void)db.addDesktopImageAsset(makeImage(5, "forest-bridge.png", 1920, 1080, 3), colA);
      db.upsertImageEmbedding(makeEmbedding(uuid(105), modelId, rev,
                                            {0.94F, 0.32F, 0.06F, 0.025F},
                                            EmbeddingQuantization::fp16, 3005));
      const auto bridgeClusters = db.findSemanticNeighborClusters(req);
      for (const auto& cluster : bridgeClusters) {
        bool has101 = false;
        bool has102 = false;
        for (const auto& m : cluster.members) {
          if (m.imageUuid == uuid(101)) has101 = true;
          if (m.imageUuid == uuid(102)) has102 = true;
        }
        require(!(has101 && has102),
                "excluded pair must not be transitively merged in L3 cluster");
      }
    }

    // 3b. SemanticIndexCache invalidation: cross-connection external write
    // (PRAGMA data_version), image deletion, and model delete.
    {
      (void)db.addDesktopImageAsset(makeImage(6, "external-worker.png", 1024, 1024, 2), colB);
      SemanticSearchRequest cacheReq;
      cacheReq.modelId = modelId;
      cacheReq.modelRevision = rev;
      cacheReq.queryVector = {0.0F, 0.0F, 0.0F, 1.0F};
      cacheReq.limit = 10;
      const auto beforeExt = db.searchSemanticEmbeddings(cacheReq);
      require(beforeExt.totalIndexedCount == 5,
              "expected 5 indexed embeddings before external connection write");

      {
        CatalogDatabase extDb = CatalogDatabase::open(dbPath);
        extDb.upsertImageEmbedding(makeEmbedding(uuid(106), modelId, rev,
                                                 {0.0F, 0.0F, 0.0F, 1.0F},
                                                 EmbeddingQuantization::fp16, 3010));
      }
      const auto afterExt = db.searchSemanticEmbeddings(cacheReq);
      require(afterExt.totalIndexedCount == 6 && !afterExt.hits.empty() &&
                  afterExt.hits[0].image.uuid == uuid(106),
              "semantic cache did not invalidate after external connection write");

      db.deleteDesktopImageRecord(uuid(105), uuid(205));
      const auto afterDeleteImg = db.searchSemanticEmbeddings(cacheReq);
      require(afterDeleteImg.totalIndexedCount == 5,
              "semantic cache did not invalidate after image deletion");
    }

    // 3c. P0-4: Semantic clustering enforces maxCandidateCount before O(N^2) scan
    {
      SemanticClusterRequest cappedReq;
      cappedReq.modelId = modelId;
      cappedReq.modelRevision = rev;
      cappedReq.minimumSimilarity = 0.90;
      cappedReq.maxCandidateCount = 3;  // 5 images currently indexed
      bool threwScopeTooLarge = false;
      try {
        static_cast<void>(db.findSemanticNeighborClusters(cappedReq));
      } catch (const SemanticClusterScopeTooLarge& err) {
        threwScopeTooLarge =
            (err.candidateCount() == 5 && err.maxCandidateCount() == 3);
      }
      require(threwScopeTooLarge,
              "findSemanticNeighborClusters must throw SemanticClusterScopeTooLarge when exceeding cap");

      // Narrowing to colA (2 indexed images) succeeds under the same cap.
      cappedReq.collectionUuid = colA;
      const auto scopedClusters = db.findSemanticNeighborClusters(cappedReq);
      static_cast<void>(scopedClusters);
    }

    // 3d. P0-3: Same-path overwrite invalidates stale embeddings & fingerprints
    // while preserving user attributes, while unchanged re-import keeps embeddings.
    {
      // Attach user attributes + fingerprint to image 101 (forest-sunrise.png)
      (void)db.updateImageUserAttributes(uuid(101), true, 5, "keep-my-note", 4100);
      ImageFingerprint fp;
      fp.imageUuid = uuid(101);
      fp.exactHashAlgorithm = "sha256";
      fp.contentHash.assign(32, 0xABU);
      fp.perceptualHash = 0x123456789ABCDEF0ULL;
      fp.differenceHash = 0x0FEDCBA987654321ULL;
      fp.analysisVersion = 1;
      fp.updatedAt = 4101;
      db.updateImageFingerprint(fp);
      require(db.findImageFingerprint(uuid(101)).has_value(),
              "expected fingerprint before overwrite");

      // Unchanged re-import at same path (same size/mtime/dims) keeps embedding & fingerprint
      NewImageAsset unchanged = makeImage(1, "forest-sunrise.png", 1920, 1080, 3);
      unchanged.imageUuid = uuid(901);
      unchanged.assetUuid = uuid(902);
      const auto unchangedRes = db.importDesktopImageAsset(unchanged, colA);
      require(!unchangedRes.created && unchangedRes.imageUuid == uuid(101),
              "unchanged re-import should reuse existing image");
      require(db.findImageEmbedding(uuid(101), modelId, rev).has_value(),
              "unchanged re-import must not invalidate embedding");
      require(db.findImageFingerprint(uuid(101)).has_value(),
              "unchanged re-import must not invalidate fingerprint");

      // Overwrite at same path with changed fileSize & modifiedAt
      NewImageAsset overwritten = makeImage(1, "forest-sunrise.png", 2560, 1440, 5);
      overwritten.imageUuid = uuid(903);
      overwritten.assetUuid = uuid(904);
      overwritten.fileSize = 8192;
      overwritten.modifiedAt = 9999;
      const auto overwriteRes = db.importDesktopImageAsset(overwritten, colA);
      require(!overwriteRes.created && overwriteRes.imageUuid == uuid(101),
              "same-path overwrite should keep stable image UUID");
      require(!db.findImageEmbedding(uuid(101), modelId, rev).has_value(),
              "same-path overwrite must invalidate stale embedding");
      require(!db.findImageFingerprint(uuid(101)).has_value(),
              "same-path overwrite must invalidate stale fingerprint");

      // SemanticIndexCache must reflect the invalidation immediately
      SemanticSearchRequest afterOverwriteReq;
      afterOverwriteReq.modelId = modelId;
      afterOverwriteReq.modelRevision = rev;
      afterOverwriteReq.queryVector = {0.95F, 0.30F, 0.05F, 0.02F};
      afterOverwriteReq.limit = 10;
      const auto afterOverwriteSearch = db.searchSemanticEmbeddings(afterOverwriteReq);
      require(afterOverwriteSearch.totalIndexedCount == 4,
              "semantic cache must drop overwritten image immediately");

      // User attributes & collection membership must be preserved
      const auto summaryAfter = db.findImageSummaries({uuid(101)});
      require(summaryAfter.size() == 1 && summaryAfter[0].favorite &&
                  summaryAfter[0].rating == 5 &&
                  summaryAfter[0].note == "keep-my-note",
              "same-path overwrite must preserve user favorite/rating/note");
    }

    // 3b. Invalidate on external commits, including vector replacements that
    // preserve the timestamp, image ID, and row count.
    {
      SemanticSearchRequest warmReq;
      warmReq.modelId = modelId;
      warmReq.modelRevision = rev;
      warmReq.queryVector = {0.0F, 1.0F, 0.0F, 0.0F};
      warmReq.limit = 10;
      static_cast<void>(db.searchSemanticEmbeddings(warmReq));
      const std::uint64_t loadsBefore = db.semanticCacheLoadCountForTesting();
      require(loadsBefore >= 1, "expected semantic cache to be loaded");

      // Open a separate connection (simulating CLI tagging/favorite update)
      {
        auto external = CatalogDatabase::open(dbPath);
        static_cast<void>(external.updateImageUserAttributes(
            uuid(102), true, 4, "cli-note", 9999));
      }
      const auto afterMetaWrite = db.searchSemanticEmbeddings(warmReq);
      require(afterMetaWrite.totalIndexedCount == 4,
              "external metadata write should preserve indexed count");
      require(db.semanticCacheLoadCountForTesting() == loadsBefore + 1,
              "external commit must invalidate the semantic cache");

      // Now an external connection inserts a new embedding -> must reload
      {
        auto external = CatalogDatabase::open(dbPath);
        external.upsertImageEmbedding(makeEmbedding(
            uuid(101), modelId, rev, {0.0F, 1.0F, 0.0F, 0.0F},
            EmbeddingQuantization::fp16, 10001));
      }
      const auto afterEmbWrite = db.searchSemanticEmbeddings(warmReq);
      require(afterEmbWrite.totalIndexedCount == 5,
              "external embedding write must be visible on next search");
      require(afterEmbWrite.hits.front().image.uuid == uuid(101),
              "fixture embedding must be the nearest vector");
      {
        auto external = CatalogDatabase::open(dbPath);
        external.upsertImageEmbedding(makeEmbedding(
            uuid(101), modelId, rev, {0.0F, -1.0F, 0.0F, 0.0F},
            EmbeddingQuantization::fp16, 10001));
      }
      const auto afterReplacement = db.searchSemanticEmbeddings(warmReq);
      require(afterReplacement.totalIndexedCount == 5 &&
                  afterReplacement.hits.front().image.uuid != uuid(101) &&
                  db.semanticCacheLoadCountForTesting() == loadsBefore + 3,
              "same-timestamp external replacement must update semantic ranking");
    }

    // 4. Delete embeddings for model & verify keyset cursor pagination over missing embeddings
    require(db.deleteImageEmbeddingsForModel(modelId, rev) == 5,
            "expected 5 embeddings deleted");
    require(db.listEmbeddingModels().empty(),
            "embedding models should be empty after delete");
    {
      std::vector<std::string> pagedUuids;
      std::optional<MissingEmbeddingCursor> cursor;
      for (;;) {
        const auto page = db.listImageUuidsMissingEmbeddingPage(
            modelId, rev, 2, std::nullopt, cursor);
        pagedUuids.insert(pagedUuids.end(), page.imageUuids.begin(),
                          page.imageUuids.end());
        if (!page.nextCursor) break;
        cursor = page.nextCursor;
      }
      require(pagedUuids.size() == 5,
              "keyset pagination over missing embeddings should visit all 5 images");
    }
    {
      SemanticSearchRequest afterClearReq;
      afterClearReq.modelId = modelId;
      afterClearReq.modelRevision = rev;
      afterClearReq.queryVector = {0.0F, 0.0F, 0.0F, 1.0F};
      afterClearReq.limit = 10;
      const auto afterClear = db.searchSemanticEmbeddings(afterClearReq);
      require(afterClear.totalIndexedCount == 0 && afterClear.hits.empty(),
              "semantic cache should be empty after deleting model embeddings");
    }
    }

    fs::remove_all(tagger::core::pathForDirectoryTraversal(root));
    std::cout << "catalog_embeddings_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(tagger::core::pathForDirectoryTraversal(root), ignored);
    std::cerr << "catalog_embeddings_test failed: " << error.what() << '\n';
    return 1;
  }
}
