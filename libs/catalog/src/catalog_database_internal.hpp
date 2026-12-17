#pragma once

#include "tagger/catalog/catalog_database.hpp"

#include <sqlite3.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace tagger::catalog {

struct CatalogDatabase::SemanticIndexCache {
  std::mutex mutex;
  std::string modelId;
  std::string modelRevision;
  std::size_t dimension = 0;
  std::int64_t sqliteDataVersion = -1;
  std::atomic<std::uint64_t> localGeneration{0};
  std::uint64_t cachedGeneration = 0;
  std::size_t cachedRowCount = 0;
  std::int64_t cachedMaxUpdatedAt = 0;
  std::int64_t cachedUpdatedAtSum = 0;
  std::int64_t cachedImageIdSum = 0;
  std::atomic<std::uint64_t> loadCount{0};
  bool valid = false;

  std::vector<std::int64_t> imageIds;
  std::vector<std::uint8_t> rowQuant;  // 0 = fp16, 1 = int8, 2 = fp32
  std::vector<std::size_t> rowOffset;
  std::vector<float> rowScale;
  std::vector<std::uint8_t> fp16Data;
  std::vector<std::uint8_t> int8Data;
  std::vector<float> fp32Data;
  bool uniformFp16 = false;
  bool uniformInt8 = false;
  bool uniformFp32 = false;

  std::int64_t maxDenseImageId = 0;
  std::vector<std::int32_t> denseIdToRow;
  std::unordered_map<std::int64_t, std::int32_t> sparseIdToRow;

  void invalidate() noexcept {
    localGeneration.fetch_add(1, std::memory_order_release);
  }

  void clearAndRelease() {
    std::lock_guard lock(mutex);
    valid = false;
    modelId.clear();
    modelRevision.clear();
    dimension = 0;
    sqliteDataVersion = -1;
    cachedRowCount = 0;
    cachedMaxUpdatedAt = 0;
    cachedUpdatedAtSum = 0;
    cachedImageIdSum = 0;
    std::vector<std::int64_t>{}.swap(imageIds);
    std::vector<std::uint8_t>{}.swap(rowQuant);
    std::vector<std::size_t>{}.swap(rowOffset);
    std::vector<float>{}.swap(rowScale);
    std::vector<std::uint8_t>{}.swap(fp16Data);
    std::vector<std::uint8_t>{}.swap(int8Data);
    std::vector<float>{}.swap(fp32Data);
    uniformFp16 = false;
    uniformInt8 = false;
    uniformFp32 = false;
    maxDenseImageId = 0;
    std::vector<std::int32_t>{}.swap(denseIdToRow);
    std::unordered_map<std::int64_t, std::int32_t>{}.swap(sparseIdToRow);
    localGeneration.fetch_add(1, std::memory_order_release);
  }

  void ensureLoaded(sqlite3* database, std::string_view reqModelId,
                    std::string_view reqModelRevision);
};

}  // namespace tagger::catalog

namespace tagger::catalog::detail {

struct OklabColor {
  double l;
  double a;
  double b;
};

[[nodiscard]] OklabColor rgbToOklabQuery(std::uint32_t rgb);
[[noreturn]] void fail(sqlite3* database, std::string_view action);
void execute(sqlite3* database, const char* sql);

class Statement {
 public:
  Statement(sqlite3* database, const char* sql) : database_(database) {
    if (sqlite3_prepare_v2(database, sql, -1, &statement_, nullptr) != SQLITE_OK) {
      fail(database, "failed to prepare SQLite statement");
    }
  }
  ~Statement() { sqlite3_finalize(statement_); }
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  sqlite3_stmt* get() noexcept { return statement_; }
  void bindText(int index, std::string_view value) {
    if (sqlite3_bind_text(statement_, index, value.data(),
                          static_cast<int>(value.size()), SQLITE_TRANSIENT) !=
        SQLITE_OK) {
      fail(database_, "failed to bind SQLite text");
    }
  }
  void bindInteger(int index, std::int64_t value) {
    if (sqlite3_bind_int64(statement_, index, value) != SQLITE_OK) {
      fail(database_, "failed to bind SQLite integer");
    }
  }
  void bindReal(int index, double value) {
    if (sqlite3_bind_double(statement_, index, value) != SQLITE_OK) {
      fail(database_, "failed to bind SQLite real");
    }
  }
  void bindBlob(int index, const void* data, std::size_t size) {
    if (size > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
      throw std::invalid_argument("SQLite blob exceeds supported size");
    }
    if (sqlite3_bind_blob(statement_, index, data, static_cast<int>(size),
                          SQLITE_TRANSIENT) != SQLITE_OK) {
      fail(database_, "failed to bind SQLite blob");
    }
  }
  void bindNull(int index) {
    if (sqlite3_bind_null(statement_, index) != SQLITE_OK) {
      fail(database_, "failed to bind SQLite null");
    }
  }
  void reset() {
    if (sqlite3_reset(statement_) != SQLITE_OK ||
        sqlite3_clear_bindings(statement_) != SQLITE_OK) {
      fail(database_, "failed to reset SQLite statement");
    }
  }
  int step() {
    const int result = sqlite3_step(statement_);
    if (result != SQLITE_ROW && result != SQLITE_DONE) {
      fail(database_, "failed to execute SQLite statement");
    }
    return result;
  }

