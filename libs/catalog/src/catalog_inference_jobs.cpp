#include "catalog_database_internal.hpp"

#include "tagger/core/portable_path.hpp"
#include "tagger/core/uuid.hpp"

#include <json/json.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tagger::catalog {
using namespace detail;

namespace {

std::string_view executionStatusName(InferenceExecutionStatus status) {
  switch (status) {
    case InferenceExecutionStatus::awaitingUpload: return "awaitingUpload";
    case InferenceExecutionStatus::queued: return "queued";
    case InferenceExecutionStatus::running: return "running";
    case InferenceExecutionStatus::succeeded: return "succeeded";
    case InferenceExecutionStatus::failed: return "failed";
    case InferenceExecutionStatus::cancelled: return "cancelled";
  }
  throw std::invalid_argument("invalid inference execution status");
}

InferenceExecutionStatus parseExecutionStatus(std::string_view value) {
  if (value == "awaitingUpload") return InferenceExecutionStatus::awaitingUpload;
  if (value == "queued") return InferenceExecutionStatus::queued;
  if (value == "running") return InferenceExecutionStatus::running;
  if (value == "succeeded") return InferenceExecutionStatus::succeeded;
  if (value == "failed") return InferenceExecutionStatus::failed;
  if (value == "cancelled") return InferenceExecutionStatus::cancelled;
  throw std::runtime_error("catalog contains invalid inference execution status");
}

std::string_view executionInputKindName(InferenceExecutionInputKind kind) {
  switch (kind) {
    case InferenceExecutionInputKind::upload: return "upload";
    case InferenceExecutionInputKind::catalog: return "catalog";
  }
  throw std::invalid_argument("invalid inference execution input kind");
}

InferenceExecutionInputKind parseExecutionInputKind(std::string_view value) {
  if (value == "upload") return InferenceExecutionInputKind::upload;
  if (value == "catalog") return InferenceExecutionInputKind::catalog;
  throw std::runtime_error("catalog contains invalid inference execution input kind");
}

std::string_view executionItemStatusName(InferenceExecutionItemStatus status) {
  switch (status) {
    case InferenceExecutionItemStatus::pending: return "pending";
    case InferenceExecutionItemStatus::ready: return "ready";
    case InferenceExecutionItemStatus::running: return "running";
    case InferenceExecutionItemStatus::succeeded: return "succeeded";
    case InferenceExecutionItemStatus::failed: return "failed";
    case InferenceExecutionItemStatus::cancelled: return "cancelled";
  }
  throw std::invalid_argument("invalid inference execution item status");
}

InferenceExecutionItemStatus parseExecutionItemStatus(std::string_view value) {
  if (value == "pending") return InferenceExecutionItemStatus::pending;
  if (value == "ready") return InferenceExecutionItemStatus::ready;
  if (value == "running") return InferenceExecutionItemStatus::running;
  if (value == "succeeded") return InferenceExecutionItemStatus::succeeded;
  if (value == "failed") return InferenceExecutionItemStatus::failed;
  if (value == "cancelled") return InferenceExecutionItemStatus::cancelled;
  throw std::runtime_error("catalog contains invalid inference execution item status");
}

InferenceExecutionRecord readInferenceExecution(sqlite3* database,
                                                sqlite3_stmt* statement) {
  InferenceExecutionRecord result;
  result.id = sqlite3_column_int64(statement, 0);
  result.uuid = std::string(columnText(statement, 1));
  result.ownerId = std::string(columnText(statement, 2));
  result.requestUuid = std::string(columnText(statement, 3));
  result.requestHash = std::string(columnText(statement, 4));
  result.model.modelId = std::string(columnText(statement, 5));
  result.model.semanticModelSha256 = std::string(columnText(statement, 6));
  result.model.sourceArtifactSha256 = std::string(columnText(statement, 7));
  result.model.vocabularySha256 = std::string(columnText(statement, 8));
  result.model.preprocessVersion = sqlite3_column_int(statement, 9);
  result.status = parseExecutionStatus(columnText(statement, 10));
  result.createdAt = sqlite3_column_int64(statement, 11);
  result.updatedAt = sqlite3_column_int64(statement, 12);
  result.completedAt = optionalInteger(statement, 13);
  result.expiresAt = sqlite3_column_int64(statement, 14);

  Statement items(database,
                  "SELECT ordinal,client_image_id,input_kind,encoding,byte_length,sha256,"
                  "source_key,source_identity,status FROM inference_execution_items "
                  "WHERE job_id=? ORDER BY ordinal");
  items.bindInteger(1, result.id);
  while (items.step() == SQLITE_ROW) {
    InferenceExecutionItemRecord item;
    item.ordinal = static_cast<std::size_t>(sqlite3_column_int64(items.get(), 0));
    item.input.clientImageUuid = std::string(columnText(items.get(), 1));
    item.input.inputKind = parseExecutionInputKind(columnText(items.get(), 2));
    if (item.input.inputKind == InferenceExecutionInputKind::upload) {
      item.input.encoding = std::string(columnText(items.get(), 3));
      item.input.byteLength =
          static_cast<std::uint64_t>(sqlite3_column_int64(items.get(), 4));
      item.input.sha256 = std::string(columnText(items.get(), 5));
    } else {
      item.input.sourceKey = std::string(columnText(items.get(), 6));
      item.input.sourceIdentity = std::string(columnText(items.get(), 7));
    }
    item.input.status = parseExecutionItemStatus(columnText(items.get(), 8));
    result.items.push_back(std::move(item));
  }
  return result;
}

constexpr const char* kInferenceExecutionColumns =
    "id,uuid,owner_id,request_id,request_hash,model_id,semantic_revision,"
    "artifact_revision,vocabulary_revision,preprocess_version,status,created_at,"
    "updated_at,completed_at,expires_at";

}  // namespace

