#include "catalog_database_internal.hpp"

#include "tagger/core/uuid.hpp"

#include <sqlite3.h>

#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tagger::catalog {
using namespace detail;

namespace {

std::string_view jobStatusName(JobStatus status) {
  switch (status) {
    case JobStatus::queued:
      return "queued";
    case JobStatus::running:
      return "running";
    case JobStatus::paused:
      return "paused";
    case JobStatus::succeeded:
      return "succeeded";
    case JobStatus::failed:
      return "failed";
    case JobStatus::cancelled:
      return "cancelled";
  }
  throw std::invalid_argument("job status is invalid");
}

JobStatus parseJobStatus(std::string_view value) {
  if (value == "queued") return JobStatus::queued;
  if (value == "running") return JobStatus::running;
  if (value == "paused") return JobStatus::paused;
  if (value == "succeeded") return JobStatus::succeeded;
  if (value == "failed") return JobStatus::failed;
  if (value == "cancelled") return JobStatus::cancelled;
  throw std::runtime_error("catalog contains an invalid job status");
}

void requireJobTransition(sqlite3* database, std::string_view uuid,
                          std::string_view action) {
  if (sqlite3_changes(database) != 1) {
    throw std::runtime_error("job cannot " + std::string(action) +
                             " from its current state: " + std::string(uuid));
  }
}

}  // namespace

namespace detail {

std::optional<std::string> optionalText(sqlite3_stmt* statement, int index) {
  if (sqlite3_column_type(statement, index) == SQLITE_NULL) return std::nullopt;
  return std::string(columnText(statement, index));
}

std::optional<std::int64_t> optionalInteger(sqlite3_stmt* statement,
                                            int index) {
  if (sqlite3_column_type(statement, index) == SQLITE_NULL) return std::nullopt;
  return sqlite3_column_int64(statement, index);
}

Job readJob(sqlite3_stmt* statement) {
  Job result;
  result.id = sqlite3_column_int64(statement, 0);
  result.uuid = std::string(columnText(statement, 1));
  result.type = std::string(columnText(statement, 2));
  result.status = parseJobStatus(columnText(statement, 3));
  result.priority = sqlite3_column_int(statement, 4);
  result.completed = static_cast<std::uint64_t>(sqlite3_column_int64(statement, 5));
  result.total = static_cast<std::uint64_t>(sqlite3_column_int64(statement, 6));
  result.payloadVersion = sqlite3_column_int(statement, 7);
  result.payloadJson = std::string(columnText(statement, 8));
  result.errorCode = optionalText(statement, 9);
  result.errorMessage = optionalText(statement, 10);
  result.createdAt = sqlite3_column_int64(statement, 11);
  result.startedAt = optionalInteger(statement, 12);
  result.updatedAt = sqlite3_column_int64(statement, 13);
  result.completedAt = optionalInteger(statement, 14);
  return result;
}

}  // namespace detail

Job CatalogDatabase::createJob(const NewJob& job) {
  core::requireUuidV7(job.uuid, "job UUID");
  if (job.type.empty()) throw std::invalid_argument("job type must not be empty");
  if (job.payloadVersion <= 0) {
    throw std::invalid_argument("job payload version must be positive");
  }
  if (job.payloadJson.empty()) {
    throw std::invalid_argument("job payload JSON must not be empty");
  }
  Statement statement(
      connection_.get(),
      "INSERT INTO jobs(uuid,type,status,priority,total,payload_version,"
      "payload_json,created_at,updated_at) VALUES(?,?,'queued',?,?,?,?,?,?) "
      "RETURNING id,uuid,type,status,priority,completed,total,payload_version,"
      "payload_json,error_code,error_message,created_at,started_at,updated_at,"
      "completed_at");
  statement.bindText(1, job.uuid);
  statement.bindText(2, job.type);
  statement.bindInteger(3, job.priority);
  statement.bindInteger(4, checkedInteger(job.total, "job total"));
  statement.bindInteger(5, job.payloadVersion);
  statement.bindText(6, job.payloadJson);
  statement.bindInteger(7, job.createdAt);
  statement.bindInteger(8, job.createdAt);
  if (statement.step() != SQLITE_ROW) fail(connection_.get(), "failed to create job");
  Job result = readJob(statement.get());
  if (statement.step() != SQLITE_DONE) fail(connection_.get(), "failed to finish job creation");
  return result;
}

