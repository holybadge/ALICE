#include "catalog_database_internal.hpp"

#include "tagger/inference/embedding_engine.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tagger::catalog {
using namespace detail;

namespace {

void requireModelKey(std::string_view value, const char* role) {
  if (value.empty() || value.size() > 128) {
    throw std::invalid_argument(std::string(role) +
                                " must be between 1 and 128 characters");
  }
}

void validateEmbeddingInput(const ImageEmbeddingInput& embedding) {
  requireUuid(embedding.imageUuid, "embedding image UUID");
  requireModelKey(embedding.modelId, "embedding model ID");
  requireModelKey(embedding.modelRevision, "embedding model revision");
  if (embedding.dimension == 0 || embedding.dimension > 16384) {
    throw std::invalid_argument("embedding dimension must be within [1, 16384]");
  }
  const std::size_t expectedBytes =
      inference::embeddingByteSize(embedding.quantization, embedding.dimension);
  if (embedding.vectorBlob.size() != expectedBytes) {
    throw std::invalid_argument(
        "embedding vector blob size does not match quantization and dimension");
  }
  if (!std::isfinite(embedding.scale) || embedding.scale <= 0.0F) {
    throw std::invalid_argument("embedding scale must be finite and positive");
  }
  if (!std::isfinite(embedding.l2Norm) || embedding.l2Norm <= 0.0F) {
    throw std::invalid_argument("embedding L2 norm must be finite and positive");
  }
}

ImageEmbeddingRecord readEmbeddingRow(sqlite3_stmt* statement) {
  ImageEmbeddingRecord record;
  record.imageId = sqlite3_column_int64(statement, 0);
  record.imageUuid = std::string(columnText(statement, 1));
  record.modelId = std::string(columnText(statement, 2));
  record.modelRevision = std::string(columnText(statement, 3));
  record.dimension = static_cast<std::size_t>(sqlite3_column_int64(statement, 4));
  record.quantization =
      inference::parseEmbeddingQuantization(columnText(statement, 5));
  const int blobBytes = sqlite3_column_bytes(statement, 6);
  const auto* blobData =
      static_cast<const std::uint8_t*>(sqlite3_column_blob(statement, 6));
  if (blobBytes <= 0 || blobData == nullptr) {
    throw std::runtime_error("catalog contains an empty embedding vector blob");
  }
  record.vectorBlob.assign(blobData, blobData + blobBytes);
  record.scale = static_cast<float>(sqlite3_column_double(statement, 7));
  record.l2Norm = static_cast<float>(sqlite3_column_double(statement, 8));
  record.createdAt = sqlite3_column_int64(statement, 9);
  record.updatedAt = sqlite3_column_int64(statement, 10);
  return record;
}

struct ImageIdPair {
  std::int64_t a = 0;
  std::int64_t b = 0;
  bool operator==(const ImageIdPair&) const = default;
};

struct ImageIdPairHash {
  std::size_t operator()(const ImageIdPair& pair) const noexcept {
    const std::size_t h1 = std::hash<std::int64_t>{}(pair.a);
    const std::size_t h2 = std::hash<std::int64_t>{}(pair.b);
    return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6U) + (h1 >> 2U));
  }
};

std::int64_t readSqliteDataVersion(sqlite3* database) {
  Statement stmt(database, "PRAGMA data_version");
  return stmt.step() == SQLITE_ROW ? sqlite3_column_int64(stmt.get(), 0) : -1;
}

}  // namespace