InferenceExecutionRecord CatalogDatabase::createInferenceExecution(
    const NewInferenceExecution& execution,
    std::size_t maximumActiveJobsPerOwner) {
  core::requireUuidV7(execution.uuid, "inference execution UUID");
  core::requireUuidV7(execution.requestUuid, "inference request UUID");
  if (execution.ownerId.empty() || execution.requestHash.empty() ||
      execution.model.modelId.empty() ||
      execution.model.semanticModelSha256.empty() ||
      execution.model.sourceArtifactSha256.empty() ||
      execution.model.vocabularySha256.empty() ||
      execution.model.preprocessVersion <= 0 || execution.items.empty() ||
      execution.expiresAt <= execution.createdAt ||
      maximumActiveJobsPerOwner == 0) {
    throw std::invalid_argument("inference execution fields are invalid");
  }
  std::unordered_set<std::string> clientImageUuids;
  for (const auto& item : execution.items) {
    core::requireUuidV7(item.clientImageUuid, "client image UUID");
    const bool upload = item.inputKind == InferenceExecutionInputKind::upload;
    const bool validUpload = !item.encoding.empty() && item.byteLength > 0 &&
                             !item.sha256.empty() && item.sourceKey.empty() &&
                             item.sourceIdentity.empty();
    const bool validCatalog = item.encoding.empty() && item.byteLength == 0 &&
                              item.sha256.empty() && !item.sourceKey.empty() &&
                              !item.sourceIdentity.empty();
    if (!clientImageUuids.insert(item.clientImageUuid).second ||
        (upload ? !validUpload : !validCatalog)) {
      throw std::invalid_argument("inference execution item is invalid");
    }
  }

  Transaction transaction(connection_.get());
  Statement insert(
      connection_.get(),
      "INSERT OR IGNORE INTO inference_execution_jobs("
      "uuid,owner_id,request_id,request_hash,model_id,semantic_revision,"
      "artifact_revision,vocabulary_revision,preprocess_version,status,created_at,"
      "updated_at,expires_at) VALUES(?,?,?,?,?,?,?,?,?,'awaitingUpload',?,?,?)");
  insert.bindText(1, execution.uuid);
  insert.bindText(2, execution.ownerId);
  insert.bindText(3, execution.requestUuid);
  insert.bindText(4, execution.requestHash);
  insert.bindText(5, execution.model.modelId);
  insert.bindText(6, execution.model.semanticModelSha256);
  insert.bindText(7, execution.model.sourceArtifactSha256);
  insert.bindText(8, execution.model.vocabularySha256);
  insert.bindInteger(9, execution.model.preprocessVersion);
  insert.bindInteger(10, execution.createdAt);
  insert.bindInteger(11, execution.createdAt);
  insert.bindInteger(12, execution.expiresAt);
  if (insert.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to create inference execution");
  }
  const bool created = sqlite3_changes(connection_.get()) == 1;

  if (created) {
    Statement activeCount(
        connection_.get(),
        "SELECT COUNT(*) FROM inference_execution_jobs WHERE owner_id=? "
        "AND status IN ('awaitingUpload','queued','running')");
    activeCount.bindText(1, execution.ownerId);
    if (activeCount.step() != SQLITE_ROW) {
      fail(connection_.get(), "failed to count active inference executions");
    }
    const std::int64_t activeJobs = sqlite3_column_int64(activeCount.get(), 0);
    if (activeJobs < 0) {
      throw std::runtime_error("active inference execution count is invalid");
    }
    if (static_cast<std::uint64_t>(activeJobs) > maximumActiveJobsPerOwner) {
      throw std::runtime_error("inference execution active job limit exceeded");
    }
  }

  const std::string query = std::string("SELECT ") + kInferenceExecutionColumns +
      " FROM inference_execution_jobs WHERE owner_id=? AND request_id=?";
  Statement find(connection_.get(), query.c_str());
  find.bindText(1, execution.ownerId);
  find.bindText(2, execution.requestUuid);
  if (find.step() != SQLITE_ROW) {
    throw std::runtime_error("inference execution identity conflicts with existing job");
  }
  InferenceExecutionRecord result = readInferenceExecution(connection_.get(), find.get());
  if (!created) {
    if (result.requestHash != execution.requestHash) {
      throw std::invalid_argument("inference execution idempotency conflict");
    }
    result.reused = true;
    transaction.commit();
    return result;
  }

  Statement itemInsert(
      connection_.get(),
      "INSERT INTO inference_execution_items("
      "job_id,ordinal,client_image_id,input_kind,encoding,byte_length,sha256,"
      "source_key,source_identity,status) VALUES(?,?,?,?,?,?,?,?,?,?)");
  for (std::size_t ordinal = 0; ordinal < execution.items.size(); ++ordinal) {
    const auto& item = execution.items[ordinal];
    itemInsert.bindInteger(1, result.id);
    itemInsert.bindInteger(2, static_cast<std::int64_t>(ordinal));
    itemInsert.bindText(3, item.clientImageUuid);
    itemInsert.bindText(4, executionInputKindName(item.inputKind));
    if (item.inputKind == InferenceExecutionInputKind::upload) {
      itemInsert.bindText(5, item.encoding);
      itemInsert.bindInteger(6,
                             checkedInteger(item.byteLength, "input byte length"));
      itemInsert.bindText(7, item.sha256);
      itemInsert.bindNull(8);
      itemInsert.bindNull(9);
    } else {
      itemInsert.bindNull(5);
      itemInsert.bindNull(6);
      itemInsert.bindNull(7);
      itemInsert.bindText(8, item.sourceKey);
      itemInsert.bindText(9, item.sourceIdentity);
    }
    itemInsert.bindText(10, executionItemStatusName(item.status));
    if (itemInsert.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to create inference execution item");
    }
    itemInsert.reset();
  }
  transaction.commit();
  result.items.clear();
  result = *findInferenceExecution(execution.ownerId, execution.requestUuid);
  return result;
}

