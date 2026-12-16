#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/uuid.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tagger::catalog;
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

template <typename Function>
void requireThrows(Function&& function, std::string_view expected) {
  try {
    function();
  } catch (const std::exception& error) {
    if (std::string_view(error.what()).find(expected) == std::string_view::npos) {
      throw std::runtime_error("expected exception containing '" +
                               std::string(expected) + "', got: " + error.what());
    }
    return;
  }
  throw std::runtime_error("expected exception was not thrown");
}

std::string testUuid(std::uint64_t timestamp, std::uint8_t discriminator) {
  std::array<std::uint8_t, 10> random{};
  random.back() = discriminator;
  return tagger::core::uuidV7FromParts(timestamp, random);
}

NewJob newJob(std::string uuid, std::string type, int priority,
              std::uint64_t total, std::int64_t createdAt,
              std::string payload = R"({"path":"/tmp/input"})") {
  NewJob result;
  result.uuid = std::move(uuid);
  result.type = std::move(type);
  result.priority = priority;
  result.total = total;
  result.payloadVersion = 1;
  result.payloadJson = std::move(payload);
  result.createdAt = createdAt;
  return result;
}

void requireStatus(const CatalogDatabase& database, std::string_view uuid,
                   JobStatus expected, std::string_view message) {
  const auto job = database.findJob(uuid);
  require(job.has_value(), "expected job was not found");
  require(job->status == expected, message);
}

}  // namespace