void CatalogDatabase::SemanticIndexCache::ensureLoaded(
    sqlite3* database, std::string_view reqModelId,
    std::string_view reqModelRevision) {
  const std::int64_t dataVersion = readSqliteDataVersion(database);
  const std::uint64_t localGen =
      localGeneration.load(std::memory_order_acquire);
  if (valid && modelId == reqModelId && modelRevision == reqModelRevision &&
      cachedGeneration == localGen) {
    if (sqliteDataVersion == dataVersion) {
      return;
    }
    // External SQLite writers (e.g. CLI tagging/rating) bump PRAGMA data_version
    // even when image_embeddings is untouched. Probe the per-model fingerprint
    // before discarding the hot vector matrix.
    Statement probeStmt(
        database,
        "SELECT COUNT(*), COALESCE(MAX(updated_at),0), "
        "COALESCE(SUM(updated_at),0), COALESCE(SUM(image_id),0) "
        "FROM image_embeddings WHERE model_id=? AND model_revision=?");
    probeStmt.bindText(1, reqModelId);
    probeStmt.bindText(2, reqModelRevision);
    if (probeStmt.step() == SQLITE_ROW) {
      const auto rowCount =
          static_cast<std::size_t>(sqlite3_column_int64(probeStmt.get(), 0));
      const std::int64_t maxUpdatedAt = sqlite3_column_int64(probeStmt.get(), 1);
      const std::int64_t updatedAtSum = sqlite3_column_int64(probeStmt.get(), 2);
      const std::int64_t imageIdSum = sqlite3_column_int64(probeStmt.get(), 3);
      if (rowCount == cachedRowCount && maxUpdatedAt == cachedMaxUpdatedAt &&
          updatedAtSum == cachedUpdatedAtSum &&
          imageIdSum == cachedImageIdSum) {
        sqliteDataVersion = dataVersion;
        return;
      }
    }
  }

  valid = false;
  imageIds.clear();
  rowQuant.clear();
  rowOffset.clear();
  rowScale.clear();
  fp16Data.clear();
  int8Data.clear();
  fp32Data.clear();
  denseIdToRow.clear();
  sparseIdToRow.clear();
  dimension = 0;
  maxDenseImageId = 0;
  uniformFp16 = false;
  uniformInt8 = false;
  uniformFp32 = false;

  Statement countStmt(
      database,
      "SELECT COUNT(*), COALESCE(MIN(dimension),0), "
      "SUM(CASE WHEN quantization='fp16' THEN 1 ELSE 0 END), "
      "SUM(CASE WHEN quantization='int8' THEN 1 ELSE 0 END), "
      "SUM(CASE WHEN quantization='fp32' THEN 1 ELSE 0 END), "
      "COALESCE(MAX(updated_at),0), COALESCE(SUM(updated_at),0), "
      "COALESCE(SUM(image_id),0) "
      "FROM image_embeddings WHERE model_id=? AND model_revision=?");
  countStmt.bindText(1, reqModelId);
  countStmt.bindText(2, reqModelRevision);
  std::size_t totalRows = 0;
  std::size_t firstDim = 0;
  std::size_t fp16Rows = 0;
  std::size_t int8Rows = 0;
  std::size_t fp32Rows = 0;
  std::int64_t maxUpdatedAt = 0;
  std::int64_t updatedAtSum = 0;
  std::int64_t imageIdSum = 0;
  if (countStmt.step() == SQLITE_ROW) {
    totalRows = static_cast<std::size_t>(sqlite3_column_int64(countStmt.get(), 0));
    firstDim = static_cast<std::size_t>(sqlite3_column_int64(countStmt.get(), 1));
    fp16Rows = static_cast<std::size_t>(sqlite3_column_int64(countStmt.get(), 2));
    int8Rows = static_cast<std::size_t>(sqlite3_column_int64(countStmt.get(), 3));
    fp32Rows = static_cast<std::size_t>(sqlite3_column_int64(countStmt.get(), 4));
    maxUpdatedAt = sqlite3_column_int64(countStmt.get(), 5);
    updatedAtSum = sqlite3_column_int64(countStmt.get(), 6);
    imageIdSum = sqlite3_column_int64(countStmt.get(), 7);
  }

  if (totalRows > 0) {
    imageIds.reserve(totalRows);
    rowQuant.reserve(totalRows);
    rowOffset.reserve(totalRows);
    rowScale.reserve(totalRows);
    fp16Data.reserve(fp16Rows * firstDim * sizeof(std::uint16_t));
    int8Data.reserve(int8Rows * firstDim);
    fp32Data.reserve(fp32Rows * firstDim);

    Statement stmt(
        database,
        "SELECT image_id,dimension,quantization,vector_blob,scale "
        "FROM image_embeddings WHERE model_id=? AND model_revision=?");
    stmt.bindText(1, reqModelId);
    stmt.bindText(2, reqModelRevision);

    std::int64_t maxId = 0;
    while (stmt.step() == SQLITE_ROW) {
      const std::int64_t imageId = sqlite3_column_int64(stmt.get(), 0);
      const auto rowDim =
          static_cast<std::size_t>(sqlite3_column_int64(stmt.get(), 1));
      if (dimension == 0) {
        dimension = rowDim;
      } else if (rowDim != dimension) {
        throw std::runtime_error("inconsistent embedding dimensions for model");
      }
      const auto quantization =
          inference::parseEmbeddingQuantization(columnText(stmt.get(), 2));
      const int blobBytes = sqlite3_column_bytes(stmt.get(), 3);
      const auto* blobData =
          static_cast<const std::uint8_t*>(sqlite3_column_blob(stmt.get(), 3));
      const std::size_t expectedBytes =
          inference::embeddingByteSize(quantization, dimension);
      if (blobData == nullptr ||
          static_cast<std::size_t>(blobBytes) != expectedBytes) {
        throw std::runtime_error("stored embedding vector blob size is corrupt");
      }
      const float scale = static_cast<float>(sqlite3_column_double(stmt.get(), 4));

      imageIds.push_back(imageId);
      rowScale.push_back(scale);
      if (quantization == inference::EmbeddingQuantization::fp16) {
        rowQuant.push_back(0);
        rowOffset.push_back(fp16Data.size());
        fp16Data.insert(fp16Data.end(), blobData, blobData + expectedBytes);
      } else if (quantization == inference::EmbeddingQuantization::int8) {
        rowQuant.push_back(1);
        rowOffset.push_back(int8Data.size());
        int8Data.insert(int8Data.end(), blobData, blobData + expectedBytes);
      } else {
        rowQuant.push_back(2);
        const std::size_t floatOffset = fp32Data.size();
        rowOffset.push_back(floatOffset);
        fp32Data.resize(floatOffset + dimension);
        const auto decoded = inference::decodeEmbeddingFp32(
            std::span<const std::uint8_t>(blobData, expectedBytes));
        std::copy(decoded.begin(), decoded.end(),
                  fp32Data.begin() + static_cast<std::ptrdiff_t>(floatOffset));
      }
      if (imageId > maxId) maxId = imageId;
    }

    uniformFp16 = !imageIds.empty() && int8Data.empty() && fp32Data.empty();
    uniformInt8 = !imageIds.empty() && fp16Data.empty() && fp32Data.empty();
    uniformFp32 = !imageIds.empty() && fp16Data.empty() && int8Data.empty();
    const std::size_t denseLimit = std::min<std::size_t>(
        std::max<std::size_t>(imageIds.size() * 4U, 262144U), 4000000U);
    if (maxId > 0 && static_cast<std::size_t>(maxId) <= denseLimit) {
      maxDenseImageId = maxId;
      denseIdToRow.assign(static_cast<std::size_t>(maxId) + 1U, -1);
      for (std::size_t row = 0; row < imageIds.size(); ++row) {
        const std::int64_t id = imageIds[row];
        if (id >= 0 && id <= maxId) {
          denseIdToRow[static_cast<std::size_t>(id)] =
              static_cast<std::int32_t>(row);
        }
      }
    } else if (!imageIds.empty()) {
      sparseIdToRow.reserve(imageIds.size());
      for (std::size_t row = 0; row < imageIds.size(); ++row) {
        sparseIdToRow.emplace(imageIds[row], static_cast<std::int32_t>(row));
      }
    }
  } else {
    std::vector<std::int64_t>{}.swap(imageIds);
    std::vector<std::uint8_t>{}.swap(rowQuant);
    std::vector<std::size_t>{}.swap(rowOffset);
    std::vector<float>{}.swap(rowScale);
    std::vector<std::uint8_t>{}.swap(fp16Data);
    std::vector<std::uint8_t>{}.swap(int8Data);
    std::vector<float>{}.swap(fp32Data);
    std::vector<std::int32_t>{}.swap(denseIdToRow);
    std::unordered_map<std::int64_t, std::int32_t>{}.swap(sparseIdToRow);
  }

  modelId = std::string(reqModelId);
  modelRevision = std::string(reqModelRevision);
  sqliteDataVersion = dataVersion;
  cachedGeneration = localGen;
  cachedRowCount = totalRows;
  cachedMaxUpdatedAt = maxUpdatedAt;
  cachedUpdatedAtSum = updatedAtSum;
  cachedImageIdSum = imageIdSum;
  loadCount.fetch_add(1, std::memory_order_relaxed);
  valid = true;
}