std::optional<InferenceExecutionRecord> CatalogDatabase::findInferenceExecution(
    std::string_view ownerId, std::string_view requestUuid) const {
  if (ownerId.empty()) throw std::invalid_argument("inference owner must not be empty");
  core::requireUuidV7(requestUuid, "inference request UUID");
  const std::string query = std::string("SELECT ") + kInferenceExecutionColumns +
      " FROM inference_execution_jobs WHERE owner_id=? AND request_id=?";
  Statement statement(connection_.get(), query.c_str());
  statement.bindText(1, ownerId);
  statement.bindText(2, requestUuid);
  if (statement.step() != SQLITE_ROW) return std::nullopt;
  return readInferenceExecution(connection_.get(), statement.get());
}

std::optional<InferenceExecutionRecord>
CatalogDatabase::findInferenceExecutionByUuid(
    std::string_view ownerId, std::string_view executionUuid) const {
  if (ownerId.empty()) throw std::invalid_argument("inference owner must not be empty");
  core::requireUuidV7(executionUuid, "inference execution UUID");
  const std::string query = std::string("SELECT ") + kInferenceExecutionColumns +
      " FROM inference_execution_jobs WHERE owner_id=? AND uuid=?";
  Statement statement(connection_.get(), query.c_str());
  statement.bindText(1, ownerId);
  statement.bindText(2, executionUuid);
  if (statement.step() != SQLITE_ROW) return std::nullopt;
  return readInferenceExecution(connection_.get(), statement.get());
}