 private:
  sqlite3* database_;
  sqlite3_stmt* statement_ = nullptr;
};

class Transaction {
 public:
  explicit Transaction(sqlite3* database) : database_(database) {
    execute(database_, "BEGIN IMMEDIATE");
  }
  ~Transaction() {
    if (!committed_) {
      sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
    }
  }
  Transaction(const Transaction&) = delete;
  Transaction& operator=(const Transaction&) = delete;

  void commit() {
    execute(database_, "COMMIT");
    committed_ = true;
  }

 private:
  sqlite3* database_;
  bool committed_ = false;
};

using QueryValue = std::variant<std::int64_t, double, std::string>;

struct CatalogImageFilterSql {
  std::string ctePrefix;
  std::string whereClauses;
  std::vector<QueryValue> cteValues;
  std::vector<QueryValue> whereValues;
};

[[nodiscard]] CatalogImageFilterSql buildCatalogImageFilterSql(
    sqlite3* database, const CatalogImageQuery& query);

void requireUuid(std::string_view uuid, const char* role);
[[nodiscard]] std::int64_t requireId(sqlite3* database, const char* table,
                                     std::string_view uuid);
[[nodiscard]] std::int64_t checkedInteger(std::uint64_t value, const char* role);
void bindOptionalInteger(Statement& statement, int index,
                         const std::optional<std::uint64_t>& value,
                         const char* role);
void bindQueryValues(Statement& statement, const std::vector<QueryValue>& values);
[[nodiscard]] std::string placeholders(std::size_t count);
[[nodiscard]] std::string_view columnText(sqlite3_stmt* statement, int index);
[[nodiscard]] std::optional<std::string> optionalText(sqlite3_stmt* statement,
                                                      int index);
[[nodiscard]] std::optional<std::int64_t> optionalInteger(
    sqlite3_stmt* statement, int index);
inline constexpr const char* kJobColumns =
    "id,uuid,type,status,priority,completed,total,payload_version,payload_json,"
    "error_code,error_message,created_at,started_at,updated_at,completed_at";
[[nodiscard]] Job readJob(sqlite3_stmt* statement);
void loadDominantColors(sqlite3* database,
                        std::vector<CatalogImageSummary>& items);
[[nodiscard]] std::string tensorLayoutName(inference::TensorLayout layout);
[[nodiscard]] std::string serializeManifest(
    const inference::ModelManifest& manifest);
[[nodiscard]] std::string_view catalogBackendName(
    CatalogInferenceBackend backend);
[[nodiscard]] std::vector<inference::Prediction> inferencePredictions(
    const inference::SelectedPredictions& selected);
void rebuildEffectiveImageTags(sqlite3* database, std::int64_t imageId,
                               std::int64_t updatedAt);
[[nodiscard]] std::vector<inference::Prediction> validateSuccessfulInference(
    const SuccessfulInferenceResult& result);
[[nodiscard]] PersistedInferenceResult persistSuccessfulInferenceUncommitted(
    sqlite3* database, const SuccessfulInferenceResult& result,
    const std::vector<inference::Prediction>& predictions);
void validateModelImport(const inference::ManifestModelPackage& package,
                         const ModelImportIdentity& identity);

}  // namespace tagger::catalog::detail