std::uint64_t CatalogDatabase::semanticCacheLoadCountForTesting() const noexcept {
  return semanticCache_
             ? semanticCache_->loadCount.load(std::memory_order_relaxed)
             : 0;
}

void CatalogDatabase::upsertImageEmbedding(const ImageEmbeddingInput& embedding) {
  (void)upsertImageEmbeddings(std::vector<ImageEmbeddingInput>{embedding});
}

std::size_t CatalogDatabase::upsertImageEmbeddings(
    const std::vector<ImageEmbeddingInput>& embeddings) {
  if (embeddings.empty()) return 0;
  for (const auto& embedding : embeddings) {
    validateEmbeddingInput(embedding);
  }

  Transaction transaction(connection_.get());
  Statement statement(
      connection_.get(),
      "INSERT INTO image_embeddings("
      "image_id,model_id,model_revision,dimension,quantization,vector_blob,"
      "scale,l2_norm,created_at,updated_at) "
      "VALUES(?,?,?,?,?,?,?,?,?,?) "
      "ON CONFLICT(model_id,model_revision,image_id) DO UPDATE SET "
      "dimension=excluded.dimension,"
      "quantization=excluded.quantization,"
      "vector_blob=excluded.vector_blob,"
      "scale=excluded.scale,"
      "l2_norm=excluded.l2_norm,"
      "updated_at=excluded.updated_at");

  std::size_t count = 0;
  for (const auto& embedding : embeddings) {
    const std::int64_t imageId =
        requireId(connection_.get(), "images", embedding.imageUuid);
    statement.reset();
    statement.bindInteger(1, imageId);
    statement.bindText(2, embedding.modelId);
    statement.bindText(3, embedding.modelRevision);
    statement.bindInteger(4, checkedInteger(embedding.dimension, "dimension"));
    statement.bindText(5, inference::embeddingQuantizationName(embedding.quantization));
    statement.bindBlob(6, embedding.vectorBlob.data(), embedding.vectorBlob.size());
    statement.bindReal(7, static_cast<double>(embedding.scale));
    statement.bindReal(8, static_cast<double>(embedding.l2Norm));
    statement.bindInteger(9, embedding.updatedAt);
    statement.bindInteger(10, embedding.updatedAt);
    if (statement.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to upsert image embedding");
    }
    ++count;
  }
  transaction.commit();
  if (semanticCache_) semanticCache_->invalidate();
  return count;
}

std::optional<ImageEmbeddingRecord> CatalogDatabase::findImageEmbedding(
    std::string_view imageUuid, std::string_view modelId,
    std::string_view modelRevision) const {
  requireUuid(imageUuid, "embedding image UUID");
  requireModelKey(modelId, "embedding model ID");
  requireModelKey(modelRevision, "embedding model revision");

  Statement statement(
      connection_.get(),
      "SELECT ie.image_id,i.uuid,ie.model_id,ie.model_revision,ie.dimension,"
      "ie.quantization,ie.vector_blob,ie.scale,ie.l2_norm,ie.created_at,"
      "ie.updated_at "
      "FROM image_embeddings ie JOIN images i ON i.id=ie.image_id "
      "WHERE i.uuid=? AND ie.model_id=? AND ie.model_revision=?");
  statement.bindText(1, imageUuid);
  statement.bindText(2, modelId);
  statement.bindText(3, modelRevision);
  if (statement.step() != SQLITE_ROW) return std::nullopt;
  return readEmbeddingRow(statement.get());
}

std::vector<ImageEmbeddingRecord> CatalogDatabase::findImageEmbeddingsBatch(
    const std::vector<std::string>& imageUuids, std::string_view modelId,
    std::string_view modelRevision) const {
  requireModelKey(modelId, "embedding model ID");
  requireModelKey(modelRevision, "embedding model revision");
  if (imageUuids.empty()) return {};
  if (imageUuids.size() > 500) {
    throw std::invalid_argument("embedding batch lookup accepts at most 500 images");
  }
  std::unordered_set<std::string> unique;
  unique.reserve(imageUuids.size());
  for (const auto& uuid : imageUuids) {
    requireUuid(uuid, "embedding image UUID");
    if (!unique.insert(uuid).second) {
      throw std::invalid_argument("embedding batch lookup image UUIDs must be unique");
    }
  }

  const std::string sql =
      "SELECT ie.image_id,i.uuid,ie.model_id,ie.model_revision,ie.dimension,"
      "ie.quantization,ie.vector_blob,ie.scale,ie.l2_norm,ie.created_at,"
      "ie.updated_at "
      "FROM image_embeddings ie JOIN images i ON i.id=ie.image_id "
      "WHERE ie.model_id=? AND ie.model_revision=? AND i.uuid IN (" +
      placeholders(imageUuids.size()) + ") ORDER BY ie.image_id";
  Statement statement(connection_.get(), sql.c_str());
  statement.bindText(1, modelId);
  statement.bindText(2, modelRevision);
  for (std::size_t i = 0; i < imageUuids.size(); ++i) {
    statement.bindText(static_cast<int>(i + 3), imageUuids[i]);
  }
  std::vector<ImageEmbeddingRecord> result;
  while (statement.step() == SQLITE_ROW) {
    result.push_back(readEmbeddingRow(statement.get()));
  }
  return result;
}