std::optional<InferenceExecutionRecord>
CatalogDatabase::findInferenceExecutionByUuid(
    std::string_view executionUuid) const {
  core::requireUuidV7(executionUuid, "inference execution UUID");
  const std::string query = std::string("SELECT ") + kInferenceExecutionColumns +
                            " FROM inference_execution_jobs WHERE uuid=?";
  Statement statement(connection_.get(), query.c_str());
  statement.bindText(1, executionUuid);
  if (statement.step() != SQLITE_ROW) return std::nullopt;
  return readInferenceExecution(connection_.get(), statement.get());
}

PersistedInferenceExecutionResultPage
CatalogDatabase::listInferenceExecutionResults(
    std::string_view ownerId, std::string_view executionUuid,
    std::optional<std::size_t> afterOrdinal, std::size_t limit) const {
  if (ownerId.empty()) throw std::invalid_argument("inference owner must not be empty");
  core::requireUuidV7(executionUuid, "inference execution UUID");
  if (limit == 0 || limit > 1000) {
    throw std::invalid_argument("inference result limit must be within [1, 1000]");
  }
  const auto execution = findInferenceExecutionByUuid(ownerId, executionUuid);
  if (!execution) throw std::out_of_range("inference execution was not found");

  Statement items(
      connection_.get(),
      "SELECT i.ordinal,i.client_image_id,i.status,i.backend,i.completed_at,"
      "i.result_json,i.error_code,i.retryable FROM inference_execution_items i "
      "WHERE i.job_id=? AND i.ordinal>? ORDER BY i.ordinal LIMIT ?");
  items.bindInteger(1, execution->id);
  items.bindInteger(2, afterOrdinal
      ? checkedInteger(*afterOrdinal, "inference result ordinal") : -1);
  items.bindInteger(3, checkedInteger(limit + 1, "inference result limit"));
  PersistedInferenceExecutionResultPage page;
  while (items.step() == SQLITE_ROW) {
    if (page.items.size() == limit) {
      page.nextOrdinal = page.items.back().ordinal;
      break;
    }
    PersistedInferenceExecutionItemResult item;
    item.ordinal = static_cast<std::size_t>(sqlite3_column_int64(items.get(), 0));
    item.clientImageUuid = std::string(columnText(items.get(), 1));
    item.status = parseExecutionItemStatus(columnText(items.get(), 2));
    if (sqlite3_column_type(items.get(), 3) != SQLITE_NULL) {
      item.backend = std::string(columnText(items.get(), 3));
    }
    item.completedAt = optionalInteger(items.get(), 4);
    item.errorCode = optionalText(items.get(), 6);
    if (sqlite3_column_type(items.get(), 7) != SQLITE_NULL) {
      item.retryable = sqlite3_column_int(items.get(), 7) != 0;
    }
    if (item.status == InferenceExecutionItemStatus::succeeded) {
      const auto resultJson = optionalText(items.get(), 5);
      if (!resultJson) {
        throw std::runtime_error("successful inference item has no result identity");
      }
      Json::CharReaderBuilder readerBuilder;
      readerBuilder["collectComments"] = false;
      readerBuilder["rejectDupKeys"] = true;
      std::unique_ptr<Json::CharReader> reader(readerBuilder.newCharReader());
      Json::Value result;
      std::string errors;
      if (!reader->parse(resultJson->data(), resultJson->data() + resultJson->size(),
                         &result, &errors) || !result.isObject() ||
          result.getMemberNames() !=
              std::vector<std::string>({"displayTagIndices", "runUuid",
                                        "schemaVersion"}) ||
          result["schemaVersion"].asInt() != 1 ||
          !result["runUuid"].isString() ||
          !result["displayTagIndices"].isArray()) {
        throw std::runtime_error("successful inference item result is invalid");
      }
      const std::string runUuid = result["runUuid"].asString();
      core::requireUuidV7(runUuid, "inference result run UUID");
      std::unordered_set<std::size_t> displayIndices;
      for (const auto& value : result["displayTagIndices"]) {
        if (!value.isUInt64() || value.asUInt64() >
                static_cast<Json::UInt64>(std::numeric_limits<std::size_t>::max()) ||
            !displayIndices.insert(static_cast<std::size_t>(value.asUInt64())).second) {
          throw std::runtime_error("inference display tag indices are invalid");
        }
      }

      Statement tags(
          connection_.get(),
          "SELECT t.tag_index,t.name,t.category,o.confidence FROM inference_runs r "
          "JOIN models m ON m.id=r.model_id "
          "JOIN tag_vocabularies v ON v.id=m.vocabulary_id "
          "JOIN tag_observations o ON o.inference_run_id=r.id AND o.source='model' "
          "JOIN tags t ON t.id=o.tag_id AND t.vocabulary_id=m.vocabulary_id "
          "WHERE r.uuid=? AND r.status='succeeded' AND m.model_id=? "
          "AND m.revision=? AND m.artifact_revision=? AND v.revision=? "
          "AND m.preprocess_version=? ORDER BY CASE t.category WHEN 0 THEN 0 "
          "WHEN 4 THEN 1 WHEN 9 THEN 2 ELSE 3 END,o.confidence DESC,t.tag_index");
      tags.bindText(1, runUuid);
      tags.bindText(2, execution->model.modelId);
      tags.bindText(3, execution->model.semanticModelSha256);
      tags.bindText(4, execution->model.sourceArtifactSha256);
      tags.bindText(5, execution->model.vocabularySha256);
      tags.bindInteger(6, execution->model.preprocessVersion);
      std::unordered_set<std::size_t> foundIndices;
      while (tags.step() == SQLITE_ROW) {
        const auto rawIndex = sqlite3_column_int64(tags.get(), 0);
        const double confidence = sqlite3_column_double(tags.get(), 3);
        if (rawIndex < 0 || !std::isfinite(confidence) || confidence < 0.0 ||
            confidence > 1.0) {
          throw std::runtime_error("persisted inference tag is invalid");
        }
        PersistedInferenceExecutionTag tag{
            static_cast<std::size_t>(rawIndex),
            std::string(columnText(tags.get(), 1)),
            sqlite3_column_int(tags.get(), 2),
            static_cast<float>(confidence)};
        if (!foundIndices.insert(tag.tagIndex).second) {
          throw std::runtime_error("persisted inference tags contain duplicates");
        }
        item.tags.push_back(tag);
        if (displayIndices.contains(tag.tagIndex)) item.displayTags.push_back(tag);
      }
      if (item.tags.empty() || item.displayTags.size() != displayIndices.size()) {
        throw std::runtime_error("persisted inference result identity is inconsistent");
      }
    }
    page.items.push_back(std::move(item));
  }
  return page;
}

