#include "tagger/service/model_install_worker.hpp"

#include <json/json.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include "tagger/catalog/catalog_database.hpp"
#include "tagger/core/uuid.hpp"
#include "tagger/inference/tensorrt_cache.hpp"
#include "tagger/service/local_service.hpp"

namespace {
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

void write(const fs::path& path, std::string_view contents) {
  fs::create_directories(path.parent_path());
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream << contents;
  if (!stream) throw std::runtime_error("fixture write failed");
}

std::string uuid(std::uint64_t timestamp, std::uint8_t discriminator) {
  std::array<std::uint8_t, 10> random{};
  random.back() = discriminator;
  return tagger::core::uuidV7FromParts(timestamp, random);
}

Json::Value parse(std::string_view json) {
  Json::CharReaderBuilder builder;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value value;
  std::string errors;
  if (!reader->parse(json.data(), json.data() + json.size(), &value, &errors)) {
    throw std::runtime_error("test JSON parse failed");
  }
  return value;
}

fs::path createPackage(const fs::path& root) {
  const fs::path directory = root / "worker-model" / "source";
  write(directory / "semantic.onnx", "semantic");
  write(directory / "artifact.onnx", "artifact");
  write(directory / "tags.csv", "tag_id,name,category,count\n1,test,0,1\n");
  write(directory / "manifest.json",
        "{\"schemaVersion\":1,\"id\":\"worker-model\",\"revision\":\"sha256:" +
            tagger::inference::sha256File(directory / "semantic.onnx") +
            "\",\"artifactRevision\":\"sha256:" +
            tagger::inference::sha256File(directory / "artifact.onnx") +
            "\",\"files\":{\"semanticModel\":\"semantic.onnx\",\"sourceArtifact\":\"artifact.onnx\",\"vocabulary\":\"tags.csv\"},"
            "\"vocabulary\":{\"id\":\"worker-tags\",\"revision\":\"sha256:" +
            tagger::inference::sha256File(directory / "tags.csv") +
            "\",\"tagCount\":1},\"input\":{\"width\":2,\"height\":2,\"layout\":\"nhwc\",\"tensorType\":\"float32\",\"channelOrder\":\"bgr\"},"
            "\"preprocess\":{\"version\":1,\"orientation\":\"applyExif\",\"alphaComposite\":\"white\",\"fit\":\"containSquare\",\"padding\":\"center\",\"resize\":\"bicubic\",\"acceptedUploadEncodings\":[\"image/png\"]},"
            "\"categories\":{\"0\":{\"name\":\"general\",\"threshold\":0.35,\"candidateLimit\":64,\"displayLimit\":8,\"selection\":\"topConfidence\"},\"4\":{\"name\":\"character\",\"threshold\":0.85,\"candidateLimit\":32,\"displayLimit\":8,\"selection\":\"topConfidence\"},\"9\":{\"name\":\"rating\",\"candidateLimit\":1,\"displayLimit\":1,\"selection\":\"argmax\"}}}");
  return directory / "manifest.json";
}

void createJob(tagger::catalog::CatalogDatabase& database, std::string id,
               const fs::path& manifest, std::int64_t createdAt) {
  tagger::catalog::NewJob job;
  job.uuid = std::move(id);
  job.type = tagger::service::kModelInstallJobType;
  job.total = 1;
  job.payloadJson = "{\"sourceKind\":\"manifest\",\"manifestPath\":\"" +
                    manifest.generic_string() +
                    "\",\"sourceName\":\"manifest.json\",\"modelId\":null,"
                    "\"revision\":null,\"requiresRestart\":false}";
  job.createdAt = createdAt;
  static_cast<void>(database.createJob(job));
}

void createRepositoryJob(tagger::catalog::CatalogDatabase& database,
                         std::string id, const fs::path& repository,
                         std::int64_t createdAt) {
  tagger::catalog::NewJob job;
  job.uuid = std::move(id);
  job.type = tagger::service::kModelInstallJobType;
  job.total = 1;
  job.payloadVersion = 2;
  job.payloadJson =
      "{\"sourceKind\":\"repository\",\"sourceDirectory\":\"" +
      repository.generic_string() +
      "\",\"profile\":\"wd-eva02-large-tagger-v3\","
      "\"sourceName\":\"cloned-model\",\"modelId\":null,"
      "\"revision\":null,\"requiresRestart\":false}";
  job.createdAt = createdAt;
  static_cast<void>(database.createJob(job));
}

tagger::catalog::Job waitForTerminal(tagger::catalog::CatalogDatabase& database,
                                     std::string_view id) {
  for (int attempt = 0; attempt < 100; ++attempt) {
    const auto job = database.findJob(id);
    if (job && (job->status == tagger::catalog::JobStatus::succeeded ||
                job->status == tagger::catalog::JobStatus::failed)) {
      return *job;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  throw std::runtime_error("worker job did not finish");
}

}  // namespace

int main() {
  const fs::path root = fs::temp_directory_path() /
                        ("tagger-model-install-worker-" + std::to_string(
                            std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(root);
    {
    const fs::path databasePath = fs::absolute(root / "catalog.sqlite3");
    const fs::path modelRoot = fs::absolute(root / "models");
    auto database = tagger::catalog::CatalogDatabase::open(databasePath);
    const fs::path manifest = createPackage(root);
    const std::string interruptedId = uuid(999, 9);
    const std::string successId = uuid(1000, 1);
    const std::string failureId = uuid(1001, 2);
    const std::string repositoryId = uuid(1002, 3);
    createJob(database, interruptedId, manifest, 999);
    const auto claimed = database.claimNextJobOfType(
        tagger::service::kModelInstallJobType, 1003);
    require(claimed && claimed->uuid == interruptedId &&
                claimed->status == tagger::catalog::JobStatus::running,
            "model install interruption fixture was not claimed");
    require(database.recoverRunningJobs(1004) == 1,
            "model install interruption was not requeued on restart");
    createJob(database, successId, manifest, 1000);
    createJob(database, failureId, fs::absolute(root / "missing/manifest.json"), 1001);
    const fs::path repository = root / "cloned-model";
    write(repository / "model.onnx", "repository model");
    write(repository / "selected_tags.csv",
          "tag_id,name,category,count\n"
          "1,general_tag,0,10\n2,character_tag,4,5\n"
          "3,general,9,4\n4,sensitive,9,3\n"
          "5,questionable,9,2\n6,explicit,9,1\n");
    createRepositoryJob(database, repositoryId, repository, 1002);
    write(modelRoot / ".staging-interrupted" / "worker.partial",
          "incomplete model bytes");
    std::size_t events = 0;
    tagger::service::ModelInstallWorker worker(
        databasePath, modelRoot,
        [&events](std::string_view event, std::string_view) {
          if (event == "job.updated") ++events;
        });
    worker.start();
    worker.notify();
    const auto interrupted = waitForTerminal(database, interruptedId);
    const auto succeeded = waitForTerminal(database, successId);
    const auto failed = waitForTerminal(database, failureId);
    const auto repositorySucceeded = waitForTerminal(database, repositoryId);
    worker.stop();

    require(interrupted.status == tagger::catalog::JobStatus::succeeded,
            "recovered model install did not complete");
    require(!fs::exists(modelRoot / ".staging-interrupted"),
            "recovered model install left abandoned staging");
    const Json::Value payload = parse(succeeded.payloadJson);
    require(succeeded.completed == 1,
            "successful install progress is incorrect: " +
                std::to_string(succeeded.completed) + "/" +
                std::to_string(succeeded.total));
    require(payload["modelId"].asString() == "worker-model",
            "successful install model identity is incorrect");
    require(payload["requiresRestart"].asBool(),
            "successful install did not request a restart");
    require(!payload.isMember("manifestPath"),
            "successful install retained its source path");
    require(fs::is_regular_file(modelRoot / "worker-model" /
                                payload["revision"].asString() / "manifest.json"),
            "successful install package was not published");
    const Json::Value repositoryPayload = parse(repositorySucceeded.payloadJson);
    require(repositorySucceeded.status == tagger::catalog::JobStatus::succeeded &&
                repositoryPayload["modelId"].asString() ==
                    "wd-eva02-large-tagger-v3" &&
                repositoryPayload["sourceName"].asString() == "cloned-model" &&
                repositoryPayload["requiresRestart"].asBool(),
            "repository worker import did not publish a ready model package");
    require(failed.errorCode == "model_install_failed" &&
                failed.errorMessage == "model package installation failed" &&
                failed.errorMessage->find(root.string()) == std::string::npos,
            "failed install job exposed details or used the wrong error");
    tagger::service::LocalService service(database, nullptr, nullptr, nullptr,
                                          modelRoot);
    const std::string publicJobs = service.listJobsJson(
        R"({"schemaVersion":1,"limit":10})");
    require(publicJobs.find(root.string()) == std::string::npos &&
                publicJobs.find("manifestPath") == std::string::npos,
            "public failed install job exposed its source path");
    require(events >= 3, "worker did not emit terminal job events");

    // Verify hot-reload callback clears requiresRestart and exposes the model
    // immediately without restarting the local backend.
    const std::string hotReloadId = uuid(1005, 5);
    createRepositoryJob(database, hotReloadId, repository, 1005);
    bool callbackInvoked = false;
    tagger::service::ModelInstallWorker hotWorker(
        databasePath, modelRoot, nullptr, [&] {
          callbackInvoked = true;
          tagger::inference::ModelRegistryDiagnostics diagnostics;
          auto reloaded = std::make_shared<const tagger::inference::ModelRegistry>(
              tagger::inference::ModelRegistry::loadIsolated(
                  modelRoot, {tagger::inference::InferenceBackend::onnxCpu},
                  diagnostics));
          service.reloadModelRegistry(std::move(reloaded), std::move(diagnostics));
        });
    hotWorker.start();
    hotWorker.notify();
    const auto hotSucceeded = waitForTerminal(database, hotReloadId);
    hotWorker.stop();
    const Json::Value hotPayload = parse(hotSucceeded.payloadJson);
    require(callbackInvoked && hotSucceeded.status == tagger::catalog::JobStatus::succeeded &&
                !hotPayload["requiresRestart"].asBool(),
            "hot-reload model install did not clear requiresRestart");
    const std::string reloadedModels = service.listModelsJson();
    require(reloadedModels.find("wd-eva02-large-tagger-v3") != std::string::npos,
            "hot-reloaded model was not visible in LocalService::listModelsJson");
    }
    fs::remove_all(root);
    std::cout << "model_install_worker_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cerr << "model_install_worker_test failed: " << error.what() << '\n';
    return 1;
  }
}
