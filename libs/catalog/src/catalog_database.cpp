#include "catalog_database_internal.hpp"

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"

#include <json/json.h>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>

namespace tagger::catalog {
namespace detail {
bool schemaChecksumMatches(int version, std::string_view checksum) noexcept;
std::string_view schemaV1Sql() noexcept;
std::string_view schemaV1Sha256() noexcept;
std::string_view schemaV2Sql() noexcept;
std::string_view schemaV2Sha256() noexcept;
std::string_view schemaV3Sql() noexcept;
std::string_view schemaV3Sha256() noexcept;
std::string_view schemaV4Sql() noexcept;
std::string_view schemaV4Sha256() noexcept;
std::string_view schemaV5Sql() noexcept;
std::string_view schemaV5Sha256() noexcept;
std::string_view schemaV6Sql() noexcept;
std::string_view schemaV6Sha256() noexcept;
std::string_view schemaV7Sql() noexcept;
std::string_view schemaV7Sha256() noexcept;
std::string_view schemaV8Sql() noexcept;
std::string_view schemaV8Sha256() noexcept;
std::string_view schemaV9Sql() noexcept;
std::string_view schemaV9Sha256() noexcept;
std::string_view schemaV10Sql() noexcept;
std::string_view schemaV10Sha256() noexcept;



double srgbToLinearQuery(double value) {
  value /= 255.0;
  return value <= 0.04045 ? value / 12.92
                         : std::pow((value + 0.055) / 1.055, 2.4);
}

// Keep the same D65 sRGB -> Oklab transform as dominant-color extraction.
OklabColor rgbToOklabQuery(std::uint32_t rgb) {
  const double red = srgbToLinearQuery((rgb >> 16U) & 0xffU);
  const double green = srgbToLinearQuery((rgb >> 8U) & 0xffU);
  const double blue = srgbToLinearQuery(rgb & 0xffU);
  const double l = std::cbrt(0.4122214708 * red + 0.5363325363 * green +
                             0.0514459929 * blue);
  const double m = std::cbrt(0.2119034982 * red + 0.6806995451 * green +
                             0.1073969566 * blue);
  const double s = std::cbrt(0.0883024619 * red + 0.2817188376 * green +
                             0.6299787005 * blue);
  return {0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
          1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
          0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s};
}

[[noreturn]] void fail(sqlite3* database, std::string_view action) {
  throw std::runtime_error(std::string(action) + ": " + sqlite3_errmsg(database));
}

void execute(sqlite3* database, const char* sql) {
  char* message = nullptr;
  if (sqlite3_exec(database, sql, nullptr, nullptr, &message) != SQLITE_OK) {
    const std::string detail = message == nullptr ? sqlite3_errmsg(database) : message;
    sqlite3_free(message);
    throw std::runtime_error("SQLite statement failed: " + detail);
  }
}





bool tableExists(sqlite3* database, std::string_view name) {
  Statement statement(database,
                      "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?");
  statement.bindText(1, name);
  return statement.step() == SQLITE_ROW;
}

std::int64_t unixMilliseconds() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

void applyMigrations(sqlite3* database) {
  if (!tableExists(database, "schema_migrations")) {
    Transaction transaction(database);
    execute(database, std::string(detail::schemaV1Sql()).c_str());
    Statement insert(database,
                     "INSERT INTO schema_migrations(version,name,checksum,applied_at) "
                     "VALUES(1,'initial catalog schema',?,?)");
    insert.bindText(1, detail::schemaV1Sha256());
    insert.bindInteger(2, unixMilliseconds());
    if (insert.step() != SQLITE_DONE) fail(database, "failed to record migration");
    transaction.commit();
  }

  Statement migrations(database,
                       "SELECT version,name,checksum FROM schema_migrations "
                       "ORDER BY version");
  int count = 0;
  while (migrations.step() == SQLITE_ROW) {
    ++count;
    const int version = sqlite3_column_int(migrations.get(), 0);
    const auto* checksum = reinterpret_cast<const char*>(
        sqlite3_column_text(migrations.get(), 2));
    if (version > 10) {
      throw std::runtime_error(
          "catalog database schema is newer than this application");
    }
    if (version != count) {
      throw std::runtime_error("catalog migration history is incomplete");
    }
    const bool valid = checksum != nullptr &&
                       detail::schemaChecksumMatches(version, checksum);
    if (!valid) {
      throw std::runtime_error(
          "catalog migration checksum does not match (version " +
          std::to_string(version) + ", stored=" +
          (checksum == nullptr ? std::string("<null>") : std::string(checksum)) +
          ")");
    }
  }
  if (count < 1 || count > 10) {
    throw std::runtime_error("catalog migration history is incomplete");
  }
  if (count == 1) {
    Transaction transaction(database);
    execute(database, std::string(detail::schemaV2Sql()).c_str());
    Statement insert(database,
                     "INSERT INTO schema_migrations(version,name,checksum,applied_at) "
                     "VALUES(2,'fingerprint cache metadata',?,?)");
    insert.bindText(1, detail::schemaV2Sha256());
    insert.bindInteger(2, unixMilliseconds());
    if (insert.step() != SQLITE_DONE) fail(database, "failed to record migration");
    transaction.commit();
    count = 2;
  }
  if (count == 2) {
    Transaction transaction(database);
    execute(database, std::string(detail::schemaV3Sql()).c_str());
    Statement insert(database,
                     "INSERT INTO schema_migrations(version,name,checksum,applied_at) "
                     "VALUES(3,'inference execution persistence',?,?)");
    insert.bindText(1, detail::schemaV3Sha256());
    insert.bindInteger(2, unixMilliseconds());
    if (insert.step() != SQLITE_DONE) fail(database, "failed to record migration");
    transaction.commit();
    count = 3;
  }
  if (count == 3) {
    Transaction transaction(database);
    execute(database, std::string(detail::schemaV4Sql()).c_str());
    Statement insert(database,
                     "INSERT INTO schema_migrations(version,name,checksum,applied_at) "
                     "VALUES(4,'typed inference execution inputs',?,?)");
    insert.bindText(1, detail::schemaV4Sha256());
    insert.bindInteger(2, unixMilliseconds());
    if (insert.step() != SQLITE_DONE) fail(database, "failed to record migration");
    transaction.commit();
    count = 4;
  }
  if (count == 4) {
    Transaction transaction(database);
    execute(database, std::string(detail::schemaV5Sql()).c_str());
    Statement insert(database,
                     "INSERT INTO schema_migrations(version,name,checksum,applied_at) "
                     "VALUES(5,'user image attributes',?,?)");
    insert.bindText(1, detail::schemaV5Sha256());
    insert.bindInteger(2, unixMilliseconds());
    if (insert.step() != SQLITE_DONE) fail(database, "failed to record migration");
    transaction.commit();
    count = 5;
  }
  if (count == 5) {
    Transaction transaction(database);
    execute(database, std::string(detail::schemaV6Sql()).c_str());
    Statement insert(database,
                     "INSERT INTO schema_migrations(version,name,checksum,applied_at) "
                     "VALUES(6,'visual dominant colors',?,?)");
    insert.bindText(1, detail::schemaV6Sha256());
    insert.bindInteger(2, unixMilliseconds());
    if (insert.step() != SQLITE_DONE) fail(database, "failed to record migration");
    transaction.commit();
    count = 6;
  }
  if (count == 6) {
    // Recreating inference_runs while preserving inbound foreign keys from
    // images, tag_observations, and effective_image_tags requires disabling
    // foreign key enforcement outside the transaction per SQLite's documented
    // table-rebuild procedure, followed by PRAGMA foreign_key_check.
    execute(database, "PRAGMA foreign_keys=OFF");
    try {
      Transaction transaction(database);
      execute(database, std::string(detail::schemaV7Sql()).c_str());
      Statement insert(database,
                       "INSERT INTO schema_migrations(version,name,checksum,applied_at) "
                       "VALUES(7,'windows ml inference backends',?,?)");
      insert.bindText(1, detail::schemaV7Sha256());
      insert.bindInteger(2, unixMilliseconds());
      if (insert.step() != SQLITE_DONE) fail(database, "failed to record migration");
      transaction.commit();
    } catch (...) {
      execute(database, "PRAGMA foreign_keys=ON");
      throw;
    }
    execute(database, "PRAGMA foreign_keys=ON");
    count = 7;
  }
  if (count == 7) {
    Transaction transaction(database);
    execute(database, std::string(detail::schemaV8Sql()).c_str());
    Statement insert(database,
                     "INSERT INTO schema_migrations(version,name,checksum,applied_at) "
                     "VALUES(8,'semantic image embeddings',?,?)");
    insert.bindText(1, detail::schemaV8Sha256());
    insert.bindInteger(2, unixMilliseconds());
    if (insert.step() != SQLITE_DONE) fail(database, "failed to record migration");
    transaction.commit();
    count = 8;
  }
  if (count == 8) {
    Transaction transaction(database);
    execute(database, std::string(detail::schemaV9Sql()).c_str());
    Statement insert(database,
                     "INSERT INTO schema_migrations(version,name,checksum,applied_at) "
                     "VALUES(9,'fts5 filename and note index',?,?)");
    insert.bindText(1, detail::schemaV9Sha256());
    insert.bindInteger(2, unixMilliseconds());
    if (insert.step() != SQLITE_DONE) fail(database, "failed to record migration");
    transaction.commit();
    count = 9;
  }
  if (count == 9) {
    Transaction transaction(database);
    execute(database, std::string(detail::schemaV10Sql()).c_str());
    Statement insert(database,
                     "INSERT INTO schema_migrations(version,name,checksum,applied_at) "
                     "VALUES(10,'aigc generation metadata and prompt fts',?,?)");
    insert.bindText(1, detail::schemaV10Sha256());
    insert.bindInteger(2, unixMilliseconds());
    if (insert.step() != SQLITE_DONE) fail(database, "failed to record migration");
    transaction.commit();
  }
  Statement foreignKeys(database, "PRAGMA foreign_key_check");
  if (foreignKeys.step() == SQLITE_ROW) {
    throw std::runtime_error("catalog database foreign key check failed");
  }
}

void requireUuid(std::string_view uuid, const char* role) {
  core::requireCanonicalUuid(uuid, role);
}

std::int64_t requireId(sqlite3* database, const char* table,
                       std::string_view uuid) {
  const std::string sql = std::string("SELECT id FROM ") + table + " WHERE uuid=?";
  Statement statement(database, sql.c_str());
  statement.bindText(1, uuid);
  if (statement.step() != SQLITE_ROW) {
    throw std::out_of_range(std::string(table) + " UUID was not found");
  }
  return sqlite3_column_int64(statement.get(), 0);
}

std::int64_t checkedInteger(std::uint64_t value, const char* role) {
  if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
    throw std::invalid_argument(std::string(role) + " exceeds SQLite INTEGER range");
  }
  return static_cast<std::int64_t>(value);
}

void bindOptionalInteger(Statement& statement, int index,
                         const std::optional<std::uint64_t>& value,
                         const char* role) {
  if (value) {
    statement.bindInteger(index, checkedInteger(*value, role));
  } else {
    statement.bindNull(index);
  }
}


void bindQueryValues(Statement& statement,
                     const std::vector<QueryValue>& values) {
  int index = 1;
  for (const QueryValue& value : values) {
    std::visit(
        [&](const auto& concrete) {
          using Value = std::decay_t<decltype(concrete)>;
          if constexpr (std::is_same_v<Value, std::int64_t>) {
            statement.bindInteger(index, concrete);
          } else if constexpr (std::is_same_v<Value, double>) {
            statement.bindReal(index, concrete);
          } else {
            statement.bindText(index, concrete);
          }
        },
        value);
    ++index;
  }
}

std::string placeholders(std::size_t count) {
  std::string result;
  for (std::size_t index = 0; index < count; ++index) {
    if (index != 0) result += ',';
    result += '?';
  }
  return result;
}

std::string_view columnText(sqlite3_stmt* statement, int index) {
  const auto* value = reinterpret_cast<const char*>(
      sqlite3_column_text(statement, index));
  return value == nullptr ? std::string_view{} : std::string_view(value);
}

// Loads the full dominant-color palette for a page of image summaries in one
// extra query.  Ranks arrive in ascending order per image, so appending keeps
// each summary's dominantColors sorted by rank.
void loadDominantColors(sqlite3* database,
                        std::vector<CatalogImageSummary>& items) {
  if (items.empty()) return;
  std::unordered_map<std::int64_t, std::size_t> indexByImageId;
  indexByImageId.reserve(items.size());
  for (std::size_t index = 0; index < items.size(); ++index) {
    indexByImageId.emplace(items[index].id, index);
  }
  const std::string sql =
      "SELECT image_id,rank,weight,oklab_l,oklab_a,oklab_b,color_bucket,rgb "
      "FROM image_color_swatches WHERE image_id IN (" +
      placeholders(items.size()) + ") ORDER BY image_id,rank";
  Statement statement(database, sql.c_str());
  int binding = 1;
  for (const auto& item : items) statement.bindInteger(binding++, item.id);
  while (statement.step() == SQLITE_ROW) {
    const auto found = indexByImageId.find(
        sqlite3_column_int64(statement.get(), 0));
    if (found == indexByImageId.end()) continue;
    ColorSwatch color;
    color.rank = sqlite3_column_int(statement.get(), 1);
    color.weight = sqlite3_column_double(statement.get(), 2);
    color.oklabL = sqlite3_column_double(statement.get(), 3);
    color.oklabA = sqlite3_column_double(statement.get(), 4);
    color.oklabB = sqlite3_column_double(statement.get(), 5);
    if (sqlite3_column_type(statement.get(), 6) != SQLITE_NULL) {
      color.colorBucket = sqlite3_column_int(statement.get(), 6);
    }
    color.rgb = static_cast<std::uint32_t>(
        sqlite3_column_int64(statement.get(), 7));
    items[found->second].dominantColors.push_back(std::move(color));
  }
}



std::string tensorLayoutName(inference::TensorLayout layout) {
  switch (layout) {
    case inference::TensorLayout::nhwc:
      return "nhwc";
    case inference::TensorLayout::nchw:
      return "nchw";
  }
  throw std::invalid_argument("model input layout is invalid");
}

Json::Value categoryJson(const inference::ModelCategoryPolicy& policy,
                         bool includeThreshold) {
  Json::Value result(Json::objectValue);
  result["name"] = policy.name;
  if (includeThreshold) result["threshold"] = policy.threshold;
  result["candidateLimit"] = Json::UInt64(policy.candidateLimit);
  result["displayLimit"] = Json::UInt64(policy.displayLimit);
  result["selection"] = policy.selection;
  return result;
}

std::string serializeManifest(const inference::ModelManifest& manifest) {
  Json::Value root(Json::objectValue);
  root["schemaVersion"] = manifest.schemaVersion;
  root["id"] = manifest.modelId;
  root["revision"] = "sha256:" + manifest.semanticModelRevision;
  root["artifactRevision"] = "sha256:" + manifest.artifactRevision;

  Json::Value files(Json::objectValue);
  files["semanticModel"] = manifest.semanticModelRelativePath.generic_string();
  files["sourceArtifact"] = manifest.sourceArtifactRelativePath.generic_string();
  files["vocabulary"] = manifest.vocabularyRelativePath.generic_string();
  root["files"] = std::move(files);

  Json::Value vocabulary(Json::objectValue);
  vocabulary["id"] = manifest.vocabularyId;
  vocabulary["revision"] = "sha256:" + manifest.vocabularyRevision;
  vocabulary["tagCount"] = Json::UInt64(manifest.tagCount);
  root["vocabulary"] = std::move(vocabulary);

  Json::Value input(Json::objectValue);
  input["width"] = Json::UInt64(manifest.input.width);
  input["height"] = Json::UInt64(manifest.input.height);
  input["layout"] = tensorLayoutName(manifest.input.layout);
  input["tensorType"] = manifest.tensorType;
  input["channelOrder"] = manifest.channelOrder;
  root["input"] = std::move(input);

  Json::Value preprocess(Json::objectValue);
  preprocess["version"] = manifest.preprocessVersion;
  preprocess["orientation"] = manifest.orientation;
  preprocess["alphaComposite"] = manifest.alphaComposite;
  preprocess["fit"] = manifest.fit;
  preprocess["padding"] = manifest.padding;
  preprocess["resize"] = manifest.resize;
  if (manifest.preprocessVersion >= 2) {
    preprocess["rescale"] = manifest.rescale;
    if (manifest.mean) {
      Json::Value meanArr(Json::arrayValue);
      for (float v : *manifest.mean) meanArr.append(v);
      preprocess["mean"] = std::move(meanArr);
    }
    if (manifest.std) {
      Json::Value stdArr(Json::arrayValue);
      for (float v : *manifest.std) stdArr.append(v);
      preprocess["std"] = std::move(stdArr);
    }
  }
  Json::Value encodings(Json::arrayValue);
  for (const std::string& encoding : manifest.acceptedUploadEncodings) {
    encodings.append(encoding);
  }
  preprocess["acceptedUploadEncodings"] = std::move(encodings);
  root["preprocess"] = std::move(preprocess);

  if (manifest.outputActivation != "none") {
    Json::Value output(Json::objectValue);
    output["activation"] = manifest.outputActivation;
    root["output"] = std::move(output);
  }

  Json::Value categories(Json::objectValue);
  categories["0"] = categoryJson(manifest.general, true);
  categories["4"] = categoryJson(manifest.character, true);
  categories["9"] = categoryJson(manifest.rating, false);
  root["categories"] = std::move(categories);

  Json::StreamWriterBuilder writer;
  writer["indentation"] = "";
  writer["commentStyle"] = "None";
  return Json::writeString(writer, root);
}

std::string_view catalogBackendName(CatalogInferenceBackend backend) {
  switch (backend) {
    case CatalogInferenceBackend::onnxCpu:
      return "onnx_cpu";
    case CatalogInferenceBackend::onnxCuda:
      return "onnx_cuda";
    case CatalogInferenceBackend::windowsMl:
      return "onnx_winml";
    case CatalogInferenceBackend::tensorRt:
      return "tensorrt";
    case CatalogInferenceBackend::remote:
      return "remote";
  }
  throw std::invalid_argument("catalog inference backend is invalid");
}

std::vector<inference::Prediction> inferencePredictions(
    const inference::SelectedPredictions& selected) {
  std::vector<inference::Prediction> result;
  result.reserve(selected.generalCandidates.size() +
                 selected.characterCandidates.size() +
                 (selected.rating ? 1 : 0));
  result.insert(result.end(), selected.generalCandidates.begin(),
                selected.generalCandidates.end());
  result.insert(result.end(), selected.characterCandidates.begin(),
                selected.characterCandidates.end());
  if (selected.rating) result.push_back(*selected.rating);
  std::unordered_set<inference::TagIndex> indices;
  indices.reserve(result.size());
  for (const inference::Prediction& prediction : result) {
    if (!std::isfinite(prediction.confidence) || prediction.confidence < 0.0F ||
        prediction.confidence > 1.0F) {
      throw std::invalid_argument("inference confidence must be finite within [0, 1]");
    }
    if (!indices.insert(prediction.tagIndex).second) {
      throw std::invalid_argument("inference result contains duplicate tag indices");
    }
  }
  return result;
}

void rebuildEffectiveImageTags(sqlite3* database, std::int64_t imageId,
                               std::int64_t updatedAt) {
  Statement clearEffective(
      database, "DELETE FROM effective_image_tags WHERE image_id=?");
  clearEffective.bindInteger(1, imageId);
  if (clearEffective.step() != SQLITE_DONE) {
    fail(database, "failed to clear effective image tags");
  }

  Statement restoreImported(
      database,
      "INSERT INTO effective_image_tags(image_id,tag_id,confidence,source,updated_at) "
      "SELECT image_id,tag_id,MAX(confidence),'imported',? FROM tag_observations "
      "WHERE image_id=? AND source='imported' GROUP BY image_id,tag_id");
  restoreImported.bindInteger(1, updatedAt);
  restoreImported.bindInteger(2, imageId);
  if (restoreImported.step() != SQLITE_DONE) {
    fail(database, "failed to restore imported effective tags");
  }

  Statement activateModel(
      database,
      "INSERT INTO effective_image_tags(image_id,tag_id,confidence,source,"
      "inference_run_id,updated_at) "
      "SELECT o.image_id,o.tag_id,o.confidence,'model',o.inference_run_id,? "
      "FROM tag_observations o JOIN images i ON i.id=o.image_id "
      "WHERE o.image_id=? AND o.inference_run_id=i.active_inference_run_id "
      "ON CONFLICT(image_id,tag_id) DO UPDATE SET "
      "confidence=excluded.confidence,source='model',"
      "inference_run_id=excluded.inference_run_id,updated_at=excluded.updated_at");
  activateModel.bindInteger(1, updatedAt);
  activateModel.bindInteger(2, imageId);
  if (activateModel.step() != SQLITE_DONE) {
    fail(database, "failed to activate model effective tags");
  }

  Statement applyAccepted(
      database,
      "INSERT INTO effective_image_tags(image_id,tag_id,confidence,source,updated_at) "
      "SELECT image_id,tag_id,NULL,'manual',? FROM manual_tag_decisions "
      "WHERE image_id=? AND state='accepted' "
      "ON CONFLICT(image_id,tag_id) DO UPDATE SET confidence=NULL,source='manual',"
      "inference_run_id=NULL,updated_at=excluded.updated_at");
  applyAccepted.bindInteger(1, updatedAt);
  applyAccepted.bindInteger(2, imageId);
  if (applyAccepted.step() != SQLITE_DONE) {
    fail(database, "failed to apply accepted manual tags");
  }

  Statement applyRejected(
      database,
      "DELETE FROM effective_image_tags WHERE image_id=? AND tag_id IN "
      "(SELECT tag_id FROM manual_tag_decisions "
      "WHERE image_id=? AND state='rejected')");
  applyRejected.bindInteger(1, imageId);
  applyRejected.bindInteger(2, imageId);
  if (applyRejected.step() != SQLITE_DONE) {
    fail(database, "failed to apply rejected manual tags");
  }
}

std::vector<inference::Prediction> validateSuccessfulInference(
    const SuccessfulInferenceResult& result) {
  requireUuid(result.runUuid, "inference run UUID");
  requireUuid(result.imageUuid, "image UUID");
  requireUuid(result.modelUuid, "model UUID");
  const auto predictions = inferencePredictions(result.predictions);
  if (result.observationUuids.size() != predictions.size()) {
    throw std::invalid_argument(
        "observation UUID count does not match inference predictions");
  }
  std::unordered_set<std::string> observationUuids;
  observationUuids.reserve(result.observationUuids.size());
  for (const std::string& uuid : result.observationUuids) {
    requireUuid(uuid, "tag observation UUID");
    if (!observationUuids.insert(uuid).second) {
      throw std::invalid_argument("tag observation UUIDs must be unique");
    }
  }
  if (result.completedAt < result.startedAt) {
    throw std::invalid_argument(
        "inference completion time must not precede start time");
  }
  if (result.backend == CatalogInferenceBackend::remote &&
      (!result.remoteRequestId || result.remoteRequestId->empty())) {
    throw std::invalid_argument("remote inference requires a remote request ID");
  }
  if (result.backend != CatalogInferenceBackend::remote &&
      result.remoteRequestId) {
    throw std::invalid_argument("local inference must not have a remote request ID");
  }
  return predictions;
}

PersistedInferenceResult persistSuccessfulInferenceUncommitted(
    sqlite3* database, const SuccessfulInferenceResult& result,
    const std::vector<inference::Prediction>& predictions) {
  const std::int64_t imageId = requireId(database, "images", result.imageUuid);
  const std::int64_t modelId = requireId(database, "models", result.modelUuid);

  Statement insertRun(
      database,
      "INSERT INTO inference_runs(uuid,model_id,backend,status,remote_request_id,"
      "started_at,completed_at,created_at) "
      "VALUES(?,?,?,'succeeded',?,?,?,?) RETURNING id");
  insertRun.bindText(1, result.runUuid);
  insertRun.bindInteger(2, modelId);
  insertRun.bindText(3, catalogBackendName(result.backend));
  if (result.remoteRequestId) insertRun.bindText(4, *result.remoteRequestId);
  else insertRun.bindNull(4);
  insertRun.bindInteger(5, result.startedAt);
  insertRun.bindInteger(6, result.completedAt);
  insertRun.bindInteger(7, result.createdAt);
  if (insertRun.step() != SQLITE_ROW) {
    fail(database, "failed to create inference run");
  }
  const std::int64_t runId = sqlite3_column_int64(insertRun.get(), 0);
  if (insertRun.step() != SQLITE_DONE) {
    fail(database, "failed to finish inference run creation");
  }

  Statement findTag(
      database,
      "SELECT t.id FROM tags t JOIN models m ON m.vocabulary_id=t.vocabulary_id "
      "WHERE m.id=? AND t.tag_index=?");
  Statement insertObservation(
      database,
      "INSERT INTO tag_observations(uuid,image_id,tag_id,source,inference_run_id,"
      "confidence,created_at) VALUES(?,?,?,'model',?,?,?)");
  for (std::size_t index = 0; index < predictions.size(); ++index) {
    const auto& prediction = predictions[index];
    findTag.bindInteger(1, modelId);
    findTag.bindInteger(2, prediction.tagIndex);
    if (findTag.step() != SQLITE_ROW) {
      throw std::out_of_range(
          "inference prediction tag index was not found in model vocabulary");
    }
    const std::int64_t tagId = sqlite3_column_int64(findTag.get(), 0);
    if (findTag.step() != SQLITE_DONE) {
      throw std::runtime_error("model vocabulary contains duplicate tag indices");
    }
    findTag.reset();

    insertObservation.bindText(1, result.observationUuids[index]);
    insertObservation.bindInteger(2, imageId);
    insertObservation.bindInteger(3, tagId);
    insertObservation.bindInteger(4, runId);
    insertObservation.bindReal(5, prediction.confidence);
    insertObservation.bindInteger(6, result.completedAt);
    if (insertObservation.step() != SQLITE_DONE) {
      fail(database, "failed to create tag observation");
    }
    insertObservation.reset();
  }

  Statement updateImage(
      database,
      "UPDATE images SET active_inference_run_id=?,updated_at=? WHERE id=?");
  updateImage.bindInteger(1, runId);
  updateImage.bindInteger(2, result.completedAt);
  updateImage.bindInteger(3, imageId);
  if (updateImage.step() != SQLITE_DONE || sqlite3_changes(database) != 1) {
    fail(database, "failed to update inferred image");
  }
  rebuildEffectiveImageTags(database, imageId, result.completedAt);
  return {runId, predictions.size()};
}

void validateModelImport(const inference::ManifestModelPackage& package,
                         const ModelImportIdentity& identity) {
  const auto& manifest = package.manifest;
  const auto& modelPackage = package.modelPackage;
  if (manifest.modelId != modelPackage.identity.modelId ||
      manifest.semanticModelRevision != modelPackage.identity.semanticModelSha256 ||
      manifest.artifactRevision != modelPackage.identity.sourceArtifactSha256 ||
      manifest.vocabularyRevision != modelPackage.identity.vocabularySha256 ||
      manifest.preprocessVersion != modelPackage.identity.preprocessVersion ||
      manifest.tagCount != modelPackage.vocabulary.size()) {
    throw std::invalid_argument("model manifest and package identity do not match");
  }
  requireUuid(identity.vocabularyUuid, "vocabulary UUID");
  requireUuid(identity.modelUuid, "model UUID");
  if (identity.tagUuids.size() != manifest.tagCount) {
    throw std::invalid_argument("tag UUID count does not match vocabulary");
  }
  if (identity.artifactPrecision.empty()) {
    throw std::invalid_argument("artifact precision must not be empty");
  }
  std::unordered_set<std::string> uuids;
  uuids.reserve(identity.tagUuids.size());
  for (const std::string& uuid : identity.tagUuids) {
    requireUuid(uuid, "tag UUID");
    if (!uuids.insert(uuid).second) {
      throw std::invalid_argument("tag UUIDs must be unique");
    }
  }
}


}  // namespace detail