Job CatalogDatabase::commitCatalogInferenceExecution(
    std::string_view ownerId, std::string_view requestUuid,
    std::int64_t committedAt, std::string_view requestedBackend) {
  if (ownerId.empty()) throw std::invalid_argument("inference owner must not be empty");
  if (!requestedBackend.empty() && requestedBackend != "onnxCpu" &&
      requestedBackend != "onnxCuda" && requestedBackend != "windowsMl") {
    throw std::invalid_argument(
        "inference backend must be onnxCpu, onnxCuda, or windowsMl");
  }
  core::requireUuidV7(requestUuid, "inference request UUID");
  if (committedAt < 0) {
    throw std::invalid_argument("inference commit time must not be negative");
  }

  Transaction transaction(connection_.get());
  const std::string executionQuery =
      std::string("SELECT ") + kInferenceExecutionColumns +
      " FROM inference_execution_jobs WHERE owner_id=? AND request_id=?";
  Statement executionStatement(connection_.get(), executionQuery.c_str());
  executionStatement.bindText(1, ownerId);
  executionStatement.bindText(2, requestUuid);
  if (executionStatement.step() != SQLITE_ROW) {
    throw std::out_of_range("inference execution was not found");
  }
  InferenceExecutionRecord execution =
      readInferenceExecution(connection_.get(), executionStatement.get());

  const std::string jobQuery =
      std::string("SELECT ") + kJobColumns + " FROM jobs WHERE uuid=?";
  Statement existingJob(connection_.get(), jobQuery.c_str());
  existingJob.bindText(1, execution.uuid);
  if (existingJob.step() == SQLITE_ROW) {
    Job job = readJob(existingJob.get());
    if (job.type != "inference" ||
        execution.status == InferenceExecutionStatus::awaitingUpload) {
      throw std::runtime_error(
          "inference execution and worker job state are inconsistent");
    }
    if (!requestedBackend.empty()) {
      Json::CharReaderBuilder reader;
      Json::Value payload;
      std::string errors;
      std::istringstream input(job.payloadJson);
      if (!Json::parseFromStream(reader, input, &payload, &errors) ||
          payload["requestedBackend"].asString() != requestedBackend) {
        throw std::invalid_argument(
            "inference request ID was already used for a different backend");
      }
    }
    transaction.commit();
    return job;
  }
  if (execution.status != InferenceExecutionStatus::awaitingUpload) {
    throw std::runtime_error(
        "inference execution is committed without a worker job");
  }

  std::unordered_set<std::string> sourceKeys;
  Json::Value imageIds(Json::arrayValue);
  for (const auto& item : execution.items) {
    if (item.input.inputKind != InferenceExecutionInputKind::catalog ||
        item.input.status != InferenceExecutionItemStatus::ready ||
        !core::isUuidV7(item.input.sourceKey) ||
        !sourceKeys.insert(item.input.sourceKey).second) {
      throw std::invalid_argument("inference execution inputs are incomplete");
    }
    imageIds.append(item.input.sourceKey);
  }

  Json::Value payload(Json::objectValue);
  payload["imageIds"] = std::move(imageIds);
  if (!requestedBackend.empty()) payload["requestedBackend"] = std::string(requestedBackend);
  payload["modelId"] = execution.model.modelId;
  payload["revision"] = execution.model.semanticModelSha256;
  payload["selectedBackend"] = Json::Value();
  payload["unavailableBackends"] = Json::Value(Json::arrayValue);
  payload["batchSize"] = Json::Value();
  Json::Value timing(Json::objectValue);
  timing["initializationMilliseconds"] = Json::Value();
  timing["preprocessingMilliseconds"] = 0.0;
  timing["inferenceMilliseconds"] = 0.0;
  timing["persistenceMilliseconds"] = 0.0;
  timing["processedImages"] = Json::UInt64(0);
  payload["timing"] = std::move(timing);
  Json::StreamWriterBuilder writer;
  writer["indentation"] = "";
  writer["commentStyle"] = "None";
  const std::string payloadJson = Json::writeString(writer, payload);

  Statement insertJob(
      connection_.get(),
      "INSERT INTO jobs(uuid,type,status,priority,total,payload_version,"
      "payload_json,created_at,updated_at) VALUES(?,'inference','queued',0,?,1,?,?,?)");
  insertJob.bindText(1, execution.uuid);
  insertJob.bindInteger(2, checkedInteger(execution.items.size(), "job total"));
  insertJob.bindText(3, payloadJson);
  insertJob.bindInteger(4, committedAt);
  insertJob.bindInteger(5, committedAt);
  if (insertJob.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to create inference worker job");
  }

  Statement updateExecution(
      connection_.get(),
      "UPDATE inference_execution_jobs SET status='queued',updated_at=? "
      "WHERE id=? AND status='awaitingUpload'");
  updateExecution.bindInteger(1, committedAt);
  updateExecution.bindInteger(2, execution.id);
  if (updateExecution.step() != SQLITE_DONE ||
      sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("failed to commit inference execution");
  }
  transaction.commit();
  const auto job = findJob(execution.uuid);
  if (!job) throw std::runtime_error("committed inference worker job was not found");
  return *job;
}

