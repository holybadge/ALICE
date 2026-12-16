#include "tagger/service/inference_worker.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include "tagger/core/portable_path.hpp"
#include "tagger/inference/tensorrt_cache.hpp"
#include "tagger/service/desktop_asset.hpp"
#include "tagger/service/model_catalog_bootstrap.hpp"
#include "synthetic_onnx_builder.hpp"

namespace {
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition)
    throw std::runtime_error(std::string(message));
}

void write(const fs::path& path, std::string_view contents) {
  fs::create_directories(path.parent_path());
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream << contents;
  if (!stream)
    throw std::runtime_error("fixture write failed");
}

void createModelPackage(const fs::path& modelRoot) {
  const fs::path directory = modelRoot / "worker-model" / "revision";
  write(directory / "semantic.onnx", "semantic fixture");
  write(directory / "artifact.onnx", "artifact fixture");
  write(directory / "tags.csv",
        "tag_id,name,category,count\n1,general_tag,0,10\n2,character_tag,4,5\n");
  write(directory / "manifest.json",
        "{\"schemaVersion\":1,\"id\":\"worker-model\",\"revision\":\"sha256:" +
          tagger::inference::sha256File(directory / "semantic.onnx") +
          "\",\"artifactRevision\":\"sha256:" +
          tagger::inference::sha256File(directory / "artifact.onnx") +
          "\",\"files\":{\"semanticModel\":\"semantic.onnx\",\"sourceArtifact\":\"artifact.onnx\","
          "\"vocabulary\":\"tags.csv\"},"
          "\"vocabulary\":{\"id\":\"worker-tags\",\"revision\":\"sha256:" +
          tagger::inference::sha256File(directory / "tags.csv") +
          "\",\"tagCount\":2},\"input\":{\"width\":2,\"height\":2,\"layout\":\"nhwc\","
          "\"tensorType\":\"float32\",\"channelOrder\":\"bgr\"},"
          "\"preprocess\":{\"version\":1,\"orientation\":\"applyExif\",\"alphaComposite\":"
          "\"white\",\"fit\":\"containSquare\",\"padding\":\"center\",\"resize\":\"bicubic\","
          "\"acceptedUploadEncodings\":[\"image/png\"]},"
          "\"categories\":{\"0\":{\"name\":\"general\",\"threshold\":0.35,\"candidateLimit\":64,"
          "\"displayLimit\":8,\"selection\":\"topConfidence\"},"
          "\"4\":{\"name\":\"character\",\"threshold\":0.85,\"candidateLimit\":32,\"displayLimit\":"
          "8,\"selection\":\"topConfidence\"},"
          "\"9\":{\"name\":\"rating\",\"candidateLimit\":1,\"displayLimit\":1,\"selection\":"
          "\"argmax\"}}}");
}

class MixedDecoder final : public tagger::inference::ImageDecoder {
 public:
  tagger::inference::InspectedImageFile inspect(
    const fs::path&, const tagger::inference::ImageDecodeLimits&) const override {
    return {{tagger::inference::ImageFormat::png, 2, 2, 1, false}, 12};
  }

  tagger::inference::DecodedImage decodeFirstFrame(
    const fs::path& path, const tagger::inference::ImageDecodeLimits&) const override {
    if (path.filename() == "decode-bad.png") {
      throw tagger::inference::ImageDecodeError(tagger::inference::DecodeErrorCode::decodeFailed,
                                                "fixture decode failure");
    }
    return {2, 2, tagger::inference::PixelFormat::bgr8, std::vector<std::uint8_t>(12, 128)};
  }
};

class FallbackEngine final : public tagger::inference::InferenceEngine {
 public:
  explicit FallbackEngine(std::string revision, bool failEveryCall = false)
    : info_{"worker-model",
            std::move(revision),
            "input",
            "output",
            {tagger::inference::TensorLayout::nhwc, 2, 2, 3},
            2,
            4},
      failEveryCall_(failEveryCall) {}

  const tagger::inference::ModelInfo& modelInfo() const noexcept override {
    return info_;
  }