using namespace detail;

std::string normalizedTagName(std::string_view name) {
  const auto isAsciiSpace = [](unsigned char value) {
    return value == ' ' || value == '\t' || value == '\n' || value == '\r' ||
           value == '\f' || value == '\v';
  };
  while (!name.empty() && isAsciiSpace(name.front())) name.remove_prefix(1);
  while (!name.empty() && isAsciiSpace(name.back())) name.remove_suffix(1);
  if (name.empty()) throw std::invalid_argument("tag name must not be empty");
  std::string result(name);
  std::ranges::transform(result, result.begin(), [](unsigned char value) {
    return static_cast<char>(value >= 'A' && value <= 'Z'
                                 ? value + ('a' - 'A')
                                 : value);
  });
  return result;
}

CatalogInferenceBackend catalogBackend(
    inference::InferenceBackend backend) {
  switch (backend) {
    case inference::InferenceBackend::onnxCpu:
      return CatalogInferenceBackend::onnxCpu;
    case inference::InferenceBackend::onnxCuda:
      return CatalogInferenceBackend::onnxCuda;
    case inference::InferenceBackend::windowsMl:
      return CatalogInferenceBackend::windowsMl;
    case inference::InferenceBackend::tensorRt:
      return CatalogInferenceBackend::tensorRt;
  }
  throw std::invalid_argument("inference backend is invalid");
}