std::optional<Job> CatalogDatabase::cancelCatalogInferenceExecution(
    std::string_view ownerId, std::string_view requestUuid,
    std::int64_t cancelledAt) {
  if (ownerId.empty()) throw std::invalid_argument("inference owner must not be empty");
  core::requireUuidV7(requestUuid, "inference request UUID");
  if (cancelledAt < 0) {
    throw std::invalid_argument("inference cancellation time must not be negative");
  }

  Transaction transaction(connection_.get());
  const std::string executionQuery =
      std::string("SELECT ") + kInferenceExecutionColumns +
      " FROM inference_execution_jobs WHERE owner_id=? AND request_id=?";
  Statement executionStatement(connection_.get(), executionQuery.c_str());
  executionStatement.bindText(1, ownerId);
  executionStatement.bindText(2, requestUuid);
  if (executionStatement.step() != SQLITE_ROW) {
    throw std::out_of_range("inference execution was not found");
  }
  InferenceExecutionRecord execution =
      readInferenceExecution(connection_.get(), executionStatement.get());

  const std::string jobQuery =
      std::string("SELECT ") + kJobColumns + " FROM jobs WHERE uuid=?";
  Statement jobStatement(connection_.get(), jobQuery.c_str());
  jobStatement.bindText(1, execution.uuid);
  std::optional<Job> job;
  if (jobStatement.step() == SQLITE_ROW) {
    job = readJob(jobStatement.get());
    if (job->type != "inference") {
      throw std::runtime_error(
          "inference execution and worker job state are inconsistent");
    }
  }

  if (!job) {
    if (execution.status == InferenceExecutionStatus::cancelled) {
      transaction.commit();
      return std::nullopt;
    }
    if (execution.status != InferenceExecutionStatus::awaitingUpload) {
      throw std::runtime_error(
          "inference execution is active without a worker job");
    }
    Statement cancelItems(
        connection_.get(),
        "UPDATE inference_execution_items SET status='cancelled',completed_at=? "
        "WHERE job_id=? AND status IN ('pending','ready')");
    cancelItems.bindInteger(1, cancelledAt);
    cancelItems.bindInteger(2, execution.id);
    if (cancelItems.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to cancel inference execution items");
    }
    Statement cancelExecution(
        connection_.get(),
        "UPDATE inference_execution_jobs SET status='cancelled',updated_at=?,"
        "completed_at=? WHERE id=? AND status='awaitingUpload'");
    cancelExecution.bindInteger(1, cancelledAt);
    cancelExecution.bindInteger(2, cancelledAt);
    cancelExecution.bindInteger(3, execution.id);
    if (cancelExecution.step() != SQLITE_DONE ||
        sqlite3_changes(connection_.get()) != 1) {
      throw std::runtime_error("failed to cancel inference execution");
    }
    transaction.commit();
    return std::nullopt;
  }

  const bool active = job->status == JobStatus::queued ||
                      job->status == JobStatus::running ||
                      job->status == JobStatus::paused;
  if (active) {
    Statement cancelJob(
        connection_.get(),
        "UPDATE jobs SET status='cancelled',updated_at=?,completed_at=? "
        "WHERE uuid=? AND status IN ('queued','running','paused')");
    cancelJob.bindInteger(1, cancelledAt);
    cancelJob.bindInteger(2, cancelledAt);
    cancelJob.bindText(3, execution.uuid);
    if (cancelJob.step() != SQLITE_DONE ||
        sqlite3_changes(connection_.get()) != 1) {
      throw std::runtime_error("failed to cancel inference worker job");
    }
    Statement cancelItems(
        connection_.get(),
        "UPDATE inference_execution_items SET status='cancelled',completed_at=? "
        "WHERE job_id=? AND status IN ('pending','ready','running')");
    cancelItems.bindInteger(1, cancelledAt);
    cancelItems.bindInteger(2, execution.id);
    if (cancelItems.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to cancel inference execution items");
    }
    Statement cancelExecution(
        connection_.get(),
        "UPDATE inference_execution_jobs SET status='cancelled',updated_at=?,"
        "completed_at=? WHERE id=? AND status IN ('queued','running')");
    cancelExecution.bindInteger(1, cancelledAt);
    cancelExecution.bindInteger(2, cancelledAt);
    cancelExecution.bindInteger(3, execution.id);
    if (cancelExecution.step() != SQLITE_DONE ||
        sqlite3_changes(connection_.get()) != 1) {
      throw std::runtime_error("failed to cancel committed inference execution");
    }
  }
  transaction.commit();
  const auto current = findJob(execution.uuid);
  if (!current) throw std::runtime_error("cancelled inference worker job was not found");
  return current;
}