std::vector<EmbeddingModelSummary> CatalogDatabase::listEmbeddingModels() const {
  Statement statement(
      connection_.get(),
      "SELECT model_id,model_revision,MIN(dimension),MIN(quantization),"
      "COUNT(*),MAX(updated_at) "
      "FROM image_embeddings "
      "GROUP BY model_id,model_revision "
      "ORDER BY MAX(updated_at) DESC,model_id,model_revision");
  std::vector<EmbeddingModelSummary> result;
  while (statement.step() == SQLITE_ROW) {
    EmbeddingModelSummary summary;
    summary.modelId = std::string(columnText(statement.get(), 0));
    summary.modelRevision = std::string(columnText(statement.get(), 1));
    summary.dimension =
        static_cast<std::size_t>(sqlite3_column_int64(statement.get(), 2));
    summary.quantization =
        inference::parseEmbeddingQuantization(columnText(statement.get(), 3));
    summary.imageCount =
        static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 4));
    summary.updatedAt = sqlite3_column_int64(statement.get(), 5);
    result.push_back(std::move(summary));
  }
  return result;
}

std::vector<std::string> CatalogDatabase::listImageUuidsMissingEmbedding(
    std::string_view modelId, std::string_view modelRevision, std::size_t limit,
    std::optional<std::string_view> collectionUuid) const {
  return listImageUuidsMissingEmbeddingPage(
             modelId, modelRevision, limit, collectionUuid, std::nullopt)
      .imageUuids;
}

MissingEmbeddingPage CatalogDatabase::listImageUuidsMissingEmbeddingPage(
    std::string_view modelId, std::string_view modelRevision, std::size_t limit,
    std::optional<std::string_view> collectionUuid,
    std::optional<MissingEmbeddingCursor> cursor) const {
  requireModelKey(modelId, "embedding model ID");
  requireModelKey(modelRevision, "embedding model revision");
  if (limit == 0 || limit > 10000) {
    throw std::invalid_argument("missing embedding limit must be within [1, 10000]");
  }
  std::optional<std::int64_t> collectionId;
  if (collectionUuid) {
    requireUuid(*collectionUuid, "collection UUID");
    collectionId = requireId(connection_.get(), "collections", *collectionUuid);
  }

  std::string sql =
      "SELECT i.uuid,i.imported_at,i.id FROM images i "
      "WHERE i.availability='available' "
      "AND NOT EXISTS (SELECT 1 FROM image_embeddings ie "
      "WHERE ie.model_id=? AND ie.model_revision=? AND ie.image_id=i.id)";
  if (collectionId) {
    sql += " AND EXISTS (SELECT 1 FROM collection_images ci "
           "WHERE ci.collection_id=? AND ci.image_id=i.id)";
  }
  if (cursor) {
    sql += " AND (i.imported_at < ? OR (i.imported_at = ? AND i.id < ?))";
  }
  sql += " ORDER BY i.imported_at DESC,i.id DESC LIMIT ?";

  Statement statement(connection_.get(), sql.c_str());
  int bind = 1;
  statement.bindText(bind++, modelId);
  statement.bindText(bind++, modelRevision);
  if (collectionId) {
    statement.bindInteger(bind++, *collectionId);
  }
  if (cursor) {
    statement.bindInteger(bind++, cursor->importedAt);
    statement.bindInteger(bind++, cursor->importedAt);
    statement.bindInteger(bind++, cursor->imageRowId);
  }
  statement.bindInteger(bind++, checkedInteger(limit, "missing embedding limit"));

  MissingEmbeddingPage page;
  std::optional<MissingEmbeddingCursor> lastCursor;
  while (statement.step() == SQLITE_ROW) {
    page.imageUuids.emplace_back(columnText(statement.get(), 0));
    lastCursor = MissingEmbeddingCursor{
        sqlite3_column_int64(statement.get(), 1),
        sqlite3_column_int64(statement.get(), 2),
    };
  }
  if (page.imageUuids.size() == limit && lastCursor) {
    page.nextCursor = lastCursor;
  }
  return page;
}

std::uint64_t CatalogDatabase::countImagesMissingEmbedding(
    std::string_view modelId, std::string_view modelRevision,
    std::optional<std::string_view> collectionUuid) const {
  requireModelKey(modelId, "embedding model ID");
  requireModelKey(modelRevision, "embedding model revision");
  std::optional<std::int64_t> collectionId;
  if (collectionUuid) {
    requireUuid(*collectionUuid, "collection UUID");
    collectionId = requireId(connection_.get(), "collections", *collectionUuid);
  }

  std::string sql =
      "SELECT COUNT(*) FROM images i "
      "WHERE i.availability='available' "
      "AND NOT EXISTS (SELECT 1 FROM image_embeddings ie "
      "WHERE ie.model_id=? AND ie.model_revision=? AND ie.image_id=i.id)";
  if (collectionId) {
    sql += " AND EXISTS (SELECT 1 FROM collection_images ci "
           "WHERE ci.collection_id=? AND ci.image_id=i.id)";
  }

  Statement statement(connection_.get(), sql.c_str());
  int bind = 1;
  statement.bindText(bind++, modelId);
  statement.bindText(bind++, modelRevision);
  if (collectionId) {
    statement.bindInteger(bind++, *collectionId);
  }
  if (statement.step() != SQLITE_ROW) {
    return 0;
  }
  const std::int64_t count = sqlite3_column_int64(statement.get(), 0);
  return count > 0 ? static_cast<std::uint64_t>(count) : 0U;
}

