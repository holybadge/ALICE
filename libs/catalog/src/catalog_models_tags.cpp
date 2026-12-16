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
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tagger::catalog {
using namespace detail;

namespace {

bool matchesAlternateModelLayout(std::string_view stored,
                                 const inference::ModelManifest& manifest) {
  // Repository installs used to store two copies of the same ONNX bytes.
  // Compare the entire manifest with only that packaging change reversed.
  if (manifest.semanticModelRevision != manifest.artifactRevision) return false;
  auto alternate = manifest;
  if (manifest.semanticModelRelativePath == "model.onnx" &&
      manifest.sourceArtifactRelativePath == "model.onnx") {
    alternate.semanticModelRelativePath = "model-semantic.onnx";
    alternate.sourceArtifactRelativePath = "model-artifact.onnx";
  } else if (manifest.semanticModelRelativePath == "model-semantic.onnx" &&
             manifest.sourceArtifactRelativePath == "model-artifact.onnx") {
    alternate.semanticModelRelativePath = "model.onnx";
    alternate.sourceArtifactRelativePath = "model.onnx";
  } else {
    return false;
  }
  return stored == serializeManifest(alternate);
}

}  // namespace

ImportedModel CatalogDatabase::importModelPackage(
    const inference::ManifestModelPackage& package,
    const ModelImportIdentity& identity) {
  validateModelImport(package, identity);
  const inference::ModelManifest& manifest = package.manifest;
  const std::string manifestJson = serializeManifest(manifest);
  Transaction transaction(connection_.get());

  std::int64_t vocabularyId = 0;
  bool vocabularyReused = false;
  Statement findVocabulary(
      connection_.get(),
      "SELECT id,uuid,name,revision,tag_count FROM tag_vocabularies "
      "WHERE uuid=? OR (name=? AND revision=?)");
  findVocabulary.bindText(1, identity.vocabularyUuid);
  findVocabulary.bindText(2, manifest.vocabularyId);
  findVocabulary.bindText(3, manifest.vocabularyRevision);
  if (findVocabulary.step() == SQLITE_ROW) {
    vocabularyId = sqlite3_column_int64(findVocabulary.get(), 0);
    if (columnText(findVocabulary.get(), 1) != identity.vocabularyUuid ||
        columnText(findVocabulary.get(), 2) != manifest.vocabularyId ||
        columnText(findVocabulary.get(), 3) != manifest.vocabularyRevision ||
        sqlite3_column_int64(findVocabulary.get(), 4) !=
            checkedInteger(manifest.tagCount, "tag count") ||
        findVocabulary.step() != SQLITE_DONE) {
      throw std::runtime_error("vocabulary identity conflicts with catalog");
    }
    vocabularyReused = true;
  } else {
    Statement insertVocabulary(
        connection_.get(),
        "INSERT INTO tag_vocabularies(uuid,name,revision,tag_count,created_at) "
        "VALUES(?,?,?,?,?) RETURNING id");
    insertVocabulary.bindText(1, identity.vocabularyUuid);
    insertVocabulary.bindText(2, manifest.vocabularyId);
    insertVocabulary.bindText(3, manifest.vocabularyRevision);
    insertVocabulary.bindInteger(4,
                                 checkedInteger(manifest.tagCount, "tag count"));
    insertVocabulary.bindInteger(5, identity.createdAt);
    if (insertVocabulary.step() != SQLITE_ROW) {
      fail(connection_.get(), "failed to create tag vocabulary");
    }
    vocabularyId = sqlite3_column_int64(insertVocabulary.get(), 0);
    if (insertVocabulary.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to finish tag vocabulary creation");
    }
  }

  if (vocabularyReused) {
    Statement findTag(
        connection_.get(),
        "SELECT uuid,external_tag_id,name,normalized_name,category,source_count FROM tags "
        "WHERE vocabulary_id=? AND tag_index=?");
    std::size_t index = 0;
    for (const inference::TagMetadata& tag : package.modelPackage.vocabulary.tags()) {
      findTag.bindInteger(1, vocabularyId);
      findTag.bindInteger(2, checkedInteger(index, "tag index"));
      if (findTag.step() != SQLITE_ROW ||
          columnText(findTag.get(), 0) != identity.tagUuids[index] ||
          sqlite3_column_int64(findTag.get(), 1) != tag.externalTagId ||
          columnText(findTag.get(), 2) != tag.name ||
          columnText(findTag.get(), 3) != normalizedTagName(tag.name) ||
          sqlite3_column_int64(findTag.get(), 4) != tag.category ||
          sqlite3_column_int64(findTag.get(), 5) !=
              checkedInteger(tag.sourceCount, "tag source count") ||
          findTag.step() != SQLITE_DONE) {
        throw std::runtime_error("vocabulary tags conflict with catalog");
      }
      findTag.reset();
      ++index;
    }
  } else {
    Statement insertTag(
        connection_.get(),
        "INSERT INTO tags(uuid,vocabulary_id,tag_index,external_tag_id,name,"
        "normalized_name,category,source_count) VALUES(?,?,?,?,?,?,?,?)");
    std::size_t index = 0;
    for (const inference::TagMetadata& tag : package.modelPackage.vocabulary.tags()) {
      insertTag.bindText(1, identity.tagUuids[index]);
      insertTag.bindInteger(2, vocabularyId);
      insertTag.bindInteger(3, checkedInteger(index, "tag index"));
      insertTag.bindInteger(4, tag.externalTagId);
      insertTag.bindText(5, tag.name);
      insertTag.bindText(6, normalizedTagName(tag.name));
      insertTag.bindInteger(7, tag.category);
      insertTag.bindInteger(8,
                            checkedInteger(tag.sourceCount, "tag source count"));
      if (insertTag.step() != SQLITE_DONE) {
        fail(connection_.get(), "failed to create vocabulary tag");
      }
      insertTag.reset();
      ++index;
    }
  }

  std::int64_t modelId = 0;
  bool modelReused = false;
  Statement findModel(
      connection_.get(),
      "SELECT id,uuid,model_id,revision,artifact_revision,vocabulary_id,"
      "preprocess_version,input_width,input_height,input_layout,precision,"
      "manifest_json FROM models WHERE uuid=? OR "
      "(model_id=? AND revision=? AND artifact_revision=?)");
  findModel.bindText(1, identity.modelUuid);
  findModel.bindText(2, manifest.modelId);
  findModel.bindText(3, manifest.semanticModelRevision);
  findModel.bindText(4, manifest.artifactRevision);
  if (findModel.step() == SQLITE_ROW) {
    modelId = sqlite3_column_int64(findModel.get(), 0);
    const auto storedManifest = columnText(findModel.get(), 11);
    if (columnText(findModel.get(), 1) != identity.modelUuid ||
        columnText(findModel.get(), 2) != manifest.modelId ||
        columnText(findModel.get(), 3) != manifest.semanticModelRevision ||
        columnText(findModel.get(), 4) != manifest.artifactRevision ||
        sqlite3_column_int64(findModel.get(), 5) != vocabularyId ||
        sqlite3_column_int64(findModel.get(), 6) != manifest.preprocessVersion ||
        sqlite3_column_int64(findModel.get(), 7) !=
            checkedInteger(manifest.input.width, "input width") ||
        sqlite3_column_int64(findModel.get(), 8) !=
            checkedInteger(manifest.input.height, "input height") ||
        columnText(findModel.get(), 9) != tensorLayoutName(manifest.input.layout) ||
        columnText(findModel.get(), 10) != identity.artifactPrecision ||
        (storedManifest != manifestJson &&
         !matchesAlternateModelLayout(storedManifest, manifest)) ||
        findModel.step() != SQLITE_DONE) {
      throw std::runtime_error("model identity conflicts with catalog");
    }
    modelReused = true;
  } else {
    Statement insertModel(
        connection_.get(),
        "INSERT INTO models(uuid,model_id,revision,artifact_revision,vocabulary_id,"
        "preprocess_version,input_width,input_height,input_layout,precision,"
        "manifest_json,created_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?) RETURNING id");
    insertModel.bindText(1, identity.modelUuid);
    insertModel.bindText(2, manifest.modelId);
    insertModel.bindText(3, manifest.semanticModelRevision);
    insertModel.bindText(4, manifest.artifactRevision);
    insertModel.bindInteger(5, vocabularyId);
    insertModel.bindInteger(6, manifest.preprocessVersion);
    insertModel.bindInteger(7, checkedInteger(manifest.input.width, "input width"));
    insertModel.bindInteger(8,
                            checkedInteger(manifest.input.height, "input height"));
    insertModel.bindText(9, tensorLayoutName(manifest.input.layout));
    insertModel.bindText(10, identity.artifactPrecision);
    insertModel.bindText(11, manifestJson);
    insertModel.bindInteger(12, identity.createdAt);
    if (insertModel.step() != SQLITE_ROW) {
      fail(connection_.get(), "failed to create model");
    }
    modelId = sqlite3_column_int64(insertModel.get(), 0);
    if (insertModel.step() != SQLITE_DONE) {
      fail(connection_.get(), "failed to finish model creation");
    }
  }

  transaction.commit();
  return {vocabularyId, modelId, manifest.tagCount,
          vocabularyReused && modelReused};
}

std::optional<std::string> CatalogDatabase::findModelUuid(
    const inference::InferenceModelIdentity& identity) const {
  Statement statement(
      connection_.get(),
      "SELECT m.uuid FROM models m JOIN tag_vocabularies v ON v.id=m.vocabulary_id "
      "WHERE m.model_id=? AND m.revision=? AND m.artifact_revision=? "
      "AND v.revision=? AND m.preprocess_version=?");
  statement.bindText(1, identity.modelId);
  statement.bindText(2, identity.semanticModelSha256);
  statement.bindText(3, identity.sourceArtifactSha256);
  statement.bindText(4, identity.vocabularySha256);
  statement.bindInteger(5, identity.preprocessVersion);
  if (statement.step() != SQLITE_ROW) return std::nullopt;
  return std::string(columnText(statement.get(), 0));
}

PersistedInferenceResult CatalogDatabase::persistSuccessfulInference(
    const SuccessfulInferenceResult& result) {
  const auto predictions = validateSuccessfulInference(result);
  Transaction transaction(connection_.get());
  const auto persisted = persistSuccessfulInferenceUncommitted(
      connection_.get(), result, predictions);
  transaction.commit();
  return persisted;
}

void CatalogDatabase::beginCatalogInferenceItems(
    std::string_view executionUuid, std::size_t firstOrdinal,
    std::size_t count, std::int64_t startedAt) {
  core::requireUuidV7(executionUuid, "inference execution UUID");
  if (count == 0 || startedAt < 0 ||
      firstOrdinal > std::numeric_limits<std::size_t>::max() - count) {
    throw std::invalid_argument("catalog inference item range is invalid");
  }
  Transaction transaction(connection_.get());
  Statement context(
      connection_.get(),
      "SELECT ej.id,ej.status,j.status,j.completed,j.total "
      "FROM inference_execution_jobs ej JOIN jobs j ON j.uuid=ej.uuid "
      "AND j.type='inference' WHERE ej.uuid=?");
  context.bindText(1, executionUuid);
  if (context.step() != SQLITE_ROW) {
    throw std::out_of_range("catalog inference execution was not found");
  }
  const std::int64_t executionId = sqlite3_column_int64(context.get(), 0);
  const auto first = checkedInteger(firstOrdinal, "execution item ordinal");
  const auto end = checkedInteger(firstOrdinal + count, "execution item end");
  if ((columnText(context.get(), 1) != "queued" &&
       columnText(context.get(), 1) != "running") ||
      columnText(context.get(), 2) != "running" ||
      sqlite3_column_int64(context.get(), 3) != first ||
      sqlite3_column_int64(context.get(), 4) < end) {
    throw std::runtime_error("catalog inference execution state is inconsistent");
  }
  Statement beginItems(
      connection_.get(),
      "UPDATE inference_execution_items SET status='running' WHERE job_id=? "
      "AND ordinal>=? AND ordinal<? AND status='ready'");
  beginItems.bindInteger(1, executionId);
  beginItems.bindInteger(2, first);
  beginItems.bindInteger(3, end);
  if (beginItems.step() != SQLITE_DONE ||
      sqlite3_changes(connection_.get()) != checkedInteger(count, "item count")) {
    throw std::runtime_error("catalog inference items are not ready");
  }
  Statement beginExecution(
      connection_.get(),
      "UPDATE inference_execution_jobs SET status='running',updated_at=? "
      "WHERE id=? AND status IN ('queued','running')");
  beginExecution.bindInteger(1, startedAt);
  beginExecution.bindInteger(2, executionId);
  if (beginExecution.step() != SQLITE_DONE ||
      sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("failed to begin catalog inference execution");
  }
  transaction.commit();
}

PersistedInferenceResult
CatalogDatabase::persistSuccessfulCatalogInferenceItem(
    const SuccessfulCatalogInferenceItem& item) {
  core::requireUuidV7(item.executionUuid, "inference execution UUID");
  const auto predictions = validateSuccessfulInference(item.inference);
  std::unordered_set<inference::TagIndex> candidateIndices;
  for (const auto& prediction : predictions) {
    candidateIndices.insert(prediction.tagIndex);
  }
  std::unordered_set<inference::TagIndex> displayIndices;
  for (const auto index : item.displayTagIndices) {
    if (!candidateIndices.contains(index) || !displayIndices.insert(index).second) {
      throw std::invalid_argument(
          "inference display tags must be unique candidate predictions");
    }
  }

  Transaction transaction(connection_.get());
  Statement context(
      connection_.get(),
      "SELECT ej.id,m.uuid,ej.status,i.source_key,i.status,j.status,j.completed,"
      "j.total FROM inference_execution_jobs ej "
      "JOIN models m ON m.model_id=ej.model_id "
      "AND m.revision=ej.semantic_revision "
      "AND m.artifact_revision=ej.artifact_revision "
      "AND m.preprocess_version=ej.preprocess_version "
      "JOIN tag_vocabularies v ON v.id=m.vocabulary_id "
      "AND v.revision=ej.vocabulary_revision "
      "JOIN inference_execution_items i ON i.job_id=ej.id AND i.ordinal=? "
      "JOIN jobs j ON j.uuid=ej.uuid AND j.type='inference' "
      "WHERE ej.uuid=?");
  context.bindInteger(1, checkedInteger(item.ordinal, "execution item ordinal"));
  context.bindText(2, item.executionUuid);
  if (context.step() != SQLITE_ROW) {
    throw std::out_of_range("catalog inference execution item was not found");
  }
  const std::int64_t executionId = sqlite3_column_int64(context.get(), 0);
  if (columnText(context.get(), 1) != item.inference.modelUuid ||
      columnText(context.get(), 2) != "running" ||
      columnText(context.get(), 3) != item.inference.imageUuid ||
      columnText(context.get(), 4) != "running" ||
      columnText(context.get(), 5) != "running" ||
      sqlite3_column_int64(context.get(), 6) !=
          checkedInteger(item.ordinal, "execution item ordinal") ||
      sqlite3_column_int64(context.get(), 7) <=
          checkedInteger(item.ordinal, "execution item ordinal")) {
    throw std::runtime_error("catalog inference execution item state is inconsistent");
  }

  const auto persisted = persistSuccessfulInferenceUncommitted(
      connection_.get(), item.inference, predictions);
  Json::Value resultJson(Json::objectValue);
  resultJson["schemaVersion"] = 1;
  resultJson["runUuid"] = item.inference.runUuid;
  Json::Value display(Json::arrayValue);
  for (const auto index : item.displayTagIndices) {
    display.append(Json::UInt64(index));
  }
  resultJson["displayTagIndices"] = std::move(display);
  Json::StreamWriterBuilder writer;
  writer["indentation"] = "";
  writer["commentStyle"] = "None";

  Statement updateItem(
      connection_.get(),
      "UPDATE inference_execution_items SET status='succeeded',backend=?,"
      "completed_at=?,result_json=?,error_code=NULL,retryable=NULL "
      "WHERE job_id=? AND ordinal=? AND status='running'");
  updateItem.bindText(1, catalogBackendName(item.inference.backend));
  updateItem.bindInteger(2, item.inference.completedAt);
  updateItem.bindText(3, Json::writeString(writer, resultJson));
  updateItem.bindInteger(4, executionId);
  updateItem.bindInteger(5, checkedInteger(item.ordinal, "execution item ordinal"));
  if (updateItem.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("failed to complete catalog inference execution item");
  }

  Statement updateProgress(
      connection_.get(),
      "UPDATE jobs SET completed=?,updated_at=? WHERE uuid=? AND type='inference' "
      "AND status='running' AND completed=?");
  updateProgress.bindInteger(1,
      checkedInteger(item.ordinal + 1, "inference job progress"));
  updateProgress.bindInteger(2, item.inference.completedAt);
  updateProgress.bindText(3, item.executionUuid);
  updateProgress.bindInteger(4,
      checkedInteger(item.ordinal, "inference job progress"));
  if (updateProgress.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("failed to advance catalog inference progress");
  }

  Statement updateExecution(
      connection_.get(),
      "UPDATE inference_execution_jobs SET updated_at=? WHERE id=? "
      "AND status='running'");
  updateExecution.bindInteger(1, item.inference.completedAt);
  updateExecution.bindInteger(2, executionId);
  if (updateExecution.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("failed to update catalog inference execution");
  }
  transaction.commit();
  return persisted;
}

void CatalogDatabase::persistFailedCatalogInferenceItem(
    const FailedCatalogInferenceItem& item) {
  core::requireUuidV7(item.executionUuid, "inference execution UUID");
  if ((item.errorCode != "image_decode_failed" &&
       item.errorCode != "inference_failed") ||
      item.completedAt < 0) {
    throw std::invalid_argument("catalog inference item failure is invalid");
  }

  Transaction transaction(connection_.get());
  Statement context(
      connection_.get(),
      "SELECT ej.id,ej.status,i.status,j.status,j.completed,j.total "
      "FROM inference_execution_jobs ej "
      "JOIN inference_execution_items i ON i.job_id=ej.id AND i.ordinal=? "
      "JOIN jobs j ON j.uuid=ej.uuid AND j.type='inference' "
      "WHERE ej.uuid=?");
  context.bindInteger(1, checkedInteger(item.ordinal, "execution item ordinal"));
  context.bindText(2, item.executionUuid);
  if (context.step() != SQLITE_ROW) {
    throw std::out_of_range("catalog inference execution item was not found");
  }
  const std::int64_t executionId = sqlite3_column_int64(context.get(), 0);
  if (columnText(context.get(), 1) != "running" ||
      columnText(context.get(), 2) != "running" ||
      columnText(context.get(), 3) != "running" ||
      sqlite3_column_int64(context.get(), 4) !=
          checkedInteger(item.ordinal, "inference job progress") ||
      sqlite3_column_int64(context.get(), 5) <=
          checkedInteger(item.ordinal, "inference job progress")) {
    throw std::runtime_error("catalog inference execution item state is inconsistent");
  }

  Statement updateItem(
      connection_.get(),
      "UPDATE inference_execution_items SET status='failed',backend=NULL,"
      "completed_at=?,result_json=NULL,error_code=?,retryable=? "
      "WHERE job_id=? AND ordinal=? AND status='running'");
  updateItem.bindInteger(1, item.completedAt);
  updateItem.bindText(2, item.errorCode);
  updateItem.bindInteger(3, item.retryable ? 1 : 0);
  updateItem.bindInteger(4, executionId);
  updateItem.bindInteger(5, checkedInteger(item.ordinal, "execution item ordinal"));
  if (updateItem.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("failed to complete catalog inference execution item");
  }

  Statement updateProgress(
      connection_.get(),
      "UPDATE jobs SET completed=?,updated_at=? WHERE uuid=? AND type='inference' "
      "AND status='running' AND completed=?");
  updateProgress.bindInteger(1,
      checkedInteger(item.ordinal + 1, "inference job progress"));
  updateProgress.bindInteger(2, item.completedAt);
  updateProgress.bindText(3, item.executionUuid);
  updateProgress.bindInteger(4,
      checkedInteger(item.ordinal, "inference job progress"));
  if (updateProgress.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("failed to advance catalog inference progress");
  }

  Statement updateExecution(
      connection_.get(),
      "UPDATE inference_execution_jobs SET updated_at=? WHERE id=? "
      "AND status='running'");
  updateExecution.bindInteger(1, item.completedAt);
  updateExecution.bindInteger(2, executionId);
  if (updateExecution.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("failed to update catalog inference execution");
  }
  transaction.commit();
}

void CatalogDatabase::finishCatalogInferenceExecution(
    std::string_view executionUuid, std::int64_t completedAt) {
  core::requireUuidV7(executionUuid, "inference execution UUID");
  if (completedAt < 0) {
    throw std::invalid_argument("inference completion time must not be negative");
  }
  Transaction transaction(connection_.get());
  Statement finishJob(
      connection_.get(),
      "UPDATE jobs SET status='succeeded',completed=total,updated_at=?,"
      "completed_at=?,error_code=NULL,error_message=NULL WHERE uuid=? "
      "AND type='inference' AND status='running' AND completed=total");
  finishJob.bindInteger(1, completedAt);
  finishJob.bindInteger(2, completedAt);
  finishJob.bindText(3, executionUuid);
  if (finishJob.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("catalog inference worker job is not complete");
  }
  Statement finishExecution(
      connection_.get(),
      "UPDATE inference_execution_jobs SET status='succeeded',updated_at=?,"
      "completed_at=? WHERE uuid=? "
      "AND status='running' AND NOT EXISTS (SELECT 1 FROM "
      "inference_execution_items i WHERE i.job_id=inference_execution_jobs.id "
      "AND i.status NOT IN ('succeeded','failed','cancelled'))");
  finishExecution.bindInteger(1, completedAt);
  finishExecution.bindInteger(2, completedAt);
  finishExecution.bindText(3, executionUuid);
  if (finishExecution.step() != SQLITE_DONE ||
      sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("catalog inference execution items are not complete");
  }
  transaction.commit();
}

void CatalogDatabase::failCatalogInferenceExecution(
    std::string_view executionUuid, std::string errorCode, bool retryable,
    std::int64_t completedAt) {
  core::requireUuidV7(executionUuid, "inference execution UUID");
  if (errorCode.empty() || completedAt < 0) {
    throw std::invalid_argument("catalog inference failure is invalid");
  }
  Transaction transaction(connection_.get());
  Statement failJob(
      connection_.get(),
      "UPDATE jobs SET status='failed',error_code=?,error_message=?,updated_at=?,"
      "completed_at=? WHERE uuid=? AND type='inference' AND status='running'");
  failJob.bindText(1, errorCode);
  failJob.bindText(2, "Local inference could not be completed.");
  failJob.bindInteger(3, completedAt);
  failJob.bindInteger(4, completedAt);
  failJob.bindText(5, executionUuid);
  if (failJob.step() != SQLITE_DONE || sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("catalog inference worker job is not running");
  }
  Statement resetItems(
      connection_.get(),
      "UPDATE inference_execution_items SET status='ready',backend=NULL,"
      "completed_at=NULL,result_json=NULL,error_code=NULL,retryable=NULL "
      "WHERE job_id=(SELECT id FROM inference_execution_jobs WHERE uuid=?) "
      "AND status='running'");
  resetItems.bindText(1, executionUuid);
  if (resetItems.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to reset interrupted inference items");
  }
  Statement failExecution(
      connection_.get(),
      "UPDATE inference_execution_jobs SET status='failed',updated_at=?,"
      "completed_at=?,error_code=?,retryable=? WHERE uuid=? "
      "AND status IN ('queued','running')");
  failExecution.bindInteger(1, completedAt);
  failExecution.bindInteger(2, completedAt);
  failExecution.bindText(3, errorCode);
  failExecution.bindInteger(4, retryable ? 1 : 0);
  failExecution.bindText(5, executionUuid);
  if (failExecution.step() != SQLITE_DONE ||
      sqlite3_changes(connection_.get()) != 1) {
    throw std::runtime_error("catalog inference execution is not active");
  }
  transaction.commit();
}

ManualTagBatchResult CatalogDatabase::applyManualTagBatch(
    const ManualTagBatch& batch) {
  switch (batch.decision) {
    case ManualTagDecision::accepted:
    case ManualTagDecision::rejected:
    case ManualTagDecision::remove:
      break;
    default:
      throw std::invalid_argument("manual tag decision is invalid");
  }
  if (batch.imageUuids.empty()) {
    throw std::invalid_argument("manual tag batch requires at least one image");
  }
  if (batch.tagUuids.empty()) {
    throw std::invalid_argument("manual tag batch requires at least one tag");
  }
  if (batch.imageUuids.size() >
      std::numeric_limits<std::size_t>::max() / batch.tagUuids.size()) {
    throw std::invalid_argument("manual tag batch pair count overflows");
  }

  std::unordered_set<std::string> uniqueImages;
  uniqueImages.reserve(batch.imageUuids.size());
  for (const std::string& uuid : batch.imageUuids) {
    requireUuid(uuid, "manual tag image UUID");
    if (!uniqueImages.insert(uuid).second) {
      throw std::invalid_argument("manual tag image UUIDs must be unique");
    }
  }
  std::unordered_set<std::string> uniqueTags;
  uniqueTags.reserve(batch.tagUuids.size());
  for (const std::string& uuid : batch.tagUuids) {
    requireUuid(uuid, "manual tag UUID");
    if (!uniqueTags.insert(uuid).second) {
      throw std::invalid_argument("manual tag UUIDs must be unique");
    }
  }

  Transaction transaction(connection_.get());
  std::vector<std::int64_t> imageIds;
  imageIds.reserve(batch.imageUuids.size());
  for (const std::string& uuid : batch.imageUuids) {
    imageIds.push_back(requireId(connection_.get(), "images", uuid));
  }
  std::vector<std::int64_t> tagIds;
  tagIds.reserve(batch.tagUuids.size());
  for (const std::string& uuid : batch.tagUuids) {
    tagIds.push_back(requireId(connection_.get(), "tags", uuid));
  }

  if (batch.decision == ManualTagDecision::remove) {
    Statement remove(
        connection_.get(),
        "DELETE FROM manual_tag_decisions WHERE image_id=? AND tag_id=?");
    for (const std::int64_t imageId : imageIds) {
      for (const std::int64_t tagId : tagIds) {
        remove.bindInteger(1, imageId);
        remove.bindInteger(2, tagId);
        if (remove.step() != SQLITE_DONE) {
          fail(connection_.get(), "failed to remove manual tag decision");
        }
        remove.reset();
      }
    }
  } else {
    const std::string_view state =
        batch.decision == ManualTagDecision::accepted ? "accepted" : "rejected";
    Statement upsert(
        connection_.get(),
        "INSERT INTO manual_tag_decisions(image_id,tag_id,state,updated_at) "
        "VALUES(?,?,?,?) ON CONFLICT(image_id,tag_id) DO UPDATE SET "
        "state=excluded.state,updated_at=excluded.updated_at");
    for (const std::int64_t imageId : imageIds) {
      for (const std::int64_t tagId : tagIds) {
        upsert.bindInteger(1, imageId);
        upsert.bindInteger(2, tagId);
        upsert.bindText(3, state);
        upsert.bindInteger(4, batch.updatedAt);
        if (upsert.step() != SQLITE_DONE) {
          fail(connection_.get(), "failed to apply manual tag decision");
        }
        upsert.reset();
      }
    }
  }

  Statement updateImage(connection_.get(),
                        "UPDATE images SET updated_at=? WHERE id=?");
  for (const std::int64_t imageId : imageIds) {
    updateImage.bindInteger(1, batch.updatedAt);
    updateImage.bindInteger(2, imageId);
    if (updateImage.step() != SQLITE_DONE ||
        sqlite3_changes(connection_.get()) != 1) {
      fail(connection_.get(), "failed to update manually tagged image");
    }
    updateImage.reset();
    rebuildEffectiveImageTags(connection_.get(), imageId, batch.updatedAt);
  }

  transaction.commit();
  return {imageIds.size(), tagIds.size(), imageIds.size() * tagIds.size()};
}

}  // namespace tagger::catalog