void CatalogDatabase::pauseCatalogInferenceExecution(
    std::string_view executionUuid, std::int64_t pausedAt) {
  core::requireUuidV7(executionUuid, "inference execution UUID");
  if (pausedAt < 0) throw std::invalid_argument("inference pause time must not be negative");
  Transaction transaction(connection_.get());
  Statement pauseJob(
      connection_.get(),
      "UPDATE jobs SET status='paused',updated_at=? WHERE uuid=? AND type='inference' "
      "AND status IN ('queued','running')");
  pauseJob.bindInteger(1, pausedAt);
  pauseJob.bindText(2, executionUuid);
  if (pauseJob.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("inference worker job cannot be paused");
  }
  Statement resetItems(
      connection_.get(),
      "UPDATE inference_execution_items SET status='ready',backend=NULL,completed_at=NULL,"
      "result_json=NULL,error_code=NULL,retryable=NULL WHERE status='running' AND "
      "job_id=(SELECT id FROM inference_execution_jobs WHERE uuid=?)");
  resetItems.bindText(1, executionUuid);
  if (resetItems.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to reset paused inference items");
  }
  Statement pauseExecution(
      connection_.get(),
      "UPDATE inference_execution_jobs SET status='queued',updated_at=? WHERE uuid=? "
      "AND status IN ('queued','running')");
  pauseExecution.bindInteger(1, pausedAt);
  pauseExecution.bindText(2, executionUuid);
  if (pauseExecution.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("inference execution cannot be paused");
  }
  transaction.commit();
}