// SQLite also bounds its own path buffers, independently of the Win32 prefix.
#ifdef _WIN32
static constexpr const char* kCatalogVfs = "win32-longpath";
#else
static constexpr const char* kCatalogVfs = nullptr;
#endif

CatalogDatabase CatalogDatabase::open(const std::filesystem::path& path) {
  if (path.empty() || !path.is_absolute()) {
    throw std::invalid_argument("catalog database path must be absolute");
  }
  const std::filesystem::path normalized = path.lexically_normal();
  // SQLite ultimately reaches the Win32 filesystem through its UTF-8 API.
  // Keep the logical path (without an OS-only prefix) in the catalog object,
  // but use the I/O form for every filesystem probe and for sqlite3_open_v2.
  // This lets a normal absolute path address a deep data root even when the
  // process receives no explicit \\?\ prefix in its command line.
  const std::filesystem::path ioNormalized = core::pathForFilesystem(normalized);
  if (std::filesystem::is_symlink(ioNormalized)) {
    throw std::invalid_argument("catalog database must not be a symlink");
  }
  const std::filesystem::path parent = normalized.parent_path();
  const std::filesystem::path ioParent = core::pathForFilesystem(parent);
  std::filesystem::create_directories(ioParent);
  if (std::filesystem::is_symlink(ioParent) ||
      !std::filesystem::is_directory(ioParent)) {
    throw std::invalid_argument(
        "catalog database parent must be a non-symlink directory");
  }

  sqlite3* raw = nullptr;
  const std::string ioPath = core::pathToNativeUtf8(ioNormalized);
  const int result = sqlite3_open_v2(
      ioPath.c_str(), &raw,
      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
      kCatalogVfs);
  std::unique_ptr<sqlite3, void (*)(sqlite3*)> connection(
      raw, [](sqlite3* database) {
        if (database != nullptr) sqlite3_close_v2(database);
      });
  if (result != SQLITE_OK) {
    const std::string message = raw == nullptr ? "unknown SQLite error"
                                               : sqlite3_errmsg(raw);
    throw std::runtime_error("failed to open catalog database: " + message);
  }
  sqlite3_extended_result_codes(raw, 1);
  sqlite3_busy_timeout(raw, 5000);
  execute(raw, "PRAGMA foreign_keys=ON");
  execute(raw, "PRAGMA journal_mode=WAL");
  execute(raw, "PRAGMA synchronous=NORMAL");
  applyMigrations(raw);
  return CatalogDatabase(normalized, std::move(connection));
}