std::optional<Job> CatalogDatabase::findJob(std::string_view uuid) const {
  requireUuid(uuid, "job UUID");
  const std::string sql = std::string("SELECT ") + kJobColumns +
                          " FROM jobs WHERE uuid=?";
  Statement statement(connection_.get(), sql.c_str());
  statement.bindText(1, uuid);
  if (statement.step() != SQLITE_ROW) return std::nullopt;
  return readJob(statement.get());
}

std::vector<Job> CatalogDatabase::listJobs(std::optional<JobStatus> status,
                                           std::size_t limit) const {
  if (limit == 0 || limit > 1000) {
    throw std::invalid_argument("job list limit must be within [1, 1000]");
  }
  std::string sql = std::string("SELECT ") + kJobColumns + " FROM jobs";
  if (status) sql += " WHERE status=?";
  sql += " ORDER BY created_at DESC,id DESC LIMIT ?";
  Statement statement(connection_.get(), sql.c_str());
  int index = 1;
  if (status) statement.bindText(index++, jobStatusName(*status));
  statement.bindInteger(index, checkedInteger(limit, "job list limit"));
  std::vector<Job> result;
  while (statement.step() == SQLITE_ROW) result.push_back(readJob(statement.get()));
  return result;
}

std::optional<Job> CatalogDatabase::claimNextJob(std::int64_t startedAt) {
  return claimNextJobOfType({}, startedAt);
}

std::optional<Job> CatalogDatabase::claimNextJobOfType(
    std::string_view type, std::int64_t startedAt) {
  Transaction transaction(connection_.get());
  const char* candidateSql = type.empty()
      ? "SELECT id FROM jobs WHERE status='queued' "
        "ORDER BY priority DESC,created_at,id LIMIT 1"
      : "SELECT id FROM jobs WHERE status='queued' AND type=? "
        "ORDER BY priority DESC,created_at,id LIMIT 1";
  Statement candidate(connection_.get(), candidateSql);
  if (!type.empty()) candidate.bindText(1, type);
  if (candidate.step() != SQLITE_ROW) {
    transaction.commit();
    return std::nullopt;
  }
  const std::int64_t jobId = sqlite3_column_int64(candidate.get(), 0);
  if (candidate.step() != SQLITE_DONE) fail(connection_.get(), "failed to finish job selection");
  Statement claim(
      connection_.get(),
      "UPDATE jobs SET status='running',started_at=?,updated_at=?,"
      "completed_at=NULL,error_code=NULL,error_message=NULL "
      "WHERE id=? AND status='queued'");
  claim.bindInteger(1, startedAt);
  claim.bindInteger(2, startedAt);
  claim.bindInteger(3, jobId);
  if (claim.step() != SQLITE_DONE) fail(connection_.get(), "failed to claim job");
  requireJobTransition(connection_.get(), std::to_string(jobId), "be claimed");
  const std::string sql = std::string("SELECT ") + kJobColumns +
                          " FROM jobs WHERE id=?";
  Statement selected(connection_.get(), sql.c_str());
  selected.bindInteger(1, jobId);
  if (selected.step() != SQLITE_ROW) fail(connection_.get(), "claimed job disappeared");
  Job result = readJob(selected.get());
  if (selected.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to finish claimed job selection");
  }
  transaction.commit();
  return result;
}