void CatalogDatabase::resumeCatalogInferenceExecution(
    std::string_view executionUuid, std::int64_t resumedAt) {
  core::requireUuidV7(executionUuid, "inference execution UUID");
  if (resumedAt < 0) throw std::invalid_argument("inference resume time must not be negative");
  Transaction transaction(connection_.get());
  Statement resumeJob(
      connection_.get(),
      "UPDATE jobs SET status='queued',started_at=NULL,updated_at=? WHERE uuid=? "
      "AND type='inference' AND status='paused'");
  resumeJob.bindInteger(1, resumedAt);
  resumeJob.bindText(2, executionUuid);
  if (resumeJob.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("inference worker job cannot be resumed");
  }
  Statement resumeExecution(
      connection_.get(),
      "UPDATE inference_execution_jobs SET status='queued',updated_at=? WHERE uuid=? "
      "AND status='queued'");
  resumeExecution.bindInteger(1, resumedAt);
  resumeExecution.bindText(2, executionUuid);
  if (resumeExecution.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("inference execution cannot be resumed");
  }
  transaction.commit();
}

void CatalogDatabase::retryCatalogInferenceExecution(
    std::string_view executionUuid, std::int64_t retriedAt) {
  core::requireUuidV7(executionUuid, "inference execution UUID");
  if (retriedAt < 0) throw std::invalid_argument("inference retry time must not be negative");
  Transaction transaction(connection_.get());
  Statement context(
      connection_.get(),
      "SELECT ej.id,ej.status,j.status,j.completed FROM inference_execution_jobs ej "
      "JOIN jobs j ON j.uuid=ej.uuid AND j.type='inference' WHERE ej.uuid=?");
  context.bindText(1, executionUuid);
  if (context.step() != SQLITE_ROW) {
    throw std::out_of_range("inference execution was not found");
  }
  const std::int64_t executionId = sqlite3_column_int64(context.get(), 0);
  const std::string executionStatus(columnText(context.get(), 1));
  const std::string jobStatus(columnText(context.get(), 2));
  const std::int64_t completed = sqlite3_column_int64(context.get(), 3);
  const bool retryFailed = executionStatus == "failed" && jobStatus == "failed";
  const bool retryCancelled = executionStatus == "cancelled" && jobStatus == "cancelled";
  if (!retryFailed && !retryCancelled) {
    throw std::runtime_error("inference execution cannot be retried");
  }
  Statement resetItems(
      connection_.get(),
      "UPDATE inference_execution_items SET status='ready',backend=NULL,completed_at=NULL,"
      "result_json=NULL,error_code=NULL,retryable=NULL WHERE job_id=? AND ordinal>=? "
      "AND status IN ('running','cancelled')");
  resetItems.bindInteger(1, executionId);
  resetItems.bindInteger(2, completed);
  if (resetItems.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to reset retried inference items");
  }
  Statement retryJob(
      connection_.get(),
      "UPDATE jobs SET status='queued',started_at=NULL,updated_at=?,completed_at=NULL,"
      "error_code=NULL,error_message=NULL WHERE uuid=? AND type='inference' "
      "AND status IN ('failed','cancelled')");
  retryJob.bindInteger(1, retriedAt);
  retryJob.bindText(2, executionUuid);
  if (retryJob.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("failed to retry inference worker job");
  }
  Statement retryExecution(
      connection_.get(),
      "UPDATE inference_execution_jobs SET status='queued',updated_at=?,completed_at=NULL,"
      "error_code=NULL,retryable=NULL WHERE id=? AND status IN ('failed','cancelled')");
  retryExecution.bindInteger(1, retriedAt);
  retryExecution.bindInteger(2, executionId);
  if (retryExecution.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("failed to retry inference execution");
  }
  transaction.commit();
}

}  // namespace tagger::catalog