  tagger::inference::BatchConfidences predict(
    std::span<const tagger::inference::TensorInput> inputs) override {
    if (failEveryCall_ || inputs.size() > 1)
      throw std::runtime_error("fixture batch failure");
    if (singletonCalls_++ == 0)
      throw std::runtime_error("fixture singleton failure");
    return {{0.9F, 0.95F}};
  }

 private:
  tagger::inference::ModelInfo info_;
  bool failEveryCall_ = false;
  std::size_t singletonCalls_ = 0;
};

std::int64_t modifiedMilliseconds(const fs::path& path);

tagger::catalog::NewImageAsset imageAsset(std::string imageUuid, std::string assetUuid,
                                          const fs::path& path, std::int64_t importedAt) {
  tagger::catalog::NewImageAsset asset;
  asset.imageUuid = std::move(imageUuid);
  asset.assetUuid = std::move(assetUuid);
  asset.providerAssetId = path.generic_string();
  asset.normalizedPath = path;
  asset.displayName = path.filename().string();
  asset.normalizedName = asset.displayName;
  asset.extension = "png";
  asset.mimeType = "image/png";
  asset.fileSize = fs::file_size(path);
  asset.width = 2;
  asset.height = 2;
  asset.modifiedAt = modifiedMilliseconds(path);
  asset.importedAt = importedAt;
  return asset;
}

std::int64_t modifiedMilliseconds(const fs::path& path) {
  return tagger::core::fileTimeToUnixMilliseconds(fs::last_write_time(path));
}

}  // namespace