void CatalogDatabase::updateJobProgress(std::string_view uuid,
                                        std::uint64_t completed,
                                        std::uint64_t total,
                                        std::int64_t updatedAt) {
  requireUuid(uuid, "job UUID");
  if (completed > total) {
    throw std::invalid_argument("job completed progress exceeds total");
  }
  Statement statement(
      connection_.get(),
      "UPDATE jobs SET completed=?,total=?,updated_at=? "
      "WHERE uuid=? AND status='running'");
  statement.bindInteger(1, checkedInteger(completed, "job completed"));
  statement.bindInteger(2, checkedInteger(total, "job total"));
  statement.bindInteger(3, updatedAt);
  statement.bindText(4, uuid);
  if (statement.step() != SQLITE_DONE) fail(connection_.get(), "failed to update job progress");
  requireJobTransition(connection_.get(), uuid, "update progress");
}

void CatalogDatabase::updateJobPayload(std::string_view uuid, int payloadVersion,
                                       std::string payloadJson,
                                       std::int64_t updatedAt) {
  requireUuid(uuid, "job UUID");
  if (payloadVersion <= 0 || payloadJson.empty()) {
    throw std::invalid_argument("job payload update is invalid");
  }
  Statement statement(
      connection_.get(),
      "UPDATE jobs SET payload_version=?,payload_json=?,updated_at=? "
      "WHERE uuid=? AND status='running'");
  statement.bindInteger(1, payloadVersion);
  statement.bindText(2, payloadJson);
  statement.bindInteger(3, updatedAt);
  statement.bindText(4, uuid);
  if (statement.step() != SQLITE_DONE) fail(connection_.get(), "failed to update job payload");
  requireJobTransition(connection_.get(), uuid, "update payload");
}

void CatalogDatabase::pauseJob(std::string_view uuid, std::int64_t updatedAt) {
  requireUuid(uuid, "job UUID");
  Statement statement(connection_.get(),
                      "UPDATE jobs SET status='paused',updated_at=? "
                      "WHERE uuid=? AND status IN ('queued','running')");
  statement.bindInteger(1, updatedAt);
  statement.bindText(2, uuid);
  if (statement.step() != SQLITE_DONE) fail(connection_.get(), "failed to pause job");
  requireJobTransition(connection_.get(), uuid, "pause");
}

void CatalogDatabase::resumeJob(std::string_view uuid, std::int64_t updatedAt) {
  requireUuid(uuid, "job UUID");
  Statement statement(connection_.get(),
                      "UPDATE jobs SET status='queued',started_at=NULL,updated_at=? "
                      "WHERE uuid=? AND status='paused'");
  statement.bindInteger(1, updatedAt);
  statement.bindText(2, uuid);
  if (statement.step() != SQLITE_DONE) fail(connection_.get(), "failed to resume job");
  requireJobTransition(connection_.get(), uuid, "resume");
}

void CatalogDatabase::cancelJob(std::string_view uuid,
                                std::int64_t completedAt) {
  requireUuid(uuid, "job UUID");
  Statement statement(
      connection_.get(),
      "UPDATE jobs SET status='cancelled',updated_at=?,completed_at=? "
      "WHERE uuid=? AND status IN ('queued','running','paused')");
  statement.bindInteger(1, completedAt);
  statement.bindInteger(2, completedAt);
  statement.bindText(3, uuid);
  if (statement.step() != SQLITE_DONE) fail(connection_.get(), "failed to cancel job");
  requireJobTransition(connection_.get(), uuid, "cancel");
}

void CatalogDatabase::succeedJob(std::string_view uuid,
                                 std::int64_t completedAt) {
  requireUuid(uuid, "job UUID");
  Statement statement(
      connection_.get(),
      "UPDATE jobs SET status='succeeded',completed=total,updated_at=?,"
      "completed_at=?,error_code=NULL,error_message=NULL "
      "WHERE uuid=? AND status='running'");
  statement.bindInteger(1, completedAt);
  statement.bindInteger(2, completedAt);
  statement.bindText(3, uuid);
  if (statement.step() != SQLITE_DONE) fail(connection_.get(), "failed to succeed job");
  requireJobTransition(connection_.get(), uuid, "succeed");
}

