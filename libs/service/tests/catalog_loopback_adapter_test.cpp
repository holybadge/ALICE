#include "tagger/service/catalog_loopback_adapter.hpp"
#include "tagger/core/portable_path.hpp"

#include <json/json.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include "tagger/core/uuid.hpp"

namespace {
namespace fs = std::filesystem;
using namespace tagger;
using namespace tagger::service;

constexpr std::string_view kNodeId = "018f0000-0000-7000-8000-000000000001";
constexpr std::string_view kRequestId = "018f0000-0000-7000-8000-000000000002";
constexpr std::string_view kSecondRequestId = "018f0000-0000-7000-8000-000000000003";
constexpr std::string_view kClientId = "018f0000-0000-7000-8000-000000000004";
constexpr std::string_view kSecondClientId = "018f0000-0000-7000-8000-000000000005";
constexpr std::string_view kImageId = "018f0000-0000-7000-8000-000000000006";
constexpr std::string_view kAssetId = "018f0000-0000-7000-8000-000000000007";
constexpr std::string_view kMissingImageId = "018f0000-0000-7000-8000-000000000008";
constexpr std::string_view kMissingAssetId = "018f0000-0000-7000-8000-000000000009";
constexpr std::string_view kSymlinkImageId = "018f0000-0000-7000-8000-00000000000a";
constexpr std::string_view kSymlinkAssetId = "018f0000-0000-7000-8000-00000000000b";
constexpr std::string_view kHash =
  "sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

void require(bool condition, std::string_view message) {
  if (!condition)
    throw std::runtime_error(std::string(message));
}

template <typename Function>
std::string requireCode(Function&& function, InferenceExecutionErrorCode expected) {
  try {
    function();
  } catch (const InferenceExecutionException& error) {
    require(error.code() == expected, "unexpected loopback error code");
    return error.what();
  }
  throw std::runtime_error("expected loopback exception");
}

void write(const fs::path& path, std::string_view contents) {
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream << contents;
  if (!stream)
    throw std::runtime_error("fixture write failed");
}

std::int64_t modifiedMilliseconds(const fs::path& path) {
  return tagger::core::fileTimeToUnixMilliseconds(fs::last_write_time(path));
}

catalog::NewImageAsset image(std::string imageId, std::string assetId, const fs::path& path) {
  catalog::NewImageAsset result;
  result.imageUuid = std::move(imageId);
  result.assetUuid = std::move(assetId);
  result.providerAssetId = path.generic_string();
  result.normalizedPath = path;
  result.displayName = path.filename().string();
  result.normalizedName = result.displayName;
  result.extension = "png";
  result.mimeType = "image/png";
  result.fileSize = fs::file_size(path);
  result.width = 1;
  result.height = 1;
  result.modifiedAt = modifiedMilliseconds(path);
  result.importedAt = 1'000;
  return result;
}

inference::ModelManifest manifest() {
  inference::ModelManifest result;
  result.modelId = "test-model";
  result.semanticModelRevision = std::string(kHash);
  result.artifactRevision = std::string(kHash);
  result.vocabularyRevision = std::string(kHash);
  result.preprocessVersion = 1;
  result.tagCount = 1;
  result.input = {inference::TensorLayout::nhwc, 448, 448, 3};
  result.acceptedUploadEncodings = {"image/png"};
  result.general.candidateLimit = 64;
  result.character.candidateLimit = 32;
  result.rating.selection = "argmax";
  return result;
}

InferenceExecutionCapabilities capabilities() {
  const auto model = manifest();
  return buildInferenceExecutionCapabilities(std::string(kNodeId), "0.1.0", std::span(&model, 1));
}

InferenceExecutionModelIdentity modelIdentity() {
  return {"test-model", std::string(kHash), std::string(kHash), std::string(kHash), 1};
}

void executeSql(const fs::path& databasePath, std::string_view sql) {
  sqlite3* database = nullptr;
  const std::string portablePath =
      tagger::core::pathToPortableUtf8(databasePath);
  if (sqlite3_open(portablePath.c_str(), &database) != SQLITE_OK) {
    throw std::runtime_error("failed to open fixture database");
  }
  char* detail = nullptr;
  const int result = sqlite3_exec(database, std::string(sql).c_str(), nullptr, nullptr, &detail);
  const std::string message = detail == nullptr ? "" : detail;
  sqlite3_free(detail);
  sqlite3_close(database);
  if (result != SQLITE_OK) {
    throw std::runtime_error("fixture SQL failed: " + message);
  }
}

Json::Value parseJson(std::string_view json) {
  Json::CharReaderBuilder builder;
  builder["collectComments"] = false;
  builder["rejectDupKeys"] = true;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value value;
  std::string errors;
  if (!reader->parse(json.data(), json.data() + json.size(), &value, &errors)) {
    throw std::runtime_error("fixture JSON parse failed: " + errors);
  }
  return value;
}

void requirePrivate(const PreparedCatalogLoopbackRequest& prepared, const fs::path& path) {
  require(prepared.request.ownerId == "catalog-loopback", "loopback owner is incorrect");
  require(prepared.request.items.size() == 1, "loopback item was not emitted");
  const auto* source =
    std::get_if<CatalogInferenceSourceDescriptor>(&prepared.request.items.front().descriptor);
  require(source != nullptr && source->sourceKey == kImageId, "catalog descriptor is incorrect");
  require(source->sourceIdentity.starts_with("sha256:") && source->sourceIdentity.size() == 71,
          "catalog source identity is malformed");
  require(source->sourceKey.find(path.generic_string()) == std::string::npos &&
            source->sourceIdentity.find(path.generic_string()) == std::string::npos,
          "public catalog descriptor leaked a local path");
}

void testAdapter(const fs::path& root) {
  const fs::path databasePath = root / "catalog.sqlite3";
  const fs::path fixture = fs::absolute(root / "fixture.png");
  write(fixture, "fixture");

  auto database = catalog::CatalogDatabase::open(databasePath);
  static_cast<void>(
    database.importDesktopImageAsset(image(std::string(kImageId), std::string(kAssetId), fixture)));
  CatalogLoopbackAdapter adapter(database, capabilities());

  const auto& features = adapter.capabilities().features;
  require(
    features == std::vector<std::string>({"jobs.v1", "polling.v1", "catalog-loopback-input.v1"}),
    "loopback features are incorrect");
  require(std::ranges::none_of(features,
                               [](const std::string& feature) {
                                 return feature.find("upload") != std::string::npos ||
                                        feature.find("resumable") != std::string::npos;
                               }),
          "loopback advertised upload support");

  const std::vector<CatalogLoopbackItem> items = {{std::string(kClientId), std::string(kImageId)}};
  const auto first = adapter.prepareCreate(std::string(kRequestId), modelIdentity(), items);
  const auto repeated = adapter.prepareCreate(std::string(kRequestId), modelIdentity(), items);
  require(first.requestHash == repeated.requestHash,
          "equivalent loopback request hash is unstable");
  requirePrivate(first, fixture);
  const auto& source =
    std::get<CatalogInferenceSourceDescriptor>(first.request.items.front().descriptor);
  require(adapter.resolveSource(source) == fixture,
          "loopback source did not resolve to the catalog asset");

  const auto created = adapter.create(std::string(kRequestId), modelIdentity(), items, 2'000);
  require(created.status == InferenceExecutionJobStatus::awaitingUpload &&
            created.missingInputs.empty() && created.totalItems == 1 &&
            created.createdAt == 2'000 && created.expiresAt == 86'402'000,
          "loopback execution response is incorrect");
  const auto reused = adapter.create(std::string(kRequestId), modelIdentity(), items, 2'000);
  require(reused.jobId == created.jobId, "equivalent loopback execution was not reused");
  const auto stored = database.findInferenceExecution("catalog-loopback", kRequestId);
  require(
    stored && stored->items.size() == 1 &&
      stored->items.front().input.inputKind == catalog::InferenceExecutionInputKind::catalog &&
      stored->items.front().input.encoding.empty() && stored->items.front().input.byteLength == 0 &&
      stored->items.front().input.sha256.empty() &&
      stored->items.front().input.sourceKey == kImageId &&
      stored->items.front().input.status == catalog::InferenceExecutionItemStatus::ready,
    "loopback source was not persisted as a typed catalog input");
  requireCode(
    [&] {
      static_cast<void>(adapter.create(std::string(kRequestId), modelIdentity(),
                                       {{std::string(kSecondClientId), std::string(kImageId)}},
                                       2'000));
    },
    InferenceExecutionErrorCode::idempotencyConflict);

  const auto committed = adapter.commit(created.jobId, 2'100);
  require(committed.jobId == created.jobId &&
            committed.status == InferenceExecutionJobStatus::queued &&
            committed.completedItems == 0 && committed.totalItems == 1 &&
            committed.updatedAt == 2'100 && committed.missingInputs.empty(),
          "loopback commit response is incorrect");
  const auto committedAgain = adapter.commit(created.jobId, 2'200);
  require(
    committedAgain.jobId == committed.jobId && committedAgain.updatedAt == committed.updatedAt,
    "equivalent loopback commit was not idempotent");
  const auto workerJob = database.findJob(created.jobId);
  require(workerJob && workerJob->type == "inference" && workerJob->total == 1 &&
            workerJob->payloadVersion == 1,
          "loopback commit did not create the inference worker job");
  const auto payload = parseJson(workerJob->payloadJson);
  require(payload.getMemberNames() ==
              std::vector<std::string>({"batchSize", "imageIds", "modelId", "revision",
                                        "selectedBackend", "timing", "unavailableBackends"}) &&
            payload["imageIds"].size() == 1 && payload["imageIds"][0].asString() == kImageId &&
            payload["imageIds"][0].asString() != kClientId &&
            payload["modelId"].asString() == "test-model" &&
            payload["revision"].asString() == kHash && payload["selectedBackend"].isNull() &&
            payload["batchSize"].isNull() && payload["unavailableBackends"].empty() &&
            payload["timing"]["processedImages"].asUInt64() == 0 &&
            workerJob->payloadJson.find(root.generic_string()) == std::string::npos,
          "loopback worker payload is incompatible or leaked a local path");
  const auto queued = database.findInferenceExecution("catalog-loopback", kRequestId);
  require(queued && queued->status == catalog::InferenceExecutionStatus::queued,
          "loopback execution did not transition to queued");
  const auto status = adapter.status(created.jobId);
  require(status.status == InferenceExecutionJobStatus::queued && status.completedItems == 0 &&
            status.totalItems == 1,
          "loopback status did not use the worker job");
  const auto cancelled = adapter.cancel(created.jobId, 2'250);
  require(
    cancelled.status == InferenceExecutionJobStatus::cancelled && cancelled.completedAt == 2'250,
    "loopback cancel did not stop the worker job");
  const auto cancelledAgain = adapter.cancel(created.jobId, 2'260);
  require(cancelledAgain.status == InferenceExecutionJobStatus::cancelled &&
            cancelledAgain.completedAt == cancelled.completedAt,
          "loopback cancel was not idempotent");
  executeSql(databasePath,
             "UPDATE inference_execution_items SET backend='onnx_cuda' "
             "WHERE job_id=(SELECT id FROM inference_execution_jobs WHERE uuid='" +
               created.jobId + "')");
  const auto cancelledResults = adapter.results(created.jobId, 1, std::nullopt, 2'270);
  require(cancelledResults.jobId == created.jobId && cancelledResults.model == modelIdentity() &&
            cancelledResults.items.size() == 1 &&
            cancelledResults.items[0].clientImageId == kClientId &&
            cancelledResults.items[0].status == InferenceExecutionItemStatus::cancelled &&
            cancelledResults.items[0].backend == "onnxCuda" &&
            cancelledResults.items[0].tags.empty() && !cancelledResults.nextCursor,
          "cancelled loopback results are incorrect");
  requireCode([&] { static_cast<void>(adapter.results(created.jobId, 1, "not-a-cursor", 2'270)); },
              InferenceExecutionErrorCode::invalidRequest);
  requireCode(
    [&] {
      static_cast<void>(adapter.results(created.jobId, 1, std::nullopt, *created.expiresAt + 1));
    },
    InferenceExecutionErrorCode::resultExpired);

  requireCode(
    [&] {
      static_cast<void>(
        adapter.prepareCreate(std::string(kSecondRequestId), modelIdentity(),
                              {{std::string(kClientId), std::string(kImageId)},
                               {std::string(kClientId), std::string(kMissingImageId)}}));
    },
    InferenceExecutionErrorCode::invalidRequest);
  requireCode(
    [&] {
      static_cast<void>(
        adapter.prepareCreate(std::string(kSecondRequestId), modelIdentity(),
                              {{std::string(kClientId), std::string(kImageId)},
                               {std::string(kSecondClientId), std::string(kImageId)}}));
    },
    InferenceExecutionErrorCode::invalidRequest);
  requireCode(
    [&] {
      static_cast<void>(adapter.prepareCreate(std::string(kSecondRequestId), modelIdentity(),
                                              {{"not-a-uuid", std::string(kImageId)}}));
    },
    InferenceExecutionErrorCode::invalidRequest);

  const auto missingMessage = requireCode(
    [&] {
      static_cast<void>(
        adapter.prepareCreate(std::string(kSecondRequestId), modelIdentity(),
                              {{std::string(kSecondClientId), std::string(kMissingImageId)}}));
    },
    InferenceExecutionErrorCode::imageDecodeFailed);
  require(missingMessage.find(root.generic_string()) == std::string::npos,
          "missing-source error leaked a local path");

  const fs::path missingPath = fs::absolute(root / "missing.png");
  write(missingPath, "missing");
  auto missingAsset =
    image(std::string(kMissingImageId), std::string(kMissingAssetId), missingPath);
  fs::remove(missingPath);
  static_cast<void>(database.importDesktopImageAsset(missingAsset));
  requireCode(
    [&] {
      static_cast<void>(
        adapter.prepareCreate(std::string(kSecondRequestId), modelIdentity(),
                              {{std::string(kSecondClientId), std::string(kMissingImageId)}}));
    },
    InferenceExecutionErrorCode::imageDecodeFailed);

  const fs::path symlinkTarget = fs::absolute(root / "symlink-target.png");
  const fs::path symlinkPath = fs::absolute(root / "symlink.png");
  write(symlinkTarget, "target");
  fs::create_symlink(symlinkTarget, symlinkPath);
  static_cast<void>(database.importDesktopImageAsset(
    image(std::string(kSymlinkImageId), std::string(kSymlinkAssetId), symlinkPath)));
  requireCode(
    [&] {
      static_cast<void>(
        adapter.prepareCreate(std::string(kSecondRequestId), modelIdentity(),
                              {{std::string(kSecondClientId), std::string(kSymlinkImageId)}}));
    },
    InferenceExecutionErrorCode::imageDecodeFailed);

  const auto pendingCommit =
    adapter.create(std::string(kSecondRequestId), modelIdentity(), items, 2'300);
  write(fixture, "fixture changed size");
  requireCode([&] { static_cast<void>(adapter.resolveSource(source)); },
              InferenceExecutionErrorCode::imageDecodeFailed);
  requireCode([&] { static_cast<void>(adapter.commit(pendingCommit.jobId, 2'400)); },
              InferenceExecutionErrorCode::imageDecodeFailed);
  require(!database.findJob(pendingCommit.jobId),
          "failed source revalidation created a worker job");
  const auto stillAwaiting = database.findInferenceExecution("catalog-loopback", kSecondRequestId);
  require(
    stillAwaiting && stillAwaiting->status == catalog::InferenceExecutionStatus::awaitingUpload,
    "failed source revalidation changed execution status");
  const auto cancelledAwaiting = adapter.cancel(pendingCommit.jobId, 2'450);
  require(cancelledAwaiting.status == InferenceExecutionJobStatus::cancelled &&
            cancelledAwaiting.completedAt == 2'450 && !database.findJob(pendingCommit.jobId),
          "awaiting loopback cancel created or retained a worker job");
  const auto cancelledAwaitingAgain = adapter.cancel(pendingCommit.jobId, 2'460);
  require(cancelledAwaitingAgain.status == InferenceExecutionJobStatus::cancelled &&
            cancelledAwaitingAgain.completedAt == cancelledAwaiting.completedAt,
          "awaiting loopback cancel was not idempotent");

  const auto newSize = fs::file_size(fixture);
  const auto newModifiedAt = modifiedMilliseconds(fixture);
  executeSql(databasePath, "UPDATE images SET file_size=" + std::to_string(newSize) +
                             ",modified_at=" + std::to_string(newModifiedAt) + " WHERE uuid='" +
                             std::string(kImageId) + "'");
  const auto identityMessage =
    requireCode([&] { static_cast<void>(adapter.resolveSource(source)); },
                InferenceExecutionErrorCode::imageDecodeFailed);
  require(identityMessage.find(root.generic_string()) == std::string::npos,
          "changed-source error leaked a local path");

  const auto refreshed =
    adapter.prepareCreate(std::string(kSecondRequestId), modelIdentity(), items);
  require(refreshed.requestHash != first.requestHash,
          "changed catalog source identity did not affect request hash");

  executeSql(databasePath,
             "INSERT INTO image_assets(uuid,image_id,provider,provider_asset_id,"
             "normalized_path,display_name,normalized_name,extension,created_at,updated_at) "
             "SELECT '018f0000-0000-7000-8000-00000000000c',id,'app_private',"
             "'private-copy','private-copy','private-copy','private-copy','png',1000,1000 "
             "FROM images WHERE uuid='018f0000-0000-7000-8000-000000000006'");
  requireCode(
    [&] {
      static_cast<void>(adapter.prepareCreate(std::string(kRequestId), modelIdentity(), items));
    },
    InferenceExecutionErrorCode::imageDecodeFailed);
}

void testCommitCancelConcurrency(const fs::path& root) {
  const fs::path databasePath = root / "concurrent-catalog.sqlite3";
  const fs::path fixture = fs::absolute(root / "concurrent-fixture.png");
  write(fixture, "concurrent fixture");

  std::string executionId;
  {
    auto database = catalog::CatalogDatabase::open(databasePath);
    static_cast<void>(
      database.importDesktopImageAsset(image(std::string(kImageId), std::string(kAssetId), fixture)));
    CatalogLoopbackAdapter adapter(database, capabilities());
    executionId =
      adapter
        .create(std::string(kRequestId), modelIdentity(),
                {{std::string(kClientId), std::string(kImageId)}}, 3'000)
        .jobId;
  }

  auto commitDatabase = catalog::CatalogDatabase::open(databasePath);
  auto cancelDatabase = catalog::CatalogDatabase::open(databasePath);
  CatalogLoopbackAdapter commitAdapter(commitDatabase, capabilities());
  CatalogLoopbackAdapter cancelAdapter(cancelDatabase, capabilities());
  std::barrier start(3);
  std::optional<InferenceExecutionJob> commitResult;
  std::optional<InferenceExecutionJob> cancelResult;
  std::exception_ptr commitError;
  std::exception_ptr cancelError;
  std::thread committer([&] {
    start.arrive_and_wait();
    try {
      commitResult = commitAdapter.commit(executionId, 3'100);
    } catch (...) {
      commitError = std::current_exception();
    }
  });
  std::thread canceller([&] {
    start.arrive_and_wait();
    try {
      cancelResult = cancelAdapter.cancel(executionId, 3'101);
    } catch (...) {
      cancelError = std::current_exception();
    }
  });
  start.arrive_and_wait();
  committer.join();
  canceller.join();

  if (cancelError) std::rethrow_exception(cancelError);
  require(cancelResult && cancelResult->status == InferenceExecutionJobStatus::cancelled,
          "concurrent cancel did not produce a cancelled execution");
  if (commitError) {
    try {
      std::rethrow_exception(commitError);
    } catch (const std::exception& error) {
      require(std::string_view(error.what()).find("without a worker job") !=
                std::string_view::npos,
              "concurrent commit failed for an unexpected reason");
    }
  } else {
    require(commitResult &&
              (commitResult->status == InferenceExecutionJobStatus::queued ||
               commitResult->status == InferenceExecutionJobStatus::cancelled),
            "concurrent commit returned an invalid state");
  }

  auto verifier = catalog::CatalogDatabase::open(databasePath);
  const auto execution = verifier.findInferenceExecution("catalog-loopback", kRequestId);
  const auto workerJob = verifier.findJob(executionId);
  require(execution && execution->uuid == executionId &&
            execution->status == catalog::InferenceExecutionStatus::cancelled &&
            execution->items.size() == 1 &&
            execution->items[0].input.status ==
              catalog::InferenceExecutionItemStatus::cancelled &&
            (!workerJob || workerJob->status == catalog::JobStatus::cancelled),
          "concurrent commit/cancel left torn persisted state");
}

void testActiveJobLimit(const fs::path& root) {
  const fs::path databasePath = root / "active-limit-catalog.sqlite3";
  const fs::path fixture = fs::absolute(root / "active-limit-fixture.png");
  write(fixture, "active limit fixture");
  {
    auto database = catalog::CatalogDatabase::open(databasePath);
    static_cast<void>(
      database.importDesktopImageAsset(image(std::string(kImageId), std::string(kAssetId), fixture)));
  }

  auto limitedCapabilities = capabilities();
  limitedCapabilities.limits.maximumActiveJobsPerOwner = 1;
  auto firstDatabase = catalog::CatalogDatabase::open(databasePath);
  auto secondDatabase = catalog::CatalogDatabase::open(databasePath);
  CatalogLoopbackAdapter firstAdapter(firstDatabase, limitedCapabilities);
  CatalogLoopbackAdapter secondAdapter(secondDatabase, limitedCapabilities);
  const std::array<std::string, 2> requestIds = {
    core::generateUuidV7(), core::generateUuidV7()};
  const std::array<std::string, 2> clientIds = {
    core::generateUuidV7(), core::generateUuidV7()};
  struct Attempt {
    std::optional<InferenceExecutionJob> result;
    std::exception_ptr error;
  };
  std::array<Attempt, 2> attempts;
  std::barrier start(3);
  const auto run = [&](std::size_t index, CatalogLoopbackAdapter& adapter) {
    start.arrive_and_wait();
    try {
      attempts[index].result = adapter.create(
        requestIds[index], modelIdentity(),
        {{clientIds[index], std::string(kImageId)}}, 4'000 + index);
    } catch (...) {
      attempts[index].error = std::current_exception();
    }
  };
  std::thread first([&] { run(0, firstAdapter); });
  std::thread second([&] { run(1, secondAdapter); });
  start.arrive_and_wait();
  first.join();
  second.join();

  const std::size_t successCount =
    static_cast<std::size_t>(attempts[0].result.has_value()) +
    static_cast<std::size_t>(attempts[1].result.has_value());
  require(successCount == 1,
          "active job limit did not admit exactly one concurrent create");
  const std::size_t winner = attempts[0].result ? 0 : 1;
  const std::size_t loser = 1 - winner;
  require(attempts[loser].error != nullptr,
          "active job limit rejection did not return an error");
  try {
    std::rethrow_exception(attempts[loser].error);
  } catch (const InferenceExecutionException& error) {
    require(error.code() == InferenceExecutionErrorCode::jobLimitExceeded &&
              inferenceExecutionErrorCodeName(error.code()) == "job_limit_exceeded",
            "active job limit returned the wrong protocol error");
  }

  auto verifier = catalog::CatalogDatabase::open(databasePath);
  CatalogLoopbackAdapter verifierAdapter(verifier, limitedCapabilities);
  const auto winnerExecution = verifier.findInferenceExecution(
    "catalog-loopback", requestIds[winner]);
  require(winnerExecution &&
            !verifier.findInferenceExecution("catalog-loopback", requestIds[loser]),
          "rejected active-limit create was persisted");
  const auto reused = verifierAdapter.create(
    requestIds[winner], modelIdentity(),
    {{clientIds[winner], std::string(kImageId)}}, 4'100);
  require(reused.jobId == winnerExecution->uuid,
          "idempotent create was rejected while the owner was at its active limit");
  static_cast<void>(verifierAdapter.commit(winnerExecution->uuid, 4'101));
  requireCode(
    [&] {
      static_cast<void>(verifierAdapter.create(
        requestIds[loser], modelIdentity(),
        {{clientIds[loser], std::string(kImageId)}}, 4'102));
    },
    InferenceExecutionErrorCode::jobLimitExceeded);
  static_cast<void>(verifierAdapter.cancel(winnerExecution->uuid, 4'103));
  const auto admittedAfterCancel = verifierAdapter.create(
    requestIds[loser], modelIdentity(),
    {{clientIds[loser], std::string(kImageId)}}, 4'104);
  require(admittedAfterCancel.status == InferenceExecutionJobStatus::awaitingUpload,
          "cancelled execution did not release the owner's active job capacity");
}

}  // namespace

int main() {
  const fs::path root =
    fs::temp_directory_path() /
    ("tagger-loopback-test-" +
     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(root);
    testAdapter(root);
    testCommitCancelConcurrency(root);
    testActiveJobLimit(root);
    fs::remove_all(root);
    std::cout << "catalog_loopback_adapter_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    fs::remove_all(root);
    std::cerr << "catalog_loopback_adapter_test failed: " << error.what() << '\n';
    return 1;
  }
}