std::size_t CatalogDatabase::deleteImageEmbeddingsForModel(
    std::string_view modelId, std::string_view modelRevision) {
  requireModelKey(modelId, "embedding model ID");
  requireModelKey(modelRevision, "embedding model revision");
  Transaction transaction(connection_.get());
  Statement statement(
      connection_.get(),
      "DELETE FROM image_embeddings WHERE model_id=? AND model_revision=?");
  statement.bindText(1, modelId);
  statement.bindText(2, modelRevision);
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to delete model embeddings");
  }
  const int deleted = sqlite3_changes(connection_.get());
  transaction.commit();
  if (deleted > 0 && semanticCache_) semanticCache_->clearAndRelease();
  return deleted > 0 ? static_cast<std::size_t>(deleted) : 0;
}

SemanticSearchResult CatalogDatabase::searchSemanticEmbeddings(
    const SemanticSearchRequest& request) const {
  requireModelKey(request.modelId, "semantic search model ID");
  requireModelKey(request.modelRevision, "semantic search model revision");
  if (request.limit == 0 || request.limit > 500) {
    throw std::invalid_argument("semantic search limit must be within [1, 500]");
  }
  if (request.minimumScore &&
      (!std::isfinite(*request.minimumScore) ||
       *request.minimumScore < -1.0 || *request.minimumScore > 1.0)) {
    throw std::invalid_argument("semantic search minimumScore must be within [-1, 1]");
  }
  std::vector<float> unitQuery = request.queryVector;
  (void)inference::l2Normalize(unitQuery);

  std::unordered_set<std::int64_t> excludedIds;
  if (!request.excludeImageUuids.empty()) {
    excludedIds.reserve(request.excludeImageUuids.size());
    constexpr std::size_t kChunk = 500;
    for (std::size_t start = 0; start < request.excludeImageUuids.size();
         start += kChunk) {
      const std::size_t count =
          std::min(kChunk, request.excludeImageUuids.size() - start);
      for (std::size_t i = 0; i < count; ++i) {
        requireUuid(request.excludeImageUuids[start + i], "excluded image UUID");
      }
      const std::string exSql =
          "SELECT id FROM images WHERE uuid IN (" + placeholders(count) + ")";
      Statement exStmt(connection_.get(), exSql.c_str());
      for (std::size_t i = 0; i < count; ++i) {
        exStmt.bindText(static_cast<int>(i + 1),
                        request.excludeImageUuids[start + i]);
      }
      while (exStmt.step() == SQLITE_ROW) {
        excludedIds.insert(sqlite3_column_int64(exStmt.get(), 0));
      }
    }
  }

  CatalogImageFilterSql filterSql;
  if (request.filter) {
    filterSql = buildCatalogImageFilterSql(connection_.get(), *request.filter);
  }

  struct ScoredRow {
    std::int64_t imageId = 0;
    float score = 0.0F;
  };
  std::vector<ScoredRow> scored;
  SemanticSearchResult result;
  const bool hasMinScore = request.minimumScore.has_value();
  const float minScoreF =
      hasMinScore ? static_cast<float>(*request.minimumScore) : -2.0F;
  const std::size_t dims = unitQuery.size();
  const std::size_t fp16Bytes = dims * sizeof(std::uint16_t);

  {
    auto& cache = *semanticCache_;
    std::lock_guard lock(cache.mutex);
    cache.ensureLoaded(connection_.get(), request.modelId, request.modelRevision);
    const std::size_t cachedCount = cache.imageIds.size();
    result.totalIndexedCount = cachedCount;
    if (cachedCount == 0) {
      return result;
    }
    if (cache.dimension != dims) {
      throw std::invalid_argument(
          "semantic query vector dimension does not match stored embeddings");
    }

    const auto scoreRow = [&](std::size_t row) noexcept -> float {
      if (cache.uniformFp16) {
        return inference::dotProductFp16(
            unitQuery, std::span<const std::uint8_t>(
                           cache.fp16Data.data() + row * fp16Bytes, fp16Bytes));
      }
      if (cache.uniformInt8) {
        return inference::dotProductInt8(
            unitQuery,
            std::span<const std::uint8_t>(cache.int8Data.data() + row * dims,
                                          dims),
            cache.rowScale[row]);
      }
      if (cache.uniformFp32) {
        return inference::dotProductFp32(
            unitQuery,
            std::span<const float>(cache.fp32Data.data() + row * dims, dims));
      }
      const std::uint8_t qKind = cache.rowQuant[row];
      if (qKind == 0) {
        return inference::dotProductFp16(
            unitQuery, std::span<const std::uint8_t>(
                           cache.fp16Data.data() + cache.rowOffset[row],
                           fp16Bytes));
      }
      if (qKind == 1) {
        return inference::dotProductInt8(
            unitQuery,
            std::span<const std::uint8_t>(
                cache.int8Data.data() + cache.rowOffset[row], dims),
            cache.rowScale[row]);
      }
      return inference::dotProductFp32(
          unitQuery,
          std::span<const float>(cache.fp32Data.data() + cache.rowOffset[row],
                                 dims));
    };

    const auto scoreIndicesParallel = [&](const std::vector<std::uint32_t>& rows,
                                          bool scanAll) {
      const std::size_t total = scanAll ? cachedCount : rows.size();
      const unsigned hw = std::thread::hardware_concurrency();
      const std::size_t threads =
          (total >= 16384U && hw > 1U)
              ? std::min<std::size_t>(std::min<unsigned>(hw, 8U), total / 4096U)
              : 1U;
      const auto rowAt = [&](std::size_t pos) noexcept -> std::size_t {
        return scanAll ? pos : static_cast<std::size_t>(rows[pos]);
      };

      if (threads <= 1U) {
        scored.reserve(total);
        for (std::size_t pos = 0; pos < total; ++pos) {
          const std::size_t row = rowAt(pos);
          const std::int64_t imageId = cache.imageIds[row];
          if (scanAll && !excludedIds.empty() && excludedIds.contains(imageId)) {
            continue;
          }
          ++result.scannedCount;
          const float score = scoreRow(row);
          if (hasMinScore && score < minScoreF) continue;
          scored.push_back({imageId, score});
        }
        return;
      }

      if (!hasMinScore && (!scanAll || excludedIds.empty())) {
        result.scannedCount = total;
        scored.resize(total);
        std::vector<std::thread> workers;
        workers.reserve(threads - 1U);
        const std::size_t chunk = (total + threads - 1U) / threads;
        auto work = [&](std::size_t begin, std::size_t end) {
          for (std::size_t pos = begin; pos < end; ++pos) {
            const std::size_t row = rowAt(pos);
            scored[pos] = {cache.imageIds[row], scoreRow(row)};
          }
        };
        for (std::size_t t = 1U; t < threads; ++t) {
          const std::size_t begin = t * chunk;
          if (begin >= total) break;
          workers.emplace_back(work, begin, std::min(total, begin + chunk));
        }
        work(0, std::min(total, chunk));
        for (auto& worker : workers) worker.join();
        return;
      }

      std::vector<std::vector<ScoredRow>> partial(threads);
      std::vector<std::uint64_t> counts(threads, 0);
      std::vector<std::thread> workers;
      workers.reserve(threads - 1U);
      const std::size_t chunk = (total + threads - 1U) / threads;
      auto work = [&](std::size_t t, std::size_t begin, std::size_t end) {
        auto& out = partial[t];
        out.reserve(end - begin);
        std::uint64_t localCount = 0;
        for (std::size_t pos = begin; pos < end; ++pos) {
          const std::size_t row = rowAt(pos);
          const std::int64_t imageId = cache.imageIds[row];
          if (scanAll && !excludedIds.empty() && excludedIds.contains(imageId)) {
            continue;
          }
          ++localCount;
          const float score = scoreRow(row);
          if (hasMinScore && score < minScoreF) continue;
          out.push_back({imageId, score});
        }
        counts[t] = localCount;
      };
      for (std::size_t t = 1U; t < threads; ++t) {
        const std::size_t begin = t * chunk;
        if (begin >= total) break;
        workers.emplace_back(work, t, begin, std::min(total, begin + chunk));
      }
      work(0, 0, std::min(total, chunk));
      for (auto& worker : workers) worker.join();

      std::size_t totalScored = 0;
      for (std::size_t t = 0; t < threads; ++t) {
        result.scannedCount += counts[t];
        totalScored += partial[t].size();
      }
      scored.reserve(totalScored);
      for (auto& bucket : partial) {
        scored.insert(scored.end(), bucket.begin(), bucket.end());
      }
    };

    const bool hasFilter =
        !filterSql.ctePrefix.empty() || !filterSql.whereClauses.empty();
    if (!hasFilter) {
      const std::vector<std::uint32_t> emptyRows;
      scoreIndicesParallel(emptyRows, true);
    } else {
      const std::string sql =
          filterSql.ctePrefix + "SELECT i.id FROM images i WHERE 1=1" +
          filterSql.whereClauses;
      std::vector<QueryValue> values = std::move(filterSql.cteValues);
      for (auto& value : filterSql.whereValues) {
        values.push_back(std::move(value));
      }
      Statement stmt(connection_.get(), sql.c_str());
      bindQueryValues(stmt, values);

      std::vector<std::uint32_t> matchedRows;
      matchedRows.reserve(std::min<std::size_t>(cachedCount, 4096U));
      const bool useDense = !cache.denseIdToRow.empty();
      while (stmt.step() == SQLITE_ROW) {
        const std::int64_t imageId = sqlite3_column_int64(stmt.get(), 0);
        if (!excludedIds.empty() && excludedIds.contains(imageId)) continue;
        std::int32_t row = -1;
        if (useDense) {
          if (imageId >= 0 && imageId <= cache.maxDenseImageId) {
            row = cache.denseIdToRow[static_cast<std::size_t>(imageId)];
          }
        } else if (const auto it = cache.sparseIdToRow.find(imageId);
                   it != cache.sparseIdToRow.end()) {
          row = it->second;
        }
        if (row >= 0) matchedRows.push_back(static_cast<std::uint32_t>(row));
      }
      scoreIndicesParallel(matchedRows, false);
    }
  }

  if (scored.empty()) {
    return result;
  }

  const auto betterHit = [](const ScoredRow& a, const ScoredRow& b) {
    if (a.score != b.score) return a.score > b.score;
    return a.imageId > b.imageId;
  };
  const std::size_t keepCount = std::min(scored.size(), request.limit);
  if (keepCount < scored.size()) {
    std::nth_element(scored.begin(),
                     scored.begin() + static_cast<std::ptrdiff_t>(keepCount),
                     scored.end(), betterHit);
    scored.resize(keepCount);
  }
  std::sort(scored.begin(), scored.end(), betterHit);

  // Resolve UUIDs for top-K row IDs and hydrate summaries in batches of 100.
  std::unordered_map<std::int64_t, std::string> uuidById;
  uuidById.reserve(scored.size());
  {
    const std::string idSql =
        "SELECT id,uuid FROM images WHERE id IN (" + placeholders(scored.size()) +
        ")";
    Statement idStmt(connection_.get(), idSql.c_str());
    for (std::size_t i = 0; i < scored.size(); ++i) {
      idStmt.bindInteger(static_cast<int>(i + 1), scored[i].imageId);
    }
    while (idStmt.step() == SQLITE_ROW) {
      uuidById.emplace(sqlite3_column_int64(idStmt.get(), 0),
                       std::string(columnText(idStmt.get(), 1)));
    }
  }

  result.hits.reserve(scored.size());
  for (std::size_t offset = 0; offset < scored.size(); offset += 100) {
    const std::size_t chunkEnd = std::min(offset + 100, scored.size());
    std::vector<std::string> chunkUuids;
    std::vector<float> chunkScores;
    chunkUuids.reserve(chunkEnd - offset);
    chunkScores.reserve(chunkEnd - offset);
    for (std::size_t i = offset; i < chunkEnd; ++i) {
      if (const auto it = uuidById.find(scored[i].imageId);
          it != uuidById.end()) {
        chunkUuids.push_back(it->second);
        chunkScores.push_back(scored[i].score);
      }
    }
    if (chunkUuids.empty()) continue;
    auto summaries = findImageSummaries(chunkUuids);
    for (std::size_t i = 0; i < summaries.size(); ++i) {
      result.hits.push_back(
          {std::move(summaries[i]), static_cast<double>(chunkScores[i])});
    }
  }
  return result;
}