void CatalogDatabase::failJob(std::string_view uuid, std::string errorCode,
                              std::string errorMessage,
                              std::int64_t completedAt) {
  requireUuid(uuid, "job UUID");
  if (errorCode.empty() || errorMessage.empty()) {
    throw std::invalid_argument("failed job requires error code and message");
  }
  Statement statement(
      connection_.get(),
      "UPDATE jobs SET status='failed',error_code=?,error_message=?,"
      "updated_at=?,completed_at=? WHERE uuid=? AND status='running'");
  statement.bindText(1, errorCode);
  statement.bindText(2, errorMessage);
  statement.bindInteger(3, completedAt);
  statement.bindInteger(4, completedAt);
  statement.bindText(5, uuid);
  if (statement.step() != SQLITE_DONE) fail(connection_.get(), "failed to fail job");
  requireJobTransition(connection_.get(), uuid, "fail");
}

void CatalogDatabase::retryJob(std::string_view uuid, std::int64_t updatedAt) {
  requireUuid(uuid, "job UUID");
  Statement statement(
      connection_.get(),
      "UPDATE jobs SET status='queued',completed=0,started_at=NULL,updated_at=?,"
      "completed_at=NULL,error_code=NULL,error_message=NULL "
      "WHERE uuid=? AND status IN ('failed','cancelled')");
  statement.bindInteger(1, updatedAt);
  statement.bindText(2, uuid);
  if (statement.step() != SQLITE_DONE) fail(connection_.get(), "failed to retry job");
  requireJobTransition(connection_.get(), uuid, "retry");
}

void CatalogDatabase::retryJobFromProgress(std::string_view uuid,
                                           std::int64_t updatedAt) {
  requireUuid(uuid, "job UUID");
  Statement statement(
      connection_.get(),
      "UPDATE jobs SET status='queued',started_at=NULL,updated_at=?,"
      "completed_at=NULL,error_code=NULL,error_message=NULL "
      "WHERE uuid=? AND status IN ('failed','cancelled')");
  statement.bindInteger(1, updatedAt);
  statement.bindText(2, uuid);
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to retry job from progress");
  }
  requireJobTransition(connection_.get(), uuid, "retry from progress");
}

std::size_t CatalogDatabase::recoverRunningJobs(std::int64_t updatedAt) {
  Transaction transaction(connection_.get());
  Statement resetItems(
      connection_.get(),
      "UPDATE inference_execution_items SET status='ready',backend=NULL,"
      "completed_at=NULL,result_json=NULL,error_code=NULL,retryable=NULL "
      "WHERE status='running' AND job_id IN (SELECT ej.id FROM "
      "inference_execution_jobs ej JOIN jobs j ON j.uuid=ej.uuid "
      "WHERE ej.status='running' "
      "AND j.status='running')");
  if (resetItems.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to recover inference execution items");
  }
  Statement resetExecutions(
      connection_.get(),
      "UPDATE inference_execution_jobs SET status='queued',updated_at=?,"
      "completed_at=NULL,error_code=NULL,retryable=NULL WHERE status='running' "
      "AND uuid IN (SELECT uuid FROM jobs WHERE status='running')");
  resetExecutions.bindInteger(1, updatedAt);
  if (resetExecutions.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to recover inference executions");
  }
  Statement statement(
      connection_.get(),
      "UPDATE jobs SET status='queued',started_at=NULL,updated_at=?,"
      "error_code=NULL,error_message=NULL,completed_at=NULL "
      "WHERE status='running'");
  statement.bindInteger(1, updatedAt);
  if (statement.step() != SQLITE_DONE) {
    fail(connection_.get(), "failed to recover running jobs");
  }
  const auto recovered = static_cast<std::size_t>(sqlite3_changes(connection_.get()));
  transaction.commit();
  return recovered;
}

}  // namespace tagger::catalog