CatalogDatabase::CatalogDatabase(
    std::filesystem::path path,
    std::unique_ptr<sqlite3, void (*)(sqlite3*)> connection)
    : path_(std::move(path)),
      connection_(std::move(connection)),
      semanticCache_(std::make_unique<SemanticIndexCache>()) {}
CatalogDatabase::~CatalogDatabase() = default;
CatalogDatabase::CatalogDatabase(CatalogDatabase&&) noexcept = default;
CatalogDatabase& CatalogDatabase::operator=(CatalogDatabase&&) noexcept = default;

const std::filesystem::path& CatalogDatabase::path() const noexcept { return path_; }

int CatalogDatabase::schemaVersion() const {
  Statement statement(connection_.get(), "SELECT MAX(version) FROM schema_migrations");
  if (statement.step() != SQLITE_ROW) return 0;
  return sqlite3_column_int(statement.get(), 0);
}

std::string CatalogDatabase::journalMode() const {
  Statement statement(connection_.get(), "PRAGMA journal_mode");
  if (statement.step() != SQLITE_ROW) fail(connection_.get(), "missing journal mode");
  return reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 0));
}

bool CatalogDatabase::foreignKeysEnabled() const {
  Statement statement(connection_.get(), "PRAGMA foreign_keys");
  return statement.step() == SQLITE_ROW && sqlite3_column_int(statement.get(), 0) == 1;
}