int main() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root =
    fs::temp_directory_path() / ("tagger-inference-worker-" + std::to_string(nonce));
  try {
    require(tagger::service::inferenceWorkerBatchSize(1) == 1 &&
              tagger::service::inferenceWorkerBatchSize(4) == 4 &&
              tagger::service::inferenceWorkerBatchSize(8) == 4,
            "worker batch policy does not cap or preserve engine capability");
    fs::create_directories(root);
    const fs::path image = fs::absolute(root / "image.png");
    {
      std::ofstream stream(image, std::ios::binary);
      stream << "fixture";
    }
    tagger::catalog::DesktopImageAssetReference asset;
    asset.normalizedPath = image;
    asset.fileSize = fs::file_size(image);
    asset.modifiedAt = modifiedMilliseconds(image);
    require(tagger::service::desktopAssetMatchesCurrentFile(asset),
            "unchanged regular asset was rejected");
    asset.imageUuid = "018f0000-0000-7000-8000-000000000001";
    asset.assetUuid = "018f0000-0000-7000-8000-000000000002";
    const std::string sourceIdentity = tagger::service::desktopAssetSourceIdentity(asset);
    require(sourceIdentity.starts_with("sha256:") && sourceIdentity.size() == 71 &&
              tagger::service::desktopAssetSourceIdentity(asset) == sourceIdentity &&
              sourceIdentity.find(image.generic_string()) == std::string::npos,
            "desktop source identity is unstable or leaks its path");

    {
      std::ofstream stream(image, std::ios::binary | std::ios::app);
      stream << " changed";
    }
    require(!tagger::service::desktopAssetMatchesCurrentFile(asset),
            "changed asset size was accepted");
    require(tagger::service::desktopAssetSourceIdentity(asset) == sourceIdentity,
            "catalog snapshot identity changed before metadata refresh");

    asset.fileSize = fs::file_size(image);
    asset.modifiedAt = modifiedMilliseconds(image);
    require(tagger::service::desktopAssetMatchesCurrentFile(asset),
            "refreshed asset identity was rejected");
    require(tagger::service::desktopAssetSourceIdentity(asset) != sourceIdentity,
            "refreshed catalog source identity did not change");
    fs::last_write_time(image, fs::last_write_time(image) + std::chrono::seconds(2));
    require(!tagger::service::desktopAssetMatchesCurrentFile(asset),
            "changed asset modification time was accepted");
    asset.modifiedAt = modifiedMilliseconds(image);

    const fs::path link = fs::absolute(root / "linked.png");
    std::error_code symlinkError;
    fs::create_symlink(image, link, symlinkError);
    if (!symlinkError) {
      asset.normalizedPath = link;
      require(!tagger::service::desktopAssetMatchesCurrentFile(asset),
              "symlink asset was accepted");
    }
    asset.normalizedPath = fs::absolute(root / "missing.png");
    require(!tagger::service::desktopAssetMatchesCurrentFile(asset), "missing asset was accepted");

    {
    const fs::path modelRoot = fs::absolute(root / "models");
    createModelPackage(modelRoot);
    const auto registry = tagger::inference::ModelRegistry::load(
      modelRoot, {tagger::inference::InferenceBackend::onnxCpu});
    const auto& package = registry.requireUnique("worker-model");
    const fs::path databasePath = fs::absolute(root / "worker.sqlite3");
    auto database = tagger::catalog::CatalogDatabase::open(databasePath);
    static_cast<void>(tagger::service::bootstrapModelCatalog(database, registry, 2'000));

    const std::array imageUuids = {"018f0000-0000-7000-8000-000000000010",
                                   "018f0000-0000-7000-8000-000000000011",
                                   "018f0000-0000-7000-8000-000000000012"};
    const std::array assetUuids = {"018f0000-0000-7000-8000-000000000020",
                                   "018f0000-0000-7000-8000-000000000021",
                                   "018f0000-0000-7000-8000-000000000022"};
    const std::array paths = {fs::absolute(root / "decode-bad.png"),
                              fs::absolute(root / "inference-bad.png"),
                              fs::absolute(root / "good.png")};
    for (std::size_t index = 0; index < paths.size(); ++index) {
      write(paths[index], "fixture-image");
      static_cast<void>(database.importDesktopImageAsset(
        imageAsset(imageUuids[index], assetUuids[index], paths[index], 2'100 + index)));
    }

    tagger::catalog::NewInferenceExecution execution;
    execution.uuid = "018f0000-0000-7000-8000-000000000030";
    execution.ownerId = "worker-test-owner";
    execution.requestUuid = "018f0000-0000-7000-8000-000000000031";
    execution.requestHash = "sha256:worker-mixed-items";
    execution.model = package.modelPackage.identity;
    for (std::size_t index = 0; index < paths.size(); ++index) {
      const auto imported = database.findDesktopImageAsset(imageUuids[index]);
      require(imported.has_value(), "worker fixture asset was not imported");
      execution.items.push_back({"018f0000-0000-7000-8000-00000000004" + std::to_string(index),
                                 tagger::catalog::InferenceExecutionInputKind::catalog, "", 0, "",
                                 imageUuids[index],
                                 tagger::service::desktopAssetSourceIdentity(*imported),
                                 tagger::catalog::InferenceExecutionItemStatus::ready});
    }
    execution.createdAt = 2'200;
    execution.expiresAt = 86'402'200;
    static_cast<void>(database.createInferenceExecution(execution, 2));
    static_cast<void>(
      database.commitCatalogInferenceExecution(execution.ownerId, execution.requestUuid, 2'201));

    MixedDecoder decoder;
    tagger::service::InferenceWorker worker(
      databasePath, registry, decoder, root / "cache", {},
      [](const tagger::inference::ManifestModelPackage& installed, const fs::path&) {
        tagger::inference::SelectedInferenceEngine selected;
        selected.backend = tagger::inference::InferenceBackend::onnxCpu;
        selected.engine =
          std::make_unique<FallbackEngine>(installed.modelPackage.identity.sourceArtifactSha256);
        return tagger::inference::InferenceRuntime{installed.modelPackage, std::move(selected)};
      });
    worker.start();
    worker.notify();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      const auto job = database.findJob(execution.uuid);
      if (job && job->status == tagger::catalog::JobStatus::succeeded)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    worker.stop();

    const auto job = database.findJob(execution.uuid);
    const auto finished = database.findInferenceExecutionByUuid(execution.ownerId, execution.uuid);
    const auto results =
      database.listInferenceExecutionResults(execution.ownerId, execution.uuid, std::nullopt, 3);
    const auto firstPage =
      database.listInferenceExecutionResults(execution.ownerId, execution.uuid, std::nullopt, 1);
    require(firstPage.items.size() == 1 && firstPage.nextOrdinal == 0,
            "mixed worker first result page is incorrect");
    const auto secondPage = database.listInferenceExecutionResults(
      execution.ownerId, execution.uuid, firstPage.nextOrdinal, 1);
    require(secondPage.items.size() == 1 && secondPage.nextOrdinal == 1 &&
              secondPage.items[0].errorCode == "inference_failed",
            "mixed worker second result page is incorrect");
    const auto thirdPage = database.listInferenceExecutionResults(execution.ownerId, execution.uuid,
                                                                  secondPage.nextOrdinal, 1);
    require(thirdPage.items.size() == 1 && !thirdPage.nextOrdinal &&
              thirdPage.items[0].status == tagger::catalog::InferenceExecutionItemStatus::succeeded,
            "mixed worker final result page is incorrect");
    require(job && job->status == tagger::catalog::JobStatus::succeeded && job->completed == 3 &&
              finished && finished->status == tagger::catalog::InferenceExecutionStatus::succeeded,
            "mixed worker execution did not finish successfully");
    require(results.items.size() == 3 && !results.nextOrdinal &&
              results.items[0].status == tagger::catalog::InferenceExecutionItemStatus::failed &&
              results.items[0].errorCode == "image_decode_failed" &&
              results.items[1].status == tagger::catalog::InferenceExecutionItemStatus::failed &&
              results.items[1].errorCode == "inference_failed" &&
              results.items[2].status == tagger::catalog::InferenceExecutionItemStatus::succeeded &&
              results.items[2].tags.size() == 2,
            "mixed worker result page is incorrect");

    tagger::catalog::NewInferenceExecution systemicExecution;
    systemicExecution.uuid = "018f0000-0000-7000-8000-000000000050";
    systemicExecution.ownerId = "worker-test-owner";
    systemicExecution.requestUuid = "018f0000-0000-7000-8000-000000000051";
    systemicExecution.requestHash = "sha256:worker-systemic-failure";
    systemicExecution.model = package.modelPackage.identity;
    for (std::size_t index = 1; index < paths.size(); ++index) {
      const auto imported = database.findDesktopImageAsset(imageUuids[index]);
      systemicExecution.items.push_back({
        "018f0000-0000-7000-8000-00000000005" + std::to_string(index + 1),
        tagger::catalog::InferenceExecutionInputKind::catalog,
        "", 0, "", imageUuids[index],
        tagger::service::desktopAssetSourceIdentity(*imported),
        tagger::catalog::InferenceExecutionItemStatus::ready});
    }
    systemicExecution.createdAt = 2'300;
    systemicExecution.expiresAt = 86'402'300;
    static_cast<void>(database.createInferenceExecution(systemicExecution, 2));
    static_cast<void>(database.commitCatalogInferenceExecution(
      systemicExecution.ownerId, systemicExecution.requestUuid, 2'301));
    tagger::service::InferenceWorker failingWorker(
      databasePath, registry, decoder, root / "cache", {},
      [](const tagger::inference::ManifestModelPackage& installed, const fs::path&) {
        tagger::inference::SelectedInferenceEngine selected;
        selected.backend = tagger::inference::InferenceBackend::onnxCpu;
        selected.engine = std::make_unique<FallbackEngine>(
          installed.modelPackage.identity.sourceArtifactSha256, true);
        return tagger::inference::InferenceRuntime{installed.modelPackage, std::move(selected)};
      });
    failingWorker.start();
    failingWorker.notify();
    const auto failureDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < failureDeadline) {
      const auto failedJob = database.findJob(systemicExecution.uuid);
      if (failedJob && failedJob->status == tagger::catalog::JobStatus::failed)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    failingWorker.stop();
    const auto failedJob = database.findJob(systemicExecution.uuid);
    const auto failedExecution = database.findInferenceExecutionByUuid(
      systemicExecution.ownerId, systemicExecution.uuid);
    require(failedJob && failedJob->status == tagger::catalog::JobStatus::failed &&
              failedJob->completed == 0 && failedExecution &&
              failedExecution->status == tagger::catalog::InferenceExecutionStatus::failed &&
              failedExecution->items[0].input.status ==
                tagger::catalog::InferenceExecutionItemStatus::ready,
            "systemic runtime failure was misclassified as item failure");

    // End-to-end embeddings.index worker test using real synthetic ONNX vision model
    {
      const fs::path embPkgDir = modelRoot / "embeddings" / "siglip-worker-synth" / "v1";
      fs::create_directories(embPkgDir);
      tagger::test_onnx::writeSyntheticVisionModel(embPkgDir / "vision_model.onnx");
      write(embPkgDir / "embedding-manifest.json",
            "{\"schemaVersion\":1,\"modelId\":\"siglip-worker-synth\",\"revision\":\"v1\","
            "\"displayName\":\"Synthetic Worker Vision\",\"dimension\":4,"
            "\"files\":{\"visionModel\":\"vision_model.onnx\"},"
            "\"quantization\":\"fp16\","
            "\"preprocess\":{\"colorOrder\":\"rgb\",\"resizeMode\":\"stretch\","
            "\"mean\":[0.5,0.5,0.5],\"std\":[0.5,0.5,0.5],\"rescale\":0.00392156862745098}}");

      tagger::catalog::NewJob embJob;
      embJob.uuid = "018f0000-0000-7000-8000-000000000090";
      embJob.type = std::string(tagger::service::kEmbeddingIndexJobType);
      embJob.payloadVersion = 1;
      embJob.payloadJson =
          "{\"modelId\":\"siglip-worker-synth\",\"modelRevision\":\"v1\","
          "\"displayName\":\"Synthetic Worker Vision\",\"quantization\":\"fp16\","
          "\"batchSize\":2,\"requestedBackend\":\"onnxCpu\"}";
      embJob.total = 3;
      embJob.createdAt = 2'400;
      static_cast<void>(database.createJob(embJob));

      std::size_t embEventCount = 0;
      tagger::service::InferenceWorker embWorker(
          databasePath, registry, decoder, root / "cache",
          [&](std::string_view eventName, std::string_view) {
            if (eventName == "job.updated") ++embEventCount;
          },
          {}, {}, modelRoot);
      embWorker.start();
      embWorker.notify();
      const auto embDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (std::chrono::steady_clock::now() < embDeadline) {
        const auto current = database.findJob(embJob.uuid);
        if (current && (current->status == tagger::catalog::JobStatus::succeeded ||
                        current->status == tagger::catalog::JobStatus::failed)) {
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
      embWorker.stop();

      const auto finishedEmbJob = database.findJob(embJob.uuid);
      require(finishedEmbJob && finishedEmbJob->status == tagger::catalog::JobStatus::succeeded,
              "embeddings.index job did not succeed");
      // decode-bad.png fails decode while the 2 good images succeed and persist vectors
      require(finishedEmbJob->completed == 3 && embEventCount >= 2,
              "embeddings.index job completion/event count mismatch");
      const auto indexedModels = database.listEmbeddingModels();
      require(indexedModels.size() == 1 &&
                  indexedModels[0].modelId == "siglip-worker-synth" &&
                  indexedModels[0].imageCount == 2 &&
                  indexedModels[0].dimension == 4,
              "embeddings.index worker did not persist expected 2 vectors");

      // Only decode-bad.png is still missing. Retrying must not claim success.
      embJob.uuid = "018f0000-0000-7000-8000-000000000091";
      embJob.total = 1;
      static_cast<void>(database.createJob(embJob));
      embWorker.runUntilIdle(std::chrono::milliseconds(50));
      const auto failedIndex = database.findJob(embJob.uuid);
      require(failedIndex && failedIndex->status == tagger::catalog::JobStatus::failed &&
                  failedIndex->errorCode == "embedding_index_failed" && failedIndex->completed == 1 &&
                  database.listEmbeddingModels().at(0).imageCount == 2,
              "all-failed embedding retry reported success or damaged the partial index");
    }
    }

    fs::remove_all(root);
    std::cout << "inference_worker_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "inference_worker_test failed: " << error.what() << '\n';
    return 1;
  }
}