std::vector<SemanticCluster> CatalogDatabase::findSemanticNeighborClusters(
    const SemanticClusterRequest& request) const {
  requireModelKey(request.modelId, "semantic cluster model ID");
  requireModelKey(request.modelRevision, "semantic cluster model revision");
  if (!std::isfinite(request.minimumSimilarity) ||
      request.minimumSimilarity < 0.5 || request.minimumSimilarity > 1.0) {
    throw std::invalid_argument(
        "semantic cluster minimumSimilarity must be within [0.5, 1.0]");
  }
  if (request.maxGroupSize < 2 || request.maxGroupSize > 100) {
    throw std::invalid_argument(
        "semantic cluster maxGroupSize must be within [2, 100]");
  }
  if (request.limit == 0 || request.limit > 500) {
    throw std::invalid_argument("semantic cluster limit must be within [1, 500]");
  }
  if (request.maxCandidateCount < 2 ||
      request.maxCandidateCount > kMaxSemanticClusterCandidatesCap) {
    throw std::invalid_argument(
        "semantic cluster maxCandidateCount must be within [2, 10000]");
  }

  std::optional<std::int64_t> collectionId;
  if (request.collectionUuid) {
    requireUuid(*request.collectionUuid, "semantic cluster collection UUID");
    collectionId =
        requireId(connection_.get(), "collections", *request.collectionUuid);
  }

  // Guard synchronous O(N^2 * D) clustering before loading vectors into memory
  // so large libraries cannot stall the single-threaded RPC dispatch loop.
  {
    std::string countSql =
        "SELECT COUNT(*) "
        "FROM image_embeddings ie JOIN images i ON i.id=ie.image_id "
        "WHERE ie.model_id=? AND ie.model_revision=? AND i.availability='available'";
    if (collectionId) {
      countSql += " AND EXISTS (SELECT 1 FROM collection_images ci "
                  "WHERE ci.collection_id=? AND ci.image_id=i.id)";
    }
    Statement countStmt(connection_.get(), countSql.c_str());
    int countBind = 1;
    countStmt.bindText(countBind++, request.modelId);
    countStmt.bindText(countBind++, request.modelRevision);
    if (collectionId) {
      countStmt.bindInteger(countBind++, *collectionId);
    }
    if (countStmt.step() == SQLITE_ROW) {
      const auto candidateCount =
          static_cast<std::size_t>(sqlite3_column_int64(countStmt.get(), 0));
      if (candidateCount > request.maxCandidateCount) {
        throw SemanticClusterScopeTooLarge(candidateCount,
                                           request.maxCandidateCount);
      }
      if (candidateCount < 2) {
        return {};
      }
    }
  }

  std::unordered_set<ImageIdPair, ImageIdPairHash> excludedPairs;
  if (request.respectDuplicateExclusions) {
    Statement exclusions(connection_.get(),
                         "SELECT image_id_a,image_id_b FROM duplicate_exclusions");
    while (exclusions.step() == SQLITE_ROW) {
      const std::int64_t a = sqlite3_column_int64(exclusions.get(), 0);
      const std::int64_t b = sqlite3_column_int64(exclusions.get(), 1);
      excludedPairs.insert({std::min(a, b), std::max(a, b)});
    }
  }

  std::string sql =
      "SELECT ie.image_id,i.uuid,i.content_hash,ie.dimension,ie.quantization,"
      "ie.vector_blob,ie.scale "
      "FROM image_embeddings ie JOIN images i ON i.id=ie.image_id "
      "WHERE ie.model_id=? AND ie.model_revision=? AND i.availability='available'";
  if (collectionId) {
    sql += " AND EXISTS (SELECT 1 FROM collection_images ci "
           "WHERE ci.collection_id=? AND ci.image_id=i.id)";
  }
  sql += " ORDER BY ie.image_id ASC";

  Statement statement(connection_.get(), sql.c_str());
  int bind = 1;
  statement.bindText(bind++, request.modelId);
  statement.bindText(bind++, request.modelRevision);
  if (collectionId) {
    statement.bindInteger(bind++, *collectionId);
  }

  struct ClusterItem {
    std::int64_t imageId = 0;
    std::string imageUuid;
    std::string contentHash;
  };
  std::vector<ClusterItem> items;
  std::vector<float> flatVectors;
  std::size_t dimension = 0;

  while (statement.step() == SQLITE_ROW) {
    if (items.size() >= request.maxCandidateCount) {
      throw SemanticClusterScopeTooLarge(items.size() + 1,
                                         request.maxCandidateCount);
    }
    const auto rowDim =
        static_cast<std::size_t>(sqlite3_column_int64(statement.get(), 3));
    if (dimension == 0) {
      dimension = rowDim;
    } else if (rowDim != dimension) {
      throw std::runtime_error("inconsistent embedding dimensions for model");
    }
    const auto quantization =
        inference::parseEmbeddingQuantization(columnText(statement.get(), 4));
    const int blobBytes = sqlite3_column_bytes(statement.get(), 5);
    const auto* blobData =
        static_cast<const std::uint8_t*>(sqlite3_column_blob(statement.get(), 5));
    const std::size_t expectedBytes =
        inference::embeddingByteSize(quantization, dimension);
    if (blobData == nullptr || static_cast<std::size_t>(blobBytes) != expectedBytes) {
      throw std::runtime_error("stored embedding vector blob size is corrupt");
    }
    const float scale = static_cast<float>(sqlite3_column_double(statement.get(), 6));
    std::vector<float> decoded = inference::decodeEmbedding(
        quantization, std::span<const std::uint8_t>(blobData, expectedBytes), scale);
    (void)inference::l2Normalize(decoded);

    ClusterItem item;
    item.imageId = sqlite3_column_int64(statement.get(), 0);
    item.imageUuid = std::string(columnText(statement.get(), 1));
    if (sqlite3_column_type(statement.get(), 2) != SQLITE_NULL) {
      const int hashBytes = sqlite3_column_bytes(statement.get(), 2);
      const auto* hashData =
          static_cast<const char*>(sqlite3_column_blob(statement.get(), 2));
      if (hashBytes > 0 && hashData != nullptr) {
        item.contentHash.assign(hashData, static_cast<std::size_t>(hashBytes));
      }
    }
    items.push_back(std::move(item));
    flatVectors.insert(flatVectors.end(), decoded.begin(), decoded.end());
  }

  if (items.size() < 2 || dimension == 0) {
    return {};
  }

  std::vector<bool> assigned(items.size(), false);
  std::vector<SemanticCluster> clusters;
  const float threshold = static_cast<float>(request.minimumSimilarity);

  for (std::size_t i = 0; i < items.size(); ++i) {
    if (assigned[i]) continue;
    const std::span<const float> anchorVec(flatVectors.data() + i * dimension, dimension);

    struct Neighbor {
      std::size_t index = 0;
      float similarity = 0.0F;
    };
    std::vector<Neighbor> neighbors;
    for (std::size_t j = i + 1; j < items.size(); ++j) {
      if (assigned[j]) continue;
      if (request.excludeExactDuplicates &&
          !items[i].contentHash.empty() &&
          items[i].contentHash == items[j].contentHash) {
        continue;
      }
      if (!excludedPairs.empty()) {
        const auto a = std::min(items[i].imageId, items[j].imageId);
        const auto b = std::max(items[i].imageId, items[j].imageId);
        if (excludedPairs.contains({a, b})) continue;
      }
      const std::span<const float> candidateVec(flatVectors.data() + j * dimension,
                                                dimension);
      const float similarity = inference::dotProductFp32(anchorVec, candidateVec);
      if (similarity >= threshold) {
        neighbors.push_back({j, similarity});
      }
    }
    if (neighbors.empty()) continue;

    std::sort(neighbors.begin(), neighbors.end(),
              [](const Neighbor& a, const Neighbor& b) {
                if (a.similarity != b.similarity) return a.similarity > b.similarity;
                return a.index < b.index;
              });

    std::vector<Neighbor> accepted;
    accepted.reserve(std::min(neighbors.size(), request.maxGroupSize - 1));
    std::vector<std::int64_t> acceptedIds;
    acceptedIds.reserve(std::min(neighbors.size(), request.maxGroupSize - 1) + 1);
    acceptedIds.push_back(items[i].imageId);

    for (const auto& neighbor : neighbors) {
      if (accepted.size() >= request.maxGroupSize - 1) break;
      const std::int64_t candId = items[neighbor.index].imageId;
      bool conflictsWithAccepted = false;
      if (!excludedPairs.empty()) {
        for (const std::int64_t existingId : acceptedIds) {
          if (excludedPairs.contains(
                  {std::min(existingId, candId), std::max(existingId, candId)})) {
            conflictsWithAccepted = true;
            break;
          }
        }
      }
      if (conflictsWithAccepted) continue;
      accepted.push_back(neighbor);
      acceptedIds.push_back(candId);
    }
    if (accepted.empty()) continue;

    assigned[i] = true;
    SemanticCluster cluster;
    cluster.anchorImageUuid = items[i].imageUuid;
    cluster.members.reserve(accepted.size() + 1);
    cluster.members.push_back({items[i].imageUuid, 1.0});
    double sumSim = 0.0;
    for (const auto& neighbor : accepted) {
      assigned[neighbor.index] = true;
      cluster.members.push_back(
          {items[neighbor.index].imageUuid, static_cast<double>(neighbor.similarity)});
      sumSim += static_cast<double>(neighbor.similarity);
    }
    cluster.averageSimilarity = sumSim / static_cast<double>(accepted.size());
    clusters.push_back(std::move(cluster));
  }

  std::sort(clusters.begin(), clusters.end(),
            [](const SemanticCluster& a, const SemanticCluster& b) {
              if (a.averageSimilarity != b.averageSimilarity) {
                return a.averageSimilarity > b.averageSimilarity;
              }
              if (a.members.size() != b.members.size()) {
                return a.members.size() > b.members.size();
              }
              return a.anchorImageUuid < b.anchorImageUuid;
            });
  if (clusters.size() > request.limit) {
    clusters.resize(request.limit);
  }
  return clusters;
}

}  // namespace tagger::catalog