void CatalogDatabase::backupTo(const std::filesystem::path& destination) const {
  if (destination.empty() || !destination.is_absolute()) {
    throw std::invalid_argument("catalog backup destination must be an absolute path");
  }
  const std::filesystem::path normalized = destination.lexically_normal();
  const auto ioDestination = core::pathForFilesystem(normalized);
  if (std::filesystem::exists(ioDestination)) {
    throw std::invalid_argument("catalog backup destination already exists");
  }
  if (normalized.has_parent_path()) {
    std::filesystem::create_directories(ioDestination.parent_path());
  }
  const std::string destinationUtf8 = core::pathToNativeUtf8(ioDestination);
  Statement vacuum(connection_.get(), "VACUUM INTO ?");
  vacuum.bindText(1, destinationUtf8);
  if (vacuum.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to write catalog backup snapshot");
  }

  sqlite3* rawVerify = nullptr;
  const int openResult = sqlite3_open_v2(
      destinationUtf8.c_str(), &rawVerify, SQLITE_OPEN_READONLY, kCatalogVfs);
  std::unique_ptr<sqlite3, void (*)(sqlite3*)> verify(
      rawVerify, [](sqlite3* handle) {
        if (handle != nullptr) sqlite3_close_v2(handle);
      });
  if (openResult != SQLITE_OK || !verify) {
    std::error_code removeError;
    std::filesystem::remove(ioDestination, removeError);
    throw std::runtime_error("failed to verify catalog backup snapshot");
  }
  Statement integrity(verify.get(), "PRAGMA integrity_check");
  if (integrity.step() != SQLITE_ROW ||
      std::string_view(reinterpret_cast<const char*>(
          sqlite3_column_text(integrity.get(), 0))) != "ok") {
    verify.reset();
    std::error_code removeError;
    std::filesystem::remove(ioDestination, removeError);
    throw std::runtime_error("catalog backup snapshot failed integrity check");
  }
}

}  // namespace tagger::catalog