int main() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-catalog-jobs-" + std::to_string(nonce));
  const fs::path path = fs::absolute(root / "catalog.sqlite3");
  try {
    fs::create_directories(root);
    {
    auto database = CatalogDatabase::open(path);

    const std::string lowUuid = testUuid(1000, 1);
    const std::string highFirstUuid = testUuid(1001, 2);
    const std::string highSecondUuid = testUuid(1001, 3);
    const Job low = database.createJob(newJob(lowUuid, "scan", 1, 10, 100));
    require(low.status == JobStatus::queued && low.completed == 0 && low.total == 10,
            "created job fields are incorrect");
    require(low.updatedAt == low.createdAt && !low.startedAt && !low.completedAt,
            "created job timestamps are incorrect");
    static_cast<void>(
        database.createJob(newJob(highFirstUuid, "infer", 5, 20, 101)));
    static_cast<void>(
        database.createJob(newJob(highSecondUuid, "infer", 5, 30, 101)));

    const std::string invalidJsonUuid = testUuid(1002, 4);
    requireThrows(
        [&] {
          static_cast<void>(database.createJob(
              newJob(invalidJsonUuid, "scan", 0, 1, 102, "{")));
        },
        "failed to execute SQLite statement");
    require(!database.findJob(invalidJsonUuid).has_value(),
            "invalid JSON job left a database row");
    requireThrows(
        [&] {
          static_cast<void>(database.createJob(
              newJob("018f0000-0000-6000-8000-000000000001", "scan", 0, 1,
                     102)));
        },
        "UUIDv7");
    requireThrows(
        [&] {
          static_cast<void>(
              database.createJob(newJob(lowUuid, "scan", 0, 1, 102)));
        },
        "failed to execute SQLite statement");

    const auto typedClaim = database.claimNextJobOfType("scan", 199);
    require(typedClaim && typedClaim->uuid == lowUuid,
            "typed claim selected the wrong job type");
    database.pauseJob(lowUuid, 199);
    database.resumeJob(lowUuid, 199);

    auto firstClaim = database.claimNextJob(200);
    require(firstClaim && firstClaim->uuid == highFirstUuid,
            "claim did not honor priority and FIFO ordering");
    require(firstClaim->status == JobStatus::running &&
                firstClaim->startedAt == 200 && firstClaim->updatedAt == 200,
            "claim did not set running timestamps");
    database.updateJobPayload(highFirstUuid, 2, R"({"selectedBackend":"onnxCpu"})", 205);
    const auto payloadUpdated = database.findJob(highFirstUuid);
    require(payloadUpdated && payloadUpdated->payloadVersion == 2 &&
                payloadUpdated->payloadJson == R"({"selectedBackend":"onnxCpu"})" &&
                payloadUpdated->updatedAt == 205,
            "running job payload metadata was not updated");

    auto competingConnection = CatalogDatabase::open(path);
    auto secondClaim = competingConnection.claimNextJob(201);
    require(secondClaim && secondClaim->uuid == highSecondUuid,
            "competing connection duplicated or misordered a claim");
    require(secondClaim->uuid != firstClaim->uuid, "job was claimed twice");

    database.updateJobProgress(highFirstUuid, 7, 20, 210);
    auto progressed = database.findJob(highFirstUuid);
    require(progressed && progressed->completed == 7 && progressed->total == 20 &&
                progressed->updatedAt == 210,
            "job progress was not persisted");
    requireThrows([&] { database.updateJobProgress(highFirstUuid, 21, 20, 211); },
                  "exceeds total");
    progressed = database.findJob(highFirstUuid);
    require(progressed && progressed->completed == 7,
            "invalid progress changed the job");

    database.pauseJob(highFirstUuid, 220);
    requireThrows(
        [&] { database.updateJobPayload(highFirstUuid, 3, "{}", 220); },
        "cannot update payload");
    requireStatus(database, highFirstUuid, JobStatus::paused, "running job did not pause");
    requireThrows([&] { database.succeedJob(highFirstUuid, 221); }, "cannot succeed");
    requireStatus(database, highFirstUuid, JobStatus::paused,
                  "illegal success changed paused job");
    database.resumeJob(highFirstUuid, 222);
    auto resumed = database.findJob(highFirstUuid);
    require(resumed && resumed->status == JobStatus::queued && !resumed->startedAt &&
                resumed->completed == 7,
            "resume did not retain progress and clear runtime start");

    auto resumedClaim = database.claimNextJob(230);
    require(resumedClaim && resumedClaim->uuid == highFirstUuid,
            "resumed job was not claimable");
    database.failJob(highFirstUuid, "decode_failed", "unsupported image", 240);
    auto failed = database.findJob(highFirstUuid);
    require(failed && failed->status == JobStatus::failed &&
                failed->errorCode == "decode_failed" &&
                failed->errorMessage == "unsupported image" &&
                failed->completedAt == 240,
            "failed job details are incorrect");
    requireThrows([&] { database.failJob(highFirstUuid, "again", "again", 241); },
                  "cannot fail");
    database.retryJobFromProgress(highFirstUuid, 245);
    auto progressRetried = database.findJob(highFirstUuid);
    require(progressRetried && progressRetried->status == JobStatus::queued &&
                progressRetried->completed == 7 && !progressRetried->startedAt &&
                !progressRetried->completedAt && !progressRetried->errorCode &&
                !progressRetried->errorMessage,
            "progress-preserving retry lost progress or runtime cleanup");
    auto progressRetryClaim = database.claimNextJob(246);
    require(progressRetryClaim && progressRetryClaim->uuid == highFirstUuid,
            "progress-preserving retry was not claimable");
    database.failJob(highFirstUuid, "decode_failed", "unsupported image", 247);
    database.retryJob(highFirstUuid, 250);
    auto retried = database.findJob(highFirstUuid);
    require(retried && retried->status == JobStatus::queued && retried->completed == 0 &&
                !retried->startedAt && !retried->completedAt &&
                !retried->errorCode && !retried->errorMessage,
            "retry did not clear runtime state");

    database.pauseJob(lowUuid, 260);
    database.cancelJob(lowUuid, 261);
    requireStatus(database, lowUuid, JobStatus::cancelled,
                  "paused job did not cancel");
    requireThrows([&] { database.cancelJob(lowUuid, 262); }, "cannot cancel");
    database.retryJob(lowUuid, 263);
    requireStatus(database, lowUuid, JobStatus::queued,
                  "cancelled job did not retry");

    auto retryClaim = database.claimNextJob(270);
    require(retryClaim && retryClaim->uuid == highFirstUuid,
            "retried high-priority job was not selected");
    database.succeedJob(highFirstUuid, 280);
    auto succeeded = database.findJob(highFirstUuid);
    require(succeeded && succeeded->status == JobStatus::succeeded &&
                succeeded->completed == succeeded->total &&
                succeeded->completedAt == 280,
            "success did not finalize progress and timestamps");
    requireThrows([&] { database.retryJob(highFirstUuid, 281); }, "cannot retry");
    requireThrows(
        [&] { database.retryJobFromProgress(highFirstUuid, 282); },
        "cannot retry from progress");

    auto lowClaim = database.claimNextJob(290);
    require(lowClaim && lowClaim->uuid == lowUuid,
            "remaining queued job was not selected");
    require(!database.claimNextJob(291).has_value(),
            "empty queue returned a job");

    const auto runningList = database.listJobs(JobStatus::running, 10);
    require(runningList.size() == 2 && runningList[0].uuid == highSecondUuid &&
                runningList[1].uuid == lowUuid,
            "status-filtered job list order is incorrect");
    require(database.listJobs(std::nullopt, 2).size() == 2,
            "job list limit was not applied");
    requireThrows(
        [&] { static_cast<void>(database.listJobs(std::nullopt, 0)); },
        "within [1, 1000]");

    database.pauseJob(highSecondUuid, 300);
    database = CatalogDatabase::open(path);
    require(database.recoverRunningJobs(310) == 1,
            "restart recovery did not requeue exactly one running job");
    auto recovered = database.findJob(lowUuid);
    require(recovered && recovered->status == JobStatus::queued &&
                !recovered->startedAt && recovered->updatedAt == 310,
            "recovered running job state is incorrect");
    requireStatus(database, highSecondUuid, JobStatus::paused,
                  "recovery changed a paused job");
    requireStatus(database, highFirstUuid, JobStatus::succeeded,
                  "recovery changed a terminal job");
    require(database.recoverRunningJobs(311) == 0,
            "recovery was not idempotent");
    auto recoveredClaim = database.claimNextJob(320);
    require(recoveredClaim && recoveredClaim->uuid == lowUuid,
            "recovered job could not be claimed again");
    }

    fs::remove_all(root);
    std::cout << "catalog_jobs_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    fs::remove_all(root);
    std::cerr << "catalog_jobs_test failed: " << error.what() << '\n';
    return 1;
  }
}
